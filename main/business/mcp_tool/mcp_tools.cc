#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <atomic>
#include <esp_timer.h>
#include <memory>
#include <mutex>
#include <new>
#include <utility>
#include <vector>
#include <stdexcept>
#include <cJSON.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "mcp_tools.h"
#include "infra/storage/settings.h"
#include "sysmgmt/tasks/task_executor.h"
#include "infra/protocols/mcp/mcp_server.h"
#include "boards/common/board/board.h"
#include "boards/common/audio/audio_codec.h"
#include "boards/common/camera/camera.h"
#include "boards/common/display/backlight.h"
#include "boards/common/display/frontlight.h"
#include "business/conversation/vision/camera_vision.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "boards/common/storage/sd_directory_page.h"
#include "business/audiobook/audiobook_player.h"
#include "business/reader/book_bookmark_jobs.h"
#include "business/reader/book_home_snapshot.h"
#include "business/reader/book_library.h"
#include "business/reader/book_session.h"
#include "business/reader/listen_anchor.h"
#include "lang_literals.h"
#include "sysmgmt/update/firmware_update.h"

static CameraVision s_vision;

// ---- 語音朗讀：語音選中的書（未選則最近閱讀的書） ----
// 對話須在百問畫面進行，離開正文時正文會話已釋放，故每次呼叫在背景開一個獨立 BookSession，
// 只讀目前頁（advance 時翻一頁並存 .pos）後立即關閉；不碰 Book_State／LVGL 物件，不常駐任何資源。
// 開書沿用 BookSession::Open 的「源錨點單頁預覽」路徑，不建全書索引。

// 只量測不繪製的字型：旁路分頁只需字寬與行高，不借用正文畫面的 SD 字型（非執行緒安全）。
// ponytail: 固定字寬估算每頁字數，與正文實際分頁不同；朗讀只需「一段」，不需逐頁對齊畫面。
static bool ReaderMetricGlyph(const lv_font_t*, lv_font_glyph_dsc_t* dsc, uint32_t letter, uint32_t) {
    const uint16_t w = letter < 0x80 ? 14 : 28;
    *dsc = {};
    dsc->adv_w = w;
    dsc->box_w = w;
    dsc->box_h = 28;
    dsc->format = LV_FONT_GLYPH_FORMAT_A1;
    return true;
}

static const lv_font_t* ReaderMetricFont() {
    static lv_font_t font = [] {
        lv_font_t f{};
        f.get_glyph_dsc = ReaderMetricGlyph;
        f.line_height = 40;
        f.base_line = 8;
        return f;
    }();
    return &font;
}

enum class ReaderDirection { kStay, kNext, kPrev };

using ReaderAnchor = BookSession::LayoutAnchor;

// 語音選書狀態：selected_path 存 NVS（namespace "voice_reader"、key "book"）跨開機，
// 閱讀進度本來就由 BookSession 寫進各書的 .pos，不另存；history/saved_key 只供「上一頁」回退，重啟清空即可。
// ponytail: 只在 open_book 換書時寫 flash（翻頁不寫），首次語音存取時才從 NVS 載入，不掛開機流程。
struct VoiceReaderState {
    std::mutex mu;
    bool loaded = false;                // selected_path 是否已從 NVS 載入
    std::string selected_path;          // open_book 選中的書；空表示沒選過
    std::string history_path;           // 下列錨點所屬的書
    std::vector<ReaderAnchor> history;  // 語音「下一頁」之前的錨點，供「上一頁」回退
    std::string saved_key;              // 語音最後存檔那頁的頁首位置；開書時不符代表正文改過進度，history 作廢
    // 語音游標：記憶體為準。對話中內部 RAM 不足時 app_storage 建不起來，.pos 會寫入失敗（errno=11），
    // 若只靠 .pos 讀回，連續「下一頁」會一直重念同一頁；游標讓翻頁不依賴存檔成功，寫入延後補做。
    std::string cursor_path;            // 下列游標所屬的書；空表示沒有游標
    ReaderAnchor cursor;                // 語音目前念到的頁首
    std::string cursor_key;             // 游標頁的頁首位置（PageKey）
    std::string cursor_base_key;        // 設游標時 .pos 的頁首位置；開書時 .pos 兩者皆不符＝正文改過進度，游標作廢
    bool cursor_pending = false;        // 游標尚未成功送出 .pos 寫入
};
static VoiceReaderState s_voice;
static constexpr const char* kVoiceNvsNs = "voice_reader";

// 呼叫端須持有 s_voice.mu。
static const std::string& VoiceSelectedPathLocked() {
    if (!s_voice.loaded) {
        s_voice.loaded = true;
        s_voice.selected_path = Settings(kVoiceNvsNs).GetString("book");
    }
    return s_voice.selected_path;
}

// 2026-12-08 實機證實：OpenBookJob 跑在 TaskDomain::Image（task_executor.h 明載 Image 領域
// 「與存儲提交獨立」，不該做 NVS/flash 提交），在這個執行緒直接 nvs_commit 會跟畫面刷新搶同一個
// flash 快取狀態機，導致 esp_flash_write 內部 assert 直接重開機（同一位址每次必中，不是低記憶體
// 偶發）。改成排到 TaskDomain::Storage 非同步寫入，跟 .pos 進度寫入（QueueProgressWrite）同一模式；
// 排不進去就只留記憶體，行為跟原本的失敗語意一致。
static void VoiceSelectBook(const std::string& path) {
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        if (VoiceSelectedPathLocked() == path) {
            return;  // 同一本不重寫 flash
        }
        s_voice.selected_path = path;
    }
    if (!TaskExecutor::Schedule(
            [path]() {
                Settings settings(kVoiceNvsNs, true);
                if (!settings.SetString("book", path) || !settings.Commit()) {
                    ESP_LOGW("McpReader", "voice book persist failed; selection kept in memory only");
                }
            },
            TaskDomain::Storage)) {
        ESP_LOGW("McpReader", "voice book persist not scheduled; selection kept in memory only");
    }
}
static constexpr size_t kVoiceHistoryMax = 48;  // 同正文預覽回退深度

// 頁首內容位置，與 .pos 存的正文錨點同源（TXT：位元組偏移；章節書：首個正文項的章/塊/偏移）。
static std::string PageKey(const BookSession& session, bool txt) {
    if (txt) {
        const ReaderAnchor a = session.CaptureLayoutAnchor();
        return a.valid ? "t" + std::to_string(a.txt_byte_off) : std::string();
    }
    if (const Page* page = session.CurrentPageData()) {
        for (const auto& item : page->items) {
            if (item.source_block != UINT32_MAX) {
                return std::to_string(item.source_chapter) + "/" + std::to_string(item.source_block) + "/" +
                       std::to_string(item.source_begin);
            }
        }
    }
    return {};
}

