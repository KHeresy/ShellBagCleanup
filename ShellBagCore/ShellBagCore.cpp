#include "ShellBagCore.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <ShlObj.h>
#include <Shellapi.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <system_error>
#include <type_traits>
#include <utility>

#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Shell32.lib")

namespace ShellBagCore
{
	namespace
	{
		constexpr wchar_t shellPath[] = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\";

		struct PidlDeleter
		{
			void operator()(PIDLIST_ABSOLUTE pidl) const noexcept
			{
				if (pidl) ILFree(pidl);
			}
		};

		using Pidl = std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, PidlDeleter>;

		class ComApartment
		{
		public:
			ComApartment()
			{
				const auto status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
				if (status == RPC_E_CHANGED_MODE) return;
				if (FAILED(status))
					throw std::system_error(static_cast<int>(HRESULT_CODE(status)), std::system_category(),
						"CoInitializeEx");
				initialized_ = true;
			}
			~ComApartment() { if (initialized_) CoUninitialize(); }
			ComApartment(const ComApartment&) = delete;
			ComApartment& operator=(const ComApartment&) = delete;
		private:
			bool initialized_ = false;
		};

		class Key
		{
		public:
			explicit Key(const std::wstring& path)
			{
				const auto status = RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &key_);
				if (status != ERROR_SUCCESS)
					throw std::system_error(static_cast<int>(status), std::system_category(), "RegOpenKeyExW");
			}
			~Key() { if (key_) RegCloseKey(key_); }
			Key(const Key&) = delete;
			Key& operator=(const Key&) = delete;
			HKEY get() const { return key_; }
		private:
			HKEY key_ = nullptr;
		};

		void check(LSTATUS status, const char* operation)
		{
			if (status != ERROR_SUCCESS)
				throw std::system_error(static_cast<int>(status), std::system_category(), operation);
		}

		std::optional<std::uint32_t> number(const std::wstring& text)
		{
			if (text.empty()) return std::nullopt;
			std::uint32_t result = 0;
			for (wchar_t c : text)
			{
				if (c < L'0' || c > L'9') return std::nullopt;
				const auto digit = static_cast<std::uint32_t>(c - L'0');
				if (result > (std::numeric_limits<std::uint32_t>::max() - digit) / 10)
					return std::nullopt;
				result = result * 10 + digit;
			}
			return result;
		}

		struct Value
		{
			DWORD type;
			std::vector<std::uint8_t> data;
		};

		std::optional<Value> readValue(HKEY key, const std::wstring& name)
		{
			DWORD type = 0;
			DWORD size = 0;
			auto status = RegQueryValueExW(key, name.c_str(), nullptr, &type, nullptr, &size);
			if (status == ERROR_FILE_NOT_FOUND) return std::nullopt;
			check(status, "RegQueryValueExW");
			Value value{type, std::vector<std::uint8_t>(size)};
			if (size != 0)
			{
				status = RegQueryValueExW(key, name.c_str(), nullptr, &value.type, value.data.data(), &size);
				check(status, "RegQueryValueExW");
				value.data.resize(size);
			}
			return value;
		}

