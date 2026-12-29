# ShellBagCleanup

[English](README.en.md) | 繁體中文

> **警告：** 本程式仍在開發中，針對登錄（registry）的操作不保證正確，也可能存在其他問題。

版本號會顯示於主視窗標題與 About 視窗。變更歷史請參閱 [CHANGELOG.md](CHANGELOG.md)。

ShellBagCleanup 是一個 Windows 檔案總管檢視設定清理工具，可選擇清理已不存在或指定資料夾的 ShellBag 記錄，而不必清空全部設定。**不會刪除磁碟上的檔案或資料夾。**

> **注意：** 刪除會修改目前使用者的登錄資料，且不會自動備份。程式沒有自動或衝突安全的還原功能；建議先在 Windows Sandbox 或可丟棄的測試帳戶確認操作。

背景：Windows 檔案總管的資料夾檢視設定可能因 ShellBag 記錄過多而無法保存；[原文](https://kheresy.wordpress.com/2021/03/29/fix-explorer-not-save-view-status/)介紹了透過清除記錄解決問題的方法。本工具嘗試改為選擇性清理，但不保證能解決所有檢視設定問題。

## 使用方式

1. 按 **Scan registry (read-only)** 掃描目前使用者的 ShellBag。掃描為唯讀；若掃描前後資料變動或出現診斷，必須重新掃描才能刪除。
2. 選擇要清理的項目：
   - **Select missing folders**：勾選當下確認不存在的資料夾；無法可靠判定的項目會略過。自動選取的項目在刪除前會再次檢查。
   - **Folders to remove**：輸入一個或多個以分號分隔的絕對路徑，自動勾選符合的資料夾及其下層項目。
   - **Excluded folders**：輸入要排除的絕對路徑；符合的資料夾及其下層項目會取消勾選並停用。排除優先於刪除範圍。
   - 兩個路徑欄位的輸入會自動儲存，重新開啟程式時載入；設定保存在目前使用者的應用程式設定中。
   - 也可手動勾選、使用 **Select All**／**Unselect All**，或在表格上按右鍵選取下層項目或子資料夾。根節點不可選取。
3. 可按 **Preview selected...** 檢查選取項目、未選取的子節點和共用 slot。預覽不會修改資料，也不保證刪除一定能執行。
4. 若需要備份，先按 **Export backup...**。備份是選擇性的，刪除不會替你建立備份。
5. 按 **Remove selected...** 查看影響並確認。取消不會刪除；完成或失敗後需重新掃描。

路徑規則依掃描結果進行不區分大小寫的字面比對，遵守路徑元件界線：`D:\Work` 包含 `D:\Work\A`，但不包含 `D:\Work2`。它不追蹤 junction、符號連結或辨識指向同一位置的不同路徑；無法解析的項目不會按路徑匹配。非空且不是絕對路徑的輸入會阻止預覽和刪除。

不存在資料夾的自動選取只檢查可存取的本機固定磁碟路徑；網路、卸除式磁碟、替代磁碟代號、重新解析點、離線或無法判定的路徑會略過。掃描與探測同步執行，可能暫時凍結介面，結果也可能隨系統狀態改變。

## 備份與手動救援

**Export backup...** 會建立新資料夾，依序匯出整棵 `BagMRU.reg` 和 `Bags.reg`，不受勾選範圍影響。建議在刪除前自行匯出，並將兩個檔案一起保存在受保護的位置；內容可能包含資料夾路徑等隱私資訊。

兩次匯出不是原子操作，程式會檢查檔案是否產生、非空且可讀，但不完整驗證內容；失敗時可能留下部分檔案。備份不包含登錄機碼安全描述元，也不與後續刪除綁定。

若需要手動救援，先停止後續清理與可能變更資料夾檢視的操作，並另行匯出當前狀態；再評估風險，於相同帳戶依序匯入先前配對的 `BagMRU.reg` 和 `Bags.reg`，確認兩次都成功，然後重新登入或重新啟動 Explorer 檢查結果。若刪除前未備份，就沒有該次刪除前的匯出可用。

**注意：** `.reg` 匯入是合併而非精確回滾，不會移除之後新增的項目，可能覆蓋新設定或與重用的 slot 衝突；兩次匯入也可能部分成功。若無法接受這些風險，請勿匯入。提交後驗證失敗不表示交易已回滾。[Microsoft `reg import` 說明](https://learn.microsoft.com/windows-server/administration/windows-commands/reg-import)

## 運作方式與限制

程式處理目前使用者的下列登錄子樹：

```text
HKEY_CURRENT_USER\Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\BagMRU
HKEY_CURRENT_USER\Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\Bags
```

- `BagMRU` 儲存階層與 MRU 索引；`NodeSlot` 參照 `Bags` 中的檢視設定。只在確認所有參照都被選取時才刪除對應 slot。
- 刪除父節點前必須選取全部子孫；資料不一致或未知時會拒絕套用。刪除 slot 時會比照 Explorer 清除 `NodeSlots` 中對應的 byte（保留陣列長度），讓 Shell 之後有機會重用該容量；此行為依 ReactOS 的實作推得，實際 Windows 版本未必完全相同。
- 套用前會重新檢查選取節點、祖先身分、待刪 slot 內容及全域參照；無關變更可保留，但部分並行變更仍會造成交易衝突。記憶體中的比對快照不是備份。
- 部分 Shell 項目無法解析為檔案系統路徑；無法解析不等於資料夾不存在。程式也不修改 `BagMRU Size`。

## 開發與測試

使用 Visual Studio 開啟 `ShellBagCleanup.slnx`，安裝 C++ 桌面開發工具、Windows SDK、MSVC `v145` 及 Qt Visual Studio Tools，並將 Qt 6.11 的 MSVC x64 設定註冊為 `Qt6.11`。選擇 `Debug | x64` 或 `Release | x64` 建置；專案使用 C++23。`ShellBagCore` 是核心靜態程式庫，`ShellBagCleanup` 是 Qt Widgets 介面。

GitHub Actions 會在推送、Pull Request 及手動觸發時，使用 Windows runner 和 Qt 6.12.1 建置 Qt 介面與核心測試程式，並執行 `--pure` 和 `--synthetic` 測試；不會執行會掃描目前使用者 ShellBag 的 `--live` 測試。推送與程式版本相符的 `vX.Y.Z` 標籤時，通過建置與測試後會自動建立 GitHub Release 並附上 Windows x64 套件。CI 使用的 Qt 版本可能與本機 Visual Studio 設定不同。

標籤發佈也會更新 [HeresyApps Scoop bucket](https://github.com/KHeresy/HeresyApps) 的 `shellbagcleanup` manifest，填入套件網址與 SHA-256。須先將 manifest 推送到 HeresyApps 的 `main` 分支，並在本儲存庫的 Actions secrets 設定具該分支寫入權限的 `HERESYAPPS_TOKEN`；若 Release 已建立但 bucket 更新失敗，可重新執行該 workflow。初始 manifest 須等第一次 Release 更新後才能安裝。

About 視窗提供版本資訊與[GitHub 專案連結](https://github.com/KHeresy/ShellBagCleanup)。

## Qt 授權與第三方聲明

GitHub Actions 建置的 Windows 發佈套件使用 Qt 6.12.1 的 Qt Core、Qt GUI 與 Qt Widgets。此專案使用 Qt 開源版並依 LGPLv3 條款使用這些元件；Qt 元件本身也有 GPL 或商業授權選項。本段只說明 Qt 元件，不代表替本程式其他程式碼選定授權。Qt 官方授權說明：[Qt Licensing](https://doc.qt.io/qt-6.12/licensing.html)、[Qt Core](https://doc.qt.io/qt-6.12/qtcore-index.html)、[Qt GUI](https://doc.qt.io/qt-6.12/qtgui-index.html)、[Qt Widgets](https://doc.qt.io/qt-6.12/qtwidgets-index.html)。

`ThirdPartyNotices/Qt-LICENSE.txt` 是 Qt 安裝隨附的授權聲明與 LGPL/GPL 授權文本副本。About 視窗也會標示使用 Qt 及 LGPLv3。Qt 元件及其相依第三方元件各有授權；發佈時須保留實際隨附 Qt 模組和外掛所需的版權、授權及聲明，並參照 [Qt 第三方授權清單](https://doc.qt.io/qt-6.12/licenses-used-in-qt.html)。

GitHub Actions 的標籤發佈會以動態 Qt DLL 封裝應用程式，並附上 README 與 `ThirdPartyNotices`；套件必須提供使用者替換相容 Qt DLL 的能力，不得限制 LGPL 賦予的權利。Qt 6.12.1 官方來源碼：[qt-everywhere-src-6.12.1.tar.xz](https://download.qt.io/official_releases/qt/6.12/6.12.1/single/qt-everywhere-src-6.12.1.tar.xz)。若修改 Qt，還須提供相應修改與建置所需資料。Qt 元件及其相依第三方元件各有授權；每次發佈前仍須核對實際隨附 DLL、外掛、版權聲明及來源檔案，確保符合適用授權；此說明不是法律意見。

核心測試目前是獨立程式，未加入方案或 Test Explorer。在 x64 Native Tools Command Prompt 中，切換至方案的 `x64\Debug` 目錄後執行：

```bat
cl /nologo /EHsc /std:c++20 /W4 ..\..\ShellBagCoreTests\ShellBagCoreTests.cpp ..\..\ShellBagCore\ShellBagCore.cpp /Fe:ShellBagCoreTests.exe
.\ShellBagCoreTests.exe --pure
.\ShellBagCoreTests.exe --synthetic
.\ShellBagCoreTests.exe --live
```

- `--pure`：測試解析、選取預覽、MRU 重寫及刪除計畫，不讀寫登錄。
- `--synthetic`：在隨機命名的 `HKCU\ShellBagCoreSynthetic-...` 子樹測試交易、衝突及回滾，之後清理；建立途中失敗可能留下部分測試機碼。建議在 Sandbox 執行。
- `--live`：測試路徑探測、唯讀掃描目前使用者的 ShellBag，並測試 `.reg` 匯出至暫存目錄；不修改真實 ShellBag 登錄資料。

先前版本已在 Windows Sandbox 驗證部分 Explorer 檢視設定刪除與手動 `.reg` 救援情境，但不代表目前 GUI、所有並行情境或其他 Windows 版本均已完整驗收。

## 後續規劃

- 擴充不同 Shell 項目、Windows 版本及並行變更的驗收。
- 改善掃描與路徑探測的背景執行及取消能力。
- 改善選擇性備份的驗證；若加入還原功能，需處理 slot 重用與新設定衝突，避免盲目覆蓋。
