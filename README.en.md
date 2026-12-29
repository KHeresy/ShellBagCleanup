# ShellBagCleanup

English | [繁體中文](README.md)

> **Warning:** This program is still under development. Operations on the Windows registry are not guaranteed to be correct, and other issues may exist.

The version number is displayed in the main window title and the About dialog. For change history, see [CHANGELOG.en.md](CHANGELOG.en.md) ([繁體中文](CHANGELOG.md)).

ShellBagCleanup is a Windows Explorer folder view settings cleanup tool that lets you selectively remove ShellBag entries for missing or specified folders without clearing all settings. **It does not delete files or folders on disk.**

> **Caution:** Removal modifies the current user's registry data and does not create automatic backups. The program has no automatic or conflict-safe restore feature; verify operations in Windows Sandbox or a disposable test account first.

Background: Windows Explorer folder view settings may stop saving when too many ShellBag entries accumulate. The [original post (in Traditional Chinese)](https://kheresy.wordpress.com/2021/03/29/fix-explorer-not-save-view-status/) describes resolving this by clearing the entries. This tool attempts selective cleanup instead, though it is not guaranteed to solve every view-settings issue.

## Usage

1. Click **Scan registry (read-only)** to scan the current user's ShellBags. Scanning is read-only; if data changes during the scan or diagnostics are reported, you must rescan before removing anything.
2. Select the entries to clean up:
   - **Select missing folders**: Checks folders confirmed missing at the time of the check; entries that cannot be reliably determined are skipped. Automatically selected entries are checked again before removal.
   - **Folders to remove**: Enter one or more absolute paths separated by semicolons to automatically check matching folders and their descendants.
   - **Excluded folders**: Enter absolute paths to exclude; matching folders and their descendants are unchecked and disabled. Exclusions take precedence over removal rules.
   - Inputs in both path fields are saved automatically and loaded on startup in the current user's application settings.
   - You can also check items manually, use **Select All** / **Unselect All**, or right-click a row in the table to select sub-items or subfolders. The root node cannot be selected.
3. Click **Preview selected...** to inspect selected entries, unselected descendants, and shared slots. Previewing does not modify any data and does not guarantee that removal can proceed.
4. If you want a backup, click **Export backup...** first. Backups are optional; removal does not create one for you.
5. Click **Remove selected...** to review the impact and confirm. Cancelling makes no changes. After completion or failure, you must rescan.

Path rules perform case-insensitive literal matching against scan results while respecting path component boundaries: `D:\Work` matches `D:\Work\A`, but not `D:\Work2`. Rules do not follow junctions or symbolic links or equate different paths pointing to the same location; unresolved entries are not matched by path. Non-empty inputs that are not absolute paths prevent preview and removal.

Automatic selection of missing folders checks only accessible local fixed-drive paths; network paths, removable drives, substituted drive letters, reparse points, offline paths, and entries that cannot be determined are skipped. Scanning and probing run on a background thread with a progress dialog, and results reflect the system state at the time of the check.

## Backups and Manual Recovery

**Export backup...** creates a new folder and sequentially exports the entire `BagMRU.reg` and `Bags.reg` subtrees regardless of the current selection. Export before removing anything and keep both files together in a protected location; the contents may contain private information such as folder paths.

The two exports are not atomic. The program checks that the files are created, non-empty, and readable, but does not fully validate their contents; a failure may leave partial files behind. Backups do not include registry key security descriptors and are not tied to subsequent removals.

If manual recovery is needed, stop further cleanup and folder view changes, and export the current state separately first. After assessing the risk, import the previously paired `BagMRU.reg` and `Bags.reg` sequentially under the same account, confirm both succeed, and then sign out/in or restart Explorer to verify. If you did not export before removal, no pre-removal backup is available.

**Caution:** `.reg` import merges rather than rolling back exactly; it does not remove entries added afterward and may overwrite newer settings or conflict with reused slots, and importing two files may partially succeed. Do not import if these risks are unacceptable. A post-commit verification failure does not mean the transaction was rolled back. See [Microsoft `reg import` documentation](https://learn.microsoft.com/windows-server/administration/windows-commands/reg-import).

## How It Works and Limitations

The program operates on the following registry subtrees for the current user:

```text
HKEY_CURRENT_USER\Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\BagMRU
HKEY_CURRENT_USER\Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\Bags
```

- `BagMRU` stores the hierarchy and MRU indices; `NodeSlot` references view settings in `Bags`. A slot is removed only when all references to it are selected.
- Deleting a parent node requires selecting all of its descendants; inconsistent or unknown data is rejected. When removing a slot, the corresponding byte in `NodeSlots` is cleared (preserving array length) to mirror Explorer behavior so Shell may reuse that capacity later; this behavior is derived from ReactOS and may not match every Windows version exactly.
- Before applying, the program re-verifies selected nodes, ancestor identities, target slot contents, and global references. Unrelated changes may be preserved, though some concurrent changes still trigger a transaction conflict. The in-memory snapshot used for comparison is not a backup.
- Some Shell items cannot be resolved to filesystem paths; unresolved does not mean the folder is missing. The program also does not modify `BagMRU Size`.

## Development and Testing

Open `ShellBagCleanup.slnx` in Visual Studio with the Desktop development with C++ workload, Windows SDK, MSVC `v145`, and Qt Visual Studio Tools installed, and register the Qt 6.11 MSVC x64 configuration as `Qt6.11`. Build `Debug | x64` or `Release | x64`; the projects use C++23. `ShellBagCore` is the core static library, `ShellBagCleanup` is the Qt Widgets UI, and `ShellBagCoreTests` is the standalone core test executable.

On pushes, pull requests, and manual dispatches, GitHub Actions builds the solution (Qt UI and core tests) on a Windows runner with Qt 6.12.1 and runs the `--pure` and `--synthetic` tests; it does not run `--live`, which scans the current user's ShellBags. Pushing a `vX.Y.Z` tag matching the application version automatically creates a GitHub Release with the Windows x64 package after builds and tests pass. The Qt version used in CI may differ from your local Visual Studio configuration.

Tag releases also update the `shellbagcleanup` manifest in the [HeresyApps Scoop bucket](https://github.com/KHeresy/HeresyApps) with the package URL and SHA-256 hash. The manifest must first be pushed to the `main` branch of HeresyApps, and `HERESYAPPS_TOKEN` (with write access to that branch) must be configured in this repository's Actions secrets; if the Release succeeds but the bucket update fails, rerun the workflow. The initial manifest cannot be installed until updated by the first Release.

The About dialog provides version information and a [GitHub project link](https://github.com/KHeresy/ShellBagCleanup).

## Qt Licensing and Third-Party Notices

The Windows release package built by GitHub Actions uses Qt Core, Qt GUI, and Qt Widgets from Qt 6.12.1. This project uses the open-source edition of Qt under the LGPLv3 terms for these components; Qt components are also available under GPL or commercial licenses. This section applies only to Qt components and does not specify a license for the rest of this codebase. Official Qt licensing docs: [Qt Licensing](https://doc.qt.io/qt-6.12/licensing.html), [Qt Core](https://doc.qt.io/qt-6.12/qtcore-index.html), [Qt GUI](https://doc.qt.io/qt-6.12/qtgui-index.html), [Qt Widgets](https://doc.qt.io/qt-6.12/qtwidgets-index.html).

`ThirdPartyNotices/Qt-LICENSE.txt` contains the license notice and copies of the LGPL/GPL license texts shipped with the Qt installation. The About dialog also notes the use of Qt and LGPLv3. Qt components and their third-party dependencies carry their own licenses; distributed packages must retain required copyright, license, and notice files for bundled Qt modules and plugins. See [Third-Party Licenses in Qt](https://doc.qt.io/qt-6.12/licenses-used-in-qt.html).

Tag releases built by GitHub Actions bundle dynamic Qt DLLs alongside the README and `ThirdPartyNotices`; packages must allow users to replace compatible Qt DLLs and must not restrict rights granted by LGPL. Official Qt 6.12.1 source archive: [qt-everywhere-src-6.12.1.tar.xz](https://download.qt.io/official_releases/qt/6.12/6.12.1/single/qt-everywhere-src-6.12.1.tar.xz). If Qt is modified, corresponding modifications and build materials must also be provided. Always verify bundled DLLs, plugins, copyright notices, and source files before releasing; this note is not legal advice.

After building `ShellBagCoreTests` (via the solution or command line), run it from `x64\Debug` or `x64\Release`:

```bat
.\ShellBagCoreTests.exe --pure
.\ShellBagCoreTests.exe --synthetic
.\ShellBagCoreTests.exe --live
```

- `--pure`: Tests parsing, selection preview, MRU rewriting, and removal planning without reading or writing the registry.
- `--synthetic`: Tests transactions, conflicts, and rollback under a randomly named `HKCU\ShellBagCoreSynthetic-...` subtree and cleans up afterward; failures during setup may leave partial test keys. Recommended in Windows Sandbox.
- `--live`: Tests path probing, read-only scanning of the current user's ShellBags, and `.reg` export to a temporary directory; does not modify real ShellBag registry data.

Previous versions verified some Explorer view-settings removal and manual `.reg` recovery scenarios in Windows Sandbox, but that does not represent complete verification of the current GUI, all concurrency scenarios, or other Windows versions.

## Roadmap

- Expand verification across different Shell items, Windows versions, and concurrent changes.
- Improve background execution and cancellation support for scanning and path probing.
- Improve validation for optional backups; any future restore feature must handle slot reuse and conflicts with newer settings rather than blindly overwriting data.

