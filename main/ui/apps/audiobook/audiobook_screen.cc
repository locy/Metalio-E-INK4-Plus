#include "ui/apps/audiobook/audiobook_screen.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>
#include "boards/common/display/frontlight.h"
#include "business/audiobook/audiobook_player.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/boot_key_handler.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_text.h"

// ponytail: 介面文字依簡報固定繁體中文，未進語系表；要多語系時再搬到 lang_home.cc
namespace {

constexpr int kRowsPerPage = 8;
constexpr int kPad = 16;
constexpr int kButtonH = 72;

UiPageLifecycle s_page;                       // 目前頁面（書庫或播放頁）
std::vector<audiobook::BookEntry> s_books;    // 最近一次掃描結果
std::string s_scan_error;
bool s_scanned = false;
int s_list_page = 0;

lv_obj_t* s_list = nullptr;       // 書庫清單容器
lv_obj_t* s_pager = nullptr;      // 頁碼
lv_obj_t* s_title = nullptr;      // 播放頁元件
lv_obj_t* s_chapter = nullptr;
lv_obj_t* s_bar = nullptr;
lv_obj_t* s_time = nullptr;
lv_obj_t* s_play = nullptr;
lv_obj_t* s_error = nullptr;
std::string s_shown;              // 上次顯示內容，沒變就不重畫（墨水屏省刷新）
// 關螢幕模式狀態（說明見下方「關螢幕模式」段）
std::atomic<bool> s_screen_off_want{false};  // 目標狀態，電源鍵任務與 UI 任務共用
lv_obj_t* s_screen_off = nullptr;            // 遮罩（僅 UI 任務存取）

lv_obj_t* NewScreen() {
    auto* screen = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(screen, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(screen, UiColorForeground(), 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    ScreenSetIsHome(false);
    ScreenCreateStatusBar(screen);
    return screen;
}

lv_obj_t* Label(lv_obj_t* parent, const char* text, int y, int height, const lv_font_t* font = UiFont()) {
    auto* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, kPad, y);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    ScreenFitLabel(label, LV_HOR_RES - kPad * 2, height, font);
    return label;
}

lv_obj_t* Button(lv_obj_t* parent, const char* text, int x, int y, int w, int h, lv_event_cb_t cb,
                 void* data = nullptr) {
    auto* button = lv_button_create(parent);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, w, h);
    lv_obj_set_style_bg_color(button, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_border_width(button, 2, 0);
    lv_obj_set_style_radius(button, 8, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    auto* label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    ScreenFitLabel(label, w - 16, h - 8);
    lv_obj_center(label);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, data);
    return button;
}

void SetButtonText(lv_obj_t* button, const char* text) {
    auto* label = lv_obj_get_child(button, 0);
    if (label && std::strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

std::string Clock(uint64_t ms) {
    const uint64_t s = ms / 1000;
    char buf[24];
    if (s >= 3600) {
        std::snprintf(buf, sizeof(buf), "%u:%02u:%02u", unsigned(s / 3600), unsigned(s / 60 % 60), unsigned(s % 60));
    } else {
        std::snprintf(buf, sizeof(buf), "%02u:%02u", unsigned(s / 60), unsigned(s % 60));
    }
    return buf;
}

// ── 書庫清單頁 ─────────────────────────────────────────

int PageCount() { return std::max<int>(1, (int(s_books.size()) + kRowsPerPage - 1) / kRowsPerPage); }

void OpenBook(lv_event_t* e) {
    const size_t index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e));
    if (index >= s_books.size()) return;
    const auto status = Audiobook::GetStatus();
    // 點目前這本：只回播放頁，不打斷播放狀態
    if (!status.loaded || status.path != s_books[index].path) Audiobook::Open(s_books[index]);
    ScreenNavigateTo(AudiobookScreen::CreatePlayer);
}

void RebuildList() {
    if (!s_list) return;
    lv_obj_clean(s_list);
    const int width = LV_HOR_RES - kPad * 2;
    if (!s_scanned || s_books.empty()) {
        std::string text = !s_scanned ? "讀取書庫中…" : s_scan_error.empty() ? "書庫沒有書" : s_scan_error;
        if (s_scanned) {
            text += "\n\n請把 M4B／M4A 有聲書放到 SD 卡\n" AUDIOBOOK_ROOT_TEXT
                    "\n一個資料夾一本書，或直接放單一檔案";
        }
        auto* hint = lv_label_create(s_list);
        lv_label_set_text(hint, text.c_str());
        lv_obj_set_pos(hint, 0, kPad);
        ScreenFitLabel(hint, width, kButtonH * 6);
    } else {
        s_list_page = std::min(s_list_page, PageCount() - 1);
        const auto status = Audiobook::GetStatus();
        const int row_h = (lv_obj_get_height(s_list) - (kRowsPerPage - 1) * 8) / kRowsPerPage;
        const size_t first = size_t(s_list_page) * kRowsPerPage;
        for (size_t i = first; i < std::min(s_books.size(), first + kRowsPerPage); ++i) {
            const auto& book = s_books[i];
            std::string text = book.title;
            if (status.loaded && status.path == book.path) text = (status.playing ? "【播放中】" : "【暫停】") + text;
            if (book.folder) text += "（" + std::to_string(book.tracks.size()) + " 檔）";
            Button(s_list, text.c_str(), 0, int(i - first) * (row_h + 8), width, row_h, OpenBook,
                   reinterpret_cast<void*>(uintptr_t(i)));
        }
    }
    if (s_pager) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%d / %d", s_list_page + 1, PageCount());
        lv_label_set_text(s_pager, buf);
    }
}

void TurnPage(int delta) {
    const int next = std::clamp(s_list_page + delta, 0, PageCount() - 1);
    if (next == s_list_page) return;
    s_list_page = next;
    RebuildList();
}

struct ScanResult {
    uint32_t generation;
    std::vector<audiobook::BookEntry> books;
    std::string error;
};

void ApplyScan(void* data) {
    std::unique_ptr<ScanResult> result(static_cast<ScanResult*>(data));
    if (!s_page.IsCurrent(result->generation)) return;
    s_books = std::move(result->books);
    s_scan_error = std::move(result->error);
    s_scanned = true;
    RebuildList();
}

void StartScan() {
    const uint32_t generation = s_page.Generation();
    const bool queued = TaskExecutor::Schedule(
        [generation] {
            auto* result = new (std::nothrow) ScanResult{generation, {}, {}};
            if (!result) return;
            result->books = Audiobook::ScanLibrary(result->error);
            if (!ScreenLvAsync(ApplyScan, result)) delete result;
        },
        TaskDomain::Storage);
    if (!queued) {
        s_scanned = true;
        s_scan_error = "系統忙碌，請稍後再進入";
        RebuildList();
    }
}

bool LibraryPageKey(const char* key, bool /*long_press*/) {
    if (!std::strcmp(key, "vk_prev")) TurnPage(-1);
    else if (!std::strcmp(key, "vk_next")) TurnPage(1);
    else return false;
    return true;
}

// ── 播放頁 ────────────────────────────────────────────

void RefreshPlayer() {
    if (!s_title || s_screen_off) return;  // 遮罩期間不更新，避免底下時間每秒觸發墨水屏刷新
    const auto s = Audiobook::GetStatus();
    std::string chapter;
    if (s.chapter >= 0) {
        chapter = "第 " + std::to_string(s.chapter + 1) + "／" + std::to_string(s.chapter_count) + " 章";
        if (!s.chapter_title.empty()) chapter += "  " + s.chapter_title;
    } else if (s.track_count > 1) {
        chapter = "第 " + std::to_string(s.track + 1) + "／" + std::to_string(s.track_count) + " 檔  " + s.track_name;
    } else {
        chapter = s.track_name;
    }
    if (s.chapter >= 0 && s.track_count > 1) {
        chapter += "\n（檔案 " + std::to_string(s.track + 1) + "／" + std::to_string(s.track_count) + "）";
    }
    const std::string time = Clock(s.pos_ms) + " / " + (s.dur_ms ? Clock(s.dur_ms) : std::string("--:--"));
    const std::string shown = s.title + '\x1f' + chapter + '\x1f' + time + '\x1f' + s.error + (s.playing ? "1" : "0");
    if (shown == s_shown) return;
    s_shown = shown;
    lv_label_set_text(s_title, s.loaded ? s.title.c_str() : "尚未選書");
    lv_label_set_text(s_chapter, chapter.c_str());
    lv_label_set_text(s_time, time.c_str());
    lv_label_set_text(s_error, s.error.c_str());
    const int32_t permille = s.dur_ms ? int32_t(std::min<uint64_t>(1000, s.pos_ms * 1000 / s.dur_ms)) : 0;
    lv_bar_set_value(s_bar, permille, LV_ANIM_OFF);
    SetButtonText(s_play, s.playing ? "暫停" : "播放");
}

void OnPlay(lv_event_t*) {
    Audiobook::SetPlaying(!Audiobook::GetStatus().playing);
    RefreshPlayer();
}

void OnRestart(lv_event_t* e) {
    ScreenDialogAction actions[] = {
        {"從頭播放", [] {
             Audiobook::Restart();
             Audiobook::SetPlaying(true);
         }},
        {"取消", {}},
    };
    ScreenShowChoiceDialog(lv_obj_get_screen(lv_event_get_target_obj(e)), "要從第一章開頭重新播放嗎？\n目前進度會被覆蓋。",
                           actions, 2);
}

bool PlayerPageKey(const char* key, bool /*long_press*/) {
    // 翻頁鍵：上一頁＝倒退 15 秒、下一頁＝前進 15 秒
    if (!std::strcmp(key, "vk_prev")) Audiobook::Seek(-15);
    else if (!std::strcmp(key, "vk_next")) Audiobook::Seek(15);
    else return false;
    return true;
}

// ── 關螢幕模式 ──────────────────────────────────────────
// 播放中按電源鍵：關前光（不改亮度設定）、lv_layer_top 蓋全螢幕遮罩；音訊／SD／Wi-Fi 不動。
// 遮罩登記為 Locked 的 UiModal：觸控、翻頁鍵、音量鍵、BOOT 全部吃掉，防口袋誤觸。

lv_timer_t* s_screen_off_timer = nullptr;
UiModal s_screen_off_modal;

void ApplyScreenOff(void* = nullptr);

void CheckScreenOff(lv_timer_t*) {
    // 播完、暫停、被語音助理佔用（Stop 會清 want_play）都會讓 playing 變 false → 自動恢復
    if (!audiobook::NextScreenOff(true, Audiobook::GetStatus().playing, false)) {
        s_screen_off_want.store(false);
        ApplyScreenOff();
    }
}

void ApplyScreenOff(void*) {
    const bool want = s_screen_off_want.load();
    if (want == (s_screen_off != nullptr)) return;
    if (want) {
        s_screen_off = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(s_screen_off);
        lv_obj_set_size(s_screen_off, LV_HOR_RES, LV_VER_RES);
        lv_obj_set_style_bg_color(s_screen_off, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(s_screen_off, LV_OPA_COVER, 0);
        lv_obj_add_flag(s_screen_off, LV_OBJ_FLAG_CLICKABLE);  // 吃掉觸控
        lv_obj_remove_flag(s_screen_off, LV_OBJ_FLAG_SCROLLABLE);
        auto* hint = lv_label_create(s_screen_off);
        lv_label_set_text(hint, "有聲書播放中\n按電源鍵喚醒");
        lv_obj_set_style_text_font(hint, UiFont(UiFontRole::LargeEmphasis), 0);
        lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(hint);
        lv_obj_move_foreground(s_screen_off);
        s_screen_off_modal.Bind(s_screen_off, nullptr, nullptr, UiModalPolicy::Locked);
        // ponytail: 1 秒輪詢播放狀態，畫面不變所以不刷墨水屏；要省這點 CPU 再改成播放器狀態回呼
        s_screen_off_timer = lv_timer_create(CheckScreenOff, 1000, nullptr);
        Frontlight::GetInstance().SetOutputDeferred(true);
    } else {
        Frontlight::GetInstance().SetOutputDeferred(false);
        lv_timer_delete(s_screen_off_timer);
        s_screen_off_timer = nullptr;
        s_screen_off_modal.Unbind();
        lv_obj_delete(s_screen_off);
        s_screen_off = nullptr;
    }
}

void ResetPointers() {
    s_list = s_pager = s_title = s_chapter = s_bar = s_time = s_play = s_error = nullptr;
    s_shown.clear();
}

}  // namespace

bool AudiobookScreen::HandlePowerKey() {
    const bool active = s_screen_off_want.load();
    const bool playing = Audiobook::GetStatus().playing;
    if (!active && !playing) return false;  // 沒在播放：電源鍵行為不變
    s_screen_off_want.store(audiobook::NextScreenOff(active, playing, true));
    if (!ScreenLvAsyncUrgent(ApplyScreenOff)) ScreenLvAsync(ApplyScreenOff);
    return true;
}

lv_obj_t* AudiobookScreen::Create() {
    PowerKey_SetInterceptor(HandlePowerKey);  // 播放只能從有聲書頁面開始，進頁掛上即可
    auto* screen = NewScreen();
    const int top = ScreenStatusBarHeight() + 8;
    Label(screen, "有聲書", top, 48, UiFont(UiFontRole::TitleEmphasis));
    const int footer_y = LV_VER_RES - kButtonH - kPad;
    s_list = lv_obj_create(screen);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_pos(s_list, kPad, top + 56);
    lv_obj_set_size(s_list, LV_HOR_RES - kPad * 2, footer_y - (top + 56) - kPad);
    lv_obj_remove_flag(s_list, LV_OBJ_FLAG_SCROLLABLE);
    const int third = (LV_HOR_RES - kPad * 2 - 16) / 3;
    Button(screen, "上一頁", kPad, footer_y, third, kButtonH, [](lv_event_t*) { TurnPage(-1); });
    s_pager = lv_label_create(screen);
    lv_obj_set_style_text_font(s_pager, UiFont(), 0);
    lv_obj_set_width(s_pager, third);
    lv_obj_set_style_text_align(s_pager, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_pager, kPad + third + 8, footer_y + (kButtonH - UiFont()->line_height) / 2);
    Button(screen, "下一頁", kPad + (third + 8) * 2, footer_y, third, kButtonH, [](lv_event_t*) { TurnPage(1); });

    lv_obj_add_event_cb(screen, [](lv_event_t* e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) ResetPointers();
    }, LV_EVENT_DELETE, nullptr);
    s_page.Bind(screen, {[] {
                             // 從播放頁返回時更新「播放中」標記
                             static std::string last;
                             const auto st = Audiobook::GetStatus();
                             const std::string now = st.path + (st.playing ? "1" : "0");
                             if (now != last) {
                                 last = now;
                                 if (s_scanned) RebuildList();
                             }
                         },
                         nullptr, nullptr, 1000});
    VkKey_AttachScreen(screen, "audiobook", {.factory = AudiobookScreen::Create, .on_page_key = LibraryPageKey});
    lv_obj_update_layout(screen);
    s_scanned = false;  // 每次進入重掃，SD 內容可能換過
    s_list_page = 0;
    RebuildList();
    StartScan();
    return screen;
}

