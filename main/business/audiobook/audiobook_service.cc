#include "audiobook_service.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <dirent.h>
#include <sys/stat.h>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include "ByteSource.h"
#include "Mp3Reader.h"
#include "PcmPipeline.h"
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "minimp3.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/power/power_lifecycle.h"
#include "sysmgmt/tasks/task_executor.h"

namespace Audiobook {
namespace {

constexpr const char* TAG = "Audiobook";
constexpr const char* kRoot = SD_APP_ROOT "/audiobooks";
constexpr const char* kProgressPath = SD_APP_ROOT "/audiobooks/.progress.json";
constexpr uint32_t kStackBytes = 24 * 1024;
constexpr size_t kCacheBytes = 16 * 1024;     // MP3 讀取視窗
constexpr size_t kChunk = 320;                // 每次送出 20 ms（16 kHz）
constexpr uint64_t kResumeRewindMs = 3000;    // 被對話打斷後回退，接得上語意
constexpr int64_t kSaveIntervalUs = 15 * 1000 * 1000;
constexpr size_t kMaxBooks = 50;
constexpr size_t kMaxProgressBytes = 16 * 1024;

struct BookEntry {
    std::string title;  // 資料夾名或 mp3 主檔名
    std::string path;   // 完整路徑
    bool folder = false;
};

// 播放任務與 MCP 呼叫共用的狀態，全部經 mu 保護
struct Shared {
    std::mutex mu;
    std::string book;
    std::vector<std::string> tracks;  // 完整路徑
    int track = 0;
    uint64_t pos_ms = 0;
    uint64_t dur_ms = 0;
    int req_track = -1;         // 待套用的切章，-1 無
    int64_t req_seek_ms = -1;   // 待套用的章內定位，-1 無
    uint8_t speed_index = audiobook::DEFAULT_SPEED_INDEX;
    bool speed_dirty = false;
    std::string state = "stopped";
    std::string error;
};

Shared g;
std::atomic<bool> g_running{false};
std::atomic<bool> g_cancel{false};
std::atomic<bool> g_paused{false};
int g_owner_token;  // 本地播放的擁有者身分，只取位址

bool IsDigit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }

// 自然排序：「第2章」排在「第10章」前面
bool NaturalLess(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (IsDigit(a[i]) && IsDigit(b[j])) {
            size_t ie = i, je = j;
            while (ie < a.size() && IsDigit(a[ie])) ++ie;
            while (je < b.size() && IsDigit(b[je])) ++je;
            size_t is = i, js = j;
            while (is + 1 < ie && a[is] == '0') ++is;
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

bool IsMp3(const char* name) {
    const size_t n = std::strlen(name);
    return name[0] != '.' && n > 4 && strcasecmp(name + n - 4, ".mp3") == 0;
}

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string BaseName(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::vector<BookEntry> ScanBooks() {
    std::vector<BookEntry> books;
    SdAccessTransaction access;
    if (!access) return books;
    DIR* dir = opendir(kRoot);
    if (!dir) return books;
    while (dirent* e = readdir(dir)) {
        if (e->d_name[0] == '.') continue;
        if (e->d_type == DT_DIR) {
            books.push_back({e->d_name, std::string(kRoot) + "/" + e->d_name, true});
        } else if (IsMp3(e->d_name)) {
            std::string title(e->d_name);
            title.resize(title.size() - 4);
            books.push_back({title, std::string(kRoot) + "/" + e->d_name, false});
        }
    }
    closedir(dir);
    std::sort(books.begin(), books.end(), [](const BookEntry& a, const BookEntry& b) { return NaturalLess(a.title, b.title); });
    if (books.size() > kMaxBooks) books.resize(kMaxBooks);
    return books;
}

std::vector<std::string> ScanTracks(const BookEntry& book) {
    if (!book.folder) return {book.path};
    std::vector<std::string> names;
    SdAccessTransaction access;
    if (!access) return {};
    DIR* dir = opendir(book.path.c_str());
    if (!dir) return {};
    while (dirent* e = readdir(dir)) {
        if (e->d_type != DT_DIR && IsMp3(e->d_name)) names.emplace_back(e->d_name);
    }
    closedir(dir);
    std::sort(names.begin(), names.end(), NaturalLess);
    for (auto& n : names) n = book.path + "/" + n;
    return names;
}

// 進度檔：{"last":"書名","books":{"書名":{"t":章,"ms":毫秒}}}；壞檔當作沒有
cJSON* LoadProgress() {
    std::string text;
    {
        SdAccessTransaction access;
        if (access) {
            if (FILE* f = std::fopen(kProgressPath, "rb")) {
                char buf[512];
                size_t n;
                while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < kMaxProgressBytes) text.append(buf, n);
                std::fclose(f);
            }
        }
    }
    cJSON* root = text.empty() ? nullptr : cJSON_Parse(text.c_str());
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        root = cJSON_CreateObject();
    }
    return root;
}

void SaveProgress(const std::string& book, int track, uint64_t ms) {
    if (book.empty()) return;
    cJSON* root = LoadProgress();
    if (!root) return;
    cJSON_DeleteItemFromObject(root, "last");
    cJSON_AddStringToObject(root, "last", book.c_str());
    cJSON* books = cJSON_GetObjectItem(root, "books");
    if (!cJSON_IsObject(books)) {
        cJSON_DeleteItemFromObject(root, "books");
        books = cJSON_AddObjectToObject(root, "books");
    }
    if (books) {
        cJSON_DeleteItemFromObject(books, book.c_str());
        cJSON* entry = cJSON_AddObjectToObject(books, book.c_str());
        if (entry) {
            cJSON_AddNumberToObject(entry, "t", track);
            cJSON_AddNumberToObject(entry, "ms", static_cast<double>(ms));
        }
    }
    char* text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) return;
    if (!WriteFileAtomic(kProgressPath, reinterpret_cast<const uint8_t*>(text), std::strlen(text))) {
        ESP_LOGW(TAG, "operation=save_progress result=failed");
    }
    cJSON_free(text);
}

class FileSource final : public audiobook::ByteSource {
public:
    ~FileSource() override { Close(); }
    bool Open(const std::string& path) {
        Close();
        SdAccessTransaction access;
        if (!access) return false;
        file_ = std::fopen(path.c_str(), "rb");
        struct stat info {};
        if (!file_ || fstat(fileno(file_), &info) != 0 || info.st_size <= 0) {
            Close();
            return false;
        }
        size_ = static_cast<uint64_t>(info.st_size);
        return true;
    }
    void Close() {
        if (file_) std::fclose(file_);
        file_ = nullptr;
        size_ = 0;
    }
    bool IsOpen() const { return file_ != nullptr; }
    int readAt(uint64_t pos, uint8_t* dst, size_t len) override {
        if (!file_) return -1;
        if (pos >= size_) return 0;
        if (std::fseek(file_, static_cast<long>(pos), SEEK_SET) != 0) return -1;
        const size_t n = std::fread(dst, 1, len, file_);
        return std::ferror(file_) ? -1 : static_cast<int>(n);
    }
    uint64_t size() const override { return size_; }

private:
    FILE* file_ = nullptr;
    uint64_t size_ = 0;
};

// 本地播放通道；與 AppAudioOutput 相同做法：codec 啟動會讀 NVS，須在 Audio 網域（內部 RAM 堆疊）執行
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
        awake_.emplace(PowerNeed::StandbyInhibit);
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

void SetState(const char* state, const char* error = nullptr) {
    std::lock_guard<std::mutex> lock(g.mu);
    g.state = state;
    if (error) g.error = error;
}

void Run() {
    FileSource source;
    audiobook::CachedReader cache;
    audiobook::Mp3Reader reader;
    audiobook::PcmPipeline pipe;
    Output output;
    auto decoder = std::make_unique<mp3dec_t>();
    std::vector<int16_t> pcm(MINIMP3_MAX_SAMPLES_PER_FRAME);
    std::vector<uint8_t> packet(audiobook::MAX_PACKET_BYTES);
    std::vector<int16_t> out;

    std::string book;
    int track = 0;
    uint64_t pos_ms = 0;
    int track_count = 0;
    {
        std::lock_guard<std::mutex> lock(g.mu);
        book = g.book;
        track = g.track;
        pos_ms = g.pos_ms;
        track_count = static_cast<int>(g.tracks.size());
    }
    int open_track = -1;
    bool finished = false;
    int64_t last_save = esp_timer_get_time();
    const auto save = [&] {
        SaveProgress(book, track, pos_ms);
        last_save = esp_timer_get_time();
    };
    const auto close = [&] {
        source.Close();
        open_track = -1;
    };
    const auto reseek = [&](uint64_t ms) {
        uint64_t actual = 0;
        reader.seekMs(ms, actual);
        pos_ms = actual;
        mp3dec_init(decoder.get());
        pipe.reset();
    };

    ESP_LOGI(TAG, "operation=play result=started tracks=%d track=%d pos_ms=%llu", track_count, track,
             static_cast<unsigned long long>(pos_ms));
    while (!g_cancel.load()) {
        int req_track = -1;
        int64_t req_seek = -1;
        std::optional<float> speed;
        {
            std::lock_guard<std::mutex> lock(g.mu);
            std::swap(req_track, g.req_track);
            std::swap(req_seek, g.req_seek_ms);
            if (g.speed_dirty) {
                speed = audiobook::playbackSpeed(g.speed_index);
                g.speed_dirty = false;
            }
        }
        if (speed) pipe.setSpeed(*speed);
        if (req_track >= 0) {
            track = req_track;
            pos_ms = 0;
            close();
        }
        if (req_seek >= 0) {
            pos_ms = static_cast<uint64_t>(req_seek);
            if (open_track >= 0) reseek(pos_ms);
        }

        const bool standby = PowerLifecycleIsStandby() || PowerLifecycleIsStandbyResuming();
        if (g_paused.load() || standby || SdAccessIsQuiescing()) {
            if (output.Acquired() || source.IsOpen()) {
                output.Release();
                close();
                save();
            }
            if (standby) g_paused.store(true);  // 待機醒來不自動出聲
            SetState(g_paused.load() ? "paused" : "waiting");
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (open_track != track) {
            if (track >= track_count) {
                finished = true;
                break;
            }
            std::string path;
            {
                std::lock_guard<std::mutex> lock(g.mu);
                path = g.tracks[track];
            }
            const bool opened = source.Open(path) && cache.init(&source, kCacheBytes);
            if (opened) cache.invalidate();
            if (!opened || !reader.open(cache)) {
                ESP_LOGW(TAG, "operation=open_track result=failed track=%d", track);
                {
                    std::lock_guard<std::mutex> lock(g.mu);
                    g.error = "無法開啟章節 " + BaseName(path);
                }
                close();
                ++track;
                pos_ms = 0;
                continue;
            }
            const float rate = [&] {
                std::lock_guard<std::mutex> lock(g.mu);
                return audiobook::playbackSpeed(g.speed_index);
            }();
            if (!pipe.configure(reader.sampleRate(), rate)) {
                SetState("stopped", "記憶體不足");
                break;
            }
            reseek(pos_ms);
            open_track = track;
            std::lock_guard<std::mutex> lock(g.mu);
            g.track = track;
            g.pos_ms = pos_ms;
            g.dur_ms = reader.durationMs();
        }

        if (!output.Acquired()) {
            // 對話中或藍牙音訊模組未就緒時拿不到通道，等裝置回到 idle 再續播
            SetState("waiting");
            if (!BluetoothAudio_ModeReady()) BluetoothAudio_RequestModeInit();
            if (!output.Acquire()) {
                vTaskDelay(pdMS_TO_TICKS(300));
                continue;
            }
        }
        SetState("playing");

        uint64_t start_ms = 0;
        const int n = reader.nextPacket(packet.data(), packet.size(), start_ms);
        if (n <= 0) {
            if (n < 0) ESP_LOGW(TAG, "operation=read result=failed track=%d", track);
            ++track;
            pos_ms = 0;
            close();
            continue;
        }
        pos_ms = start_ms;
        mp3dec_frame_info_t info{};
        const int frames = mp3dec_decode_frame(decoder.get(), packet.data(), n, pcm.data(), &info);
        if (frames > 0 && info.channels > 0) {
            pipe.write(pcm.data(), static_cast<size_t>(frames), static_cast<uint8_t>(info.channels));
        }
        bool lost = false;
        while (pipe.available() >= kChunk) {
            out.resize(kChunk);
            out.resize(pipe.read(out.data(), kChunk));
            if (!AudioRuntime::GetInstance().WriteLocalPlayback(&g_owner_token, out)) {
                lost = true;
                break;
            }
        }
        if (lost) {
            // 通道被對話搶走：回退幾秒，等下次取得通道再接著播
            output.Release();
            reseek(pos_ms > kResumeRewindMs ? pos_ms - kResumeRewindMs : 0);
            save();
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(g.mu);
            g.pos_ms = pos_ms;
        }
        if (esp_timer_get_time() - last_save > kSaveIntervalUs) save();
    }

    output.Release();
    close();
    if (finished) {
        track = 0;  // 聽完下次從頭
        pos_ms = 0;
    }
    save();
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.state = "stopped";
        g.track = std::min(track, std::max(track_count - 1, 0));
        g.pos_ms = pos_ms;
    }
    ESP_LOGI(TAG, "operation=play result=stopped finished=%d", finished);
}

void Task(void*) {
    try {
        Run();
    } catch (...) {
        ESP_LOGE(TAG, "operation=play result=exception");
        SetState("stopped", "播放任務異常");
    }
    g_running.store(false);
    vTaskDeleteWithCaps(nullptr);
}

}  // namespace

