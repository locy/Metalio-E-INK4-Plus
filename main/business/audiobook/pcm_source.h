#pragma once
#include <memory>
#include <string>
#include <vector>
#include "m4a_demux.h"  // ReadAt

// MP3／WAV 共用的 PCM 來源介面（M4A 因需 esp_aac_dec，仍由播放器直接處理）。
// 不依賴 ESP-IDF，可在主機上測試。
namespace audiobook {

class PcmSource {
public:
    virtual ~PcmSource() = default;
    /** @brief 解析檔頭；失敗時 Error() 說明原因 */
    virtual bool Open(ReadAt read, void* ctx, uint64_t size) = 0;
    /** @brief 解下一批交錯 PCM（pcm 先清空）；成功回 1，檔尾回 0，錯誤回 -1 */
    virtual int Next(std::vector<int16_t>& pcm) = 0;
    /** @brief 定位到 ms 附近，回傳實際位置毫秒 */
    virtual uint64_t SeekMs(uint64_t ms) = 0;
    virtual uint64_t PositionMs() const = 0;
    virtual uint64_t DurationMs() const = 0;
    virtual uint32_t SampleRate() const = 0;
    virtual uint8_t Channels() const = 0;
    virtual const char* Error() const = 0;
};

std::unique_ptr<PcmSource> MakeMp3Source();
std::unique_ptr<PcmSource> MakeWavSource();

// 只能往前讀的資料來源（HTTP 串流）。回傳讀到的位元組數（可少於 len）；
// 0 表示暫時沒有資料（逾時），kPullEnd 正常結束，kPullError 錯誤或連線中斷
constexpr int kPullEnd = -1;
constexpr int kPullError = -2;
using Pull = int (*)(void* ctx, uint8_t* dst, size_t len);

// 串流 MP3 解碼：不能 seek、不知道長度。PcmSource::Open 需要隨機讀取與檔案大小，串流給不出來，所以另立介面；
// 解出的 PCM 照樣接同一條重取樣與輸出管線
class Mp3Stream {
public:
    static constexpr int kWait = 2;  // Next：資料還沒到，先回去處理指令再來
    virtual ~Mp3Stream() = default;
    /** @brief 解下一幀（pcm 先清空）；1 成功，kWait 等資料，0 串流正常結束，-1 錯誤或中斷 */
    virtual int Next(std::vector<int16_t>& pcm) = 0;
    /** @brief 最近一次 Next 成功那一幀在串流中的結束位置（自 body 第一個位元組起算） */
    virtual uint64_t FrameEnd() const = 0;
    virtual uint64_t PositionMs() const = 0;  // 已解碼長度
    virtual uint32_t SampleRate() const = 0;  // 第一幀解出前為 0
    virtual uint8_t Channels() const = 0;
};

std::unique_ptr<Mp3Stream> MakeMp3Stream(Pull pull, void* ctx);

}  // namespace audiobook
