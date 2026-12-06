#include <algorithm>
#include <cstring>
#include "pcm_source.h"

namespace audiobook {
namespace {

constexpr uint32_t kChunkFrames = 1024;

uint32_t Le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }

// 16-bit PCM WAV，mono／stereo，8–48 kHz
class WavSource : public PcmSource {
public:
    bool Open(ReadAt read, void* ctx, uint64_t size) override {
        read_ = read;
        ctx_ = ctx;
        uint8_t h[12];
        if (size < 12 || !read(ctx, 0, h, 12) || memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) {
            error_ = "不是 WAV 檔";
            return false;
        }
        bool have_fmt = false;
        for (uint64_t pos = 12; pos + 8 <= size;) {
            uint8_t ch[8];
            if (!read(ctx, pos, ch, 8)) break;
            const uint64_t len = Le32(ch + 4);
            const uint64_t body = pos + 8;
            if (memcmp(ch, "fmt ", 4) == 0 && len >= 16) {
                uint8_t f[40] = {};
                if (!read(ctx, body, f, std::min<uint64_t>(len, sizeof(f)))) break;
                uint16_t tag = Le16(f);
                if (tag == 0xFFFE && len >= 26) tag = Le16(f + 24);  // EXTENSIBLE：子格式前兩位元組
                channels_ = uint8_t(Le16(f + 2));
                rate_ = Le32(f + 4);
                block_ = Le16(f + 12);
                const uint16_t bits = Le16(f + 14);
                if (tag != 1 || bits != 16) {
                    error_ = "只支援 16-bit PCM WAV";
                    return false;
                }
                if (channels_ < 1 || channels_ > 2 || rate_ < 8000 || rate_ > 48000 || block_ != channels_ * 2u) {
                    error_ = "WAV 規格不支援（需單／雙聲道、8–48 kHz）";
                    return false;
                }
                have_fmt = true;
            } else if (memcmp(ch, "data", 4) == 0) {
                if (!have_fmt) break;
                data_pos_ = body;
                data_len_ = (len == 0 || body + len > size) ? size - body : len;  // 串流寫入的檔頭長度可能為 0／超出
                data_len_ -= data_len_ % block_;
                frames_ = data_len_ / block_;
                cur_ = 0;
                return true;
            }
            pos = body + len + (len & 1);
        }
        error_ = have_fmt ? "WAV 找不到音訊資料" : "WAV 檔頭損毀";
        return false;
    }

    int Next(std::vector<int16_t>& pcm) override {
        pcm.clear();
        if (cur_ >= frames_) return 0;
        const uint64_t n = std::min<uint64_t>(kChunkFrames, frames_ - cur_);
        pcm.resize(n * channels_);
        if (!read_(ctx_, data_pos_ + cur_ * block_, pcm.data(), n * block_)) {
            pcm.clear();
            return -1;
        }
        cur_ += n;
        return 1;
    }

    uint64_t SeekMs(uint64_t ms) override {
        cur_ = std::min<uint64_t>(ms * rate_ / 1000, frames_);
        return PositionMs();
    }
    uint64_t PositionMs() const override { return rate_ ? cur_ * 1000 / rate_ : 0; }
    uint64_t DurationMs() const override { return rate_ ? frames_ * 1000 / rate_ : 0; }
    uint32_t SampleRate() const override { return rate_; }
    uint8_t Channels() const override { return channels_; }
    const char* Error() const override { return error_; }

private:
    ReadAt read_ = nullptr;
    void* ctx_ = nullptr;
    uint8_t channels_ = 0;
    uint32_t rate_ = 0;
    uint32_t block_ = 0;
    uint64_t data_pos_ = 0, data_len_ = 0, frames_ = 0, cur_ = 0;
    const char* error_ = "";
};

}  // namespace

std::unique_ptr<PcmSource> MakeWavSource() { return std::make_unique<WavSource>(); }

}  // namespace audiobook
