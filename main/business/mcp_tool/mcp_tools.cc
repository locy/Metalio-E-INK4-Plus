#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <utility>
#include <stdexcept>
#include <cJSON.h>
#include <esp_log.h>
#include "mcp_tools.h"
#include "sysmgmt/tasks/task_executor.h"
#include "infra/protocols/mcp/mcp_server.h"
#include "boards/common/board/board.h"
#include "boards/common/audio/audio_codec.h"
#include "boards/common/camera/camera.h"
#include "boards/common/display/backlight.h"
#include "business/conversation/vision/camera_vision.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "business/reader/book_home_snapshot.h"
#include "business/reader/book_library.h"
#include "business/reader/book_session.h"
#include "lang_literals.h"

static CameraVision s_vision;

// ---- 語音朗讀：最近閱讀的書 ----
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

struct ReaderSnapshot {
    bool open = false;      // 是否成功開書
    std::string message;    // 無法朗讀時要念給使用者的說明
    std::string title;
    std::string chapter;
    int progress_x10 = -1;
    std::string text;       // 目前頁純文字
    bool image_only = false;
    bool advanced = false;  // 已翻到下一頁並送出進度
    bool at_end = false;    // 已無下一頁
};

// 在背景工作執行緒執行：開書、取頁文字、視需要翻頁存檔，結束即關閉會話。
static void ReadLatestBook(bool advance, bool want_text, ReaderSnapshot& out) {
    if (!SdCardManager::GetInstance().IsMounted()) {
        out.message = LangLiteral_MCP_READER_NO_BOOK;
        return;
    }
    const std::string path = BookHomeSnapshotLoadLatestAbsPath();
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
    out.open = true;
    out.title = session->Title();
    out.chapter = session->CurrentTocTitle();
    out.progress_x10 = session->ReadingProgressX10();
    if (want_text) {
        if (const Page* page = session->CurrentPageData()) {
            bool has_image = false;
            for (const auto& item : page->items) {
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
    }
    out.at_end = !session->HasNextPage();
    if (advance && !out.at_end && session->NextPage()) {
        out.advanced = session->PrepareClose();  // 送出新錨點；關閉時不再重複寫入
    } else {
        session->DiscardCloseProgress();  // 只讀不翻頁：不改動 .pos
    }
    session->Close();
}

// MCP 回呼在語音工作執行緒（8KB 內部 RAM 棧）；開書比照正文開書 worker 用 16KB PSRAM 棧的 Image 執行緒，
// 語音執行緒同步等結果，逾時則丟棄結果（背景作業自行收尾）。
static bool RunReaderJob(bool advance, bool want_text, ReaderSnapshot& out) {
    struct Job {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        ReaderSnapshot result;
    };
    auto job = std::make_shared<Job>();
    const bool scheduled = TaskExecutor::Schedule(
        [job, advance, want_text]() {
            ReaderSnapshot result;
            try {
                ReadLatestBook(advance, want_text, result);
            } catch (const std::bad_alloc&) {
                ESP_LOGE("McpReader", "read failed result=no_memory");
                result = {};
                result.message = LangLiteral_MCP_READER_OPEN_FAILED;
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
        ESP_LOGW("McpReader", "read timed out");
        return false;
    }
    out = std::move(job->result);
    return true;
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
                       if (!RunReaderJob(false, false, snap)) {
                           throw std::runtime_error("reader busy");
                       }
                       cJSON* json = cJSON_CreateObject();
                       if (json == nullptr) {
                           throw std::bad_alloc();
                       }
                       cJSON_AddBoolToObject(json, "has_book", snap.open);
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
                   PropertyList({Property("advance", kPropertyTypeBoolean, false)}),
                   [](const PropertyList& properties) -> ReturnValue {
                       ReaderSnapshot snap;
                       if (!RunReaderJob(properties["advance"].value<bool>(), true, snap)) {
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
