#pragma once

#include <functional>
#include <string>

class Board;

struct McpToolActions {
    std::function<bool()> reboot;                     // 可选重启请求，返回系统是否接纳
    std::function<bool(const std::string&)> upgrade;  // 可选升级请求，返回系统是否接纳
    std::function<bool(const std::string&)> open_ui;  // 可選：語音切畫面（home/bookshelf/todo/settings/assistant），回傳是否接受
};

/**
 * @brief 绑定 MCP 会话传输并注册设备工具，启动阶段调用一次
 * @note board 须保持有效至工具会话停止；系统动作由回调提交，视觉配置由本模块持有。
 */
void InitializeDeviceMcpTools(Board& board, const McpToolActions& actions,
                              std::function<void(const std::string&)> send);

/**
 * @brief 語音朗讀游標若有尚未寫入 .pos 的進度，排到背景補寫；對話結束（音訊已釋放）時呼叫
 * @note 失敗不重試，留待下次語音朗讀時再寫。
 */
void VoiceReaderFlushPending();
