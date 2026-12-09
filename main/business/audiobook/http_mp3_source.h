#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "audiobook_core.h"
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
    /** @brief server 回應標頭（P3）：X-Chapter-Number、X-Start-Ratio（萬分比）、X-Chapter-Chars；沒有就是 0 */
    int number() const { return number_; }
    uint32_t start_ratio() const { return start_ratio_; }
    uint32_t chars() const { return chars_; }

private:
    static int Pull(void* ctx, uint8_t* dst, size_t len);
    static int OnEvent(void* evt);
    int number_ = 0;
    uint32_t start_ratio_ = 0, chars_ = 0;
    void* client_ = nullptr;  // esp_http_client_handle_t
    std::unique_ptr<Mp3Stream> stream_;
    int64_t last_data_us_ = 0;
};

/**
 * @brief POST {sid}/stop，逾時 1.5 秒（待機前也會呼叫，不能拖住待機）；送不出去只記 log（契約：斷線時送不出去就算了）
 * @return server 回 200 時填 mark 的 number／ratio／sentence（P3）並回 true
 */
bool PostStreamStop(const std::string& stream_url, uint64_t played_bytes, const char* reason, StreamMark& mark);

/**
 * @brief 契約 v2：POST {sid}/resume，用用過的 sid 換一條從 server 進度開始的新串流
 * @return 成功時填 url／title／chapter；失敗時 error 為給使用者看的原因，offline＝根本連不上 server
 */
bool RequestStreamResume(const std::string& stream_url, std::string& url, std::string& title, std::string& chapter,
                         std::string& error, bool& offline);

/**
 * @brief 閱讀畫面跟讀：POST {sid}/position 問 server「已播 played_bytes 時正在念哪一章、章內字元比例」。
 * 逾時 1.5 秒；在背景任務呼叫（會阻塞）。成功填 chapter_index（目錄序號，0 起）與 ratio（萬分比）
 */
bool RequestStreamPosition(const std::string& stream_url, uint64_t played_bytes, int& chapter_index, uint32_t& ratio);

}  // namespace audiobook