std::vector<std::string> ListBooks() {
    std::vector<std::string> titles;
    for (auto& b : ScanBooks()) titles.push_back(std::move(b.title));
    return titles;
}

bool Play(const std::string& query, std::string& matched) {
    Stop();
    const auto books = ScanBooks();
    std::string want = query;
    cJSON* progress = LoadProgress();
    if (want.empty()) {
        const cJSON* last = cJSON_GetObjectItem(progress, "last");
        if (cJSON_IsString(last)) want = last->valuestring;
    }
    const BookEntry* chosen = nullptr;
    const std::string key = Lower(want);
    for (const auto& b : books) {  // 先完全相符，再找包含
        if (Lower(b.title) == key) chosen = &b;
    }
    for (size_t i = 0; !chosen && !key.empty() && i < books.size(); ++i) {
        if (Lower(books[i].title).find(key) != std::string::npos) chosen = &books[i];
    }
    if (!chosen && want.empty() && !books.empty()) chosen = &books[0];
    if (!chosen) {
        cJSON_Delete(progress);
        return false;
    }
    auto tracks = ScanTracks(*chosen);
    if (tracks.empty()) {
        cJSON_Delete(progress);
        return false;
    }
    int track = 0;
    uint64_t ms = 0;
    const cJSON* saved = cJSON_GetObjectItem(cJSON_GetObjectItem(progress, "books"), chosen->title.c_str());
    if (cJSON_IsObject(saved)) {
        const cJSON* t = cJSON_GetObjectItem(saved, "t");
        const cJSON* p = cJSON_GetObjectItem(saved, "ms");
        if (cJSON_IsNumber(t) && t->valueint >= 0 && t->valueint < static_cast<int>(tracks.size())) {
            track = t->valueint;
            if (cJSON_IsNumber(p) && p->valuedouble > 0) ms = static_cast<uint64_t>(p->valuedouble);
        }
    }
    cJSON_Delete(progress);
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.book = chosen->title;
        g.tracks = std::move(tracks);
        g.track = track;
        g.pos_ms = ms;
        g.dur_ms = 0;
        g.req_track = -1;
        g.req_seek_ms = -1;
        g.speed_dirty = false;
        g.state = "waiting";
        g.error.clear();
    }
    matched = chosen->title;
    g_cancel.store(false);
    g_paused.store(false);
    g_running.store(true);
    if (FirmwareCreateTask(Task, "audiobook", kStackBytes, nullptr, configMAX_PRIORITIES - 2, nullptr, tskNO_AFFINITY,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        g_running.store(false);
        SetState("stopped", "無法建立播放任務");
        return false;
    }
    return true;
}

