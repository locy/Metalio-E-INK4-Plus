# SD 卡升級 `font_data` / `resources` 方案

[简体中文](sd-font-resources-upgrade.md) | **繁體中文**

本文為設計方案，裝置端升級入口尚未實現。

面向量產後使用者：**不拆機、不整包 USB 刷機**，把升級包拷到 SD（或虛擬 U 盤），裝置寫入對應 Flash 分割區。  
與「傳輸」下發的閱讀 `.ef` / 桌布 **無關**。

---

## 1. 目標與非目標

### 目標

| 分割區 | Label | 容量（v1/16m） | 升級內容 |
|------|--------|----------------|----------|
| UI 字庫 | `font_data` | 5MB @ `0xae4000` | `main/assets/fonts/font.fontpack`（EFNT，含 Math） |
| 內建資源 | `resources` | 400KB @ `0xa80000` | 建置生成的 mmap_assets / SPIFFS 資源映像 |

- 支援 **分別升級**（兩個檔案）或 **合併成一個包** 一次升兩邊。
- 校驗失敗不寫分割區；寫入失敗可重試；校驗失敗應保持現有資源可用。

### 非目標

- 不替代 App OTA（`ota_0` / `ota_1`）。
- 不把 fontpack 塞進 `resources`（400KB 不夠）。
- 不改為長期從 SD 實時讀字庫（慢、依賴插卡）。

---

## 2. 現狀與約束

| 項 | `font_data` | `resources` |
|----|-------------|-------------|
| 執行時載入 | `font_loader_init_flash` mmap | `mmap_assets_new("resources")` |
| 出廠寫入 | CMake → `main/assets/fonts/font.fontpack` | `spiffs_create_partition_assets(main/assets/device)` |
| SD→分割區寫入 | **未實現** | **未實現**（`Assets::Download` 寫的是 `assets` 標籤，v1 無此分割區） |
| 啟動強校驗 | magic/version 弱校驗 | **編譯期** `MMAP_RESOURCES_CHECKSUM` + `MMAP_RESOURCES_FILES`，失敗 `ESP_ERROR_CHECK` 會 abort |

**關鍵**：若只升 `resources`、韌體仍是舊 checksum，啟動可能直接掛。方案裡必須「放寬啟動校驗」或「資源包與韌體版本繫結」。

---

## 3. 總體架構

```
┌─────────────┐     複製      ┌──────────────────┐
│ PC / U 盤   │ ───────────► │ SD: metalio/...  │
│ 升級包      │              └────────┬─────────┘
└─────────────┘                       │
                                      ▼
                          ┌───────────────────────┐
                          │ 設定「系統升級」或開機掃描 │
                          │ 校驗 → 擦寫分割區 → 重啟   │
                          └───────────────────────┘
                                      │
              ┌───────────────────────┼───────────────────────┐
              ▼                       ▼                       ▼
        font_data              resources                 NVS 記錄版本
        (EFNT 包)           (mmap 資源映像)            last_ok / pending
```

日常執行仍唯讀 Flash mmap，**不**依賴 SD 常駐字庫。

---

## 4. SD 路徑約定（建議）

根目錄相對 SD 掛載點（使用者視角 `metalio/e-ink/...`）：

```
metalio/e-ink/system/
├── font.fontpack              # 僅升字庫（可選）
├── resources.bin              # 僅升資源（可選，建置產物整包）
└── metalio_sys.pkg            # 合併包（推薦使用者只發這一個）
```

虛擬 U 盤啟用時，使用者在電腦上看到同一路徑即可拖拽。

---

## 5. 分別升級（雙檔案）

### 5.1 字庫 `font.fontpack`

1. 開啟檔案，讀 32B 頭：magic=`EFNT`，version=`1`。  
2. `file_size ≤ font_data.size`（5MB），且 `file_size ≥ header + index` 合理下限。  
3. 可選：與 NVS 中 `fontpack_crc32` / `fontpack_size` 比較，相同則跳過。  
4. `esp_partition_erase_range` 整分割區（或按檔案向上對齊扇區）。  
5. 分塊 `esp_partition_write`（建議 4KB），進度回呼到 UI。  
6. 寫完讀回頭校驗 magic；成功則更新 NVS，刪除或改名 SD 檔案（防反覆刷）。  
7. `font_loader_deinit()` → `font_loader_init_flash()`，或直接 **重啟**（更穩）。

### 5.2 資源 `resources.bin`

1. 檔案必須是 **與 `idf.py` 刷 `resources` 相同格式** 的分割區映像（建置生成），不是散檔案 zip。  
2. `file_size ≤ 400KB`。  
3. 解析/核對包內檔案數、自帶 checksum（若映像帶頭）；與當前策略見 §7。  
4. 同字庫：擦除 → 寫入 → 校驗。  
5. 熱過載 `mmap_assets` **困難**（已掛 LVGL FS），**強制重啟**。

建置側產出範例（名稱按工程指令碼調整）：

```bash
# 編譯後從 build / flasher 中取出 resources 分割區映像
# 或單獨匯出：與 merge_firmware / parttool 讀出的內容一致
cp <build產出的resources映像> metalio_sys包內的 resources.bin
```

---

## 6. 合併成一個檔案：支援，且推薦

**可以合併。** 建議自定義容器（MCU 友好，不依賴 zip），一次複製升兩邊。

### 6.1 容器格式 `metalio_sys.pkg`（草案）

