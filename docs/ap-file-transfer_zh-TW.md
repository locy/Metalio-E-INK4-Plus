# 470 網頁檔案傳輸實現

[简体中文](ap-file-transfer.md) | **繁體中文**

本文說明 `xingzhi-ai-470` 的熱點與 WIFI 網頁檔案傳輸實現，包含網路生命週期、資料處理、流控、記憶體、檔案保護和 S31 配置。實際行為以原始碼和 `sdkconfig` 為準。

## 1. 使用方式與服務邊界

網頁檔案管理提供兩種連線方式，頁面資源內建，無需外網。

- **熱點傳輸**：在傳輸頁開啟 `Metalio-xxxx` 熱點，電腦或手機連線後訪問 `http://192.168.4.1/`。
- **WIFI傳輸**：在傳輸頁選擇“WIFI傳輸”，頂部保留傳輸方式選項，下方掃描時僅顯示一條居中提示，完成後先顯示掃描結果，再展開“已儲存”和“未儲存”兩個列表。各組標題顯示網路數量，列表帶獨立邊框，並各自按訊號強度從高到低排列。列表框高度隨各組網路數量自適應，並限制在傳輸外框內；超出時僅在各自框內上下滑動條目，標題和邊框底線始終可見，不顯示頁碼或翻頁按鈕。“刷新”按鈕位於未儲存列表框下方，與列表及內容底部保留間距。附近沒有已儲存網路時，該組縮小並居中顯示“附近暫無已儲存網路”。點選已儲存網路使用現有密碼連線；未儲存的加密網路需要輸入密碼，開放網路直接連線。點選訊號右側的圓框“!”可重新輸入密碼連線，適用於已儲存和未儲存網路。連線失敗後再次點選可重新輸入密碼。
- 連線成功後在傳輸頁內容區顯示裝置網址及二維碼，點選“返回列表”可繼續選擇網路。手機或電腦連線同一個 Wi-Fi 後，訪問裝置顯示的網址即可上傳、下載和管理檔案，無需重啟裝置。網址由路由器分配，重新連線後可能變化。
- 切換傳輸方式或離開傳輸頁會關閉網頁服務。選中 AP 或 WIFI 傳輸後，從準備、掃描到網頁傳輸期間均保持喚醒和網路，不因長時間無操作自動待機或關閉網路；HTTP 連線超時僅清理失效連線，不停止網頁服務或熱點。路由器若啟用訪客網路隔離或客戶端隔離，同一 Wi-Fi 內的裝置仍可能無法互訪。

兩種連線方式共用檔案管理網頁、上傳協議及檔案保護邏輯。服務使用明文 HTTP/WebSocket，未設定訪問密碼；請只在可信網路啟用，網路內可訪問裝置的客戶端能夠讀寫 SD 檔案，包括儲存的 Wi-Fi 配置。

- 網頁、目錄、容量、檔案管理和下載使用 HTTP。
- 上傳使用當前網頁主機同埠的 `/ws/upload`，由 HTTP 握手升級為 WebSocket。
- WebSocket 同時承載開始、完成、取消、心跳命令，二進位檔案正文，以及裝置進度。
- 瀏覽器維護序列佇列，每個檔案使用獨立連線；裝置同一時間只接受一個上傳任務。
- 熱點模式為開放 AP；Wi-Fi 模式使用選定網路的現有安全配置。網頁服務均與 STA 配網門戶分離。

## 2. 原始碼位置與職責

- [ap_transfer.cc](../main/business/transfer/ap_transfer.cc)：AP/HTTP 啟停、路由、WebSocket 會話、資料解壓、檔案寫入和提交。
- [ap_transfer.h](../main/business/transfer/ap_transfer.h)：傳輸服務對外入口。
- [ap_request_worker.cc](../main/business/transfer/ap_request_worker.cc)：內部有界非同步請求佇列、PSRAM 工作任務及停止屏障。
- [fileman.html](../main/ui/apps/cloud/ap/fileman.html)：檔案管理介面、佇列、壓縮、傳送背壓、進度與取消。
- [cloud_screen.cc](../main/ui/apps/cloud/cloud_screen.cc)：頁面無線模式切換與結果回傳。
- [pack_ap_fileman.py](../tools/assets/pack_ap_fileman.py)：生成公共頁面資源與中英文語言入口，分別壓縮為 gzip。
- [SdCardManager.cc](../main/boards/common/storage/SdCardManager.cc)：SD 掛載、匯流排配置及 DMA 對齊中轉緩衝。
- [wifi_station.cc](../components/esp-wifi-connect/wifi_station.cc)：STA 啟停及每次啟動時應用功率限制。
- [config.h](../main/boards/metalio-e-ink4-plus/config.h)：470 的板級 Wi-Fi TX 功率請求上限。
- [sdkconfig.defaults.esp32s31](../sdkconfig.defaults.esp32s31)：S31 預設配置；當前建置配置見 [sdkconfig](../sdkconfig)。

引腳和外設參數繼續以板型配置為準，本檔案不復制引腳表。

## 3. AP 與服務的生命週期

熱點啟動入口為 `ApTransferStart()`，主要順序如下：

