#pragma once

#include <string>

// 閱讀畫面跟讀：書庫串流（show=true）播放時，閱讀畫面依 server 回報的「念到哪章、章內字元比例」自動翻頁。
// 使用者手動翻頁就暫停跟頁，串流念到下一章開頭才恢復。

/** @brief 指定要跟讀的書（完整路徑）；空字串＝停止跟讀。任何執行緒可呼叫 */
void ListenFollowSetBook(const std::string& path);

/** @brief 目前跟讀的書（完整路徑），沒有回空字串 */
std::string ListenFollowBook();

/** @brief 在 LVGL 上下文啟動跟讀定時器（開閱讀畫面後呼叫；重複呼叫無妨） */
void ListenFollowStart();

/** @brief 使用者手動翻頁：暫停跟頁到下一章開頭。任何執行緒可呼叫 */
void ListenFollowManualInput();
