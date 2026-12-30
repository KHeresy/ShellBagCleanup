#include "ShellBagCore.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <ShlObj.h>
#include <Shellapi.h>
#include <KtmW32.h>

#include <algorithm>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>

#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "KtmW32.lib")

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
			bool operator==(const Value&) const = default;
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

		void diagnostic(ScanResult& result, const std::wstring& location, const std::wstring& message,
			Diagnostic::Severity severity = Diagnostic::Severity::Error)
		{
			result.diagnostics.push_back({location, message, severity});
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

	void exportCurrentUserBackup(const std::wstring& directory)
	{
		if (directory.empty() || directory.find(L'"') != std::wstring::npos ||
			directory.find(L'\0') != std::wstring::npos)
			throw std::invalid_argument("Invalid backup directory");
		if (!CreateDirectoryW(directory.c_str(), nullptr))
			throw std::system_error(GetLastError(), std::system_category(), "Create backup directory");

		wchar_t systemDirectory[MAX_PATH]{};
		const auto length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
		if (length == 0)
			throw std::system_error(GetLastError(), std::system_category(), "Get system directory");
		if (length >= MAX_PATH)
			throw std::runtime_error("System directory path is too long");
		const std::wstring executable = std::wstring(systemDirectory) + L"\\reg.exe";
		for (const auto* name : {L"BagMRU", L"Bags"})
		{
			const std::wstring file = directory + L"\\" + name + L".reg";
			const std::wstring key = L"HKCU\\Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\" + std::wstring(name);
			std::wstring command = L"\"" + executable + L"\" export \"" + key + L"\" \"" + file + L"\" /y";
			STARTUPINFOW startup{};
			startup.cb = sizeof(startup);
			PROCESS_INFORMATION process{};
			if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
				CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
				throw std::system_error(GetLastError(), std::system_category(), "Start reg export");
			CloseHandle(process.hThread);
			const auto waitResult = WaitForSingleObject(process.hProcess, INFINITE);
			const auto waitError = waitResult == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE;
			DWORD exitCode = 0;
			const auto gotExitCode = waitResult == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &exitCode);
			const auto exitError = waitResult == WAIT_OBJECT_0 && !gotExitCode ? GetLastError() : ERROR_SUCCESS;
			CloseHandle(process.hProcess);
			if (waitResult != WAIT_OBJECT_0)
				throw std::system_error(waitError, std::system_category(), "Wait for reg export");
			if (!gotExitCode)
				throw std::system_error(exitError, std::system_category(), "Get reg export exit code");
			if (exitCode != 0)
				throw std::runtime_error(std::string(name == std::wstring(L"BagMRU") ? "BagMRU" : "Bags") +
					" reg export failed with exit code " + std::to_string(exitCode));

			const auto handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
				OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (handle == INVALID_HANDLE_VALUE)
				throw std::system_error(GetLastError(), std::system_category(), "Open exported backup");
			LARGE_INTEGER size{};
			const auto gotSize = GetFileSizeEx(handle, &size);
			const auto sizeError = gotSize ? ERROR_SUCCESS : GetLastError();
			char firstByte = 0;
			DWORD bytesRead = 0;
			const auto readOk = gotSize && size.QuadPart > 0 && ReadFile(handle, &firstByte, 1, &bytesRead, nullptr);
			const auto readError = gotSize && size.QuadPart > 0 && !readOk ? GetLastError() : ERROR_SUCCESS;
			CloseHandle(handle);
			if (!gotSize) throw std::system_error(sizeError, std::system_category(), "Check exported backup size");
			if (size.QuadPart == 0) throw std::runtime_error("Exported backup is empty");
			if (!readOk) throw std::system_error(readError, std::system_category(), "Read exported backup");
			if (bytesRead != 1) throw std::runtime_error("Could not read exported backup");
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

	std::vector<std::uint8_t> rewriteMruForRemoval(bool mruIsBinary,
		const std::vector<std::uint8_t>& mru, const std::vector<RawNumericEntry>& entries,
		const std::vector<std::wstring>& childNames, const std::vector<std::wstring>& removedNames)
	{
		const auto identifier = [](const std::wstring& name) {
			const auto id = number(name);
			if (!id || *id == 0xffffffffU || name != std::to_wstring(*id))
				throw std::invalid_argument("Noncanonical or invalid child identifier");
			return *id;
		};
		std::set<std::uint32_t> values, children, removed;
		for (const auto& entry : entries)
		{
			const auto id = identifier(entry.name);
			if (!values.insert(id).second || !entry.isBinary || !validItemList(entry.data))
				throw std::invalid_argument("Invalid or duplicate numeric value");
		}
		for (const auto& name : childNames)
			if (!children.insert(identifier(name)).second)
				throw std::invalid_argument("Duplicate child key");
		if (values != children)
			throw std::invalid_argument("Numeric values and child keys differ");
		for (const auto& name : removedNames)
		{
			const auto id = identifier(name);
			if (!children.contains(id) || !removed.insert(id).second)
				throw std::invalid_argument("Unknown or duplicate removal");
		}
		if (!mruIsBinary || mru.size() < 4 || mru.size() % 4 != 0)
			throw std::invalid_argument("Invalid MRUListEx type or length");
		std::set<std::uint32_t> order;
		std::vector<std::uint8_t> result;
		for (std::size_t offset = 0; offset < mru.size(); offset += 4)
		{
			const auto id = dword(mru.data() + offset);
			if (id == 0xffffffffU)
			{
				if (offset + 4 != mru.size() || order != values)
					throw std::invalid_argument("Invalid MRUListEx terminator or membership");
				result.insert(result.end(), mru.begin() + offset, mru.end());
				return result;
			}
			if (!values.contains(id) || !order.insert(id).second)
				throw std::invalid_argument("Invalid or duplicate MRUListEx identifier");
			if (!removed.contains(id))
				result.insert(result.end(), mru.begin() + offset, mru.begin() + offset + 4);
		}
		throw std::invalid_argument("MRUListEx has no terminator");
	}

	namespace
	{
		bool isPathWithin(const std::wstring& path, const std::wstring& ancestor)
		{
			return path == ancestor || (path.size() > ancestor.size() &&
				path.compare(0, ancestor.size(), ancestor) == 0 && path[ancestor.size()] == L'\\');
		}

		std::pair<std::wstring, std::wstring> splitRegistryPath(const std::wstring& path)
		{
			const auto separator = path.rfind(L'\\');
			if (separator == std::wstring::npos) return {L"", path};
			return {path.substr(0, separator), path.substr(separator + 1)};
		}

		std::uint32_t canonicalIdentifier(const std::wstring& text)
		{
			const auto id = number(text);
			if (!id || *id == 0xffffffffU || text != std::to_wstring(*id))
				throw std::invalid_argument("Noncanonical ShellBag identifier");
			return *id;
		}

		struct ValidatedSnapshot
		{
			std::map<std::uint32_t, std::set<std::wstring>> slotReferences;
			std::set<std::uint32_t> bagSlots;
		};

		ValidatedSnapshot validateRemovalSnapshot(const RegistrySnapshot& snapshot)
		{
			if (!snapshot.keys.contains(L"BagMRU") || !snapshot.keys.contains(L"Bags"))
				throw std::invalid_argument("Snapshot is missing a ShellBag root");

			for (const auto& [path, key] : snapshot.keys)
			{
				const bool inBagMru = isPathWithin(path, L"BagMRU");
				const bool inBags = isPathWithin(path, L"Bags");
				if (!inBagMru && !inBags)
					throw std::invalid_argument("Snapshot contains a key outside the ShellBag roots");
				if (path != L"BagMRU" && path != L"Bags")
				{
					const auto [parentPath, childName] = splitRegistryPath(path);
					const auto parent = snapshot.keys.find(parentPath);
					if (parent == snapshot.keys.end() || !parent->second.children.contains(childName))
						throw std::invalid_argument("Snapshot key hierarchy is inconsistent");
				}
				for (const auto& child : key.children)
					if (!snapshot.keys.contains(path + L"\\" + child))
						throw std::invalid_argument("Snapshot is missing an enumerated child key");
			}

			ValidatedSnapshot validated;
			for (const auto& child : snapshot.keys.at(L"Bags").children)
			{
				if (const auto id = number(child))
				{
					if (*id == 0xffffffffU || child != std::to_wstring(*id))
						throw std::invalid_argument("Noncanonical Bags slot name");
					validated.bagSlots.insert(*id);
				}
			}

			for (const auto& [path, key] : snapshot.keys)
			{
				if (!isPathWithin(path, L"BagMRU")) continue;
				std::set<std::uint32_t> childIds;
				for (const auto& child : key.children)
					if (!childIds.insert(canonicalIdentifier(child)).second)
						throw std::invalid_argument("Duplicate BagMRU child identifier");

				std::vector<RawNumericEntry> entries;
				std::set<std::uint32_t> entryIds;
				for (const auto& [name, value] : key.values)
				{
					if (name == L"NodeSlot")
					{
						if (value.type != REG_DWORD || value.data.size() != sizeof(std::uint32_t))
							throw std::invalid_argument("Invalid NodeSlot value");
						validated.slotReferences[dword(value.data.data())].insert(path);
					}
					else if (name == L"MRUListEx")
						continue;
					else if (path == L"BagMRU" && name == L"NodeSlots")
					{
						if (value.type != REG_BINARY)
							throw std::invalid_argument("Invalid NodeSlots value");
						continue;
					}
					else
					{
						const auto id = canonicalIdentifier(name);
						if (!entryIds.insert(id).second)
							throw std::invalid_argument("Duplicate BagMRU numeric value");
						entries.push_back({name, value.type == REG_BINARY, value.data});
					}
				}
				if (entryIds != childIds)
					throw std::invalid_argument("BagMRU numeric values and child keys differ");

				const auto mru = key.values.find(L"MRUListEx");
				if (mru == key.values.end())
				{
					if (!childIds.empty()) throw std::invalid_argument("BagMRU key is missing MRUListEx");
				}
				else
				{
					const std::vector<std::wstring> childNames(key.children.begin(), key.children.end());
					rewriteMruForRemoval(mru->second.type == REG_BINARY, mru->second.data,
						entries, childNames, {});
				}
			}

			for (const auto& [slot, references] : validated.slotReferences)
				if (!validated.bagSlots.contains(slot))
					throw std::invalid_argument("NodeSlot references a missing Bags key");
			return validated;
		}
	}

	RemovalPlan planSelectedRemoval(const RegistrySnapshot& snapshot,
		const std::vector<std::wstring>& selectedPaths)
	{
		const auto validated = validateRemovalSnapshot(snapshot);
		std::set<std::wstring> selected;
		for (const auto& path : selectedPaths)
			if (path == L"BagMRU" || !isPathWithin(path, L"BagMRU") ||
				!snapshot.keys.contains(path) || !selected.insert(path).second)
				throw std::invalid_argument("Invalid or duplicate selected BagMRU path");
		if (selected.empty()) throw std::invalid_argument("Empty removal selection");
		for (const auto& path : selected)
			for (const auto& [candidate, key] : snapshot.keys)
				if (candidate != path && isPathWithin(candidate, path) && !selected.contains(candidate))
					throw std::invalid_argument("Selected node has unselected descendants");

		RemovalPlan plan{snapshot, snapshot, {}, {}};
		plan.removedNodePaths.assign(selected.begin(), selected.end());
		std::map<std::wstring, std::vector<std::wstring>> boundaryChildren;
		for (const auto& path : selected)
		{
			const auto [parent, child] = splitRegistryPath(path);
			if (!selected.contains(parent)) boundaryChildren[parent].push_back(child);
		}

		for (const auto& [parentPath, removedNames] : boundaryChildren)
		{
			auto& parent = plan.after.keys.at(parentPath);
			auto& mru = parent.values.at(L"MRUListEx");
			std::vector<RawNumericEntry> entries;
			for (const auto& [name, value] : parent.values)
				if (name != L"NodeSlot" && name != L"MRUListEx" && name != L"NodeSlots")
					entries.push_back({name, value.type == REG_BINARY, value.data});
			const std::vector<std::wstring> childNames(parent.children.begin(), parent.children.end());
			mru.data = rewriteMruForRemoval(mru.type == REG_BINARY, mru.data,
				entries, childNames, removedNames);
			for (const auto& child : removedNames)
			{
				parent.children.erase(child);
				parent.values.erase(child);
			}
		}

		for (auto it = plan.after.keys.begin(); it != plan.after.keys.end();)
		{
			const bool remove = std::any_of(selected.begin(), selected.end(), [&](const auto& path) {
				return isPathWithin(it->first, path);
			});
			if (remove) it = plan.after.keys.erase(it);
			else ++it;
		}

		auto& bagmru = plan.after.keys.at(L"BagMRU");
		const auto nodeSlots = bagmru.values.find(L"NodeSlots");
		for (const auto& [slot, references] : validated.slotReferences)
		{
			if (!std::all_of(references.begin(), references.end(), [&](const auto& path) {
				return selected.contains(path);
			})) continue;
			const auto slotPath = L"Bags\\" + std::to_wstring(slot);
			for (auto it = plan.after.keys.begin(); it != plan.after.keys.end();)
			{
				if (isPathWithin(it->first, slotPath)) it = plan.after.keys.erase(it);
				else ++it;
			}
			plan.after.keys.at(L"Bags").children.erase(std::to_wstring(slot));
			plan.removedBagSlots.push_back(slot);
			// Mirror Explorer's EmptyNodeSlot: free the slot's byte but keep the
			// array length so the shell can reuse the capacity.
			if (nodeSlots != bagmru.values.end() && slot != 0 &&
				nodeSlots->second.data.size() >= slot)
				nodeSlots->second.data[slot - 1] = 0;
		}
		return plan;
	}

	RemovalPlan planOrphanedBagRemoval(const RegistrySnapshot& snapshot,
		const std::vector<std::uint32_t>& orphanedSlots)
	{
		const auto validated = validateRemovalSnapshot(snapshot);
		if (orphanedSlots.empty()) throw std::invalid_argument("At least one orphaned bag slot must be specified");
		std::set<std::uint32_t> requested;
		const auto& bagsChildren = snapshot.keys.at(L"Bags").children;
		for (const auto slot : orphanedSlots)
		{
			if (!requested.insert(slot).second)
				throw std::invalid_argument("Duplicate orphaned bag slot");
			if (!bagsChildren.contains(std::to_wstring(slot)))
				throw std::invalid_argument("Orphaned bag slot does not exist in snapshot");
			if (validated.slotReferences.contains(slot))
				throw std::invalid_argument("Bag slot is still referenced by a BagMRU node");
		}

		RemovalPlan plan{snapshot, snapshot, {}, {}};
		auto& bagmru = plan.after.keys.at(L"BagMRU");
		const auto nodeSlots = bagmru.values.find(L"NodeSlots");
		for (const auto slot : requested)
		{
			const auto slotName = std::to_wstring(slot);
			const auto slotPath = L"Bags\\" + slotName;
			for (auto it = plan.after.keys.begin(); it != plan.after.keys.end();)
			{
				if (isPathWithin(it->first, slotPath)) it = plan.after.keys.erase(it);
				else ++it;
			}
			plan.after.keys.at(L"Bags").children.erase(slotName);
			plan.removedBagSlots.push_back(slot);
			if (nodeSlots != bagmru.values.end() && slot != 0 &&
				nodeSlots->second.data.size() >= slot)
				nodeSlots->second.data[slot - 1] = 0;
		}
		return plan;
	}

	namespace
	{
		struct SyntheticKeyState
		{
			std::set<std::wstring> children;
			std::map<std::wstring, Value> values;
			bool operator==(const SyntheticKeyState&) const = default;
		};

		std::pair<std::wstring, std::wstring> splitSyntheticPath(const std::wstring& path)
		{
			const auto pos = path.rfind(L'\\');
			if (pos == std::wstring::npos) return {L"", path};
			return {path.substr(0, pos), path.substr(pos + 1)};
		}

		std::vector<std::uint8_t> syntheticDword(std::uint32_t value)
		{
			return {static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
				static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};
		}

		class SyntheticTransaction
		{
		public:
			SyntheticTransaction() : handle_(CreateTransaction(nullptr, nullptr, 0, 0, 0, 0, nullptr))
			{
				if (handle_ == INVALID_HANDLE_VALUE)
					throw std::system_error(GetLastError(), std::system_category(), "CreateTransaction");
			}
			~SyntheticTransaction() { if (!finished_) RollbackTransaction(handle_); CloseHandle(handle_); }
			HANDLE get() const { return handle_; }
			void commit()
			{
				if (!CommitTransaction(handle_))
					throw std::system_error(GetLastError(), std::system_category(), "CommitTransaction");
				finished_ = true;
			}
			void rollback()
			{
				if (!RollbackTransaction(handle_))
					throw std::system_error(GetLastError(), std::system_category(), "RollbackTransaction");
				finished_ = true;
			}
		private:
			HANDLE handle_;
			bool finished_ = false;
		};

		class SyntheticHandles
		{
		public:
			~SyntheticHandles() { for (const auto& [path, key] : keys) RegCloseKey(key); }
			std::map<std::wstring, HKEY> keys;
		};

		SyntheticKeyState readSyntheticKey(HKEY key)
		{
			SyntheticKeyState state;
			for (const auto& child : names(key, false)) state.children.insert(child);
			for (const auto& name : names(key, true))
			{
				const auto value = readValue(key, name);
				if (!value) throw std::runtime_error("Synthetic value changed during transaction");
				state.values.emplace(name, *value);
			}
			return state;
		}

		bool matchesSnapshot(HKEY key, const RegistryKeySnapshot& expected)
		{
			const auto actual = readSyntheticKey(key);
			if (actual.children != expected.children || actual.values.size() != expected.values.size()) return false;
			for (const auto& [name, value] : expected.values)
			{
				const auto it = actual.values.find(name);
				if (it == actual.values.end() || it->second.type != value.type || it->second.data != value.data)
					return false;
			}
			return true;
		}

		void validatePlan(const RemovalPlan& plan)
		{
			const auto verified = plan.removedNodePaths.empty() && !plan.removedBagSlots.empty()
				? planOrphanedBagRemoval(plan.before, plan.removedBagSlots)
				: planSelectedRemoval(plan.before, plan.removedNodePaths);
			if (verified.after != plan.after || verified.removedNodePaths != plan.removedNodePaths ||
				verified.removedBagSlots != plan.removedBagSlots)
				throw std::invalid_argument("Removal plan contents do not match its selection");
		}

		std::optional<RemovalPlan> applyTransactionalPlan(const std::wstring& rootPath, const RemovalPlan& plan,
			bool failBeforeCommit, const std::function<void()>& beforeCommit,
			bool skipChanged = false, std::vector<SkippedNode>* extraSkipped = nullptr)
		{
			SyntheticTransaction transaction;
			try
			{
				SyntheticHandles keys;
				HKEY root = nullptr;
				check(RegOpenKeyTransactedW(HKEY_CURRENT_USER, rootPath.c_str(), 0, KEY_ALL_ACCESS,
					&root, transaction.get(), nullptr), "Open ShellBag transaction root");
				keys.keys.emplace(L"", root);
				const auto rootBefore = readSyntheticKey(root);
				RegistrySnapshot current;
				std::vector<std::wstring> pending{L"BagMRU", L"Bags"};
				while (!pending.empty())
				{
					const auto path = std::move(pending.back());
					pending.pop_back();
					HKEY key = nullptr;
					const auto fullPath = rootPath + L"\\" + path;
					check(RegOpenKeyTransactedW(HKEY_CURRENT_USER, fullPath.c_str(), 0, KEY_ALL_ACCESS,
						&key, transaction.get(), nullptr), "Open ShellBag key in transaction");
					keys.keys.emplace(path, key);
					const auto state = readSyntheticKey(key);
					RegistryKeySnapshot snapshotKey;
					snapshotKey.children = state.children;
					for (const auto& [name, value] : state.values)
						snapshotKey.values.emplace(name, RegistryValueSnapshot{value.type, value.data});
					for (const auto& child : state.children) pending.push_back(path + L"\\" + child);
					current.keys.emplace(path, std::move(snapshotKey));
				}
				RemovalPlan rebased;
				if (skipChanged)
				{
					const auto skipResult = rebaseRemovalPlanSkippingChanged(plan, current);
					if (extraSkipped)
						extraSkipped->insert(extraSkipped->end(), skipResult.skippedNodes.begin(), skipResult.skippedNodes.end());
					if (!skipResult.plan.has_value())
					{
						transaction.rollback();
						return std::nullopt;
					}
					rebased = *skipResult.plan;
				}
				else
				{
					rebased = rebaseRemovalPlan(plan, current);
					for (const auto& path : plan.removedNodePaths)
					{
						const auto [parent, child] = splitRegistryPath(path);
						if (std::find(plan.removedNodePaths.begin(), plan.removedNodePaths.end(), parent) != plan.removedNodePaths.end()) continue;
						const auto& oldValues = plan.before.keys.at(parent).values;
						const auto& newValues = current.keys.at(parent).values;
						if (oldValues.at(L"MRUListEx") != newValues.at(L"MRUListEx"))
							throw std::runtime_error("A selected node's parent index changed after backup");
					}
				}

				constexpr wchar_t guard[] = L"__ShellBagCleanupTransactionGuard";
				const auto mustGuard = [&](const std::wstring& path) {
					if (path.empty() || isPathWithin(path, L"BagMRU") || path == L"Bags") return true;
					for (const auto slot : rebased.removedBagSlots)
						if (isPathWithin(path, L"Bags\\" + std::to_wstring(slot))) return true;
					return false;
				};
				for (const auto& [path, key] : keys.keys)
				{
					if (!mustGuard(path)) continue;
					const auto status = RegQueryValueExW(key, guard, nullptr, nullptr, nullptr, nullptr);
					if (status == ERROR_SUCCESS) throw std::runtime_error("Transaction guard value already exists");
					if (status != ERROR_FILE_NOT_FOUND) check(status, "Check transaction guard");
					check(RegSetValueExW(key, guard, 0, REG_BINARY, nullptr, 0), "Guard ShellBag key");
					check(RegDeleteValueW(key, guard), "Remove ShellBag transaction guard");
				}
				if (!(readSyntheticKey(root) == rootBefore)) throw std::runtime_error("ShellBag root changed during transaction");
				for (const auto& [path, state] : current.keys)
					if (mustGuard(path) && !matchesSnapshot(keys.keys.at(path), state))
						throw std::runtime_error("ShellBag registry changed during transaction");

				for (const auto& [path, after] : rebased.after.keys)
				{
					const auto& before = rebased.before.keys.at(path);
					const auto key = keys.keys.at(path);
					for (const auto& [name, value] : before.values)
						if (!after.values.contains(name)) check(RegDeleteValueW(key, name.c_str()), "Delete ShellBag value");
					for (const auto& [name, value] : after.values)
					{
						const auto it = before.values.find(name);
						if (it != before.values.end() && it->second == value) continue;
						if (value.data.size() > (std::numeric_limits<DWORD>::max)())
							throw std::length_error("ShellBag value too large");
						check(RegSetValueExW(key, name.c_str(), 0, value.type, value.data.data(),
							static_cast<DWORD>(value.data.size())), "Write ShellBag value");
					}
				}
				std::vector<std::wstring> removed;
				for (const auto& [path, state] : rebased.before.keys)
					if (!rebased.after.keys.contains(path)) removed.push_back(path);
				std::sort(removed.begin(), removed.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
				for (const auto& path : removed)
				{
					const auto [parent, child] = splitRegistryPath(path);
					check(RegDeleteKeyTransactedW(keys.keys.at(parent), child.c_str(), 0, 0,
						transaction.get(), nullptr), "Delete ShellBag key");
				}
				if (beforeCommit) beforeCommit();
				if (failBeforeCommit) throw std::runtime_error("Injected failure before synthetic commit");
				transaction.commit();
				return rebased;
			}
			catch (...)
			{
				const auto error = std::current_exception();
				try { transaction.rollback(); }
				catch (const std::exception& rollbackError)
				{
					try { std::rethrow_exception(error); }
					catch (const std::exception& originalError)
					{
						throw std::runtime_error(std::string("ShellBag transaction failed: ") + originalError.what() +
							"; rollback failed: " + rollbackError.what());
					}
				}
				std::rethrow_exception(error);
			}
		}
	}

	RemovalPlan rebaseRemovalPlan(const RemovalPlan& plan, const RegistrySnapshot& current)
	{
		validatePlan(plan);
		const auto requireSameKey = [&](const std::wstring& path) {
			const auto oldKey = plan.before.keys.find(path);
			const auto newKey = current.keys.find(path);
			if (oldKey == plan.before.keys.end() || newKey == current.keys.end() || oldKey->second != newKey->second)
				throw std::runtime_error("A selected node or its Bags slot changed since the scan");
		};
		for (const auto& selected : plan.removedNodePaths)
		{
			requireSameKey(selected);
			for (auto path = selected; path != L"BagMRU";)
			{
				const auto [parent, child] = splitRegistryPath(path);
				const auto oldParent = plan.before.keys.find(parent);
				const auto newParent = current.keys.find(parent);
				if (oldParent == plan.before.keys.end() || newParent == current.keys.end())
					throw std::runtime_error("A selected node's ancestor changed since the scan");
				const auto oldValue = oldParent->second.values.find(child);
				const auto newValue = newParent->second.values.find(child);
				if (oldValue == oldParent->second.values.end() || newValue == newParent->second.values.end() ||
					oldValue->second != newValue->second || !newParent->second.children.contains(child))
					throw std::runtime_error("A selected node's identity changed since the scan");
				path = parent;
			}
		}
		for (const auto slot : plan.removedBagSlots)
		{
			const auto slotPath = L"Bags\\" + std::to_wstring(slot);
			for (const auto& [path, key] : plan.before.keys)
				if (isPathWithin(path, slotPath)) requireSameKey(path);
		}
		if (plan.removedNodePaths.empty() && !plan.removedBagSlots.empty())
			return planOrphanedBagRemoval(current, plan.removedBagSlots);
		const auto rebased = planSelectedRemoval(current, plan.removedNodePaths);
		if (rebased.removedBagSlots != plan.removedBagSlots)
			throw std::runtime_error("The selected nodes' Bags slot references changed since the scan");
		return rebased;
	}

	SkipChangedRebaseResult rebaseRemovalPlanSkippingChanged(const RemovalPlan& plan,
		const RegistrySnapshot& current)
	{
		validatePlan(plan);
		std::map<std::wstring, std::wstring> skipped;
		const std::set<std::wstring> originalSelected(plan.removedNodePaths.begin(), plan.removedNodePaths.end());
		const std::set<std::uint32_t> originalSlots(plan.removedBagSlots.begin(), plan.removedBagSlots.end());

		const auto skipWithAncestors = [&](const std::wstring& startPath, const std::wstring& reason) {
			skipped.try_emplace(startPath, reason);
			for (auto path = startPath; path != L"BagMRU";)
			{
				const auto [parent, child] = splitRegistryPath(path);
				if (parent == L"BagMRU") break;
				if (originalSelected.contains(parent))
					skipped.try_emplace(parent, L"A descendant was skipped due to changes since the scan");
				path = parent;
			}
		};

		const auto keyChanged = [&](const std::wstring& path) {
			const auto oldKey = plan.before.keys.find(path);
			const auto newKey = current.keys.find(path);
			return oldKey == plan.before.keys.end() || newKey == current.keys.end() || oldKey->second != newKey->second;
		};

		for (const auto& selected : plan.removedNodePaths)
		{
			if (keyChanged(selected))
			{
				skipWithAncestors(selected, L"Node changed or disappeared since the scan");
				continue;
			}
			for (auto path = selected; path != L"BagMRU";)
			{
				const auto [parent, child] = splitRegistryPath(path);
				const auto oldParent = plan.before.keys.find(parent);
				const auto newParent = current.keys.find(parent);
				if (oldParent == plan.before.keys.end() || newParent == current.keys.end())
				{
					skipWithAncestors(selected, L"Ancestor changed or disappeared since the scan");
					break;
				}
				const auto oldValue = oldParent->second.values.find(child);
				const auto newValue = newParent->second.values.find(child);
				if (oldValue == oldParent->second.values.end() || newValue == newParent->second.values.end() ||
					oldValue->second != newValue->second || !newParent->second.children.contains(child))
				{
					skipWithAncestors(selected, L"Ancestor identity changed since the scan");
					break;
				}
				path = parent;
			}
		}

		std::set<std::uint32_t> changedSlots;
		for (const auto slot : plan.removedBagSlots)
		{
			const auto slotPath = L"Bags\\" + std::to_wstring(slot);
			for (const auto& [path, key] : plan.before.keys)
			{
				if (isPathWithin(path, slotPath) && keyChanged(path))
				{
					changedSlots.insert(slot);
					break;
				}
			}
		}
		if (!changedSlots.empty())
		{
			for (const auto& selected : plan.removedNodePaths)
			{
				if (skipped.contains(selected)) continue;
				const auto& values = plan.before.keys.at(selected).values;
				const auto slotValue = values.find(L"NodeSlot");
				if (slotValue != values.end() && slotValue->second.type == REG_DWORD && slotValue->second.data.size() == 4)
				{
					const auto slot = dword(slotValue->second.data.data());
					if (changedSlots.contains(slot))
						skipWithAncestors(selected, L"Associated Bags slot changed or disappeared since the scan");
				}
			}
		}

		while (true)
		{
			std::vector<std::wstring> remaining;
			std::set<std::wstring> remainingSet;
			for (const auto& selected : plan.removedNodePaths)
			{
				if (!skipped.contains(selected))
				{
					remaining.push_back(selected);
					remainingSet.insert(selected);
				}
			}

			if (remaining.empty())
			{
				std::vector<SkippedNode> skippedList;
				skippedList.reserve(skipped.size());
				for (const auto& [path, reason] : skipped)
					skippedList.push_back({path, reason});
				return {std::nullopt, std::move(skippedList)};
			}

			bool pruned = false;
			for (const auto& selected : remaining)
			{
				for (const auto& [path, key] : current.keys)
				{
					if (path != selected && isPathWithin(path, selected) && !remainingSet.contains(path))
					{
						skipWithAncestors(selected, L"A new descendant appeared since the scan");
						pruned = true;
						break;
					}
				}
			}
			if (pruned) continue;

			const auto rebased = planSelectedRemoval(current, remaining);
			for (const auto slot : rebased.removedBagSlots)
			{
				if (originalSlots.contains(slot)) continue;
				for (const auto& selected : remaining)
				{
					const auto& values = current.keys.at(selected).values;
					const auto slotValue = values.find(L"NodeSlot");
					if (slotValue != values.end() && slotValue->second.type == REG_DWORD &&
						slotValue->second.data.size() == 4 && dword(slotValue->second.data.data()) == slot)
					{
						skipWithAncestors(selected, L"Slot reference changed since the scan");
						pruned = true;
					}
				}
			}
			if (pruned) continue;

			std::vector<SkippedNode> skippedList;
			skippedList.reserve(skipped.size());
			for (const auto& [path, reason] : skipped)
				skippedList.push_back({path, reason});
			return {rebased, std::move(skippedList)};
		}
	}

	bool removalResultMatches(const RemovalPlan& plan, const RegistrySnapshot& current)
	{
		for (const auto& path : plan.removedNodePaths)
		{
			if (current.keys.contains(path)) return false;
			const auto [parent, child] = splitRegistryPath(path);
			const auto expectedParent = plan.after.keys.find(parent);
			if (expectedParent == plan.after.keys.end()) continue;
			const auto actualParent = current.keys.find(parent);
			if (actualParent == current.keys.end() || actualParent->second.children.contains(child) ||
				actualParent->second.values.contains(child)) return false;
			const auto expectedMru = expectedParent->second.values.find(L"MRUListEx");
			const auto actualMru = actualParent->second.values.find(L"MRUListEx");
			if (expectedMru == expectedParent->second.values.end() || actualMru == actualParent->second.values.end() ||
				expectedMru->second != actualMru->second) return false;
		}
		const auto bags = current.keys.find(L"Bags");
		if (bags == current.keys.end()) return false;
		for (const auto slot : plan.removedBagSlots)
		{
			const auto name = std::to_wstring(slot);
			if (bags->second.children.contains(name) || current.keys.contains(L"Bags\\" + name)) return false;
		}
		const auto afterBagmru = plan.after.keys.find(L"BagMRU");
		if (afterBagmru != plan.after.keys.end())
		{
			const auto expectedNodeSlots = afterBagmru->second.values.find(L"NodeSlots");
			if (expectedNodeSlots != afterBagmru->second.values.end())
			{
				const auto bagmru = current.keys.find(L"BagMRU");
				if (bagmru == current.keys.end()) return false;
				const auto actualNodeSlots = bagmru->second.values.find(L"NodeSlots");
				if (actualNodeSlots == bagmru->second.values.end() ||
					actualNodeSlots->second.type != expectedNodeSlots->second.type)
					return false;
				for (const auto slot : plan.removedBagSlots)
				{
					if (slot == 0 || expectedNodeSlots->second.data.size() < slot) continue;
					if (actualNodeSlots->second.data.size() < slot ||
						actualNodeSlots->second.data[slot - 1] != 0) return false;
				}
			}
		}
		return true;
	}

	struct SyntheticRegistryFixture::Impl
	{
		std::wstring rootName;
		std::map<std::wstring, SyntheticKeyState> expected;
		std::map<std::wstring, std::optional<std::uint32_t>> slots;
		SyntheticHandles original;
		bool used = false;
	};

	SyntheticRegistryFixture::SyntheticRegistryFixture(const std::wstring& rootName,
		const std::vector<SyntheticNode>& nodes, const std::vector<SyntheticBag>& bags,
		const std::optional<std::vector<std::uint8_t>>& nodeSlots) : impl_(std::make_unique<Impl>())
	{
		impl_->rootName = rootName;
		constexpr std::wstring_view prefix = L"ShellBagCoreSynthetic-";
		if (!rootName.starts_with(prefix) || rootName.size() != prefix.size() + 32 ||
			!std::all_of(rootName.begin() + prefix.size(), rootName.end(), [](wchar_t c) {
				return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
			}))
			throw std::invalid_argument("Invalid synthetic root name");
		if (nodes.empty() || nodes.size() > 10000 || bags.size() > 10000)
			throw std::invalid_argument("Invalid synthetic fixture size");

		auto& expected = impl_->expected;
		expected[L""].children = {L"BagMRU", L"Bags"};
		expected[L"BagMRU"];
		expected[L"Bags"];
		std::map<std::wstring, const SyntheticNode*> byPath;
		for (const auto& node : nodes)
		{
			if (!byPath.emplace(node.path, &node).second ||
				(node.path != L"BagMRU" && !node.path.starts_with(L"BagMRU\\")))
				throw std::invalid_argument("Invalid or duplicate synthetic node path");
			expected[node.path];
			impl_->slots.emplace(node.path, node.slot);
		}
		if (!byPath.contains(L"BagMRU") || !byPath.at(L"BagMRU")->itemData.empty())
			throw std::invalid_argument("Synthetic root missing or has item data");
		std::set<std::uint32_t> bagIds;
		for (const auto& bag : bags)
		{
			if (!bagIds.insert(bag.slot).second) throw std::invalid_argument("Duplicate synthetic slot");
			const auto name = std::to_wstring(bag.slot);
			expected[L"Bags"].children.insert(name);
			const auto bagPath = L"Bags\\" + name;
			expected[bagPath].values.emplace(L"Payload", Value{REG_BINARY, bag.payload});
			for (const auto& [relativePath, payload] : bag.subkeys)
			{
				const auto [relativeParent, child] = splitSyntheticPath(relativePath);
				const auto parent = relativeParent.empty() ? bagPath : bagPath + L"\\" + relativeParent;
				if (relativePath.empty() || relativePath.front() == L'\\' || child.empty() ||
					!expected.contains(parent))
					throw std::invalid_argument("Invalid synthetic bag subkey hierarchy");
				expected.at(parent).children.insert(child);
				expected[parent + L"\\" + child].values.emplace(L"Payload", Value{REG_BINARY, payload});
			}
		}
		std::set<std::uint32_t> referenced;
		for (const auto& [path, node] : byPath)
		{
			if (node->slot)
			{
				if (!bagIds.contains(*node->slot)) throw std::invalid_argument("Missing synthetic bag");
				referenced.insert(*node->slot);
				expected[path].values.emplace(L"NodeSlot", Value{REG_DWORD, syntheticDword(*node->slot)});
			}
			if (path == L"BagMRU") continue;
			const auto [parent, name] = splitSyntheticPath(path);
			const auto id = number(name);
			if (!byPath.contains(parent) || !id || *id == 0xffffffffU || name != std::to_wstring(*id) ||
				!validItemList(node->itemData))
				throw std::invalid_argument("Invalid synthetic node or parent");
			expected[parent].children.insert(name);
			expected[parent].values.emplace(name, Value{REG_BINARY, node->itemData});
		}
		if (referenced != bagIds) throw std::invalid_argument("Unreferenced synthetic bag");
		if (nodeSlots) expected[L"BagMRU"].values.emplace(L"NodeSlots", Value{REG_BINARY, *nodeSlots});
		for (const auto& [path, node] : byPath)
		{
			std::vector<std::uint8_t> mru;
			for (const auto& name : node->mruOrder)
			{
				const auto id = number(name);
				if (!id || name != std::to_wstring(*id) || *id == 0xffffffffU)
					throw std::invalid_argument("Invalid synthetic MRU identifier");
				const auto bytes = syntheticDword(*id);
				mru.insert(mru.end(), bytes.begin(), bytes.end());
			}
			mru.insert(mru.end(), 4, 0xff);
			std::vector<RawNumericEntry> entries;
			for (const auto& child : expected[path].children)
				entries.push_back({child, true, expected[path].values.at(child).data});
			const std::vector<std::wstring> children(expected[path].children.begin(), expected[path].children.end());
			rewriteMruForRemoval(true, mru, entries, children, {});
			expected[path].values.emplace(L"MRUListEx", Value{REG_BINARY, std::move(mru)});
		}
		for (const auto& [path, state] : expected)
			for (const auto& [name, value] : state.values)
				if (value.data.size() > (std::numeric_limits<DWORD>::max)())
					throw std::length_error("Synthetic registry value too large");

		HKEY root = nullptr;
		DWORD disposition = 0;
		check(RegCreateKeyExW(HKEY_CURRENT_USER, rootName.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
			KEY_ALL_ACCESS, nullptr, &root, &disposition), "Create synthetic root");
		if (disposition != REG_CREATED_NEW_KEY)
		{
			RegCloseKey(root);
			throw std::invalid_argument("Synthetic root already exists");
		}
		impl_->original.keys.emplace(L"", root);
		for (const auto& [path, state] : expected)
		{
			if (!path.empty())
			{
				const auto [parent, name] = splitSyntheticPath(path);
				HKEY key = nullptr;
				check(RegCreateKeyExW(impl_->original.keys.at(parent), name.c_str(), 0, nullptr,
					REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, nullptr, &key, &disposition), "Create synthetic key");
				if (disposition != REG_CREATED_NEW_KEY)
				{
					RegCloseKey(key);
					throw std::runtime_error("Synthetic key unexpectedly exists");
				}
				impl_->original.keys.emplace(path, key);
			}
			for (const auto& [name, value] : state.values)
				check(RegSetValueExW(impl_->original.keys.at(path), name.c_str(), 0, value.type,
					value.data.data(), static_cast<DWORD>(value.data.size())), "Set synthetic value");
		}
	}

	SyntheticRegistryFixture::~SyntheticRegistryFixture() = default;

	void SyntheticRegistryFixture::deleteSelected(const std::vector<std::wstring>& paths, bool failBeforeCommit,
		const std::function<void()>& beforeCommit)
	{
		if (impl_->used) throw std::logic_error("Synthetic fixture is single-use");
		std::set<std::wstring> selected;
		for (const auto& path : paths)
			if (path == L"BagMRU" || !impl_->slots.contains(path) || !selected.insert(path).second)
				throw std::invalid_argument("Invalid synthetic selection");
		if (selected.empty()) throw std::invalid_argument("Empty synthetic selection");
		for (const auto& path : selected)
			for (const auto& child : impl_->expected.at(path).children)
				if (!selected.contains(path + L"\\" + child))
					throw std::invalid_argument("Selected node has unselected descendants");

		std::map<std::wstring, std::vector<std::wstring>> removals;
		for (const auto& path : selected)
		{
			const auto [parent, child] = splitSyntheticPath(path);
			removals[parent].push_back(child);
		}
		std::map<std::wstring, std::vector<std::uint8_t>> rewritten;
		for (const auto& [parent, removed] : removals)
		{
			const auto& state = impl_->expected.at(parent);
			std::vector<RawNumericEntry> entries;
			for (const auto& child : state.children)
				entries.push_back({child, true, state.values.at(child).data});
			const std::vector<std::wstring> children(state.children.begin(), state.children.end());
			const auto& mru = state.values.at(L"MRUListEx");
			rewritten[parent] = rewriteMruForRemoval(mru.type == REG_BINARY, mru.data, entries, children, removed);
		}
		std::set<std::uint32_t> removableSlots, retainedSlots;
		for (const auto& [path, slot] : impl_->slots)
			if (slot) (selected.contains(path) ? removableSlots : retainedSlots).insert(*slot);
		for (auto slot : retainedSlots) removableSlots.erase(slot);

		SyntheticTransaction transaction;
		try
		{
			SyntheticHandles keys;
			for (const auto& [path, original] : impl_->original.keys)
			{
				HKEY key = nullptr;
				check(RegOpenKeyTransactedW(original, L"", 0, KEY_ALL_ACCESS, &key, transaction.get(), nullptr),
					"Open synthetic key in transaction");
				keys.keys.emplace(path, key);
				if (!(readSyntheticKey(key) == impl_->expected.at(path)))
					throw std::runtime_error("Synthetic registry conflict");
			}
			// Enlist every inspected key for writes before rechecking the snapshot.
			constexpr wchar_t guard[] = L"__SyntheticTransactionGuard";
			for (const auto& [path, key] : keys.keys)
			{
				check(RegSetValueExW(key, guard, 0, REG_BINARY, nullptr, 0), "Guard synthetic key");
				check(RegDeleteValueW(key, guard), "Remove synthetic guard");
			}
			for (const auto& [path, key] : keys.keys)
				if (!(readSyntheticKey(key) == impl_->expected.at(path)))
					throw std::runtime_error("Synthetic registry conflict after enlistment");

			for (const auto& [parent, removed] : removals)
			{
				const auto key = keys.keys.at(parent);
				const auto& mru = rewritten.at(parent);
				check(RegSetValueExW(key, L"MRUListEx", 0, REG_BINARY, mru.data(), static_cast<DWORD>(mru.size())),
					"Write synthetic MRU");
				for (const auto& name : removed) check(RegDeleteValueW(key, name.c_str()), "Delete synthetic item value");
			}
			std::vector<std::wstring> ordered(selected.begin(), selected.end());
			std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
			for (const auto& path : ordered)
			{
				const auto [parent, child] = splitSyntheticPath(path);
				check(RegDeleteKeyTransactedW(keys.keys.at(parent), child.c_str(), 0, 0, transaction.get(), nullptr),
					"Delete synthetic node");
			}
			std::vector<std::wstring> bagKeys;
			for (const auto slot : removableSlots)
			{
				const auto bagPath = L"Bags\\" + std::to_wstring(slot);
				for (const auto& [path, state] : impl_->expected)
					if (isPathWithin(path, bagPath)) bagKeys.push_back(path);
			}
			std::sort(bagKeys.begin(), bagKeys.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
			for (const auto& path : bagKeys)
			{
				const auto [parent, child] = splitSyntheticPath(path);
				check(RegDeleteKeyTransactedW(keys.keys.at(parent), child.c_str(), 0, 0,
					transaction.get(), nullptr), "Delete synthetic bag key");
			}
			if (beforeCommit) beforeCommit();
			if (failBeforeCommit) throw std::runtime_error("Injected failure before synthetic commit");
			transaction.commit();
			impl_->used = true;
		}
		catch (...)
		{
			const auto error = std::current_exception();
			try { transaction.rollback(); }
			catch (const std::exception& rollbackError)
			{
				impl_->used = true;
				try { std::rethrow_exception(error); }
				catch (const std::exception& originalError)
				{
					throw std::runtime_error(std::string("Synthetic operation failed: ") + originalError.what() +
						"; rollback failed: " + rollbackError.what());
				}
			}
			std::rethrow_exception(error);
		}
	}

	void SyntheticRegistryFixture::applyPlan(const RemovalPlan& plan,
		bool failBeforeCommit, const std::function<void()>& beforeCommit)
	{
		if (impl_->used) throw std::logic_error("Synthetic fixture is single-use");
		const auto captureFixture = [&] {
			RegistrySnapshot snapshot;
			HKEY root = nullptr;
			check(RegOpenKeyExW(HKEY_CURRENT_USER, impl_->rootName.c_str(), 0, KEY_READ, &root),
				"Open synthetic fixture for plan verification");
			try
			{
				const auto rootChildren = names(root, false);
				if (std::set<std::wstring>(rootChildren.begin(), rootChildren.end()) !=
					std::set<std::wstring>{L"BagMRU", L"Bags"} || !names(root, true).empty())
					throw std::runtime_error("Synthetic registry conflict at fixture root");
				const auto readTree = [&](auto&& self, HKEY key, const std::wstring& path) -> void {
					RegistryKeySnapshot state;
					const auto children = names(key, false);
					state.children.insert(children.begin(), children.end());
					for (const auto& valueName : names(key, true))
					{
						const auto value = readValue(key, valueName);
						if (!value) throw std::runtime_error("Synthetic value changed during plan verification");
						if (!state.values.emplace(valueName, RegistryValueSnapshot{value->type, value->data}).second)
							throw std::runtime_error("Duplicate synthetic value during plan verification");
					}
					if (!snapshot.keys.emplace(path, std::move(state)).second)
						throw std::runtime_error("Duplicate synthetic key during plan verification");
					for (const auto& child : children)
					{
						HKEY childKey = nullptr;
						check(RegOpenKeyExW(key, child.c_str(), 0, KEY_READ, &childKey),
							"Open synthetic child for plan verification");
						try { self(self, childKey, path + L"\\" + child); }
						catch (...) { RegCloseKey(childKey); throw; }
						RegCloseKey(childKey);
					}
				};
				for (const auto& child : rootChildren)
				{
					HKEY childKey = nullptr;
					check(RegOpenKeyExW(root, child.c_str(), 0, KEY_READ, &childKey),
						"Open synthetic root child for plan verification");
					try { readTree(readTree, childKey, child); }
					catch (...) { RegCloseKey(childKey); throw; }
					RegCloseKey(childKey);
				}
			}
			catch (...) { RegCloseKey(root); throw; }
			RegCloseKey(root);
			return snapshot;
		};

		const auto currentPlan = rebaseRemovalPlan(plan, captureFixture());
		applyTransactionalPlan(impl_->rootName, currentPlan, failBeforeCommit, beforeCommit);
		impl_->used = true;
		if (!removalResultMatches(currentPlan, captureFixture()))
			throw std::runtime_error("Synthetic registry differs from the committed removal plan");
	}

	SelectionPreview previewSelection(const ScanResult& scan, const std::vector<std::wstring>& selectedPaths)
	{
		SelectionPreview preview;
		preview.diagnosticCount = scan.diagnostics.size();
		std::map<std::wstring, const Node*> nodes;
		std::map<std::uint32_t, std::vector<std::wstring>> slotReferences;
		for (const auto& node : scan.nodes)
		{
			if (!nodes.emplace(node.registryPath, &node).second)
				throw std::invalid_argument("Duplicate registry path in scan");
			if (node.slot) slotReferences[*node.slot].push_back(node.registryPath);
		}

		std::map<std::wstring, std::size_t> selected;
		for (const auto& path : selectedPaths)
		{
			const auto node = nodes.find(path);
			if (path == L"BagMRU" || node == nodes.end() || !selected.emplace(path, preview.items.size()).second)
				throw std::invalid_argument("Invalid or duplicate selected registry path");
			preview.items.push_back({*node->second, {}, {}});
		}

		for (const auto& node : scan.nodes)
		{
			if (selected.contains(node.registryPath)) continue;
			auto separator = node.registryPath.rfind(L'\\');
			while (separator != std::wstring::npos)
			{
				const auto ancestor = selected.find(node.registryPath.substr(0, separator));
				if (ancestor != selected.end())
					preview.items[ancestor->second].unselectedDescendants.push_back(node.registryPath);
				if (separator == 0) break;
				separator = node.registryPath.rfind(L'\\', separator - 1);
			}
		}
		for (auto& item : preview.items)
		{
			if (!item.node.slot) continue;
			for (const auto& path : slotReferences.at(*item.node.slot))
				if (!selected.contains(path)) item.unselectedSlotReferences.push_back(path);
		}
		return preview;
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
		std::wstring shellRoot(shellPath);
		if (!shellRoot.empty() && shellRoot.back() == L'\\') shellRoot.pop_back();
		Key shellKey(shellRoot);
		if (const auto bagMruSize = readValue(shellKey.get(), L"BagMRU Size"))
		{
			if (bagMruSize->type == REG_DWORD && bagMruSize->data.size() == 4)
				result.bagMruSize = dword(bagMruSize->data.data());
			else
				diagnostic(result, L"Shell\\BagMRU Size", L"Invalid BagMRU Size type or length");
		}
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
			{
				result.orphanedBagSlots.push_back(id);
				diagnostic(result, L"Bags\\" + std::to_wstring(id), L"Bag has no matching NodeSlot",
					Diagnostic::Severity::Warning);
			}
		return result;
	}

	RegistrySnapshot captureCurrentUserSnapshot()
	{
		RegistrySnapshot snapshot;
		std::vector<std::pair<std::wstring, std::wstring>> pending;
		for (const auto* root : {L"BagMRU", L"Bags"})
			pending.emplace_back(root, std::wstring(shellPath) + root);

		while (!pending.empty())
		{
			auto [relativePath, registryPath] = std::move(pending.back());
			pending.pop_back();
			Key key(registryPath);
			RegistryKeySnapshot keySnapshot;
			for (const auto& name : names(key.get(), true))
			{
				const auto value = readValue(key.get(), name);
				if (!value)
					throw std::system_error(ERROR_FILE_NOT_FOUND, std::system_category(),
						"Registry value changed during snapshot");
				if (!keySnapshot.values.emplace(name, RegistryValueSnapshot{value->type, value->data}).second)
					throw std::runtime_error("Duplicate registry value name during snapshot");
			}
			for (const auto& child : names(key.get(), false))
			{
				if (!keySnapshot.children.insert(child).second)
					throw std::runtime_error("Duplicate registry subkey name during snapshot");
				pending.emplace_back(relativePath + L"\\" + child, registryPath + L"\\" + child);
			}
			if (!snapshot.keys.emplace(std::move(relativePath), std::move(keySnapshot)).second)
				throw std::runtime_error("Duplicate registry path during snapshot");
		}
		return snapshot;
	}

	ApplyRemovalResult applyCurrentUserRemoval(const RemovalPlan& plan, bool skipChanged)
	{
		RemovalPlan currentPlan;
		std::vector<SkippedNode> skippedNodes;
		if (skipChanged)
		{
			const auto rebased = rebaseRemovalPlanSkippingChanged(plan, captureCurrentUserSnapshot());
			if (!rebased.plan.has_value())
				return {{}, {}, rebased.skippedNodes};
			currentPlan = *rebased.plan;
			skippedNodes = rebased.skippedNodes;
		}
		else
		{
			(void)rebaseRemovalPlan(plan, captureCurrentUserSnapshot());
			currentPlan = rebaseRemovalPlan(plan, captureCurrentUserSnapshot());
		}

		const std::wstring rootPath(shellPath, std::size(shellPath) - 2);
		const auto committedPlan = applyTransactionalPlan(rootPath, currentPlan, false, {}, skipChanged, &skippedNodes);
		if (!committedPlan.has_value())
			return {{}, {}, std::move(skippedNodes)};
		try
		{
			if (!removalResultMatches(*committedPlan, captureCurrentUserSnapshot()))
				throw std::runtime_error("the committed registry differs from the removal plan");
		}
		catch (const std::exception& error)
		{
			throw std::runtime_error(std::string("Removal committed but post-commit verification failed: ") + error.what());
		}
		return {committedPlan->removedNodePaths, committedPlan->removedBagSlots, std::move(skippedNodes)};
	}
}