1. 序列保護無線切換，檢查待機約束及是否已經啟動。
2. 準備事件迴圈、AP 網路介面及 DHCP 地址。
3. Wi-Fi 未初始化時建立驅動；已經初始化時暫停原 STA，記錄恢復所需狀態。暫停標誌先於停止掃描和射頻生效；後台連線回呼檢查暫停狀態與當前模式，模式切換期間的配置、連線錯誤結束本次嘗試，不觸發斷言重啟。
4. 切換到純 AP，啟動熱點，關閉 Wi-Fi 省電，設定本板型最大 TX 功率。
5. 建立獨立上傳任務和檔案管理任務，再啟動埠 80 的 HTTP 服務，註冊普通路由和 `/ws/upload`；不增加埠或更改瀏覽器協議。

啟動中途失敗走已有關閉路徑，避免遺留半初始化服務。無線切換複用單個後台任務，頁面存續期間以通知阻塞等待，棧優先使用 8 KiB PSRAM；離頁提交停止請求，關閉完成後退出並釋放棧。熱點模式的 UI 不等待 HTTP、Wi-Fi 或工作任務退出。

Wi-Fi 模式在掃描和連線任務完成關聯及 DHCP 後呼叫 `WifiTransferStart()`，借用網路頁持有的 STA，僅啟動同一套 HTTP 服務，不建立熱點、不接管 STA 射頻。傳輸頁的射頻任務先完成舊熱點關閉，再在內容區建置 WIFI 面板。切換模式或退出時，面板中斷掃描或連線任務，關閉檔案服務後釋放本地 STA，恢復進入前的網路管理狀態；不等待射頻任務退出，避免雙方相互等待。掃描記錄和掃描任務棧優先使用 PSRAM；連線任務會儲存網路配置到 NVS，因此使用內部 RAM 棧，以滿足 Flash 寫入期間關閉快取的要求。密碼鍵盤在開啟輸入頁時建立，關閉輸入頁後釋放按鍵。

停止入口 `ApTransferStop()` 先禁止新請求並標記上傳取消，關閉所有已登記客戶端 socket 的讀寫方向，喚醒包括半個報頭、上傳正文和檔案響應在內的阻塞讀寫。兩個工作佇列排空後再停止 HTTP；此時 SDK 關閉連線並投遞會話回收，上傳任務處理完這些回收項後退出，再退出檔案管理任務，最後關閉 Wi-Fi。啟動中途失敗也走同一順序，不直接在註冊路由失敗處停止仍有非同步請求的 HTTP 服務。按呼叫參數及原 STA 狀態恢復聯網；切換 U 盤或待機等路徑可以不恢復 STA。

上傳期間允許瀏覽目錄、讀取容量和追加瀏覽器佇列；無關檔案仍可新建、刪除、改名或移動。裝置拒絕操作當前上傳目標、刪除或改動其父目錄，以及將其他專案改名或移動到當前目標。目標路徑借用活動會話緩衝，受上傳狀態鎖保護，完成或失敗時清除。上傳期間禁止下載，網頁點選檔案也只提示，不跳轉離開上傳頁。HTTP 服務只解析和分派請求，上傳與檔案管理分別在獨立任務處理。上傳開始、提交和清理與檔案目錄變更共用遞迴互斥，防止路徑校驗與執行之間發生競態；上傳中的分塊寫入不持有該管理鎖，由同卷 FatFs 鎖保護實際 SD 操作。目錄快照建置完成後提前釋放管理鎖，再傳送 JSON，慢客戶端不會因此長期佔用管理鎖。物理 SD 卡和匯流排仍共享，目錄掃描、遞迴刪除或檔案提交仍可能影響吞吐和中繼資料操作延遲。裝置其他業務也必須避免操作上傳目標檔案；這裡只保護傳輸服務自身的操作。

## 4. 資料鏈路總覽

```mermaid
flowchart TD
    A[瀏覽器按塊讀取本地檔案] --> B{上傳編碼}
    B -->|EPUB / identity| C[原始檔案位元組]
    B -->|其他檔案 / zlib| D[連續壓縮流]
    C --> E[組裝 WebSocket 二進位訊息]
    D --> E
    E --> F[瀏覽器待傳送緩衝背壓]
    F --> G[TCP 位元組流 / Wi-Fi]
    G --> H[裝置 TCP 接收快取]
    H --> R[HTTP 解析並移交 SDK 非同步請求]
    R --> I[上傳任務收完整幀並解除掩碼]
    R --> Q[檔案管理請求佇列 / 獨立檔案任務]
    I --> J{會話編碼}
    J -->|identity| K[fwrite 寫臨時檔案]
    J -->|zlib| L[inflate 分批輸出]
    L --> K
    K --> M[完成命令 / 校驗 / 同步 / 提交]
    M --> N[done 返回瀏覽器]
```

當前應用層在獨立 `ap_upload` 任務中執行“接收一幀 → 解壓/寫入 → 完成非同步請求”。`ap_files` 獨立處理目錄、容量和檔案管理請求，HTTP 服務任務不再等待正文接收、解壓、寫卡或遞迴刪除。每個連線至多一個 SDK 非同步請求在途；SDK 完成通知後才恢復該連線的讀取，以 TCP 接收視窗形成背壓。每個任務佇列固定 8 項，全服務最多 4 個客戶端，上傳會話也受 4 個名額限制；佇列儲存請求描述符，不另行復制多幀正文。這是有界單幀處理，未增加接收/寫卡雙緩衝流水線。底層 Wi-Fi 和 TCP 仍可快取後續資料。

