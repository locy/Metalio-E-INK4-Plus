#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "pcm_source.h"

// server 書庫朗讀串流（契約 v2）：GET {sid}.mp3 邊收邊解，停止時 POST {sid}/stop 回報已播位元組，續播 POST {sid}/resume。
// 只能在播放工作任務（PSRAM 堆疊）呼叫：不碰 flash／NVS
namespace audiobook {

class HttpMp3Source {
public:
    ~HttpMp3Source();
    /** @brief 連線並確認回 200；失敗時 error 說明原因 */
    bool Open(const std::string& url, std::string& error);
    /** @brief 同 Mp3Stream::Next；超過 kStallMs 都沒資料視為中斷（-1） */
    int Next(std::vector<int16_t>& pcm);
    const Mp3Stream& Stream() const { return *stream_; }

private:
    static int Pull(void* ctx, uint8_t* dst, size_t len);
    void* client_ = nullptr;  // esp_http_client_handle_t
    std::unique_ptr<Mp3Stream> stream_;
    int64_t last_data_us_ = 0;
};

/** @brief POST {sid}/stop；送不出去只記 log（契約：斷線時送不出去就算了） */
void PostStreamStop(const std::string& stream_url, uint64_t played_bytes, const char* reason);

/**
 * @brief 契約 v2：POST {sid}/resume，用用過的 sid 換一條從 server 進度開始的新串流
 * @return 成功時填 url／title／chapter；失敗時 error 為給使用者看的原因
 */
bool RequestStreamResume(const std::string& stream_url, std::string& url, std::string& title, std::string& chapter,
                         std::string& error);

}  // namespace audiobook
