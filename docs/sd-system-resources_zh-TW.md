# SD 系統資源（2.0.129 起）

為了替 app 分割區騰空間，部分非必要的大型資源不再內嵌在韌體裡，改由 SD 卡提供。
**沒插卡或檔案讀不到時照常運作**，只是改用退回版本。

| 資源 | SD 路徑 | 來源檔（repo） | 沒有時的退回 |
|------|---------|----------------|--------------|
| 預設關機圖（簡中介面） | `/metalio/e-ink/settings/system/bg_shutdown_zh.a2i1` | `main/assets/embedded/bg_shutdown_zh.a2i1` | resources 分割區的 `bg_shutdown.a2i1`，再沒有就顯示「已關機」文字 |
| 預設關機圖（其他語言） | `/metalio/e-ink/settings/system/bg_shutdown_en.a2i1` | `main/assets/embedded/bg_shutdown_en.a2i1` | 同上 |

使用者在「桌布」裡指定的關機桌布優先於上表，行為不變。

## 放置方式

任選一種：

1. **讀卡機**：把 SD 卡插到電腦，建立 `metalio/e-ink/settings/system/`，複製上表兩個 `.a2i1` 檔進去。
2. **USB 隨身碟模式**（設定 → 儲存）：裝置接電腦後同上複製。
3. **AP 檔案傳輸頁**：上傳到 `settings/system/`。

```bash
# 例：SD 卡掛在 $SD
mkdir -p "$SD/metalio/e-ink/settings/system"
cp main/assets/embedded/bg_shutdown_zh.a2i1 main/assets/embedded/bg_shutdown_en.a2i1 \
   "$SD/metalio/e-ink/settings/system/"
```

`main/assets/embedded/bg_shutdown_*.png` 是 `.a2i1` 的原始美術檔，不進韌體。