SDK 預設處理 WebSocket PING/CLOSE，PONG 繼續投遞上傳任務，用於現有心跳確認。CLOSE 不非同步移交，避免 SDK 在請求完成前回收會話；關閉回呼只投遞上傳任務進行檔案清理與記憶體釋放。接收失敗會關閉連線讀寫並完成非同步請求，隨後 SDK 回收會話。客戶端描述符登記鎖保證退出時的 shutdown 不會誤操作已關閉並複用的描述符。

## 5. 上傳協議與狀態

### 5.1 開始與準備

瀏覽器先檢查容量及佇列預留空間，建立連線後傳送文字 JSON。例如上傳一個 12345 位元組的 EPUB：

```json
{"op":"start","id":"upload-1","path":"/","name":"example.epub","size":12345,"replace":false,"encoding":"identity"}
```

裝置檢查名稱、目錄、大小、容量、同名保護和遺留臨時檔案，建立 `.part` 後返回：

```json
{"event":"ready","id":"upload-1","state":"receiving","total":12345,"received":0,"written":0,"wire":0,"active":true,"error":"","chunk":4096,"encoding":"identity"}
```

瀏覽器檢查任務 ID、計數、狀態、分塊大小和編碼一致後才傳送正文。會話在握手後的首條資料到達時建立，適配當前 ESP-IDF 6.1 握手處理流程。

任務 ID 長度為 1～31 個字元，僅接受小寫字母、數字和連字元。任務歸屬建立它的連線，其他連線不能傳送正文、取消或完成該任務。裝置保留最近一個任務結果，拒絕該 ID 的重複上傳。

開始失敗返回 `event:"error"` 和錯誤說明。編碼不支援或協商不一致時停止，不靜默切換編碼。

### 5.2 正文、進度與完成

正文以二進位訊息傳送，最後一塊可短於約定塊大小。線上載荷跨過每個進度邊界後，裝置推送 `event:"progress"`；進度用於展示和校驗，不驅動瀏覽器續發。

- `total`：宣告的原檔案位元組數。
- `wire`：收到的二進位載荷位元組數，不含 WebSocket/TCP/IP 幀頭。
- `received`：交給寫入函式的原檔案位元組數；壓縮模式下是解壓後的數量。
- `written`：`fwrite()` 實際返回的寫入位元組數，不代表最終同步已完成。

瀏覽器百分比及速率按 `received` 計算。壓縮模式的原檔案處理速度可能高於線上載荷速度；比較吞吐時應同時看原檔案大小、`wire` 和總耗時。頁面繪製最多約每 100 ms 更新一次。

正文和壓縮尾部全部排入 WebSocket 後，瀏覽器傳送：

```json
{"op":"finish","id":"upload-1"}
```

同一連線的有序傳輸保證完成命令排在此前正文之後。裝置驗證透過後立即返回最終接收進度並進入 `saving`；同步及提交成功後返回 `done`、`active:false`。瀏覽器只有確認 `done` 且寫入量等於檔案大小，才結束本項並開始下一項。

狀態路徑為 `receiving → saving → done`；錯誤和取消分別結束為 `failed`、`cancelled`。

檔案提交成功後使閱讀書庫快取失效，下次進入書架時重新讀取當前目錄頁；AP 刪除（含部分刪除）、改名、移動及備份恢復也同步失效快取。失敗或取消的上傳不按成功提交處理。桌布在進入應用時按頁讀取 `metalio/e-ink/wallpaper` 本層；書籍需位於 `metalio/e-ink/books` 或其子目錄，上傳到其他位置不會自動加入應用列表。App 推送書籍下載完成後已有書庫快取失效處理，桌布同樣在進入應用時重新讀取當前目錄頁。

書架按當前目錄的列舉順序分頁，桌布、字型及字型匯入僅顯示各自根目錄中的檔案，不遞迴收集全庫或執行全列表排序。書架先交付當前頁的檔名和目錄型別，首幀提交後再按可見項讀取大小、修改時間、可選閱讀進度及封面；逐項更新元件，沿用螢幕刷新合併機制。字型和桌布按當前頁讀取所需展示屬性，再按記憶體預算預取相鄰頁。首屏不等待輕量計數，計數完成後顯示準確總頁數；下一頁繼續目錄遊標，上一頁可能在後台重新列舉。離頁、待機和介質切換取消任務並關閉控制代碼，完成後無常駐掃描任務。字型列表保持每頁九項的 3×3 網格，支援滑動翻頁和位置捲軸，僅列出字型目錄根層檔案，不增加底部翻頁按鈕；源字型匯入同樣按頁載入，副檔名不區分大小寫。

