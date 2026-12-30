#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ShellBagCore
{
	struct Diagnostic
	{
		enum class Severity
		{
			Warning,
			Error
		};
		std::wstring location;
		std::wstring message;
		Severity severity = Severity::Error;
	};

	struct RegistryValueSnapshot
	{
		std::uint32_t type;
		std::vector<std::uint8_t> data;
		bool operator==(const RegistryValueSnapshot&) const = default;
	};

	struct RegistryKeySnapshot
	{
		std::set<std::wstring> children;
		std::map<std::wstring, RegistryValueSnapshot> values;
		bool operator==(const RegistryKeySnapshot&) const = default;
	};

	struct RegistrySnapshot
	{
		std::map<std::wstring, RegistryKeySnapshot> keys;
		bool operator==(const RegistrySnapshot&) const = default;
	};

	// Captures exact value types/data and child names under both ShellBag roots.
	// This read-only traversal is not an atomic registry snapshot.
	RegistrySnapshot captureCurrentUserSnapshot();

	struct RemovalPlan
	{
		RegistrySnapshot before;
		RegistrySnapshot after;
		std::vector<std::wstring> removedNodePaths;
		std::vector<std::uint32_t> removedBagSlots;
	};

	// Purely plans changes against a complete raw snapshot. Rejects inconsistent,
	// unknown, malformed, or partially selected data. Clears the NodeSlots byte of
	// each removed slot (Explorer's EmptyNodeSlot behavior) while keeping the array
	// length. Does not write the registry.
	// Callers must separately validate the selection's intended folder criteria.
	RemovalPlan planSelectedRemoval(const RegistrySnapshot& snapshot,
		const std::vector<std::wstring>& selectedPaths);
	// Purely plans removal of unreferenced numeric Bags\<slot> keys (clearing their
	// NodeSlots bytes when present). Rejects any slot referenced by BagMRU.
	RemovalPlan planOrphanedBagRemoval(const RegistrySnapshot& snapshot,
		const std::vector<std::uint32_t>& orphanedSlots);

	struct SkippedNode
	{
		std::wstring registryPath;
		std::wstring reason;
	};

	struct SkipChangedRebaseResult
	{
		std::optional<RemovalPlan> plan;
		std::vector<SkippedNode> skippedNodes;
	};

	struct ApplyRemovalResult
	{
		std::vector<std::wstring> removedNodePaths;
		std::vector<std::uint32_t> removedBagSlots;
		std::vector<SkippedNode> skippedNodes;
	};
	// Replans against current data while preserving selected identities and contents,
	// and the set and contents of slots scheduled for deletion; cleared NodeSlots
	// bytes are recomputed from current data.
	RemovalPlan rebaseRemovalPlan(const RemovalPlan& plan, const RegistrySnapshot& current);
	// Like rebaseRemovalPlan, but skips selected nodes whose identity, contents,
	// ancestors, or Bags slot changed since plan.before (along with affected ancestors
	// and nodes whose slot reference changed). Returns nullopt plan if nothing remains.
	SkipChangedRebaseResult rebaseRemovalPlanSkippingChanged(const RemovalPlan& plan,
		const RegistrySnapshot& current);
	// Checks the affected keys, parent indices, and cleared NodeSlots bytes after a
	// successful commit.
	bool removalResultMatches(const RemovalPlan& plan, const RegistrySnapshot& current);
	// Applies the validated plan in a registry transaction without creating a backup.
	// When skipChanged is true, changed selected nodes are skipped before applying the
	// remaining safe subset. Users may optionally export .reg backups separately. A
	// post-commit verification failure may mean changes committed.
	ApplyRemovalResult applyCurrentUserRemoval(const RemovalPlan& plan, bool skipChanged = false);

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
		std::optional<std::uint32_t> bagMruSize;
		std::vector<std::uint32_t> orphanedBagSlots;
		std::vector<Diagnostic> diagnostics;
	};

	struct SelectionPreviewItem
	{
		Node node;
		std::vector<std::wstring> unselectedDescendants;
		std::vector<std::wstring> unselectedSlotReferences;
	};

	struct SelectionPreview
	{
		std::vector<SelectionPreviewItem> items;
		std::size_t diagnosticCount = 0;
	};

	// Analyses the supplied scan only; does not read or modify the registry.
	// Rejects root, duplicate and unknown selections.
	SelectionPreview previewSelection(const ScanResult& scan, const std::vector<std::wstring>& selectedPaths);

	struct RawNumericEntry
	{
		std::wstring name;
		bool isBinary;
		std::vector<std::uint8_t> data;
	};

	// Pure validation and transformation of a single parent's numeric entries and
	// MRUListEx. The caller must supply all numeric values and all child key names.
	// Rejects inconsistent or noncanonical data. This is not a deletion plan and
	// does not validate descendants, slots, unknown values, or live registry state.
	std::vector<std::uint8_t> rewriteMruForRemoval(bool mruIsBinary,
		const std::vector<std::uint8_t>& mru, const std::vector<RawNumericEntry>& entries,
		const std::vector<std::wstring>& childNames, const std::vector<std::wstring>& removedNames);

	struct SyntheticNode
	{
		std::wstring path;
		std::optional<std::uint32_t> slot;
		std::vector<std::uint8_t> itemData;
		std::vector<std::wstring> mruOrder;
	};

	struct SyntheticBag
	{
		std::uint32_t slot;
		std::vector<std::uint8_t> payload;
		std::map<std::wstring, std::vector<std::uint8_t>> subkeys;
	};

	// Experimental fixture only: creates a NEW direct HKCU child named
	// ShellBagCoreSynthetic-<32 lowercase hex digits>. It cannot attach to an
	// existing root or real Explorer data. It creates a closed-schema fixture;
	// initialization is not transactional and may leave a partial root on error.
	// The caller owns cleanup. Not thread-safe, not a production deletion API,
	// and provides no verified backup.
	class SyntheticRegistryFixture
	{
	public:
		SyntheticRegistryFixture(const std::wstring& rootName, const std::vector<SyntheticNode>& nodes,
			const std::vector<SyntheticBag>& bags,
			const std::optional<std::vector<std::uint8_t>>& nodeSlots = std::nullopt);
		~SyntheticRegistryFixture();
		SyntheticRegistryFixture(const SyntheticRegistryFixture&) = delete;
		SyntheticRegistryFixture& operator=(const SyntheticRegistryFixture&) = delete;
		// All requested nodes and their descendants must be selected. Paths are
		// relative to the fixture root. Throws on conflict or failed transaction.
		// The failure switch and hook are solely for testing atomic rollback and
		// conflicting writes. A failed fixture construction can leave a partial root.
		void deleteSelected(const std::vector<std::wstring>& paths, bool failBeforeCommit = false,
			const std::function<void()>& beforeCommit = {});
		// Synthetic-only end-to-end path: validates and applies the plan transactionally.
		void applyPlan(const RemovalPlan& plan, bool failBeforeCommit = false,
			const std::function<void()>& beforeCommit = {});
	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};

	enum class FolderProbeStatus
	{
		Exists,
		Missing,
		UnsupportedPath,
		ReparsePoint,
		NotDirectory,
		Error
	};

	struct FolderProbeResult
	{
		FolderProbeStatus status;
		std::uint32_t errorCode = 0;
	};

	FolderProbeResult probeFolder(const std::wstring& path);
	bool isValidShellItemList(const std::vector<std::uint8_t>& data);

	// Creates directory and exports both complete subtrees; directory must not exist.
	// Throws on failure; a partial backup may remain in the directory.
	void exportCurrentUserBackup(const std::wstring& directory);

	// Throws std::system_error if the registry cannot be read completely.
	ScanResult scanCurrentUser();
}
