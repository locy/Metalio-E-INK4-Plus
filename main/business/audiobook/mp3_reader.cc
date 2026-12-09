#include <algorithm>
#include <cstring>
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3  // 只要 Layer III
#define MINIMP3_NO_SIMD   // Xtensa／RISC-V 沒有 SSE／NEON
#include "third_party/minimp3.h"
#include "pcm_source.h"

namespace audiobook {
namespace {

constexpr size_t kBufBytes = 16 * 1024;  // minimp3 重新同步需要足夠的連續資料
constexpr size_t kRefillBelow = 4 * 1024;

const uint16_t kBitrateV1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
const uint16_t kBitrateV2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
const uint32_t kRateV1[4] = {44100, 48000, 32000, 0};

struct Header {
    bool mpeg1 = false;
    uint32_t rate = 0;
    uint32_t kbps = 0;
    uint8_t channels = 0;
    uint32_t frame_bytes = 0;
    uint32_t samples = 0;  // 每聲道
};

// 解析 4 位元組 Layer III 幀頭；無效回 false
bool ParseHeader(const uint8_t* p, Header& h) {
    if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0) return false;
    const int version = (p[1] >> 3) & 3;  // 0=2.5, 1=保留, 2=MPEG2, 3=MPEG1
    if (version == 1 || ((p[1] >> 1) & 3) != 1) return false;  // 只要 Layer III
    const int br = p[2] >> 4, sr = (p[2] >> 2) & 3;
    if (br == 0 || br == 15 || sr == 3) return false;  // free format 不支援
    h.mpeg1 = version == 3;
    h.kbps = h.mpeg1 ? kBitrateV1[br] : kBitrateV2[br];
    h.rate = kRateV1[sr] >> (version == 3 ? 0 : (version == 2 ? 1 : 2));
    h.channels = ((p[3] >> 6) & 3) == 3 ? 1 : 2;
    h.samples = h.mpeg1 ? 1152 : 576;
    h.frame_bytes = (h.mpeg1 ? 144 : 72) * h.kbps * 1000 / h.rate + ((p[2] >> 1) & 1);
    return true;
}

uint32_t Be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

class Mp3Source : public PcmSource {
public:
    Mp3Source() { mp3dec_init(&dec_); }

    bool Open(ReadAt read, void* ctx, uint64_t size) override {
        read_ = read;
        ctx_ = ctx;
        size_ = size;
        // 略過 ID3v2 標籤（不解析內容）
        uint8_t id3[10];
        audio_start_ = 0;
        if (size >= 10 && read(ctx, 0, id3, 10) && memcmp(id3, "ID3", 3) == 0) {
            audio_start_ = 10 + ((id3[6] & 0x7Fu) << 21 | (id3[7] & 0x7Fu) << 14 | (id3[8] & 0x7Fu) << 7 | (id3[9] & 0x7Fu));
            if (id3[5] & 0x10) audio_start_ += 10;  // footer
        }
        // 找第一個幀頭：本幀有效且下一幀頭也有效才算
        std::vector<uint8_t> scan(std::min<uint64_t>(size > audio_start_ ? size - audio_start_ : 0, 64 * 1024));
        if (scan.size() < 4 || !read(ctx, audio_start_, scan.data(), scan.size())) {
            error_ = "MP3 檔案太短";
            return false;
        }
        Header h;
        size_t at = 0;
        for (; at + 4 <= scan.size(); ++at) {
            if (!ParseHeader(&scan[at], h)) continue;
            Header next;
            const size_t n = at + h.frame_bytes;
            if (n + 4 <= scan.size() ? ParseHeader(&scan[n], next) : n >= scan.size()) break;  // 單幀檔：視為有效
        }
        if (at + 4 > scan.size()) {
            error_ = "找不到 MP3 音訊幀";
            return false;
        }
        rate_ = h.rate;
        channels_ = h.channels;
        kbps_ = h.kbps;
        audio_start_ += at;
        // Xing／Info（VBR 幀數與 TOC）：固定在幀內側資訊之後
        const size_t side = h.mpeg1 ? (h.channels == 1 ? 17 : 32) : (h.channels == 1 ? 9 : 17);
        const size_t xo = at + 4 + ((scan[at + 1] & 1) ? 0 : 2) + side;
        if (xo + 8 <= scan.size() && (memcmp(&scan[xo], "Xing", 4) == 0 || memcmp(&scan[xo], "Info", 4) == 0)) {
            const uint32_t flags = Be32(&scan[xo + 4]);
            size_t o = xo + 8;
            if ((flags & 1) && o + 4 <= scan.size()) xing_frames_ = Be32(&scan[o]);
            if (flags & 1) o += 4;
            if ((flags & 2) && o + 4 <= scan.size()) xing_bytes_ = Be32(&scan[o]);
            if (flags & 2) o += 4;
            if ((flags & 4) && o + 100 <= scan.size()) {
                memcpy(toc_, &scan[o], 100);
                has_toc_ = true;
            }
            audio_start_ += h.frame_bytes;  // 跳過 Xing 幀本身
            samples_per_frame_ = h.samples;
        }
        const uint64_t audio_bytes = size > audio_start_ ? size - audio_start_ : 0;
        if (xing_frames_ && samples_per_frame_) {
            duration_ms_ = uint64_t(xing_frames_) * samples_per_frame_ * 1000 / rate_;  // VBR 精確
            if (!xing_bytes_ || xing_bytes_ > audio_bytes) xing_bytes_ = uint32_t(audio_bytes);
        } else {
            duration_ms_ = audio_bytes * 8 / kbps_;  // 以首幀位元率估算：VBR 無 Xing 時會有誤差
        }
        Reset(0);
        return true;
    }

