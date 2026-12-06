# 電池檢測與電量顯示策略

[简体中文](battery-soc-and-charge.md) | **繁體中文**

本文描述板型 **metalio-e-ink4-plus**（與 397 同晶片）上 **電量計顯示** 與 **充電晶片控制** 的分工與策略。二者獨立：電量計只觀測與顯示；是否真充、何時停充由充電 IC 硬體 + 驅動策略決定。

| 模組 | 晶片 | 程式碼 | 職責 |
|------|------|------|------|
| 電量計 | TI BQ27220 | `main/boards/common/power/bq27220/bq27220_gauge.{h,cc}` | 電壓/電流取樣、SOC 顯示、UI 充電標誌 |
| 充電 IC | CX25601N | `main/boards/common/power/cx25601n/cx25601n.{h,cc}` | VREG/ICHG/ITERM、EN_CHG/EN_TERM、再充 kick、欠壓 BATFET |
| 板級接入 | — | `charger_control.cc` | I2C1 + 匯流排鎖上掛兩晶片；預設 ICHG 1000mA |
| 狀態列 | — | `Board::GetBatteryLevel()` | 電量圖示 / 閃電圖示（UI 就緒後接） |

---

## 1. 角色分工（物理 vs 軟體）

```text
USB 5V ──► CX25601N ──► 電池（BAT）
              │              │
              │              └── BQ27220 測電壓/電流（電量計）
              └── 軟體寫暫存器：VREG / ICHG / EN_CHG / EN_TERM …
```

| 問題 | 誰決定 |
|------|--------|
| 電池支路有沒有充電電流 | **物理**（充電 IC + 通路）；電量計唯讀 mA |
| 何時停充（充滿終止） | **充電 IC 硬體**（CV + ITERM 等）；軟體可改閾值 / 關 EN_TERM |
| UI 顯示幾%、是否閃電圖示 | **軟體**（`GetBatteryLevel()`） |
| USB 表總電流 vs 表計電流 | 不是一路：USB 表含整機耗電；BQ27220 只看電池支路 |

**結論：** 不能靠改電量計參數「設成在充 / 設成滿」。改充電行為要動 CX25601N 暫存器與再充邏輯。

---

## 2. 電壓關鍵閾值

| 名稱 | 值 | 用途 |
|------|-----|------|
| 充電截止 VREG | **4400 mV** | CX25601N 恆壓目標，硬體停充參考 |
| 顯示滿電 | `BOARD_BATTERY_FULL_MV` | 充電線性估算的 100%，同時用於滿電確認 |
| 空電 | **3300 mV** | 充放電估算的 0% |
| 滿電確認 | 達到板級滿電電壓並持續 **30 s** | 才允許目標/顯示到 100% |
| 滿電退出滯回 | `BOARD_BATTERY_FULL_EXIT_MV` | 已顯示 100% 後，電壓未跌破此值前保持 100% |
| 電流死區 | ±5 mA** | 判定充電 / 放電 / 空載 |

充電顯示在空電電壓與 `BOARD_BATTERY_FULL_MV` 之間線性估算；有效取樣電壓達到滿電確認閾值並持續 30 s 後，允許按正常步進升至 100%。電壓低於 `BOARD_BATTERY_FULL_EXIT_MV` 時退出滿電顯示。兩項閾值在所選板型的 `config.h` 中成對維護，退出值必須低於確認值；充電 IC 的恆壓目標仍為 4400 mV。

While charging, voltage maps linearly between the empty-battery voltage and `BOARD_BATTERY_FULL_MV`. Valid samples at or above the confirmation threshold for 30 s allow the display to reach 100% through normal steps. Full-display retention ends below `BOARD_BATTERY_FULL_EXIT_MV`. Both thresholds are maintained together in the selected board config.h; exit voltage must be lower than confirmation voltage. The charger IC's constant-voltage target remains 4400 mV.

---

## 3. 電量顯示策略（BQ27220）

入口：`Bq27220Gauge::GetBatteryLevel(level, charging, discharging)`。

系統監控任務約每秒取樣併發布原子快照，監控日誌仍約每三秒輸出。`Board::GetBatteryLevel()` 和介面讀取快照，不在 UI 鎖內等待 I²C；取樣失敗或濾波重置時清除快照。

The system monitor samples approximately once per second and publishes an atomic snapshot; monitoring logs retain their approximately three-second interval. `Board::GetBatteryLevel()` and UI code read the snapshot without waiting for I²C while holding the UI lock. Failed samples and filter resets invalidate the snapshot.

**不用晶片 SOC 暫存器**（未標定易失真），按電流方向選擇電壓估算曲線。開機或退出待機後等待 **3 s**，首次有效呼叫才讀取顯示所需的電壓、電流並初始化電量；等待期間隱藏電量圖示和百分比，並清除舊顯示快取，不用 0% 代替。底層取樣仍供充電控制和欠壓保護使用。