目錄頁快取上限為 64 KiB，且不超過當前內部空閒記憶體的八分之一或總空閒記憶體的十六分之一；最多保留八頁，單次最多向後預取四頁，逐頁檢查時間預算。書架封面與桌布縮圖共享最多 2 MiB 的像素快取，按可用 PSRAM 的一半和至少 2 MiB 的保留餘量進一步收縮；內部空閒記憶體不足 50 KiB 時停止縮圖預取。快取按路徑、檔案大小、修改時間和顯示尺寸匹配，檔案變更、離頁、待機或介質切換時清理。命中預取頁時直接顯示；未命中時先保留原頁，等待超過約 180 ms 才顯示一次載入提示。書架資料夾支援長按選擇並遞迴刪除。書架批次刪除在後台短任務中執行，使用居中彈窗顯示移除或停止狀態；點選取消、按返回鍵、離開書架或暫停 SD 訪問時請求停止，當前單書及其附屬資料清理完成後不再處理下一項。已移除檔案不恢復；留在書架時，未完成項保留選擇供重試。資料夾按兩遍順序列舉先處理書籍再處理輔助檔案，不儲存整目錄路徑列表。封面中央顯示型別名，底部顯示資料夾名稱，超長省略；書架標題在子目錄顯示 `~/一級/二級` 形式的相對路徑，超長時中間省略。進出書籍子目錄在名稱頁就緒後執行推白。書架、桌布、字型及源字型匯入列表的多選按檔案標識跨頁保留，移除操作處理所有已選項；全選或取消全選僅影響當前頁。批次選擇時，返回與 Home（含長按）優先取消當前批次操作，保留當前頁面和目錄，不觸發翻頁或跳轉；書架刪除進行中則先請求停止。書架、桌布、字型及源字型移除期間禁止自動待機，任務結束或取消後恢復自動待機計時；電源鍵短按仍可主動待機，書架刪除在當前單書清理完成後停止。切換書籍目錄或退出多選時清除選擇。桌布和字型不支援子目錄載入。目錄頁不為未啟用的進度角標查詢單書記錄；書架相鄰頁僅預取名稱和目錄型別，不執行 stat、查詢進度或讀取封面。可見封面按需解析，EPUB 封面讀取不解析章節目錄。已確認沒有封面的書籍按路徑、大小和修改時間快取結果，避免同一版本重複解析；I/O 或解碼失敗不記作無封面，可重試。

The bookshelf pages through its current directory in enumeration order; wallpaper, font and source-font import lists include only files directly in their respective roots, without recursive inventory or full-list sorting. Bookshelf pages publish names and directory types first; wallpaper and font pages read the display attributes they need. Nearby pages are prefetched within a memory budget. The first page does not wait for lightweight counting; the exact total appears when counting finishes. Next-page reads continue the cursor; previous pages may require background re-enumeration. Navigation away, standby and media transitions cancel work and close handles; no scan task remains after completion. Fonts retain the nine-entry 3×3 grid, swipe paging and a position scrollbar; only files directly in the font roots are listed, without bottom page buttons. Source-font imports also load by page, with case-insensitive extensions.

Directory-page caching is capped at 64 KiB, one eighth of currently free internal memory and one sixteenth of total free memory. It retains at most eight pages and prefetches up to four following pages, checking its time budget between pages. Bookshelf covers and wallpaper thumbnails share a pixel cache capped at 2 MiB, further limited to half the available PSRAM while retaining at least 2 MiB. Thumbnail prefetch stops below 50 KiB of free internal memory. Cache keys include path, file size, modification time and display bounds. File changes, navigation away, standby and media transitions clear caches. Prefetched pages display directly; cache misses retain the old page briefly and show a single loading hint after about 180 ms. Bookshelf folders support long-press selection and recursive deletion. Batch removal runs in a background task, with a centered dialog showing removal or stopping status. Cancel, Back, leaving the bookshelf or pausing SD access requests a stop; the current book and its associated cleanup finish before further items are skipped. Removed files are not restored; while the bookshelf remains open, unfinished selections remain available for retry. Folder removal uses two enumeration passes, processing books before auxiliary files without retaining a full directory path list. Folder covers show the folder type in the center and the folder name below, ellipsized when needed. The shelf title shows a relative path such as `~/level1/level2` in subfolders, with middle ellipsis when too long. Entering or leaving a book folder requests a white transition when the names page is ready. Bookshelf, wallpaper, font and source-font import selections persist across pages by file identity, and removal processes all selected items. Select all or deselect all affects the current page only. During batch selection, Back and Home, including long presses, cancel the batch operation before paging or navigation and keep the current page and directory. Active bookshelf deletion receives a stop request first. Automatic standby is inhibited during bookshelf, wallpaper, font and source-font removal, and its inactivity timer restarts after completion or cancellation. A short power-key press can still request standby; bookshelf deletion then stops after the current book cleanup finishes. Changing the book directory or leaving selection mode clears selections. Wallpaper and font loading do not support subfolders. Directory pages do not query per-book progress when progress badges are disabled. Bookshelf adjacent-page prefetch reads names and directory types only, without stat calls, progress queries or cover reads. The bookshelf publishes names and directory types first. File size, modification time, optional progress and covers load per visible item after the first frame is submitted. Widget updates reuse the existing display refresh coalescing. Visible covers load on demand, with chapter-navigation parsing skipped for EPUB cover reads. Confirmed missing covers are cached by path, size and modification time to avoid repeated parsing; I/O and decoding failures remain retryable.

點選字型後後台驗證並應用，成功後儲存字型選擇；失敗保留原字型。TTF/OTF 按 1px 調節，範圍 20–80px，首次使用 40px；EF 顯示檔案內字號，不提供字號加減。所有加減支援長按，鬆手後提交一次設定。長按字型進入多選，可全選當前頁檔案、取消及刪除；翻頁保留選擇，字型僅支援根目錄檔案；刪除當前字型時先解綁正文引用並切換至剩餘或預設字型。源字型與 EF 獨立刪除。源字型直接載入期間須保留在 SD 卡上，字形按需讀取和渲染；整頁圖片書籍儲存文字設定，進入文字書籍後生效。