// 開書後套用語音游標，回傳開書當下 .pos 的頁首位置。.pos 已是游標頁則不必移動；
// .pos 仍是設游標前的舊頁（寫入失敗或尚未落地）就移到游標；其餘代表正文改過進度，游標作廢。
static std::string ApplyVoiceCursor(BookSession& session, const std::string& path, bool txt) {
    const std::string pos_key = PageKey(session, txt);
    ReaderAnchor cursor;
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        if (s_voice.cursor_path != path || !s_voice.cursor.valid) {
            return pos_key;
        }
        if (pos_key.empty() || (pos_key != s_voice.cursor_key && pos_key != s_voice.cursor_base_key)) {
            s_voice.cursor_path.clear();
            s_voice.cursor = {};
            s_voice.cursor_pending = false;
            return pos_key;
        }
        if (pos_key == s_voice.cursor_key) {
            return pos_key;
        }
        cursor = s_voice.cursor;
    }
    if (!session.SeekPreviewAnchor(cursor)) {
        ESP_LOGW("McpReader", "voice cursor seek failed; reading saved position");
    }
    return pos_key;
}

struct ReaderSnapshot {
    bool open = false;      // 是否成功開書
    std::string message;    // 無法朗讀時要念給使用者的說明
    std::string title;
    std::string chapter;
    int progress_x10 = -1;
    std::string text;       // 目前頁純文字
    bool image_only = false;
    bool selected = false;  // true：語音選中的書；false：最近閱讀的書
    bool at_end = false;    // 已無下一頁
    bool chapter_changed = false;  // next 翻頁後章名與翻頁前不同（兩者皆非空才算）
    // 續聽（進度存在 xiaozhi-server）：頁首源位置與書 id 原料
    std::string anchor;               // 目前頁首的 ListenAnchor 字串；空表示無法定位
    int toc_index = -1;               // 目前目錄項序號（從 0 起），未知 -1
    std::string book_title;           // .ebook 檔內書名（書 id 原料）
    std::vector<std::string> toc;     // 全部章名（want_toc 才填）
    int toc_n = 0;                    // 章數
};

// 語音朗讀請求：seek／chapter 優先於 dir（三者只會擇一生效）。
struct VoiceReadRequest {
    ReaderDirection dir = ReaderDirection::kStay;
    bool want_text = false;
    std::string seek;   // 續聽：跳到 ListenAnchor 位置（由伺服器帶上次念到的頁首）
    int chapter = 0;    // 0 不跳章；N>0 跳到第 N 章；-1 回到目前這章開頭
    bool want_toc = false;
};

static void CollectPageText(const Page& page, ReaderSnapshot& out) {
    bool has_image = false;
    for (const auto& item : page.items) {
        if (item.kind == ContentKind::kImage) {
            has_image = true;
        } else if (!item.text.empty()) {
            // 段首換行，段內續行直接相接，避免 TTS 在每個排版行尾停頓
            if (!out.text.empty() && (item.para_indent || item.chapter_title || item.para_gap_before)) {
                out.text += '\n';
            } else if (!out.text.empty() && std::isalnum(static_cast<unsigned char>(out.text.back())) &&
                       std::isalnum(static_cast<unsigned char>(item.text.front()))) {
                out.text += ' ';  // 英文折行處補回字間空白
            }
            out.text += item.text;
            if (item.hyphenated && !out.text.empty() && out.text.back() == '-') {
                out.text.pop_back();  // 排版加的連字號不屬原文
            }
        }
    }
    out.image_only = out.text.empty() && has_image;
}

// 在背景工作執行緒執行：開書、依方向移動、取頁文字，移動過才存進度，結束即關閉會話。
// 語意：目前進度＝正在念的這頁。stay 重念、next 先翻下一頁再念、prev 先回上一頁再念。
// 頁首錨點轉續聽錨點字串（源位置，與排版無關）
static std::string ListenAnchorOf(const ReaderAnchor& a) {
    if (!a.valid) {
        return {};
    }
    if (a.txt) {
        return EncodeListenAnchor({true, 0, 0, a.txt_byte_off, a.txt_at_para_start});
    }
    if (a.source_block == UINT32_MAX) {
        return {};
    }
    return EncodeListenAnchor({false, a.source_chapter, a.source_block, a.source_offset, a.source_para_start});
}

// 續聽：跳到伺服器記錄的源位置。只支援開書後的單頁預覽（語音開書一定是這個狀態）。
static bool SeekListenAnchor(BookSession& session, const std::string& text, bool txt) {
    ListenAnchor la;
    if (!DecodeListenAnchor(text, la) || la.txt != txt) {
        return false;
    }
    ReaderAnchor a;
    a.valid = true;
    a.txt = la.txt;
    a.txt_byte_off = la.offset;
    a.txt_at_para_start = la.para;
    a.source_chapter = la.chapter;
    a.source_block = la.block;
    a.source_offset = la.offset;
    a.source_para_start = la.para;
    return session.SeekPreviewAnchor(a);
}

// 第 N 章：先找章名是「第N章／回／節」的目錄項，找不到才當第 N 個目錄項。
static int FindChapterToc(const BookSession& session, int number) {
    const int count = session.TocCount();
    for (int i = 0; i < count; ++i) {
        if (const TocEntry* e = session.TocAt(i); e && ListenChapterNumber(e->title) == number) {
            return i;
        }
    }
    return number - 1 < count ? number - 1 : -1;
}

