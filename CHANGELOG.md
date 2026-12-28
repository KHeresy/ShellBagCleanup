# Changelog

本專案所有重要變更都會記錄在這個檔案。

格式參考 [Keep a Changelog](https://keepachangelog.com/zh-TW/1.1.0/)，版本遵循[語意化版本](https://semver.org/lang/zh-TW/)。

## [0.1.2] - 2026-12-28

### Added

- 新增應用程式圖示（包含執行檔與視窗圖示）。
- 新增繁體中文（`zh_TW`）介面語系支援，啟動時依系統語系自動載入應用程式與 Qt 內建對話框翻譯。

### Changed

- 掃描結果表格的 NodeSlot 欄位改為數值排序，無 NodeSlot 的項目排在數值之後。

## [0.1.1] - 2026-12-19

### Changed

- 刪除 slot 時，現在會比照 Explorer 的 `EmptyNodeSlot` 行為清除 `BagMRU\NodeSlots` 中對應的 byte（保留陣列長度），讓 Shell 之後有機會重用該容量。此行為依 ReactOS 的實作推得，實際 Windows 版本未必完全相同。
- 提交後驗證會確認被移除 slot 的 `NodeSlots` byte 已確實清除；未清除時判定驗證失敗。
- `BagMRU\NodeSlots` 若存在但型別不是 `REG_BINARY`，清理計畫會拒絕套用。

## [0.1.0] - 2026-12-15

### Added

- 初始版本：掃描目前使用者的 ShellBag 登錄資料，支援依不存在資料夾自動選取、絕對路徑的刪除與排除規則、刪除前預覽、交易式刪除與提交後驗證，以及選擇性的 `.reg` 備份匯出。

[Unreleased]: https://github.com/KHeresy/ShellBagCleanup/compare/v0.1.2...HEAD
[0.1.2]: https://github.com/KHeresy/ShellBagCleanup/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/KHeresy/ShellBagCleanup/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/KHeresy/ShellBagCleanup/releases/tag/v0.1.0
