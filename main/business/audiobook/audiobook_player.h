#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "audiobook_core.h"

// 有聲書播放：SD /metalio/e-ink/audiobooks/ 下，一個資料夾一本書（章節檔依自然排序），根目錄單一音檔也算一本。
// 支援 M4B／M4A（AAC-LC）、MP3、WAV（16-bit PCM），同一本書可混放。常駐一個播放工作任務，閒置時阻塞不耗 CPU；
// 所有函式非阻塞，可在 UI 執行緒呼叫（ScanLibrary 除外）。
namespace Audiobook {

#define AUDIOBOOK_ROOT_TEXT "/metalio/e-ink/audiobooks/"  // 給使用者看的路徑

/** @brief 掃描書庫（阻塞讀 SD，須在背景任務呼叫）；error 非空表示讀不到資料夾 */
std::vector<audiobook::BookEntry> ScanLibrary(std::string& error);

/** @brief 刪除一本書（資料夾整個刪、單檔連同同名封面），含進度與封面快取；正在播放就先關檔。阻塞，須在背景任務呼叫 */
bool Delete(const audiobook::BookEntry& book);

/**
 * @brief 刪除資料夾書內的一個章節檔；正在播放就先關檔。進度改到下一檔開頭（刪最後一檔則前一檔）。
 * 只剩一檔或單檔書回 false（請刪整本）。成功時從 book.tracks 移除該檔。阻塞，須在背景任務呼叫
 */
bool DeleteTrack(audiobook::BookEntry& book, size_t index);

struct Status {
    bool loaded = false;        // 已選書
    bool playing = false;       // 想要播放（含開檔、等音訊通道）
    std::string title;          // 書名
    std::string path;           // 書的完整路徑，比對用
    std::string cover;          // 封面圖路徑，沒有為空
    bool folder = false;
    int track = 0;              // 目前章節檔，0 起算
    int track_count = 0;
    std::string track_name;     // 章節檔名
    int chapter = -1;           // 檔內章節索引，-1 表示該檔沒有章節資訊
    int chapter_count = 0;
    std::string chapter_title;  // 檔內章節標題
    uint64_t pos_ms = 0;        // 章節檔內位置
    uint64_t dur_ms = 0;        // 章節檔長度，0 表示尚未開檔
    std::string error;          // 最近一次錯誤，空字串表示沒有
    bool stream = false;        // 正在（或剛才）播 server 串流；書名在 title、章名在 track_name
    bool streaming = false;     // 串流連線仍在（停止後為 false）
    uint64_t played_bytes = 0;  // 串流已送進 DAC 的 MP3 位元組
    std::string stream_url;     // 目前（或剛才）串流的 URL；閱讀畫面跟讀用它問 server 念到哪
};

/** @brief 選書並開始播放；同一本書只會恢復播放。從 sidecar 讀進度續播 */
void Open(const audiobook::BookEntry& book);

/** @brief 播放／暫停；暫停時寫入進度 */
void SetPlaying(bool playing);

/** @brief 章節檔內前後跳 seconds 秒（負數往回） */
void Seek(int seconds);

/** @brief 上一章／下一章：有檔內章節就在章節間移動，否則切換章節檔 */
void Chapter(int delta);

/** @brief 從第一章開頭播放 */
void Restart();

/** @brief 待機流程在關閉 SD 准入前呼叫：暫停、關檔並存進度，最多等 timeout_ms；逾時回 false */
bool PrepareStandby(uint32_t timeout_ms);

Status GetStatus();

/** @brief 播 server 書庫串流（L2）：卸下目前的書；已在播別的串流就先停（reason=switch）。非阻塞 */
void OpenStream(const std::string& url, const std::string& title, const std::string& chapter);

/**
 * @brief 離線退回播放（P3）後還沒讓 server 取回的位置；server 在「繼續念」前經 self.book.status 讀走。
 * 第一次呼叫會讀 SD，請勿在 UI 執行緒呼叫
 */
bool PendingOffline(audiobook::StreamMark& mark);

/**
 * @brief 對話等系統音訊接手前呼叫：停播（串流回報 server reason=preempt，之後可續念），
 * 等串流連線與解碼資源真的釋放再回來，最多等 timeout_ms；逾時回 false。阻塞，勿在 UI 執行緒呼叫
 */
bool YieldAudio(uint32_t timeout_ms);

/** @brief 停止串流並回報 server（reason=pause），最多等 wait_ms 讓播放任務收尾；回傳最終已播位元組，沒在串流回 false */
bool StopStream(uint32_t wait_ms, uint64_t& played_bytes);

}  // namespace Audiobook