static void ReadVoiceBook(const VoiceReadRequest& req, ReaderSnapshot& out) {
    const ReaderDirection dir = req.dir;
    const bool want_text = req.want_text;
    if (!SdCardManager::GetInstance().IsMounted()) {
        out.message = LangLiteral_MCP_READER_NO_BOOK;
        return;
    }
    std::string path;
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        path = VoiceSelectedPathLocked();
    }
    out.selected = !path.empty();
    if (path.empty()) {
        path = BookHomeSnapshotLoadLatestAbsPath();
    }
    if (path.empty()) {
        out.message = LangLiteral_MCP_READER_NO_BOOK;
        return;
    }
    // ponytail: 檢查與開書之間有極短競態；正文與旁路同時寫 .pos 時以後寫者為準，不會損毀（原子寫入）。
    if (BookSession::IsPathOpen(path)) {
        out.message = LangLiteral_MCP_READER_BUSY;
        return;
    }
    BookInfo info;
    info.path = path;
    info.title = TitleFromPath(path.c_str());
    info.format = DetectFormatByPath(path.c_str());

    auto session = std::make_unique<BookSession>();
    session->SetFont(ReaderMetricFont());
    session->SetViewport(DISPLAY_WIDTH - 64, DISPLAY_HEIGHT - 120);
    if (!session->Open(info)) {
        ESP_LOGW("McpReader", "open failed error=%d", static_cast<int>(session->Error()));
        out.message = LangLiteral_MCP_READER_OPEN_FAILED;
        return;
    }

    const bool txt = info.format == BookFormat::kTxt;
    const std::string pos_key = ApplyVoiceCursor(*session, path, txt);

    // 取回這本書的語音回退錨點；正文期間改過進度就作廢，避免跳回過時位置。
    std::vector<ReaderAnchor> history;
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        const std::string key = PageKey(*session, txt);
        if (s_voice.history_path != path || key.empty() || key != s_voice.saved_key) {
            s_voice.history.clear();
            s_voice.history_path = path;
        }
        history = s_voice.history;
    }

    bool moved = false;
    if (!req.seek.empty()) {
        // 跳轉失敗（書改過、錨點不在這本）就念目前這頁，伺服器端會改從頁首念
        moved = SeekListenAnchor(*session, req.seek, txt);
        if (moved) {
            history.clear();
        } else {
            ESP_LOGW("McpReader", "listen seek failed; reading current page");
        }
    } else if (req.chapter != 0) {
        const int index = req.chapter < 0 ? session->CurrentTocIndex() : FindChapterToc(*session, req.chapter);
        if (index < 0 || !session->GoToToc(index)) {
            session->DiscardCloseProgress();
            session->Close();
            out.message = LangLiteral_MCP_READER_CHAPTER_NOT_FOUND;
            return;
        }
        moved = true;
        history.clear();
    } else if (dir == ReaderDirection::kNext) {
        const ReaderAnchor before = session->CaptureLayoutAnchor();
        const std::string before_chapter = session->CurrentTocTitle();
        if (!session->HasNextPage() || !session->NextPage()) {
            session->DiscardCloseProgress();
            session->Close();
            out.message = LangLiteral_MCP_READER_BOOK_END;
            return;
        }
        moved = true;
        // ponytail: 章名比對；結構掃描中的單頁預覽可能拿不到章名，這時只念到書尾或被打斷才停
        const std::string after_chapter = session->CurrentTocTitle();
        out.chapter_changed = !before_chapter.empty() && !after_chapter.empty() && after_chapter != before_chapter;
        if (before.valid) {
            if (history.size() == kVoiceHistoryMax) {
                history.erase(history.begin());
            }
            history.push_back(before);
        }
    } else if (dir == ReaderDirection::kPrev) {
        // 剛開書的單頁預覽沒有往回的頁面，先用語音記下的錨點回退，沒有才用正文 PrevPage。
        if (!history.empty() && session->SeekPreviewAnchor(history.back())) {
            history.pop_back();
            moved = true;
        } else if (session->HasPrevPage() && session->PrevPage()) {
            history.clear();
            moved = true;
        }
        if (!moved) {
            session->DiscardCloseProgress();
            session->Close();
            out.message = LangLiteral_MCP_READER_AT_START;
            return;
        }
    }

    out.open = true;
    out.title = session->Title();
    out.chapter = session->CurrentTocTitle();
    out.progress_x10 = session->ReadingProgressX10();
    if (want_text) {
        if (const Page* page = session->CurrentPageData()) {
            CollectPageText(*page, out);
        }
    }
    out.at_end = !session->HasNextPage();
    const std::string here = PageKey(*session, txt);
    const ReaderAnchor anchor = session->CaptureLayoutAnchor();
    out.anchor = ListenAnchorOf(anchor);
    out.toc_index = session->CurrentTocIndex();
    {
        std::vector<std::string> titles;
        session->ListenIdentity(out.book_title, titles);
        out.toc_n = static_cast<int>(titles.size());
        if (req.want_toc) {
            out.toc = std::move(titles);
        }
    }
    // 翻過頁，或 .pos 還停在游標之前（上次寫入失敗）就寫；stay 且已同步則不動 .pos。
    const bool persist = moved || (!here.empty() && here != pos_key);
    bool saved = false;
    if (persist) {
        saved = session->PrepareClose();  // 送出新錨點；關閉時不再重複寫入
        if (!saved) {
            ESP_LOGW("McpReader", "progress save deferred errno=%d; voice cursor kept in memory", errno);
        }
    } else {
        session->DiscardCloseProgress();
    }
    session->Close();
    if (persist && anchor.valid && !here.empty()) {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        if (s_voice.history_path == path) {
            s_voice.history = std::move(history);
            s_voice.saved_key = here;
        }
        if (s_voice.cursor_path != path) {
            s_voice.cursor_base_key = pos_key;
        } else if (saved) {
            s_voice.cursor_base_key = here;
        }  // 寫入失敗：base 維持游標建立前的 .pos 頁，讓下次開書認得「.pos 沒被正文改過」
        s_voice.cursor_path = path;
        s_voice.cursor = anchor;
        s_voice.cursor_key = here;
        s_voice.cursor_pending = !saved;
    }
}

bool VoiceReaderFlushPending(uint32_t wait_ms) {
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        if (!s_voice.cursor_pending) {
            return true;
        }
    }
    // 內部 RAM 回升後補寫 .pos；失敗就留待下次語音朗讀再寫。
    auto done = std::make_shared<std::atomic<bool>>(false);
    if (!TaskExecutor::Schedule(
            [done] {
                try {
                    ReaderSnapshot snap;
                    ReadVoiceBook(VoiceReadRequest{}, snap);
                } catch (const std::bad_alloc&) {
                    ESP_LOGE("McpReader", "voice progress flush failed result=no_memory");
                }
                done->store(true);
            },
            TaskDomain::Image)) {
        ESP_LOGW("McpReader", "voice progress flush not scheduled; retry on next voice read");
        return false;
    }
    if (wait_ms == 0) {
        return true;
    }
    const int64_t deadline = esp_timer_get_time() + int64_t(wait_ms) * 1000;
    while (!done->load() && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    const int64_t left_ms = (deadline - esp_timer_get_time()) / 1000;
    bool ok = done->load() && left_ms > 0 && BookSession::WaitProgressWritesIdle(uint32_t(left_ms));
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        ok = ok && !s_voice.cursor_pending;
    }
    ESP_LOGI("McpReader", "voice progress flush result=%s", ok ? "saved" : "failed");
    return ok;
}

// ---- 書庫：沿用書架搜尋的遞迴目錄分頁（SdDirectoryPage），不另寫掃檔 ----
static constexpr int kLibraryScanMax = 200;   // ponytail: 只看前 200 本，書庫更大再改分頁
static constexpr size_t kLibraryReplyMax = 20;

static bool LibraryFilter(const char* name, bool directory) {
    return directory || DetectFormatByPath(name) != BookFormat::kUnknown;
}

