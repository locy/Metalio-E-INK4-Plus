#include "audiobook_core.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <strings.h>

namespace audiobook {
namespace {

bool IsDigit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }

}  // namespace

bool NaturalLess(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (IsDigit(a[i]) && IsDigit(b[j])) {
            size_t ie = i, je = j;
            while (ie < a.size() && IsDigit(a[ie])) ++ie;
            while (je < b.size() && IsDigit(b[je])) ++je;
            size_t is = i, js = j;
            while (is + 1 < ie && a[is] == '0') ++is;  // 忽略前導零
            while (js + 1 < je && b[js] == '0') ++js;
            if (ie - is != je - js) return ie - is < je - js;
            const int c = a.compare(is, ie - is, b, js, je - js);
            if (c != 0) return c < 0;
            i = ie;
            j = je;
            continue;
        }
        const int ca = std::tolower(static_cast<unsigned char>(a[i]));
        const int cb = std::tolower(static_cast<unsigned char>(b[j]));
        if (ca != cb) return ca < cb;
        ++i;
        ++j;
    }
    return a.size() - i < b.size() - j;
}

bool IsAudioFile(const std::string& name) {
    if (name.size() < 5 || name[0] == '.') return false;
    const char* ext = name.c_str() + name.size() - 4;
    return strcasecmp(ext, ".m4a") == 0 || strcasecmp(ext, ".m4b") == 0 || strcasecmp(ext, ".mp3") == 0 ||
           strcasecmp(ext, ".wav") == 0;
}

void ApplyLimits(std::vector<BookEntry>& books) {
    std::sort(books.begin(), books.end(),
              [](const BookEntry& x, const BookEntry& y) { return NaturalLess(x.title, y.title); });
    std::vector<BookEntry> kept;
    size_t total = 0;
    for (auto& b : books) {
        if (kept.size() >= kMaxBooks) break;
        std::sort(b.tracks.begin(), b.tracks.end(), NaturalLess);
        if (b.tracks.size() > kMaxTracksPerBook) b.tracks.resize(kMaxTracksPerBook);
        if (b.tracks.empty() || total + b.tracks.size() > kMaxTotalTracks) continue;
        total += b.tracks.size();
        kept.push_back(std::move(b));
    }
    books = std::move(kept);
}

std::string ProgressPath(const std::string& book_path) { return book_path + ".progress"; }

std::string FormatProgress(const Progress& p) {
    return "v=1\ntrack=" + std::to_string(p.track) + "\nms=" + std::to_string(p.ms) + "\nfile=" + p.file + "\n";
}

bool ParseProgress(const std::string& text, Progress& out) {
    Progress p;
    bool version = false, track = false, ms = false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        char* stop = nullptr;
        if (key == "v") {
            version = value == "1";
        } else if (key == "track") {
            const unsigned long v = std::strtoul(value.c_str(), &stop, 10);
            track = !value.empty() && *stop == '\0' && v <= UINT32_MAX;
            p.track = static_cast<uint32_t>(v);
        } else if (key == "ms") {
            p.ms = std::strtoull(value.c_str(), &stop, 10);
            ms = !value.empty() && *stop == '\0';
        } else if (key == "file") {
            p.file = value;
        }
    }
    if (!version || !track || !ms) return false;
    out = std::move(p);
    return true;
}

void ResolveProgress(const std::vector<std::string>& tracks, Progress& p) {
    const auto it = std::find(tracks.begin(), tracks.end(), p.file);
    if (!p.file.empty() && it != tracks.end()) {
        p.track = static_cast<uint32_t>(it - tracks.begin());
        return;
    }
    // 檔名對不到（章節被換掉或舊格式）：索引仍可用，但毫秒不可信
    if (!p.file.empty() || p.track >= tracks.size()) p.ms = 0;
    if (p.track >= tracks.size()) p.track = 0;
    p.file = tracks.empty() ? std::string() : tracks[p.track];
}

std::string FormatStreamMark(const StreamMark& m) {
    auto clean = [](std::string v) {
        std::replace(v.begin(), v.end(), '\n', ' ');
        std::replace(v.begin(), v.end(), '\r', ' ');
        return v;
    };
    return "v=1\ntitle=" + clean(m.title) + "\nchapter=" + clean(m.chapter) + "\nnumber=" + std::to_string(m.number) +
           "\nratio=" + std::to_string(m.ratio) + "\npending=" + (m.pending ? "1" : "0") + "\nsentence=" +
           clean(m.sentence) + "\n";
}

bool ParseStreamMark(const std::string& text, StreamMark& out) {
    StreamMark m;
    bool version = false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "v") version = value == "1";
        else if (key == "title") m.title = value;
        else if (key == "chapter") m.chapter = value;
        else if (key == "sentence") m.sentence = value;
        else if (key == "number") m.number = std::atoi(value.c_str());
        else if (key == "ratio") m.ratio = std::min<uint32_t>(kRatioOne, static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10)));
        else if (key == "pending") m.pending = value == "1";
    }
    if (!version || m.title.empty()) return false;
    out = std::move(m);
    return true;
}

int ChapterNumberOfFile(const std::string& name) {
    static const char kPrefix[] = "\xE7\xAC\xAC";  // 「第」
    static const char kSuffix[] = "\xE7\xAB\xA0";  // 「章」
    if (name.compare(0, 3, kPrefix) != 0) return 0;
    size_t i = 3;
    int n = 0;
    while (i < name.size() && IsDigit(name[i]) && n < 100000) n = n * 10 + (name[i++] - '0');
    return i > 3 && name.compare(i, 3, kSuffix) == 0 ? n : 0;
}

