# 藍牙晶片音訊協議

[English](ble_chip-audio-protocol.en.md) | [简体中文](ble_chip-audio-protocol.md) | **繁體中文**

## 1. 功能概述

藍牙晶片透過 UART AT 命令切換音訊工作模式，透過 I2S 與主控傳輸音訊。工作模式包括本機音訊、藍牙傳送、藍牙接收、低功耗、藍牙語音與 HID，以及 USB 語音與 HID。具體能力取決於晶片型號、模組韌體和功能配置，藍牙晶片 G 型、藍牙晶片 H 型與 dongle 韌體的功能不能直接互相等同。

470 當前提供模式 1、2、3、5 的介面入口。外接藍牙音訊模組與 ESP 片上 BLE 翻頁器是獨立通路。以下分別說明各模式的命令、應答、時序及使用限制。

## 2. 當前接入位置

- [板級配置](../main/boards/metalio-e-ink4-plus/config.h)：引腳與取樣率的權威源。
- [SimpleUart](../main/boards/common/audio/bluetooth/simple_uart.hpp)：UART 初始化、原始位元組收發、頁面回呼與獨立觀察者。
- [BluetoothAudio](../main/boards/common/audio/bluetooth/bluetooth_audio.cc)：上電、模式 1 初始化與應答等待。
- [藍牙協議處理](../main/business/bluetooth/bluetooth_control.cc)：模式、名稱、版本、SCO、HID 與文字應答。
- [藍牙頁面](../main/ui/apps/settings/bluetooth/bluetooth_screen.cc)：掃描、連線、復位和模式入口。
- [I2S 音訊驅動](../main/boards/common/audio/bluetooth/bt_audio_codec.cc)：音訊資料傳輸。
- [電源管理](../main/sysmgmt/power/policy/README.md)：共享供電與硬體復位。

當前主控使用 UART1，115200、8N1、無流控。GPIO 引腳值以板級配置為準；擴充協議使用的 UART1 TX=GPIO7、RX=GPIO8 是 **藍牙晶片側**編號，不是 ESP 主控引腳編號。

AT 命令以 `\r` 結束；也接受 `\r\n`。當前普通 AT 傳送使用 `\r\n`，HID 使用 `\r`。本文命令範例中的轉義符表示實際控制位元組，不是傳送反斜槓文字。HID 應答以 `\r\n` 結束；業務控制層解析按 `\n` 分行並去掉首尾空白，開機模式應答觀察者可按 `\r` 或 `\n` 分行。串列埠一次讀取不等於一條完整應答。

音訊走 I2S，不透過 AT 文字傳輸。當前主控為 I2S Slave，藍牙晶片提供時鐘；輸入輸出配置為 16 kHz、32 位立體聲槽。輸入按 32 位資料右移 12 位並限幅至 16 位；輸出將單聲道樣本送到左右槽。I2S 有效位、左右槽來源及不同模式的麥克風路由需與模組韌體匹配。

## 3. 工作模式

### 模式 1：本機音訊

```text
AT+RX=2\r\n
等待 700 ms
AT+MODE=1\r\n
應答: SET MODE 1
```

透過本機功放輸出音訊，並將麥克風音訊同步給主控。當前開機預設進入此模式。開機路徑在恢復供電穩定後發命令，模式應答等待上限 1000 ms，首次失敗後最多再試 3 次；設定頁切換路徑沒有相同的應答超時重試機制。

### 模式 2：藍牙傳送

```text
AT+TX=1\r\n
等待 700 ms
AT+MODE=2\r\n
應答: SET MODE 2
```

連線周圍藍牙音箱或耳機播放音訊；有連線記錄時可能主動回連並上報 `RECONNECT DEVICE NAME`。支援耳機麥克風或板載麥克風採集給主控；具體路由選擇命令及槽位定義尚未明確。當前接入掃描、連線與音樂/通話切換；對話需要具備麥克風和相應通話能力的耳機。

### 模式 3：藍牙接收

```text
AT+RX=1\r\n
等待 700 ms
AT+MODE=3\r\n
應答: SET MODE 3
```

當前已接入，接收手機等裝置播放的音訊。歌詞和封面傳輸的報文、編碼、分片及通道定義尚未明確；當前未見歌詞/封面專用處理。

### 模式 4：低功耗

進入命令 `AT+MODE=4\r`，應答 `SET MODE 4`。進入後要求外部 MCU 與藍牙晶片通訊的 IO 設為高阻或拉低；退出要求將 **藍牙晶片 GPIO20** 拉低持續 700 ms。尚未明確喚醒後的模式、應答及完整時序。

