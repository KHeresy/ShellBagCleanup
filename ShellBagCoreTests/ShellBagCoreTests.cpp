#include "..\ShellBagCore\ShellBagCore.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cstdint>
#include <exception>
#include <iostream>
#include <string_view>
#include <vector>

namespace
{
	int failures = 0;

	void checkItem(const char* name, const std::vector<std::uint8_t>& data, bool expected)
	{
		if (ShellBagCore::isValidShellItemList(data) != expected)
		{
			std::cerr << "FAIL: " << name << '\n';
			++failures;
		}
	}

	void checkProbe(const char* name, const std::wstring& path, ShellBagCore::FolderProbeStatus expected)
	{
		const auto result = ShellBagCore::probeFolder(path);
		if (result.status != expected)
		{
			std::cerr << "FAIL: " << name << " (status " << static_cast<int>(result.status)
				<< ", Windows error " << result.errorCode << ")\n";
			++failures;
		}
	}

	void testFolderProbe()
	{
		using Status = ShellBagCore::FolderProbeStatus;
		checkProbe("empty path", L"", Status::UnsupportedPath);
		checkProbe("network path", L"\\\\server\\share\\folder", Status::UnsupportedPath);
		checkProbe("relative path", L"C:folder", Status::UnsupportedPath);
		checkProbe("invalid path", L"C:\\missing\\bad?name", Status::UnsupportedPath);
		checkProbe("reserved device", L"C:\\missing\\CON.txt", Status::UnsupportedPath);
		checkProbe("dot path", L"C:\\missing\\..\\folder", Status::UnsupportedPath);

		wchar_t temp[MAX_PATH]{};
		wchar_t unique[MAX_PATH]{};
		const auto length = GetTempPathW(MAX_PATH, temp);
		if (length == 0 || length >= MAX_PATH || !GetTempFileNameW(temp, L"sbc", 0, unique))
		{
			std::cerr << "FAIL: create temporary test path: " << GetLastError() << '\n';
			++failures;
			return;
		}
		if (!DeleteFileW(unique) || !CreateDirectoryW(unique, nullptr))
		{
			std::cerr << "FAIL: create temporary test directory: " << GetLastError() << '\n';
			++failures;
			return;
		}
		const std::wstring root(unique);
		const auto file = root + L"\\file";
		const auto handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (handle == INVALID_HANDLE_VALUE)
		{
			std::cerr << "FAIL: create test file: " << GetLastError() << '\n';
			++failures;
		}
		else
		{
			CloseHandle(handle);
			checkProbe("existing directory", root, Status::Exists);
			checkProbe("missing directory", root + L"\\missing", Status::Missing);
			checkProbe("missing parent", root + L"\\missing\\child", Status::Missing);
			checkProbe("file instead of directory", file, Status::NotDirectory);
			checkProbe("file as parent", file + L"\\child", Status::NotDirectory);
			const auto link = root + L"\\link";
			if (CreateSymbolicLinkW(link.c_str(), (root + L"\\missing").c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2))
			{
				checkProbe("dangling directory link", link, Status::ReparsePoint);
				checkProbe("directory link parent", link + L"\\child", Status::ReparsePoint);
				if (!RemoveDirectoryW(link.c_str())) { std::cerr << "FAIL: remove test link\n"; ++failures; }
			}
			else std::cout << "SKIP: symbolic link test (Windows error " << GetLastError() << ")\n";
			if (!DeleteFileW(file.c_str())) { std::cerr << "FAIL: remove test file\n"; ++failures; }
		}
		if (!RemoveDirectoryW(root.c_str())) { std::cerr << "FAIL: remove test directory\n"; ++failures; }
	}
}

int main(int argc, char* argv[])
{
	checkItem("one item", {4, 0, 42, 43, 0, 0}, true);
	checkItem("multiple items", {3, 0, 42, 4, 0, 43, 44, 0, 0}, true);
	checkItem("empty buffer", {}, false);
	checkItem("empty list", {0, 0}, false);
	checkItem("one byte", {1}, false);
	checkItem("short item", {1, 0, 0, 0}, false);
	checkItem("truncated item", {4, 0, 42}, false);
	checkItem("missing terminator", {3, 0, 42}, false);
	checkItem("partial terminator", {3, 0, 42, 0}, false);
	checkItem("extra data after terminator", {3, 0, 42, 0, 0, 5}, false);
	testFolderProbe();

	if (argc == 2 && std::string_view(argv[1]) == "--live")
	{
		try
		{
			const auto result = ShellBagCore::scanCurrentUser();
			if (result.nodes.empty() || result.nodes.front().registryPath != L"BagMRU")
			{
				std::cerr << "FAIL: live scan has no root node\n";
				++failures;
			}
			std::size_t resolvedPaths = 0;
			std::size_t shellNames = 0;
			std::size_t nonFileSystemItems = 0;
			std::size_t fileSystemPathFailures = 0;
			std::size_t shellInfoFailures = 0;
			for (const auto& node : result.nodes)
			{
				const bool isResolved = node.pathStatus == ShellBagCore::Node::PathStatus::Resolved;
				if (isResolved != node.folderPath.has_value())
				{
					std::cerr << "FAIL: path status and path value disagree\n";
					++failures;
				}
				if (isResolved) ++resolvedPaths;
				if (node.shellDisplayName) ++shellNames;
				switch (node.pathStatus)
				{
				case ShellBagCore::Node::PathStatus::NonFileSystem:
					++nonFileSystemItems;
					break;
				case ShellBagCore::Node::PathStatus::FileSystemPathUnavailable:
					++fileSystemPathFailures;
					break;
				case ShellBagCore::Node::PathStatus::ShellInfoUnavailable:
					++shellInfoFailures;
					break;
				default:
					break;
				}
			}
			if (resolvedPaths == 0)
			{
				std::cerr << "FAIL: live scan resolved no filesystem paths\n";
				++failures;
			}
			std::cout << "Live scan: " << result.nodes.size() << " nodes, " << result.bagCount
				<< " numeric Bags, " << resolvedPaths << " filesystem paths, " << shellNames << " Shell names, "
				<< nonFileSystemItems << " non-filesystem items, " << fileSystemPathFailures
				<< " filesystem path conversion failures, " << shellInfoFailures << " Shell detail failures, "
				<< result.diagnostics.size() << " diagnostics\n";
		}
		catch (const std::exception& e)
		{
			std::cerr << "FAIL: live scan: " << e.what() << '\n';
			++failures;
		}
	}
	else if (argc != 1)
	{
		std::cerr << "Usage: ShellBagCoreTests [--live]\n";
		return 2;
	}

	if (failures != 0) return 1;
	std::cout << "All checks passed\n";
	return 0;
}