Selecting a font validates and applies it in the background, saving the selection only on success and retaining the current font on failure. TTF/OTF sizes change in 1px steps from 20–80px, initially 40px. EF displays its embedded size with size adjustment disabled. Hold adjustment buttons to repeat; settings commit once on release. Long-press a font for selection, select all files on the current page, cancel or delete; selection persists across page changes and only root-level font files are listed. Deleting the active font first detaches reading references and switches to a remaining or default font. Source fonts and EF files are deleted independently. Keep an active source font on the SD card because glyphs are read and rendered on demand. Image-only books retain text preferences for subsequent text books.

直接應用複用驗證成功的字型實例。分頁使用獨立的測寬檢視，從字型度量表讀取像素步進，分頁與繪製共用同一步進；支援快速查詢的字型無需為測寬載入輪廓，不支援時回退完整字形度量。BMP 步進可選佔用 128 KiB PSRAM 快取，申請失敗時沿用完整度量路徑，非 BMP 字元按需測量。繪製前分批預熱當前頁字形，已快取的批次直接複用。完整度量和 A8 點陣圖採用四路組相聯快取，減少字形相互覆蓋；點陣圖快取按 PSRAM 餘量申請，最多 1 MiB，記憶體不足時回退 384 KiB。同一原始檔的不同字號共享檔案控制代碼及最多 2 MiB 的四路 LRU 原始資料快取，小檔案按實際長度縮減；不足時依次回退 256 KiB、64 KiB 視窗和直接讀取，最後一個字號關閉時釋放。原始檔路徑、大小或修改時間變化時重新建立快取；預取失敗時重試本次所需範圍。快取隨字型關閉釋放。待機期間已開啟字型仍提供準確的字形度量，供在途開書分頁完成收尾；新字型開啟、未快取點陣圖生成和字形預熱暫停，閱讀任務結束後再關閉字型。正文繪製後再啟動整書頁數統計，翻頁中斷後保留已完成章節的統計；沉浸閱讀中的排版狀態隨正文更新，不單獨刷新底欄。FreeType 保留字形 hinting，字形解釋和柵格化使用最佳化編譯。字型讀取及渲染錯誤日誌保留 FreeType 錯誤碼和字形索引；同一字型實例的重複錯誤按 5 秒間隔限頻，並記錄抑制次數。缺字及正常待機取消不列印錯誤日誌。

Direct application reuses the validated font instance. A separate layout view reads pixel advances from the font metric tables and shares those advances with drawing. Supported fast queries avoid loading glyph outlines just to measure width; unsupported fonts fall back to full glyph metrics. An optional 128 KiB PSRAM cache retains BMP advances. Allocation failure uses full metrics, and non-BMP characters are measured on demand. Visible-page glyphs are warmed in batches, and cached batches are reused immediately. Full metrics and A8 bitmaps use four-way set-associative caches to reduce collisions, with a bitmap budget of up to 1 MiB according to available PSRAM, falling back to 384 KiB under memory pressure. Sizes of the same source font share a file handle and a four-way LRU raw-data cache of up to 2 MiB, reduced for smaller files. Allocation failure falls back to 256 KiB, 64 KiB, and then direct reads. The last font instance releases the shared source. A changed source path, size, or modification time creates a new cache. Failed prefetches retry only the requested range. Caches are released when the font closes. During standby, open fonts continue to provide accurate glyph metrics so in-flight book opening can finish pagination. New font opens, uncached bitmap generation and glyph prewarming pause; fonts close after reading tasks finish. Whole-book page counting starts after the page is drawn and retains completed chapter counts when interrupted by navigation. During immersive reading, layout status updates with the text page instead of refreshing the footer separately. FreeType retains glyph hinting and uses optimized compilation for glyph interpretation and rasterization. Font read and render logs include FreeType error codes and glyph indices. Repeated errors from the same font instance are limited to one message per five seconds, including the suppressed count. Missing glyphs and normal standby cancellation do not produce error logs.

後台正在編排時仍接受應用請求，取消舊編排並待其退出後，在獨立任務中開啟和驗證字型；UI 不等待字型檔案載入，驗證成功才更新字型偏好，失敗保留原字型。等待期間再次選擇字型時使用最新選擇；待機期間保留未應用的選擇，恢復閱讀後繼續應用。新正文接入前保留舊元件引用的字型。字號改變後先準備當前頁：TXT 使用源位元組位置，章節書使用內容塊及塊內偏移生成首屏，再後台重建完整分頁並對齊內容位置。

Requests are accepted during background layout. After the old layout stops, a separate task opens and validates the font without blocking the UI on file loading. Preferences change only after validation succeeds, and failure preserves the previous font. A newer font choice replaces a pending selection. Standby retains an unapplied selection for resumption. Fonts referenced by existing controls remain alive until the new page is attached. Size changes prepare the current page first: TXT uses its source byte position, while chaptered books use a content block and offset. Full pagination then rebuilds in the background and aligns to the source position.

正文最多同時保留當前顯示頁和後續兩頁的預渲染結果。預取使用獨立導航遊標，不修改閱讀位置或儲存進度；順序翻頁命中後直接發布已有結果，不重複準備當前頁；背景、文字抗鋸齒和下劃線變化會作廢已有預渲染結果。預取按可用 PSRAM 和最大連續塊控制，預留至少 2 MiB，兩個預取頁合計不超過可用空間與已有預取快取之和的一半；記憶體緊張時減少或停止預取，翻頁繼續使用按需準備。新操作可中斷不匹配的預取，字號、排版、方向變化及離頁、待機會作廢快取；TXT 後台索引在預取期間暫停，完成後恢復。混合圖文和整頁圖片沿用原有圖片路徑。

