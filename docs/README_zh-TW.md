# 文件索引

[English](README.md) | [简体中文](README_zn.md) | **繁體中文**

產品能力與快速開始見[根 README](../README_zh-TW.md)，命令和工具入口見[工具索引](../tools/README_zn.md)。本頁按任務組織專題，不復制正文。

## 使用與功能

- [裝置使用](device-guide_zh-TW.md)
- [SD 目錄與資料保護](sd-storage_zh-TW.md)
- [應用商店](app-store_zh-TW.md)
- [按鍵與手勢](key-bindings_zh-TW.md)
- [Wi-Fi 配置](wifi-config_zh-TW.md)
- [書架搜尋與詞庫](book-search_zh-TW.md)
- [系統字型與擴充字庫](ui-font-extension_zh-TW.md)
- [BLE 翻頁器](ble-pager_zh-TW.md)
- [WorkBuddy](../main/business/workbuddy/README.md)

## 開發與介面

- [多板型、模組邊界與硬體接入](hardware-adaptation_zh-TW.md)
- [ELF 應用、載入器與開發](../tools/elf_app/README_zn.md)
- [UI 排程與閱讀任務](ui-scheduling_zh-TW.md)
- [顯示與刷新](../main/ui/README_zn.md)
- [Flash 分割區](../partitions/README_zn.md)
- [本地檔案傳輸](ap-file-transfer_zh-TW.md)
- [藍牙音訊協議](ble_chip-audio-protocol_zh-TW.md)
- [電量與充電](battery-soc-and-charge_zh-TW.md)
- [低功耗策略](../main/sysmgmt/power/policy/README.md)
- [板級低功耗與音訊初始化](metalio-e-ink4-plus_zh-TW.md)
- [WorkBuddy 音訊與任務生命週期](../main/business/workbuddy/README.md#音频任务与待机)
- [A2UI 渲染](../main/ui/common/drawing/a2ui/README.md)
- [JPEG 影像實現](../main/infra/image/jpeg/README_zn.md)
- [網點模擬灰色](epd-bayer-dither-gray_zh-TW.md)

## 診斷與測試資料

- [SPV 時序診斷](epd-spv-investigation_zh-TW.md)
- [錄音回放診斷](audio-self-test-diagnostics_zh-TW.md)
- [硬體測試矩陣與歷史記錄](hardware-test-matrix_zh-TW.md)
- [主機迴歸測試](../tools/tests/README_zn.md)
- [依賴檢查](../tools/checks/README_zn.md)
- [VCOM 產測](../tools/vcom/README_zn.md)
- [觸控韌體](../main/boards/common/input/touch/ft6336u/firmware/README.md)

## 設計方案

- [SD 資源升級方案（未實現）](sd-font-resources-upgrade_zh-TW.md)

## 文件維護

根 README 只介紹產品與主入口；專題維護功能域；工具及模組維護自己的使用和介面；具體 ELF 應用維護各自操作、業務與範例。相同主題只維護一處完整說明，其他位置摘要引用。修改時同步檢查語言版本、入鏈、相對路徑和錨點；繁體中文版（`*_zh-TW.md`）由 `python tools/docs/zh_tw.py` 從簡體中文自動生成並統一語言欄，請改簡體原文後重跑，不要直接修改繁體檔案；設計方案和歷史測試資料不作為當前能力或驗證保證。
