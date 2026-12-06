#include "audiobook_cover.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "boards/common/storage/sd_access.h"
#include "infra/image/image_decode.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"

namespace Audiobook {
namespace {

constexpr const char* TAG = "AudiobookCover";
constexpr const char* kCacheDir = SD_APP_ROOT "/audiobooks/.cache";
constexpr size_t kMaxCacheBytes = 16 + 1024 * 1024;  // 與 ParseCover 的 1024×1024 上限一致
constexpr int kWriteAttempts = 3;

bool ReadAll(const std::string& path, std::vector<uint8_t>& out, size_t limit) {
    out.clear();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t buf[512];
    size_t n = 0;
    while (out.size() <= limit && (n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.insert(out.end(), buf, buf + n);
    const bool ok = !std::ferror(f) && out.size() <= limit;
    std::fclose(f);
    return ok;
}

// 原子寫入後讀回比對，不一致就重試
bool WriteVerified(const std::string& path, const std::vector<uint8_t>& data) {
    mkdir(kCacheDir, 0777);  // 已存在時回 EEXIST，不影響
    for (int attempt = 1; attempt <= kWriteAttempts; ++attempt) {
        std::vector<uint8_t> back;
        if (WriteFileAtomic(path.c_str(), data.data(), data.size()) && ReadAll(path, back, data.size()) &&
            back == data) {
            return true;
        }
        ESP_LOGW(TAG, "operation=write_cache result=retry attempt=%d", attempt);
        vTaskDelay(pdMS_TO_TICKS(50 * attempt));
    }
    ESP_LOGE(TAG, "operation=write_cache result=failed");
    return false;
}

std::string CachePath(const audiobook::BookEntry& book, int box) {
    const size_t slash = book.path.rfind('/');
    const std::string name = slash == std::string::npos ? book.path : book.path.substr(slash + 1);
    return std::string(kCacheDir) + "/" + name + ".cv" + std::to_string(box);
}

}  // namespace

bool LoadCover(const audiobook::BookEntry& book, int box, RasterImage& out) {
    out.Reset();
    if (book.cover.empty() || box <= 0) return false;
    SdAccessTransaction access;
    if (!access) return false;
    struct stat info {};
    if (stat(book.cover.c_str(), &info) != 0 || info.st_size <= 0) return false;
    const audiobook::CoverKey key{uint32_t(info.st_size), uint32_t(info.st_mtime)};
    const std::string cache = CachePath(book, box);

    std::vector<uint8_t> bytes;
    uint16_t w = 0, h = 0;
    const uint8_t* pixels = nullptr;
    if (ReadAll(cache, bytes, kMaxCacheBytes) && audiobook::ParseCover(bytes.data(), bytes.size(), key, w, h, pixels)) {
        out.width = w;
        out.height = h;
        out.pixels.assign(pixels, pixels + size_t(w) * h);
        out.BindDsc();
        return true;
    }
    ImageDecodeError error = ImageDecodeError::kNone;
    if (!DecodeImageFileToL8(book.cover.c_str(), box, box, out, nullptr, nullptr, &error) || out.empty()) {
        ESP_LOGW(TAG, "operation=decode result=failed error=%d", int(error));
        out.Reset();
        return false;
    }
    WriteVerified(cache, audiobook::EncodeCover(out.width, out.height, key, out.pixels.data()));
    return true;
}

void DropCoverCache(const audiobook::BookEntry& book) {
    const size_t slash = book.path.rfind('/');
    const std::string prefix = (slash == std::string::npos ? book.path : book.path.substr(slash + 1)) + ".cv";
    DIR* dir = opendir(kCacheDir);
    if (!dir) return;
    std::vector<std::string> hit;
    while (dirent* e = readdir(dir)) {
        if (std::strncmp(e->d_name, prefix.c_str(), prefix.size()) == 0) hit.emplace_back(e->d_name);
    }
    closedir(dir);
    for (const auto& n : hit) unlink((std::string(kCacheDir) + "/" + n).c_str());
}

bool LoadGridPref() {
    SdAccessTransaction access;
    std::vector<uint8_t> bytes;
    return access && ReadAll(std::string(kCacheDir) + "/view", bytes, 16) && bytes.size() == 4 &&
           std::memcmp(bytes.data(), "grid", 4) == 0;
}

void SaveGridPref(bool grid) {
    SdAccessTransaction access;
    if (!access) return;
    const char* text = grid ? "grid" : "list";
    WriteVerified(std::string(kCacheDir) + "/view", std::vector<uint8_t>(text, text + 4));
}

}  // namespace Audiobook