// 最近閱讀在前，其餘依目錄順序；只回書（不含資料夾）。
static bool ListLibrary(std::vector<std::string>& out) {
    static SdDirectoryPage dir;  // 僅 Image 執行緒使用（工作依序執行）
    dir.Request({kDefaultBooksDir}, LibraryFilter, 0, kLibraryScanMax, true, nullptr, true, {}, true);
    SdDirectoryPage::Result result;
    bool received = false;
    for (int i = 0; i < 300 && !received; ++i) {  // 最多約 15 秒，低於語音端 25 秒逾時
        received = dir.Poll(result);
        if (!received) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    dir.Cancel();
    if (!received || !result.ok) {
        ESP_LOGW("McpReader", "library list failed received=%d", received ? 1 : 0);
        return false;
    }
    std::vector<std::string> recent;
    BookHomeSnapshotLoadRecentAbsPaths(recent);
    const auto scanned = [&result](const std::string& path) {
        return std::any_of(result.entries.begin(), result.entries.end(),
                           [&path](const SdDirectoryPage::Entry& e) { return !e.directory && e.path == path; });
    };
    // 最近閱讀紀錄不檢查磁碟：已刪的書不列；掃描被截斷（more）時無法判斷，照列。
    for (const auto& path : recent) {
        if (result.more || scanned(path)) {
            out.push_back(path);
        }
    }
    for (auto& entry : result.entries) {
        if (!entry.directory && std::find(recent.begin(), recent.end(), entry.path) == recent.end()) {
            out.push_back(std::move(entry.path));
        }
    }
    return true;
}

// 比對用：英文轉小寫、去掉空白與書名號等標點。
static std::string NormalizeTitle(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        const std::string ch = s.substr(i, len);
        i += len;
        if (len == 1) {
            if (std::isalnum(c)) {
                out += static_cast<char>(std::tolower(c));
            }
        } else if (ch != "《" && ch != "》" && ch != "「" && ch != "」" && ch != "　" && ch != "，" && ch != "、" &&
                   ch != "：" && ch != "（" && ch != "）") {
            out += ch;
        }
    }
    return out;
}

// 共同字元數（UTF-8 字元計），作為找不到時的近似候選分數。
static int SharedChars(const std::string& a, const std::string& b) {
    int score = 0;
    for (size_t i = 0; i < a.size();) {
        const auto c = static_cast<unsigned char>(a[i]);
        const size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (b.find(a.substr(i, len)) != std::string::npos) {
            ++score;
        }
        i += len;
    }
    return score;
}

struct LibraryReply {
    bool ok = false;                   // 書庫可讀
    std::vector<std::string> paths;    // list：前 N 本；open：找不到時的候選
    std::vector<int> progress_x10;     // list：對應 paths 的進度千分比，-1 表示未讀
    std::string chosen;                // open：選中的書
    int chosen_progress_x10 = -1;
};

static void ListBooksJob(LibraryReply& out) {
    if (!SdCardManager::GetInstance().IsMounted()) {
        return;
    }
    out.ok = ListLibrary(out.paths);
    if (out.paths.size() > kLibraryReplyMax) {
        out.paths.resize(kLibraryReplyMax);
    }
    for (const auto& p : out.paths) {
        out.progress_x10.push_back(BookSession::PeekReadingProgressX10(p.c_str()));  // 讀 .pos，須在工作執行緒
    }
}

static void OpenBookJob(const std::string& query, LibraryReply& out) {
    if (!SdCardManager::GetInstance().IsMounted()) {
        return;
    }
    std::vector<std::string> paths;
    out.ok = ListLibrary(paths);
    const std::string q = NormalizeTitle(query);
    if (!out.ok || q.empty()) {
        return;
    }
    std::string contains;
    for (const auto& p : paths) {
        const std::string t = NormalizeTitle(TitleFromPath(p.c_str()));
        if (t == q) {
            out.chosen = p;
            break;
        }
        if (contains.empty() && !t.empty() && (t.find(q) != std::string::npos || q.find(t) != std::string::npos)) {
            contains = p;  // 最近閱讀在前，包含比對取第一本
        }
    }
    if (out.chosen.empty()) {
        out.chosen = contains;
    }
    if (!out.chosen.empty()) {
        out.chosen_progress_x10 = BookSession::PeekReadingProgressX10(out.chosen.c_str());
        VoiceSelectBook(out.chosen);
        return;
    }
    std::vector<std::pair<int, std::string>> scored;
    for (const auto& p : paths) {
        const int score = SharedChars(q, NormalizeTitle(TitleFromPath(p.c_str())));
        if (score > 0) {
            scored.emplace_back(score, p);
        }
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < scored.size() && i < 3; ++i) {
        out.paths.push_back(scored[i].second);
    }
}

// MCP 回呼在語音工作執行緒（8KB 內部 RAM 棧）；開書比照正文開書 worker 用 16KB PSRAM 棧的 Image 執行緒，
// 語音執行緒同步等結果，逾時則丟棄結果（背景作業自行收尾）。
template <typename Result, typename Fn>
static bool RunReaderJob(Fn fn, Result& out) {
    struct Job {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        Result result;
    };
    auto job = std::make_shared<Job>();
    const bool scheduled = TaskExecutor::Schedule(
        [job, fn]() {
            Result result;
            try {
                fn(result);
            } catch (const std::bad_alloc&) {
                ESP_LOGE("McpReader", "reader job failed result=no_memory");
                result = {};
            }
            std::lock_guard<std::mutex> lock(job->mu);
            job->result = std::move(result);
            job->done = true;
            job->cv.notify_one();
        },
        TaskDomain::Image);
    if (!scheduled) {
        return false;
    }
    std::unique_lock<std::mutex> lock(job->mu);
    if (!job->cv.wait_for(lock, std::chrono::seconds(25), [&job] { return job->done; })) {
        ESP_LOGW("McpReader", "reader job timed out");
        return false;
    }
    out = std::move(job->result);
    return true;
}

static bool RunVoiceRead(const VoiceReadRequest& req, ReaderSnapshot& out) {
    return RunReaderJob<ReaderSnapshot>(
        [req](ReaderSnapshot& r) {
            ReadVoiceBook(req, r);
            if (!r.open && r.message.empty()) {
                r.message = LangLiteral_MCP_READER_OPEN_FAILED;  // bad_alloc 後的空結果
            }
        },
        out);
}

// ---- 書籤：對象是語音朗讀用的同一本書（s_voice.selected_path，未選則最近閱讀），沿用 Image 執行緒模式 ----
static constexpr size_t kBookmarkReplyMax = 10;
static constexpr size_t kBookmarkExcerptChars = 40;

struct BookmarkReply {
    bool ok = false;
    std::string message;               // 失敗時要念給使用者的說明
    std::string title;
    bool selected = false;             // 同 ReaderSnapshot::selected
    bool already = false;              // add：這頁原本就有書籤
    std::vector<std::string> excerpts; // add：新書籤摘要；list：新到舊前 N 筆摘要
    size_t total = 0;                  // list：書籤總數
};

static std::string Utf8Prefix(const std::string& s, size_t chars) {
    size_t i = 0;
    for (size_t n = 0; i < s.size() && n < chars; ++n) {
        const auto c = static_cast<unsigned char>(s[i]);
        i += c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    }
    std::string out = s.substr(0, std::min(i, s.size()));
    std::replace(out.begin(), out.end(), '\n', ' ');
    return out;
}