Text rendering retains at most the displayed page and two subsequent pre-rendered pages. Prefetch uses independent navigation cursors without changing the reading position or saving progress; sequential turns publish a cached result without preparing the page again. Background, text antialiasing, and underline changes invalidate pre-rendered results. Available PSRAM and the largest contiguous block constrain prefetch. At least 2 MiB is reserved, and the two prefetched pages use no more than half the sum of free PSRAM and existing prefetch storage. Memory pressure reduces or stops prefetch, with on-demand preparation remaining available. New operations can interrupt unrelated prefetch. Font size, layout or orientation changes, leaving reading, and standby invalidate the cache. TXT background indexing pauses during prefetch and resumes afterward. Mixed-content and image-only pages retain their existing image paths.

## 6. 壓縮機制

### 6.1 identity 與連續 zlib

EPUB 按原副檔名判斷，不區分大小寫，使用 `identity`：整個 EPUB 容器逐位元組原樣傳輸，不展開章節和圖片，也不再次壓縮其內部 ZIP 資料。

其他檔案在瀏覽器可建立 `CompressionStream("deflate")` 時協商 `zlib-stream-v1`。這是一條完整檔案的 zlib 包裝 DEFLATE 流：

- 壓縮字典跨讀取塊和 WebSocket 幀保留，不逐塊重建。
- 壓縮器輸出與原始檔讀取塊不一一對應；小段輸出先聚合，尾部不足一幀也傳送。
- 裝置複用 `inflate` 狀態，以固定輸出緩衝迴圈解壓和寫入，不展開整個檔案。
- 裝置要求流結束、Adler-32 校驗透過、無尾隨資料，且原檔案位元組數精確匹配宣告。
- 空檔案在壓縮模式下仍傳送完整的空 zlib 流；identity 空檔案只執行開始與完成。

瀏覽器不能建立壓縮器時，從開始就使用 identity。連續壓縮一旦開始，執行中失敗即終止，不逐塊回退。當前只有 EPUB 被按型別排除，ZIP/JPEG 等其他已壓縮格式仍可能進入 zlib 路徑，收益需實測。

### 6.2 與網頁壓縮及掩碼的區別

頁面佈局、樣式和業務指令碼共用一份 `ap_fileman.js.gz`，中英文入口僅儲存語言字典與載入結構；標識圖片單獨提供，兩種語言共用。建置指令碼從現有頁面源和英文文案生成 gzip 資源並嵌入 Flash。裝置按當前語言返回入口，直接傳送壓縮資源，由瀏覽器展開和渲染，裝置不在 RAM 解壓頁面。

網頁 gzip、上傳應用層 zlib、EPUB 內部 ZIP 是不同處理層。上傳不啟用 WebSocket `permessage-deflate`；客戶端掩碼由 SDK 解除，屬於協議異或處理，不是壓縮或加密。

## 7. 傳送節奏與 TCP 流控

### 7.1 瀏覽器背壓

瀏覽器每次傳送前檢查 `ws.bufferedAmount`。超過閾值時，等待後重複檢查，同時響應取消和連線關閉；不是每傳送一幀固定休眠。

這個值表示瀏覽器尚未傳送出去的 WebSocket 資料，不涵蓋已進入網路和裝置的資料。閾值也不是絕對上限：檢查透過後再傳送一幀，會使待傳送緩衝繼續增加。傳送端根據瀏覽器待傳送緩衝控制速率，無需等待裝置進度確認後再傳送下一幀。

### 7.2 TCP 拆分、確認與停頓

TCP 傳遞連續位元組流，不保留應用訊息邊界。一個 WebSocket 幀可跨多個 TCP 段，一個 TCP 段也可包含不同幀的內容；SDK 按 WebSocket 幀頭長度重新組裝訊息。

接收端按位元組序號排序，ACK 確認連續收到的資料；啟用併成功協商 SACK 時，可以附加報告亂序到達的區間。缺口未補齊時，後續資料不能越過缺口交給上層，這會使同一連線上的正文、進度和心跳受到隊頭阻塞影響。

傳送還受接收視窗及傳送端擁塞控制約束。裝置應用讀取不及時會使 TCP 接收額度減少，額度歸零時對端暫停正常的新資料傳送，等待視窗恢復。應用讀走 socket 資料後可能釋放接收額度，無須等 SD 同步完成；但序列寫卡會延後下一次讀取，仍可能間接造成背壓。

TCP ACK、裝置 progress、裝置 done 分別對應協議棧接收、應用處理、檔案提交完成，不能相互替代。單看傳送間隔不足以區分瀏覽器節流、視窗限制、重傳或裝置處理耗時。

上傳連線在會話建立時啟用裝置端 `TCP_NODELAY`，設定失敗關閉連線。它用於減少裝置小訊息的 Nagle 等待，不修改瀏覽器 TCP 策略，也不能消除丟包、擁塞或寫卡停頓。

## 8. 緩衝與 SD 寫入

上傳相關大小在各自原始碼處維護，當前為：

