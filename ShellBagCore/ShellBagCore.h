#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ShellBagCore
{
	struct Diagnostic
	{
		std::wstring location;
		std::wstring message;
	};

	struct Node
	{
		std::wstring registryPath;
		std::optional<std::uint32_t> slot;
		std::optional<std::wstring> folderPath;
		std::optional<std::wstring> shellDisplayName;
		enum class PathStatus
		{
			Resolved,
			NonFileSystem,
			FileSystemPathUnavailable,
			ShellInfoUnavailable,
			InvalidItemList,
			MissingItemData,
			ParentUnresolved
		} pathStatus = PathStatus::ParentUnresolved;
	};

	struct ScanResult
	{
		std::vector<Node> nodes;
		std::size_t bagCount = 0;
		std::vector<Diagnostic> diagnostics;
	};

	bool isValidShellItemList(const std::vector<std::uint8_t>& data);

	// Throws std::system_error if the registry cannot be read completely.
	ScanResult scanCurrentUser();
}