		std::vector<std::wstring> names(HKEY key, bool values)
		{
			DWORD maxSubkey = 0, maxValue = 0;
			check(RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, &maxSubkey, nullptr,
				nullptr, &maxValue, nullptr, nullptr, nullptr), "RegQueryInfoKeyW");
			std::vector<wchar_t> buffer(static_cast<std::size_t>(values ? maxValue : maxSubkey) + 2);
			std::vector<std::wstring> result;
			for (DWORD index = 0;; ++index)
			{
				DWORD length = static_cast<DWORD>(buffer.size());
				const auto status = values
					? RegEnumValueW(key, index, buffer.data(), &length, nullptr, nullptr, nullptr, nullptr)
					: RegEnumKeyExW(key, index, buffer.data(), &length, nullptr, nullptr, nullptr, nullptr);
				if (status == ERROR_NO_MORE_ITEMS) break;
				check(status, values ? "RegEnumValueW" : "RegEnumKeyExW");
				result.emplace_back(buffer.data(), length);
			}
			return result;
		}

		std::uint32_t dword(const std::uint8_t* bytes)
		{
			return static_cast<std::uint32_t>(bytes[0]) |
				(static_cast<std::uint32_t>(bytes[1]) << 8) |
				(static_cast<std::uint32_t>(bytes[2]) << 16) |
				(static_cast<std::uint32_t>(bytes[3]) << 24);
		}

		bool validItemList(const std::vector<std::uint8_t>& data)
		{
			std::size_t offset = 0;
			bool hasItem = false;
			while (offset + 2 <= data.size())
			{
				const auto size = static_cast<std::size_t>(data[offset]) |
					(static_cast<std::size_t>(data[offset + 1]) << 8);
				if (size == 0) return hasItem && offset + 2 == data.size();
				if (size < 2 || size > data.size() - offset) return false;
				hasItem = true;
				offset += size;
			}
			return false;
		}

		void diagnostic(ScanResult& result, const std::wstring& location, const std::wstring& message)
		{
			result.diagnostics.push_back({location, message});
		}

		struct PendingNode
		{
			std::wstring relativeRegistryPath;
			Pidl absolutePidl;
			Node::PathStatus pathStatus = Node::PathStatus::Resolved;
		};

		void resolvePath(Node& node, const PendingNode& pending)
		{
			if (pending.pathStatus != Node::PathStatus::Resolved)
			{
				node.pathStatus = pending.pathStatus;
				return;
			}
			if (!pending.absolutePidl)
			{
				node.pathStatus = Node::PathStatus::ParentUnresolved;
				return;
			}

			SHFILEINFOW shellInfo{};
			shellInfo.dwAttributes = SFGAO_FILESYSTEM;
			const auto infoResult = SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pending.absolutePidl.get()), 0,
				&shellInfo, sizeof(shellInfo), SHGFI_PIDL | SHGFI_ATTRIBUTES | SHGFI_ATTR_SPECIFIED |
				SHGFI_DISPLAYNAME);
			if (infoResult != 0 && shellInfo.szDisplayName[0] != L'\0')
				node.shellDisplayName.emplace(shellInfo.szDisplayName);

			std::vector<wchar_t> path(32768, L'\0');
			if (SHGetPathFromIDListEx(pending.absolutePidl.get(), path.data(),
				static_cast<DWORD>(path.size()), GPFIDL_DEFAULT))
			{
				const auto end = std::find(path.begin(), path.end(), L'\0');
				if (end != path.end())
				{
					node.folderPath.emplace(path.begin(), end);
					node.pathStatus = Node::PathStatus::Resolved;
					return;
				}
			}

			if (infoResult == 0)
			{
				node.pathStatus = Node::PathStatus::ShellInfoUnavailable;
				return;
			}
			node.pathStatus = (shellInfo.dwAttributes & SFGAO_FILESYSTEM) != 0
				? Node::PathStatus::FileSystemPathUnavailable
				: Node::PathStatus::NonFileSystem;
		}
	}

	FolderProbeResult probeFolder(const std::wstring& path)
	{
		const auto unsupported = FolderProbeResult{FolderProbeStatus::UnsupportedPath};
		if (path.size() < 3 || !((path[0] >= L'A' && path[0] <= L'Z') ||
			(path[0] >= L'a' && path[0] <= L'z')) || path[1] != L':' ||
			(path[2] != L'\\' && path[2] != L'/') || path.find(L'\0') != std::wstring::npos)
			return unsupported;

		std::wstring normalized = path;
		std::replace(normalized.begin(), normalized.end(), L'/', L'\\');
		while (normalized.size() > 3 && normalized.back() == L'\\') normalized.pop_back();
		std::vector<std::wstring> components;
		for (std::size_t start = 3; start < normalized.size();)
		{
			const auto end = normalized.find(L'\\', start);
			const auto part = normalized.substr(start, end == std::wstring::npos ? end : end - start);
			if (part.empty() || part == L"." || part == L".." || part.back() == L'.' || part.back() == L' ' ||
				part.find_first_of(L"<>:\"|?*") != std::wstring::npos ||
				std::any_of(part.begin(), part.end(), [](wchar_t c) { return c < 32; }))
				return unsupported;
			auto name = part.substr(0, part.find(L'.'));
			std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) {
				return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - (L'a' - L'A')) : c;
			});
			if (name == L"CON" || name == L"PRN" || name == L"AUX" || name == L"NUL" || name == L"CONIN$" || name == L"CONOUT$" ||
				(name.size() == 4 && (name.starts_with(L"COM") || name.starts_with(L"LPT")) &&
					((name[3] >= L'1' && name[3] <= L'9') || name[3] == L'\u00b9' || name[3] == L'\u00b2' || name[3] == L'\u00b3')))
				return unsupported;
			components.push_back(part);
			if (end == std::wstring::npos) break;
			start = end + 1;
		}

		const auto root = normalized.substr(0, 3);
		if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) return unsupported;
		wchar_t device[32768]{};
		if (!QueryDosDeviceW(normalized.substr(0, 2).c_str(), device, static_cast<DWORD>(std::size(device))))
			return {FolderProbeStatus::Error, GetLastError()};
		if (std::wstring(device).rfind(L"\\Device\\HarddiskVolume", 0) != 0) return unsupported;
		std::wstring current = L"\\\\?\\" + root;
		for (std::size_t index = 0;; ++index)
		{
			const auto attributes = GetFileAttributesW(current.c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES)
			{
				const auto error = GetLastError();
				return {index > 0 && error == ERROR_FILE_NOT_FOUND ? FolderProbeStatus::Missing : FolderProbeStatus::Error, error};
			}
			if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return {FolderProbeStatus::ReparsePoint};
			if ((attributes & FILE_ATTRIBUTE_OFFLINE) != 0) return {FolderProbeStatus::Error, ERROR_FILE_OFFLINE};
			if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return {FolderProbeStatus::NotDirectory};
			if (index == components.size()) return {FolderProbeStatus::Exists};

			const auto handle = CreateFileW(current.c_str(), FILE_LIST_DIRECTORY,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			if (handle == INVALID_HANDLE_VALUE) return {FolderProbeStatus::Error, GetLastError()};
			BY_HANDLE_FILE_INFORMATION info{};
			const auto valid = GetFileInformationByHandle(handle, &info);
			const auto error = valid ? ERROR_SUCCESS : GetLastError();
			CloseHandle(handle);
			if (!valid) return {FolderProbeStatus::Error, error};
			if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return {FolderProbeStatus::ReparsePoint};
			if ((info.dwFileAttributes & FILE_ATTRIBUTE_OFFLINE) != 0) return {FolderProbeStatus::Error, ERROR_FILE_OFFLINE};
			if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return {FolderProbeStatus::NotDirectory};
			if (current.back() != L'\\') current += L'\\';
			current += components[index];
		}
	}

	bool isValidShellItemList(const std::vector<std::uint8_t>& data)
	{
		return validItemList(data);
	}

	ScanResult scanCurrentUser()
	{
		ScanResult result;
		ComApartment comApartment;
		const std::wstring root = std::wstring(shellPath) + L"BagMRU";
		PIDLIST_ABSOLUTE desktop = nullptr;
		const auto desktopStatus = SHGetSpecialFolderLocation(nullptr, CSIDL_DESKTOP, &desktop);
		if (FAILED(desktopStatus))
			throw std::system_error(static_cast<int>(HRESULT_CODE(desktopStatus)), std::system_category(),
				"SHGetSpecialFolderLocation");
		Pidl desktopPidl(desktop);
		Key bags(std::wstring(shellPath) + L"Bags");
		std::set<std::uint32_t> bagSlots;
		for (const auto& name : names(bags.get(), false))
		{
			if (const auto id = number(name))
			{
				++result.bagCount;
				if (!bagSlots.insert(*id).second)
					diagnostic(result, L"Bags\\" + name, L"Duplicate numeric bag identifier");
			}
		}

		std::map<std::uint32_t, std::wstring> slots;
		std::vector<PendingNode> pending;
		pending.push_back({L"", std::move(desktopPidl)});
		while (!pending.empty())
		{
			auto current = std::move(pending.back());
			pending.pop_back();
			const auto& relative = current.relativeRegistryPath;
			const auto path = root + relative;
			Key key(path);
			Node node{L"BagMRU" + relative, std::nullopt};
			resolvePath(node, current);
			if (const auto slot = readValue(key.get(), L"NodeSlot"))
			{
				if (slot->type != REG_DWORD || slot->data.size() != 4)
					diagnostic(result, node.registryPath, L"Invalid NodeSlot type or length");
				else
				{
					node.slot = dword(slot->data.data());
					if (!slots.emplace(*node.slot, node.registryPath).second)
						diagnostic(result, node.registryPath, L"NodeSlot is referenced by more than one node");
					if (!bagSlots.contains(*node.slot))
						diagnostic(result, node.registryPath, L"NodeSlot has no matching Bags key");
				}
			}

			std::set<std::uint32_t> children;
			std::vector<std::wstring> childNames;
			for (const auto& child : names(key.get(), false))
			{
				if (const auto id = number(child))
				{
					if (!children.insert(*id).second)
						diagnostic(result, node.registryPath, L"Duplicate numeric child identifier");
					childNames.push_back(child);
				}
				else
					diagnostic(result, node.registryPath + L"\\" + child, L"Non-numeric subkey was not scanned");
			}

			std::set<std::uint32_t> entries;
			std::map<std::uint32_t, std::vector<std::uint8_t>> itemLists;
			for (const auto& name : names(key.get(), true))
			{
				const auto id = number(name);
				if (!id) continue;
				if (!entries.insert(*id).second)
					diagnostic(result, node.registryPath, L"Duplicate numeric value identifier");
				const auto value = readValue(key.get(), name);
				if (!value)
					throw std::system_error(ERROR_FILE_NOT_FOUND, std::system_category(), "Registry value changed during scan");
				if (value->type != REG_BINARY || !isValidShellItemList(value->data))
					diagnostic(result, node.registryPath + L"\\" + name, L"Invalid Shell item list type or framing");
				else
					itemLists.emplace(*id, value->data);
				if (!children.contains(*id))
					diagnostic(result, node.registryPath + L"\\" + name, L"Numeric value has no matching child key");
			}
			for (const auto id : children)
				if (!entries.contains(id))
					diagnostic(result, node.registryPath + L"\\" + std::to_wstring(id), L"Child key has no matching numeric value");
			for (const auto& child : childNames)
			{
				const auto id = *number(child);
				PendingNode childNode{relative + L"\\" + child, nullptr};
				const auto itemList = itemLists.find(id);
				if (itemList == itemLists.end())
					childNode.pathStatus = entries.contains(id)
						? Node::PathStatus::InvalidItemList
						: Node::PathStatus::MissingItemData;
				else if (!current.absolutePidl)
					childNode.pathStatus = Node::PathStatus::ParentUnresolved;
				else
				{
					const auto& bytes = itemList->second;
					void* relativePidlBuffer = CoTaskMemAlloc(bytes.size());
					if (!relativePidlBuffer) throw std::bad_alloc();
					std::memcpy(relativePidlBuffer, bytes.data(), bytes.size());
					const auto relativePidl = static_cast<PCUIDLIST_RELATIVE>(relativePidlBuffer);
					childNode.absolutePidl.reset(ILCombine(current.absolutePidl.get(), relativePidl));
					CoTaskMemFree(relativePidlBuffer);
					if (!childNode.absolutePidl)
					{
						childNode.pathStatus = Node::PathStatus::InvalidItemList;
						diagnostic(result, node.registryPath + L"\\" + child,
							L"Shell item list could not be combined with its parent");
					}
				}
				pending.push_back(std::move(childNode));
			}

			const auto mru = readValue(key.get(), L"MRUListEx");
			if (mru)
			{
				if (mru->type != REG_BINARY || mru->data.empty() || mru->data.size() % 4 != 0)
					diagnostic(result, node.registryPath, L"Invalid MRUListEx type or length");
				else
				{
					bool terminated = false;
					std::set<std::uint32_t> order;
					for (std::size_t i = 0; i < mru->data.size(); i += 4)
					{
						const auto id = dword(mru->data.data() + i);
						if (id == 0xffffffffU)
						{
							terminated = true;
							if (i + 4 != mru->data.size())
								diagnostic(result, node.registryPath, L"MRUListEx has data after its terminator");
							break;
						}
						if (!order.insert(id).second)
							diagnostic(result, node.registryPath, L"MRUListEx contains a duplicate identifier");
						if (!entries.contains(id))
							diagnostic(result, node.registryPath, L"MRUListEx references a missing numeric value");
					}
					if (!terminated) diagnostic(result, node.registryPath, L"MRUListEx has no terminator");
					for (const auto id : entries)
						if (!order.contains(id))
							diagnostic(result, node.registryPath + L"\\" + std::to_wstring(id), L"Numeric value is absent from MRUListEx");
				}
			}
			else if (!entries.empty())
				diagnostic(result, node.registryPath, L"MRUListEx is missing");
			result.nodes.push_back(std::move(node));
		}
		for (const auto id : bagSlots)
			if (!slots.contains(id))
				diagnostic(result, L"Bags\\" + std::to_wstring(id), L"Bag has no matching NodeSlot");
		return result;
	}
}
