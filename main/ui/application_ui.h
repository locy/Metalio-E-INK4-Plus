#pragma once

#include <string>
#include <cstdint>

enum class UiAppId : uint8_t {
    None, // 非内置应用入口
    Checklist, // 待办
    Assistant, // 百问
    Book, // 阅读
    Wallpaper, // 壁纸
    Cloud, // 传输
    Settings, // 设置
    Store, // 应用商店
    Audiobook, // 有聲書
};

struct UiAppInfo {
    const char* icon_path = nullptr; // 内置应用图标资源
    const char* name = nullptr; // 当前语言下的应用名称
};

/** @brief 获取内置应用展示信息，无有效入口时返回空信息。 */
UiAppInfo UiGetAppInfo(UiAppId id);

/**
 * @brief 在界面上下文请求打开内置应用，待机中先完成硬件唤醒。
 * @return 请求已接受（含等待唤醒）返回true；未知应用或独占界面阻止导航时返回false。
 */
bool UiOpenApp(UiAppId id);

/** @brief 書庫串流跟讀：設定要開閱讀畫面並跟讀的書（完整路徑），空字串＝停止跟讀。任何執行緒可呼叫 */
void UiSetListenReaderBook(const std::string& path);

/** @brief 在界面上下文開跟讀那本書的閱讀畫面（UiSetListenReaderBook 設定的書） */
void UiOpenListenReader();

/** @brief 在界面上下文請求回首頁（同首頁鍵語意，快捷面板開著時先收起面板）。 */
void UiOpenHome();

/** @brief 在首次建屏前绑定各应用与公共导航的协作入口。 */
void UiInitializeApplications();

/** @brief 在首次建屏前恢复首页偏好，不创建显示对象。 */
void UiLoadApplicationPreferences();
