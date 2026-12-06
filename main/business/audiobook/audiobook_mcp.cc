// 有聲書語音工具：self.audiobook.*
#include <cJSON.h>
#include "audiobook_service.h"
#include "infra/protocols/mcp/mcp_server.h"

namespace {

cJSON* StatusJson(bool ok) {
    const auto s = Audiobook::GetStatus();
    cJSON* json = cJSON_CreateObject();
    if (!json) throw std::bad_alloc();
    cJSON_AddBoolToObject(json, "ok", ok);
    cJSON_AddStringToObject(json, "state", s.state.c_str());
    cJSON_AddStringToObject(json, "book", s.book.c_str());
    cJSON_AddStringToObject(json, "chapter", s.track.c_str());
    cJSON_AddNumberToObject(json, "chapter_index", s.track_index + 1);
    cJSON_AddNumberToObject(json, "chapter_count", s.track_count);
    cJSON_AddNumberToObject(json, "position_s", s.position_s);
    cJSON_AddNumberToObject(json, "duration_s", s.duration_s);
    cJSON_AddNumberToObject(json, "speed", s.speed);
    if (!s.error.empty()) cJSON_AddStringToObject(json, "error", s.error.c_str());
    return json;
}

}  // namespace

void RegisterAudiobookMcpTools(std::function<bool(const std::string&)> open_ui) {
    auto& server = McpServer::GetInstance();
    // 對話中音訊通道被語音助理佔著，有聲書要等對話結束才出聲：播放成功就排「念完回首頁」
    const auto leave_assistant = [open_ui](bool ok) {
        if (ok && open_ui) open_ui("home");
        return StatusJson(ok);
    };

    server.AddTool("self.audiobook.list",
                   "列出 SD 卡上的有聲書（mp3）。List audiobooks on the SD card.",
                   PropertyList(), [](const PropertyList&) -> ReturnValue {
                       cJSON* json = cJSON_CreateObject();
                       if (!json) throw std::bad_alloc();
                       cJSON* arr = cJSON_AddArrayToObject(json, "books");
                       for (const auto& title : Audiobook::ListBooks()) {
                           cJSON_AddItemToArray(arr, cJSON_CreateString(title.c_str()));
                       }
                       return json;
                   });

    server.AddTool("self.audiobook.play",
                   "播放有聲書，從上次聽到的地方接著播。title 填書名（可只填部分）；留空則接續上一本。"
                   "回覆念完後裝置會自動回首頁、結束對話並開始出聲。Play an audiobook from its saved position; empty title resumes the last one.",
                   PropertyList({Property("title", kPropertyTypeString, std::string(""))}),
                   [leave_assistant](const PropertyList& p) -> ReturnValue {
                       std::string matched;
                       return leave_assistant(Audiobook::Play(p["title"].value<std::string>(), matched));
                   });

    server.AddTool("self.audiobook.pause", "暫停有聲書。Pause the audiobook.", PropertyList(),
                   [](const PropertyList&) -> ReturnValue { return StatusJson(Audiobook::Pause(true)); });

    server.AddTool("self.audiobook.resume", "繼續播放暫停中的有聲書。Resume the paused audiobook.", PropertyList(),
                   [leave_assistant](const PropertyList&) -> ReturnValue {
                       if (Audiobook::Pause(false)) return leave_assistant(true);
                       std::string matched;
                       return leave_assistant(Audiobook::Play("", matched));
                   });

    server.AddTool("self.audiobook.stop", "停止有聲書並記住進度。Stop the audiobook and save progress.", PropertyList(),
                   [](const PropertyList&) -> ReturnValue {
                       Audiobook::Stop();
                       return StatusJson(true);
                   });

    server.AddTool("self.audiobook.skip",
                   "章節內快轉或倒退，seconds 正數往後、負數往前（例如 -30 倒退 30 秒）。Skip within the chapter.",
                   PropertyList({Property("seconds", kPropertyTypeInteger, -3600, 3600)}),
                   [](const PropertyList& p) -> ReturnValue {
                       return StatusJson(Audiobook::Skip(p["seconds"].value<int>()));
                   });

    server.AddTool("self.audiobook.chapter",
                   "切換章節：delta=1 下一章、-1 上一章；或用 index 指定第幾章（從 1 起算，0 表示不指定）。",
                   PropertyList({Property("delta", kPropertyTypeInteger, 0, -100, 100),
                                 Property("index", kPropertyTypeInteger, 0, 0, 10000)}),
                   [](const PropertyList& p) -> ReturnValue {
                       const int index = p["index"].value<int>();
                       return StatusJson(Audiobook::Chapter(p["delta"].value<int>(), index > 0 ? index - 1 : -1));
                   });

    server.AddTool("self.audiobook.set_speed",
                   "設定播放速度，percent 75–200（100 為正常速度，不變調）。Set playback speed in percent.",
                   PropertyList({Property("percent", kPropertyTypeInteger, 100, 75, 200)}),
                   [](const PropertyList& p) -> ReturnValue {
                       return StatusJson(Audiobook::SetSpeed(p["percent"].value<int>() / 100.0f));
                   });

    server.AddTool("self.audiobook.status", "查詢有聲書播放狀態。Get audiobook playback status.", PropertyList(),
                   [](const PropertyList&) -> ReturnValue { return StatusJson(true); });
}
