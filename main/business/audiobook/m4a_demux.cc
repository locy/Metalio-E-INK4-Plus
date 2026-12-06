#include "m4a_demux.h"

#include <algorithm>
#include <cstring>

namespace audiobook {
namespace {

constexpr uint32_t Tag(const char (&s)[5]) {
    return (uint32_t(uint8_t(s[0])) << 24) | (uint32_t(uint8_t(s[1])) << 16) | (uint32_t(uint8_t(s[2])) << 8) |
           uint32_t(uint8_t(s[3]));
}
constexpr size_t kMaxTableEntries = 262144;  // stts／stsc 上限，約 2 MB
constexpr size_t kMaxChapters = 999;
constexpr uint32_t kSizeBlock = 1024;  // stsz 每次快取的項數

uint32_t Be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint64_t Be64(const uint8_t* p) { return (uint64_t(Be32(p)) << 32) | Be32(p + 4); }
uint16_t Be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

constexpr uint32_t kSampleRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                     22050, 16000, 12000, 11025, 8000,  7350};

// 讀 MPEG-4 descriptor 長度（最多 4 位元組，最高位為延續旗標）
bool DescLen(const std::vector<uint8_t>& b, size_t& i, uint32_t& len) {
    len = 0;
    for (int n = 0; n < 4; ++n) {
        if (i >= b.size()) return false;
        const uint8_t v = b[i++];
        len = (len << 7) | (v & 0x7F);
        if (!(v & 0x80)) return true;
    }
    return true;
}

// 從 esds 內容找出 DecoderSpecificInfo（AudioSpecificConfig）
bool FindAsc(const std::vector<uint8_t>& b, std::vector<uint8_t>& asc) {
    size_t i = 4;  // version／flags
    while (i < b.size()) {
        const uint8_t tag = b[i++];
        uint32_t len = 0;
        if (!DescLen(b, i, len)) return false;
        if (tag == 0x03) {  // ES_Descriptor：跳過固定欄位後內含子描述子
            if (i + 3 > b.size()) return false;
            const uint8_t flags = b[i + 2];
            i += 3;
            if (flags & 0x80) i += 2;
            if (flags & 0x40 && i < b.size()) i += 1 + b[i];
            if (flags & 0x20) i += 2;
        } else if (tag == 0x04) {  // DecoderConfigDescriptor：13 位元組後是子描述子
            i += 13;
        } else if (tag == 0x05) {
            if (i + len > b.size()) return false;
            asc.assign(b.begin() + i, b.begin() + i + len);
            return true;
        } else {
            i += len;
        }
    }
    return false;
}

}  // namespace

bool M4aDemux::Open(ReadAt read, void* ctx, uint64_t size) {
    *this = M4aDemux();
    read_ = read;
    ctx_ = ctx;
    size_ = size;
    if (!Walk(0, size, 0, nullptr)) {
        if (!*error_) error_ = "檔案結構損毀";
        return false;
    }
    const Track* audio = nullptr;
    for (const auto& t : tracks_) {
        if (t.handler == Tag("soun") && t.mp4a) {
            audio = &t;
            break;
        }
    }
    if (!audio) {
        error_ = "找不到 AAC 音軌";
        return false;
    }
    audio_ = *audio;
    if (audio_.asc.size() < 2 || !audio_.timescale || !audio_.sample_count || audio_.stsc.empty() ||
        !audio_.chunk_count || audio_.stts.empty()) {
        error_ = "音軌樣本表不完整";
        return false;
    }
    const uint8_t* a = audio_.asc.data();
    object_type_ = a[0] >> 3;
    const uint8_t freq = uint8_t(((a[0] & 7) << 1) | (a[1] >> 7));
    channels_ = (a[1] >> 3) & 0x0F;
    if (freq < sizeof(kSampleRates) / sizeof(kSampleRates[0])) {
        sample_rate_ = kSampleRates[freq];
    } else if (freq == 15 && audio_.asc.size() >= 5) {
        sample_rate_ = ((a[1] & 0x7F) << 17) | (a[2] << 9) | (a[3] << 1) | (a[4] >> 7);
    }
    if (object_type_ != 2) {
        error_ = "只支援 AAC-LC";
        return false;
    }
    if (!sample_rate_ || channels_ < 1 || channels_ > 2) {
        error_ = "不支援的取樣率或聲道";
        return false;
    }
    for (const auto& e : audio_.stts) total_ts_ += uint64_t(e.first) * e.second;

    // 章節：chpl 已在 Walk 讀入；沒有就找音軌 tref/chap 指向的文字軌
    if (chapters_.empty() && audio_.chap_ref) {
        for (const auto& t : tracks_) {
            if (t.id == audio_.chap_ref && t.handler == Tag("text")) LoadTextChapters(t);
        }
    }
    std::stable_sort(chapters_.begin(), chapters_.end(),
                     [](const Chapter& x, const Chapter& y) { return x.start_ms < y.start_ms; });
    tracks_.clear();
    tracks_.shrink_to_fit();
    SeekMs(0);
    return true;
}

