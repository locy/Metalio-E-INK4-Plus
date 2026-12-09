#include "http_mp3_source.h"

#include <algorithm>
#include <cJSON.h>
#include <cstdio>
#include <cstdlib>
#include <strings.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>

namespace audiobook {
namespace {

constexpr const char* TAG = "BookStream";
constexpr int kConnectTimeoutMs = 5000;
constexpr int kReadTimeoutMs = 1000;    // 每次讀最多卡這麼久，好讓播放任務回去處理暫停／換書
constexpr int64_t kStallUs = 30LL * 1000 * 1000;  // server 30 秒都沒送資料：視為中斷
constexpr int kStopTimeoutMs = 1500;              // 待機／關機前也送 stop：送不出去不能拖住待機

esp_http_client_handle_t Handle(void* p) { return static_cast<esp_http_client_handle_t>(p); }

// 契約：GET .../stream/{sid}.mp3 → POST .../stream/{sid}/<action>；網址不對回空字串
std::string SidUrl(const std::string& stream_url, const char* action) {
    constexpr const char kExt[] = ".mp3";
    if (stream_url.size() <= 4 || stream_url.compare(stream_url.size() - 4, 4, kExt) != 0) return {};
    return stream_url.substr(0, stream_url.size() - 4) + "/" + action;
}

// POST JSON 並讀回應 body（最多 2 KB）；回 HTTP 狀態碼，連不上回 0
int PostJson(const std::string& url, const std::string& body, int timeout_ms, std::string& resp) {
    resp.clear();
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = timeout_ms;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return 0;
    esp_http_client_set_header(c, "Content-Type", "application/json");
    int status = 0;
    if (esp_http_client_open(c, static_cast<int>(body.size())) == ESP_OK &&
        (body.empty() || esp_http_client_write(c, body.data(), static_cast<int>(body.size())) == int(body.size())) &&
        esp_http_client_fetch_headers(c) >= 0) {
        status = esp_http_client_get_status_code(c);
        char buf[256];
        int n = 0;
        while (resp.size() < 2048 && (n = esp_http_client_read(c, buf, sizeof(buf))) > 0) resp.append(buf, n);
    }
    esp_http_client_cleanup(c);
    return status;
}

}  // namespace

int HttpMp3Source::OnEvent(void* p) {
    auto* evt = static_cast<esp_http_client_event_t*>(p);
    auto* self = static_cast<HttpMp3Source*>(evt->user_data);
    if (evt->event_id != HTTP_EVENT_ON_HEADER || !self || !evt->header_key || !evt->header_value) return ESP_OK;
    const unsigned long v = std::strtoul(evt->header_value, nullptr, 10);
    if (strcasecmp(evt->header_key, "X-Chapter-Number") == 0) self->number_ = static_cast<int>(v);
    if (strcasecmp(evt->header_key, "X-Start-Ratio") == 0) self->start_ratio_ = std::min<uint32_t>(kRatioOne, v);
    if (strcasecmp(evt->header_key, "X-Chapter-Chars") == 0) self->chars_ = static_cast<uint32_t>(v);
    return ESP_OK;
}

HttpMp3Source::~HttpMp3Source() {
    if (client_) {
        esp_http_client_close(Handle(client_));
        esp_http_client_cleanup(Handle(client_));
    }
}

bool HttpMp3Source::Open(const std::string& url, std::string& error) {
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.timeout_ms = kConnectTimeoutMs;
    cfg.buffer_size = 2048;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = [](esp_http_client_event_t* evt) -> esp_err_t { return OnEvent(evt); };
    cfg.user_data = this;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        error = "串流網址無效";
        return false;
    }
    client_ = c;
    if (esp_http_client_open(c, 0) != ESP_OK || esp_http_client_fetch_headers(c) < 0) {
        error = "連不上書庫串流";
        return false;
    }
    const int status = esp_http_client_get_status_code(c);
    if (status != 200) {
        error = "書庫串流回應 " + std::to_string(status);
        return false;
    }
    esp_http_client_set_timeout_ms(c, kReadTimeoutMs);
    stream_ = MakeMp3Stream(Pull, this);
    last_data_us_ = esp_timer_get_time();
    ESP_LOGI(TAG, "operation=open result=ok chapter=%d start_ratio=%u chars=%u", number_, static_cast<unsigned>(start_ratio_),
             static_cast<unsigned>(chars_));
    return true;
}

int HttpMp3Source::Pull(void* ctx, uint8_t* dst, size_t len) {
    auto* self = static_cast<HttpMp3Source*>(ctx);
    esp_http_client_handle_t c = Handle(self->client_);
    const int r = esp_http_client_read(c, reinterpret_cast<char*>(dst), int(len));
    if (r > 0) {
        self->last_data_us_ = esp_timer_get_time();
        return r;
    }
    if (r == -ESP_ERR_HTTP_EAGAIN) return 0;
    if (r == 0 && esp_http_client_is_complete_data_received(c)) return kPullEnd;
    ESP_LOGW(TAG, "operation=read result=failed ret=%d", r);
    return kPullError;
}