未充電時採用 424860-2000 測試表的工步 6：約 1000mA 放電至 3.3V，以實際放出容量 1870.7mAh 歸一化為 0～100%，每 10% 提取電壓點並分段線性插值。權威取點表維護在所選板型 `config.h` 的 `BOARD_BATTERY_DISCHARGE_MV`，電池測試頁複用同一換算函式。該曲線對應本次測試的帶載可用容量，不等同於靜置開路曲線；不同負載、溫度及電芯差異仍需整機校準。

充電時採用空電電壓至板級滿電確認電壓的線性估算。測試表充電上限為 4.3V，而當前充電控制目標為 4.4V，不能直接據此建立完整充電百分比曲線；恆壓尾充階段仍由滿電確認限制 100%。工步 2 的非滿電放電和工步 8 的充至 4.0V 資料不參與本次對映。

### 3.1 流水線

```text
開機滿 3s 後的瞬時電壓、電流
    │
    ▼
未充電：實測放電曲線插值；充電：空電至板級滿電電壓線性估算
    │
    ▼
60 點滑動平均（同一曲線每秒最多采納一個樣本）→「目標電量」target
    │
    ├─ 未滿 30s@滿電確認電壓：target 封頂 95
    ├─ 已顯示 100% 且 mv≥滿電退出電壓：強制 target=100
    │
    ▼
向下量化至 5% 檔位 → 單向步進 →「顯示電量」（每 30s ±5%）
    │
    ▼
對外 level；charging = (電流>+5mA) && (level<100)
```

### 3.2 目標電量 vs 顯示電量

| | 目標 target | 顯示 displayed |
|--|-------------|----------------|
| 更新頻率 | 同一曲線每秒最多一個濾波樣本，各入口共享 | 每 **30 s** 最多變化 **5%**，始終為 5% 的整數倍 |
| 是否抖動 | 會（電壓/濾波） | 不應來回抖 |
| 方向 | 無 | 充電中只升；未充電只降，滿電確認完成時允許升至 100% |

首次有效電量向下量化到最近的 5% 檔位，例如估算 53% 顯示 50%。退出待機時同樣先清除電量和濾波狀態，等待喚醒負載穩定 3s 後重新取樣，允許一次性跨多個檔位校準，以反映待機期間充電或耗電；校準後重新開始 30s 步進計時。之後只有目標跨越檔位，且步進間隔到期，才沿允許方向變化一檔。首次滿電確認完成前最高顯示 95%。已確認滿電的滯回狀態跨待機保留，喚醒等待期間仍不顯示電量；3s 後以新電壓校驗，未跌破滿電退出閾值時可校準為 100%，跌破則清除滿電狀態並按曲線重新校準，避免無條件重置導致 100%→95%→100%。

### 3.3 插拔電與步進計時

充 / 放 / 空載方向變化（典型：插拔 USB）時，**重開 30 s 步進計時**。充電與非充電曲線切換時清除舊濾波樣本，保留顯示電量，避免兩條曲線混合。顯示計算和待機重置序列執行，避免監控、狀態列和閱讀頁併發修改共享狀態。閱讀頁啟用電量顯示時每秒更新一次，以及時清除插拔充電後的舊標誌。

避免：充電階段計時已到期但「只許升」所以不動，一拔電立刻按「只許降」掉 5%，看起來像「拔電馬上改電量」。

### 3.4 到 100% / 離開 100%

| 條件 | 行為 |
|------|------|
| 有效取樣電壓達到板級滿電確認閾值並持續 **30 s** | 目標設為 100%，即使尾充終止、電流歸零，也允許按正常步進升至 100% |
| 已顯示 100%，且電壓不低於板級滿電退出閾值 | 保持 100%，不因滿電確認閾值附近的電壓波動掉到 95% |
| 電壓跌破板級滿電退出閾值且未在充（或步進允許降） | 可按 30 s 步進下降 |

電壓/電流讀取失敗、電壓超出有效範圍，或相鄰有效取樣間隔超過 2s 時，重新開始滿電確認，避免將未觀測時段計入連續高電壓時間。讀取失敗期間各電量顯示入口清除百分比，不把預設零值顯示為真實電量。

### 3.5 UI「充電」標誌

| 內部 | 對外 `charging` |
|------|-----------------|
| `raw_charging = (電流 > +5 mA)`，用於單向步進方向 | `raw_charging && level < 100` |

**顯示 100% 時即使晶片仍在 CV 尾充，也不報充電**（狀態列不顯示閃電圖示）。

### 3.6 電流讀數含義

- 暫存器 `0x0C`，單位 mA，+ 充電 / − 放電。
- 測試頁 `+0 mA` 為原始值（顯示不做死區抹零）；「空載」判定用 ±5 mA。
- **不等於** USB 口總電流；系統從 VBUS 取電時，表計可為 0 而 USB 表仍有一百多 mA。

---

## 4. 充電控制策略（CX25601N）

### 4.1 預設硬體參數（`hw_init_defaults`）