bool M4aDemux::Walk(uint64_t pos, uint64_t end, int depth, Track* trak) {
    if (depth > 8) return false;
    while (pos + 8 <= end) {
        uint8_t h[16];
        if (!Read(pos, h, 8)) return false;
        uint64_t box = Be32(h);
        const uint32_t type = Be32(h + 4);
        uint64_t body = pos + 8;
        if (box == 1) {
            if (!Read(pos + 8, h + 8, 8)) return false;
            box = Be64(h + 8);
            body += 8;
        } else if (box == 0) {
            box = end - pos;
        }
        if (box < body - pos || pos + box > end) return false;
        const uint64_t stop = pos + box;
        const uint64_t len = stop - body;
        uint8_t f[24] = {};
        const auto head = [&](size_t n) { return len >= n && Read(body, f, n); };

        if (type == Tag("moov") || type == Tag("mdia") || type == Tag("minf") || type == Tag("stbl") ||
            type == Tag("udta") || type == Tag("tref")) {
            if (!Walk(body, stop, depth + 1, trak)) return false;
        } else if (type == Tag("trak")) {
            tracks_.emplace_back();
            // 指標在遞迴期間有效：子層不會再新增 trak
            if (!Walk(body, stop, depth + 1, &tracks_.back())) return false;
        } else if (type == Tag("chpl")) {
            if (!ParseChpl(body, stop)) chapters_.clear();
        } else if (trak && type == Tag("tkhd") && head(24)) {
            trak->id = f[0] == 1 ? Be32(f + 20) : Be32(f + 12);
        } else if (trak && type == Tag("mdhd") && head(24)) {
            trak->timescale = f[0] == 1 ? Be32(f + 20) : Be32(f + 12);
        } else if (trak && type == Tag("hdlr") && head(12)) {
            trak->handler = Be32(f + 8);
        } else if (trak && type == Tag("chap") && head(4)) {
            trak->chap_ref = Be32(f);
        } else if (trak && type == Tag("stsd")) {
            if (!ParseStsd(body, stop, *trak)) return false;
        } else if (trak && (type == Tag("stts") || type == Tag("stsc")) && head(8)) {
            const uint32_t n = Be32(f + 4);
            const size_t width = type == Tag("stts") ? 8 : 12;
            if (n > kMaxTableEntries || len < 8 + uint64_t(n) * width) return false;
            std::vector<uint8_t> raw(size_t(n) * width);
            if (n && !Read(body + 8, raw.data(), raw.size())) return false;
            auto& table = type == Tag("stts") ? trak->stts : trak->stsc;
            table.resize(n);
            for (uint32_t i = 0; i < n; ++i) table[i] = {Be32(&raw[i * width]), Be32(&raw[i * width + 4])};
        } else if (trak && type == Tag("stsz") && head(12)) {
            trak->uniform_size = Be32(f + 4);
            trak->sample_count = Be32(f + 8);
            trak->stsz_pos = body + 12;
            if (!trak->uniform_size && len < 12 + uint64_t(trak->sample_count) * 4) return false;
        } else if (trak && (type == Tag("stco") || type == Tag("co64")) && head(8)) {
            trak->co64 = type == Tag("co64");
            trak->chunk_count = Be32(f + 4);
            trak->chunk_pos = body + 8;
            if (len < 8 + uint64_t(trak->chunk_count) * (trak->co64 ? 8 : 4)) return false;
        }
        pos = stop;
    }
    return true;
}