// 開語音朗讀那本書（只讀，不改 .pos）；選書規則與 ReadVoiceBook 相同。失敗回空並填 out.message。
static std::unique_ptr<BookSession> OpenVoiceBookForBookmark(BookmarkReply& out) {
    if (!SdCardManager::GetInstance().IsMounted()) {
        out.message = LangLiteral_MCP_READER_NO_BOOK;
        return nullptr;
    }
    std::string path;
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        path = VoiceSelectedPathLocked();
    }
    out.selected = !path.empty();
    if (path.empty()) {
        path = BookHomeSnapshotLoadLatestAbsPath();
    }
    if (path.empty()) {
        out.message = LangLiteral_MCP_READER_NO_BOOK;
        return nullptr;
    }
    if (BookSession::IsPathOpen(path)) {
        out.message = LangLiteral_MCP_READER_BUSY;
        return nullptr;
    }
    BookInfo info;
    info.path = path;
    info.title = TitleFromPath(path.c_str());
    info.format = DetectFormatByPath(path.c_str());
    auto session = std::make_unique<BookSession>();
    session->SetFont(ReaderMetricFont());
    session->SetViewport(DISPLAY_WIDTH - 64, DISPLAY_HEIGHT - 120);
    if (!session->Open(info)) {
        out.message = LangLiteral_MCP_READER_OPEN_FAILED;
        return nullptr;
    }
    ApplyVoiceCursor(*session, path, info.format == BookFormat::kTxt);  // 書籤加在語音念到的那頁
    out.title = session->Title();
    if (!session->BookmarkStore().Error().empty()) {
        out.message = session->BookmarkStore().Error();
        session->DiscardCloseProgress();
        session->Close();
        return nullptr;
    }
    return session;
}

static void CloseReadOnly(std::unique_ptr<BookSession>& session) {
    session->DiscardCloseProgress();
    session->Close();
}

// 存檔沿用閱讀設定頁的 BookBookmarkSubmit（Storage 執行緒＋SD 存取交易），此處等它完成。
static void AddBookmarkJob(BookmarkReply& out) {
    auto session = OpenVoiceBookForBookmark(out);
    if (!session) {
        return;
    }
    if (session->CurrentPageBookmarkId() != 0) {
        out.ok = true;
        out.already = true;
        CloseReadOnly(session);
        return;
    }
    BookBookmark entry;
    std::string error;
    if (!session->CaptureCurrentPageBookmark(entry, error)) {
        out.message = error;
        CloseReadOnly(session);
        return;
    }
    const std::string excerpt = Utf8Prefix(entry.excerpt, kBookmarkExcerptChars);
    auto request = BookBookmarkSubmit(session->BookmarkStore(), std::move(entry), {}, nullptr);
    CloseReadOnly(session);
    if (!request) {
        out.message = LangLiteral_MCP_READER_BOOKMARK_BUSY;
        return;
    }
    for (int i = 0; i < 200 && !request->completed.load(std::memory_order_acquire); ++i) {  // 最多約 10 秒
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!request->completed.load(std::memory_order_acquire)) {
        ESP_LOGW("McpReader", "bookmark save timed out");
        out.message = LangLiteral_MCP_READER_BOOKMARK_BUSY;
        return;
    }
    out.ok = request->ok;
    if (out.ok) {
        out.excerpts.push_back(excerpt);
    } else {
        out.message = request->error;
    }
}

static void ListBookmarksJob(BookmarkReply& out) {
    auto session = OpenVoiceBookForBookmark(out);
    if (!session) {
        return;
    }
    const auto& entries = session->BookmarkStore().Entries();  // 新到舊
    out.ok = true;
    out.total = entries.size();
    for (size_t i = 0; i < entries.size() && i < kBookmarkReplyMax; ++i) {
        out.excerpts.push_back(Utf8Prefix(entries[i].excerpt, kBookmarkExcerptChars));
    }
    CloseReadOnly(session);
}

static void AddBookmarkReplyFields(cJSON* json, const BookmarkReply& reply) {
    cJSON_AddBoolToObject(json, "ok", reply.ok);
    cJSON_AddStringToObject(json, "source", reply.selected ? "voice_selected" : "recent");
    if (!reply.title.empty()) {
        cJSON_AddStringToObject(json, "title", reply.title.c_str());
    }
    if (!reply.ok) {
        cJSON_AddStringToObject(json, "message", reply.message.c_str());
    }
}

// ---- 韌體更新：只查不裝。結果在 Network 執行緒回呼，這裡同步等；絕不呼叫 RequestFromUrl。 ----
static bool CheckFirmwareVersion(FirmwareCheckResult& out) {
    struct Wait {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        FirmwareCheckResult result;
    };
    auto wait = std::make_shared<Wait>();
    if (!FirmwareUpdate::GetInstance().RequestVersionCheck({}, [wait](FirmwareCheckResult result) {
            std::lock_guard<std::mutex> lock(wait->mu);
            wait->result = std::move(result);
            wait->done = true;
            wait->cv.notify_one();
        })) {
        return false;
    }
    std::unique_lock<std::mutex> lock(wait->mu);
    if (!wait->cv.wait_for(lock, std::chrono::seconds(20), [&wait] { return wait->done; })) {
        return false;
    }
    out = std::move(wait->result);
    out.url.clear();  // 下載地址不外流
    return true;
}

static cJSON* NewJsonObject() {
    cJSON* json = cJSON_CreateObject();
    if (json == nullptr) {
        throw std::bad_alloc();
    }
    return json;
}

static void AddProgress(cJSON* json, int x10) {
    if (x10 >= 0) {
        cJSON_AddNumberToObject(json, "progress_percent", x10 / 10.0);
    } else {
        cJSON_AddBoolToObject(json, "unread", true);
    }
}