- 原始檔讀取及 WebSocket 載荷：每塊最多 4 KiB。
- 瀏覽器待傳送緩衝檢查閾值：8 KiB；等待後每 5 ms 檢查。
- 裝置接收緩衝：4 KiB，加 1 位元組文字結束符。
- 壓縮模式解壓輸出：每批最多 16 KiB；zlib 滑動字典最多 32 KiB，另有狀態記憶體。
- 裝置進度：每跨過 64 KiB 線上載荷邊界反饋一次；完成、失敗及取消立即反饋。

上傳會話物件及接收緩衝按連線建立並複用，啟用 PSRAM 時僅從 PSRAM 分配，不回退擠佔內部 RAM。解壓輸出、zlib 狀態和字典按需分配於 PSRAM，identity 不建立解壓資源。連線關閉後由上傳任務釋放全部會話資源並歸還會話名額。

HTTP、上傳和檔案管理任務各用 16 KiB 棧，本專案啟用外部任務棧後均放 PSRAM；兩個工作任務只在熱點期間存在。佇列內容緩衝也放 PSRAM，控制塊和少量鎖/描述符登記使用靜態內部 RAM。SDK 非同步請求的中繼資料分配沿用 SDK 和系統堆策略，任務 TCB 仍有內部 RAM 成本；固定連線數與佇列長度限制其上界。新增任務棧共 32 KiB PSRAM，並非每個檔案新建任務。上述緩衝不是總記憶體預算，還需計算 Wi-Fi、lwIP、stdio/FatFs、任務及其他業務佔用；內部 RAM 和 DMA 歷史最低值仍需硬體驗收。

寫入路徑為 `fwrite → stdio → FatFs → SDMMC → SD 卡`。S31 掛載時準備共享的 4 KiB 對齊內部 DMA 中轉緩衝，供 SDK `dma_aligned_buffer` 使用；主機緩衝檢查拒絕 PSRAM 直接 DMA，使外部資料由 SDK 複製後按最多 8 扇區中轉。已對齊的內部資料仍可直接傳輸。相較此前 PSRAM 中轉方案增加約 4 KiB 內部 DMA 常駐佔用，釋放卡時回收；上傳緩衝、解壓緩衝和任務棧仍優先放 PSRAM。其他晶片保留 512 位元組內部 DMA 緩衝。此為隔離 S31 外部 DMA/cache 同步影響的保守配置，尚未真機確認超時根因。

同卷 FatFs 鎖保護 SD 訪問及共享中轉緩衝；USB 匯出必須維持本機與主機互斥。USB 工作任務按請求建立並退出，不在關閉路徑初始化 USB，也不因進入面板而預建工作任務。

## 9. 檔案保護與最終提交

上傳正文先寫入目標目錄的 `.cz-<檔名>.part`，原檔案在接收期間保持不動。容量按新檔案完整大小預留，不提前釋放舊檔案空間。

收到完成命令後先校驗長度及壓縮流狀態，再依次執行：

1. 推送 `saving`，介面顯示裝置儲存中。
2. `fflush()` 刷新 stdio 緩衝。
3. `fsync()` 請求檔案系統同步。
4. `fclose()` 關閉檔案並檢查結果。
5. 重新檢查目標狀態；顯式允許覆蓋時，將舊檔案改名為 `.cz-<檔名>.bak`。
6. 將 `.part` 改名為正式檔案；失敗時嘗試還原舊檔案，成功後清理備份。
7. 推送最終結果。

同步、關閉及提交與退出請求配合保護，寫入錯誤按已知 errno 區分空間不足、記憶體不足和 SD I/O 錯誤。通用 I/O 錯誤不推斷為 DMA 或容量問題。

瀏覽目錄或開始上傳時，恢復邏輯會清理未提交臨時檔案、恢復遺留備份；活動上傳目標及其相關臨時檔案會被跳過，其餘遺留備份仍正常恢復，避免管理操作覆蓋未恢復的原檔案。該方案保護正常斷線和可恢復的檔案操作失敗，不構成檔案系統級斷電原子事務；介質損壞、斷電及恢復邊界仍需真機驗證。identity 沒有額外的應用層整檔案雜湊校驗，驗收時需在主機比較原檔案和回讀檔案雜湊。

## 10. 取消、斷線和超時

使用者取消時，瀏覽器停止讀取和傳送新塊，再透過所屬連線傳送：

```json
{"op":"cancel","id":"upload-1"}
```

已經排入 TCP 的位元組無法撤回，取消命令需要排在它們之後處理，因此取消不是立即丟棄全部在途資料。裝置關閉並刪除未提交檔案後回報 `cancelled`。進入儲存階段後網頁不再提供取消按鈕。

斷線、無效幀或寫入失敗會觸發會話清理。退出 AP 使用 socket 中斷喚醒阻塞接收並等待收尾。若提交已完成但最終響應丟失，瀏覽器無法僅憑斷線判定成功或失敗，會提示重新連線、刷新目錄確認，不自動重傳；手動重試使用新任務 ID。

- socket 單次接收、傳送等待超時：均為 60 秒，不是整檔案期限。
- 網頁無有效進度響應超時：120 秒。
- ready 後每 60 秒傳送帶任務 ID 的 `op:"ping"`，裝置觸發原生 WebSocket Ping；瀏覽器自動 Pong，裝置再傳送 `event:"pong"` 通知頁面。
- 下一心跳週期仍未收到 Pong 通知則終止；儲存或取消中不再發起心跳。
- Pong 不重置進度超時；完成、失敗、取消均清理定時器。
- TCP keepalive 配置為空閒 10 秒、間隔 5 秒、3 次探測，輔助發現失聯。

