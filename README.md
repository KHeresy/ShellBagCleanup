# ShellBagCleanup

ShellBagCleanup 是一個規劃中的 Windows 檔案總管檢視設定清理工具。目標是只清掉過時或指定範圍的設定（例如檢視模式、排序方式），保留其他資料夾的設定。**不會刪除磁碟上的檔案或資料夾。**

**目前狀態：** 已建立唯讀掃描初版。`ShellBagCore` 可列舉 `BagMRU` 節點與數字 `Bags`，檢查 `NodeSlot`、`MRUListEx`、父子項目與 Shell Item 的基本二進位結構；沿 BagMRU 樹合成 PIDL，並嘗試解析檔案系統路徑及取得 Shell 顯示名稱。GUI 分開顯示路徑與 Shell 顯示名稱；對有可用 PIDL 的項目都會嘗試查詢 Shell name，因此同一筆資料可以同時有路徑和 Shell name。無法建立 PIDL 的節點無法查詢名稱；Shell API 查詢失敗或回傳空名稱時，名稱欄會留白。狀態欄另以 `SFGAO_FILESYSTEM` 區分虛擬項目、檔案系統路徑轉換失敗及 Shell 資訊也無法取得。掃描目前同步執行，可能暫時凍結介面；不保證與同時運作的 Explorer 取得一致快照，異常需要重新掃描確認。

表格可勾選個別項目並顯示選取數量；勾選父節點不會自動選取子節點，`BagMRU` 根節點不可選取。排序不會改變各項目的勾選狀態；重新掃描前若有勾選會要求確認，重新掃描後清除勾選。這些選擇目前只保留在畫面中，不代表項目已通過安全檢查，也不會刪除任何內容。

在表格中的項目上按右鍵，可選擇「Select all sub-items」勾選所有下層 BagMRU 節點，或「Select all subfolders」勾選所有記錄的下層檔案系統路徑；兩者都不包含右鍵點選的項目本身，也不取消既有勾選。子資料夾比對以解析後的路徑做不區分大小寫的字面比對，遵守路徑元件界線，不查詢資料夾是否存在、不追蹤 junction 或符號連結，也不辨識不同路徑指向相同位置的情況；大小寫敏感目錄可能產生額外匹配。無法取得檔案系統路徑的項目不能作為子資料夾比對的起點，也不會被子資料夾選取操作選中。

**尚未實作：** 清理條件預覽、備份、還原及任何登錄寫入。無法轉成檔案系統路徑的項目會保留為無法解析狀態，不會被當成不存在；掃描診斷僅供檢視，不代表可以安全刪除。路徑解析尚須以不同 Windows Shell 項目及獨立測試帳戶完整驗收。

## 專案架構

- **`ShellBagCore`**：不依賴 Qt 的 C++ 核心，負責讀取與解析 `BagMRU`／`Bags`、重建路徑、套用清理範圍規則、產生預覽與清理計畫，以及經驗證後執行備份、登錄變更和復原。核心以明確的資料型別回報結果、略過原因與錯誤，不直接操作 UI。
- **`ShellBagCleanup`**：Qt Widgets 圖形介面，負責接收使用者選項、呼叫核心、顯示掃描結果與影響預覽、取得套用確認，以及呈現執行結果。登錄解析和修改邏輯不放在視窗類別中。
- **兩者之間的介面**：目前由 GUI 呼叫核心的唯讀掃描，核心回傳節點及診斷，讀取失敗則回報錯誤。後續由 GUI 傳入清理模式及目標路徑，核心回傳候選項目、狀態與理由。掃描可能耗時，後續將由 GUI 放入背景工作並提供取消，不讓核心依賴 Qt 執行緒或 UI 元件。
- **測試**：目前有不依賴登錄的 Shell Item 格式測試與可選的目前帳戶唯讀掃描測試；後續核心解析器及規則測試應使用合成登錄資料。需確認 Windows Shell、登錄寫入與 Explorer 行為的整合驗收應使用獨立測試帳戶或 VM。