lv_obj_t* AudiobookScreen::CreatePlayer() {
    PowerKey_SetInterceptor(HandlePowerKey);
    auto* screen = NewScreen();
    const int top = ScreenStatusBarHeight() + 16;
    const int width = LV_HOR_RES - kPad * 2;
    s_title = Label(screen, "", top, 120, UiFont(UiFontRole::LargeEmphasis));
    lv_obj_set_height(s_title, 120);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    s_chapter = Label(screen, "", top + 140, 110);
    lv_obj_set_height(s_chapter, 110);
    lv_label_set_long_mode(s_chapter, LV_LABEL_LONG_DOT);

    const int bar_y = top + 280;
    s_bar = lv_bar_create(screen);
    lv_obj_set_pos(s_bar, kPad, bar_y);
    lv_obj_set_size(s_bar, width, 24);
    lv_bar_set_range(s_bar, 0, 1000);
    lv_obj_set_style_bg_color(s_bar, UiColorBackground(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_bar, UiColorForeground(), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_bar, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, UiColorForeground(), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar, 0, LV_PART_INDICATOR);
    s_time = Label(screen, "", bar_y + 36, 48);

    const int third = (width - 16) / 3;
    const int row1 = bar_y + 110;
    const int row2 = row1 + kButtonH + 16;
    Button(screen, "倒退 15 秒", kPad, row1, third, kButtonH, [](lv_event_t*) { Audiobook::Seek(-15); });
    s_play = Button(screen, "播放", kPad + third + 8, row1, third, kButtonH, OnPlay);
    Button(screen, "前進 15 秒", kPad + (third + 8) * 2, row1, third, kButtonH, [](lv_event_t*) { Audiobook::Seek(15); });
    Button(screen, "上一章", kPad, row2, third, kButtonH, [](lv_event_t*) { Audiobook::Chapter(-1); });
    Button(screen, "從頭播放", kPad + third + 8, row2, third, kButtonH, OnRestart);
    Button(screen, "下一章", kPad + (third + 8) * 2, row2, third, kButtonH, [](lv_event_t*) { Audiobook::Chapter(1); });
    s_error = Label(screen, "", row2 + kButtonH + 24, 96);
    lv_obj_set_height(s_error, 96);

    lv_obj_add_event_cb(screen, [](lv_event_t* e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) ResetPointers();
    }, LV_EVENT_DELETE, nullptr);
    s_page.Bind(screen, {RefreshPlayer, nullptr, nullptr, 1000});
    VkKey_AttachScreen(screen, "audiobook_player",
                       {.factory = AudiobookScreen::CreatePlayer, .on_page_key = PlayerPageKey});
    RefreshPlayer();
    return screen;
}