當前未接入該模式及 GPIO20 喚醒流程。現有“復位藍牙”走共享電源硬體復位，不能等同於此低功耗喚醒，也不能將藍牙晶片 GPIO20 解釋為 ESP GPIO20。

### 模式 5：藍牙語音與 HID

當前傳送 `AT+MODE=5\r\n`，識別 `SET MODE 5`，提供 HID 預設測試頁。支援經典藍牙麥克風，以及經典/BLE HID 自定義按鍵；HID 連線方式、配對安全要求與音訊格式沒有完整定義。可用性取決於模組韌體和電腦連線狀態。

### 模式 6：USB 語音與 HID

透過 USB 向電腦傳輸麥克風音訊併傳送 HID 按鍵。切換命令、應答、USB 描述符、音訊格式及接線要求尚未明確。不能僅按模式編號推斷 `AT+MODE=6` 一定有效。當前無模式 6 入口或專用處理。

## 4. 掃描、連線與 SCO

```text
AT+INQUIRING\r\n
  INQUIRING START
  AT+BT:363154329632ble_chip_CY
  INQ COMPLETE

AT+CONNECT=363154329632\r\n
  CONNECTING
  CONNECT SUCCESS
  或 / or: CONNECT TIMEOUT
```

掃描項為 `AT+BT:` 後緊跟 12 位十六進位地址，再直接拼接名稱，無分隔符。當前按此格式解析，名稱快取為 64 位元組（含結束符）。取消掃描、主動斷開、忘記配對、完整斷連事件及連線超時值尚未明確。

連線成功預設 A2DP 音樂路徑；通話和音樂切換順序如下：

```text
通話:
AT+PP=1\r\n
等待 200 ms
AT+BTSCO=1\r\n
  SETUP SCO

音樂 / music:
AT+BTSCO=0\r\n
  DISC SCO
等待 / wait 200 ms
AT+PP=1\r\n
```

`AT+PP=1` 的精確參數語義未解釋；它與下節無參數 `AT+PP` 不應直接認定為相同語義。當前 SCO 任務按固定延時傳送，不等待 `SETUP SCO` / `DISC SCO` 後才繼續。

## 5. 其他 AT 命令

- **版本：**當前傳送 `AT+GVER=1\r\n`，識別 `AT+GVER=V...`；頁面要求版本以 `V` 開頭、長度 2～63 位元組，字元限英文字母、數字及 `.-_+`。無參數形式 `AT+GVER\r` 的相容性及返回格式尚未明確。
- **名稱：**`AT+GLBN=1\r` 查詢，返回 `AT+LOCAL_NAME=<名稱>`。`AT+SLBN=<名稱>\r` 設定後約 700 ms 重啟；設定應答可能回顯為 `AT+LOCAL_NAME=AT+SLBN=...`。當前程式碼過濾此回顯，重啟後恢復模式並重新查詢；設定介面限制名稱為 1～63 位元組、拒絕控制字元，這是主控介面限制，模組名稱上限尚未明確。介面僅檢視名稱，無修改入口。
- **媒體：**媒體控制命令包括 `AT+PP\r`（播放/暫停）、`AT+PREV\r`、`AT+NEXT\r`、`AT+VOLDOWN\r`；音量加命令 `AT+VOLUP\r` 的準確拼寫尚未確認，暫不作為可直接使用的命令。`MPAUSE` 應答的觸發條件尚未明確。當前未見這些無參數媒體命令的專用傳送路徑或 `MPAUSE` 專用解析；本機軟體音量不等於模組媒體音量。
- **取樣率：**模式 1 使用 `AT+SAMPLE=N\r`，N 為 `8000`、`16000`、`44100`、`48000`、`88200`、`96000`；未定義應答、預設值、持久化及重啟要求。當前沒有傳送路徑，仍按板級 16 kHz 配置；接入時需同步核對 I2S 與整條音訊處理鏈路，不能僅傳送該命令。
- **串列埠速率：**`AT+SUARTBAUD` 用於串列埠速率配置，參數和應答格式尚未明確。當前固定初始化 115200，未接入動態改速率。

## 6. HID 快捷鍵

格式為 `AT+SHORTCUT=<修飾鍵>+<普通鍵>\r`：多個修飾鍵，最多一個普通鍵；也可僅普通鍵或修飾鍵，不含空格。大寫字母鍵名不自動附加 Shift，不支援直接 HID 鍵碼。