`ShellBagCore` 已加入 `ShellBagCleanup.slnx` 並由 GUI 專案參考；目前 x64 組態使用靜態程式庫，與 GUI 一樣使用 C++23。方案目前只使用 x64，核心的 Win32 組態尚未完成設定或驗證。

背景見[檔案總管無法儲存檢視狀態的原文](https://kheresy.wordpress.com/2021/03/29/fix-explorer-not-save-view-status/)。選擇性清理不會把整個 `Bags` 或 `BagMRU` 刪掉，也不會修改 `BagMRU Size`。如果無法儲存設定的原因不是名額不足，清理不一定能解決問題。

## 清理範圍

| 模式 | 清理條件 | 預設保留 |
| --- | --- | --- |
| 指定資料夾下的設定 | 按正規化後的路徑元件比對。選 `D:\Work` 會匹配 `D:\Work\A` 及更深的子資料夾，不會匹配 `D:\Work2`。第一版只接受可驗證的本機固定磁碟路徑，依記錄的路徑比對，不跟隨 junction 或符號連結擴大範圍。 | 指定資料夾本身（可勾選「包含此資料夾」）、無法可靠判定歸屬的項目。 |
| 已不存在的資料夾設定 | 將探測結果區分為「存在」「確認不存在」「無法判定」。只有能可靠解析、位於可存取的本機固定磁碟，且可確認路徑不存在的項目才列入候選。 | 權限不足、磁碟離線、網路或卸除式磁碟、虛擬資料夾、無法安全判定的重新解析點，以及任何解析或探測失敗的項目。 |

兩種模式都只處理目前使用者的登錄資料，保留 `Bags\AllFolders`、未知資料及範圍外的設定。若移除一個父節點會連帶刪除未確認可清理的子節點，則不移除整個分支。

## 登錄資料與限制

掃描範圍為下列兩個機碼：

```text
HKEY_CURRENT_USER\Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\BagMRU
HKEY_CURRENT_USER\Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\Bags
```

- `BagMRU` 是樹狀結構。父層的數字 `REG_BINARY` 值包含子項的 Shell Item 資料，`MRUListEx` 保存子項的使用順序。數字值的名稱不是資料夾名稱，也不是 `Bags` 的編號。
- 節點上的 `NodeSlot` 連到 `Bags\<編號>`，後者保存檢視設定。不是每個節點都有 slot；反向索引必須涵蓋所有可讀節點，而不只是符合清理條件的節點。
- `BagMRU` 根層可見 `NodeSlots`。在確認其配置和釋放規則前，不猜測內容或改寫它。能刪除一個登錄項目，不代表 Explorer 已能重用該名額。
- Windows 有公開的 [Shell PIDL](https://learn.microsoft.com/windows/win32/shell/namespace-intro#identifying-namespace-objects)、[ILCombine](https://learn.microsoft.com/windows/win32/api/shlobj_core/nf-shlobj_core-ilcombine)、[路徑轉換 API](https://learn.microsoft.com/windows/win32/api/shlobj_core/nf-shlobj_core-shgetpathfromidlistex) 和 [SHGetFileInfo](https://learn.microsoft.com/windows/win32/api/shellapi/nf-shellapi-shgetfileinfow)，但不等於 `Bags`／`BagMRU` 有穩定的公開寫入契約。核心以 Desktop PIDL 為起點合併 PIDL，並分別嘗試取得檔案系統路徑和 Shell 顯示名稱；沒有可用 PIDL 或 Shell API 查詢失敗時，名稱可能留白。若 Shell 屬性查詢失敗，仍不能推論該項目不存在或屬於虛擬項目。可參考 [Plaso 的唯讀解析器](https://github.com/log2timeline/plaso/blob/main/plaso/parsers/winreg_plugins/bagmru.py)理解樹與 MRU 索引，不將其當作寫入規格。

## 備份與還原策略

**系統還原點只能作為額外保險，不是本工具的主要備份或復原機制。** 系統還原會回復較大範圍的系統狀態（包含登錄設定及已安裝程式），需要時可影響整台電腦；不應為了只還原檔案總管的檢視設定而依賴它。是否能復原這兩個特定 ShellBag 子樹，也不作保證。若系統已啟用系統保護，可在重大變更前額外建立還原點，但仍須使用本工具自己的備份。

### 手動備份（開發及緊急救援）

1. 使用要清理的同一個 Windows 帳戶，在登錄編輯器中分別匯出 `BagMRU` 和 `Bags` 兩個子樹；確認匯出範圍是選取的分支。也可使用 `reg export`，例如：

   ```powershell
   reg export "HKCU\Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\BagMRU" "C:\ShellBagBackup\BagMRU.reg"
   reg export "HKCU\Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\Bags" "C:\ShellBagBackup\Bags.reg"
   ```

2. 兩份檔案作為同一時間點的配對備份保存。匯出成功後，確認檔案存在且可讀；備份可能含有資料夾路徑等隱私資訊，存放於受保護的本機位置，不要上傳或納入版本控制。
3. `.reg` 匯入是合併，不是完整覆蓋：它能加回匯出的資料，但不會移除清理後新增的資料。如果 Explorer 已重用 slot 或更新設定，直接匯入舊檔可能造成 `BagMRU` 和 `Bags` 不一致。因此手動匯出適合緊急救援，不應作為工具內「還原」按鈕的實作方式。

### 工具內備份與復原（任何登錄寫入的必要條件）

1. 在套用前，備份兩棵 ShellBag 子樹，並另外記錄這次變更涉及的每個機碼和值之原始狀態，包含原本不存在的項目。備份成功後讀回驗證；備份失敗或不完整時中止清理。
2. 將備份與清理計畫關聯，記錄掃描時間、Windows 版本、變更項目及備份位置。寫入前重新讀取相關資料；若 Explorer 已修改狀態、候選資料夾存在狀態改變或登錄內容與預覽不符，要求重新掃描，不套用舊計畫。
3. 復原時只還原本次修改的項目，不盲目把整份舊快照覆蓋到目前登錄。如果偵測到 slot 已被重用、設定已變更或無法安全合併，停止復原、保留備份並明確報告衝突，避免覆蓋使用者的新設定。
4. 在測試帳戶模擬部分寫入失敗並驗證失敗復原；若復原也失敗，明確回報、保留備份及足以診斷的錯誤資訊，不宣稱操作成功。

## 實作規劃

### 1. 唯讀掃描與路徑解析

1. **已完成初版：** `ShellBagCore` 加入方案，以 x64 靜態程式庫供 GUI 連結，並定義唯讀掃描結果介面。
2. **初版完成：** 核心以唯讀權限檢查兩個機碼的節點、數字值、`MRUListEx`、`NodeSlot` 和 slot 參照，回傳節點與診斷。
3. **初版完成：** 檢查 Shell Item 二進位資料的類型、長度、項目界線及終止符號；沿父子關係以 Desktop PIDL 為起點重建絕對 PIDL，並透過 Shell API 嘗試取得檔案系統路徑。虛擬項目、無效資料及缺少父/子資料皆以不同狀態保留；不能轉換不代表路徑不存在。此為唯讀初版，仍須使用獨立帳戶驗證不同 Shell 項目格式。
4. 讓掃描器、解析器與 Qt UI 分離；核心解析與規則測試使用合成資料，不依賴真實帳戶的登錄內容或 Qt。

**驗收：** 方案能建置核心程式庫和 GUI，GUI 能呼叫核心唯讀掃描；能列出節點、可解析的路徑、slot 對應及異常。遇到截斷資料、缺少子項或重複 slot 時由核心回報，且不寫入登錄。路徑解析初版已實作，獨立帳戶整合驗收尚未完成。

### 2. 指定資料夾的清理預覽（第一個可用版本）

1. 在 GUI 加入資料夾選擇與「包含此資料夾」選項，將選項傳給核心；由核心按路徑元件比對，不用字串前綴決定歸屬。
2. 由核心回傳預覽項目和候選／略過原因，GUI 顯示路徑、`NodeSlot` 與摘要數量；預覽不申請寫入權限。

**驗收：** 測試同名前綴、巢狀子資料夾、尾端分隔符、路徑大小寫與重新解析點；根目錄不作為第一版的清理目標。預覽結果符合選取範圍，不改變任何登錄值。

### 3. 已不存在資料夾的清理預覽

1. 在核心加入三態路徑探測。先確認所在磁碟及可驗證的上層路徑可存取，再以 Win32 回傳的狀態區分找不到與其他錯誤；不把單一 `exists() == false` 當成刪除依據。
2. 核心回傳無法判定的原因，由 GUI 顯示；掃描放在背景執行並可取消，避免 UI 因查詢而停住。

**驗收：** 測試實際不存在、上層不存在、權限不足、磁碟離線及探測失敗。只有具備足夠證據的項目列為候選。

### 4. 在測試帳戶驗證寫入與還原

1. 在獨立測試帳戶或 VM 建立已知的資料夾檢視設定，觀察 Explorer 建立、變更及重用 slot 時，`MRUListEx`、數字值、子機碼、`NodeSlot`、`Bags` 與 `NodeSlots` 如何變動。
2. 在核心依驗證結果產生刪除計畫。同步處理父層索引、數字值及子機碼，保留其餘 MRU 順序；只清除確定沒有保留節點引用的 `Bags`。對於資料不一致、未知格式或未確認可清的子樹，不開放套用。
3. 在核心按「備份與還原策略」實作可驗證、與清理計畫關聯的備份、套用前重新核對，以及失敗復原。復原只還原本次修改的項目；偵測到狀態變更或衝突時停止，不盲目覆蓋。GUI 負責呈現影響並取得明確確認，不自行修改登錄。

**驗收：** Explorer 重新啟動後，目標設定被重設，非目標設定保留，新設定可儲存且可重用釋放的 slot；備份驗證成功，復原可還原本次修改，衝突時能安全停止。記錄實測的 Windows 版本與組建，未通過驗收的環境維持唯讀。

### 5. 開放使用者確認後套用

1. 只在已驗證的環境開放套用。GUI 先顯示核心產生的影響摘要與備份位置，經使用者明確確認後才要求核心執行，不自動終止 Explorer。
2. 套用後由核心重新掃描，GUI 顯示成功、略過及失敗結果，並提供依上述策略執行的還原入口。備份含有可能還原資料夾路徑的資料，只保存在使用者指定的本機位置，不納入版本控制。

## 開發環境

1. 使用 Visual Studio 開啟 `ShellBagCleanup.slnx`。需安裝 C++ 桌面開發工具、Windows SDK、MSVC `v145` 和 Qt Visual Studio Tools（Qt/MSBuild），從方案建置核心和 GUI。
2. 在 Qt Visual Studio Tools 中註冊可供 MSVC x64 使用的 Qt 6.11，註冊名稱與專案設定的 `Qt6.11` 一致。專案使用 Qt Core、GUI、Widgets 與 C++23。
3. 選擇 `Debug | x64` 或 `Release | x64` 建置。啟動後按「Scan registry (read-only)」可執行唯讀掃描。

### 執行核心檢查

目前的獨立測試未加入方案或 Test Explorer。在 x64 Native Tools Command Prompt 中，先切換到方案建置產生的 `x64\Debug` 資料夾，再執行：

```bat
cl /nologo /EHsc /std:c++20 /W4 ..\..\ShellBagCoreTests\ShellBagCoreTests.cpp ..\..\ShellBagCore\ShellBagCore.cpp /Fe:ShellBagCoreTests.exe
.\ShellBagCoreTests.exe
```

不加參數只測試合成 Shell Item 二進位資料；加上 `--live` 則額外唯讀掃描目前使用者的實際登錄，不修改登錄。測試結果僅顯示統計數字，不印出資料夾名稱。
