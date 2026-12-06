#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// MP4／M4A／M4B 最小拆檔：只取第一條 AAC 音軌的樣本表，支援依時間定位；
// 章節依序嘗試 Nero chpl 與 QuickTime chapter 文字軌，都沒有就回傳空清單。
// 不依賴 ESP-IDF，可在主機上測試。
namespace audiobook {

using ReadAt = bool (*)(void* ctx, uint64_t pos, void* dst, size_t len);  // 讀滿 len 才回 true

struct Chapter {
    uint64_t start_ms = 0;  // 章節起點
    std::string title;      // UTF-8 標題，可能為空
};

class M4aDemux {
public:
    /** @brief 解析 moov；失敗時 Error() 說明原因 */
    bool Open(ReadAt read, void* ctx, uint64_t size);

    /** @brief 讀下一個 AAC 原始幀；檔尾回 0，錯誤回 -1，成功回位元組數 */
    int Next(std::vector<uint8_t>& frame);

    /** @brief 定位到含 ms 的幀，回傳該幀實際起點毫秒 */
    uint64_t SeekMs(uint64_t ms);

    uint64_t DurationMs() const { return Ms(total_ts_); }
    uint64_t PositionMs() const { return Ms(cur_ts_); }
    uint32_t SampleRate() const { return sample_rate_; }
    uint8_t Channels() const { return channels_; }
    uint8_t ObjectType() const { return object_type_; }  // 2 = AAC-LC
    const std::vector<Chapter>& Chapters() const { return chapters_; }
    const char* Error() const { return error_; }

    // 單一軌的樣本表；chapter 文字軌也用同一套
    struct Track {
        uint32_t id = 0;
        uint32_t timescale = 0;
        uint32_t handler = 0;      // 'soun'／'text'
        uint32_t chap_ref = 0;     // tref/chap 指向的軌 id
        bool mp4a = false;
        std::vector<uint8_t> asc;  // AudioSpecificConfig
        std::vector<std::pair<uint32_t, uint32_t>> stts;           // (count, delta)
        std::vector<std::pair<uint32_t, uint32_t>> stsc;           // (first_chunk 1 起算, samples_per_chunk)
        uint32_t sample_count = 0;
        uint32_t uniform_size = 0;  // stsz 固定大小，0 表示查表
        uint64_t stsz_pos = 0;      // 各樣本大小表在檔案中的位置
        uint32_t chunk_count = 0;
        uint64_t chunk_pos = 0;     // stco／co64 表位置
        bool co64 = false;
    };

private:
    struct Cursor {
        uint32_t sample = 0;      // 下一個要讀的樣本
        uint32_t chunk = 0;       // 0 起算
        uint32_t left = 0;        // 本 chunk 剩餘樣本
        uint32_t run = 0;         // stsc 索引
        uint64_t offset = 0;      // 下一個樣本的檔案位置
    };

    bool Walk(uint64_t pos, uint64_t end, int depth, Track* trak);
    bool ParseStsd(uint64_t pos, uint64_t end, Track& t);
    bool ParseChpl(uint64_t pos, uint64_t end);
    bool SampleSize(const Track& t, uint32_t index, uint32_t& size);
    bool ChunkOffset(const Track& t, uint32_t chunk, uint64_t& offset);
    bool SeekSample(const Track& t, Cursor& c, uint32_t sample);
    int ReadSample(const Track& t, Cursor& c, std::vector<uint8_t>& out);
    void LoadTextChapters(const Track& text);
    uint64_t Ms(uint64_t ts) const { return audio_.timescale ? ts * 1000 / audio_.timescale : 0; }
    bool Read(uint64_t pos, void* dst, size_t len) { return pos + len <= size_ && read_(ctx_, pos, dst, len); }

    ReadAt read_ = nullptr;
    void* ctx_ = nullptr;
    uint64_t size_ = 0;
    std::vector<Track> tracks_;
    Track audio_;
    Cursor cur_;
    uint64_t cur_ts_ = 0;        // 下一幀起點（timescale 單位）
    uint32_t stts_idx_ = 0;      // cur 所在 stts 項
    uint32_t stts_left_ = 0;     // 該項剩餘樣本
    uint64_t total_ts_ = 0;
    uint32_t sample_rate_ = 0;
    uint8_t channels_ = 0;
    uint8_t object_type_ = 0;
    std::vector<Chapter> chapters_;
    std::vector<uint8_t> size_cache_;  // stsz 區塊快取
    uint64_t size_cache_pos_ = UINT64_MAX;  // 快取區塊的檔案位置
    const char* error_ = "";
};

}  // namespace audiobook