- 修飾鍵：`LCTRL/RCTRL`、`LSHIFT/RSHIFT`、`LALT/RALT`、`LGUI/RGUI`、`LWIN/RWIN`；`CTRL/SHIFT/ALT/GUI/WIN` 為左側別名。
- 普通鍵：`A`～`Z`（大小寫均可）、`0`～`9`、`F1`～`F12`；`ENTER ESC BACKSPACE TAB SPACE`。
- 符號：`MINUS EQUAL LBRACKET RBRACKET BACKSLASH SEMICOLON QUOTE GRAVE COMMA DOT SLASH`。加號用 `SHIFT+EQUAL`，實際字元受主機佈局影響
- 系統及導航：`CAPSLOCK PRTSC SCROLLLOCK PAUSE MENU INSERT HOME PGUP DELETE DEL END PGDN RIGHT LEFT DOWN UP`。

```text
AT+SHORTCUT=CTRL+C\r
AT+SHORTCUT=CTRL+SHIFT+ESC\r
AT+SHORTCUT=ALT,DOWN\r
AT+SHORTCUT=ALT,UP\r
AT+SHORTCUT=RELEASE\r
```

單擊自動按下並釋放。`,DOWN` 為長按，`,UP` 為釋放，必須配對；`RELEASE` 釋放全部。以上長按序列使用 Alt；其他組合的長按支援範圍尚未明確。`CTRL++C`、`CTRL+C+V`、`CTRL + C`、`F13` 為錯誤範例。

應答均以 `\r\n` 結尾：`AT+SHORTCUT=OK` 僅表示參數有效、存在 HID 連線且已提交非同步傳送，不保證電腦收到或執行；`ERR` 表示參數/格式錯誤；`DISCONNECTED` 表示 HID 未啟用或無已連線主機。

當前模式 5 測試頁使用固定預設，支援 Alt 按住/釋放及釋放全部；鬆開、觸控取消、離頁和切換模式前有釋放處理。未提供任意組合編輯，也未建立 HID 應答與每次請求的序號關聯。

## 7. UART GPIO 擴充 V3.0

### 7.1 適用韌體與共存

該協議適用於啟用 `GPIO_EXT_ENABLE` 的 `ble_chip_dongle` 韌體。預設地址 `01`，藍牙晶片 GPIO 數量 32，GPIO0/1（UART0）及 GPIO7/8（UART1）保留，可額外配置保留掩碼。不能據此認定 470 所裝韌體已啟用。

與 AT 共用藍牙晶片 UART1：二進位從 `A5` 起按 LEN 接收，幀內 `00/0D/0A/A5/AT+` 都是資料；完整 AT 字首後按文字收至 CR，名稱可含 UTF-8 `A5` 位元組。二進位請求必須放在 AT 行結束後，支援分包及 AT/二進位交替。PAYLOAD 上限 8 位元組；超長幀按宣告長度丟棄後回 LEN 錯，不執行其中 AT 文字。殘幀會持續等待宣告長度收齊；殘幀超時和重新同步規則尚未明確，不能保證主機超時重發後立即恢復。

### 7.2 幀與狀態

```text
請求:
A5 ADDR SEQ CMD LEN PAYLOAD[LEN] CRC_H CRC_L
應答:
A5 ADDR SEQ (CMD | 80) STATUS LEN PAYLOAD[LEN] CRC_H CRC_L
事件:
A5 ADDR 00 C0 00 02 PIN MODE CRC_H CRC_L
```

CRC 為 CRC-16/CCITT-FALSE，初值 `FFFF`、多項式 `1021`，不反射、最終異或 `0000`，覆蓋 ADDR 至 PAYLOAD（應答包含 STATUS），高位元組先發。EVENT 的 `STATUS=00`，其 `CMD=C0`、`SEQ=00`，是主動事件，不能作為上一請求的應答。錯誤地址靜默。

STATUS：`00` 成功；`01` CRC 錯（應答 CMD=`FF`）；`02` 未知命令；`03` LEN 錯；`04` PIN 非法；`05` 參數非法（含 UART 保留腳、非法 VAL/MODE）。

### 7.3 六條命令

- `00 PING`：無請求參數，成功應答無負載。
- `01 WRITE_PIN`：請求 `PIN,VAL`，應答同樣兩位元組；改為輸出，關閉該腳中斷並驅動電平。`VAL=00/01` 對應低/高。
- `02 READ_PIN`：請求 `PIN`，應答 `VAL`；不改變方向。
- `03 CONFIG_INT`：請求、應答均為 `PIN,MODE`；改為輸入、開啟內部上拉，`MODE=00` 關中斷、`01` 上升沿、`02` 下降沿，無雙沿。
- `04 GET_INFO`：無參數，應答 `VER,GPIO_COUNT,FLAGS`；V3 為 `03,20,01`，FLAGS bit0 表示支援中斷上報。
- `05 RESET`：無參數、無成功負載，應答成功傳送後恢復全輸入、中斷全關；不是晶片重啟或恢復音訊模式。