void InitializeDeviceMcpTools(Board& board, const McpToolActions& actions,
                              std::function<void(const std::string&)> send) {
    // 語音選書在初始化（內部 RAM stack 的任務）就先從 NVS 載入。ReadVoiceBook 跑在 stack 位於 PSRAM 的
    // 工作執行緒，在那裡懶讀 NVS 會觸發 flash 操作的 stack 檢查 assert 重開機（2026-12-09 02:55 實機
    // backtrace：ReadVoiceBook → VoiceSelectedPathLocked → nvs_get_str → panic）。
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        VoiceSelectedPathLocked();
    }
    auto& server = McpServer::GetInstance();
    auto& vision = s_vision;
    server.Configure({std::move(send),
                      [](std::function<void()> task) { return TaskExecutor::Schedule(std::move(task)); },
                      [](const std::string& url, const std::string& token) { s_vision.Configure(url, token); }});
    server.AddTool("self.get_device_status",
                   LangLiteral_MCP_TOOL_GET_DEVICE_STATUS,
                   PropertyList(), [&board](const PropertyList&) -> ReturnValue {
                       std::string status = board.GetDeviceStatusJson();
                       if (status.empty()) {
                           throw std::bad_alloc();
                       }
                       return status;
                   });

    server.AddTool("self.audio_speaker.set_volume",
                   LangLiteral_MCP_TOOL_SET_SPEAKER_VOLUME,
                   PropertyList({Property("volume", kPropertyTypeInteger, 0, 100)}),
                   [&board](const PropertyList& properties) -> ReturnValue {
                       auto* codec = board.GetAudioCodec();
                       if (codec == nullptr) {
                           return false;
                       }
                       codec->SetOutputVolume(properties["volume"].value<int>());
                       return true;
                   });

    if (auto* backlight = board.GetBacklight()) {
        server.AddTool("self.screen.set_brightness", LangLiteral_MCP_TOOL_SET_SCREEN_BRIGHTNESS,
                       PropertyList({Property("brightness", kPropertyTypeInteger, 0, 100)}),
                       [backlight](const PropertyList& properties) -> ReturnValue {
                           backlight->SetBrightness(static_cast<uint8_t>(properties["brightness"].value<int>()), true);
                           return true;
                       });
    }

    if (auto* camera = board.GetCamera()) {
        server.AddTool("self.camera.take_photo",
                       LangLiteral_MCP_TOOL_TAKE_PHOTO,
                       PropertyList({Property("question", kPropertyTypeString)}),
                       [camera, &vision](const PropertyList& properties) -> ReturnValue {
                           return vision.TakePhoto(*camera, properties["question"].value<std::string>());
                       });
    }

    server.AddTool("self.reader.status", LangLiteral_MCP_TOOL_READER_STATUS, PropertyList(),
                   [](const PropertyList&) -> ReturnValue {
                       ReaderSnapshot snap;
                       if (!RunVoiceRead(VoiceReadRequest{}, snap)) {
                           throw std::runtime_error("reader busy");
                       }
                       cJSON* json = NewJsonObject();
                       cJSON_AddBoolToObject(json, "has_book", snap.open);
                       // voice_selected：open_book 選的書；recent：還沒選過書，用最近閱讀的書
                       cJSON_AddStringToObject(json, "source", snap.selected ? "voice_selected" : "recent");
                       if (snap.open) {
                           cJSON_AddStringToObject(json, "title", snap.title.c_str());
                           cJSON_AddStringToObject(json, "chapter", snap.chapter.c_str());
                           cJSON_AddNumberToObject(json, "progress_percent", snap.progress_x10 / 10.0);
                           cJSON_AddBoolToObject(json, "at_end", snap.at_end);
                       } else {
                           cJSON_AddStringToObject(json, "message", snap.message.c_str());
                       }
                       return json;
                   });

    // 回傳 JSON，由 xiaozhi-server patch 直接交 TTS（不經 LLM 改寫）：text（要念的字）、chapter_end、book_end；
    // mode=chapter 時伺服器據此自動翻頁連續念。續聽欄位：anchor（頁首源位置）、book_title／toc_n（書 id 原料，
    // toc=true 才附全部章名 toc）、chapter_index。direction=resume 由伺服器改寫成 stay＋seek（舊伺服器直接當 stay）。
    server.AddTool("self.reader.read_page", LangLiteral_MCP_TOOL_READER_READ_PAGE,
                   PropertyList({Property("direction", kPropertyTypeString, std::string("stay")),
                                 Property("mode", kPropertyTypeString, std::string("page")),
                                 Property("chapter", kPropertyTypeInteger, 0, -1, 100000),
                                 Property("seek", kPropertyTypeString, std::string("")),
                                 Property("toc", kPropertyTypeBoolean, false)}),
                   [](const PropertyList& properties) -> ReturnValue {
                       const std::string d = properties["direction"].value<std::string>();
                       const std::string mode = properties["mode"].value<std::string>();
                       if (mode != "page" && mode != "chapter") {
                           throw std::invalid_argument("mode must be page or chapter");
                       }
                       VoiceReadRequest req;
                       req.want_text = true;
                       req.seek = properties["seek"].value<std::string>();
                       req.chapter = properties["chapter"].value<int>();
                       req.want_toc = properties["toc"].value<bool>();
                       if (d == "next") {
                           req.dir = ReaderDirection::kNext;
                       } else if (d == "prev") {
                           req.dir = ReaderDirection::kPrev;
                       } else if (d == "chapter_start") {
                           req.chapter = -1;
                       } else if (d != "stay" && d != "resume") {
                           throw std::invalid_argument("direction must be stay, resume, next, prev or chapter_start");
                       }
                       ReaderSnapshot snap;
                       if (!RunVoiceRead(req, snap)) {
                           throw std::runtime_error("reader busy");
                       }
                       cJSON* json = NewJsonObject();
                       cJSON_AddStringToObject(json, "mode", mode.c_str());
                       if (!snap.open) {
                           // 開書失敗、已在書尾／書首或找不到章：只念說明，連續朗讀到此為止
                           cJSON_AddStringToObject(json, "text", snap.message.c_str());
                           cJSON_AddBoolToObject(json, "chapter_end", true);
                           cJSON_AddBoolToObject(json, "book_end", true);
                           return json;
                       }
                       cJSON_AddStringToObject(json, "anchor", snap.anchor.c_str());
                       cJSON_AddStringToObject(json, "book_title", snap.book_title.c_str());
                       cJSON_AddNumberToObject(json, "toc_n", snap.toc_n);
                       cJSON_AddNumberToObject(json, "chapter_index", snap.toc_index);
                       if (req.want_toc) {
                           cJSON* arr = cJSON_AddArrayToObject(json, "toc");
                           for (size_t i = 0; arr != nullptr && i < snap.toc.size(); ++i) {
                               cJSON_AddItemToArray(arr, cJSON_CreateString(snap.toc[i].c_str()));
                           }
                       }
                       std::string text;
                       if (mode == "chapter" && snap.chapter_changed) {
                           // 已翻進下一章：不念，進度停在新章第一頁，下次「繼續念」從這章開始
                           cJSON_AddStringToObject(json, "text", "");
                           cJSON_AddBoolToObject(json, "chapter_end", true);
                           cJSON_AddBoolToObject(json, "book_end", false);
                           cJSON_AddStringToObject(json, "chapter", snap.chapter.c_str());
                           return json;
                       }
                       text = snap.image_only ? std::string(LangLiteral_MCP_READER_IMAGE_PAGE) : snap.text;
                       if (text.empty()) {
                           text = LangLiteral_MCP_READER_IMAGE_PAGE;
                       }
                       if (snap.at_end) {
                           text += "\n";
                           text += LangLiteral_MCP_READER_BOOK_END;
                       }
                       cJSON_AddStringToObject(json, "text", text.c_str());
                       cJSON_AddStringToObject(json, "chapter", snap.chapter.c_str());
                       cJSON_AddBoolToObject(json, "chapter_end", snap.at_end);
                       cJSON_AddBoolToObject(json, "book_end", snap.at_end);
                       return json;
                   });

    server.AddTool("self.reader.list_books", LangLiteral_MCP_TOOL_READER_LIST_BOOKS, PropertyList(),
                   [](const PropertyList&) -> ReturnValue {
                       LibraryReply reply;
                       if (!RunReaderJob<LibraryReply>([](LibraryReply& r) { ListBooksJob(r); }, reply)) {
                           throw std::runtime_error("reader busy");
                       }
                       cJSON* json = NewJsonObject();
                       cJSON_AddBoolToObject(json, "ok", reply.ok);
                       cJSON* arr = cJSON_AddArrayToObject(json, "books");
                       for (size_t i = 0; arr != nullptr && i < reply.paths.size(); ++i) {
                           cJSON* item = cJSON_CreateObject();
                           if (item == nullptr) {
                               continue;
                           }
                           cJSON_AddStringToObject(item, "title", TitleFromPath(reply.paths[i].c_str()).c_str());
                           AddProgress(item, reply.progress_x10[i]);
                           cJSON_AddItemToArray(arr, item);
                       }
                       cJSON_AddNumberToObject(json, "max", static_cast<double>(kLibraryReplyMax));
                       return json;
                   });

    server.AddTool("self.reader.open_book", LangLiteral_MCP_TOOL_READER_OPEN_BOOK,
                   PropertyList({Property("title", kPropertyTypeString)}),
                   [](const PropertyList& properties) -> ReturnValue {
                       const std::string title = properties["title"].value<std::string>();
                       LibraryReply reply;
                       if (!RunReaderJob<LibraryReply>([title](LibraryReply& r) { OpenBookJob(title, r); }, reply)) {
                           throw std::runtime_error("reader busy");
                       }
                       cJSON* json = NewJsonObject();
                       cJSON_AddBoolToObject(json, "ok", reply.ok);
                       cJSON_AddBoolToObject(json, "found", !reply.chosen.empty());
                       cJSON_AddStringToObject(json, "query", title.c_str());
                       if (!reply.chosen.empty()) {
                           cJSON_AddStringToObject(json, "title", TitleFromPath(reply.chosen.c_str()).c_str());
                           AddProgress(json, reply.chosen_progress_x10);
                       } else {
                           cJSON* arr = cJSON_AddArrayToObject(json, "candidates");
                           for (const auto& p : reply.paths) {
                               cJSON_AddItemToArray(arr, cJSON_CreateString(TitleFromPath(p.c_str()).c_str()));
                           }
                       }
                       return json;
                   });

    // server 書庫朗讀串流（契約 v2）。server 看工具清單有 self.book.stream 才走串流；描述未進語系表（給 server 用）
    // server 等這輪回覆念完才呼叫；百問頁開著會一直佔音訊，所以收到後裝置一回待命就離開百問頁（release_voice）：
    // show=false 回首頁（背景播放），show=true 開閱讀畫面跟讀
    server.AddTool("self.book.stream",
                   "Play a server library reading stream (MP3 over HTTP) in the background; stops any current stream "
                   "first. Returns immediately; connecting is asynchronous.\n播放 server 書庫朗讀串流（背景播放）。",
                   PropertyList({Property("url", kPropertyTypeString), Property("title", kPropertyTypeString, std::string("")),
                                 Property("chapter", kPropertyTypeString, std::string("")),
                                 Property("show", kPropertyTypeBoolean, false)}),
                   [release = actions.release_voice](const PropertyList& properties) -> ReturnValue {
                       const std::string url = properties["url"].value<std::string>();
                       cJSON* json = NewJsonObject();
                       if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
                           cJSON_AddBoolToObject(json, "ok", false);
                           cJSON_AddStringToObject(json, "error", "url must be http(s)");
                           return json;
                       }
                       Audiobook::OpenStream(url, properties["title"].value<std::string>(),
                                             properties["chapter"].value<std::string>());
                       // show=true：server 已用 open_book 選好裝置上的同一本書，開它的閱讀畫面邊看邊聽（跟讀翻頁）
                       std::string reader_path;
                       if (properties["show"].value<bool>()) {
                           std::lock_guard<std::mutex> lock(s_voice.mu);
                           reader_path = VoiceSelectedPathLocked();
                       }
                       if (release) {
                           release(reader_path);
                       }
                       cJSON_AddBoolToObject(json, "ok", true);
                       cJSON_AddBoolToObject(json, "show", !reader_path.empty());
                       return json;
                   });

    server.AddTool("self.book.stop", "Stop the library reading stream and report progress to the server.\n停止書庫朗讀串流。",
                   PropertyList(), [](const PropertyList&) -> ReturnValue {
                       uint64_t played = 0;
                       const bool was = Audiobook::StopStream(800, played);  // 契約：1 秒內回
                       cJSON* json = NewJsonObject();
                       cJSON_AddBoolToObject(json, "ok", was);
                       if (was) {
                           cJSON_AddNumberToObject(json, "played_bytes", static_cast<double>(played));
                       } else {
                           cJSON_AddStringToObject(json, "error", "not streaming");
                       }
                       return json;
                   });

    server.AddTool("self.book.status", "Library reading stream status.\n書庫朗讀串流狀態。", PropertyList(),
                   [](const PropertyList&) -> ReturnValue {
                       const auto st = Audiobook::GetStatus();
                       cJSON* json = NewJsonObject();
                       cJSON_AddBoolToObject(json, "playing", st.streaming && st.playing);
                       cJSON_AddStringToObject(json, "title", st.stream ? st.title.c_str() : "");
                       cJSON_AddStringToObject(json, "chapter", st.stream ? st.track_name.c_str() : "");
                       cJSON_AddNumberToObject(json, "played_bytes", static_cast<double>(st.stream ? st.played_bytes : 0));
                       // P3：server 連不上時改播過 SD 有聲書，播到哪裡由 server 在「繼續念」前取回（ratio 0～1）
                       audiobook::StreamMark mark;
                       if (Audiobook::PendingOffline(mark)) {
                           cJSON* off = cJSON_AddObjectToObject(json, "offline");
                           cJSON_AddStringToObject(off, "title", mark.title.c_str());
                           cJSON_AddNumberToObject(off, "number", mark.number);
                           cJSON_AddNumberToObject(off, "ratio", double(mark.ratio) / audiobook::kRatioOne);
                       }
                       return json;
                   });

    // 前光：本板無背光，self.screen.set_brightness 不會註冊，亮度由這支控制。
    if (Frontlight::GetInstance().initialized()) {
        server.AddTool(
            "self.frontlight.set", LangLiteral_MCP_TOOL_FRONTLIGHT_SET,
            PropertyList({Property("brightness", kPropertyTypeInteger, -1, -1, 100),
                          Property("warmth", kPropertyTypeInteger, -1, -1, 100),
                          Property("enabled", kPropertyTypeString, std::string("keep"))}),
            [](const PropertyList& properties) -> ReturnValue {
                const std::string enabled = properties["enabled"].value<std::string>();
                if (enabled != "keep" && enabled != "on" && enabled != "off") {
                    throw std::invalid_argument("enabled must be on, off or keep");
                }
                auto& light = Frontlight::GetInstance();
                const int warmth = properties["warmth"].value<int>();
                int brightness = properties["brightness"].value<int>();
                bool limited = false;
                if (warmth >= 0) {
                    light.SetWarmth(static_cast<uint8_t>(warmth));
                }
                if (brightness >= 0) {
                    // 夜間防刺眼：調亮一次最多 +30，調暗不限
                    constexpr int kMaxRaise = 30;
                    const int current = light.cct() == FrontlightCct::kOff ? 0 : light.target_brightness();
                    if (brightness > current + kMaxRaise) {
                        brightness = current + kMaxRaise;
                        limited = true;
                    }
                    light.SetBrightness(static_cast<uint8_t>(brightness));
                    if (brightness > 0 && light.cct() == FrontlightCct::kOff && enabled != "off") {
                        light.SetWarmth(light.warmth());  // 同設定頁：關燈時拉亮度即開燈
                    }
                }
                if (enabled == "on") {
                    light.SetEnabled(true);
                } else if (enabled == "off") {
                    light.SetEnabled(false);
                }
                light.SavePreferences();
                cJSON* json = NewJsonObject();
                cJSON_AddBoolToObject(json, "enabled", light.cct() != FrontlightCct::kOff);
                cJSON_AddNumberToObject(json, "brightness", light.target_brightness());
                cJSON_AddNumberToObject(json, "warmth", light.warmth());
                cJSON_AddBoolToObject(json, "limited", limited);  // true：調亮幅度被限制在 +30
                return json;
            });
    }

    // 切畫面延後到這輪回覆念完才執行（見 application.cc McpRequestOpenUi）；切離百問會結束對話。
    if (actions.open_ui) {
        server.AddTool("self.ui.open", LangLiteral_MCP_TOOL_UI_OPEN,
                       PropertyList({Property("target", kPropertyTypeString)}),
                       [open = actions.open_ui](const PropertyList& properties) -> ReturnValue {
                           const std::string target = properties["target"].value<std::string>();
                           if (target != "home" && target != "bookshelf" && target != "todo" &&
                               target != "settings" && target != "assistant") {
                               throw std::invalid_argument("target must be home, bookshelf, todo, settings or assistant");
                           }
                           cJSON* json = NewJsonObject();
                           cJSON_AddBoolToObject(json, "accepted", open(target));
                           cJSON_AddStringToObject(json, "target", target.c_str());
                           cJSON_AddBoolToObject(json, "ends_conversation", target != "assistant");
                           return json;
                       });
    }

    server.AddTool("self.update.check", LangLiteral_MCP_TOOL_UPDATE_CHECK, PropertyList(),
                   [](const PropertyList&) -> ReturnValue {
                       FirmwareCheckResult result;
                       if (!CheckFirmwareVersion(result)) {
                           throw std::runtime_error("update check busy");
                       }
                       cJSON* json = NewJsonObject();
                       const char* status = result.status == FirmwareCheckStatus::Available ? "available"
                                            : result.status == FirmwareCheckStatus::Current ? "up_to_date"
                                            : result.status == FirmwareCheckStatus::Deferred ? "deferred"
                                                                                             : "failed";
                       cJSON_AddStringToObject(json, "status", status);
                       cJSON_AddStringToObject(json, "current_version", result.current.c_str());
                       if (result.status == FirmwareCheckStatus::Available) {
                           cJSON_AddStringToObject(json, "new_version", result.version.c_str());
                       }
                       return json;
                   });

    server.AddTool("self.reader.add_bookmark", LangLiteral_MCP_TOOL_READER_ADD_BOOKMARK, PropertyList(),
                   [](const PropertyList&) -> ReturnValue {
                       BookmarkReply reply;
                       if (!RunReaderJob<BookmarkReply>([](BookmarkReply& r) { AddBookmarkJob(r); }, reply)) {
                           throw std::runtime_error("reader busy");
                       }
                       cJSON* json = NewJsonObject();
                       AddBookmarkReplyFields(json, reply);
                       if (reply.ok) {
                           cJSON_AddBoolToObject(json, "already_bookmarked", reply.already);
                           if (!reply.excerpts.empty()) {
                               cJSON_AddStringToObject(json, "excerpt", reply.excerpts.front().c_str());
                           }
                       }
                       return json;
                   });

    server.AddTool("self.reader.list_bookmarks", LangLiteral_MCP_TOOL_READER_LIST_BOOKMARKS, PropertyList(),
                   [](const PropertyList&) -> ReturnValue {
                       BookmarkReply reply;
                       if (!RunReaderJob<BookmarkReply>([](BookmarkReply& r) { ListBookmarksJob(r); }, reply)) {
                           throw std::runtime_error("reader busy");
                       }
                       cJSON* json = NewJsonObject();
                       AddBookmarkReplyFields(json, reply);
                       if (reply.ok) {
                           cJSON_AddNumberToObject(json, "total", static_cast<double>(reply.total));
                           cJSON* arr = cJSON_AddArrayToObject(json, "bookmarks");
                           for (const auto& e : reply.excerpts) {
                               cJSON_AddItemToArray(arr, cJSON_CreateString(e.c_str()));
                           }
                       }
                       return json;
                   });

    server.AddUserOnlyTool("self.get_system_info", LangLiteral_MCP_TOOL_GET_SYSTEM_INFORMATION, PropertyList(),
                           [&board](const PropertyList&) -> ReturnValue {
                               std::string info = board.GetSystemInfoJson();
                               if (info.empty()) {
                                   throw std::bad_alloc();
                               }
                               return info;
                           });

    if (actions.reboot) {
        server.AddUserOnlyTool("self.reboot", LangLiteral_MCP_TOOL_REBOOT_THE_SYSTEM, PropertyList(),
                               [request = actions.reboot](const PropertyList&) -> ReturnValue { return request(); });
    }

    if (actions.upgrade) {
        server.AddUserOnlyTool("self.upgrade_firmware",
                               LangLiteral_MCP_TOOL_DOWNLOAD_AND_INSTALL_FIRMWARE_THEN_REBOOT,
                               PropertyList({Property("url", kPropertyTypeString)}),
                               [request = actions.upgrade](const PropertyList& properties) -> ReturnValue {
                                   return request(properties["url"].value<std::string>());
                               });
    }
}
