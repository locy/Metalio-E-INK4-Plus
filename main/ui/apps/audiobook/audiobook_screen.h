#pragma once

#include "lvgl.h"

// 有聲書：書庫清單頁 → 播放頁。第一階段只有清單檢視（無封面）。
class AudiobookScreen {
public:
    /** @brief 書庫清單頁（首頁 app 入口） */
    static lv_obj_t* Create();

    /** @brief 播放頁，顯示目前選中的書 */
    static lv_obj_t* CreatePlayer();
};
