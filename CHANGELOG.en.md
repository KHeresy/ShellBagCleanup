# Changelog

English | [繁體中文](CHANGELOG.md)

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/).

## [0.1.4] - 2026-12-31

### Added

- Added support for bare UNC/network host paths (such as `\\NAS` or `\\192.168.1.10`) in folder path rules ("Folders to remove" and "Excluded folders") to match all shares and subdirectories under that host.
- Added "Edit..." buttons next to "Excluded folders" and "Folders to remove" to open a list-based path editor dialog supporting add, browse folder, inline edit, remove, move up/down (and drag-to-reorder), and A-Z sorting.
- Added support for trailing `\*` in folder path rules (e.g., `D:\temp\*`, `\\NAS\*`) to match only subfolders without matching the parent folder itself, along with a "Subfolders only (`\*`)" toggle button in the path list editor.

## [0.1.3] - 2026-12-30

### Added

- Added English documentation (`README.en.md` and `CHANGELOG.en.md`) with language-switcher links at the top of both Chinese and English files.
- Display the configured `BagMRU Size` limit and current `numeric Bags` usage percentage in the scan summary (falling back to the default `5000` when unset), highlighted in yellow above 80% and red above 90%.
- Added whole-row click toggling and `Shift` multi-selection support to the scan results list (both extended row highlighting with `Shift`/`Ctrl` and range check/uncheck when Shift-clicking).
- Added a "Skip items changed since the scan and continue with remaining safe items" option to the removal confirmation dialog, skipping changed entries (and affected ancestors) both before and inside the transaction and reporting skipped items with reasons upon completion.
- Added a "Clean orphaned Bags..." feature to preview and transactionally remove unreferenced `Bags\<slot>` keys and clear their corresponding `NodeSlots` bytes.

### Changed

- Distinguished scan diagnostics by severity (`[Warning]` vs `[Error]`); orphaned `Bags\<slot>` entries (`Bag has no matching NodeSlot`) are now reported as warnings and no longer block normal removal.
- Made the bottom diagnostics panel resizable via a vertical `QSplitter` when diagnostics are displayed.

## [0.1.2] - 2026-12-28

### Added

- Added an application icon (for both the executable and window).
- Added Traditional Chinese (`zh_TW`) UI localization, automatically loading both application and Qt built-in dialog translations based on the system locale at startup.
- Added progress dialogs for registry scanning, removing selected entries, and checking missing folders, running operations on a background thread to keep the UI responsive (determinate progress bar for missing-folder checks; busy indicator for scanning and removal).

### Changed

- Changed the `NodeSlot` column in the scan results table to sort numerically, placing entries without a `NodeSlot` after numeric values.

## [0.1.1] - 2026-12-19

### Changed

- When removing a slot, the corresponding byte in `BagMRU\NodeSlots` is now cleared (preserving array length) to mirror Explorer's `EmptyNodeSlot` behavior so Shell may reuse that capacity later. This behavior is derived from ReactOS and may not match every Windows version exactly.
- Post-commit verification now checks that the `NodeSlots` bytes of removed slots are actually cleared; verification fails if they are not.
- Cleanup planning now refuses to apply if `BagMRU\NodeSlots` exists with a type other than `REG_BINARY`.

## [0.1.0] - 2026-12-15

### Added

- Initial release: scan current user ShellBag registry entries, auto-select missing folders, configure absolute-path removal and exclusion rules, preview before removal, apply transactional removal with post-commit verification, and export optional `.reg` backups.

