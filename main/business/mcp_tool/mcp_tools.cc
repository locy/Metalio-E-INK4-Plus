#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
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
#include "sysmgmt/tasks/task_executor.h"
#include "infra/protocols/mcp/mcp_server.h"
#include "boards/common/board/board.h"
#include "boards/common/audio/audio_codec.h"
#include "boards/common/camera/camera.h"
#include "boards/common/display/backlight.h"
#include "business/conversation/vision/camera_vision.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "boards/common/storage/sd_directory_page.h"
#include "business/reader/book_home_snapshot.h"
#include "business/reader/book_library.h"
#include "business/reader/book_session.h"
#include "lang_literals.h"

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

// 語音選書狀態：process-scoped，重啟即清空。
// ponytail: 刻意不存 NVS、不跨開機；沒選過書就 fallback 到最近閱讀的書。
struct VoiceReaderState {
    std::mutex mu;
    std::string selected_path;          // open_book 選中的書；空表示沒選過
    std::string history_path;           // 下列錨點所屬的書
    std::vector<ReaderAnchor> history;  // 語音「下一頁」之前的錨點，供「上一頁」回退
    std::string saved_key;              // 語音最後存檔那頁的頁首位置；開書時不符代表正文改過進度，history 作廢
};
static VoiceReaderState s_voice;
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
static void ReadVoiceBook(ReaderDirection dir, bool want_text, ReaderSnapshot& out) {
    if (!SdCardManager::GetInstance().IsMounted()) {
        out.message = LangLiteral_MCP_READER_NO_BOOK;
        return;
    }
    std::string path;
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        path = s_voice.selected_path;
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

    // 取回這本書的語音回退錨點；正文期間改過進度就作廢，避免跳回過時位置。
    std::vector<ReaderAnchor> history;
    {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        const std::string key = PageKey(*session, info.format == BookFormat::kTxt);
        if (s_voice.history_path != path || key.empty() || key != s_voice.saved_key) {
            s_voice.history.clear();
            s_voice.history_path = path;
        }
        history = s_voice.history;
    }

    bool moved = false;
    if (dir == ReaderDirection::kNext) {
        const ReaderAnchor before = session->CaptureLayoutAnchor();
        if (!session->HasNextPage() || !session->NextPage()) {
            session->DiscardCloseProgress();
            session->Close();
            out.message = LangLiteral_MCP_READER_BOOK_END;
            return;
        }
        moved = true;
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
    const std::string here = PageKey(*session, info.format == BookFormat::kTxt);
    bool saved = false;
    if (moved) {
        saved = session->PrepareClose();  // 送出新錨點；關閉時不再重複寫入
    } else {
        session->DiscardCloseProgress();  // 只讀不翻頁：不改動 .pos
    }
    session->Close();
    if (saved) {
        std::lock_guard<std::mutex> lock(s_voice.mu);
        if (s_voice.history_path == path) {
            s_voice.history = std::move(history);
            s_voice.saved_key = here;
        }
    }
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
        std::lock_guard<std::mutex> lock(s_voice.mu);
        s_voice.selected_path = out.chosen;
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

static bool RunVoiceRead(ReaderDirection dir, bool want_text, ReaderSnapshot& out) {
    return RunReaderJob<ReaderSnapshot>(
        [dir, want_text](ReaderSnapshot& r) {
            ReadVoiceBook(dir, want_text, r);
            if (!r.open && r.message.empty()) {
                r.message = LangLiteral_MCP_READER_OPEN_FAILED;  // bad_alloc 後的空結果
            }
        },
        out);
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
                       if (!RunVoiceRead(ReaderDirection::kStay, false, snap)) {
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

    // 回傳純文字，由 xiaozhi-server patch 直接交 TTS（Action.RESPONSE），不經 LLM 改寫。
    server.AddTool("self.reader.read_page", LangLiteral_MCP_TOOL_READER_READ_PAGE,
                   PropertyList({Property("direction", kPropertyTypeString, std::string("stay"))}),
                   [](const PropertyList& properties) -> ReturnValue {
                       const std::string d = properties["direction"].value<std::string>();
                       ReaderDirection dir = ReaderDirection::kStay;
                       if (d == "next") {
                           dir = ReaderDirection::kNext;
                       } else if (d == "prev") {
                           dir = ReaderDirection::kPrev;
                       } else if (d != "stay") {
                           throw std::invalid_argument("direction must be next, prev or stay");
                       }
                       ReaderSnapshot snap;
                       if (!RunVoiceRead(dir, true, snap)) {
                           throw std::runtime_error("reader busy");
                       }
                       if (!snap.open) {
                           return snap.message;
                       }
                       std::string text = snap.image_only ? std::string(LangLiteral_MCP_READER_IMAGE_PAGE) : snap.text;
                       if (text.empty()) {
                           text = LangLiteral_MCP_READER_IMAGE_PAGE;
                       }
                       if (snap.at_end) {
                           text += "\n";
                           text += LangLiteral_MCP_READER_BOOK_END;
                       }
                       return text;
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