## 11. 檔案管理介面與限制

- `/api/storage` 返回掛載狀態和總量、剩餘容量；網頁檢查佇列預留，裝置開始每項時再次檢查。
- `/api/files` 返回目錄，最多展示 200 項，截斷時明確提示。目錄不完整時網頁停止新增該批上傳，裝置仍執行同名檔案保護；列表暫存放 PSRAM。
- `/download` 使用 HTTP，逐次從 SD 讀取 1 KiB 併傳送響應，不使用上傳的壓縮編碼。
- `/mkdir`、`/delete`、`/rename`、`/move` 管理目錄和檔案。遞迴刪除使用迭代遍歷，不累積目錄控制代碼與遞迴棧，失敗即停止並報告已刪除數量。
- 名稱最多 246 個 UTF-8 位元組（中文通常約 82 字，含副檔名），網頁路徑最多 511 位元組；名稱為 `.cz-` 和 `.part` 預留 9 位元組，確保臨時檔案也不超過 FAT 長檔名上限；HTTP URI 緩衝同步擴大到 1600 位元組；拒絕越界路徑和根目錄刪除。
- `.cz-` 為傳輸服務保留字首，網頁不能直接操作這些檔案。
- 文字命令最多 1280 位元組，拒絕 WebSocket 分片訊息、超長二進位幀、超出宣告長度的輸出、壓縮校驗錯誤、截斷和尾隨資料。
- 更新裝置韌體後請重新載入網頁，確保頁面與傳輸介面版本一致。

上傳過程中可繼續選擇檔案、查詢目標目錄並追加佇列；記錄按新任務在頂部展示，實際傳送仍為先加入先傳送。同名檔案可選擇保留兩份、替換或跳過，並可應用於該批衝突。關閉上傳面板只收起介面，不清空佇列；清除記錄只移除完成、失敗和取消記錄，不刪除 SD 檔案。“取消本次新增”只取消對應新增批次。

刪除確認支援逐項移除和長名稱展開，全部移除後不傳送刪除請求；刪除失敗或斷線後刷新確認，已刪除內容無法撤銷。

## 12. S31 無線配置

- TCP 接收視窗 32768 位元組、傳送緩衝 5760 位元組、MSS 1440。
- TCP 接收郵箱和 TCP/IP 接收郵箱均為 32 項，accept/UDP 郵箱均為 6 項。
- 動態 RX 上限 32、靜態 RX 6、RX BA 視窗 12、靜態管理接收緩衝 5。
- 啟用 TX/RX A-MPDU，TX BA 視窗為 64，亂序 pbuf 上限為 12，並啟用 SACK。
- Wi-Fi/lwIP 優先使用 PSRAM，靜態 TX 數量為 6，快取 TX 數量為 4。

STA 使用 b/g/n 協議並關閉省電。靜態 RX 與 BA 視窗的關係、TX 緩衝型別需滿足所用 SDK 的配置約束。

STA 和 AP 傳輸的 TX 功率請求上限為 12 dBm，常量位於 `wifi_station.h`，每次啟動時應用。SDK 可能量化功率檔位，實際射頻輸出還受硬體和工作條件影響。AP 頻道及連線數見 `StartRadio()`。

## 13. 日誌與儲存故障

上傳進度以裝置接收的原檔案位元組數為準。吞吐測試應使用相同檔案、電腦、距離和無線拓撲，區分線上傳輸速度與解壓後的檔案處理速度。

上傳寫入、刷新或同步返回 EIO 時鎖存記憶體卡故障，停止接受新上傳；當前上傳收尾後，裝置傳輸介面顯示“記憶體卡狀態異常，請重啟裝置後再試”及“重啟”按鈕，重複錯誤不疊加視窗。點選後由應用執行緒關閉 AP 傳輸再重啟；空間不足和記憶體不足不觸發此視窗。此處按實際儲存返回值識別，不解析 SDK 日誌，也不覆蓋其他業務的獨立 SD 故障。

頁面退出/重建只透過 `CloudRadioAbandon()` 標記停止和使舊代結果失效。停止意圖與最新模式分別保留，快速退出重進也會先完成舊 HTTP、上傳/檔案任務及射頻清理，再啟動最新模式；所有等待均在同一射頻任務執行。待機請求立即禁止新 AP 啟動，後台關閉且不恢復 STA；喚醒沿用同一排程順序。任務建立失敗不在 UI 同步回退啟動/關閉。STA 暫停介面在 AP 模式下拒絕停止整個 Wi-Fi；已開始的聯網等待發現純 AP 後提前退出，避免舊超時干擾熱點。軟體啟動成功不代表已驗證空口廣播，熱點可見性仍需真機掃描確認。

## 14. 建置與 SDK 補丁

兩個 OTA 應用分割區各為 5 MiB，韌體須透過建置中的 `app_check_size` 分割區大小檢查。

`patches/esp-idf/sdmmc-preserve-write-error.patch` 用於保留 SDMMC 多塊寫入的原始錯誤碼，避免恢復查詢覆蓋寫入失敗。它不解決儲存卡或匯流排本身的 CRC 故障。

在對應 ESP-IDF 根目錄執行 `git apply --check <補丁絕對路徑>`，確認適用後再執行 `git apply <補丁絕對路徑>`。已應用的環境無需重複操作；更換 SDK 時需檢查補丁相容性。