中斷事件負載為 `PIN,MODE`，傳送後清除該腳 pending。下降沿保持等待 1→0，不會自動換上升沿；配置時已為低電平，需要先升高再降低。初始化僅建立軟體輸入預設狀態，不修改既有 pinmux；實際改變發生於 WRITE_PIN、CONFIG_INT 或 RESET。該介面不保證按鍵去抖、逐沿計數或無事件丟失；除 UART 外引腳的實際用途必須結合板級電路確認。

EVENT 透過任務傳送，ISR 僅置 pending、釋放訊號量；UART 全雙工，事件可與主機傳送並行。RESET 在應答傳送成功後按當前波特率等待最多 129 個 UART 位元組的傳送時間並補償 tick 取整，再恢復預設；應答傳送失敗則取消復位。

### 7.4 幀範例

以下均為十六進位位元組，ADDR=`01`，範例腳為 **藍牙晶片 GPIO18**；操作前確認未連線受保護外設。二進位幀不追加 CR/LF。

```text
PING TX:          A5 01 01 00 00 C5 44
PING RX:          A5 01 01 80 00 00 F6 B3
GET_INFO TX:      A5 01 02 04 00 50 D0
GET_INFO RX:      A5 01 02 84 00 03 03 20 01 10 C4
WRITE high TX:    A5 01 03 01 02 12 01 C8 86
WRITE high RX:    A5 01 03 81 00 02 12 01 14 9E
WRITE low TX:     A5 01 03 01 02 12 00 D8 A7
WRITE low RX:     A5 01 03 81 00 02 12 00 04 BF
READ TX:          A5 01 05 02 01 12 68 3A
READ high RX:     A5 01 05 82 00 01 01 7B A7
READ low RX:      A5 01 05 82 00 01 00 6B 86
FALLING TX:       A5 01 04 03 02 12 02 72 59
FALLING RX:       A5 01 04 83 00 02 12 02 A8 3F
FALLING EVENT:    A5 01 00 C0 00 02 12 02 51 24
RISING TX:        A5 01 04 03 02 12 01 42 3A
RISING EVENT:     A5 01 00 C0 00 02 12 01 61 47
INT disable TX:   A5 01 06 03 02 12 00 16 98
INT disable RX:   A5 01 06 83 00 02 12 00 03 3D
```

當前 `SimpleUart` 可以收發原始位元組，但上層僅有 AT 文字解析，未見此協議的幀解析、CRC、序號匹配或 EVENT 分發。接入前應在共享 UART 接收層分流文字與二進位，並處理併發事件、超時及殘幀；不能把二進位直接交給按換行解析的頁面處理器。

## 8. 自定義鍵值持久化

需要 **藍牙晶片韌體 1.08 及以上**。本介面以數字編號 X 作為鍵、使用者資料 Y 作為值；不是主控 NVS，也不寫入 eFuse。舊版藍牙韌體不支援本節的使用者資料儲存命令。

```text
AT+WDATA=X,Y\r\n
  AT+WDATA=OK
AT+RDATA=X\r\n
  AT+RDATA=X,Y
AT+FLUSHDATA=1\r\n
  AT+FLUSHDATA=OK
```

X 為 0～999，Y 不超過 200 位元組。斷電前必須執行 FLUSHDATA 並確認成功，WDATA 應答不等於已持久儲存。協議未提供獨立的修復、刪除或恢復預設命令，也未定義空記錄、完整錯誤應答、Flash 原子性和壽命。

設定、持久儲存與讀取範例（編號 123 僅為範例，使用前確認未被其他功能佔用）：

```text
AT+WDATA=123,factory_value\r\n
  AT+WDATA=OK
AT+FLUSHDATA=1\r\n
  AT+FLUSHDATA=OK
AT+RDATA=123\r\n
  AT+RDATA=123,factory_value
```

修改同一鍵時重新執行 WDATA 和 FLUSHDATA，再透過 RDATA 核對。讀取不會儲存待寫資料；驗證斷電持久性需要重新上電後再次讀取。

470 使用編號 470 儲存螢幕校準記錄，依次寫入、刷 Flash、回讀比對；持續觀察者處理應答，多指令事務與模式命令、共享電源復位共用串列埠鎖。資料格式及工具見 [VCOM 產測說明](../tools/vcom/README_zn.md)。
