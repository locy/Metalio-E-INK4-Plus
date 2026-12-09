#pragma once

#include <functional>
#include <string>

class Board;

struct McpToolActions {
    std::function<bool()> reboot;                     // 可选重启请求，返回系统是否接纳
    std::function<bool(const std::string&)> upgrade;  // 可选升级请求，返回系统是否接纳
    std::function<bool(const std::string&)> open_ui;  // 可選：語音切畫面（home/bookshelf/todo/settings/assistant），回傳是否接受
    // 可選：書庫串流開播前離開百問頁，讓對話歸還音訊；reader_path 非空＝改開這本書的閱讀畫面並跟讀（show=true）
    std::function<void(const std::string& reader_path)> release_voice;
};

/**
 * @brief 绑定 MCP 会话传输并注册设备工具，启动阶段调用一次
 * @note board 须保持有效至工具会话停止；系统动作由回调提交，视觉配置由本模块持有。
 */
void InitializeDeviceMcpTools(Board& board, const McpToolActions& actions,
                              std::function<void(const std::string&)> send);

/**
 * @brief 語音朗讀游標若有尚未寫入 .pos 的進度，排到背景補寫；對話結束、關機前呼叫
 * @param wait_ms 0＝不等；>0 時最多等這麼久直到 .pos 落地（關機用）
 * @return 無待寫或已寫入（wait_ms=0 時為已排入）回 true
 * @note 失敗不重試，留待下次語音朗讀時再寫。
 */
bool VoiceReaderFlushPending(uint32_t wait_ms = 0);