bool Pause(bool paused) {
    if (!g_running.load()) return false;
    g_paused.store(paused);
    return true;
}

void Stop() {
    if (!g_running.load()) return;
    g_cancel.store(true);
    // 等任務寫完進度再回來，最多 3 秒
    for (int i = 0; i < 300 && g_running.load(); ++i) vTaskDelay(pdMS_TO_TICKS(10));
}

bool Skip(int seconds) {
    if (!g_running.load()) return false;
    std::lock_guard<std::mutex> lock(g.mu);
    const int64_t base = g.req_seek_ms >= 0 ? g.req_seek_ms : static_cast<int64_t>(g.pos_ms);
    g.req_seek_ms = std::max<int64_t>(0, base + int64_t(seconds) * 1000);
    return true;
}

bool Chapter(int delta, int index) {
    if (!g_running.load()) return false;
    std::lock_guard<std::mutex> lock(g.mu);
    const int target = index >= 0 ? index : g.track + delta;
    if (target < 0 || target >= static_cast<int>(g.tracks.size())) return false;
    g.req_track = target;
    g.req_seek_ms = -1;
    return true;
}

bool SetSpeed(float speed) {
    if (!(speed > 0)) return false;
    uint8_t best = 0;
    for (uint8_t i = 1; i < audiobook::PLAYBACK_SPEED_COUNT; ++i) {
        if (std::fabs(audiobook::PLAYBACK_SPEEDS[i] - speed) < std::fabs(audiobook::PLAYBACK_SPEEDS[best] - speed)) best = i;
    }
    std::lock_guard<std::mutex> lock(g.mu);
    g.speed_index = best;
    g.speed_dirty = true;
    return true;
}

Status GetStatus() {
    Status s;
    std::lock_guard<std::mutex> lock(g.mu);
    s.state = g_running.load() ? g.state : "stopped";
    s.book = g.book;
    s.track_index = g.track;
    s.track_count = static_cast<int>(g.tracks.size());
    if (g.track >= 0 && g.track < s.track_count) s.track = BaseName(g.tracks[g.track]);
    s.position_s = static_cast<uint32_t>(g.pos_ms / 1000);
    s.duration_s = static_cast<uint32_t>(g.dur_ms / 1000);
    s.speed = audiobook::playbackSpeed(g.speed_index);
    s.error = g.error;
    return s;
}

}  // namespace Audiobook