int FindChapterTrack(const std::vector<std::string>& tracks, int number) {
    if (number <= 0) return -1;
    for (size_t i = 0; i < tracks.size(); ++i) {
        if (ChapterNumberOfFile(tracks[i]) == number) return static_cast<int>(i);
    }
    return -1;
}

namespace {

// 去掉 ASCII 空白／標點、全形空白與常見書名號（UTF-8 三位元組），留下可比較的字
std::string TitleKey(const std::string& s) {
    static const char* kDrop[] = {"\xE3\x80\x80", "\xE3\x80\x8A", "\xE3\x80\x8B", "\xE3\x80\x8C",
                                  "\xE3\x80\x8D", "\xE3\x80\x8E", "\xE3\x80\x8F"};  // 　《》「」『』
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
            ++i;
            continue;
        }
        bool dropped = false;
        for (const char* d : kDrop) {
            if (s.compare(i, 3, d) == 0) {
                i += 3;
                dropped = true;
                break;
            }
        }
        if (!dropped) out += s[i++];
    }
    return out;
}

}  // namespace

bool SameBookTitle(const std::string& server_title, const std::string& sd_title) {
    const std::string a = TitleKey(server_title), b = TitleKey(sd_title);
    if (a.empty() || b.empty()) return false;
    return a == b || (b.size() >= 12 && a.compare(0, b.size(), b) == 0);
}

uint64_t RatioToMs(uint32_t ratio, uint64_t dur_ms, uint64_t rewind_ms) {
    const uint64_t at = dur_ms * std::min(ratio, kRatioOne) / kRatioOne;
    return at > rewind_ms ? at - rewind_ms : 0;
}

uint32_t EstimateRatio(uint32_t start, uint32_t chars, uint64_t played_bytes) {
    // ponytail: 線性估算，EdgeTTS 中文預設語速約每秒 4.5 字（含句間靜音）；語速設定改了要調這個值
    constexpr uint64_t kCharsPerSec10 = 45;
    constexpr uint64_t kBytesPerSec = 6000;
    if (chars == 0) return start;
    const uint64_t said = played_bytes * kCharsPerSec10 / (kBytesPerSec * 10);
    return static_cast<uint32_t>(std::min<uint64_t>(kRatioOne, start + said * kRatioOne / chars));
}

void Resampler::Configure(uint32_t in_rate, uint8_t channels, uint32_t out_rate) {
    in_ = in_rate ? in_rate : 1;
    out_ = out_rate ? out_rate : 1;
    ch_ = channels ? channels : 1;
    Reset();
}

void Resampler::Reset() {
    phase_ = 0;
    sum_ = count_ = 0;
    prev_ = 0;
}

void Resampler::Push(const int16_t* in, size_t frames, std::vector<int16_t>& out) {
    // ponytail: 區間平均／線性內插，人聲夠用；要音樂級音質再換多相 FIR
    for (size_t f = 0; f < frames; ++f) {
        int32_t s = 0;
        for (uint8_t c = 0; c < ch_; ++c) s += in[f * ch_ + c];
        const int16_t cur = static_cast<int16_t>(s / ch_);
        if (in_ == out_) {
            out.push_back(cur);
        } else if (in_ > out_) {
            sum_ += cur;
            ++count_;
            phase_ += out_;
            if (phase_ >= in_) {
                phase_ -= in_;
                out.push_back(static_cast<int16_t>(sum_ / count_));
                sum_ = count_ = 0;
            }
        } else {
            while (phase_ < out_) {
                out.push_back(static_cast<int16_t>(prev_ + int64_t(cur - prev_) * phase_ / out_));
                phase_ += in_;
            }
            phase_ -= out_;
            prev_ = cur;
        }
    }
}

}  // namespace audiobook

namespace audiobook {

static bool EqualsNoCase(const std::string& a, const std::string& b) {
    return a.size() == b.size() && strcasecmp(a.c_str(), b.c_str()) == 0;
}

std::string FindCoverName(const std::string& stem, bool folder, const std::vector<std::string>& names) {
    for (const char* ext : {".jpg", ".png"}) {
        const std::string want = (folder ? std::string("cover") : stem) + ext;
        for (const auto& n : names) {
            if (n[0] != '.' && EqualsNoCase(n, want)) return n;
        }
    }
    return {};
}

static void Put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
static uint32_t Get32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }

std::vector<uint8_t> EncodeCover(uint16_t w, uint16_t h, const CoverKey& key, const uint8_t* pixels) {
    std::vector<uint8_t> v = {'A', 'C', 'V', '1', uint8_t(w), uint8_t(w >> 8), uint8_t(h), uint8_t(h >> 8)};
    Put32(v, key.size);
    Put32(v, key.mtime);
    v.insert(v.end(), pixels, pixels + size_t(w) * h);
    return v;
}

bool ParseCover(const uint8_t* data, size_t len, const CoverKey& key, uint16_t& w, uint16_t& h, const uint8_t*& pixels) {
    if (len < 16 || memcmp(data, "ACV1", 4) != 0) return false;
    w = uint16_t(data[4] | (data[5] << 8));
    h = uint16_t(data[6] | (data[7] << 8));
    if (w == 0 || h == 0 || w > 1024 || h > 1024 || len != 16 + size_t(w) * h) return false;
    if (Get32(data + 8) != key.size || Get32(data + 12) != key.mtime) return false;
    pixels = data + 16;
    return true;
}

}  // namespace audiobook