int HttpMp3Source::Next(std::vector<int16_t>& pcm) {
    const int r = stream_->Next(pcm);
    if (r == Mp3Stream::kWait && esp_timer_get_time() - last_data_us_ > kStallUs) {
        ESP_LOGW(TAG, "operation=read result=stalled");
        return -1;
    }
    return r;
}

bool PostStreamStop(const std::string& stream_url, uint64_t played_bytes, const char* reason, StreamMark& mark) {
    const std::string url = SidUrl(stream_url, "stop");
    if (url.empty()) {
        ESP_LOGW(TAG, "operation=stop result=skipped reason=url");
        return false;
    }
    char body[96];
    const int n = std::snprintf(body, sizeof(body), "{\"played_bytes\":%llu,\"reason\":\"%s\"}",
                                static_cast<unsigned long long>(played_bytes), reason);
    std::string resp;
    const int status = PostJson(url, std::string(body, n), kStopTimeoutMs, resp);
    ESP_LOGI(TAG, "operation=stop reason=%s played_bytes=%llu status=%d", reason,
             static_cast<unsigned long long>(played_bytes), status);
    if (status != 200) return false;
    cJSON* root = cJSON_ParseWithLength(resp.data(), resp.size());
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const cJSON* number = cJSON_GetObjectItemCaseSensitive(data, "number");
    const cJSON* ratio = cJSON_GetObjectItemCaseSensitive(data, "ratio");
    const cJSON* sentence = cJSON_GetObjectItemCaseSensitive(data, "sentence");
    const cJSON* chapter = cJSON_GetObjectItemCaseSensitive(data, "chapter");
    const bool ok = cJSON_IsNumber(number) && cJSON_IsNumber(ratio);  // 舊版 server 沒有這兩欄：當成沒回
    if (ok) {
        mark.number = number->valueint;
        mark.ratio = static_cast<uint32_t>(std::clamp(ratio->valuedouble, 0.0, 1.0) * kRatioOne + 0.5);
        mark.sentence = cJSON_IsString(sentence) && sentence->valuestring ? sentence->valuestring : "";
        if (cJSON_IsString(chapter) && chapter->valuestring) mark.chapter = chapter->valuestring;
    }
    cJSON_Delete(root);
    return ok;
}

bool RequestStreamResume(const std::string& stream_url, std::string& url, std::string& title, std::string& chapter,
                         std::string& error, bool& offline) {
    const std::string target = SidUrl(stream_url, "resume");
    error = "無法續播，請用語音重新開始";
    offline = false;
    if (target.empty()) return false;
    std::string body;
    const int status = PostJson(target, "", kConnectTimeoutMs, body);
    ESP_LOGI(TAG, "operation=resume status=%d bytes=%u", status, static_cast<unsigned>(body.size()));
    if (status == 0) {
        error = "連不上書庫伺服器";
        offline = true;
        return false;
    }
    cJSON* root = cJSON_ParseWithLength(body.data(), body.size());
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const cJSON* u = cJSON_GetObjectItemCaseSensitive(data, "url");
    const bool ok = status == 200 && cJSON_IsString(u) && u->valuestring;
    if (ok) {
        url = u->valuestring;
        const cJSON* t = cJSON_GetObjectItemCaseSensitive(data, "title");
        const cJSON* ch = cJSON_GetObjectItemCaseSensitive(data, "chapter");
        title = cJSON_IsString(t) && t->valuestring ? t->valuestring : "";
        chapter = cJSON_IsString(ch) && ch->valuestring ? ch->valuestring : "";
    } else {
        // server 錯誤格式：{"success":false,"error":{"code","message"}}，message 已是中文
        const cJSON* m = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "error"), "message");
        if (cJSON_IsString(m) && m->valuestring) error = m->valuestring;
    }
    cJSON_Delete(root);
    return ok;
}

bool RequestStreamPosition(const std::string& stream_url, uint64_t played_bytes, int& chapter_index, uint32_t& ratio) {
    const std::string url = SidUrl(stream_url, "position");
    if (url.empty()) return false;
    char body[48];
    const int n = std::snprintf(body, sizeof(body), "{\"played_bytes\":%llu}", static_cast<unsigned long long>(played_bytes));
    std::string resp;
    if (PostJson(url, std::string(body, n), kStopTimeoutMs, resp) != 200) return false;
    cJSON* root = cJSON_ParseWithLength(resp.data(), resp.size());
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const cJSON* index = cJSON_GetObjectItemCaseSensitive(data, "chapter_index");
    const cJSON* r = cJSON_GetObjectItemCaseSensitive(data, "ratio");
    const bool ok = cJSON_IsNumber(index) && cJSON_IsNumber(r);
    if (ok) {
        chapter_index = index->valueint;
        ratio = static_cast<uint32_t>(std::clamp(r->valuedouble, 0.0, 1.0) * kRatioOne + 0.5);
    }
    cJSON_Delete(root);
    return ok;
}

}  // namespace audiobook