    int Next(std::vector<int16_t>& pcm) override {
        pcm.clear();
        for (int guard = 0; guard < 64; ++guard) {
            if (len_ < kRefillBelow && !eof_) Fill();
            if (len_ == 0) return 0;
            mp3d_sample_t out[MINIMP3_MAX_SAMPLES_PER_FRAME];
            mp3dec_frame_info_t info;
            const int n = mp3dec_decode_frame(&dec_, buf_.data() + head_, int(len_), out, &info);
            if (info.frame_bytes == 0) {  // 資料不足以構成幀
                if (eof_) return 0;
                len_ = 0;  // 整個緩衝都找不到幀：丟掉，下一輪重新填
                continue;
            }
            Consume(size_t(info.frame_bytes));
            if (n <= 0) continue;  // 略過的雜訊或解碼失敗的幀
            if (uint32_t(info.hz) != rate_ || info.channels != channels_) return -1;  // 串流參數中途改變不支援
            pcm.assign(out, out + size_t(n) * info.channels);
            decoded_ += uint64_t(n);
            return 1;
        }
        return -1;
    }

    uint64_t SeekMs(uint64_t ms) override {
        ms = std::min(ms, duration_ms_);
        const uint64_t audio_bytes = size_ > audio_start_ ? size_ - audio_start_ : 0;
        uint64_t off;
        if (has_toc_ && duration_ms_) {
            const double pct = double(ms) * 100.0 / double(duration_ms_);
            const int i = std::min(int(pct), 99);
            const double a = toc_[i], b = i < 99 ? toc_[i + 1] : 256.0;
            off = uint64_t((a + (b - a) * (pct - i)) / 256.0 * double(xing_bytes_));
        } else {
            off = ms * kbps_ / 8;  // CBR：每毫秒 kbps/8 位元組
        }
        Reset(audio_start_ + std::min(off, audio_bytes));
        base_ms_ = ms;
        return ms;
    }

    uint64_t PositionMs() const override { return base_ms_ + decoded_ * 1000 / rate_; }
    uint64_t DurationMs() const override { return duration_ms_; }
    uint32_t SampleRate() const override { return rate_; }
    uint8_t Channels() const override { return channels_; }
    const char* Error() const override { return error_; }

private:
    void Reset(uint64_t file_pos) {
        mp3dec_init(&dec_);
        buf_.resize(kBufBytes);
        head_ = len_ = 0;
        file_pos_ = file_pos;
        eof_ = false;
        base_ms_ = 0;
        decoded_ = 0;
    }
    void Fill() {
        if (head_) memmove(buf_.data(), buf_.data() + head_, len_);  // 只在補資料時搬一次
        head_ = 0;
        while (len_ < buf_.size() && !eof_) {
            const uint64_t left = size_ > file_pos_ ? size_ - file_pos_ : 0;
            const size_t want = size_t(std::min<uint64_t>(left, buf_.size() - len_));
            if (want == 0 || !read_(ctx_, file_pos_, buf_.data() + len_, want)) {
                eof_ = true;
                break;
            }
            len_ += want;
            file_pos_ += want;
        }
    }
    void Consume(size_t n) {
        n = std::min(n, len_);
        head_ += n;
        len_ -= n;
    }

