#include "ui/apps/book/reader/book_listen_follow.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <esp_log.h>
#include <esp_timer.h>
#include "business/audiobook/audiobook_player.h"
#include "business/audiobook/http_mp3_source.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/audiobook/audiobook_screen.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/standby/standby_screen.h"

static constexpr const char* kLogTag = "ListenFollow";
static constexpr uint32_t kTickMs = 1000;
static constexpr int64_t kPollUs = 2 * 1000000;       // 問 server 位置的間隔
static constexpr int64_t kIdleStopUs = 30 * 1000000;  // 串流停了這麼久就收掉跟讀（等音訊通道、對話接續都在這之內）

static std::mutex s_mu;
static std::string s_path;  // 跟讀的書；空＝不跟
static lv_timer_t* s_timer = nullptr;
static std::atomic<bool> s_polling{false};
static std::atomic<int> s_chapter{-1};       // server 回報：目錄序號
static std::atomic<uint32_t> s_ratio{0};     // server 回報：章內字元比例（萬分比）
static std::atomic<unsigned> s_seq{0};       // 每收到一筆新位置 +1
static std::atomic<bool> s_paused{false};    // 手動翻頁後暫停
static std::atomic<int> s_paused_chapter{-1};
static int64_t s_last_poll_us = 0;
static int64_t s_idle_since_us = 0;
static unsigned s_applied_seq = 0;

static std::string FollowPath() {
    std::lock_guard<std::mutex> lock(s_mu);
    return s_path;
}

std::string ListenFollowBook() {
    return FollowPath();
}

static void StopTimer() {
    if (s_timer) {
        lv_timer_del(s_timer);
        s_timer = nullptr;
    }
}

static bool ReaderVisible(const std::string& path) {
    const auto& st = Book_State();
    return st.reader.read_scr && lv_obj_is_valid(st.reader.read_scr) && lv_screen_active() == st.reader.read_scr &&
           !StandbyPresentation::IsActive() && !AudiobookScreen::ScreenOffActive() && st.reader.read_chrome == BookUiState::ReadChrome::kReading &&
           st.reader.session && st.reader.session->IsOpen() && !st.reader.opening.load() &&
           !st.reader.standby_paused && !st.reader.deferred_cleanup && st.reader.session->Info().path == path &&
           !ReaderPageWorkPending() && s_reader_paint.seq.load() == s_reader_paint.done.load();
}

static void Poll(const Audiobook::Status& status) {
    const int64_t now = esp_timer_get_time();
    if (s_polling.load() || now - s_last_poll_us < kPollUs) return;
    s_last_poll_us = now;
    s_polling.store(true);
    const std::string url = status.stream_url;
    const uint64_t played = status.played_bytes;
    if (!TaskExecutor::Schedule(
            [url, played] {
                int chapter = -1;
                uint32_t ratio = 0;
                if (audiobook::RequestStreamPosition(url, played, chapter, ratio)) {
                    s_chapter.store(chapter);
                    s_ratio.store(ratio);
                    s_seq.fetch_add(1);
                }
                s_polling.store(false);
            },
            TaskDomain::NetworkIo)) {
        s_polling.store(false);
    }
}

static void Apply() {
    const unsigned seq = s_seq.load();
    if (seq == s_applied_seq) return;
    s_applied_seq = seq;
    const int chapter = s_chapter.load();
    if (s_paused.load()) {
        if (chapter == s_paused_chapter.load()) return;
        s_paused.store(false);  // 念到下一章開頭：恢復跟頁
        ESP_LOGI(kLogTag, "operation=follow result=resumed chapter=%d", chapter);
    }
    auto& session = *Book_State().reader.session;
    if (chapter >= 0 && chapter != session.CurrentTocIndex()) {
        RequestReaderNavigation(BookSession::NavigationKind::kToc, chapter);
        return;
    }
    // ponytail: 頁位置用「章內頁序／章頁數」當字元比例，假設每頁字數相近；誤差見報告，要更準改成比對頁首字元偏移
    const auto anchor = session.CaptureLayoutAnchor();
    if (!anchor.valid || anchor.page_count <= 1) return;  // 結構掃描中只有單頁預覽：等排完
    const int target = std::min<int>(anchor.page_count - 1,
                                     static_cast<int>(uint64_t(s_ratio.load()) * anchor.page_count / audiobook::kRatioOne));
    if (target > anchor.page) {  // 只往前翻，不跟著估算誤差來回跳
        RequestReaderNavigation(BookSession::NavigationKind::kDelta, target - anchor.page);
    }
}

static void OnTick(lv_timer_t*) {
    const std::string path = FollowPath();
    const auto status = Audiobook::GetStatus();
    const int64_t now = esp_timer_get_time();
    if (path.empty()) {
        StopTimer();
        return;
    }
    if (!status.stream || !status.streaming) {
        if (s_idle_since_us == 0) s_idle_since_us = now;
        if (now - s_idle_since_us > kIdleStopUs) {
            ESP_LOGI(kLogTag, "operation=follow result=stopped reason=stream_idle");
            ListenFollowSetBook("");
            StopTimer();
        }
        return;
    }
    s_idle_since_us = 0;
    if (!ReaderVisible(path)) return;  // 離開閱讀畫面（回首頁、開百問）時不跟，回來再接著跟
    Poll(status);
    Apply();
}

void ListenFollowSetBook(const std::string& path) {
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_path != path) {
        s_paused.store(false);
        s_chapter.store(-1);
    }
    s_path = path;
}

void ListenFollowStart() {
    if (FollowPath().empty()) return;
    s_idle_since_us = 0;
    if (!s_timer) {
        s_timer = lv_timer_create(OnTick, kTickMs, nullptr);
    }
}

void ListenFollowManualInput() {
    if (FollowPath().empty() || s_paused.load()) return;
    s_paused_chapter.store(s_chapter.load());
    s_paused.store(true);
    ESP_LOGI(kLogTag, "operation=follow result=paused_by_user chapter=%d", s_paused_chapter.load());
}