| 項 | 典型值 | 說明 |
|----|--------|------|
| VREG | **4400 mV** | 固定截止，不做 IR 自適應抬壓 |
| ITERM | **60 mA** | 尾電流低於此可終止（曾用 180 mA 易誤停） |
| ICHG | init 500 mA；板級恢復設定中的 500/1000/1500，預設 1000 | 寫 ICHG 時同步 IINDPM |
| DPDM | **關閉**自動識別 | 避免被判 SDP 限流 500 mA；`VBUS_STAT` 常為 0（顯示「無輸入」不可信） |
| EN_CHG | 上電開啟 | 允許充電 |
| EN_TERM | REG0x14 **bit2** | 電流終止使能 |

充電設定提供 0.5A、1A、1.5A 三檔，選擇後立即應用並儲存，重啟後恢復。驅動按晶片 80mA 步進向下量化，實際 ICHG 分別為 480、960、1440mA；實際電池電流還受輸入電源、負載及充電階段影響。

### 4.2 後台任務（`charger_vreg_task`）

- **VREG 固定**為設定目標（預設 4400），不再隨電流抬到 4450 等（曾導致 CC↔CV 軟體抖）。
- `Vbat < VREG`：關 **EN_TERM**，避免未到截止就被 ITERM 停掉。
- `Vbat ≥ VREG`：開 EN_TERM，允許正常終止。
- 已終止（`CHG_STAT=NOT`）且電流≈0 且電壓仍低於 VREG：`kick_recharge`（關 EN_TERM → toggle EN_CHG）強制再開一輪。
- 低於截止時約 **2 s** 巡檢；否則約 **10 s**。
- **低電關機**：無 VBUS 時，VBAT≤3100mV 顯示“當前電池電壓過低，即將關機”；電量計有效顯示電量為 0% 時顯示“當前電量過低，即將關機”。兩者同時滿足時優先顯示低電壓提示。兩種提示均在物理刷新成功後保留 3 秒，再寫入 `REG0x18=0x01` 關閉 BATFET、切斷電池供電。英文介面分別顯示“Battery voltage critically low. Shutting down.”和“Battery critically low. Shutting down.”。提示不可用或刷新失敗時仍執行保護斷電；電量未就緒時不按 0% 處理。

低電提示繪製在按需建立的獨立任務中執行，使用與顯示任務相同的 16KiB 繪製棧，退出後釋放。

### 4.3 充電狀態含義（`CHG_STAT`）

| 值 | 文案 | 含義 |
|----|------|------|
| 0 | 未充電/已滿 | 未在充或已終止（不一定真滿） |
| 1 | 涓流/預充/CC | 含快充恆流 |
| 2 | 恆壓降流 | CV |
| 3 | Top-off | 補電 |

硬體終止後，電壓回落到仍高於再充閾值時，可能長時間 NOT；故有軟體 kick。再充閾值（VRECHG）屬晶片硬體回差，獨立於電量顯示的滿電確認與退出閾值。

---

## 5. 常見現象對照

| 現象 | 解釋 |
|------|------|
| USB 表有電流，表計 +0 mA，晶片「未充電/已滿」 | 系統吃 VBUS；電池支路未充或已終止 |
| VBUS 顯示「無輸入」卻在充 | DPDM 關閉導致 `VBUS_STAT` 誤報；以電流/CHG_STAT 為準 |
| 插電電壓衝高、拔電回落 | IR 壓降；顯示用單向步進 + 滿電確認與退出滯回抑制抖 |
| 100% 仍有幾十 mA、晶片 CV | 尾充正常；UI 已不顯示充電圖示 |
| 目標未跨越下一個 5% 檔位 | 保持當前顯示，直到目標跨檔且步進計時到期 |

---

## 6. 調參入口（改策略時）

| 參數 | 位置 |
|------|------|
| 開機延遲、濾波長度、步進及滿電計時 | `bq27220_gauge.h` / `.cc` |
| 滿電確認/退出電壓、顯示步長及放電曲線 | 所選板型 `config.h` 的 `BOARD_BATTERY_*` |
| VREG 4400、ITERM、再充 kick、EN_TERM、欠壓 BATFET | `cx25601n.cc` |
| 充電電流選項與預設值 | 所選板型 `config.h` 的 `BOARD_CHARGE_CURRENT_OPTIONS_MA` / `BOARD_CHARGE_CURRENT_DEFAULT_MA` |
| 狀態列閃電圖示 | `GetBatteryLevel` 的 `charging` |

---

## 7. 相關檔案

- `main/boards/common/power/bq27220/bq27220_gauge.h`
- `main/boards/common/power/bq27220/bq27220_gauge.cc`
- `main/boards/common/power/cx25601n/cx25601n.h`
- `main/boards/common/power/cx25601n/cx25601n.cc`
- `main/boards/common/bus/i2c/power_i2c.h`
- `main/boards/common/power/cx25601n/charger_control.cc`
- `main/boards/metalio-e-ink4-plus/metalio_e_ink4_plus_board.cc`
