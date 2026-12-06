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

}  // namespace audiobook