小端；總佈局：

```
Offset  Size   Field
0       4      magic = "MZPK"          # Metalio Zone PacKage
4       2      version = 1
6       2      flags                 # bit0=含 font，bit1=含 resources
8       4      header_crc32          # 覆蓋其後到 header 末（不含本欄位）
12      4      pkg_total_size        # 整檔案位元組數
16      4      min_app_version       # 可選：低於此韌體拒絕（BCD 或 PROJECT_VER 雜湊）
20      4      reserved0
24      4      font_offset           # 相對檔案頭；0=無
28      4      font_size
32      4      font_crc32
36      4      res_offset
40      4      res_size
44      4      res_crc32
48      ...    payload（font 與/或 resources 裸映像，可 4B 對齊）
```

- `font` payload = 完整 `font.fontpack`（自帶 EFNT 頭）。  
- `res` payload = 完整 `resources` 分割區映像。  
- 僅字庫：`flags=0x1`，`res_*=0`。  
- 僅資源：`flags=0x2`，`font_*=0`。  
- 兩者都有：`flags=0x3`。

### 6.2 合併包優點

- 使用者只拷 **一個檔案**。  
- 原子性更好：同一版本字庫+資源一起發，減少「新公式字 + 舊關機圖」錯配。  
- 仍允許只帶一側（flags），售後可只升字庫。

### 6.3 打包工具（PC，建議放 `tools/syspkg/`）

```bash
./pack_metalio_sys.py \
  --font main/assets/fonts/font.fontpack \
  --resources build/.../resources.bin \
  --min-app 2.0.55 \
  -o metalio_sys.pkg
```

裝置側：`unpack` 只解析頭 + 按 offset 流式寫分割區，**不必把 5MB 整包讀進 RAM**（邊讀 SD 邊寫 Flash）。

---

## 7. `resources` 與韌體 checksum 策略（必選其一）

### 策略 A：版本繫結（實現簡單）

- 包內 `min_app_version` / 資源 `build_id` 與韌體一致才允許寫。  
- 改 `main/assets/device/` 必須發 **App OTA + resources 包**（或整包）。
- 啟動仍可用編譯期 `MMAP_RESOURCES_CHECKSUM`。

### 策略 B：放寬啟動校驗（使用者體驗更好）

- `mmap_assets_new`：**禁止**對失敗 `ESP_ERROR_CHECK` 直接 abort。  
- 優先用分割區內自描述；checksum 不匹配則日誌 + 使用出廠備份（若有）或空資源降級。  
- SD 升級可換任意合法映像（檔案數變化時需韌體已支援動態 `max_files`，或約定檔案表相容）。

**建議**：一期用 **A + 合併包**；二期再做 B。

---

## 8. 裝置端流程（規劃）

```
進入「設定 → 儲存 / 系統 → 從 SD 升級」
  或開機檢測到 metalio_sys.pkg / 分檔案且 NVS 未標記已處理
        │
        ├─ 無卡 / 無檔案 → 提示並退出
        ├─ 讀頭校驗 magic/crc/size/min_app
        │     失敗 → 提示「包損壞或版本過舊」
        ├─ 電量過低 → 禁止寫入
        ├─ UI：進度條「正在升級字庫…」「正在升級資源…」
        ├─ 寫 font_data（若有）
        ├─ 寫 resources（若有）
        ├─ 任一步失敗 → 停止後續、保留 SD 包、提示重試
        ├─ 成功 → NVS 記版本，可選 rename *.pkg → *.pkg.done
        └─ 重啟
```

寫入任務跑在 **非 LVGL 執行緒**，進度用 `lv_async_call` 回寫（遵守 LVGL 執行緒安全 skill）。

斷電：扇區擦寫中途掉電可能導致該分割區損壞 → 文案寫明「請保持供電」；字庫損壞時公式/部分 UI 缺字但不一定無法開機；resources 損壞若仍 ERROR_CHECK 則可能起不來 → 更要做策略 B 或出廠整包救援。

---

## 9. 與現有通道對照

| 通道 | 更新物件 | 能否替代本方案 |
|------|----------|----------------|
| App OTA | 應用韌體 | 否（不寫這兩分割區） |
| 傳輸「字型」 | SD `.ef` 閱讀字 | 否 |
| `merge_firmware` / `idf.py flash` | 出廠/售後整包 | 是，產線主路徑 |
| `flash_fontpack.sh` | 僅 `font_data` USB | 是，研發/售後 |
| **本方案 SD 包** | `font_data` ± `resources` | 使用者自助 |

---

## 10. 實現分期建議

### P0（可交付使用者升字庫）

1. SD 路徑 + `font.fontpack` 校驗寫入 `font_data`。  
2. 設定頁入口 + 進度 + 重啟。  
3. 文件：如何從倉庫複製 `main/assets/fonts/font.fontpack` 到 SD。

### P1（合併包 + 資源）

1. `MZPK` 打包/解析工具與裝置端流式寫入。  
2. `resources.bin` 寫入；策略 A 版本繫結。  
3. 啟動側：resources 失敗降級（至少不 abort），保留維護恢復路徑。

### P2

1. 開機自動檢測未處理包。  
2. 雲端下發 `metalio_sys.pkg` URL（可選，仍落 SD 再寫分割區）。  
3. 雙區式「pending / confirm」降低變磚機率（可選，複雜度高）。