bool M4aDemux::ParseStsd(uint64_t pos, uint64_t end, Track& t) {
    pos += 8;  // version／flags＋entry_count，只看第一個描述
    uint8_t h[36];
    if (pos + 36 > end || !Read(pos, h, 36)) return false;
    uint64_t entry_end = pos + Be32(h);
    if (Be32(h + 4) != Tag("mp4a")) return true;  // 非 AAC 軌照樣保留，給文字軌等用
    if (entry_end > end) return false;
    const uint16_t version = Be16(h + 16);
    uint64_t child = pos + 36 + (version == 1 ? 16 : version == 2 ? 36 : 0);
    // 子 box 中找 esds；QuickTime 會包在 wave 裡
    for (int depth = 0; depth < 2; ++depth) {
        uint64_t p = child;
        uint64_t wave = 0, wave_end = 0;
        while (p + 8 <= entry_end) {
            uint8_t b[8];
            if (!Read(p, b, 8)) return false;
            const uint32_t size = Be32(b);
            if (size < 8 || p + size > entry_end) break;
            if (Be32(b + 4) == Tag("esds")) {
                std::vector<uint8_t> body(size - 8);
                if (!Read(p + 8, body.data(), body.size())) return false;
                t.mp4a = FindAsc(body, t.asc);
                return true;
            }
            if (Be32(b + 4) == Tag("wave")) {
                wave = p + 8;
                wave_end = p + size;
            }
            p += size;
        }
        if (!wave) break;
        child = wave;
        entry_end = wave_end;
    }
    return true;
}

// Nero chpl：version(1) flags(3) [v1：保留 4] count(1)，每筆 start(8，100ns) len(1) title
bool M4aDemux::ParseChpl(uint64_t pos, uint64_t end) {
    uint8_t h[9];
    if (pos + 9 > end || !Read(pos, h, 9)) return false;
    pos += h[0] ? 9 : 5;
    const uint8_t count = h[0] ? h[8] : h[4];
    for (uint32_t i = 0; i < count && chapters_.size() < kMaxChapters; ++i) {
        uint8_t e[9];
        if (pos + 9 > end || !Read(pos, e, 9)) return false;
        Chapter c;
        c.start_ms = Be64(e) / 10000;
        c.title.resize(e[8]);
        if (pos + 9 + e[8] > end || (e[8] && !Read(pos + 9, c.title.data(), e[8]))) return false;
        pos += 9 + e[8];
        chapters_.push_back(std::move(c));
    }
    return true;
}

void M4aDemux::LoadTextChapters(const Track& text) {
    if (!text.timescale || text.stsc.empty() || !text.chunk_count) return;
    Cursor c;
    if (!SeekSample(text, c, 0)) return;
    uint64_t ts = 0;
    std::vector<uint8_t> sample;
    for (const auto& e : text.stts) {
        for (uint32_t k = 0; k < e.first && chapters_.size() < kMaxChapters; ++k, ts += e.second) {
            if (ReadSample(text, c, sample) <= 0) return;
            Chapter ch;
            ch.start_ms = ts * 1000 / text.timescale;
            if (sample.size() >= 2) {  // 文字樣本：2 位元組長度＋UTF-8
                const size_t n = std::min<size_t>(Be16(sample.data()), sample.size() - 2);
                ch.title.assign(reinterpret_cast<const char*>(sample.data() + 2), n);
            }
            chapters_.push_back(std::move(ch));
        }
    }
}

bool M4aDemux::SampleSize(const Track& t, uint32_t index, uint32_t& size) {
    if (t.uniform_size) {
        size = t.uniform_size;
        return true;
    }
    if (index >= t.sample_count) return false;
    const uint32_t first = index / kSizeBlock * kSizeBlock;
    const uint64_t block = t.stsz_pos + uint64_t(first) * 4;
    if (block != size_cache_pos_) {
        size_cache_.resize(size_t(std::min(kSizeBlock, t.sample_count - first)) * 4);
        if (!Read(block, size_cache_.data(), size_cache_.size())) {
            size_cache_pos_ = UINT64_MAX;
            return false;
        }
        size_cache_pos_ = block;
    }
    size = Be32(&size_cache_[(index - first) * 4]);
    return true;
}

