#pragma once
#include <cstdint>
#include <string>
#include <vector>

// 有聲書：SD 卡 /metalio/e-ink/audiobooks/ 下，一個資料夾是一本書（裡面 mp3 依名稱自然排序成章節），
// 根目錄單一 .mp3 也算一本。輸出 16 kHz 單聲道走本地播放通道；對話開始時被搶走，裝置回到 idle 後自動續播。
namespace Audiobook {

struct Status {
    std::string state;   // stopped / playing / paused / waiting（等音訊通道，如對話中）
    std::string book;    // 目前書名
    std::string track;   // 目前章節檔名
    int track_index = 0; // 0 起算
    int track_count = 0;
    uint32_t position_s = 0;  // 章節內秒數
    uint32_t duration_s = 0;  // 章節長度
    float speed = 1.0f;
    std::string error;   // 最近一次失敗原因，空字串表示沒有
};

/** @brief 列出書名（資料夾名或 mp3 主檔名），最多 50 本 */
std::vector<std::string> ListBooks();

/** @brief 播放書名含 query 的書（不分大小寫）；query 空字串接續上次那本。從記錄的進度開始 */
bool Play(const std::string& query, std::string& matched);

/** @brief 暫停／繼續；回傳是否有書在播放任務中 */
bool Pause(bool paused);

/** @brief 停止並寫入進度 */
void Stop();

/** @brief 章節內前後跳 seconds 秒（負數往回） */
bool Skip(int seconds);

/** @brief 切章：delta=+1 下一章、-1 上一章；index>=0 時直接跳到該章（0 起算） */
bool Chapter(int delta, int index = -1);

/** @brief 播放速度 0.75–2.0，取最接近的檔位 */
bool SetSpeed(float speed);

Status GetStatus();

}  // namespace Audiobook

#include <functional>
/**
 * @brief 註冊 self.audiobook.* 語音工具，InitializeDeviceMcpTools 內呼叫一次
 * @param open_ui 播放／繼續成功後呼叫 open_ui("home")：回覆念完才回首頁、結束對話，讓出音訊通道給有聲書
 */
void RegisterAudiobookMcpTools(std::function<bool(const std::string&)> open_ui);