    mp3dec_t dec_;
    ReadAt read_ = nullptr;
    void* ctx_ = nullptr;
    uint64_t size_ = 0, audio_start_ = 0, file_pos_ = 0;
    uint32_t rate_ = 0, kbps_ = 0, samples_per_frame_ = 0, xing_frames_ = 0, xing_bytes_ = 0;
    uint8_t channels_ = 0;
    uint8_t toc_[100] = {};
    bool has_toc_ = false, eof_ = false;
    uint64_t duration_ms_ = 0, base_ms_ = 0, decoded_ = 0;
    std::vector<uint8_t> buf_;
    size_t head_ = 0, len_ = 0;  // 有效資料為 buf_[head_, head_+len_)
    const char* error_ = "";
};

class Mp3StreamImpl : public Mp3Stream {
public:
    Mp3StreamImpl(Pull pull, void* ctx) : pull_(pull), ctx_(ctx), buf_(kStreamBuf) { mp3dec_init(&dec_); }

    int Next(std::vector<int16_t>& pcm) override {
        pcm.clear();
        for (int guard = 0; guard < 64; ++guard) {
            // minimp3 要看到「整幀＋下一幀頭」才肯解，資料不足會重設解碼器並丟資料；水位以下先補
            while (len_ < kStreamLow && !eof_) {
                if (head_) memmove(buf_.data(), buf_.data() + head_, len_);
                head_ = 0;
                const int r = pull_(ctx_, buf_.data() + len_, std::min<size_t>(buf_.size() - len_, 1024));
                if (r > 0) {
                    len_ += size_t(r);
                } else if (r == 0) {
                    if (HasWholeFrame()) break;  // 逾時但手上還有完整幀：先播
                    return kWait;
                } else {
                    eof_ = true;
                    failed_ = r != kPullEnd;
                }
            }
            if (len_ == 0) return failed_ ? -1 : 0;
            mp3d_sample_t out[MINIMP3_MAX_SAMPLES_PER_FRAME];
            mp3dec_frame_info_t info;
            const int n = mp3dec_decode_frame(&dec_, buf_.data() + head_, int(len_), out, &info);
            // 找不到幀時 frame_bytes 是整段長度：丟掉；串流尾端的殘幀也在這裡被丟掉
            Consume(info.frame_bytes > 0 ? size_t(info.frame_bytes) : len_);
            if (n <= 0) continue;
            if (!rate_) {
                rate_ = uint32_t(info.hz);
                channels_ = uint8_t(info.channels);
            } else if (uint32_t(info.hz) != rate_ || info.channels != channels_) {
                return -1;  // 串流參數中途改變不支援
            }
            pcm.assign(out, out + size_t(n) * info.channels);
            decoded_ += uint64_t(n);
            frame_end_ = pos_;
            return 1;
        }
        return -1;  // 連續 64 段都解不出來：不是 MP3
    }

    uint64_t FrameEnd() const override { return frame_end_; }
    uint64_t PositionMs() const override { return rate_ ? decoded_ * 1000 / rate_ : 0; }
    uint32_t SampleRate() const override { return rate_; }
    uint8_t Channels() const override { return channels_; }

private:
    static constexpr size_t kStreamBuf = 8 * 1024;
    static constexpr size_t kStreamLow = 3 * 1024;  // > 最大 Layer III 幀（1441）×2

    bool HasWholeFrame() const {
        Header h, next;
        const uint8_t* p = buf_.data() + head_;
        return len_ >= 4 && ParseHeader(p, h) && h.frame_bytes + 4 <= len_ && ParseHeader(p + h.frame_bytes, next);
    }
    void Consume(size_t n) {
        n = std::min(n, len_);
        head_ += n;
        len_ -= n;
        pos_ += n;
    }

    Pull pull_;
    void* ctx_;
    mp3dec_t dec_;
    std::vector<uint8_t> buf_;
    size_t head_ = 0, len_ = 0;
    uint64_t pos_ = 0, frame_end_ = 0, decoded_ = 0;
    uint32_t rate_ = 0;
    uint8_t channels_ = 0;
    bool eof_ = false, failed_ = false;
};

}  // namespace

std::unique_ptr<PcmSource> MakeMp3Source() { return std::make_unique<Mp3Source>(); }
std::unique_ptr<Mp3Stream> MakeMp3Stream(Pull pull, void* ctx) { return std::make_unique<Mp3StreamImpl>(pull, ctx); }

}  // namespace audiobook