bool M4aDemux::ChunkOffset(const Track& t, uint32_t chunk, uint64_t& offset) {
    if (chunk >= t.chunk_count) return false;
    uint8_t b[8];
    if (t.co64) {
        if (!Read(t.chunk_pos + uint64_t(chunk) * 8, b, 8)) return false;
        offset = Be64(b);
    } else {
        if (!Read(t.chunk_pos + uint64_t(chunk) * 4, b, 4)) return false;
        offset = Be32(b);
    }
    return true;
}

bool M4aDemux::SeekSample(const Track& t, Cursor& c, uint32_t sample) {
    uint32_t base = 0;  // 本 run 第一個樣本
    for (uint32_t run = 0; run < t.stsc.size(); ++run) {
        const uint32_t first = t.stsc[run].first ? t.stsc[run].first - 1 : 0;
        const uint32_t next = run + 1 < t.stsc.size() ? t.stsc[run + 1].first - 1 : t.chunk_count;
        const uint32_t spc = t.stsc[run].second;
        if (!spc || next <= first) continue;
        const uint64_t in_run = uint64_t(next - first) * spc;
        if (sample < base + in_run) {
            const uint32_t k = sample - base;
            c.run = run;
            c.chunk = first + k / spc;
            c.left = spc - k % spc;
            c.sample = sample;
            if (!ChunkOffset(t, c.chunk, c.offset)) return false;
            for (uint32_t s = sample - k % spc; s < sample; ++s) {
                uint32_t size = 0;
                if (!SampleSize(t, s, size)) return false;
                c.offset += size;
            }
            return true;
        }
        base += uint32_t(in_run);
    }
    c.sample = t.sample_count;  // 超出：視為檔尾
    c.left = 0;
    return true;
}

int M4aDemux::ReadSample(const Track& t, Cursor& c, std::vector<uint8_t>& out) {
    if (c.sample >= t.sample_count) return 0;
    if (c.left == 0) {
        ++c.chunk;
        if (c.run + 1 < t.stsc.size() && c.chunk + 1 >= t.stsc[c.run + 1].first) ++c.run;
        c.left = t.stsc[c.run].second;
        if (!c.left || !ChunkOffset(t, c.chunk, c.offset)) return -1;
    }
    uint32_t size = 0;
    if (!SampleSize(t, c.sample, size) || size == 0 || size > 64 * 1024) return -1;
    out.resize(size);
    if (!Read(c.offset, out.data(), size)) return -1;
    c.offset += size;
    ++c.sample;
    --c.left;
    return int(size);
}

int M4aDemux::Next(std::vector<uint8_t>& frame) {
    const int n = ReadSample(audio_, cur_, frame);
    if (n <= 0) return n;
    while (stts_left_ == 0 && stts_idx_ + 1 < audio_.stts.size()) stts_left_ = audio_.stts[++stts_idx_].first;
    if (stts_left_) {
        cur_ts_ += audio_.stts[stts_idx_].second;
        --stts_left_;
    }
    return n;
}

uint64_t M4aDemux::SeekMs(uint64_t ms) {
    const uint64_t want = ms * audio_.timescale / 1000;
    uint64_t ts = 0;
    uint32_t sample = 0;
    stts_idx_ = 0;
    stts_left_ = 0;
    for (uint32_t i = 0; i < audio_.stts.size(); ++i) {
        const auto& e = audio_.stts[i];
        const uint64_t span = uint64_t(e.first) * e.second;
        stts_idx_ = i;
        if (e.second && want < ts + span) {
            const uint32_t k = uint32_t((want - ts) / e.second);
            sample += k;
            ts += uint64_t(k) * e.second;
            stts_left_ = e.first - k;
            break;
        }
        ts += span;
        sample += e.first;
    }
    if (!SeekSample(audio_, cur_, sample)) cur_.sample = audio_.sample_count;
    cur_ts_ = ts;
    return Ms(ts);
}

}  // namespace audiobook
