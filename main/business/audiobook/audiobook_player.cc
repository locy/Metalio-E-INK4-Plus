#include "audiobook_player.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <memory>
#include <optional>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_aac_dec.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/ringbuf.h>
#include <freertos/task.h>
#include "boards/common/audio/audio_codec.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "audiobook_cover.h"
#include "http_mp3_source.h"
#include "m4a_demux.h"
#include "pcm_source.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/power/power_lifecycle.h"
#include "sysmgmt/tasks/task_executor.h"

namespace Audiobook {
namespace {

using audiobook::BookEntry;
using audiobook::Progress;

constexpr const char* TAG = "Audiobook";
constexpr const char* kRoot = SD_APP_ROOT "/audiobooks";
constexpr uint32_t kStackBytes = 32 * 1024;
constexpr int64_t kSaveIntervalUs = 30LL * 1000 * 1000;  // 播放中定期存進度
constexpr uint64_t kChapterRewindMs = 3000;              // 章節開頭幾秒內按上一章才跳到前一章
constexpr int kMaxDecodeErrors = 50;                     // 連續解碼失敗上限，超過視為檔案損毀
constexpr int kSaveAttempts = 3;
constexpr int64_t kStreamAcquireWaitUs = 60LL * 1000 * 1000;  // 串流等對話歸還音訊的上限
constexpr const char* kMarkPath = SD_APP_ROOT "/audiobooks/.stream.progress";  // 串流最後已知位置（隱藏檔，掃描會略過）
constexpr uint64_t kOfflineRewindMs = 2000;  // 離線改播 SD 檔時往回退一點，比例換算有誤差
constexpr uint32_t kPipeMs = 3000;           // 串流 PCM 緩衝長度（PSRAM）

struct StreamReq {
    std::string url, title, chapter;
};

// UI 下的指令與工作任務發布的狀態，全部經 mu 保護
struct Shared {
    std::mutex mu;
    std::optional<BookEntry> open;  // 待切換的書
    bool want_play = false;
    int64_t seek_ms = 0;            // 累積的相對跳轉
    int chapter = 0;                // 累積的章節移動
    bool restart = false;
    bool standby_req = false;       // 待機流程要求：關 SD 前先暫停、關檔、存進度
    bool standby_done = false;
    std::string unload_path;        // 刪書前要求：這本若正載入就先關檔卸載
    bool unload_done = false;
    std::optional<StreamReq> stream_open;  // 待開始的 server 串流
    bool stream_stop = false;              // 要求停止串流（reason=pause）
    bool yield_req = false;                // 對話接手音訊前：停播並收掉串流連線（reason=preempt）
    bool yield_done = false;
    Status status;
    audiobook::StreamMark mark;            // 串流最後已知位置（P3），SD 讀寫在 mu 外
};

Shared g;
TaskHandle_t g_task = nullptr;
int g_owner_token;  // 本地播放擁有者身分，只取位址

void Wake() {
    if (g_task) xTaskNotifyGive(g_task);
}

std::string BaseName(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool ReadText(const std::string& path, std::string& out, size_t limit) {
    out.clear();
    SdAccessTransaction access;
    if (!access) return false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[256];
    size_t n = 0;
    while (out.size() < limit && (n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

// 原子寫入後讀回比對，不一致就重試
bool SaveProgress(const std::string& book_path, const Progress& p) {
    const std::string path = audiobook::ProgressPath(book_path);
    const std::string text = audiobook::FormatProgress(p);
    for (int attempt = 1; attempt <= kSaveAttempts; ++attempt) {
        std::string back;
        if (WriteFileAtomic(path.c_str(), reinterpret_cast<const uint8_t*>(text.data()), text.size()) &&
            ReadText(path, back, text.size() + 1) && back == text) {
            return true;
        }
        ESP_LOGW(TAG, "operation=save_progress result=retry attempt=%d", attempt);
        vTaskDelay(pdMS_TO_TICKS(50 * attempt));
    }
    ESP_LOGE(TAG, "operation=save_progress result=failed");
    return false;
}

std::once_flag g_mark_once;

// 開機後第一次用到才從 SD 讀串流位置；播放任務與 MCP 狀態查詢都可能先到
void LoadMarkOnce() {
    std::call_once(g_mark_once, [] {
        std::string text;
        audiobook::StreamMark m;
        if (ReadText(kMarkPath, text, 2048) && audiobook::ParseStreamMark(text, m)) {
            std::lock_guard<std::mutex> lock(g.mu);
            g.mark = std::move(m);
        }
    });
}

void SaveMark(const audiobook::StreamMark& m) {
    LoadMarkOnce();  // 先讀過，之後的懶載入才不會蓋掉這次寫的
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.mark = m;
    }
    const std::string text = audiobook::FormatStreamMark(m);
    const bool ok = WriteFileAtomic(kMarkPath, reinterpret_cast<const uint8_t*>(text.data()), text.size());
    ESP_LOGI(TAG, "operation=save_mark result=%s chapter=%d ratio=%u pending=%d", ok ? "ok" : "failed", m.number,
             static_cast<unsigned>(m.ratio), m.pending ? 1 : 0);
}

Progress LoadProgress(const BookEntry& book) {
    Progress p;
    std::string text;
    if (ReadText(audiobook::ProgressPath(book.path), text, 1024) && !audiobook::ParseProgress(text, p)) p = {};
    audiobook::ResolveProgress(book.tracks, p);
    return p;
}

bool FileRead(void* ctx, uint64_t pos, void* dst, size_t len) {
    auto* f = static_cast<FILE*>(ctx);
    return pos <= LONG_MAX && std::fseek(f, static_cast<long>(pos), SEEK_SET) == 0 && std::fread(dst, 1, len, f) == len;
}

// 串流送音：播放任務解碼後先進 PSRAM 環形緩衝，獨立送音任務寫 DAC（I2S DMA 只墊約 0.1 秒）。
// 跟讀翻頁 raster、TLS 等短暫搶 CPU／PSRAM 時，解碼慢一點有 3 秒緩衝墊著，不會立刻斷音；
// 緩衝在播放中被放空（聽得到的斷音）時 underrun 計數 +1 並記 log，實機驗收看這個。
class PcmPipe {
public:
    /**
     * @brief 依輸出取樣率建緩衝與送音任務（常駐，成功一次就不再建）。
     * 建不起來（任務 TCB 在 internal，貼 floor 時會被擋）就退回 2.0.127 的直接寫 DAC，不停播；下次串流再試
     */
    void Ensure(uint32_t rate) {
        if (rb_) return;
        const size_t bytes = (size_t(rate) * kPipeMs / 1000 * sizeof(int16_t)) & ~size_t(3);
        rb_ = xRingbufferCreateWithCaps(bytes, RINGBUF_TYPE_BYTEBUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        // ab_out 只寫 I2S（WriteLocalPlayback），不碰 flash／NVS，stack 可放 PSRAM
        // floor 是給 internal stack 的任務留的；ab_out 的 stack 在 PSRAM，internal 只吃一個 TCB（約 400 B）。
        // 串流開播時 internal 常貼著 floor（Wi-Fi RX pbuf），被擋就沒緩衝、翻頁斷音（2.0.130 實機），
        // 所以 internal 還有 32 KB 以上就建。ponytail: 只放寬這一個常駐任務，其他任務照 floor
        if (rb_ && FirmwareCreateTaskWithFloor(Feed, "ab_out", 6 * 1024, this, configMAX_PRIORITIES - 2, nullptr,
                                               tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                               32 * 1024) == pdPASS) {
            return;
        }
        if (rb_) vRingbufferDeleteWithCaps(rb_);
        rb_ = nullptr;
        ESP_LOGW(TAG, "operation=stream_out result=direct reason=pipe_unavailable");
    }
    /** @brief 送進緩衝；滿了就等送音任務消化（用 DAC 速率控制解碼節奏）。false＝音訊被系統接手 */
    bool Push(std::vector<int16_t>& pcm) {
        if (!active_.load()) {  // Flush 後第一筆：新串流，計數歸零
            pushed_ = 0;
            written_.store(0);
            underruns_.store(0);
            lost_.store(false);
            armed_.store(false);
            draining_.store(false);
            active_.store(true);
        }
        if (lost_.load()) return false;
        if (!rb_) {  // 直接寫 DAC（無緩衝）
            if (!AudioRuntime::GetInstance().WriteLocalPlayback(&g_owner_token, pcm)) return false;
            pushed_ += pcm.size();
            written_.fetch_add(pcm.size());
            return true;
        }
        if (xRingbufferSend(rb_, pcm.data(), pcm.size() * sizeof(int16_t), pdMS_TO_TICKS(kPipeMs + 1000)) != pdTRUE) {
            return false;  // 送音任務卡住超過緩衝長度，當成音訊被接手
        }
        pushed_ += pcm.size();
        return !lost_.load();
    }
    /** @brief 收掉這段播放：drain＝等緩衝播完（念完最後一句），否則丟棄。返回後不再寫 DAC，才能歸還音訊 */
    void Flush(bool drain) {
        if (!active_.load()) return;
        if (!rb_) {  // 直接寫 DAC 模式：沒有緩衝可等
            active_.store(false);
            return;
        }
        if (drain) {
            draining_.store(true);
            const int64_t deadline = esp_timer_get_time() + int64_t(kPipeMs + 1000) * 1000;
            while (!lost_.load() && written_.load() < pushed_ && esp_timer_get_time() < deadline) {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
        }
        active_.store(false);
        size_t n = 0;
        while (void* p = xRingbufferReceiveUpTo(rb_, &n, 0, SIZE_MAX)) vRingbufferReturnItem(rb_, p);
        // 等送音任務跑完目前這一輪（手上那塊寫完或丟掉；之後 active_=false 不會再寫）。
        // 不能等 busy_ 變 false：Feed 等下一塊時也算忙，幾乎一直是 true，舊寫法又因 100 Hz tick 下
        // pdMS_TO_TICKS(5)=0 變成空轉，2.0.130 實機在串流中開對話時卡死 CPU0（task_wdt）。
        const uint32_t loop = loops_.load();
        const int64_t until = esp_timer_get_time() + 300 * 1000;
        while (busy_.load() && loops_.load() == loop && esp_timer_get_time() < until) vTaskDelay(1);
    }
    uint64_t Pushed() const { return pushed_; }
    uint64_t Written() const { return written_.load(); }
    unsigned Underruns() const { return underruns_.load(); }

private:
    static void Feed(void* arg) {
        auto& self = *static_cast<PcmPipe*>(arg);
        std::vector<int16_t> pcm;
        int64_t last_log = 0;
        for (;;) {
            self.busy_.store(true);  // 等待期間也算忙：Flush 要等這輪結束，避免丟棄後又寫一塊
            size_t n = 0;
            auto* p = static_cast<int16_t*>(xRingbufferReceiveUpTo(self.rb_, &n, pdMS_TO_TICKS(20), 1024));
            if (!p) {
                if (self.active_.load() && self.armed_.exchange(false) && !self.draining_.load()) {
                    const unsigned count = self.underruns_.fetch_add(1) + 1;
                    const int64_t now = esp_timer_get_time();
                    if (now - last_log > 1000000) {
                        last_log = now;
                        ESP_LOGW(TAG, "operation=stream_out result=underrun count=%u", count);
                    }
                }
                self.busy_.store(false);
                self.loops_.fetch_add(1);
                continue;
            }
            pcm.assign(p, p + n / sizeof(int16_t));
            vRingbufferReturnItem(self.rb_, p);
            if (self.active_.load() && !self.lost_.load()) {
                if (AudioRuntime::GetInstance().WriteLocalPlayback(&g_owner_token, pcm)) {
                    self.written_.fetch_add(pcm.size());
                    self.armed_.store(true);
                } else {
                    self.lost_.store(true);
                }
            }
            self.busy_.store(false);
            self.loops_.fetch_add(1);
        }
    }

    RingbufHandle_t rb_ = nullptr;
    uint64_t pushed_ = 0;                // 只有播放任務讀寫
    std::atomic<uint64_t> written_{0};  // 已寫進 DAC 的樣本數
    std::atomic<unsigned> underruns_{0};
    std::atomic<bool> active_{false}, lost_{false}, busy_{false}, armed_{false}, draining_{false};
    std::atomic<uint32_t> loops_{0};     // Feed 每跑完一輪 +1，Flush 用來確認這輪已結束
};

// 本地播放通道；比照 AppAudioOutput：codec 啟動會讀 NVS，須在 Audio 網域（內部 RAM 堆疊）執行
class Output {
public:
    ~Output() { Release(); }
    bool Acquire() {
        if (acquired_) return true;
        std::atomic<int> result{0};
        const bool queued = TaskExecutor::Schedule(
            [&result] {
                bool ok = false;
                try {
                    ok = AudioRuntime::GetInstance().AcquireLocalPlayback(&g_owner_token);
                } catch (...) {
                    AudioRuntime::GetInstance().ReleaseLocalPlayback(&g_owner_token);
                    ESP_LOGE(TAG, "operation=acquire result=exception");
                }
                result.store(ok ? 1 : -1);
            },
            TaskDomain::Audio);
        if (!queued) return false;
        // 投遞成功就必須等回呼結束，result 在本堆疊上
        while (result.load() == 0) vTaskDelay(pdMS_TO_TICKS(10));
        if (result.load() != 1) return false;
        acquired_ = true;
        power_.emplace(PowerNeed::LocalPlayback);
        awake_.emplace(PowerNeed::StandbyInhibit);  // 播放中不因無操作進待機
        return true;
    }
    void Release() {
        if (acquired_) AudioRuntime::GetInstance().ReleaseLocalPlayback(&g_owner_token);
        acquired_ = false;
        power_.reset();
        awake_.reset();
    }
    bool Acquired() const { return acquired_; }

private:
    bool acquired_ = false;
    std::optional<PowerNeedHold> power_;
    std::optional<PowerNeedHold> awake_;
};

std::unique_ptr<audiobook::PcmSource> MakeSourceFor(const std::string& path) {
    if (path.size() < 4) return nullptr;
    const char* ext = path.c_str() + path.size() - 4;
    if (strcasecmp(ext, ".mp3") == 0) return audiobook::MakeMp3Source();
    if (strcasecmp(ext, ".wav") == 0) return audiobook::MakeWavSource();
    return nullptr;  // m4a／m4b 走 MP4 拆檔＋AAC
}

// 一個章節檔：（MP4 拆檔＋AAC 解碼）或（MP3／WAV 來源）→ 同一條重取樣管線轉 16 kHz 單聲道
class Track {
public:
    ~Track() { Close(); }

    bool Open(const std::string& path, uint32_t out_rate, std::string& error) {
        Close();
        {
            SdAccessTransaction access;
            if (!access) {
                error = "SD 卡忙碌";
                return false;
            }
            file_ = std::fopen(path.c_str(), "rb");
        }
        struct stat info {};
        if (!file_ || fstat(fileno(file_), &info) != 0 || info.st_size <= 0) {
            error = "無法開啟 " + BaseName(path);
            Close();
            return false;
        }
        std::setvbuf(file_, nullptr, _IOFBF, 8192);
        src_ = MakeSourceFor(path);
        if (src_) {
            if (!src_->Open(FileRead, file_, static_cast<uint64_t>(info.st_size))) {
                error = BaseName(path) + "：" + src_->Error();
                Close();
                return false;
            }
            resampler_.Configure(src_->SampleRate(), src_->Channels(), out_rate);
            return true;
        }
        if (!demux_.Open(FileRead, file_, static_cast<uint64_t>(info.st_size))) {
            error = BaseName(path) + "：" + demux_.Error();
            Close();
            return false;
        }
        esp_aac_dec_cfg_t cfg = {};
        cfg.sample_rate = static_cast<int32_t>(demux_.SampleRate());
        cfg.channel = demux_.Channels();
        cfg.bits_per_sample = 16;
        cfg.no_adts_header = true;
        cfg.aac_plus_enable = false;
        if (esp_aac_dec_open(&cfg, sizeof(cfg), &decoder_) != ESP_AUDIO_ERR_OK || !decoder_) {
            error = "AAC 解碼器無法啟動";
            decoder_ = nullptr;
            Close();
            return false;
        }
        resampler_.Configure(demux_.SampleRate(), demux_.Channels(), out_rate);
        pcm_.resize(4096);
        return true;
    }

    void Close() {
        if (decoder_) esp_aac_dec_close(decoder_);
        decoder_ = nullptr;
        src_.reset();
        if (file_) std::fclose(file_);
        file_ = nullptr;
    }

    bool IsOpen() const { return file_ != nullptr; }

    uint64_t SeekMs(uint64_t ms) {
        const uint64_t at = src_ ? src_->SeekMs(ms) : demux_.SeekMs(ms);
        if (decoder_) esp_aac_dec_reset(decoder_);
        resampler_.Reset();
        return at;
    }

    /** @brief 解一幀並把 16 kHz 單聲道 PCM 放進 out；檔尾回 0，失敗回 -1 */
    int Decode(std::vector<int16_t>& out) {
        out.clear();
        if (src_) {
            const int n = src_->Next(raw_);
            if (n <= 0) return n;
            resampler_.Push(raw_.data(), raw_.size() / src_->Channels(), out);
            return 1;
        }
        for (int errors = 0; errors < kMaxDecodeErrors; ++errors) {
            const int n = demux_.Next(frame_);
            if (n <= 0) return n;
            esp_audio_dec_in_raw_t raw = {frame_.data(), static_cast<uint32_t>(n), 0, {}};
            esp_audio_dec_out_frame_t pcm = {reinterpret_cast<uint8_t*>(pcm_.data()),
                                             static_cast<uint32_t>(pcm_.size() * 2), 0, 0};
            esp_audio_dec_info_t info = {};
            esp_audio_err_t ret = esp_aac_dec_decode(decoder_, &raw, &pcm, &info);
            if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && pcm.needed_size > pcm.len) {
                pcm_.resize((pcm.needed_size + 1) / 2);
                pcm.buffer = reinterpret_cast<uint8_t*>(pcm_.data());
                pcm.len = static_cast<uint32_t>(pcm_.size() * 2);
                raw.consumed = 0;
                ret = esp_aac_dec_decode(decoder_, &raw, &pcm, &info);
            }
            if (ret != ESP_AUDIO_ERR_OK) continue;  // 壞幀跳過
            const uint8_t ch = info.channel ? info.channel : demux_.Channels();
            if (ch != demux_.Channels() || (info.sample_rate && info.sample_rate != demux_.SampleRate())) {
                return -1;  // 串流參數中途改變：第一階段不支援
            }
            resampler_.Push(pcm_.data(), pcm.decoded_size / 2 / ch, out);
            return 1;
        }
        return -1;
    }

    uint64_t PositionMs() const { return src_ ? src_->PositionMs() : demux_.PositionMs(); }
    uint64_t DurationMs() const { return src_ ? src_->DurationMs() : demux_.DurationMs(); }
    const std::vector<audiobook::Chapter>& Chapters() const {
        static const std::vector<audiobook::Chapter> kNone;  // MP3／WAV 沒有檔內章節
        return src_ ? kNone : demux_.Chapters();
    }

private:
    FILE* file_ = nullptr;
    audiobook::M4aDemux demux_;
    std::unique_ptr<audiobook::PcmSource> src_;  // MP3／WAV；M4A 時為空
    std::vector<int16_t> raw_;
    void* decoder_ = nullptr;
    audiobook::Resampler resampler_;
    std::vector<uint8_t> frame_;
    std::vector<int16_t> pcm_;
};

int ChapterIndex(const std::vector<audiobook::Chapter>& chapters, uint64_t ms) {
    int idx = -1;
    for (size_t i = 0; i < chapters.size() && chapters[i].start_ms <= ms; ++i) idx = static_cast<int>(i);
    return idx;
}

class Worker {
public:
    void Run() {
        for (;;) {
            ulTaskNotifyTake(pdTRUE, playing_ ? 0 : portMAX_DELAY);
            Step();
        }
    }

private:
    void Step() {
        std::optional<BookEntry> next;
        int64_t seek = 0;
        int chapter = 0;
        bool restart = false;
        bool prepare_standby = false;
        std::string unload;
        std::optional<StreamReq> stream_open;
        bool stream_stop = false;
        bool yield = false;
        {
            std::lock_guard<std::mutex> lock(g.mu);
            stream_open.swap(g.stream_open);
            std::swap(stream_stop, g.stream_stop);
            std::swap(yield, g.yield_req);
            std::swap(prepare_standby, g.standby_req);
            unload.swap(g.unload_path);
            next.swap(g.open);
            playing_ = g.want_play;
            std::swap(seek, g.seek_ms);
            std::swap(chapter, g.chapter);
            std::swap(restart, g.restart);
        }
        if (!unload.empty()) {
            if (next && next->path == unload) next.reset();
            if (book_ && book_->path == unload) {
                Idle();
                track_.Close();
                book_.reset();
                offline_title_.clear();
                playing_ = false;
                error_.clear();
                std::lock_guard<std::mutex> lock(g.mu);
                g.want_play = false;
            }
            Publish();
            std::lock_guard<std::mutex> lock(g.mu);
            g.unload_done = true;
        }
        if (stream_ && (stream_stop || stream_open || next)) EndStream(stream_stop ? "pause" : "switch");
        if (yield) {
            // 串流的 TCP 接收視窗佔著約 20 KB internal／DMA（Wi-Fi pbuf），要在 audio_input 建立前關掉 socket
            if (stream_ || output_.Acquired()) Stop("音訊被系統佔用，已暫停");
            if (stream_) EndStream("preempt");
            Idle();
            std::lock_guard<std::mutex> lock(g.mu);
            g.yield_done = true;
        }
        if (stream_open) {
            Idle();
            track_.Close();
            book_.reset();  // 串流期間不保留本地書；要聽回去從書庫再開
            offline_title_.clear();
            error_.clear();
            last_.reset();
            ClearPendingMark();  // server 開新串流前已取回離線位置（或不需要），不能再被拿去覆蓋進度
            stream_ = std::make_unique<Stream>();
            stream_->req = std::move(*stream_open);
            Publish();
        }
        if (prepare_standby) {
            if (stream_) EndStream("pause");
            // SD 仍准入：先關檔存進度，之後的待機判斷就不會在 SD 關閉後才存而失敗
            {
                // 待切換的書與尚未套用的跳轉放回去，醒來後照常處理
                std::lock_guard<std::mutex> lock(g.mu);
                if (next && !g.open) g.open.swap(next);
                g.seek_ms += seek;
                g.chapter += chapter;
                g.restart = g.restart || restart;
            }
            Idle();
            if (playing_) Stop("待機中已暫停");
            Publish();
            std::lock_guard<std::mutex> lock(g.mu);
            g.standby_done = true;
            return;
        }
        if (next) Load(std::move(*next));
        if (stream_) {
            StepStream();
            return;
        }
        if (!book_) {
            if (playing_ && last_) {
                ResumeStream();  // 播放頁按「播放」：用用過的 sid 向 server 換新串流（契約 v2）
            } else if (playing_) {
                Stop(nullptr);  // 否則 playing_ 會讓 Run 空轉
            }
            return;
        }
        if (restart) Jump(0, 0);
        if (chapter) MoveChapter(chapter);
        if (seek) {
            const int64_t target = std::max<int64_t>(0, static_cast<int64_t>(Position()) + seek);
            Jump(progress_.track, static_cast<uint64_t>(target));
        }

        const bool blocked =
            PowerLifecycleIsStandby() || PowerLifecycleIsStandbyResuming() || SdAccessIsQuiescing();
        if (!playing_ || blocked) {
            Idle();
            if (blocked && playing_) Stop("待機中已暫停");
            Publish();
            return;
        }
        if (!track_.IsOpen() && !OpenTrack()) return;
        if (!output_.Acquired() && !AcquireOutput()) return;

        const int n = track_.Decode(pcm_);
        if (n == 0) {
            NextTrack();
            return;
        }
        if (n < 0) {
            Stop("檔案損毀，無法繼續播放");
            Idle();
            return;
        }
        progress_.ms = track_.PositionMs();
        if (!pcm_.empty() && !AudioRuntime::GetInstance().WriteLocalPlayback(&g_owner_token, pcm_)) {
            // 對話或其他系統音訊接手：第一階段直接暫停，不自動續播
            Stop("音訊被系統佔用，已暫停");
            Idle();
            return;
        }
        if (esp_timer_get_time() - last_save_ > kSaveIntervalUs) Save();
        if (esp_timer_get_time() - last_publish_ > 250 * 1000) Publish();
    }

    void Load(BookEntry book) {
        if (book_ && book_->path == book.path) return;  // 同一本：只恢復播放
        last_.reset();
        offline_title_.clear();
        Idle();
        track_.Close();
        book_ = std::move(book);
        dur_ms_ = 0;
        chapters_.clear();
        progress_ = LoadProgress(*book_);
        error_.clear();
        ESP_LOGI(TAG, "operation=open_book tracks=%u track=%u ms=%llu", static_cast<unsigned>(book_->tracks.size()),
                 static_cast<unsigned>(progress_.track), static_cast<unsigned long long>(progress_.ms));
        OpenTrack();  // 先開檔才知道長度與章節；失敗時錯誤已寫入狀態
        Publish();
    }

    std::string TrackPath(uint32_t track) const {
        return book_->folder ? book_->path + "/" + book_->tracks[track] : book_->path;
    }

    static uint32_t OutRate() {
        auto* codec = Board::GetInstance().GetAudioCodec();
        return codec ? static_cast<uint32_t>(codec->output_sample_rate()) : 16000;
    }

    // server 串流一幀：HTTP → MP3 解碼 → 重取樣 → 本地播放通道；played 只算已寫進 DAC 的幀
    void StepStream() {
        if (!playing_ || PowerLifecycleIsStandby() || PowerLifecycleIsStandbyResuming()) {
            if (playing_) Stop("待機中已暫停");
            EndStream("pause");
            return;
        }
        Stream& s = *stream_;
        // 語音選書時對話還在念回覆、佔著音訊：先等它歸還，再開 GET（server 才不會白白先合成）
        if (!output_.Acquired()) {
            if (!BluetoothAudio_ModeReady() || esp_timer_get_time() - s.since_us > kStreamAcquireWaitUs) {
                if (!AcquireOutput()) {  // 失敗原因已由 AcquireOutput 寫入狀態
                    EndStream("preempt");
                    return;
                }
            } else if (!output_.Acquire()) {
                vTaskDelay(pdMS_TO_TICKS(100));
                return;
            }
        }
        if (!s.src) {
            pipe_.Ensure(OutRate());  // 先建送音任務：HTTP 連線開了會吃掉 internal RAM
            s.src = std::make_unique<audiobook::HttpMp3Source>();
            std::string error;
            if (!s.src->Open(s.req.url, error)) {
                Stop(error.c_str());
                EndStream("error");
                return;
            }
            s.number = s.src->number();
            s.start_ratio = s.src->start_ratio();
            s.chars = s.src->chars();
        }
        const int n = s.src->Next(raw_);
        if (n == audiobook::Mp3Stream::kWait) return;  // 讀取每次最多卡 1 秒，不會空轉
        if (n == 0) {
            ESP_LOGI(TAG, "operation=stream result=end played_bytes=%llu", static_cast<unsigned long long>(s.played));
            Stop(nullptr);
            EndStream("end");
            return;
        }
        if (n < 0) {
            Stop("書庫串流中斷");
            EndStream("error");
            return;
        }
        const auto& st = s.src->Stream();
        if (st.SampleRate() != s.rate) {
            s.rate = st.SampleRate();
            s.resampler.Configure(s.rate, st.Channels(), OutRate());
        }
        pcm_.clear();
        s.resampler.Push(raw_.data(), raw_.size() / st.Channels(), pcm_);
        if (!pcm_.empty() && !pipe_.Push(pcm_)) {
            // 語音對話接手：暫停並回報 preempt；對話結束後由 server 重開新串流（契約 v2）
            Stop("音訊被系統佔用，已暫停");
            EndStream("preempt");
            return;
        }
        s.marks.push_back({pipe_.Pushed(), st.FrameEnd(), st.PositionMs()});
        UpdatePlayed(s);
        if (esp_timer_get_time() - last_publish_ > 250 * 1000) Publish();
    }

    // 失敗時停在暫停並顯示原因；成功就當新串流開始（先念章名、從被打斷那句接）
    void ResumeStream() {
        std::string url, title, chapter, error;
        bool offline = false;
        if (!audiobook::RequestStreamResume(last_->req.url, url, title, chapter, error, offline)) {
            if (offline) {
                OfflineFallback();
            } else {
                Stop(error.c_str());
            }
            return;
        }
        last_.reset();
        stream_ = std::make_unique<Stream>();
        stream_->req = StreamReq{std::move(url), std::move(title), std::move(chapter)};
        Publish();
    }

    // 收掉串流：歸還音訊、先發布最終位元組（StopStream 在等），關掉 GET 後才 POST stop；
    // 再把最後已知位置存到 SD（P3 離線退回用）：server 有回就用它的句子位置，送不出去就用位元組估算
    void EndStream(const char* reason) {
        pipe_.Flush(std::strcmp(reason, "end") == 0);  // 念完才收就播完緩衝，其餘丟棄，played 只算真正出聲的
        UpdatePlayed(*stream_);
        stream_->marks.clear();
        if (stream_->src || stream_->played) {
            ESP_LOGI(TAG, "operation=stream_out result=closed reason=%s underruns=%u", reason, pipe_.Underruns());
        }
        output_.Release();
        last_ = std::move(stream_);
        last_->src.reset();
        Publish();
        audiobook::StreamMark m;
        m.title = last_->req.title;
        m.chapter = last_->req.chapter;
        m.number = last_->number;
        if (!audiobook::PostStreamStop(last_->req.url, last_->played, reason, m)) {
            if (last_->number <= 0) return;  // 連 GET 都沒成功（或舊版 server），沒有可存的位置
            m.ratio = std::strcmp(reason, "end") == 0
                          ? audiobook::kRatioOne
                          : audiobook::EstimateRatio(last_->start_ratio, last_->chars, last_->played);
        }
        SaveMark(m);
    }

    void ClearPendingMark() {
        LoadMarkOnce();
        audiobook::StreamMark m;
        {
            std::lock_guard<std::mutex> lock(g.mu);
            if (!g.mark.pending) return;
            m = g.mark;
        }
        m.pending = false;
        SaveMark(m);
    }

    // P3：server 連不上時改播 SD 上 make audiobook 產生的同一本書（資料夾書、檔名「第NNN章 …」），定位到最後已知位置
    void OfflineFallback() {
        LoadMarkOnce();
        audiobook::StreamMark m;
        {
            std::lock_guard<std::mutex> lock(g.mu);
            m = g.mark;
        }
        if (!audiobook::SameBookTitle(m.title, last_->req.title)) {  // 位置檔不是這本（例如存檔失敗）：用串流起點
            m = {};
            m.title = last_->req.title;
            m.number = last_->number;
            m.ratio = last_->start_ratio;
        }
        std::string scan_error;
        auto books = Audiobook::ScanLibrary(scan_error);
        const auto it = std::find_if(books.begin(), books.end(), [&m](const BookEntry& b) {
            return b.folder && audiobook::SameBookTitle(m.title, b.title);
        });
        int track = it == books.end() ? -1 : audiobook::FindChapterTrack(it->tracks, m.number);
        ESP_LOGI(TAG, "operation=offline_fallback book=%d chapter=%d track=%d ratio=%u", it != books.end() ? 1 : 0,
                 m.number, track, static_cast<unsigned>(m.ratio));
        if (it == books.end() || m.number <= 0) {
            Stop("離線，找不到這本書的有聲書檔");
            return;
        }
        if (track < 0) {
            Stop(("離線，SD 上沒有第" + std::to_string(m.number) + "章的有聲書檔").c_str());
            return;
        }
        uint32_t ratio = m.ratio;
        if (ratio >= audiobook::kRatioOne && size_t(track) + 1 < it->tracks.size()) {  // 上一章已念完：從下一章開頭
            ++track;
            ratio = 0;
        }
        Load(std::move(*it));  // 也會清掉 last_：之後播放頁就是這本 SD 書，回到線上也不自動切回串流
        Jump(static_cast<uint32_t>(track), 0);
        if (!track_.IsOpen()) return;  // 開檔失敗，原因已在狀態
        if (dur_ms_) Jump(static_cast<uint32_t>(track), audiobook::RatioToMs(ratio, dur_ms_, kOfflineRewindMs));
        offline_title_ = m.title;
    }

    bool OpenTrack() {
        const uint32_t rate = OutRate();
        std::string error;
        if (!track_.Open(TrackPath(progress_.track), rate, error)) {
            Stop(error.c_str());
            return false;
        }
        progress_.file = book_->tracks[progress_.track];
        dur_ms_ = track_.DurationMs();
        chapters_ = track_.Chapters();  // 暫停關檔後仍要顯示與切換章節
        if (progress_.ms) progress_.ms = track_.SeekMs(progress_.ms);
        Publish();
        return true;
    }

    bool AcquireOutput() {
        if (!BluetoothAudio_ModeReady()) {
            BluetoothAudio_RequestModeInit();
            if (!BluetoothAudio_WaitModeReady(kBluetoothAudioInitWaitMs, [] {
                    std::lock_guard<std::mutex> lock(g.mu);
                    return g.want_play;
                })) {
                Stop("音訊模組尚未就緒");
                return false;
            }
        }
        // 前一個使用者可能還在歸還硬件，給半秒收尾
        const int64_t until = esp_timer_get_time() + 500 * 1000;
        while (!output_.Acquire()) {
            if (esp_timer_get_time() >= until) {
                Stop("音訊通道忙碌（對話中？）");
                return false;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        error_.clear();
        last_save_ = esp_timer_get_time();
        return true;
    }

    uint64_t Position() const { return track_.IsOpen() ? track_.PositionMs() : progress_.ms; }

    // 跳到指定章節檔的毫秒位置
    void Jump(uint32_t track, uint64_t ms) {
        if (track >= book_->tracks.size()) return;
        if (track != progress_.track || !track_.IsOpen()) {
            track_.Close();
            if (track != progress_.track) {
                dur_ms_ = 0;
                chapters_.clear();
            }
            progress_.track = track;
            progress_.ms = ms;
            OpenTrack();
        } else {
            progress_.ms = track_.SeekMs(ms);
        }
        Publish();
    }

    void MoveChapter(int delta) {
        if (!track_.IsOpen() && !OpenTrack()) return;
        const auto& chapters = chapters_;
        const uint64_t pos = Position();
        const int idx = ChapterIndex(chapters, pos);
        const uint32_t track = progress_.track;
        if (delta > 0) {
            if (idx + 1 < static_cast<int>(chapters.size())) {
                Jump(track, chapters[idx + 1].start_ms);
            } else if (track + 1 < book_->tracks.size()) {
                Jump(track + 1, 0);
            }
            return;
        }
        if (idx >= 0 && pos > chapters[idx].start_ms + kChapterRewindMs) {
            Jump(track, chapters[idx].start_ms);
        } else if (idx > 0) {
            Jump(track, chapters[idx - 1].start_ms);
        } else if (pos > kChapterRewindMs || track == 0) {
            Jump(track, 0);
        } else {
            Jump(track - 1, 0);
        }
    }

    void NextTrack() {
        if (progress_.track + 1 < book_->tracks.size()) {
            Jump(progress_.track + 1, 0);
            return;
        }
        // 整本播完：下次從頭
        ESP_LOGI(TAG, "operation=finish_book");
        track_.Close();
        progress_ = {book_->tracks[0], 0, 0};
        Stop(nullptr);
        Idle();
        Save();
    }

    // 暫停時歸還音訊、關檔並存進度
    void Idle() {
        if (!output_.Acquired() && !track_.IsOpen()) return;
        progress_.ms = Position();
        output_.Release();
        if (track_.IsOpen()) {
            // 保留檔案開著可直接續播，但 SD 待機收尾需要關檔
            track_.Close();
        }
        Save();
    }

    void Save() {
        last_save_ = esp_timer_get_time();
        if (!book_) return;
        SaveProgress(book_->path, progress_);
        if (offline_title_.empty()) return;
        // 離線退回播放中：位置換算回「章號＋章內比例」，等 server 下次「繼續念」前用 self.book.status 取回
        audiobook::StreamMark m;
        m.title = offline_title_;
        m.chapter = book_->tracks[progress_.track];
        m.number = audiobook::ChapterNumberOfFile(m.chapter);
        m.ratio = dur_ms_ ? static_cast<uint32_t>(std::min<uint64_t>(audiobook::kRatioOne,
                                                                     progress_.ms * audiobook::kRatioOne / dur_ms_))
                          : 0;
        m.pending = true;
        if (m.number > 0) SaveMark(m);
    }

    void Stop(const char* error) {
        playing_ = false;
        if (error) {
            error_ = error;
            ESP_LOGW(TAG, "operation=play result=stopped reason=%s", error);
        }
        {
            std::lock_guard<std::mutex> lock(g.mu);
            g.want_play = false;
        }
        Publish();
    }

    void Publish() {
        last_publish_ = esp_timer_get_time();
        Status s;
        if (book_) {
            s.loaded = true;
            s.title = book_->title;
            s.path = book_->path;
            s.cover = book_->cover;
            s.folder = book_->folder;
            s.track = static_cast<int>(progress_.track);
            s.track_count = static_cast<int>(book_->tracks.size());
            s.track_name = book_->tracks[progress_.track];
            s.pos_ms = Position();
            s.dur_ms = dur_ms_;
            s.chapter_count = static_cast<int>(chapters_.size());
            s.chapter = ChapterIndex(chapters_, s.pos_ms);
            if (s.chapter >= 0) s.chapter_title = chapters_[s.chapter].title;
        } else if (const Stream* st = stream_ ? stream_.get() : last_.get()) {
            // 播放頁沿用單檔書版面：章名放在 track_name
            s.loaded = s.stream = true;
            s.streaming = stream_ != nullptr;
            s.title = st->req.title.empty() ? "書庫朗讀" : st->req.title;
            s.track_name = st->req.chapter;
            s.track_count = 1;
            s.pos_ms = st->pos_ms;
            s.played_bytes = st->played;
            s.stream_url = st->req.url;
        }
        s.error = error_;
        std::lock_guard<std::mutex> lock(g.mu);
        s.playing = g.want_play;
        g.status = std::move(s);
    }

    struct PlayMark {
        uint64_t samples;  // 推進緩衝的累計樣本數
        uint64_t bytes;    // 對應的 MP3 位元組
        uint64_t ms;
    };

    struct Stream {
        StreamReq req;
        std::deque<PlayMark> marks;
        std::unique_ptr<audiobook::HttpMp3Source> src;
        audiobook::Resampler resampler;
        uint32_t rate = 0;
        uint64_t played = 0;  // 已寫進 DAC 的 MP3 位元組
        uint64_t pos_ms = 0;
        int64_t since_us = esp_timer_get_time();
        int number = 0;            // 以下為 server 回應標頭（P3）：章號、起點比例（萬分比）、全章字數
        uint32_t start_ratio = 0;
        uint32_t chars = 0;
    };

    // 緩衝裡的音還沒出聲：played／pos_ms 只推進到送音任務已寫進 DAC 的那一點
    void UpdatePlayed(Stream& s) {
        const uint64_t written = pipe_.Written();
        while (!s.marks.empty() && s.marks.front().samples <= written) {
            s.played = s.marks.front().bytes;
            s.pos_ms = s.marks.front().ms;
            s.marks.pop_front();
        }
    }

    std::unique_ptr<Stream> stream_;  // 播放中的串流
    std::unique_ptr<Stream> last_;    // 剛結束的串流，播放頁繼續顯示書名
    std::vector<int16_t> raw_;
    std::optional<BookEntry> book_;
    Progress progress_;
    Track track_;
    Output output_;
    PcmPipe pipe_;
    std::vector<int16_t> pcm_;
    std::vector<audiobook::Chapter> chapters_;  // 目前章節檔的章節
    uint64_t dur_ms_ = 0;                       // 目前章節檔長度
    std::string error_;
    std::string offline_title_;  // 非空＝正在播離線退回的 SD 書，值為 server 書名
    bool playing_ = false;
    int64_t last_save_ = 0;
    int64_t last_publish_ = 0;
};

void Task(void*) {
    // ponytail: 常駐任務不退出；閒置時阻塞在通知上，只佔 32 KB PSRAM 堆疊
    static Worker worker;
    worker.Run();
}

void EnsureTask() {
    if (g_task) return;
    if (FirmwareCreateTask(Task, "audiobook", kStackBytes, nullptr, configMAX_PRIORITIES - 2, &g_task, tskNO_AFFINITY,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        g_task = nullptr;
        ESP_LOGE(TAG, "operation=task_create result=failed");
        std::lock_guard<std::mutex> lock(g.mu);
        g.status.error = "無法建立播放任務";
        g.want_play = false;
    }
}

}  // namespace

std::vector<BookEntry> ScanLibrary(std::string& error) {
    std::vector<BookEntry> books;
    std::vector<std::string> root_files;  // 根目錄檔名，給單檔書配同名封面
    error.clear();
    SdAccessTransaction access;
    if (!access) {
        error = "SD 卡忙碌或未插入";
        return books;
    }
    DIR* dir = opendir(kRoot);
    if (!dir) {
        error = errno == ENOENT ? "找不到有聲書資料夾" : "無法讀取 SD 卡";
        return books;
    }
    while (dirent* e = readdir(dir)) {
        const std::string name = e->d_name;
        if (name.empty() || name[0] == '.') continue;
        BookEntry book;
        book.path = std::string(kRoot) + "/" + name;
        if (e->d_type == DT_DIR) {
            book.folder = true;
            book.title = name;
            if (DIR* sub = opendir(book.path.c_str())) {
                std::vector<std::string> cover_names;
                while (dirent* t = readdir(sub)) {
                    if (t->d_type != DT_DIR && (strcasecmp(t->d_name, "cover.jpg") == 0 ||
                                                strcasecmp(t->d_name, "cover.png") == 0)) {
                        cover_names.emplace_back(t->d_name);
                    }
                    // 先收到上限的兩倍就停，避免巨量資料夾拖慢；排序截斷交給 ApplyLimits
                    if (t->d_type != DT_DIR && audiobook::IsAudioFile(t->d_name)) book.tracks.emplace_back(t->d_name);
                    if (book.tracks.size() >= audiobook::kMaxTracksPerBook * 2) break;
                }
                closedir(sub);
                const std::string cover = audiobook::FindCoverName("", true, cover_names);
                if (!cover.empty()) book.cover = book.path + "/" + cover;
            }
        } else if (audiobook::IsAudioFile(name)) {
            book.title = name.substr(0, name.size() - 4);
            book.tracks.push_back(name);
        } else {
            if (e->d_type != DT_DIR) root_files.push_back(name);  // 可能是封面圖
            continue;
        }
        books.push_back(std::move(book));
        if (books.size() >= audiobook::kMaxBooks * 4) break;
    }
    closedir(dir);
    for (auto& b : books) {
        if (b.folder) continue;
        const std::string cover = audiobook::FindCoverName(b.title, false, root_files);
        if (!cover.empty()) b.cover = std::string(kRoot) + "/" + cover;
    }
    audiobook::ApplyLimits(books);
    return books;
}

namespace {

// 遞迴刪除（深度上限避免異常目錄結構）；回傳是否全部刪掉
bool RemoveTree(const std::string& path, int depth = 0) {
    struct stat info {};
    if (stat(path.c_str(), &info) != 0) return errno == ENOENT;
    if (!S_ISDIR(info.st_mode)) return unlink(path.c_str()) == 0;
    if (depth > 3) return false;
    bool ok = true;
    if (DIR* dir = opendir(path.c_str())) {
        std::vector<std::string> names;
        while (dirent* e = readdir(dir)) {
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) names.emplace_back(e->d_name);
        }
        closedir(dir);
        for (const auto& n : names) ok = RemoveTree(path + "/" + n, depth + 1) && ok;
    }
    return rmdir(path.c_str()) == 0 && ok;
}

// 請播放任務卸載這本書（正在播就關檔、存進度）並等它完成；逾時回 false，檔案可能還開著，不可硬刪
bool Unload(const std::string& path) {
    if (!g_task) return true;
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.unload_path = path;
        g.unload_done = false;
    }
    Wake();
    const int64_t deadline = esp_timer_get_time() + 3000 * 1000;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(g.mu);
            if (g.unload_done) return true;
        }
        if (esp_timer_get_time() > deadline) {
            ESP_LOGW(TAG, "operation=delete result=unload_timeout");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool InLibrary(const std::string& path) {
    return path.rfind(kRoot, 0) == 0 && path.size() > std::strlen(kRoot) + 1;
}

}  // namespace

bool DeleteTrack(BookEntry& book, size_t index) {
    if (!InLibrary(book.path) || !book.folder || book.tracks.size() < 2 || index >= book.tracks.size()) return false;
    if (!Unload(book.path)) return false;
    SdAccessTransaction access;
    if (!access) return false;
    if (unlink((book.path + "/" + book.tracks[index]).c_str()) != 0) {
        ESP_LOGW(TAG, "operation=delete_track result=failed errno=%d", errno);
        return false;
    }
    book.tracks.erase(book.tracks.begin() + long(index));
    // 卸載時存的進度指向被刪的檔，續播會把它的毫秒套到別的檔；改成相鄰檔開頭
    Progress p;
    p.track = uint32_t(std::min(index, book.tracks.size() - 1));
    p.file = book.tracks[p.track];
    SaveProgress(book.path, p);
    ESP_LOGI(TAG, "operation=delete_track result=ok left=%u", unsigned(book.tracks.size()));
    return true;
}

bool Delete(const BookEntry& book) {
    if (!InLibrary(book.path)) return false;  // 只准刪書庫內
    if (!Unload(book.path)) return false;
    SdAccessTransaction access;
    if (!access) return false;
    bool ok = RemoveTree(book.path);
    if (!book.folder && !book.cover.empty()) ok = RemoveTree(book.cover) && ok;
    // 進度與封面快取是附屬檔，刪不掉不影響結果（下次掃描不會再出現這本書）
    unlink(audiobook::ProgressPath(book.path).c_str());
    DropCoverCache(book);
    ESP_LOGI(TAG, "operation=delete result=%s", ok ? "ok" : "partial");
    return ok;
}

void Open(const BookEntry& book) {
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.open = book;
        g.want_play = true;
        g.status.error.clear();
    }
    EnsureTask();
    Wake();
}

void SetPlaying(bool playing) {
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.want_play = playing;
        g.status.playing = playing;
    }
    Wake();
}

void Seek(int seconds) {
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.seek_ms += int64_t(seconds) * 1000;
    }
    Wake();
}

void Chapter(int delta) {
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.chapter += delta;
    }
    Wake();
}

void Restart() {
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.restart = true;
        g.seek_ms = 0;
        g.chapter = 0;
    }
    Wake();
}

bool PrepareStandby(uint32_t timeout_ms) {
    if (!g_task) return true;
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.standby_req = true;
        g.standby_done = false;
    }
    Wake();
    const int64_t deadline = esp_timer_get_time() + int64_t(timeout_ms) * 1000;
    while (esp_timer_get_time() < deadline) {
        {
            std::lock_guard<std::mutex> lock(g.mu);
            if (g.standby_done) return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(TAG, "operation=prepare_standby result=timeout ms=%u", static_cast<unsigned>(timeout_ms));
    return false;
}

Status GetStatus() {
    std::lock_guard<std::mutex> lock(g.mu);
    return g.status;
}

bool PendingOffline(audiobook::StreamMark& mark) {
    LoadMarkOnce();
    std::lock_guard<std::mutex> lock(g.mu);
    if (!g.mark.pending) return false;
    mark = g.mark;
    return true;
}

void OpenStream(const std::string& url, const std::string& title, const std::string& chapter) {
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.stream_open = StreamReq{url, title, chapter};
        g.open.reset();
        g.want_play = true;
        g.status.error.clear();
    }
    EnsureTask();
    Wake();
}

bool YieldAudio(uint32_t timeout_ms) {
    {
        std::lock_guard<std::mutex> lock(g.mu);
        if (!g_task || (!g.status.playing && !g.status.streaming && !g.stream_open)) return true;
        g.stream_open.reset();
        g.yield_req = true;
        g.yield_done = false;
    }
    Wake();
    const int64_t deadline = esp_timer_get_time() + int64_t(timeout_ms) * 1000;
    while (esp_timer_get_time() < deadline) {
        {
            std::lock_guard<std::mutex> lock(g.mu);
            if (g.yield_done) return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(TAG, "operation=yield_audio result=timeout ms=%u", static_cast<unsigned>(timeout_ms));
    return false;
}

bool StopStream(uint32_t wait_ms, uint64_t& played_bytes) {
    {
        std::lock_guard<std::mutex> lock(g.mu);
        if (!g.status.streaming && !g.stream_open) return false;
        g.stream_open.reset();
        g.stream_stop = true;
        g.want_play = false;
        g.status.playing = false;
    }
    Wake();
    const int64_t deadline = esp_timer_get_time() + int64_t(wait_ms) * 1000;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(g.mu);
            played_bytes = g.status.played_bytes;
            if (!g.status.streaming) return true;
        }
        if (esp_timer_get_time() > deadline) return true;  // 播放任務還卡在讀取：回目前已播數，stop 照樣會送
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

}  // namespace Audiobook
