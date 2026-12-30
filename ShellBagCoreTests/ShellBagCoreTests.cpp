#include "..\ShellBagCore\ShellBagCore.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace
{
	int failures = 0;

	struct TestValue
	{
		DWORD type;
		std::vector<std::uint8_t> data;
		bool operator==(const TestValue&) const = default;
	};
	struct TestKey
	{
		std::set<std::wstring> children;
		std::map<std::wstring, TestValue> values;
		bool operator==(const TestKey&) const = default;
	};

	void registryCheck(LSTATUS status, const char* operation)
	{
		if (status != ERROR_SUCCESS) throw std::system_error(status, std::system_category(), operation);
	}

	void readTestTree(HKEY key, const std::wstring& path, std::map<std::wstring, TestKey>& snapshot)
	{
		DWORD childCount = 0, maxChild = 0, valueCount = 0, maxName = 0, maxData = 0;
		registryCheck(RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &childCount, &maxChild, nullptr,
			&valueCount, &maxName, &maxData, nullptr, nullptr), "Query test key");
		TestKey state;
		std::vector<wchar_t> name(static_cast<std::size_t>(std::max(maxChild, maxName)) + 2);
		for (DWORD i = 0; i < valueCount; ++i)
		{
			DWORD length = static_cast<DWORD>(name.size()), size = maxData, type = 0;
			std::vector<std::uint8_t> data(size);
			registryCheck(RegEnumValueW(key, i, name.data(), &length, nullptr, &type, data.data(), &size), "Enumerate test value");
			data.resize(size);
			state.values.emplace(std::wstring(name.data(), length), TestValue{type, std::move(data)});
		}
		for (DWORD i = 0; i < childCount; ++i)
		{
			DWORD length = static_cast<DWORD>(name.size());
			registryCheck(RegEnumKeyExW(key, i, name.data(), &length, nullptr, nullptr, nullptr, nullptr), "Enumerate test key");
			state.children.emplace(name.data(), length);
		}
		for (const auto& child : state.children)
		{
			HKEY childKey = nullptr;
			registryCheck(RegOpenKeyExW(key, child.c_str(), 0, KEY_READ, &childKey), "Open test child");
			try { readTestTree(childKey, path.empty() ? child : path + L"\\" + child, snapshot); }
			catch (...) { RegCloseKey(childKey); throw; }
			RegCloseKey(childKey);
		}
		snapshot.emplace(path, std::move(state));
	}

	std::map<std::wstring, TestKey> testSnapshot(const std::wstring& root)
	{
		HKEY key = nullptr;
		registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, root.c_str(), 0, KEY_READ, &key), "Open test root");
		std::map<std::wstring, TestKey> snapshot;
		try { readTestTree(key, L"", snapshot); }
		catch (...) { RegCloseKey(key); throw; }
		RegCloseKey(key);
		return snapshot;
	}

	ShellBagCore::RegistrySnapshot coreSnapshot(const std::map<std::wstring, TestKey>& snapshot)
	{
		ShellBagCore::RegistrySnapshot result;
		for (const auto& [path, testKey] : snapshot)
		{
			if (path.empty()) continue;
			ShellBagCore::RegistryKeySnapshot key;
			key.children = testKey.children;
			for (const auto& [name, value] : testKey.values)
				key.values.emplace(name, ShellBagCore::RegistryValueSnapshot{value.type, value.data});
			result.keys.emplace(path, std::move(key));
		}
		return result;
	}

	void testSyntheticTransaction()
	{
		using namespace ShellBagCore;
		GUID guid{};
		if (FAILED(CoCreateGuid(&guid))) throw std::runtime_error("Create test GUID failed");
		const wchar_t hex[] = L"0123456789abcdef";
		std::wstring root = L"ShellBagCoreSynthetic-";
		for (const auto byte : std::vector<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&guid),
			reinterpret_cast<const std::uint8_t*>(&guid) + sizeof(guid)))
		{
			root += hex[byte >> 4];
			root += hex[byte & 15];
		}
		const std::vector<std::uint8_t> item{3, 0, 42, 0, 0};
		const std::vector<SyntheticNode> nodes{
			{L"BagMRU", std::nullopt, {}, {L"2", L"0", L"1"}},
			{L"BagMRU\\0", 5, item, {L"3"}},
			{L"BagMRU\\0\\3", 6, item, {}},
			{L"BagMRU\\1", 5, item, {}},
			{L"BagMRU\\2", 7, item, {}}
		};
		const std::vector<SyntheticBag> bags{
			{5, {5}, {{L"Shell", {50}}}},
			{6, {6}, {{L"Shell", {60}}, {L"Shell\\Details", {61}}}},
			{7, {7}, {}}
		};
		std::vector<std::wstring> created;
		const auto removeOwnedRoot = [](const std::wstring& ownedRoot) {
			HKEY key = nullptr;
			const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, ownedRoot.c_str(), 0, KEY_ALL_ACCESS, &key);
			if (opened != ERROR_SUCCESS) return false;
			const auto status = RegDeleteTreeW(key, nullptr);
			RegCloseKey(key);
			return status == ERROR_SUCCESS && RegDeleteKeyW(HKEY_CURRENT_USER, ownedRoot.c_str()) == ERROR_SUCCESS;
		};
		try
		{
			{
				SyntheticRegistryFixture fixture(root, nodes, bags, std::vector<std::uint8_t>{9, 8, 7, 6, 5, 4, 3});
				created.push_back(root);
				const auto original = testSnapshot(root);
				try
				{
					SyntheticRegistryFixture duplicate(root, nodes, bags);
					std::cerr << "FAIL: existing synthetic root accepted\n";
					++failures;
				}
				catch (const std::invalid_argument&) {}
				auto invalidNodes = nodes;
				invalidNodes[0].mruOrder = {L"9"};
				try
				{
					SyntheticRegistryFixture invalid(root, invalidNodes, bags);
					std::cerr << "FAIL: inconsistent synthetic MRU accepted\n";
					++failures;
				}
				catch (const std::invalid_argument& e)
				{
					if (std::string(e.what()).find("MRUListEx") == std::string::npos)
					{ std::cerr << "FAIL: unexpected inconsistent fixture error\n"; ++failures; }
				}
				try
				{
					SyntheticRegistryFixture outside(L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell", nodes, bags);
					std::cerr << "FAIL: non-synthetic root accepted\n";
					++failures;
				}
				catch (const std::invalid_argument&) {}
				if (testSnapshot(root) != original) { std::cerr << "FAIL: root validation changed fixture\n"; ++failures; }
				const auto rejects = [&](const char* name, const std::vector<std::wstring>& selected,
					bool inject = false, const char* expectedError = "Invalid synthetic selection") {
					const auto before = testSnapshot(root);
					try { fixture.deleteSelected(selected, inject); std::cerr << "FAIL: synthetic accepted " << name << '\n'; ++failures; }
					catch (const std::exception& e)
					{
						if (std::string(e.what()).find(expectedError) == std::string::npos)
						{ std::cerr << "FAIL: unexpected error for " << name << ": " << e.what() << '\n'; ++failures; }
					}
					if (testSnapshot(root) != before) { std::cerr << "FAIL: synthetic changed state after " << name << '\n'; ++failures; }
				};
				rejects("root", {L"BagMRU"});
				rejects("unchecked descendant", {L"BagMRU\\0"}, false, "unselected descendants");
				rejects("duplicate", {L"BagMRU\\1", L"BagMRU\\1"});
				rejects("unknown selection", {L"BagMRU\\99"});
				rejects("injected failure", {L"BagMRU\\0", L"BagMRU\\0\\3"}, true, "Injected failure");

				HKEY key = nullptr;
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU\\1").c_str(), 0,
					KEY_SET_VALUE, &key), "Open conflict test key");
				const BYTE unknown = 42;
				const auto setStatus = RegSetValueExW(key, L"Unknown", 0, REG_BINARY, &unknown, 1);
				RegCloseKey(key);
				registryCheck(setStatus, "Insert unknown test value");
				rejects("unknown data conflict", {L"BagMRU\\0", L"BagMRU\\0\\3"}, false, "Synthetic registry conflict");
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU\\1").c_str(), 0,
					KEY_SET_VALUE, &key), "Reopen conflict test key");
				const auto deleteStatus = RegDeleteValueW(key, L"Unknown");
				RegCloseKey(key);
				registryCheck(deleteStatus, "Remove unknown test value");
				HKEY unknownKey = nullptr;
				DWORD disposition = 0;
				registryCheck(RegCreateKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU\\1\\Unknown").c_str(), 0, nullptr,
					REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, nullptr, &unknownKey, &disposition), "Create unknown test subkey");
				RegCloseKey(unknownKey);
				if (disposition != REG_CREATED_NEW_KEY) throw std::runtime_error("Unknown test key was not newly created");
				rejects("unknown subkey conflict", {L"BagMRU\\0", L"BagMRU\\0\\3"}, false, "Synthetic registry conflict");
				registryCheck(RegDeleteKeyW(HKEY_CURRENT_USER, (root + L"\\BagMRU\\1\\Unknown").c_str()), "Remove unknown test subkey");
				if (testSnapshot(root) != original) { std::cerr << "FAIL: test fixture restoration\n"; ++failures; }
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU").c_str(), 0,
					KEY_SET_VALUE, &key), "Open MRU conflict test key");
				const BYTE broken[] = {0, 0, 0, 0};
				const auto changed = RegSetValueExW(key, L"MRUListEx", 0, REG_BINARY, broken, sizeof(broken));
				RegCloseKey(key);
				registryCheck(changed, "Change test MRU");
				rejects("changed MRU conflict", {L"BagMRU\\0", L"BagMRU\\0\\3"}, false, "Synthetic registry conflict");
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU").c_str(), 0,
					KEY_SET_VALUE, &key), "Reopen MRU conflict test key");
				const auto& savedMru = original.at(L"BagMRU").values.at(L"MRUListEx").data;
				const auto restored = RegSetValueExW(key, L"MRUListEx", 0, REG_BINARY, savedMru.data(), static_cast<DWORD>(savedMru.size()));
				RegCloseKey(key);
				registryCheck(restored, "Restore test MRU");

				const auto plan = planSelectedRemoval(coreSnapshot(original),
					{L"BagMRU\\0", L"BagMRU\\0\\3"});
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU\\1").c_str(), 0,
					KEY_SET_VALUE, &key), "Open stale plan test key");
				const auto staleWrite = RegSetValueExW(key, L"StalePlanTest", 0, REG_BINARY, &unknown, 1);
				RegCloseKey(key);
				registryCheck(staleWrite, "Change fixture after planning");
				const auto staleState = testSnapshot(root);
				try
				{
					fixture.applyPlan(plan);
					std::cerr << "FAIL: planned synthetic apply accepted stale state\n";
					++failures;
				}
				catch (const std::invalid_argument&) {}
				if (testSnapshot(root) != staleState)
				{ std::cerr << "FAIL: stale plan changed state\n"; ++failures; }
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU\\1").c_str(), 0,
					KEY_SET_VALUE, &key), "Reopen stale plan test key");
				const auto staleDelete = RegDeleteValueW(key, L"StalePlanTest");
				RegCloseKey(key);
				registryCheck(staleDelete, "Restore fixture after stale plan test");
				auto tamperedPlan = plan;
				tamperedPlan.after.keys.at(L"BagMRU").values.at(L"NodeSlots").data[0] ^= 1;
				try
				{
					fixture.applyPlan(tamperedPlan);
					std::cerr << "FAIL: planned synthetic apply accepted a tampered plan\n";
					++failures;
				}
				catch (const std::invalid_argument&) {}
				if (testSnapshot(root) != original)
				{ std::cerr << "FAIL: invalid plan changed fixture\n"; ++failures; }
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\Bags\\6").c_str(), 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &key),
					"Open guard collision test key");
				const auto guardSet = RegSetValueExW(key, L"__ShellBagCleanupTransactionGuard", 0, REG_BINARY, &unknown, 1);
				RegCloseKey(key);
				registryCheck(guardSet, "Create guard collision");
				const auto guardState = testSnapshot(root);
				const auto guardPlan = planSelectedRemoval(coreSnapshot(guardState), {L"BagMRU\\0", L"BagMRU\\0\\3"});
				try
				{
					fixture.applyPlan(guardPlan);
					std::cerr << "FAIL: planned synthetic apply accepted a guard collision\n";
					++failures;
				}
				catch (const std::runtime_error& error)
				{
					if (std::string(error.what()).find("Transaction guard value already exists") == std::string::npos) throw;
				}
				if (testSnapshot(root) != guardState)
				{ std::cerr << "FAIL: guard collision changed the fixture\n"; ++failures; }
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\Bags\\6").c_str(), 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &key),
					"Reopen guard collision test key");
				BYTE savedGuard = 0;
				DWORD guardType = 0, guardSize = sizeof(savedGuard);
				const auto guardRead = RegQueryValueExW(key, L"__ShellBagCleanupTransactionGuard", nullptr, &guardType, &savedGuard, &guardSize);
				const auto guardDelete = RegDeleteValueW(key, L"__ShellBagCleanupTransactionGuard");
				RegCloseKey(key);
				registryCheck(guardRead, "Read guard collision");
				registryCheck(guardDelete, "Remove guard collision");
				if (guardType != REG_BINARY || guardSize != 1 || savedGuard != unknown)
				{ std::cerr << "FAIL: guard collision value was changed\n"; ++failures; }
				try
				{
					fixture.applyPlan(plan, true);
					std::cerr << "FAIL: planned synthetic apply ignored injected failure\n";
					++failures;
				}
				catch (const std::system_error&) { throw; }
				catch (const std::runtime_error& error)
				{
					if (std::string(error.what()).find("Injected failure") == std::string::npos) throw;
				}
				if (testSnapshot(root) != original)
				{ std::cerr << "FAIL: planned synthetic rollback\n"; ++failures; }
				fixture.applyPlan(plan);
				const auto after = testSnapshot(root);
				auto exact = original;
				exact.erase(L"BagMRU\\0");
				exact.erase(L"BagMRU\\0\\3");
				exact.erase(L"Bags\\6");
				exact.erase(L"Bags\\6\\Shell");
				exact.erase(L"Bags\\6\\Shell\\Details");
				exact.at(L"BagMRU").children.erase(L"0");
				exact.at(L"BagMRU").values.erase(L"0");
				exact.at(L"BagMRU").values.at(L"MRUListEx").data = {2, 0, 0, 0, 1, 0, 0, 0, 255, 255, 255, 255};
				exact.at(L"BagMRU").values.at(L"NodeSlots").data = {9, 8, 7, 6, 5, 0, 3};
				exact.at(L"Bags").children.erase(L"6");
				const auto& parent = after.at(L"BagMRU");
				if (after != exact || coreSnapshot(after) != plan.after || after.contains(L"BagMRU\\0") || after.contains(L"BagMRU\\0\\3") ||
					!after.contains(L"BagMRU\\1") || !after.contains(L"BagMRU\\2") ||
					!after.contains(L"Bags\\5") || after.contains(L"Bags\\6") || !after.contains(L"Bags\\7") ||
					parent.values.contains(L"0") || parent.values.at(L"1") != original.at(L"BagMRU").values.at(L"1") ||
					parent.values.at(L"NodeSlots").data != std::vector<std::uint8_t>{9, 8, 7, 6, 5, 0, 3} ||
					parent.values.at(L"MRUListEx").data != std::vector<std::uint8_t>{2, 0, 0, 0, 1, 0, 0, 0, 255, 255, 255, 255} ||
					after.at(L"BagMRU\\1") != original.at(L"BagMRU\\1") ||
					after.at(L"Bags\\5") != original.at(L"Bags\\5"))
				{
					std::cerr << "FAIL: synthetic committed state\n";
					++failures;
				}
				try { fixture.deleteSelected({L"BagMRU\\1"}); std::cerr << "FAIL: fixture reused\n"; ++failures; }
				catch (const std::logic_error&) {}
				if (testSnapshot(root) != after) { std::cerr << "FAIL: reused fixture changed state\n"; ++failures; }
			}
			if (!removeOwnedRoot(root)) throw std::runtime_error("Remove first owned synthetic fixture failed");
			created.clear();
			{
				SyntheticRegistryFixture fixture(root, nodes, bags, std::vector<std::uint8_t>{9, 8, 7, 6, 5, 4, 3});
				created.push_back(root);
				const auto original = coreSnapshot(testSnapshot(root));
				const auto plan = planSelectedRemoval(original, {L"BagMRU\\0", L"BagMRU\\0\\3"});
				HKEY key = nullptr;
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU").c_str(), 0, KEY_SET_VALUE, &key), "Open rebase MRU");
				const BYTE mru[] = {1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255};
				const auto mruStatus = RegSetValueExW(key, L"MRUListEx", 0, REG_BINARY, mru, sizeof(mru));
				RegCloseKey(key);
				registryCheck(mruStatus, "Change unrelated parent order");
				registryCheck(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\Bags\\7").c_str(), 0, KEY_SET_VALUE, &key), "Open unrelated Bags key");
				const BYTE value = 42;
				const auto valueStatus = RegSetValueExW(key, L"Unrelated", 0, REG_BINARY, &value, 1);
				RegCloseKey(key);
				registryCheck(valueStatus, "Change unrelated Bags key");
				const auto before = coreSnapshot(testSnapshot(root));
				const auto expected = rebaseRemovalPlan(plan, before);
				fixture.applyPlan(plan);
				if (coreSnapshot(testSnapshot(root)) != expected.after)
				{ std::cerr << "FAIL: rebased transaction did not preserve unrelated changes\n"; ++failures; }
			}
			if (!removeOwnedRoot(root)) throw std::runtime_error("Remove rebased synthetic fixture failed");
			created.clear();
			{
				SyntheticRegistryFixture fixture(root, nodes, bags, std::vector<std::uint8_t>{9, 8, 7, 6, 5, 4, 3});
				created.push_back(root);
				const auto original = coreSnapshot(testSnapshot(root));
				const auto plan = planSelectedRemoval(original, {L"BagMRU\\0", L"BagMRU\\0\\3"});
				const auto done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
				if (!done) throw std::system_error(GetLastError(), std::system_category(), "Create unrelated write event");
				std::thread writer;
				LSTATUS writerStatus = ERROR_GEN_FAILURE;
				DWORD waitStatus = WAIT_FAILED;
				try
				{
					fixture.applyPlan(plan, false, [&] {
						writer = std::thread([&] {
							HKEY key = nullptr;
							writerStatus = RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\Bags\\7").c_str(), 0, KEY_SET_VALUE, &key);
							if (writerStatus == ERROR_SUCCESS)
							{
								const BYTE value = 99;
								writerStatus = RegSetValueExW(key, L"Concurrent", 0, REG_BINARY, &value, 1);
								RegCloseKey(key);
							}
							SetEvent(done);
						});
						waitStatus = WaitForSingleObject(done, 1000);
					});
				}
				catch (...)
				{
					if (writer.joinable()) writer.join();
					CloseHandle(done);
					throw;
				}
				if (writer.joinable()) writer.join();
				CloseHandle(done);
				auto expected = plan.after;
				expected.keys.at(L"Bags\\7").values.emplace(L"Concurrent", RegistryValueSnapshot{REG_BINARY, {99}});
				if (waitStatus != WAIT_OBJECT_0 || writerStatus != ERROR_SUCCESS ||
					coreSnapshot(testSnapshot(root)) != expected)
				{ std::cerr << "FAIL: concurrent unrelated Bags write was blocked or lost\n"; ++failures; }
			}
			if (!removeOwnedRoot(root)) throw std::runtime_error("Remove unrelated-write synthetic fixture failed");
			created.clear();
			{
				SyntheticRegistryFixture fixture(root, nodes, bags, std::vector<std::uint8_t>{9, 8, 7, 6, 5, 4, 3});
				created.push_back(root);
				const auto original = testSnapshot(root);
				const auto done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
				if (!done) throw std::system_error(GetLastError(), std::system_category(), "Create conflict event");
				std::thread writer;
				LSTATUS writerStatus = ERROR_GEN_FAILURE;
				bool started = false;
				bool finishedBeforeCommit = false;
				DWORD waitStatus = WAIT_FAILED;
				bool committed = false;
				try
				{
					const auto plan = planSelectedRemoval(coreSnapshot(original), {L"BagMRU\\0", L"BagMRU\\0\\3"});
					fixture.applyPlan(plan, false, [&] {
						writer = std::thread([&] {
							HKEY key = nullptr;
							writerStatus = RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\BagMRU\\1").c_str(), 0, KEY_SET_VALUE, &key);
							if (writerStatus == ERROR_SUCCESS)
							{
								const DWORD value = 6;
								writerStatus = RegSetValueExW(key, L"NodeSlot", 0, REG_DWORD,
									reinterpret_cast<const BYTE*>(&value), sizeof(value));
								RegCloseKey(key);
							}
							SetEvent(done);
						});
						started = true;
						waitStatus = WaitForSingleObject(done, 1000);
						finishedBeforeCommit = waitStatus == WAIT_OBJECT_0;
					});
					committed = true;
				}
				catch (const std::system_error& e)
				{
					std::cout << "Concurrent transaction error: " << e.what() << " (" << e.code().value() << ")\n";
					if (e.code().value() != ERROR_TRANSACTIONAL_CONFLICT && e.code().value() != ERROR_TRANSACTION_ALREADY_ABORTED)
					{ std::cerr << "FAIL: unexpected concurrent transaction error\n"; ++failures; }
				}
				catch (const std::exception& e)
				{
					std::cerr << "FAIL: unexpected concurrent transaction error: " << e.what() << '\n';
					++failures;
				}
				if (writer.joinable()) writer.join();
				CloseHandle(done);
				std::cout << "Concurrent write: Windows status " << writerStatus << ", completed before commit attempt "
					<< finishedBeforeCommit << ", transaction committed " << committed << '\n';
				if (!started)
				{ std::cerr << "FAIL: concurrent test writer was not started\n"; ++failures; }
				if (started && waitStatus != WAIT_OBJECT_0 && waitStatus != WAIT_TIMEOUT)
				{ std::cerr << "FAIL: concurrent test wait failed\n"; ++failures; }
				if (writerStatus != ERROR_SUCCESS && writerStatus != ERROR_TRANSACTIONAL_CONFLICT)
				{ std::cerr << "FAIL: unexpected concurrent writer status " << writerStatus << '\n'; ++failures; }
				if (finishedBeforeCommit && writerStatus == ERROR_SUCCESS && committed)
				{ std::cerr << "FAIL: committed despite a concurrent registry write\n"; ++failures; }
				auto expected = original;
				if (committed)
				{
					expected.erase(L"BagMRU\\0");
					expected.erase(L"BagMRU\\0\\3");
					expected.erase(L"Bags\\6");
					expected.erase(L"Bags\\6\\Shell");
					expected.erase(L"Bags\\6\\Shell\\Details");
					expected.at(L"BagMRU").children.erase(L"0");
					expected.at(L"BagMRU").values.erase(L"0");
					expected.at(L"BagMRU").values.at(L"MRUListEx").data = {2, 0, 0, 0, 1, 0, 0, 0, 255, 255, 255, 255};
					expected.at(L"BagMRU").values.at(L"NodeSlots").data = {9, 8, 7, 6, 5, 0, 3};
					expected.at(L"Bags").children.erase(L"6");
				}
				if (writerStatus == ERROR_SUCCESS)
					expected.at(L"BagMRU\\1").values.at(L"NodeSlot") = TestValue{REG_DWORD, {6, 0, 0, 0}};
				if (testSnapshot(root) != expected)
				{ std::cerr << "FAIL: concurrent transaction lost or partially changed data\n"; ++failures; }
			}
		}
		catch (const std::exception& e)
		{
			std::cerr << "FAIL: synthetic transaction: " << e.what() << '\n';
			if (created.empty())
				std::wcerr << L"A partial synthetic root may remain at HKCU\\" << root
					<< L"; verify ownership before removing it.\n";
			++failures;
		}
		for (const auto& ownedRoot : created)
			if (!removeOwnedRoot(ownedRoot)) { std::cerr << "FAIL: remove owned synthetic key\n"; ++failures; }
	}

	void checkItem(const char* name, const std::vector<std::uint8_t>& data, bool expected)
	{
		if (ShellBagCore::isValidShellItemList(data) != expected)
		{
			std::cerr << "FAIL: " << name << '\n';
			++failures;
		}
	}

	void testMruRewrite()
	{
		using namespace ShellBagCore;
		const std::vector<std::uint8_t> item{3, 0, 42, 0, 0};
		const std::vector<RawNumericEntry> entries{{L"0", true, item}, {L"2", true, item},
			{L"10", true, item}};
		const std::vector<std::wstring> children{L"0", L"2", L"10"};
		const std::vector<std::uint8_t> mru{10, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0,
			255, 255, 255, 255};
		const auto rewrite = [&](bool binary, const std::vector<std::uint8_t>& bytes,
			const std::vector<RawNumericEntry>& values, const std::vector<std::wstring>& keys,
			const std::vector<std::wstring>& removed) {
			return rewriteMruForRemoval(binary, bytes, values, keys, removed);
		};
		if (rewrite(true, mru, entries, children, {L"0"}) !=
			std::vector<std::uint8_t>{10, 0, 0, 0, 2, 0, 0, 0, 255, 255, 255, 255} ||
			rewrite(true, mru, entries, children, {}) != mru ||
			rewrite(true, mru, entries, children, {L"0", L"2", L"10"}) !=
			std::vector<std::uint8_t>{255, 255, 255, 255})
		{
			std::cerr << "FAIL: MRU rewrite ordering or terminator\n";
			++failures;
		}
		const auto rejects = [&](const char* name, bool binary, const std::vector<std::uint8_t>& bytes,
			const std::vector<RawNumericEntry>& values, const std::vector<std::wstring>& keys,
			const std::vector<std::wstring>& removed) {
			try
			{
				rewrite(binary, bytes, values, keys, removed);
				std::cerr << "FAIL: MRU rewrite accepted " << name << '\n';
				++failures;
			}
			catch (const std::invalid_argument&) {}
		};
		rejects("wrong MRU type", false, mru, entries, children, {});
		rejects("empty MRU", true, {}, entries, children, {});
		rejects("partial MRU", true, {0}, entries, children, {});
		rejects("missing terminator", true, {10, 0, 0, 0}, entries, children, {});
		rejects("trailing data", true, {255, 255, 255, 255, 0, 0, 0, 0}, {}, {}, {});
		rejects("duplicate MRU id", true, {0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255}, entries, children, {});
		rejects("unknown MRU id", true, {9, 0, 0, 0, 255, 255, 255, 255}, entries, children, {});
		rejects("omitted MRU id", true, {0, 0, 0, 0, 255, 255, 255, 255}, entries, children, {});
		rejects("missing child", true, mru, entries, {L"0", L"2"}, {});
		rejects("unknown child", true, mru, entries, {L"0", L"2", L"10", L"extra"}, {});
		rejects("duplicate child", true, mru, entries, {L"0", L"2", L"10", L"0"}, {});
		rejects("noncanonical value", true, mru, {{L"00", true, item}}, {L"0"}, {});
		rejects("reserved id", true, mru, {{L"4294967295", true, item}}, {L"4294967295"}, {});
		rejects("overflow id", true, mru, {{L"4294967296", true, item}}, {}, {});
		rejects("duplicate value", true, mru, {{L"0", true, item}, {L"0", true, item}}, children, {});
		rejects("wrong value type", true, mru, {{L"0", false, item}}, {L"0"}, {});
		rejects("malformed item", true, mru, {{L"0", true, {0, 0}}}, {L"0"}, {});
		rejects("unknown removal", true, mru, entries, children, {L"1"});
		rejects("duplicate removal", true, mru, entries, children, {L"0", L"0"});
		rejects("noncanonical removal", true, mru, entries, children, {L"00"});
	}

	void testSelectionPreview()
	{
		using namespace ShellBagCore;
		ScanResult scan;
		scan.nodes = {
			{L"BagMRU", 1}, {L"BagMRU\\1", 2}, {L"BagMRU\\1\\0", 3},
			{L"BagMRU\\1\\0\\0", 4}, {L"BagMRU\\1\\1", 2}, {L"BagMRU\\10", 5}
		};
		scan.diagnostics.push_back({L"BagMRU", L"test diagnostic"});
		const auto preview = previewSelection(scan, {L"BagMRU\\1", L"BagMRU\\1\\0"});
		if (preview.items.size() != 2 || preview.diagnosticCount != 1 ||
			preview.items[0].node.registryPath != L"BagMRU\\1" ||
			preview.items[0].unselectedDescendants != std::vector<std::wstring>{L"BagMRU\\1\\0\\0", L"BagMRU\\1\\1"} ||
			preview.items[0].unselectedSlotReferences != std::vector<std::wstring>{L"BagMRU\\1\\1"} ||
			preview.items[1].unselectedDescendants != std::vector<std::wstring>{L"BagMRU\\1\\0\\0"} ||
			!preview.items[1].unselectedSlotReferences.empty())
		{
			std::cerr << "FAIL: selection preview descendants and shared slot\n";
			++failures;
		}
		const auto allSelected = previewSelection(scan, {L"BagMRU\\1", L"BagMRU\\1\\0",
			L"BagMRU\\1\\0\\0", L"BagMRU\\1\\1"});
		if (!allSelected.items[0].unselectedDescendants.empty() ||
			!allSelected.items[0].unselectedSlotReferences.empty() ||
			!previewSelection(scan, {}).items.empty())
		{
			std::cerr << "FAIL: selection preview fully selected or empty\n";
			++failures;
		}
		for (const auto& paths : std::vector<std::vector<std::wstring>>{
			{L"BagMRU"}, {L"BagMRU\\missing"}, {L"BagMRU\\1", L"BagMRU\\1"}})
		{
			try
			{
				previewSelection(scan, paths);
				std::cerr << "FAIL: invalid selection accepted\n";
				++failures;
			}
			catch (const std::invalid_argument&) {}
		}
		scan.nodes.push_back(scan.nodes[0]);
		try
		{
			previewSelection(scan, {L"BagMRU\\1"});
			std::cerr << "FAIL: duplicate scan path accepted\n";
			++failures;
		}
		catch (const std::invalid_argument&) {}
	}

	std::vector<std::uint8_t> encodeTestMru(const std::vector<std::uint32_t>& ids)
	{
		std::vector<std::uint8_t> bytes;
		for (const auto id : ids)
		{
			bytes.push_back(static_cast<std::uint8_t>(id));
			bytes.push_back(static_cast<std::uint8_t>(id >> 8));
			bytes.push_back(static_cast<std::uint8_t>(id >> 16));
			bytes.push_back(static_cast<std::uint8_t>(id >> 24));
		}
		bytes.insert(bytes.end(), 4, 0xff);
		return bytes;
	}

	ShellBagCore::RegistrySnapshot makeRemovalSnapshot()
	{
		using namespace ShellBagCore;
		const std::vector<std::uint8_t> item{4, 0, 42, 43, 0, 0};
		const auto binary = [](std::vector<std::uint8_t> data) {
			return RegistryValueSnapshot{REG_BINARY, std::move(data)};
		};
		const auto dwordValue = [](std::uint32_t value) {
			return RegistryValueSnapshot{REG_DWORD, {
				static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
				static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)}};
		};
		RegistrySnapshot snapshot;
		auto& root = snapshot.keys[L"BagMRU"];
		root.children = {L"0", L"1", L"2"};
		root.values[L"0"] = binary(item);
		root.values[L"1"] = binary(item);
		root.values[L"2"] = binary(item);
		root.values[L"MRUListEx"] = binary(encodeTestMru({2, 0, 1}));
		root.values[L"NodeSlots"] = binary({9, 8, 7, 6, 5, 4, 3});

		auto& node0 = snapshot.keys[L"BagMRU\\0"];
		node0.children.insert(L"3");
		node0.values[L"3"] = binary(item);
		node0.values[L"MRUListEx"] = binary(encodeTestMru({3}));
		node0.values[L"NodeSlot"] = dwordValue(5);
		auto& node03 = snapshot.keys[L"BagMRU\\0\\3"];
		node03.values[L"MRUListEx"] = binary(encodeTestMru({}));
		node03.values[L"NodeSlot"] = dwordValue(6);
		auto& node1 = snapshot.keys[L"BagMRU\\1"];
		node1.values[L"MRUListEx"] = binary(encodeTestMru({}));
		node1.values[L"NodeSlot"] = dwordValue(5);
		auto& node2 = snapshot.keys[L"BagMRU\\2"];
		node2.values[L"MRUListEx"] = binary(encodeTestMru({}));
		node2.values[L"NodeSlot"] = dwordValue(7);

		auto& bags = snapshot.keys[L"Bags"];
		for (const auto slot : {5U, 6U, 7U})
		{
			const auto path = L"Bags\\" + std::to_wstring(slot);
			bags.children.insert(std::to_wstring(slot));
			snapshot.keys[path].children.insert(L"Shell");
			snapshot.keys[path + L"\\Shell"].values[L"Mode"] = binary({static_cast<std::uint8_t>(slot)});
		}
		return snapshot;
	}

	void testRemovalPlan()
	{
		using namespace ShellBagCore;
		const auto original = makeRemovalSnapshot();
		const auto plan = planSelectedRemoval(original, {L"BagMRU\\0", L"BagMRU\\0\\3"});
		auto expected = original;
		expected.keys.erase(L"BagMRU\\0");
		expected.keys.erase(L"BagMRU\\0\\3");
		expected.keys.erase(L"Bags\\6");
		expected.keys.erase(L"Bags\\6\\Shell");
		expected.keys.at(L"BagMRU").children.erase(L"0");
		expected.keys.at(L"BagMRU").values.erase(L"0");
		expected.keys.at(L"BagMRU").values.at(L"MRUListEx").data = encodeTestMru({2, 1});
		expected.keys.at(L"BagMRU").values.at(L"NodeSlots").data = {9, 8, 7, 6, 5, 0, 3};
		expected.keys.at(L"Bags").children.erase(L"6");
		if (plan.before != original || plan.after != expected ||
			plan.removedNodePaths != std::vector<std::wstring>{L"BagMRU\\0", L"BagMRU\\0\\3"} ||
			plan.removedBagSlots != std::vector<std::uint32_t>{6} ||
			plan.after.keys.at(L"BagMRU").values.at(L"NodeSlots").data !=
				std::vector<std::uint8_t>{9, 8, 7, 6, 5, 0, 3})
		{
			std::cerr << "FAIL: removal plan preserves shared slots, clears removed NodeSlots bytes, and keeps exact unaffected state\n";
			++failures;
		}

		const auto allSharedReferencesSelected = planSelectedRemoval(original,
			{L"BagMRU\\0", L"BagMRU\\0\\3", L"BagMRU\\1"});
		if (allSharedReferencesSelected.after.keys.contains(L"Bags\\5") ||
			allSharedReferencesSelected.removedBagSlots != std::vector<std::uint32_t>{5, 6} ||
			allSharedReferencesSelected.after.keys.at(L"BagMRU").values.at(L"NodeSlots").data !=
				std::vector<std::uint8_t>{9, 8, 7, 6, 0, 0, 3})
		{
			std::cerr << "FAIL: removal plan drops a slot only after all references are selected\n";
			++failures;
		}

		auto unrelated = original;
		unrelated.keys.at(L"Bags\\7\\Shell").values.at(L"Mode").data = {99};
		unrelated.keys.at(L"BagMRU").values.at(L"MRUListEx").data = encodeTestMru({1, 2, 0});
		unrelated.keys.at(L"BagMRU").values.at(L"NodeSlots").data = {9, 8, 7, 6, 5, 4, 3, 8};
		const auto rebased = rebaseRemovalPlan(plan, unrelated);
		if (rebased.before != unrelated || rebased.after.keys.at(L"Bags\\7\\Shell").values.at(L"Mode").data != std::vector<std::uint8_t>{99} ||
			rebased.after.keys.at(L"BagMRU").values.at(L"MRUListEx").data != encodeTestMru({1, 2}) ||
			rebased.after.keys.at(L"BagMRU").values.at(L"NodeSlots").data != std::vector<std::uint8_t>{9, 8, 7, 6, 5, 0, 3, 8} ||
			!removalResultMatches(rebased, rebased.after))
		{
			std::cerr << "FAIL: rebase preserves unrelated changes and recomputes parent MRU\n";
			++failures;
		}
		auto result = rebased.after;
		result.keys.at(L"Bags\\7\\Shell").values.at(L"Mode").data = {100};
		if (!removalResultMatches(rebased, result))
		{ std::cerr << "FAIL: unrelated post-commit change rejected\n"; ++failures; }
		result.keys.at(L"BagMRU").values.at(L"MRUListEx").data = encodeTestMru({2, 1});
		if (removalResultMatches(rebased, result))
		{ std::cerr << "FAIL: changed post-commit parent MRU accepted\n"; ++failures; }

		auto shortSlots = original;
		shortSlots.keys.at(L"BagMRU").values.at(L"NodeSlots").data = {9, 8, 7};
		const auto shortPlan = planSelectedRemoval(shortSlots, {L"BagMRU\\0", L"BagMRU\\0\\3"});
		if (shortPlan.after.keys.at(L"BagMRU").values.at(L"NodeSlots").data != std::vector<std::uint8_t>{9, 8, 7})
		{ std::cerr << "FAIL: out-of-range NodeSlots byte was modified\n"; ++failures; }

		const auto rejectsRebase = [&](const char* name, const RegistrySnapshot& changed) {
			try { (void)rebaseRemovalPlan(plan, changed); std::cerr << "FAIL: rebase accepted " << name << '\n'; ++failures; }
			catch (const std::exception&) {}
		};
		auto changed = original;
		changed.keys.at(L"BagMRU").values.at(L"0").data[2] ^= 1;
		rejectsRebase("changed ancestor identity", changed);
		changed = original;
		changed.keys.at(L"BagMRU\\0\\3").values.at(L"NodeSlot").data[0] = 7;
		rejectsRebase("changed selected slot", changed);
		changed = original;
		changed.keys.at(L"BagMRU\\0\\3").children.insert(L"4");
		rejectsRebase("new selected descendant", changed);
		changed = original;
		changed.keys.at(L"Bags\\6\\Shell").values.at(L"Mode").data[0] ^= 1;
		rejectsRebase("changed target Bags", changed);

		{
			const auto skippedAll = rebaseRemovalPlanSkippingChanged(plan, changed);
			if (skippedAll.plan.has_value() || skippedAll.skippedNodes.size() != 2)
			{
				std::cerr << "FAIL: skip-changed should skip descendant and ancestor when slot changed\n";
				++failures;
			}
			const auto multiPlan = planSelectedRemoval(original, {L"BagMRU\\0", L"BagMRU\\0\\3", L"BagMRU\\1"});
			auto oneChanged = original;
			oneChanged.keys.at(L"Bags\\6\\Shell").values.at(L"Mode").data[0] ^= 1;
			const auto skippedPartial = rebaseRemovalPlanSkippingChanged(multiPlan, oneChanged);
			if (!skippedPartial.plan.has_value() ||
				skippedPartial.plan->removedNodePaths != std::vector<std::wstring>{L"BagMRU\\1"} ||
				skippedPartial.skippedNodes.size() != 2)
			{
				std::cerr << "FAIL: skip-changed should keep untouched selected sibling\n";
				++failures;
			}
		}
		changed = original;
		changed.keys.at(L"BagMRU\\1").values.at(L"NodeSlot").data[0] = 6;
		rejectsRebase("new reference to target slot", changed);

		{
			auto withOrphan = original;
			withOrphan.keys.at(L"Bags").children.insert(L"9");
			withOrphan.keys.emplace(L"Bags\\9", RegistryKeySnapshot{{L"Shell"}, {}});
			withOrphan.keys.emplace(L"Bags\\9\\Shell", RegistryKeySnapshot{{}, {{L"Mode", {REG_BINARY, {42}}}}});
			withOrphan.keys.at(L"BagMRU").values.at(L"NodeSlots").data = {9, 8, 7, 6, 5, 4, 3, 2, 1};
			const auto orphanPlan = planOrphanedBagRemoval(withOrphan, {9});
			if (orphanPlan.after.keys.contains(L"Bags\\9") ||
				orphanPlan.after.keys.contains(L"Bags\\9\\Shell") ||
				orphanPlan.after.keys.at(L"Bags").children.contains(L"9") ||
				orphanPlan.after.keys.at(L"BagMRU").values.at(L"NodeSlots").data[8] != 0 ||
				!removalResultMatches(orphanPlan, orphanPlan.after))
			{
				std::cerr << "FAIL: orphaned bag removal plan did not remove Bags\\9 or clear NodeSlots[8]\n";
				++failures;
			}
			auto orphanUnrelated = withOrphan;
			orphanUnrelated.keys.at(L"Bags\\7\\Shell").values.at(L"Mode").data = {99};
			const auto orphanRebased = rebaseRemovalPlan(orphanPlan, orphanUnrelated);
			if (orphanRebased.after.keys.at(L"Bags\\7\\Shell").values.at(L"Mode").data != std::vector<std::uint8_t>{99} ||
				!removalResultMatches(orphanRebased, orphanRebased.after))
			{
				std::cerr << "FAIL: orphaned bag rebase did not preserve unrelated changes\n";
				++failures;
			}
			try
			{
				(void)planOrphanedBagRemoval(withOrphan, {6});
				std::cerr << "FAIL: planOrphanedBagRemoval accepted referenced slot 6\n";
				++failures;
			}
			catch (const std::exception&) {}
			auto newlyReferenced = withOrphan;
			newlyReferenced.keys.at(L"BagMRU\\1").values.at(L"NodeSlot").data[0] = 9;
			try
			{
				(void)rebaseRemovalPlan(orphanPlan, newlyReferenced);
				std::cerr << "FAIL: orphaned bag rebase accepted newly referenced slot 9\n";
				++failures;
			}
			catch (const std::exception&) {}
		}

		const auto rejects = [&](const char* name, RegistrySnapshot invalid,
			const std::vector<std::wstring>& paths)
		{
			const auto before = invalid;
			try
			{
				planSelectedRemoval(invalid, paths);
				std::cerr << "FAIL: removal plan accepted " << name << '\n';
				++failures;
			}
			catch (const std::invalid_argument&) {}
			if (invalid != before)
			{
				std::cerr << "FAIL: rejected removal plan mutated its input: " << name << '\n';
				++failures;
			}
		};
		rejects("empty selection", original, {});
		rejects("root selection", original, {L"BagMRU"});
		rejects("unknown selection", original, {L"BagMRU\\99"});
		rejects("duplicate selection", original, {L"BagMRU\\2", L"BagMRU\\2"});
		rejects("unselected descendant", original, {L"BagMRU\\0"});

		auto malformed = original;
		malformed.keys.at(L"BagMRU").values.at(L"MRUListEx").data.pop_back();
		rejects("malformed MRU", malformed, {L"BagMRU\\2"});
		malformed = original;
		malformed.keys.at(L"BagMRU").values.at(L"NodeSlots") = {REG_SZ, {9, 8, 7, 6, 5, 4, 3}};
		rejects("non-binary NodeSlots", malformed, {L"BagMRU\\2"});
		malformed = original;
		malformed.keys.at(L"BagMRU\\1").values[L"Unknown"] = {REG_BINARY, {1}};
		rejects("unknown BagMRU value", malformed, {L"BagMRU\\1"});
		malformed = original;
		malformed.keys.at(L"BagMRU\\1").children.insert(L"Mystery");
		malformed.keys[L"BagMRU\\1\\Mystery"];
		rejects("unknown BagMRU child", malformed, {L"BagMRU\\1"});
		malformed = original;
		malformed.keys.at(L"Bags").children.erase(L"6");
		malformed.keys.erase(L"Bags\\6");
		malformed.keys.erase(L"Bags\\6\\Shell");
		rejects("missing referenced Bags slot", malformed, {L"BagMRU\\2"});
		malformed = original;
		malformed.keys.at(L"BagMRU\\2").values.erase(L"NodeSlot");
		{
			const auto orphanAllowedPlan = planSelectedRemoval(malformed, {L"BagMRU\\2"});
			if (!orphanAllowedPlan.removedBagSlots.empty() ||
				!orphanAllowedPlan.after.keys.contains(L"Bags\\7"))
			{
				std::cerr << "FAIL: planSelectedRemoval should leave unreferenced Bags\\7 untouched\n";
				++failures;
			}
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

	void testBackup()
	{
		wchar_t temp[MAX_PATH]{};
		wchar_t unique[MAX_PATH]{};
		const auto length = GetTempPathW(MAX_PATH, temp);
		if (length == 0 || length >= MAX_PATH || !GetTempFileNameW(temp, L"sbb", 0, unique))
		{
			std::cerr << "FAIL: create backup test path: " << GetLastError() << '\n';
			++failures;
			return;
		}
		if (!DeleteFileW(unique) || !CreateDirectoryW(unique, nullptr))
		{
			std::cerr << "FAIL: create backup test parent: " << GetLastError() << '\n';
			++failures;
			return;
		}
		const std::wstring backup = std::wstring(unique) + L"\\backup-\u6e2c\u8a66";
		try
		{
			ShellBagCore::exportCurrentUserBackup(backup);
			for (const auto* name : {L"BagMRU", L"Bags"})
			{
				const auto path = backup + L"\\" + name + L".reg";
				const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
					OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (file == INVALID_HANDLE_VALUE)
				{
					std::cerr << "FAIL: open exported file: " << GetLastError() << '\n';
					++failures;
					continue;
				}
				LARGE_INTEGER size{};
				if (!GetFileSizeEx(file, &size) || size.QuadPart < 2 || size.QuadPart > 100000000 || size.QuadPart % 2 != 0)
				{
					std::cerr << "FAIL: exported file size\n";
					++failures;
					CloseHandle(file);
					continue;
				}
				std::wstring text(static_cast<std::size_t>(size.QuadPart / 2), L'\0');
				DWORD read = 0;
				const auto bytes = static_cast<DWORD>(size.QuadPart);
				if (!ReadFile(file, text.data(), bytes, &read, nullptr) || read != bytes ||
					text.find(L"Windows Registry Editor Version 5.00") == std::wstring::npos ||
					text.find(L"\\Shell\\" + std::wstring(name) + L"]") == std::wstring::npos)
				{
					std::cerr << "FAIL: exported file contents\n";
					++failures;
				}
				CloseHandle(file);
			}
			try
			{
				ShellBagCore::exportCurrentUserBackup(backup);
				std::cerr << "FAIL: existing backup directory accepted\n";
				++failures;
			}
			catch (const std::system_error& error)
			{
				if (error.code().value() != ERROR_ALREADY_EXISTS)
				{
					std::cerr << "FAIL: unexpected existing-directory error: " << error.what() << '\n';
					++failures;
				}
			}
		}
		catch (const std::exception& error)
		{
			std::cerr << "FAIL: export backup: " << error.what() << '\n';
			++failures;
		}
		for (const auto* name : {L"BagMRU.reg", L"Bags.reg"})
		{
			const auto path = backup + L"\\" + name;
			if (!DeleteFileW(path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
			{
				std::cerr << "FAIL: remove backup test file\n";
				++failures;
			}
		}
		if (!RemoveDirectoryW(backup.c_str()) && GetLastError() != ERROR_PATH_NOT_FOUND && GetLastError() != ERROR_FILE_NOT_FOUND)
		{ std::cerr << "FAIL: remove backup test directory\n"; ++failures; }
		if (!RemoveDirectoryW(unique)) { std::cerr << "FAIL: remove backup test parent\n"; ++failures; }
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
	testMruRewrite();
	testSelectionPreview();
	testRemovalPlan();
	const bool pure = argc == 2 && std::string_view(argv[1]) == "--pure";
	const bool synthetic = argc == 2 && std::string_view(argv[1]) == "--synthetic";
	if (synthetic) testSyntheticTransaction();
	if (!pure && !synthetic) testFolderProbe();

	if (argc == 2 && std::string_view(argv[1]) == "--live")
	{
		testBackup();
		try
		{
			const auto snapshot = ShellBagCore::captureCurrentUserSnapshot();
			if (!snapshot.keys.contains(L"BagMRU") || !snapshot.keys.contains(L"Bags"))
			{
				std::cerr << "FAIL: raw snapshot is missing a ShellBag root\n";
				++failures;
			}
			for (const auto& [path, key] : snapshot.keys)
			{
				for (const auto& child : key.children)
					if (!snapshot.keys.contains(path + L"\\" + child))
					{
						std::cerr << "FAIL: raw snapshot is missing an enumerated child key\n";
						++failures;
					}
			}
			const auto leaf = std::find_if(snapshot.keys.begin(), snapshot.keys.end(), [](const auto& entry) {
				return entry.first != L"BagMRU" && entry.first.starts_with(L"BagMRU\\") && entry.second.children.empty();
			});
			if (leaf == snapshot.keys.end())
			{
				std::cerr << "FAIL: raw snapshot has no BagMRU leaf for planning check\n";
				++failures;
			}
			else
			{
				const auto plan = ShellBagCore::planSelectedRemoval(snapshot, {leaf->first});
				if (plan.before != snapshot || plan.after == snapshot || !plan.after.keys.contains(L"BagMRU"))
				{
					std::cerr << "FAIL: live snapshot removal plan was not a consistent dry run\n";
					++failures;
				}
			}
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
	else if (argc != 1 && !pure && !synthetic)
	{
		std::cerr << "Usage: ShellBagCoreTests [--pure|--synthetic|--live]\n";
		return 2;
	}

	if (failures != 0) return 1;
	std::cout << "All checks passed\n";
	return 0;
}
