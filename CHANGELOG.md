# Changelog

[English](CHANGELOG.en.md) | 繁體中文

本專案所有重要變更都會記錄在這個檔案。

格式參考 [Keep a Changelog](https://keepachangelog.com/zh-TW/1.1.0/)，版本遵循[語意化版本](https://semver.org/lang/zh-TW/)。

## [0.1.3] - 2026-12-30

### Added

- 新增英文版 `README.en.md` 與 `CHANGELOG.en.md`，並於中英文文件頂端加入語言切換連結。
- 掃描摘要顯示 `BagMRU Size` 上限與目前 `numeric Bags` 使用比例（未設定時以預設值 `5000` 計算）；超過 80% 顯示黃色，超過 90% 顯示紅色。
- 掃描結果清單支援點擊整列切換勾選與 `Shift` 多選（包含 `Shift` / `Ctrl` 反白多列，以及按住 `Shift` 進行範圍勾選／取消勾選）。
- 確認移除對話框新增「略過掃描後已變更的項目並繼續移除其餘安全項目」選項，於交易前與交易內自動略過已變動項目（連帶保護其祖先節點），並在完成後回報略過清單與原因。
- 新增「清理孤立 Bags...」功能，可預覽並交易式移除未受任何 `BagMRU` 節點參照的 `Bags\<slot>` 機碼，並清除對應的 `NodeSlots` byte。

### Changed

- 掃描診斷區分為 `[警告]` 與 `[錯誤]` 等級；孤立的 `Bags\<slot>`（`Bag has no matching NodeSlot`）改列為警告，不再阻擋正常移除流程。
- 底部診斷區塊改以垂直分隔線（`QSplitter`）與上方清單區隔，顯示診斷訊息時可拖曳調整高度。

## [0.1.2] - 2026-12-28

### Added

- 新增應用程式圖示（包含執行檔與視窗圖示）。
- 新增繁體中文（`zh_TW`）介面語系支援，啟動時依系統語系自動載入應用程式與 Qt 內建對話框翻譯。
- 掃描登錄、移除選取項目與選取不存在資料夾時新增進度對話框，並於背景執行緒執行操作以維持介面回應（選取不存在資料夾顯示檢查進度條，掃描與移除顯示忙碌動畫）。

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