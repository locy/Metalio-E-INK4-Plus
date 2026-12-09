#pragma once

#include "lvgl.h"

// 有聲書：書庫清單頁 → 播放頁。第一階段只有清單檢視（無封面）。
class AudiobookScreen {
public:
    /** @brief 書庫清單頁（首頁 app 入口） */
    static lv_obj_t* Create();

    /** @brief 播放頁，顯示目前選中的書 */
    static lv_obj_t* CreatePlayer();

    /**
     * @brief 電源鍵攔截（UiInitializeApplications 以 PowerKey_SetInterceptor 全域掛上）：播放中進出關螢幕模式，可在任意任務呼叫
     * @return true 表示已接手；false 表示不在播放也不在關螢幕模式，照原本流程進待機
     */
    static bool HandlePowerKey();

    /** @brief 是否在關螢幕模式（遮罩蓋著，底下頁面不該再翻頁刷屏） */
    static bool ScreenOffActive();
};
