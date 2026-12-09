#include "http_mp3_source.h"

#include <cJSON.h>
#include <cstdio>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>

namespace audiobook {
namespace {

constexpr const char* TAG = "BookStream";
constexpr int kConnectTimeoutMs = 5000;
constexpr int kReadTimeoutMs = 1000;    // 每次讀最多卡這麼久，好讓播放任務回去處理暫停／換書
constexpr int64_t kStallUs = 30LL * 1000 * 1000;  // server 30 秒都沒送資料：視為中斷

esp_http_client_handle_t Handle(void* p) { return static_cast<esp_http_client_handle_t>(p); }

// 契約：GET .../stream/{sid}.mp3 → POST .../stream/{sid}/<action>；網址不對回空字串
std::string SidUrl(const std::string& stream_url, const char* action) {
    constexpr const char kExt[] = ".mp3";
    if (stream_url.size() <= 4 || stream_url.compare(stream_url.size() - 4, 4, kExt) != 0) return {};
    return stream_url.substr(0, stream_url.size() - 4) + "/" + action;
}

}  // namespace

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
    ESP_LOGI(TAG, "operation=open result=ok");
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

void PostStreamStop(const std::string& stream_url, uint64_t played_bytes, const char* reason) {
    const std::string url = SidUrl(stream_url, "stop");
    if (url.empty()) {
        ESP_LOGW(TAG, "operation=stop result=skipped reason=url");
        return;
    }
    char body[96];
    const int n = std::snprintf(body, sizeof(body), "{\"played_bytes\":%llu,\"reason\":\"%s\"}",
                                static_cast<unsigned long long>(played_bytes), reason);
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = 3000;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return;
    esp_http_client_set_header(c, "Content-Type", "application/json");
    esp_http_client_set_post_field(c, body, n);
    const esp_err_t err = esp_http_client_perform(c);
    const int status = err == ESP_OK ? esp_http_client_get_status_code(c) : 0;
    esp_http_client_cleanup(c);
    ESP_LOGI(TAG, "operation=stop reason=%s played_bytes=%llu status=%d", reason,
             static_cast<unsigned long long>(played_bytes), status);
}

bool RequestStreamResume(const std::string& stream_url, std::string& url, std::string& title, std::string& chapter,
                         std::string& error) {
    const std::string target = SidUrl(stream_url, "resume");
    error = "無法續播，請用語音重新開始";
    if (target.empty()) return false;
    esp_http_client_config_t cfg = {};
    cfg.url = target.c_str();
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = kConnectTimeoutMs;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return false;
    std::string body;
    int status = 0;
    if (esp_http_client_open(c, 0) == ESP_OK && esp_http_client_fetch_headers(c) >= 0) {
        status = esp_http_client_get_status_code(c);
        char buf[256];
        int n = 0;
        while (body.size() < 2048 && (n = esp_http_client_read(c, buf, sizeof(buf))) > 0) body.append(buf, n);
    }
    esp_http_client_cleanup(c);
    ESP_LOGI(TAG, "operation=resume status=%d bytes=%u", status, static_cast<unsigned>(body.size()));
    if (status == 0) {
        error = "連不上書庫伺服器";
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

}  // namespace audiobook
