#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// 有聲書純邏輯（不依賴 ESP-IDF，可在主機上測試）：自然排序、書庫上限、進度 sidecar、降取樣。
namespace audiobook {

inline constexpr size_t kMaxBooks = 64;          // 書庫最多幾本
inline constexpr size_t kMaxTotalTracks = 512;   // 全部書加總軌數
inline constexpr size_t kMaxTracksPerBook = 256; // 每本最多軌數

/** @brief 自然排序：數字段依數值比較（2 在 10 前面），其餘不分大小寫 */
bool NaturalLess(const std::string& a, const std::string& b);

/** @brief 支援的音檔：.m4a／.m4b／.mp3／.wav（不分大小寫），隱藏檔不算 */
bool IsAudioFile(const std::string& name);

struct BookEntry {
    std::string title;                // 資料夾名或去副檔名的檔名
    std::string path;                 // 完整路徑
    bool folder = false;
    std::vector<std::string> tracks;  // 章節檔名（資料夾內）；單檔書為該檔名
    std::string cover;                // 封面圖完整路徑（.jpg／.png），沒有則為空
};

/**
 * @brief 在同一層檔名清單中找封面：資料夾書找 cover.jpg／cover.png；單檔書找同檔名 stem 的 .jpg／.png
 * @return 清單中的實際檔名（保留原大小寫），找不到回空字串；jpg 優先於 png
 */
std::string FindCoverName(const std::string& stem, bool folder, const std::vector<std::string>& names);

/** @brief 封面快取（SD sidecar）對應的來源檔版本；來源檔大小或修改時間變了就視為過期 */
struct CoverKey {
    uint32_t size = 0;
    uint32_t mtime = 0;
};

/** @brief 快取檔：16 位元組檔頭（"ACV1"、寬、高、來源大小、來源 mtime）＋ L8 像素 */
std::vector<uint8_t> EncodeCover(uint16_t w, uint16_t h, const CoverKey& key, const uint8_t* pixels);

/** @brief 驗證快取檔長度、版本與來源版本，通過才回 true 並給出像素位置 */
bool ParseCover(const uint8_t* data, size_t len, const CoverKey& key, uint16_t& w, uint16_t& h, const uint8_t*& pixels);

/** @brief 書與章節依自然排序，套用每本 256 軌、總 512 軌、64 本上限；放不下的書整本略過 */
void ApplyLimits(std::vector<BookEntry>& books);

/** @brief sidecar 路徑：書的完整路徑加 ".progress"（資料夾書放在資料夾旁） */
std::string ProgressPath(const std::string& book_path);

struct Progress {
    std::string file;   // 播放中的章節檔名，對不到時改用 track
    uint32_t track = 0; // 章節索引
    uint64_t ms = 0;    // 章節內毫秒
};

/** @brief 文字格式：v=1、track=、ms=、file= 各一行 */
std::string FormatProgress(const Progress& p);

/** @brief 解析 sidecar；版本不符或缺欄位回 false */
bool ParseProgress(const std::string& text, Progress& out);

/** @brief 依檔名還原章節索引；檔名找不到時沿用 track（超出範圍回 0 並清除毫秒） */
void ResolveProgress(const std::vector<std::string>& tracks, Progress& p);

/**
 * @brief 關螢幕模式的下一個狀態
 * @param active 目前是否在關螢幕模式
 * @param playing 有聲書是否播放中
 * @param power_key true＝電源鍵短按（切換，只有播放中才能進入）；false＝週期檢查（播放停止就退出）
 */
inline bool NextScreenOff(bool active, bool playing, bool power_key) {
    return power_key ? !active && playing : active && playing;
}

/** @brief 交錯 PCM 轉單聲道並換取樣率：降頻用區間平均（簡易抗混疊），升頻用線性內插 */
class Resampler {
public:
    void Configure(uint32_t in_rate, uint8_t channels, uint32_t out_rate);
    void Reset();
    /** @brief 附加輸出到 out；frames 為每聲道樣本數 */
    void Push(const int16_t* in, size_t frames, std::vector<int16_t>& out);

private:
    uint32_t in_ = 1, out_ = 1;
    uint8_t ch_ = 1;
    uint32_t phase_ = 0;
    int32_t sum_ = 0, count_ = 0;
    int16_t prev_ = 0;
};

}  // namespace audiobook
