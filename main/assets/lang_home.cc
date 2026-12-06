#include <cstddef>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "sysmgmt/tasks/task_executor.h"
#include "assets/lang_app_store.h"
#include "assets/lang_bluetooth.h"
#include "assets/lang_charging.h"
#include "assets/lang_config.h"
#include "assets/lang_haptic.h"
#include "assets/lang_log.h"
#include "assets/lang_network.h"
#include "assets/lang_pixel.h"
#include "assets/lang_reader.h"
#include "assets/lang_screen.h"
#include "assets/lang_wallpaper.h"
#include "assets/lang_workbuddy.h"
#include "infra/storage/settings.h"
#include "business/weather/weather_cache.h"

#define TAG "Lang"

static std::mutex s_language_persist_mutex;       // 保护最新保存请求与工作任务归属
static const char* s_pending_language = nullptr;  // 仅借用规范化后的静态语言代码
static bool s_language_writer = false;            // 同时只运行一个语言保存任务

// X(name, zh, en)
#define LANG_STRING_LIST(X)                                                                                                                                                                \
    X(SETTINGS_STORAGE_USB_CAMERA_RESTART, "USB相機佔用中，請重新啟動後再使用隨身碟。",                                                                                                         \
      "USB camera is in use. Restart before using USB disk.")                                                                                                                              \
    X(SETTINGS_TEST_CAMERA_OK, "拍照完成", "Capture complete")                                                                                                                             \
    X(SETTINGS_TEST_CAMERA_TIMEOUT, "相機回應逾時，請重試。", "Camera timed out. Try again.")                                                                                            \
    X(SETTINGS_TEST_CAMERA_USB_IRQ, "USB資源不足，請重新啟動後重試。",                                                                                                                         \
      "USB resources unavailable. Restart and try again.")                                                                                                                                 \
    X(SETTINGS_TEST_CAMERA_USB_BUSY, "USB正在使用中，請關閉佔用功能或重新啟動後重試。",                                                                                                        \
      "USB is in use. Close the active function or restart and try again.")                                                                                                                \
    X(SETTINGS_TEST_CAMERA_FAIL, "拍照失敗，請檢查相機連線。", "Capture failed. Check the camera connection.")                                                                           \
    X(TOUCH_MISSING_HINT, "未偵測到觸控面板，請關機後檢查連線。",                                                                                                                            \
      "Touchscreen not detected. Power off and check the connection.")                                                                                                                     \
    X(STORE_PREVIOUS_PAGE, "上一頁", "Previous")                                                                                                                                           \
    X(STORE_NEXT_PAGE, "下一頁", "Next")                                                                                                                                                   \
    X(STORE_PAGE_RESULTS, "本頁未安裝應用", "Not installed on this page")                                                                                                                  \
    X(STORE_READING_INSTALLED, "正在讀取已安裝應用…", "Reading installed apps…")                                                                                                           \
    X(STORE_FETCHING, "正在取得商店應用…", "Fetching store apps…")                                                                                                                         \
    X(STORE_FETCHING_DETAIL, "正在取得應用詳情…", "Fetching app details…")                                                                                                                 \
    X(STORE_REFRESHED, "應用清單已更新", "App list updated")                                                                                                                               \
    X(STORE_OFFLINE_INSTALLED, "無法連線應用商店，已安裝應用仍可使用",                                                                                                                     \
      "Cannot connect to App Store. Installed apps are still available.")                                                                                                                  \
    X(STORE_NO_INSTALLED, "暫無已安裝應用", "No installed apps")                                                                                                                           \
    X(STORE_EMPTY, "暫無可用應用", "No apps available")                                                                                                                                    \
    X(STORE_QUEUED, "等待安裝", "Queued")                                                                                                                                                  \
    X(STORE_CANCELLING, "正在取消", "Cancelling")                                                                                                                                          \
    X(STORE_CANCELLED, "已取消安裝", "Installation cancelled")                                                                                                                             \
    X(STORE_VERIFYING, "正在校驗…", "Verifying…")                                                                                                                                          \
    X(STORE_INSTALLING, "正在安裝…", "Installing…")                                                                                                                                        \
    X(STORE_REMOVING, "正在刪除應用…", "Uninstalling app…")                                                                                                                                \
    X(STORE_INSTALLED_DONE, "應用已安裝", "App installed")                                                                                                                                 \
    X(STORE_UPDATED, "應用已更新", "App updated")                                                                                                                                          \
    X(STORE_REMOVED, "應用已刪除", "App uninstalled")                                                                                                                                      \
    X(STORE_ALL, "全部", "All")                                                                                                                                                            \
    X(STORE_ALL_APPS, "全部應用", "All apps")                                                                                                                                              \
    X(STORE_DOWNLOADING, "下載中", "Downloading")                                                                                                                                          \
    X(STORE_UNINSTALLED, "未安裝", "Not installed")                                                                                                                                        \
    X(STORE_INSTALL_STATE, "安裝狀態", "Installation")                                                                                                                                     \
    X(STORE_DETAILS, "應用詳情", "App details")                                                                                                                                            \
    X(STORE_VERSION, "目前版本", "Version")                                                                                                                                                \
    X(STORE_SIZE, "應用大小", "App size")                                                                                                                                                  \
    X(STORE_CATEGORY, "類別", "Category")                                                                                                                                                  \
    X(STORE_LANGUAGE, "語言", "Languages")                                                                                                                                                 \
    X(STORE_LANGUAGE_ZH, "簡體中文", "Simplified Chinese")                                                                                                                                 \
    X(STORE_LANGUAGE_EN, "英語", "English")                                                                                                                                                \
    X(STORE_DESCRIPTION, "應用描述", "Description")                                                                                                                                        \
    X(STORE_RELEASE_NOTES, "更新說明", "Release notes")                                                                                                                                    \
    X(STORE_PROVIDER, "提供者", "Provider")                                                                                                                                                \
    X(STORE_LAST_UPDATED, "最近更新", "Last updated")                                                                                                                                      \
    X(STORE_NOT_PROVIDED, "未提供", "Not provided")                                                                                                                                        \
    X(STORE_LOCATION, "儲存位置", "Storage")                                                                                                                                               \
    X(STORE_CHECKING, "正在檢查", "Checking")                                                                                                                                              \
    X(STORE_CANCEL, "取消", "Cancel")                                                                                                                                                      \
    X(STORE_NO_MATCH, "暫無符合條件的應用", "No matching apps")                                                                                                                            \
    X(STORE_TITLE, "應用商店", "App Store")                                                                                                                                                \
    X(STORE_INSTALLED, "已安裝", "Installed")                                                                                                                                              \
    X(STORE_INSTALL, "安裝", "Install")                                                                                                                                                    \
    X(STORE_CHECK_UPDATE, "檢查更新", "Check for updates")                                                                                                                                 \
    X(STORE_UPDATE_CONFIRM_FMT, "發現新版本 %s\n是否更新？", "New version available: %s\nUpdate this app?")                                                                                \
    X(STORE_CONFIRM, "確認", "Confirm")                                                                                                                                                    \
    X(STORE_RUN, "開啟", "Open")                                                                                                                                                           \
    X(STORE_REMOVE, "刪除應用", "Uninstall")                                                                                                                                               \
    X(STORE_LOADING, "正在讀取應用…", "Loading apps…")                                                                                                                                     \
    X(STORE_BUSY, "正在處理，請稍候…", "Working. Please wait…")                                                                                                                            \
    X(STORE_DOWNLOAD_BUSY, "正在下載中，請稍後再試", "Download in progress. Please try again later.")                                                                                      \
    X(STORE_CURRENT, "已是最新版本", "Already up to date")                                                                                                                                 \
    X(STORE_REMOVE_CONFIRM, "確認刪除此應用？本機安裝檔案將被刪除，可從商店重新安裝。",                                                                                                    \
      "Uninstall this app? Local installation files will be deleted. You can install it again from the Store.")                                                                            \
    X(STORE_SD_ERROR, "SD 卡不可用或寫入失敗，請檢查 SD 卡及 USB 模式",                                                                                                                    \
      "SD card unavailable or write failed. Check the card and USB mode.")                                                                                                                 \
    X(STORE_FORBIDDEN, "裝置未繫結或歸屬異常，請檢查裝置繫結", "Device binding unavailable. Check device binding.")                                                                        \
    X(STORE_UNAVAILABLE, "應用版本不可用，請重新整理清單", "App version unavailable. Refresh the list.")                                                                                       \
    X(STORE_CATALOG_EXPIRED, "應用清單已過期，請重新整理", "App list expired. Refresh the list.")                                                                                              \
    X(STORE_WITHDRAWN, "此版本已下架，請重新整理清單", "This version was withdrawn. Refresh the list.")                                                                                        \
    X(STORE_PACKAGE_CHANGED, "下載資訊已變化，請重新安裝", "Download information changed. Install again.")                                                                                 \
    X(STORE_RANGE_ERROR, "下載進度無效，請重新安裝", "Download progress invalid. Install again.")                                                                                          \
    X(STORE_UNSUPPORTED, "裝置或系統不相容，請檢查系統版本", "Device or firmware incompatible. Check firmware.")                                                                           \
    X(STORE_SERVICE_BUSY, "服務繁忙，請稍後重試", "Service busy. Try again later.")                                                                                                        \
    X(STORE_NETWORK_ERROR, "無法連線應用商店，請檢查網路", "Cannot connect to App Store. Check the network.")                                                                              \
    X(STORE_VERIFY_ERROR, "應用檔案校驗失敗，請重新下載", "App file verification failed. Download it again.")                                                                              \
    X(STORE_MEMORY_ERROR, "可用記憶體不足，請關閉其他功能後重試",                                                                                                                            \
      "Not enough memory. Close other features and try again.")                                                                                                                            \
    X(STORE_RUN_ERROR, "應用載入失敗，請檢查應用與系統的相容性",                                                                                                                           \
      "App could not load. Check app and firmware compatibility.")                                                                                                                         \
    X(STORE_INVALID, "應用目錄無效或介面版本不相容", "Invalid app catalog or incompatible API version.")                                                                                   \
    X(STORE_SERVER_ERROR, "應用商店位址無效，請檢查服務設定", "Invalid store address. Check service settings.")                                                                            \
    X(YUNXIN_BINDING_OPEN_AI, "請前往網易AI掃描 QR Code繫結裝置", "Open NetEase AI and scan the code to link your device.")                                                                        \
    X(YUNXIN_BINDING_CHECKING, "正在檢查裝置繫結，請稍候…", "Checking device link. Please wait...")                                                                                        \
    X(YUNXIN_BINDING_SCAN, "請使用小程式掃描 QR Code繫結裝置\n完成繫結後即可使用此功能",                                                                                                           \
      "Scan with the mini program to link your device.\nThis feature is available once linking is complete.")                                                                              \
    X(YUNXIN_BINDING_RETRY, "暫時無法確認裝置繫結，正在重試\n請保持網路連線",                                                                                                              \
      "Unable to confirm the device link. Retrying...\nKeep your device connected to Wi-Fi.")                                                                                              \
    X(BOOK_FONT_DECREASE, "減小字號", "Smaller text")                                                                                                                                      \
    X(BOOK_FONT_INCREASE, "增加字號", "Larger text")                                                                                                                                       \
    X(BOOK_TURN_INTERVAL, "間隔", "Interval")                                                                                                                                              \
    X(BOOK_DEFAULT, "預設", "Default")                                                                                                                                                     \
    X(BOOK_DECREASE, "減小", "Decrease")                                                                                                                                                   \
    X(BOOK_INCREASE, "增加", "Increase")                                                                                                                                                   \
    X(BOOK_LETTER_GAP, "字間距", "Letter spacing")                                                                                                                                         \
    X(BOOK_INDENT, "首行縮排", "First-line indent")                                                                                                                                        \
    X(BOOK_AA_STRENGTH, "強度", "Strength")                                                                                                                                                \
    X(BOOK_AA_LOW, "弱", "Low")                                                                                                                                                            \
    X(BOOK_AA_MEDIUM, "中", "Medium")                                                                                                                                                      \
    X(BOOK_AA_HIGH, "強", "High")                                                                                                                                                          \
    X(BOOK_FOOTER_LAYOUT, "資訊佈局", "Information layout")                                                                                                                                \
    X(BOOK_FOOTER_BOTTOM, "全部底部", "All at bottom")                                                                                                                                     \
    X(BOOK_CHAPTER_LOADING, "章節內容載入中…", "Loading chapter…") \
    X(BOOK_FOOTER_SPLIT, "上下分欄", "Top and bottom") \
    X(BOOK_INFO_PERCENT, "百分比進度", "Percentage") \
    X(BOOK_INFO_PAGES, "頁碼", "Page number") \
    X(BOOK_INFO_SELECT, "選擇資訊", "Information") \
    X(BOOK_POSITION_SELECT, "選擇位置", "Position") \
    X(BOOK_POSITION_TOP_LEFT, "頂部左", "Top left") \
    X(BOOK_POSITION_TOP_CENTER, "頂部中", "Top center") \
    X(BOOK_POSITION_TOP_RIGHT, "頂部右", "Top right") \
    X(BOOK_POSITION_BOTTOM_LEFT, "底部左", "Bottom left") \
    X(BOOK_POSITION_BOTTOM_CENTER, "底部中", "Bottom center") \
    X(BOOK_POSITION_BOTTOM_RIGHT, "底部右", "Bottom right") \
    X(BOOK_APPLY_SETTINGS, "應用設定", "Apply settings") \
    X(BOOK_APPLY_SUCCEEDED, "應用成功", "Applied") \
    X(BOOK_APPLY_FAILED, "應用失敗", "Apply failed") \
    X(BOOK_CUSTOM_LAYOUT, "自訂佈局", "Custom layout") \
    X(BOOK_PREVIEW_BODY, "　　渭北春天樹，江東日暮雲。", "  Spring trees north of Wei; dusk clouds over Jiangdong.") \
    X(BOOK_UNDERLINE_POSITION, "上下位置", "Line position")                                                                                                                                \
    X(BOOK_INDENT_ONE, "1字", "1 char")                                                                                                                                                    \
    X(BOOK_INDENT_TWO, "2字", "2 chars")                                                                                                                                                   \
    X(BOOK_INDENT_THREE, "3字", "3 chars")                                                                                                                                                 \
    X(SETTINGS_TEST_FRONTLIGHT_START, "點選開啟", "Tap to turn on")                                                                                                                        \
    X(DEVICE_ACTIVATE_FIRST, "請先前往CloudZao app繫結裝置", "Please link your device in the CloudZao app first")                                                                          \
    X(XIAOZHI_ACTIVATE_FIRST, "請先前往xiaozhi.me繫結裝置", "Please link your device at xiaozhi.me first")                                                                                 \
    X(STORAGE_IO_ERROR, "SD 卡讀寫異常，請檢查後重試", "SD card read/write error. Check it and retry.")                                                                                                                       \
    X(AUDIO_SERVICE_NOT_READY, "音訊服務尚未就緒，請稍後重試", "Audio service is not ready. Try again shortly.")                                                                           \
    X(AUDIO_CALLBACK_UNAVAILABLE, "錄音回撥不可用，請重新進入應用", "Recording is unavailable. Reopen the app.")                                                                           \
    X(AUDIO_RECORDING_BUSY, "上一輪錄音尚未結束，請稍後重試",                                                                                                                              \
      "The previous recording is still finishing. Try again shortly.")                                                                                                                     \
    X(AUDIO_MIC_BUSY, "麥克風正被其他功能使用，請結束後重試",                                                                                                                              \
      "The microphone is in use. Stop the other recording and retry.")                                                                                                                     \
    X(AUDIO_RECORDING_MEMORY, "錄音記憶體不足，請稍後重試", "Not enough memory to record. Try again shortly.")                                                                               \
    X(AUDIO_PROCESSOR_FAILED, "錄音處理器初始化失敗，請重新進入應用",                                                                                                                      \
      "Recording initialization failed. Reopen the app.")                                                                                                                                  \
    X(TTF_SIZE_FAILED_FMT, "無法設定字號 %d", "Cannot set font size %d")                                                                                                                   \
    X(TTF_SD_IO_FAILED, "儲存卡讀寫失敗，請檢查儲存卡", "SD card read/write failed. Check the card.")                                                                                      \
    X(TTF_NO_GLYPHS_FMT, "字號 %d 無可用字形", "No glyphs available at size %d")                                                                                                           \
    X(TTF_WRITE_FAILED, "字型寫入失敗，請檢查儲存卡", "Cannot write font. Check the SD card.")                                                                                             \
    X(TTF_VERIFY_FAILED, "字型校驗失敗，請重新轉換", "Font verification failed. Convert again.")                                                                                           \
    X(TTF_TEMPLATE_INVALID, "範本字型無效，請重新匯入", "Invalid template font. Import it again.")                                                                                         \
    X(TTF_ENGINE_INIT_FAILED, "字型引擎初始化失敗", "Font engine initialization failed")                                                                                                   \
    X(TTF_SOURCE_OPEN_FAILED, "無法開啟源字型，請檢查字型檔案", "Cannot open source font. Check the file.")                                                                                \
    X(TTF_JOB_INVALID, "轉換任務無效，請重新轉換", "Invalid conversion job. Convert again.")                                                                                               \
    X(TTF_START_FAILED, "無法啟動轉換，請稍後重試", "Cannot start conversion. Try again shortly.")                                                                                         \
    X(TTF_CANCELLED, "轉換已取消", "Conversion cancelled")                                                                                                                                 \
    X(TTF_GLYPH_MEMORY, "字形快取記憶體不足，請減小字號", "Not enough memory for glyphs. Reduce the font size.")                                                                             \
    X(TTF_CANCELLED_OR_NO_SD, "轉換已取消或 SD 卡不可用", "Conversion cancelled or SD card unavailable")                                                                                   \
    X(ASSISTANT_PHOTO_FAILED, "無法拍照，請檢查相機後重試", "Cannot capture. Check the camera and retry.")                                                                               \
    X(ASSISTANT_PHOTO_BUSY, "拍照、錄音或上傳正在進行，請稍後重試",                                                                                                                        \
      "Capture, recording or upload in progress. Retry shortly.")                                                                                                                          \
    X(ASSISTANT_PHOTO_CLOSE, "請先關閉圖片預覽", "Close the image preview first.")                                                                                                         \
    X(ASSISTANT_PHOTO_UPLOADING, "正在上傳圖片…", "Uploading image…")                                                                                                                      \
    X(ASSISTANT_PHOTO_ANALYSIS_FAILED, "圖片分析失敗，照片已保留，請重試",                                                                                                                 \
      "Image analysis failed. Photo kept. Retry.")                                                                                                                                         \
    X(ASSISTANT_PHOTO_DISABLED, "識圖服務未開啟，照片已保留", "Image service is disabled. Photo kept.")                                                                                    \
    X(ASSISTANT_PHOTO_SENT, "圖片提問已傳送", "Image question sent.")                                                                                                                      \
    X(ASSISTANT_PHOTO_QUESTION_FAILED, "提問未傳送，照片已保留，請重試", "Question not sent. Photo kept. Retry.")                                                                          \
    X(ASSISTANT_PHOTO_HISTORY_FAILED, "圖片已上傳，未能加入聊天記錄，請重試",                                                                                                              \
      "Image uploaded but not added to chat. Retry.")                                                                                                                                      \
    X(ASSISTANT_PHOTO_UPLOAD_FAILED, "圖片上傳失敗，照片已保留，請重試", "Upload failed. Photo kept. Retry.")                                                                              \
    X(ASSISTANT_RELEASE_SEND, "鬆開傳送", "Release to send")                                                                                                                               \
    X(ASSISTANT_SEND, "傳送", "Send")                                                                                                                                                      \
    X(ASSISTANT_USER_PREFIX, "使用者：", "User: ")                                                                                                                                           \
    X(ASSISTANT_CONNECTING_HOLD, "正在連線語音服務，請繼續按住", "Connecting to voice service. Keep holding.")                                                                             \
    X(BOOK_IMPORT_TTF, "匯入 TTF", "Import TTF")                                                                                                                                           \
    X(BOOK_ORIENT_AUTO, "自動", "Auto")                                                                                                                                                    \
    X(BOOK_ORIENT_TITLE, "閱讀方向", "Orientation")                                                                                                                                        \
    X(BOOK_WRITING_HORIZONTAL, "橫排", "Horizontal")                                                                                                                                       \
    X(BOOK_WRITING_VERTICAL, "直排", "Vertical")                                                                                                                                           \
    X(BOOK_WRITING_TITLE, "文字排版", "Text layout")                                                                                                                                       \
    X(BOOK_TEXT_ALIGN, "對齊方式", "Alignment") \
    X(BOOK_TEXT_ALIGN_LEFT, "左對齊", "Left") \
    X(BOOK_TEXT_ALIGN_JUSTIFY, "兩端對齊", "Justified") \
    X(BOOK_INLINE_IMAGES, "頁內插圖", "Illustrations") \
    X(BOOK_ILLUSTRATION, "[插圖]", "[Illustration]") \
    X(BOOK_TEXT_DIRECTION, "文字方向", "Text direction")                                                                                                                                   \
    X(BOOK_TEXT_LEFT_TO_RIGHT, "從左往右", "Left to right")                                                                                                                                \
    X(BOOK_TEXT_RIGHT_TO_LEFT, "從右往左", "Right to left")                                                                                                                                \
    X(BOOK_TURN_SLIDE, "左右滑動", "Slide")                                                                                                                                                \
    X(BOOK_TURN_PUSH, "推白翻頁", "Wipe")                                                                                                                                                  \
    X(BOOK_TURN_TITLE, "翻頁設定", "Page turn settings")                                                                                                                                   \
    X(BOOK_SHAKE_TURN, "晃動翻頁", "Shake to turn")                                                                                                                                        \
    X(BOOK_SHAKE_LEVEL, "靈敏度", "Sensitivity")                                                                                                                                           \
    X(BOOK_AUTO_TURN, "定時翻頁", "Auto turn")                                                                                                                                             \
    X(BOOK_SPACING_TITLE, "行距設定", "Line spacing")                                                                                                                                      \
    X(BOOK_PARA_GAP_TITLE, "段距設定", "Paragraph gap")                                                                                                                                    \
    X(BOOK_BACKGROUND_GRID, "方格", "Grid")                                                                                                                                                \
    X(BOOK_BACKGROUND_DOTS, "點陣", "Dots")                                                                                                                                                \
    X(BOOK_BACKGROUND_TITLE, "閱讀背景", "Background")                                                                                                                                     \
    X(BOOK_CUSTOM, "自訂", "Custom")                                                                                                                                                     \
    X(BOOK_FONT_LOADING, "字型載入中…", "Loading fonts...")                                                                                                                                \
    X(BOOK_BOOKMARKS, "書簽", "Bookmarks")                                                                                                                                                 \
    X(BOOK_LAYOUT_WAIT, "正文正在編排，請稍後操作", "Laying out text. Try again shortly.")                                                                                                 \
    X(COMMON_MEMORY_RETRY, "記憶體不足，請稍後操作", "Not enough memory. Try again shortly.")                                                                                                \
    X(BOOK_BOOKMARKS_EMPTY, "暫無書簽", "No bookmarks")                                                                                                                                    \
    X(BOOK_DURATION_HM_FMT, "%u小時%u分鐘", "%uh %um")                                                                                                                                     \
    X(BOOK_READING_PROGRESS, "閱讀進度", "Reading progress")                                                                                                                               \
    X(BOOK_CHAPTER_PREV, "上一章", "Prev chapter")                                                                                                                                         \
    X(BOOK_CHAPTER_NEXT, "下一章", "Next chapter")                                                                                                                                         \
    X(BOOK_PAGE_PREV, "上一頁", "Previous page")                                                                                                                                           \
    X(BOOK_PAGE_NEXT, "下一頁", "Next page")                                                                                                                                               \
    X(BOOK_PAGE_FMT, "第%d頁", "Page %d")                                                                                                                                                  \
    X(BOOK_COMIC_SETTING_SAVED, "設定已儲存，漫畫暫不支援應用此項設定",                                                                                                                    \
      "Saved. This setting does not apply to comics.")                                                                                                                                     \
    X(BOOK_FONT_SELECT, "選擇字型", "Choose font")                                                                                                                                         \
    X(BOOK_READING_SETTINGS, "閱讀設定", "Reading settings")                                                                                                                               \
    X(BOOK_SELECTED_ITEMS_FMT, "已選 %u 項", "Selected %u")                                                                                                                                \
    X(BOOK_TAP_MENU_REQUIRED, "至少保留一個選單喚醒區域", "Keep at least one tap zone assigned to Menu.")                                                                                  \
    X(TTF_SOURCE, "源字型", "Source font")                                                                                                                                                 \
    X(TTF_OUTPUT, "輸出", "Output")                                                                                                                                                        \
    X(TTF_SUCCESS, "字型轉換成功，已加入字型清單", "Font converted and added to the font list.")                                                                                           \
    X(TTF_CONVERTING, "轉換中", "Converting")                                                                                                                                              \
    X(TTF_FAILED, "轉換失敗", "Conversion failed")                                                                                                                                         \
    X(TTF_EMPTY, "未找到 TTF/OTF 字型\n請放入 SD 卡 metalio/e-ink/fonts_ttf 目錄",                                                                                                         \
      "No TTF/OTF fonts found\nPlace fonts in metalio/e-ink/fonts_ttf on the SD card")                                                                                                     \
    X(TTF_SIZE_RANGE, "字號（20–80px）", "Font size (20–80px)")                                                                                                                            \
    X(TTF_OVERWRITE_HINT, "同名 .ef 檔案將被覆蓋。離開頁面或待機將取消轉換，請勿拔卡。\n直接應用會降低翻頁速度。",                                                                         \
      "Existing .ef files with the same name will be replaced. Leaving this page or entering standby cancels conversion. Keep the SD card inserted.\nApplying directly slows page turns.") \
    X(TTF_START, "開始轉換", "Convert")                                                                                                                                                    \
    X(TTF_APPLY, "直接應用", "Apply directly")                                                                                                                                             \
    X(TTF_APPLY_FAILED, "字型載入失敗，請檢查字型檔案或減小字號",                                                                                                                          \
      "Cannot load font. Check the file or reduce the size.")                                                                                                                              \
    X(TTF_OUTPUT_NAME_TOO_LONG, "輸出名稱過長或無效，請縮短源字型檔名後重試",                                                                                                            \
      "Output name too long or invalid. Shorten the source filename and retry.")                                                                                                           \
    X(TTF_GENERATING, "正在產生字型檔", "Generating font")                                                                                                                                   \
    X(TTF_PROGRESS_HINT, "轉換完成後，字型檔將加入字型清單。離開頁面或待機將取消轉換，請勿拔卡。",                                                                                           \
      "The converted font will appear in the font list. Leaving this page or entering standby cancels conversion. Keep the SD card inserted.")                                             \
    X(TTF_FAILED_FMT, "轉換失敗：%.60s", "Conversion failed: %.60s")                                                                                                                       \
    X(TTF_BACK_TO_LIST, "返回匯入清單", "Back to imports")                                                                                                                                 \
    X(BOOK_VIEW_COVER, "封面", "Covers")                                                                                                                                                   \
    X(BOOK_VIEW_LIST, "清單", "List")                                                                                                                                                      \
    X(BOOK_WEEK_READING, "本週閱讀", "This week")                                                                                                                                          \
    X(BOOK_MINUTES_FMT, "%.1f 分鐘", "%.1f min")                                                                                                                                           \
    X(BOOK_WEEK_MON, "一", "M")                                                                                                                                                            \
    X(BOOK_WEEK_TUE, "二", "T")                                                                                                                                                            \
    X(BOOK_WEEK_WED, "三", "W")                                                                                                                                                            \
    X(BOOK_WEEK_THU, "四", "T")                                                                                                                                                            \
    X(BOOK_WEEK_FRI, "五", "F")                                                                                                                                                            \
    X(BOOK_WEEK_SAT, "六", "S")                                                                                                                                                            \
    X(BOOK_WEEK_SUN, "日", "S")                                                                                                                                                            \
    X(BOOK_WEEK_DURATION, "本週閱讀時長", "This week")                                                                                                                                     \
    X(BOOK_TOTAL_DURATION, "總閱讀時長", "Total reading time")                                                                                                                             \
    X(TRANSFER_SD_CAPACITY_FAILED, "SD 卡容量讀取失敗", "Cannot read SD card capacity")                                                                                                    \
    X(TRANSFER_RECOVERY_FAILED, "目錄讀取或上傳恢復失敗", "Cannot read directory or recover uploads")                                                                                      \
    X(TRANSFER_DIRECTORY_MISSING, "目錄不存在", "Directory not found")                                                                                                                     \
    X(TRANSFER_DIRECTORY_FAILED, "目錄讀取失敗，請檢查 SD 卡後重新整理",                                                                                                                       \
      "Cannot read directory. Check the SD card and refresh.")                                                                                                                             \
    X(TRANSFER_DOWNLOAD_BUSY, "上傳期間暫不支援下載，請完成後重試",                                                                                                                        \
      "Wait for the upload to finish before downloading.")                                                                                                                                 \
    X(TRANSFER_READ_FAILED, "無法讀取", "Cannot read file")                                                                                                                                \
    X(TRANSFER_SD_FULL, "SD 卡空間不足，原檔案保留", "SD card is full. The original file is preserved.")                                                                                   \
    X(TRANSFER_MEMORY, "裝置記憶體不足，上傳已停止，原檔案保留；請稍後重試",                                                                                                                 \
      "Not enough memory. Upload stopped; the original file is preserved. Try again shortly.")                                                                                             \
    X(STORAGE_RESTART_REQUIRED, "記憶卡狀態異常，請重新啟動裝置後再試",                                                                                                                        \
      "SD card error. Restart the device and try again.")                                                                                                                                  \
    X(TRANSFER_WRITE_FAILED, "SD 卡寫入失敗，原檔案保留；請檢查記憶卡後重試",                                                                                                              \
      "SD card write failed. The original file is preserved. Check the card and retry.")                                                                                                   \
    X(TRANSFER_DISCONNECTED, "連線中斷，未提交的檔案已清理，原檔案保留",                                                                                                                   \
      "Disconnected. Uncommitted files were removed; the original file is preserved.")                                                                                                     \
    X(TRANSFER_UPLOAD_BUSY, "已有上傳在進行，請稍後重試", "An upload is in progress. Try again shortly.")                                                                                  \
    X(TRANSFER_INVALID_ID, "上傳任務標識無效", "Invalid upload ID")                                                                                                                        \
    X(TRANSFER_ALREADY_HANDLED, "此上傳任務已處理，請重新整理目錄確認結果",                                                                                                                    \
      "Upload already processed. Refresh the directory to check the result.")                                                                                                              \
    X(TRANSFER_ENCODING_UNSUPPORTED, "不支援此上傳編碼，請重新整理頁面重試",                                                                                                                   \
      "Unsupported upload encoding. Refresh the page and retry.")                                                                                                                          \
    X(TRANSFER_INVALID_FILE, "檔名、路徑或檔案大小無效", "Invalid file name, path or size")                                                                                              \
    X(TRANSFER_INVALID_SIZE, "檔案大小無效", "Invalid file size")                                                                                                                          \
    X(TRANSFER_SD_CAPACITY_UNAVAILABLE, "無法讀取 SD 卡容量", "Cannot read SD card capacity")                                                                                              \
    X(TRANSFER_EXISTS_CHOOSE, "已存在同名項目，請重新選擇處理方式",                                                                                                                        \
      "An item with this name already exists. Choose how to proceed.")                                                                                                                     \
    X(TRANSFER_TARGET_CHECK_FAILED, "無法檢查目標檔案", "Cannot check the destination file")                                                                                               \
    X(TRANSFER_TEMP_FAILED, "無法建立臨時檔案，原檔案保留",                                                                                                                                \
      "Cannot create temporary file. The original file is preserved.")                                                                                                                     \
    X(TRANSFER_INCOMPLETE, "上傳不完整，原檔案保留", "Incomplete upload. The original file is preserved.")                                                                                 \
    X(TRANSFER_CANCELLED, "上傳已取消，原檔案保留", "Upload cancelled. The original file is preserved.")                                                                                   \
    X(TRANSFER_TARGET_CHANGED, "同名項目已變化，請重新上傳", "The destination item has changed. Upload again.")                                                                            \
    X(TRANSFER_TARGET_CHECK_PRESERVED, "無法檢查目標檔案，原檔案保留",                                                                                                                     \
      "Cannot check the destination file. The original file is preserved.")                                                                                                                \
    X(TRANSFER_BACKUP_FAILED, "無法保護原檔案，已取消覆蓋",                                                                                                                                \
      "Cannot back up the original file. Replacement cancelled.")                                                                                                                          \
    X(TRANSFER_COMMIT_FAILED, "提交失敗，原檔案保留", "Save failed. The original file is preserved.")                                                                                      \
    X(TRANSFER_RESTORE_FAILED, "提交失敗，原檔案備份已保留，恢復 SD 卡後重新整理目錄重試",                                                                                                     \
      "Save failed. The original backup is preserved. Restore the SD card, refresh and retry.")                                                                                            \
    X(TRANSFER_INVALID_STREAM, "壓縮流或資料長度錯誤，原檔案保留",                                                                                                                         \
      "Invalid compressed data or length. The original file is preserved.")                                                                                                                \
    X(TRANSFER_UPLOAD_MISSING, "未找到此連線的上傳任務", "No upload found for this connection")                                                                                            \
    X(TRANSFER_INVALID_COMMAND, "上傳命令無效", "Invalid upload command")                                                                                                                  \
    X(TRANSFER_PATH_BUSY, "此路徑正在上傳，請完成後重試", "An upload is using this path. Wait for it to finish.")                                                                          \
    X(TRANSFER_CREATE_FAILED, "建立失敗", "Creation failed")                                                                                                                               \
    X(TRANSFER_DELETE_ROOT_INVALID, "路徑無效或不允許刪除根目錄",                                                                                                                          \
      "Invalid path or root directory deletion is not allowed")                                                                                                                            \
    X(TRANSFER_DIRECTORY_BUSY, "此路徑包含正在上傳的檔案，請完成後重試",                                                                                                                   \
      "This directory contains an active upload. Wait for it to finish.")                                                                                                                  \
    X(TRANSFER_DELETE_PARTIAL,                                                                                                                                                             \
      "部分項目未刪除，可能是檔案使用中、路徑過長或 SD 卡異常；已刪除內容無法恢復，請重新整理確認",                                                                                            \
      "Some items could not be deleted. Files may be in use, paths too long, or the SD card faulty. Deleted items cannot be restored. Refresh to check.")                                  \
    X(TRANSFER_PATH_UNAVAILABLE, "路徑過長或目錄暫不可用", "Path is too long or directory is unavailable")                                                                                 \
    X(TRANSFER_EXISTS, "已存在同名項目", "An item with this name already exists")                                                                                                          \
    X(TRANSFER_ITEM_CHECK_FAILED, "無法檢查目標項目", "Cannot check the destination item")                                                                                                 \
    X(TRANSFER_RENAME_FAILED, "改名失敗", "Rename failed")                                                                                                                                 \
    X(TRANSFER_MOVE_SELF, "不能移動到自身或子目錄", "Cannot move into itself or a subdirectory")                                                                                           \
    X(TRANSFER_DEST_UNAVAILABLE, "路徑過長或目標目錄暫不可用", "Path is too long or destination is unavailable")                                                                           \
    X(TRANSFER_DEST_EXISTS, "目標已存在同名項目", "An item with this name already exists at the destination")                                                                              \
    X(TRANSFER_MOVE_FAILED, "移動失敗", "Move failed")                                                                                                                                     \
    X(TRANSFER_HOTSPOT_STOPPING, "熱點正在關閉", "Hotspot is shutting down")                                                                                                               \
    X(TRANSFER_REQUEST_BUSY, "檔案請求繁忙，請稍後重試", "File service is busy. Try again shortly.")                                                                                       \
    X(CLOUD_WIFI_PREPARING, "正在準備WIFI傳輸…", "Preparing Wi-Fi transfer...")                                                                                                            \
    X(CLOUD_TAB_WIFI, "WIFI傳輸", "Wi-Fi")                                                                                                                                                 \
    X(COMMON_RESTART, "重新啟動", "Restart")                                                                                                                                                   \
    X(NETWORK_SCANNING_SHORT, "正在掃描", "Scanning")                                                                                                                                      \
    X(NETWORK_SAVED_COUNT_FMT, "已儲存（%d）", "Saved (%d)")                                                                                                                               \
    X(NETWORK_UNSAVED_COUNT_FMT, "未儲存（%d）", "Unsaved (%d)")                                                                                                                           \
    X(NETWORK_NO_SAVED_NEARBY, "附近暫無已儲存網路", "No saved networks nearby")                                                                                                           \
    X(NETWORK_NO_UNSAVED_NEARBY, "附近暫無未儲存網路", "No unsaved networks nearby")                                                                                                       \
    X(NETWORK_TRANSFER_READY, "WIFI傳輸已就緒", "Wi-Fi transfer is ready")                                                                                                                 \
    X(NETWORK_TRANSFER_OPEN_HINT, "手機或電腦連線同一WIFI\n掃描 QR Code或用瀏覽器開啟下方網址",                                                                                                    \
      "Connect your phone or computer to the same Wi-Fi network.\nScan the code or open the address below in a browser.")                                                                  \
    X(NETWORK_TRANSFER_STOP_HINT, "切換傳輸方式或退出傳輸頁將停止傳輸",                                                                                                                    \
      "Switching transfer mode or leaving this page stops the transfer.")                                                                                                                  \
    X(NETWORK_BACK_TO_LIST, "返回清單", "Back to list")                                                                                                                                    \
    X(NETWORK_CURRENT_SSID_FMT, "目前網路：%s", "Network: %s")                                                                                                                             \
    X(QUICK_ENABLED, "已開啟", "On")                                                                                                                                                       \
    X(QUICK_DISABLED, "已關閉", "Off")                                                                                                                                                     \
    X(QUICK_SWITCHING, "切換中", "Switching")                                                                                                                                              \
    X(QUICK_FAILED, "請重試", "Retry")                                                                                                                                                     \
    X(QUICK_CONNECTED, "已連線", "Connected")                                                                                                                                              \
    X(QUICK_CONNECTING, "連線中", "Connecting")                                                                                                                                            \
    X(QUICK_DISCONNECTED, "未連線", "Offline")                                                                                                                                             \
    X(SETTINGS_DISPLAY_GRAY_HINT, "清除畫面後顯示 16 階原生灰度；00 為黑，15 為白。",                                                                                                          \
      "After clearing, 16 native gray levels are displayed: 00 is black; 15 is white.")                                                                                                    \
    X(SETTINGS_DISPLAY_BUSY, "顯示忙碌，請稍後重試。", "Display is busy. Try again shortly.")                                                                                                \
    X(SETTINGS_TEST_DISPLAY, "顯示測試", "Display test")                                                                                                                                   \
    X(SETTINGS_DISPLAY_START_HINT, "點選「16 階灰階」開始測試。\n下方應顯示從黑到白的 16 條灰階，編號 00–15。",                                                                              \
      "Tap 16 gray levels to start.\n16 bars from black to white should appear below, numbered 00–15.")                                                                                    \
    X(SETTINGS_DISPLAY_GRAY, "16 階灰階", "16 gray levels")                                                                                                                                \
    X(SETTINGS_DISPLAY_DITHER, "點陣灰階對照", "Dither comparison")                                                                                                                        \
    X(SETTINGS_DISPLAY_DITHER_HINT, "黑白點陣對照：用黑白畫素模擬灰度。",                                                                                                                  \
      "Dither comparison: black and white pixels simulate gray levels.")                                                                                                                   \
    X(SETTINGS_DISPLAY_RETEST_HINT, "可重複點選測試；NEXT 重測，PREV 返回。",                                                                                                              \
      "Tap to repeat. NEXT retests; PREV goes back.")                                                                                                                                      \
    X(WB_STATUS_QUERYING, "（狀態查詢中）", "(Checking)")                                                                                                                                  \
    X(WB_STATUS_FAILED, "（查詢失敗）", "(Check failed)")                                                                                                                                  \
    X(WB_STATUS_ONLINE, "（線上）", "(Online)")                                                                                                                                            \
    X(WB_STATUS_OFFLINE, "（離線）", "(Offline)")                                                                                                                                          \
    X(WB_STATUS_UNKNOWN, "（未知）", "(Unknown)")                                                                                                                                          \
    X(WB_AUTH_CHECKING, "正在檢查 WorkBuddy 授權…", "Checking WorkBuddy authorization...")                                                                                                 \
    X(WB_SYNC_MESSAGES, "同步訊息", "Sync messages")                                                                                                                                       \
    X(WB_REFRESHING, "重新整理中", "Refreshing")                                                                                                                                               \
    X(WB_AUTH_SAVED_CHECKING, "裝置授權已儲存，正在確認電腦連線…",                                                                                                                         \
      "Authorization saved. Checking the computer connection...")                                                                                                                          \
    X(WB_CONNECTED, "電腦已連線，可以開始使用。", "Computer connected. Ready to use.")                                                                                                     \
    X(WB_BOUND_OFFLINE, "裝置已繫結，電腦暫未連線。\n請在電腦開啟對應帳號的 WorkBuddy，連線後從選單「同步訊息」重試。",                                                                      \
      "Device linked; computer is offline.\nOpen WorkBuddy on your computer with the linked account, then choose Sync messages from the menu.")                                            \
    X(WB_BOUND_CONNECT_FAILED, "裝置已繫結，暫時無法連線電腦：\n", "Device linked. Cannot connect to the computer:\n")                                                                     \
    X(WB_RELINK_HINT, "\n\n處理提示中的問題後，再點選右上角選單「重新繫結」。",                                                                                                              \
      "\n\nResolve the issue, then choose Relink from the top-right menu.")                                                                                                                \
    X(WB_SYNC_RETRY_HINT, "\n\n無需重複掃描 QR Code，可從選單「同步訊息」重試。",                                                                                                                    \
      "\n\nChoose Sync messages from the menu to retry. No need to scan again.")                                                                                                           \
    X(WB_QR_GENERATING, "正在產生新的授權QR Code…", "Generating a new authorization code...")                                                                                               \
    X(WB_SCAN_FRIEND, "請朋友掃描 QR Code，用自己的帳號完成授權",                                                                                                                                  \
      "Ask your friend to scan and authorize with their own account.")                                                                                                                     \
    X(WB_SCAN_AUTHORIZE, "請用手機掃描 QR Code登入並授權", "Scan with your phone to sign in and authorize.")                                                                                       \
    X(WB_AUTH_INCOMPLETE, "授權未完成，請重新整理QR Code重試", "Authorization incomplete. Refresh the code and retry.")                                                                         \
    X(WB_QR_EXPIRED, "QR Code已過期，請點選重新整理", "Code expired. Tap Refresh.")                                                                                                             \
    X(WB_AUTH_RECONNECTING, "網路暫時中斷，正在重新查詢授權…",                                                                                                                             \
      "Connection interrupted. Checking authorization again...")                                                                                                                           \
    X(WB_AUTHORIZE_PHONE, "請在手機上完成騰訊 WorkBuddy 授權",                                                                                                                             \
      "Complete Tencent WorkBuddy authorization on your phone.")                                                                                                                           \
    X(WB_WAIT_CLOSE, "正在等待上一次連線關閉…", "Waiting for the previous connection to close...")                                                                                         \
    X(WB_WAIT_MEMORY, "記憶體不足，正在等待資源釋放…", "Not enough memory. Waiting for resources...")                                                                                        \
    X(WB_RELINK_PREPARING, "正在準備重新繫結…", "Preparing to relink...")                                                                                                                  \
    X(WB_LINK_CHECKING, "正在檢查繫結，請稍候…", "Checking device link. Please wait...")                                                                                                   \
    X(WB_REPLY_INTERRUPTED, "助理指令已受理，但自動讀取中斷：\n",                                                                                                                          \
      "Request accepted, but reply retrieval was interrupted:\n")                                                                                                                          \
    X(WB_TASK_CONTINUES_HINT, "\n\n助理任務可能繼續執行。可從選單「同步訊息」檢視，請勿重複傳送同一指令。",                                                                                  \
      "\n\nThe task may still be running. Choose Sync messages to check. Avoid sending the same request again.")                                                                           \
    X(WB_REPLY_TIMEOUT,                                                                                                                                                                    \
      "助理指令已受理，三分鐘內暫未讀到回覆。助理任務仍可能繼續執行，稍後可從選單「同步訊息」檢視，請勿重複傳送同一指令。",                                                                  \
      "Request accepted, but no reply received within three minutes. The task may still be running. Choose Sync messages later to check. Avoid sending the same request again.")           \
    X(WB_RECORDING_CANCELLED, "錄音已取消", "Recording cancelled")                                                                                                                         \
    X(AUDIO_MODULE_INIT_FAILED, "音訊模組初始化失敗，請檢查模組連線後重新啟動裝置",                                                                                                            \
      "Audio module initialization failed. Check the connection and restart the device.")                                                                                                  \
    X(AUDIO_MODULE_NOT_READY, "音訊模組尚未就緒，請稍後重試", "Audio module is not ready. Try again shortly.")                                                                             \
    X(WB_RECORDING_TASK_BUSY, "錄音任務暫忙，請稍後重試", "Recording is busy. Try again shortly.")                                                                                         \
    X(WB_SEND_UNCONFIRMED_HINT, "\n\n傳送結果尚未確認，請先檢視助理訊息，避免重複傳送同一指令。",                                                                                          \
      "\n\nDelivery is unconfirmed. Check assistant messages before sending the request again.")                                                                                           \
    X(WB_RECOGNITION_INCOMPLETE_HINT, "\n\n本次辨識未完成，指令未傳送到電腦。",                                                                                                            \
      "\n\nRecognition did not finish. The request was not sent to the computer.")                                                                                                         \
    X(WB_PREVIOUS_CLOSING, "上一輪連線正在關閉，請稍後再試", "The previous connection is closing. Try again shortly.")                                                                     \
    X(WB_CONTEXT_MEMORY, "請求上下文記憶體不足，請稍後再試", "Not enough memory for the request. Try again shortly.")                                                                        \
    X(WB_TASK_MEMORY, "語音或訊息任務記憶體不足，請稍後再試",                                                                                                                                \
      "Not enough memory for voice or messages. Try again shortly.")                                                                                                                       \
    X(WB_HOLD_TO_SPEAK_HINT, "請持續按住，看到傾聽波形後再說話（至少半秒）",                                                                                                               \
      "Keep holding. Speak after the listening waveform appears (at least half a second).")                                                                                                \
    X(WB_RECORDING_FINISH_BUSY, "錄音收尾任務暫忙，請稍後重試", "Recording is finishing. Try again shortly.")                                                                              \
    X(WB_MINUTE_SUFFIX, " 分鐘", " min")                                                                                                                                                   \
    X(WB_SECOND_SUFFIX, " 秒", " sec")                                                                                                                                                     \
    X(WB_CONFIRM_PHONE, "請在手機上確認繫結", "Confirm the device link on your phone.")                                                                                                    \
    X(WB_QR_VALIDITY_PREFIX, "手機掃描 QR Code繫結助理\nQR Code有效期 ",                                                                                                                            \
      "Scan with your phone to link the assistant\nCode valid for ")                                                                                                                       \
    X(WB_QR_FAILED, "QR Code產生失敗，請點選重新整理重試。", "Cannot generate code. Tap Refresh to retry.")                                                                                     \
    X(WB_QR_DISPLAY_FAILED, "QR Code暫時無法顯示", "Cannot display the code")                                                                                                               \
    X(WB_RELINK_WAIT, "正在準備重新繫結，請稍候…", "Preparing to relink. Please wait...")                                                                                                  \
    X(WB_RECOGNIZING, "正在辨識…", "Recognizing...")                                                                                                                                       \
    X(WB_SYNCING, "正在同步訊息…", "Syncing messages...")                                                                                                                                  \
    X(WB_SENDING, "正在傳送…", "Sending...")                                                                                                                                               \
    X(WB_PROCESSING, "助理正在處理…", "Assistant is working...")                                                                                                                           \
    X(WB_NO_MESSAGES, "暫無可同步的文字訊息", "No text messages to sync")                                                                                                                  \
    X(WB_SYNCED, "訊息已同步", "Messages synced")                                                                                                                                          \
    X(WB_LAYOUT_FAILED, "訊息排版失敗，請稍後重試", "Cannot lay out messages. Try again shortly.")                                                                                         \
    X(WB_RELINK, "重新繫結", "Relink")                                                                                                                                                     \
    X(WB_RELINK_TITLE, "重新繫結助理帳號？", "Relink the assistant account?")                                                                                                              \
    X(WB_RELINK_WARNING, "新帳號授權成功前，保留原繫結。已提交的任務可能繼續執行。",                                                                                                       \
      "The current link is kept until the new account is authorized. Submitted tasks may continue running.")                                                                               \
    X(WB_RELINK_CANCEL, "暫不更換", "Keep current")                                                                                                                                        \
    X(WB_RELINK_CONTINUE, "繼續繫結", "Continue")                                                                                                                                          \
    X(WB_SCAN_LINK, "請使用手機掃描 QR Code繫結", "Scan with your phone to link the device.")                                                                                                      \
    X(WB_STOPPED_HINT, "本次錄音或等待已停止。已提交的任務可能繼續執行，可同步訊息檢視。",                                                                                                 \
      "Recording or waiting stopped. Submitted tasks may continue running. Sync messages to check.")                                                                                       \
    X(WB_STOPPED, "已停止錄音或等待，可繼續對話", "Recording or waiting stopped. You can continue chatting.")                                                                              \
    X(WB_WELCOME_READY, "已經準備好了，隨時可以開始對話。", "Ready whenever you are. Start a conversation.")                                                                               \
    X(WB_WELCOME_TASK, "今天想處理些什麼？我來幫你一起完成。", "What would you like to work on today?")                                                                                    \
    X(WB_WELCOME_IDEAS, "有什麼想法或安排，都可以說給我聽。", "Tell me about your ideas or plans.")                                                                                        \
    X(WB_HISTORY_MEMORY, "歷史記憶體不足，請稍後重試", "Not enough memory for chat history. Try again shortly.")                                                                             \
    X(WB_ME_PREFIX, "我：", "Me: ")                                                                                                                                                        \
    X(WB_ASSISTANT_PREFIX, "助理：", "Assistant: ")                                                                                                                                        \
    X(AUDIO_SERVICE_START_FAILED, "音訊服務啟動失敗，請稍後重試", "Audio service failed to start. Try again shortly.")                                                                     \
    X(WB_STORAGE_TASK_BUSY, "裝置儲存任務暫忙，請稍後重試", "Device storage task is busy. Try again shortly.")                                                                             \
    X(WB_STORAGE_BUSY, "裝置儲存暫忙，請稍後重試", "Device storage is busy. Try again shortly.")                                                                                           \
    X(WB_ENDPOINT_MISSING, "尚未設定 WorkBuddy 服務位址", "WorkBuddy service address is not configured.")                                                                                  \
    X(WB_NETWORK_SETTINGS_HINT, "網路未連線，請先在設定中連線網路", "No network. Connect in Settings first.")                                                                              \
    X(WB_CONNECTION_CREATE_FAILED, "無法建立網路連線，請稍後再試",                                                                                                                         \
      "Cannot create a network connection. Try again shortly.")                                                                                                                            \
    X(WB_SERVICE_TIMEOUT, "服務連線失敗或請求逾時，請稍後重試",                                                                                                                            \
      "Service connection failed or request timed out. Try again shortly.")                                                                                                                \
    X(WB_RESPONSE_TIMEOUT, "等待服務回應逾時，請稍後重試", "Service response timed out. Try again shortly.")                                                                               \
    X(WB_RESPONSE_READ_FAILED, "服務回應讀取失敗，請稍後重試", "Cannot read service response. Try again shortly.")                                                                         \
    X(WB_RESPONSE_TOO_LONG, "服務回應過長，請稍後重試", "Service response is too long. Try again shortly.")                                                                                \
    X(WB_HTTP_ERROR_PREFIX, "服務暫時不可用（HTTP ", "Service unavailable (HTTP ")                                                                                                         \
    X(WB_RESPONSE_INVALID, "服務返回異常，請稍後重試", "Invalid service response. Try again shortly.")                                                                                     \
    X(WB_NO_REPLY, "服務沒有傳回回覆，請稍後重試", "No reply from the service. Try again shortly.")                                                                                        \
    X(WB_VOICE_ENDPOINT_MISSING, "尚未設定即時語音服務位址", "Live voice service address is not configured.")                                                                              \
    X(WB_TOKEN_MISSING_SCAN, "裝置授權憑證缺失，請重新掃描 QR Code授權",                                                                                                                           \
      "Authorization credentials are missing. Scan again to authorize.")                                                                                                                   \
    X(WB_VOICE_ENDPOINT_INVALID, "即時語音服務位址格式無效", "Invalid live voice service address")                                                                                         \
    X(WB_RECORDING_BUFFER_MEMORY, "錄音快取記憶體不足，請稍後再試",                                                                                                                          \
      "Not enough recording buffer memory. Try again shortly.")                                                                                                                            \
    X(WB_TOKEN_NOT_SAVED, "裝置尚未儲存授權憑證", "No authorization credentials saved on the device")                                                                                      \
    X(WB_ONLINE_STATUS_INVALID, "服務沒有返回有效的電腦線上狀態",                                                                                                                          \
      "Service returned no valid computer connection status.")                                                                                                                             \
    X(WB_AUTH_STATUS_MISSING, "服務未返回裝置授權狀態", "Service returned no device authorization status.")                                                                                \
    X(WB_SCAN_CANCELLED, "掃描 QR Code請求已取消", "Scan request cancelled")                                                                                                                       \
    X(WB_RELINK_UNSUPPORTED, "服務暫不支援重新繫結，請聯絡管理員更新服務",                                                                                                                 \
      "Relinking is unavailable. Ask the administrator to update the service.")                                                                                                            \
    X(WB_QR_RESPONSE_INVALID, "服務返回的掃描 QR Code資訊無效", "Service returned invalid scan information.")                                                                                      \
    X(WB_AUTH_SAVE_FAILED, "無法儲存裝置授權，請釋放儲存空間後重試",                                                                                                                       \
      "Cannot save device authorization. Free storage space and retry.")                                                                                                                   \
    X(WB_SCAN_SESSION_INVALID, "掃描 QR Code會話無效，請重新整理QR Code", "Invalid scan session. Refresh the code.")                                                                                    \
    X(WB_AUTH_STATUS_INVALID, "服務返回的授權狀態無效，請重新整理QR Code",                                                                                                                      \
      "Invalid authorization status. Refresh the code.")                                                                                                                                   \
    X(WB_TOKEN_SAVE_FAILED, "授權成功但裝置憑證儲存失敗，請重新進入應用重試",                                                                                                              \
      "Authorized, but credentials could not be saved. Reopen the app and retry.")                                                                                                         \
    X(WB_ENTER_QUESTION, "請先輸入問題", "Enter a question first.")                                                                                                                        \
    X(WB_QUESTION_INVALID, "問題過長或包含無效字元，請縮短後重試",                                                                                                                         \
      "Question is too long or contains invalid characters. Shorten it and retry.")                                                                                                        \
    X(WB_AUTHORIZE_FIRST, "請先掃描 QR Code登入並授權 WorkBuddy", "Scan to sign in and authorize WorkBuddy first.")                                                                                \
    X(WB_TEXT_MEMORY, "記憶體不足，暫時無法傳送文字", "Not enough memory to send text.")                                                                                                     \
    X(WB_MESSAGE_INVALID, "訊息格式不正確，請更新服務後重試", "Invalid message format. Update the service and retry.")                                                                     \
    X(WB_REQUEST_ID_INVALID, "電腦受理編號無效，無法自動讀取回覆",                                                                                                                         \
      "Invalid computer request ID. Cannot retrieve replies automatically.")                                                                                                               \
    X(WB_TOKEN_MISSING, "裝置授權憑證缺失，請重新授權", "Authorization credentials are missing. Authorize again.")                                                                         \
    X(WB_AUTO_REPLY_UNAVAILABLE, "自動回覆介面尚不可用，請先更新Java服務；可點電腦訊息手動檢視",                                                                                           \
      "Automatic replies are unavailable. Update the Java service, or sync messages manually.")                                                                                            \
    X(WB_AUTO_REPLY_MISMATCH, "自動回覆資料與本次受理編號不相符，請稍後手動檢視電腦訊息",                                                                                                  \
      "Reply does not match this request. Sync messages manually later.")                                                                                                                  \
    X(WB_VOICE_RESPONSE_FORMAT, "即時語音回應格式異常", "Invalid live voice response format")                                                                                              \
    X(WB_VOICE_RESPONSE_INVALID, "即時語音回應無效", "Invalid live voice response")                                                                                                        \
    X(WB_VOICE_SESSION_MISMATCH, "即時語音會話編號不相符", "Live voice session ID mismatch")                                                                                               \
    X(WB_VOICE_RECOGNITION_FAILED, "即時語音辨識失敗，請重新說話", "Live voice recognition failed. Speak again.")                                                                          \
    X(WB_VOICE_TEXT_INVALID, "即時辨識文字為空、過長或順序錯誤",                                                                                                                           \
      "Recognized text is empty, too long or out of order.")                                                                                                                               \
    X(WB_VOICE_VERSION, "即時語音協議版本不相容，請更新Java服務",                                                                                                                          \
      "Incompatible live voice protocol. Update the Java service.")                                                                                                                        \
    X(WB_VOICE_BUFFER_FAILED, "即時錄音緩衝申請失敗", "Cannot allocate live recording buffer")                                                                                             \
    X(WB_VOICE_NETWORK_HINT, "網路未連線，請重新連線後說話", "No network. Reconnect before speaking.")                                                                                     \
    X(WB_VOICE_CONNECTION_CREATE, "無法建立即時語音連線", "Cannot create live voice connection")                                                                                           \
    X(WB_VOICE_TRANSFER_FAILED, "即時語音傳輸異常，請重新說話", "Live voice transfer failed. Speak again.")                                                                                \
    X(WB_VOICE_CONNECTION_FAILED, "即時語音連線失敗，請檢查Java版本、WebSocket代理和裝置授權",                                                                                             \
      "Live voice connection failed. Check the Java service version, WebSocket proxy and device authorization.")                                                                           \
    X(WB_VOICE_EARLY_END, "辨識提前結束，指令未傳送", "Recognition ended early. Request not sent.")                                                                                        \
    X(WB_VOICE_DISCONNECTED, "語音連線中斷，指令未傳送，請重新說話",                                                                                                                       \
      "Voice disconnected. Request not sent. Speak again.")                                                                                                                                \
    X(WB_VOICE_READY_TIMEOUT, "等待語音服務就緒逾時，請稍後重試",                                                                                                                          \
      "Voice service did not become ready in time. Try again shortly.")                                                                                                                    \
    X(WB_VOICE_FINAL_TIMEOUT, "等待最終辨識結果逾時，請重新說話", "Final recognition result timed out. Speak again.")                                                                      \
    X(WB_VOICE_OVERFLOW, "即時音訊待發送緩衝已滿，請檢查網路後重試",                                                                                                                       \
      "Pending audio buffer is full. Check the network and retry.")                                                                                                                        \
    X(WB_VOICE_BUFFER_UNAVAILABLE, "即時錄音緩衝不可用，請重新進入應用",                                                                                                                   \
      "Live recording buffer is unavailable. Reopen the app.")                                                                                                                             \
    X(WB_VOICE_PACKET_INVALID, "錄音資料無效，請重新進入應用", "Recording data is invalid. Reopen the app.")                                                                               \
    X(WB_VOICE_SEND_FAILED, "即時音訊傳送失敗，請重新說話", "Live audio send failed. Speak again.")                                                                                        \
    X(WB_AUDIO_CAPTURE_FAILED, "語音採集或編碼失敗，請重新說話", "Audio capture or encoding failed. Speak again.")                                                                         \
    X(WB_VOICE_TOO_SHORT, "錄音不足半秒，請按住並說話更久",                                                                                                                                \
      "Recording is shorter than half a second. Hold and speak longer.")                                                                                                                   \
    X(WB_VOICE_INCOMPLETE, "錄音傳送位元組數不相符，請重新說話",                                                                                                                             \
      "Sent audio byte count does not match the recording. Speak again.")                                                                                                                  \
    X(WB_VOICE_FINISH_FAILED, "語音結束確認傳送失敗", "Cannot send end-of-voice confirmation")                                                                                             \
    X(WB_VOICE_CANCELLED, "本次語音已取消，指令未傳送", "Voice cancelled. Request not sent.")                                                                                              \
    X(BOOK_BOOKMARK_LAYOUT_BUSY, "正文正在編排，請稍後新增書簽", "Laying out text. Add the bookmark shortly.")                                                                             \
    X(BOOK_BOOKMARK_ADD_MEMORY, "記憶體不足，無法新增書簽", "Not enough memory to add a bookmark")                                                                                           \
    X(BOOK_BOOKMARK_LOCATE_FAILED, "無法定位書簽，請檢查書籍是否發生變化",                                                                                                                 \
      "Cannot locate bookmark. Check whether the book has changed.")                                                                                                                       \
    X(ASSISTANT_AI_PREFIX, "AI：", "AI: ")                                                                                                                                                 \
    X(BOOK_BOOKMARK_IMAGE_SUFFIX, "（圖片或章節頁）", " (Image or chapter page)")                                                                                                          \
    X(BOOK_BOOKMARK_IMAGE, "圖片或章節頁", "Image or chapter page")                                                                                                                        \
    X(WIFI_DISABLED_RETRY, "Wi-Fi 已關閉，請開啟 Wi-Fi 後重試", "Wi-Fi is off. Turn it on and try again.")                                                                                 \
    X(AUDIO_INIT_FAILED, "音訊初始化失敗", "Audio initialization failed")                                                                                                                  \
    X(SETTINGS_TEST_CAMERA_DETECTED, "已偵測到", "Detected")                                                                                                                               \
    X(SETTINGS_TEST_CAMERA_NOT_DETECTED, "未偵測到", "Not detected")                                                                                                                       \
    X(SETTINGS_TEST_CAMERA_SHOT, "拍照", "Capture")                                                                                                                                        \
    X(SETTINGS_TEST_CAMERA_RESULT, "拍照結果", "Camera result")                                                                                                                            \
    X(SETTINGS_TEST_CAPTURING, "拍照中…", "Capturing…")                                                                                                                                    \
    X(SETTINGS_TEST_DETECTING, "偵測中…", "Detecting…")                                                                                                                                    \
    X(SETTINGS_TEST_TASK_CREATE_FAIL, "任務建立失敗", "Task creation failed")                                                                                                              \
    X(SETTINGS_TEST_CELL_EXT, "4G·外接", "4G·External")                                                                                                                                    \
    X(SETTINGS_TEST_CELL_INT, "4G·內建", "4G·Internal")                                                                                                                                    \
    X(SETTINGS_TEST_SCANNING, "掃描中…", "Scanning…")                                                                                                                                      \
    X(SETTINGS_TEST_WIFI_CLOSE, "關閉", "Close")                                                                                                                                           \
    X(SETTINGS_TEST_WIFI_COUNT_FMT, "共 %d 個網路", "%d network(s)")                                                                                                                       \
    X(SETTINGS_TEST_WIFI_FOUND_FMT, "發現 %d 個", "Found %d")                                                                                                                              \
    X(SETTINGS_TEST_WIFI_NEARBY, "附近 WiFi", "Nearby Wi-Fi")                                                                                                                              \
    X(SETTINGS_TEST_WIFI_NEXT, "下頁", "Next")                                                                                                                                             \
    X(SETTINGS_TEST_WIFI_NONE, "未發現網路", "No networks")                                                                                                                                \
    X(SETTINGS_TEST_WIFI_PREV, "上頁", "Prev")                                                                                                                                             \
    X(SETTINGS_TEST_WIFI_RESCAN, "重掃", "Rescan")                                                                                                                                         \
    X(SETTINGS_TEST_WIFI_SCANNING, "正在掃描…", "Scanning…")                                                                                                                               \
    X(SETTINGS_TEST_WIFI_SCAN_FAIL, "掃描失敗", "Scan failed")                                                                                                                             \
    X(REGISTERING_NETWORK, "等待網路...", "Waiting for network...")                                                                                                                        \
    X(SETTINGS_NET_CFUN0, "正在關閉射頻…\nAT+CFUN=0", "RF off…\nAT+CFUN=0")                                                                                                                \
    X(SETTINGS_NET_CFUN0_FAIL, "AT+CFUN=0 執行失敗", "AT+CFUN=0 failed")                                                                                                                   \
    X(SETTINGS_NET_CFUN1, "正在重新搜網…\nAT+CFUN=1", "Searching network…\nAT+CFUN=1")                                                                                                     \
    X(SETTINGS_NET_CFUN1_FAIL, "恢復4G通訊失敗，請重試或重新啟動裝置",                                                                                                                         \
      "Could not restore 4G. Retry or restart the device.")                                                                                                                                \
    X(SETTINGS_NET_CUR_DASH, "目前：--", "Current: --")                                                                                                                                    \
    X(SETTINGS_NET_ECSIMCFG_FAIL, "AT+ECSIMCFG 執行失敗", "AT+ECSIMCFG failed")                                                                                                            \
    X(SETTINGS_NET_MODE_4G, "4G 上網", "Cellular")                                                                                                                                         \
    X(SETTINGS_NET_MODE_WIFI, "WiFi 上網", "Wi-Fi")                                                                                                                                        \
    X(SETTINGS_NET_NOT_4G, "目前不在 4G 模式，無法切換", "Not in 4G mode, cannot switch")                                                                                                  \
    X(SETTINGS_NET_NO_4G, "未偵測到 4G 模組", "No 4G module")                                                                                                                              \
    X(SETTINGS_NET_REBOOT_HINT, "切換連線方式後，裝置將自動重新啟動", "The device will restart after changing the connection mode.")                                                        \
    X(SETTINGS_NET_SIM_EXT, "外接卡", "External SIM")                                                                                                                                      \
    X(SETTINGS_NET_SIM_INT, "內建卡", "Internal SIM")                                                                                                                                      \
    X(SETTINGS_NET_SIM_TASK_FAIL, "無法啟動 SIM 切換任務", "Cannot start SIM switch task")                                                                                                 \
    X(SETTINGS_NET_SIM_TITLE, "SIM 卡", "SIM")                                                                                                                                             \
    X(SETTINGS_NET_SWITCHED_FMT, "已切換到%s", "Switched to %s")                                                                                                                           \
    X(SETTINGS_NET_SWITCH_SIM_CFUN0_FMT, "正在切換到%s…\nAT+CFUN=0", "Switching to %s…\nAT+CFUN=0")                                                                                        \
    X(SETTINGS_NET_SWITCH_SIM_FMT, "正在切換到%s…\n%s", "Switching to %s…\n%s")                                                                                                            \
    X(SETTINGS_TEST_CELL_CANCELLED, "測試已取消", "Test cancelled")                                                                                                                        \
    X(SETTINGS_TEST_CELL_CFUN0_FAIL, "CFUN=0失敗", "CFUN=0 failed")                                                                                                                        \
    X(SETTINGS_TEST_CELL_CFUN1_FAIL, "CFUN=1失敗", "CFUN=1 failed")                                                                                                                        \
    X(SETTINGS_TEST_CELL_LOSS_FMT, "丟包 %d/%d", "Loss %d/%d")                                                                                                                             \
    X(SETTINGS_TEST_CELL_MODEM_NOT_READY, "模組未就緒", "Modem not ready")                                                                                                                 \
    X(SETTINGS_TEST_CELL_MODEM_NO_RESP, "模組無回應", "Modem no response")                                                                                                                 \
    X(SETTINGS_TEST_CELL_NEED_4G, "需切到4G模式", "Switch to 4G mode")                                                                                                                     \
    X(SETTINGS_TEST_CELL_NO_RESOURCE, "資源不足", "Out of resources")                                                                                                                      \
    X(SETTINGS_TEST_CELL_NO_SIM, "未偵測到SIM卡", "No SIM detected")                                                                                                                       \
    X(SETTINGS_TEST_CELL_PING_CMD_FAIL, "PING命令失敗", "PING command failed")                                                                                                             \
    X(SETTINGS_TEST_CELL_PING_FAIL, "PING失敗", "PING failed")                                                                                                                             \
    X(SETTINGS_TEST_CELL_PING_OK, "PING成功", "PING OK")                                                                                                                                   \
    X(SETTINGS_TEST_CELL_PING_WAIT_TIMEOUT, "PING等待逾時", "PING wait timeout")                                                                                                           \
    X(SETTINGS_TEST_CELL_REG_REJECT, "網路註冊被拒絕", "Registration rejected")                                                                                                            \
    X(SETTINGS_TEST_CELL_SEARCH_TIMEOUT, "搜網逾時", "Network search timeout")                                                                                                             \
    X(SETTINGS_TEST_CELL_SIM_SWITCH_FAIL, "切換SIM失敗", "SIM switch failed")                                                                                                              \
    X(SETTINGS_TEST_CELL_SLOT_FAIL, "SIM槽位未生效", "SIM slot not applied")                                                                                                               \
    X(SETTINGS_TEST_CELL_TESTING, "測試中…", "Testing…")                                                                                                                                   \
    X(SETTINGS_TEST_CELL_TEST_FAIL, "測試失敗", "Test failed")                                                                                                                             \
    X(SETTINGS_TEST_CELL_WAIT_RESOURCE, "等待資源…", "Waiting for resources…")                                                                                                             \
    X(SETTINGS_TEST_SIGNAL_BOARD_UNSUP, "板型不支援", "Board unsupported")                                                                                                                 \
    X(SETTINGS_TEST_SIGNAL_CELL_CSQ_FMT, "4G CSQ %2d", "4G CSQ %2d")                                                                                                                       \
    X(SETTINGS_TEST_SIGNAL_CELL_CSQ_UNKNOWN, "4G CSQ 未知", "4G CSQ unknown")                                                                                                              \
    X(SETTINGS_TEST_SIGNAL_CELL_UNAVAIL, "4G 不可用", "4G unavailable")                                                                                                                    \
    X(SETTINGS_TEST_SIGNAL_ICCID_TITLE, "ICCID：", "ICCID:")                                                                                                                               \
    X(SETTINGS_TEST_SIGNAL_ICCID_UNKNOWN, "--", "--")                                                                                                                                      \
    X(SETTINGS_TEST_SIGNAL_READING, "讀取中…", "Reading…")                                                                                                                                 \
    X(SETTINGS_TEST_SIGNAL_TITLE, "網路訊號", "Signal")                                                                                                                                    \
    X(SETTINGS_TEST_SIGNAL_WIFI_DISCONNECTED, "WiFi 未連線", "Wi-Fi disconnected")                                                                                                         \
    X(SETTINGS_TEST_SIGNAL_WIFI_READ_FAIL, "WiFi 讀取失敗", "Wi-Fi read failed")                                                                                                           \
    X(SETTINGS_TEST_SIGNAL_WIFI_RSSI_FMT, "WiFi %d dBm", "Wi-Fi %d dBm")                                                                                                                   \
    X(SWITCH_TO_4G_NETWORK, "切換到 4G...", "Switching to 4G...")                                                                                                                          \
    X(SWITCH_TO_WIFI_NETWORK, "切換到 Wi-Fi...", "Switching to Wi-Fi...")                                                                                                                  \
    X(SETTINGS_TAB_LOG, "記錄檔", "Logs")                                                                                                                                                    \
    X(SETTINGS_LOG_ON, "開啟", "On")                                                                                                                                                       \
    X(SETTINGS_LOG_OFF, "關閉", "Off")                                                                                                                                                     \
    X(SETTINGS_LOG_CLEAR, "清除記錄檔", "Clear logs")                                                                                                                                        \
    X(SETTINGS_LOG_CLEARING, "正在清理…", "Clearing…")                                                                                                                                     \
    X(SETTINGS_LOG_CLEAR_OK, "記錄檔已清除", "Logs cleared")                                                                                                                                 \
    X(SETTINGS_LOG_CLEAR_FAIL, "清理失敗，請檢查SD卡或稍後重試", "Clear failed. Check SD card or try again.")                                                                              \
    X(SETTINGS_LOG_UPLOAD, "上傳記錄檔", "Upload logs")                                                                                                                                      \
    X(SETTINGS_LOG_CONNECTING_NET, "正在連線網路", "Connecting to network")                                                                                                                \
    X(SETTINGS_LOG_UPLOAD_COUNT_FMT, "已完成 %u，待上傳 %u", "Completed %u, remaining %u")                                                                                                 \
    X(SETTINGS_LOG_UPLOADING, "正在上傳記錄檔", "Uploading logs")                                                                                                                            \
    X(SETTINGS_LOG_UPLOAD_OK, "記錄檔上傳成功", "Logs uploaded")                                                                                                                             \
    X(SETTINGS_LOG_UPLOAD_FAIL, "記錄檔上傳失敗，請重試", "Upload failed. Please retry")                                                                                                     \
    X(SETTINGS_LOG_UPLOAD_NO_FILE, "沒有可上傳的記錄檔", "No logs to upload")                                                                                                                \
    X(SETTINGS_LOG_CANCELLING, "正在取消，請稍候", "Cancelling, please wait")                                                                                                              \
    X(SETTINGS_LOG_PREPARING, "正在準備記錄檔", "Preparing logs")                                                                                                                            \
    X(SETTINGS_LOG_SD_UNAVAILABLE, "SD卡不可用，請關閉虛擬隨身碟後重試", "SD unavailable. Disable USB disk and retry")                                                                        \
    X(SETTINGS_LOG_NO_MEMORY, "記憶體不足，請稍後重試", "Not enough memory. Please retry later")                                                                                             \
    X(HOME_APP_TASK, "每日清單", "Tasks")                                                                                                                                                  \
    X(HOME_APP_BOOK, "閱讀", "Books")                                                                                                                                                      \
    X(HOME_APP_WALLPAPER, "桌布", "Walls")                                                                                                                                                 \
    X(HOME_APP_CLOUD, "傳輸", "Transfer")                                                                                                                                                  \
    X(HOME_APP_SETTINGS, "設定", "Settings")                                                                                                                                               \
    X(HOME_DATE_PLACEHOLDER, "--月--日", "--/--")                                                                                                                                          \
    X(HOME_DATE_FMT, "%02d月%02d日", "%02d/%02d")                                                                                                                                          \
    X(HOME_DATE_SLASH_PLACEHOLDER, "----.-.--", "----.-.--")                                                                                                                               \
    X(HOME_DATE_SLASH_FMT, "%d.%d.%d", "%d.%d.%d")                                                                                                                                         \
    X(HOME_WDAY_SUN, "週日", "Sun")                                                                                                                                                        \
    X(HOME_WDAY_MON, "週一", "Mon")                                                                                                                                                        \
    X(HOME_WDAY_TUE, "週二", "Tue")                                                                                                                                                        \
    X(HOME_WDAY_WED, "週三", "Wed")                                                                                                                                                        \
    X(HOME_WDAY_THU, "週四", "Thu")                                                                                                                                                        \
    X(HOME_WDAY_FRI, "週五", "Fri")                                                                                                                                                        \
    X(HOME_WDAY_SAT, "週六", "Sat")                                                                                                                                                        \
    X(BATTERY_NEED_CHARGE, "電量不足，請充電", "Low battery, please charge")                                                                                                               \
    X(BATTERY_SHUTTING_DOWN, "目前電量過低，即將關機", "Battery critically low. Shutting down.")                                                                                           \
    X(BATTERY_LOW_VOLTAGE_SHUTTING_DOWN, "目前電池電壓過低，即將關機",                                                                                                                     \
      "Battery voltage critically low. Shutting down.")                                                                                                                                    \
    X(COMMON_UNKNOWN, "未知", "Unknown")                                                                                                                                                   \
    X(POWERED_OFF, "已關機", "Powered off")                                                                                                                                                \
    X(SETTINGS_TAB_NETWORK, "網路設定", "Network settings")                                                                                                                                \
    X(SETTINGS_TAB_THEME, "主題", "Theme")                                                                                                                                                 \
    X(SETTINGS_TAB_LANGUAGE, "語言", "Language")                                                                                                                                           \
    X(SETTINGS_TAB_HAPTIC, "震動", "Haptic")                                                                                                                                               \
    X(SETTINGS_CHARGING_CURRENT, "充電電流", "Charge current")                                                                                                                             \
    X(SETTINGS_CHARGING_FAILED, "設定失敗，請重試", "Could not apply setting. Try again.")                                                                                                 \
    X(SETTINGS_TAB_POWER, "電源", "Power")                                                                                                                                                 \
    X(SETTINGS_SCREEN_BLACK_DEPTH_TITLE, "黑色深度", "Black depth")                                                                                                                        \
    X(SETTINGS_SCREEN_BLACK_DEPTH_DEFAULT, "預設", "Default")                                                                                                                              \
    X(SETTINGS_SCREEN_BLACK_DEPTH_MEDIUM, "中", "Medium")                                                                                                                                  \
    X(SETTINGS_SCREEN_BLACK_DEPTH_STRONG, "強", "Strong")                                                                                                                                  \
    X(SETTINGS_SCREEN_BLACK_DEPTH_HINT, "提高黑色深度可能影響面板壽命，並增加底色變化風險，建議優先使用預設檔。",                                                                           \
      "Increasing black depth may affect display lifespan and cause background discoloration. Default is recommended.")                                                                   \
    X(SETTINGS_VCOM_UNKNOWN, "未知", "Unknown")                                                                                                                                            \
    X(SETTINGS_VCOM_WRITE_OK, "VCOM 寫入成功", "VCOM saved")                                                                                                                               \
    X(SETTINGS_VCOM_READ_OK, "VCOM 讀取成功", "VCOM read successfully")                                                                                                                    \
    X(SETTINGS_VCOM_WRITE_FAILED, "VCOM 寫入失敗，請檢查藍牙晶片", "VCOM write failed; check the Bluetooth chip")                                                                          \
    X(SETTINGS_VCOM_READ_FAILED, "VCOM 讀取失敗，請檢查藍牙晶片", "VCOM read failed; check the Bluetooth chip")                                                                            \
    X(SETTINGS_VCOM_INVALID, "值異常：VCOM 絕對值須為 1.0～3.0V，步進 10mv",                                                                                                               \
      "Abnormal value: VCOM magnitude must be 1.0–3.0V, in 10mv steps")                                                                                                                    \
    X(SETTINGS_TEST_VCOM_QUERY, "查詢", "Query")                                                                                                                                           \
    X(SETTINGS_TEST_BT_VERSION, "VERSION", "VERSION")                                                                                                                                      \
    X(SETTINGS_TEST_SD_CAP_FMT, "已用 %.1fGB / 總計 %.1fGB", "Used %.1fGB / Total %.1fGB")                                                                                                 \
    X(SETTINGS_TEST_POWER_OFF, "關機", "Power off")                                                                                                                                        \
    X(SETTINGS_TEST_MARGIN, "UI調節", "UI adjustment")                                                                                                                                     \
    X(SETTINGS_SCREEN_MARGIN_TITLE, "UI 偏移（-20~20px）：即時生效並儲存。",                                                                                                               \
      "UI offset (-20~20px): Applied and saved immediately.")                                                                                                                              \
    X(SETTINGS_SCREEN_MARGIN_SET_OK, "設定成功", "Settings saved")                                                                                                                         \
    X(SETTINGS_SCREEN_MARGIN_RESET_OK, "恢復成功", "Defaults restored")                                                                                                                    \
    X(SETTINGS_SCREEN_MARGIN_SAVE_FAILED, "儲存失敗，請重試", "Could not save. Try again.")                                                                                                \
    X(SETTINGS_SCREEN_MARGIN_SET_DEFAULT, "設為預設", "Set as default")                                                                                                                    \
    X(SETTINGS_SCREEN_MARGIN_RESET, "恢復預設", "Restore defaults")                                                                                                                        \
    X(SETTINGS_SCREEN_MARGIN_VALUE_FMT, "目前值：%d", "Current value: %d")                                                                                                                 \
    X(SETTINGS_SCREEN_MARGIN_TOP, "上移", "Up")                                                                                                                                            \
    X(SETTINGS_SCREEN_MARGIN_BOTTOM, "下移", "Down")                                                                                                                                       \
    X(SETTINGS_SCREEN_MARGIN_LEFT, "左移", "Left")                                                                                                                                         \
    X(SETTINGS_SCREEN_MARGIN_RIGHT, "右移", "Right")                                                                                                                                       \
    X(SETTINGS_SCREEN_PAGE_EFFECT, "翻頁效果", "Page transition")                                                                                                                          \
    X(SETTINGS_SCREEN_PAGE_WIPE, "推白翻頁", "White wipe")                                                                                                                                 \
    X(SETTINGS_SCREEN_PAGE_DIRECT, "直接重新整理", "Direct refresh")                                                                                                                           \
    X(SETTINGS_SCREEN_REFRESH_TITLE, "重新整理模式", "Refresh mode")                                                                                                                           \
    X(SETTINGS_SCREEN_REFRESH_CLEAR, "清晰", "Clear")                                                                                                                                      \
    X(SETTINGS_SCREEN_REFRESH_CLEAR_HINT, "細節更清晰，殘影更少。", "Sharper detail, less ghosting.")                                                                                      \
    X(SETTINGS_SCREEN_REFRESH_BALANCED_HINT, "兼顧畫質與速度，可能加重殘影。",                                                                                                             \
      "Balanced quality and speed; may increase ghosting.")                                                                                                                                \
    X(SETTINGS_SCREEN_REFRESH_BALANCED, "均衡", "Balanced")                                                                                                                                \
    X(SETTINGS_SCREEN_REFRESH_FAST, "快速", "Fast")                                                                                                                                        \
    X(SETTINGS_SCREEN_REFRESH_FAST_HINT, "保留灰階，回應更快；可能加重殘影。",                                                                                                             \
      "Faster response with grayscale retained; may increase ghosting.")                                                                                                                   \
    X(SETTINGS_TAB_FRONTLIGHT, "前光", "Frontlight")                                                                                                                                           \
    X(SETTINGS_TAB_CONVERSATION, "對話", "Chat")                                                                                                                                           \
    X(SETTINGS_TAB_BLUETOOTH, "藍牙", "Bluetooth")                                                                                                                                         \
    X(SETTINGS_PAGER, "翻頁器", "Page turner")                                                                                                                                             \
    X(PAGER_SCANNING_SHORT, "正在掃描附近裝置…", "Scanning nearby devices…")                                                                                                               \
    X(PAGER_SAVING, "正在儲存…", "Saving…")                                                                                                                                                \
    X(PAGER_AUTO, "自動連線翻頁器", "Auto-connect page turner")                                                                                                                            \
    X(PAGER_AUTO_HINT, "自動尋找附近翻頁器，未找到時自動關閉",                                                                                                       \
      "Find nearby page turners automatically. Turns off if none is found.")                                                                                   \
    X(PAGER_AUTO_TIMEOUT, "無可用連線，自動連線已關閉。", "No available connection. Auto-connect is off.")                                                                                 \
    X(PAGER_CURRENT, "目前連線", "Current connection")                                                                                                                                     \
    X(PAGER_NEARBY, "附近可用", "Nearby")                                                                                                                                                  \
    X(PAGER_AWAY, "不在附近", "Not nearby")                                                                                                                                                \
    X(PAGER_CONNECTED_TAG, "已連線", "Connected")                                                                                                                                          \
    X(PAGER_CONNECTING_TAG, "連線中", "Connecting")                                                                                                                                        \
    X(PAGER_FAILED_TAG, "連線失敗", "Failed")                                                                                                                                              \
    X(PAGER_NOT_NEARBY, "裝置不在附近，請重新開啟裝置管理", "Device not nearby. Reopen Devices to scan again.")                                                                                         \
    X(PAGER_SAVED_FMT, "已儲存裝置（%d）", "Saved devices (%d)")                                                                                                                           \
    X(PAGER_UNSAVED_FMT, "附近未儲存（%d）", "Nearby, not saved (%d)")                                                                                                                     \
    X(PAGER_NO_UNSAVED, "附近沒有未儲存的翻頁器", "No new page turners nearby")                                                                                                            \
    X(PAGER_LEARNING_FMT, "正在設定：%s", "Setting up: %s")                                                                                                                                \
    X(SETTINGS_PAGER_MANAGE, "裝置管理", "Devices")                                                                                                                                        \
    X(SETTINGS_PAGER_CUSTOMIZE, "按鍵自訂", "Button mapping")                                                                                                                            \
    X(SETTINGS_PAGER_NO_SAVED, "尚無已儲存裝置，點選附近翻頁器連線後將自動儲存。",                                                                                                         \
      "No saved devices. Connect a nearby page turner to save it.")                                                                                                                        \
    X(SETTINGS_PAGER_CONNECT, "連線", "Connect")                                                                                                                                           \
    X(SETTINGS_PAGER_FORGET, "忘記裝置", "Forget device")                                                                                                                                  \
    X(SETTINGS_PAGER_FORGET_HINT, "忘記後將清除該裝置的配對資訊和按鍵設定。",                                                                                                              \
      "Forgetting this device removes its pairing information and button mappings.")                                                                                                       \
    X(SETTINGS_PAGER_PREVIOUS, "上一頁", "Previous page")                                                                                                                                  \
    X(SETTINGS_PAGER_NEXT, "下一頁", "Next page")                                                                                                                                          \
    X(SETTINGS_PAGER_NEED_CONNECTION, "請先在裝置管理中連線翻頁器", "Connect a page turner in Devices first.")                                                                             \
    X(SETTINGS_PAGER_BINDING, "%s%s按鍵 %c", "%s%sButton %c")                                                                                                                              \
    X(SETTINGS_PAGER_UNSET, "未設定", "Not set")                                                                                                                                           \
    X(SETTINGS_PAGER_PAGE_HINT, "預設 A 上一頁、B 下一頁\n無需學習即可使用。",                                                                                                             \
      "Defaults: A previous, B next.\nLearning is optional.")                                                                                                                              \
    X(SETTINGS_PAGER_PRESS, "請短按一次目標按鍵", "Tap the button you want to use.")                                                                                                       \
    X(SETTINGS_PAGER_RELEARN, "重新學習", "Learn again")                                                                                                                                   \
    X(SETTINGS_PAGER_CLEAR, "清除繫結", "Clear mapping")                                                                                                                                   \
    X(SETTINGS_PAGER_SAVE, "儲存", "Save")                                                                                                                                                 \
    X(SETTINGS_PAGER_SAVE_ERROR, "操作失敗，請重試", "Operation failed. Try again.")                                                                                                       \
    X(SETTINGS_PAGER_LEARNED, "已辨識：按鍵 %c\n用於：%s%s", "Detected: button %c\nAction: %s%s")                                                                                          \
    X(SETTINGS_PAGER_REPLACE_HINT, "\n此按鍵原有的翻頁繫結將被替換。",                                                                                                                     \
      "\nThis replaces the other page-turn mapping for this button.")                                                                                                                      \
    X(SETTINGS_PAGER_TIMEOUT, "未辨識到按鍵，請重新學習", "No button detected. Try learning again.")                                                                                       \
    X(SETTINGS_PAGER_DISCONNECT, "斷開連線", "Disconnect")                                                                                                                                 \
    X(SETTINGS_PAGER_STARTING, "正在啟用藍牙…", "Starting Bluetooth…")                                                                                                                     \
    X(SETTINGS_PAGER_EMPTY, "未找到翻頁器，請開啟後重新掃描", "No page turner found. Turn it on and scan again.")                                                                          \
    X(SETTINGS_TAB_TEST, "測試", "Test")                                                                                                                                                   \
    X(SETTINGS_TAB_ABOUT, "關於", "About")                                                                                                                                                 \
    X(SETTINGS_THEME_TITLE, "首頁樣式", "Home style")                                                                                                                                      \
    X(SETTINGS_THEME_PIXEL, "畫素視界", "Pixel Vision")                                                                                                                                    \
    X(HOME_PIXEL_TODAY, "今日事項", "Today")                                                                                                                                               \
    X(HOME_PIXEL_PENDING, "未完成", "Pending")                                                                                                                                             \
    X(HOME_PIXEL_DAY_NOTE, "諸事皆宜", "A good day")                                                                                                                                       \
    X(HOME_PIXEL_READ, "閱讀", "Read")                                                                                                                                                     \
    X(HOME_PIXEL_NOTES, "便條", "Notes")                                                                                                                                                   \
    X(SETTINGS_THEME_WHITE, "純白背景", "White background")                                                                                                                                               \
    X(SETTINGS_THEME_GRAY, "網點灰底", "Dotted gray")                                                                                                                                      \
    X(SETTINGS_THEME_BORDER, "黑色描邊", "Black border")                                                                                                                                   \
    X(SETTINGS_THEME_SLASH, "斜切棋盤", "Slash grid")                                                                                                                                      \
    X(SETTINGS_LANG_TITLE, "系統語言", "System language")                                                                                                                                         \
    X(SETTINGS_LANG_ZH_CN, "繁體中文", "繁體中文")                                                                                                                                         \
    X(SETTINGS_LANG_EN_US, "English", "English")                                                                                                                                           \
    X(SETTINGS_HAPTIC_TITLE, "震動回應", "Haptic feedback")                                                                                                                                  \
    X(SETTINGS_HAPTIC_INTENSITY_TITLE, "震動強度", "Intensity")                                                                                                                      \
    X(SETTINGS_HAPTIC_WEAK, "弱", "Weak")                                                                                                                                                  \
    X(SETTINGS_HAPTIC_MEDIUM, "中", "Medium")                                                                                                                                              \
    X(SETTINGS_HAPTIC_STRONG, "強", "Strong")                                                                                                                                              \
    X(SETTINGS_POWER_SECONDS_FMT, "%d 秒", "%d s") \
    X(SETTINGS_POWER_30_SEC, "30 秒", "30 s")                                                                                                                                              \
    X(SETTINGS_POWER_60_SEC, "60 秒", "60 s")                                                                                                                                              \
    X(SETTINGS_POWER_120_SEC, "120 秒", "120 s")                                                                                                                                           \
    X(SETTINGS_POWER_OFF_NEVER, "永不", "Never")                                                                                                                                           \
    X(SETTINGS_POWER_CPU_MODE_TITLE, "CPU 模式", "CPU mode") \
    X(SETTINGS_POWER_CPU_SAVING, "省電模式", "Power saving") \
    X(SETTINGS_POWER_CPU_NORMAL, "正常模式", "Normal") \
    X(SETTINGS_POWER_CPU_PERFORMANCE, "效能模式", "Performance") \
    X(SETTINGS_POWER_CPU_SAVING_HINT, "動態調節 CPU 頻率，優先降低功耗，回應變慢。", \
      "Adjusts CPU frequency dynamically to reduce power consumption, with slower responses.") \
    X(SETTINGS_POWER_CPU_NORMAL_HINT, "動態調節 CPU 頻率，優先保證操作流暢。", \
      "Adjusts CPU frequency dynamically to prioritize smooth operation.") \
    X(SETTINGS_POWER_CPU_PERFORMANCE_HINT, "CPU 持續以最高頻率執行，回應更快，功耗更高。", \
      "Keeps the CPU at maximum frequency for faster responses and higher power consumption.") \
    X(SETTINGS_POWER_NET_GRACE_TITLE, "空閒保網", "Keep network when idle")                                                                                                   \
    X(SETTINGS_POWER_NET_GRACE_HINT, "無聯網需求後繼續保持聯網的時間",                                                                                                               \
      "Time to stay online after network access is no longer needed")                                                                                                                                  \
    X(SETTINGS_POWER_STANDBY_TITLE, "淺睡待機", "Light sleep")                                                                                                  \
    X(SETTINGS_POWER_STANDBY_HINT, "無操作 %s 後進入淺睡待機", "Enters light sleep after %s of inactivity")                                                                      \
    X(SETTINGS_POWER_OFF_TITLE, "待機自動關機", "Power off in standby")                                                                                                 \
    X(SETTINGS_POWER_30_MIN, "30 分鐘", "30 min") \
    X(SETTINGS_POWER_1_HOUR, "1 小時", "1 hour") \
    X(SETTINGS_POWER_3_HOURS, "3 小時", "3 hours") \
    X(SETTINGS_POWER_24_HOURS, "24 小時", "24 hours") \
    X(SETTINGS_POWER_OFF_HINT, "待機累計達到時長後自動關機", "Powers off after the total time in standby") \
    X(SETTINGS_CONV_TITLE, "語音播報", "Voice playback")                                                                                                                                   \
    X(SETTINGS_CONV_PARSE_FAIL, "回應解析失敗", "Response parse failed")                                                                                                                   \
    X(SETTINGS_CONV_REQUEST_FAIL, "請求失敗", "Request failed")                                                                                                                            \
    X(SETTINGS_CONV_MISSING_ENABLED, "缺少 enabled", "Missing enabled")                                                                                                                    \
    X(SETTINGS_CONV_NO_NETWORK, "無網路", "No network")                                                                                                                                    \
    X(SETTINGS_CONV_CONN_FAIL, "建立連線失敗", "Connection failed")                                                                                                                        \
    X(SETTINGS_CONV_NET_NOT_READY, "網路未就緒", "Network not ready")                                                                                                                      \
    X(SETTINGS_CONV_ENABLING, "正在開啟…", "Enabling…")                                                                                                                                    \
    X(SETTINGS_CONV_DISABLING, "正在關閉…", "Disabling…")                                                                                                                                  \
    X(SETTINGS_CONV_BUSY, "忙，請稍候", "Busy, please wait")                                                                                                                               \
    X(SETTINGS_CONV_RATE, "語速", "Speech speed")         \
    X(SETTINGS_CONV_RATE_SLOW, "慢", "Slow")             \
    X(SETTINGS_CONV_RATE_NORMAL, "正常", "Normal")        \
    X(SETTINGS_CONV_RATE_FAST, "快", "Fast")             \
    X(SETTINGS_CONV_CONNECTING, "連線網路…", "Connecting…")                                                                                                                                \
    X(SETTINGS_STORAGE_PC_BUSY, "記憶卡：電腦佔用中", "SD: in use by PC")                                                                                                                  \
    X(SETTINGS_STORAGE_INSERTED, "記憶卡：已插入", "SD: inserted")                                                                                                                         \
    X(SETTINGS_STORAGE_MISSING, "記憶卡：未偵測到", "SD: not detected")                                                                                                                    \
    X(SETTINGS_STORAGE_CAP_DASH, "容量：—", "Capacity: —")                                                                                                                                 \
    X(SETTINGS_STORAGE_CAP_EXPORT, "容量：匯出中，停用後可檢視", "Capacity: exporting; disable to view")                                                                                   \
    X(SETTINGS_STORAGE_CAP_FMT, "已用 %.1fGB / 總計 %.1fGB", "Used %.1fGB / Total %.1fGB")                                                                                                          \
    X(SETTINGS_STORAGE_CAP_FAIL, "容量：讀取失敗", "Capacity: read failed")                                                                                                                \
    X(SETTINGS_STORAGE_USB_OFF, "停用模擬隨身碟", "Disable USB disk")                                                                                                                       \
    X(SETTINGS_STORAGE_USB_ON, "啟用模擬隨身碟", "Enable USB disk")                                                                                                                         \
    X(SETTINGS_STORAGE_USB_DISABLED, "目前系統未啟用模擬隨身碟", "USB disk not enabled in this firmware")                                                                                   \
    X(SETTINGS_STORAGE_USB_HINT_IDLE, "啟用後電腦可以將本機辨識為隨身碟",                                                                                                                     \
      "After enabling, a PC can see this device as a USB drive")                                                                                                                           \
    X(SETTINGS_STORAGE_USB_HINT_SWITCHING, "正在切換，請稍候…", "Switching, please wait…")                                                                                                 \
    X(SETTINGS_STORAGE_USB_HINT_ENABLING, "正在啟用模擬隨身碟…", "Enabling USB disk…")                                                                                                      \
    X(SETTINGS_STORAGE_USB_HINT_DISABLING, "正在停用模擬隨身碟…", "Disabling USB disk…")                                                                                                    \
    X(SETTINGS_STORAGE_USB_HINT_HOST, "已啟用，請在電腦存取，\n停用前請先彈出",                                                                                                            \
      "Enabled, open it on the PC\nEject before turning it off")                                                                                                                           \
    X(SETTINGS_STORAGE_USB_HINT_LOCAL, "已啟用，主機未佔用；點停用恢復 USB 除錯",                                                                                                          \
      "Enabled — host idle; disable to restore USB debug")                                                                                                                                 \
    X(SETTINGS_STORAGE_USB_HINT_ENABLE_FAIL, "啟用失敗，請檢查 USB 線並重試",                                                                                                              \
      "Enable failed — check USB cable and retry")                                                                                                                                         \
    X(SETTINGS_STORAGE_USB_HINT_DISABLE_FAIL, "停用失敗，請先在電腦上彈出隨身碟",                                                                                                           \
      "Disable failed — eject the disk on PC first")                                                                                                                                       \
    X(SETTINGS_STORAGE_USB_HINT_NO_SD, "未偵測到記憶卡", "No SD card detected")                                                                                                            \
    X(SETTINGS_STORAGE_USB_HINT_FORMAT, "記憶卡需要格式化 (FAT32)", "SD card needs formatting (FAT32)")                                                                                    \
    X(SETTINGS_STORAGE_USB_HINT_HOST_BUSY, "操作失敗，請先在電腦上彈出隨身碟", "Failed — eject the disk on PC first")                                                                       \
    X(BT_MODE_TITLE, "模式切換", "Mode selection")                                                                                                                                         \
    X(BT_NAME_TITLE, "藍牙名稱", "Bluetooth name")                                                                                                                                         \
    X(BT_RESET_TITLE, "藍牙復位", "Bluetooth reset")                                                                                                                                       \
    X(BT_RESET_ACTION, "點選復位藍牙晶片", "Tap to reset Bluetooth chip")                                                                                                                  \
    X(BT_CURRENT_MODE, "目前模式", "Current mode")                                                                                                                                         \
    X(BT_MODE1_DESC, "使用本機麥克風和揚聲器", "Use the built-in microphone and speaker")                                                                                                  \
    X(BT_MODE2_DESC, "連線藍牙音箱或耳機播放聲音", "Play audio through a Bluetooth speaker or headset")                                                                                    \
    X(BT_MODE3_DESC, "接收手機等裝置播放的聲音", "Receive audio played by a phone or other device")                                                                                        \
    X(BT_MODE5_DESC, "向連線裝置傳送按鍵和語音", "Send keystrokes and voice to the connected device")                                                                                      \
    X(BT_NAME_EDIT_HINT, "輸入新名稱，點選勾選鍵後確認修改。",                                                                                                                             \
      "Enter a new name, then tap the checkmark to review the change.")                                                                                                                    \
    X(BT_NAME_CONFIRM_FMT, "是否將藍牙名稱修改為「%s」？\n模組將重新啟動約 700 ms，目前連線會中斷。",                                                                                            \
      "Change Bluetooth name to “%s”?\nThe module will restart (~700 ms) and disconnect.")                                                                                                 \
    X(BT_NAME_CONFIRM, "確認修改", "Confirm change")                                                                                                                                       \
    X(BT_NAME_RESTARTING, "名稱已傳送，藍牙正在重新啟動", "Name sent; Bluetooth restarting")                                                                                                   \
    X(BT_NAME_FAILED, "名稱操作失敗，請重試", "Name operation failed; try again")                                                                                                          \
    X(BT_NAME_INVALID, "名稱需為 1～63 位元組，不能含控制字元", "Use 1–63 bytes without control characters")                                                                                 \
    X(BT_MODE1, "本機音訊", "Local audio")                                                                                                                                                 \
    X(BT_MODE2, "藍牙傳送", "Bluetooth transmit")                                                                                                                                          \
    X(BT_MODE3, "藍牙接收", "Bluetooth receive")                                                                                                                                           \
    X(BT_MODE5, "藍牙鍵盤與語音", "Bluetooth keyboard & voice")                                                                                                                            \
    X(BT_MODE5_SET, "模式5：請在電腦配對並選擇藍牙麥克風", "Mode 5: pair on PC and select Bluetooth mic")                                                                                  \
    X(BT_SWITCH_MODE5, "切換模式5...", "Switching to mode 5...")                                                                                                                           \
    X(BT_HID_TITLE, "HID 快捷鍵測試", "HID shortcut test")                                                                                                                                 \
    X(BT_AUDIO_DEVICES, "藍牙裝置管理", "Bluetooth device manager")                                                                                                                        \
    X(BT_HID_HINT, "先在電腦配對 HID，再開啟空白文字方塊測試。點一下按鍵傳送一次按鍵，按住 Alt 可測試長按。",                                                                                  \
      "Pair HID on your PC, then test in a blank text field. Click buttons send one keystroke; hold Alt to test a held key.")                                                              \
    X(BT_HID_ENTER, "Enter", "Enter")                                                                                                                                                       \
    X(BT_HID_LEFT, "左方向鍵", "Left")                                                                                                                                                     \
    X(BT_HID_RIGHT, "右方向鍵", "Right")                                                                                                                                                   \
    X(BT_HID_RELEASE, "釋放全部", "Release all")                                                                                                                                           \
    X(BT_HID_HOLD_ALT, "按住 Alt", "Hold Alt")                                                                                                                                             \
    X(BT_HID_SPACE, "空格", "Space")                                                                                                                                                       \
    X(BT_HID_TAB, "製表鍵", "Tab")                                                                                                                                                         \
    X(BT_HID_ESC, "退出鍵", "Esc")                                                                                                                                                         \
    X(BT_HID_BACKSPACE, "退格", "Backspace")                                                                                                                                               \
    X(BT_HID_DELETE, "刪除", "Delete")                                                                                                                                                     \
    X(BT_HID_UP, "上方向鍵", "Up")                                                                                                                                                         \
    X(BT_HID_DOWN, "下方向鍵", "Down")                                                                                                                                                     \
    X(BT_HID_READY, "請在電腦確認按鍵效果", "Check keystrokes on your PC")                                                                                                                 \
    X(BT_HID_WAITING, "已傳送，等待藍牙模組回應", "Sent; waiting for Bluetooth response")                                                                                                  \
    X(BT_HID_SUBMITTED, "已提交按鍵請求，請在電腦確認效果", "Key request submitted; check the PC")                                                                                         \
    X(BT_HID_INVALID, "快捷鍵引數錯誤", "Invalid shortcut parameters")                                                                                                                     \
    X(BT_HID_DISCONNECTED, "HID 未連線，請先在電腦配對並連線", "HID disconnected; pair and connect on PC")                                                                                 \
    X(BT_HID_SEND_FAILED, "快捷鍵傳送失敗，請重試", "Could not send shortcut; try again")                                                                                                  \
    X(BT_HID_NEED_MODE5, "請先切換到模式5", "Switch to mode 5 first")                                                                                                                      \
    X(BT_SELECT_MODE, "請選擇藍牙模式", "Select a Bluetooth mode")                                                                                                                         \
    X(BT_MUSIC_BTN, "音樂模式", "Music")                                                                                                                                                   \
    X(BT_CALL_BTN, "通話模式", "Call")                                                                                                                                                     \
    X(BT_MODE1_SET, "模式1 已設定", "Mode 1 set")                                                                                                                                          \
    X(BT_MODE2_SET, "模式2 已設定，可掃描裝置", "Mode 2 set, ready to scan")                                                                                                               \
    X(BT_MODE3_SET, "模式3 已設定", "Mode 3 set")                                                                                                                                          \
    X(BT_SCANNING, "正在掃描...", "Scanning...")                                                                                                                                           \
    X(BT_FOUND_FMT, "發現裝置: %s", "Found: %s")                                                                                                                                           \
    X(BT_SCAN_DONE_FMT, "掃描完成，共 %d 個裝置", "Scan done, %d device(s)")                                                                                                               \
    X(BT_CONNECTING, "正在連線...", "Connecting...")                                                                                                                                       \
    X(BT_CONNECT_OK, "連線成功", "Connected")                                                                                                                                              \
    X(BT_CONNECT_TIMEOUT, "連線失敗 (逾時)", "Connect failed (timeout)")                                                                                                                   \
    X(BT_CALL_MODE_SCO, "通話模式 (SCO 已建立)", "Call mode (SCO up)")                                                                                                                     \
    X(BT_MUSIC_MODE_SCO, "音樂模式 (SCO 已斷開)", "Music mode (SCO down)")                                                                                                                 \
    X(BT_SWITCH_MODE1, "切換模式1...", "Switching to mode 1...")                                                                                                                           \
    X(BT_SWITCH_MODE2, "切換模式2...", "Switching to mode 2...")                                                                                                                           \
    X(BT_SWITCH_MODE3, "切換模式3...", "Switching to mode 3...")                                                                                                                           \
    X(BT_UART_NOT_INIT, "UART 未初始化", "UART not initialized")                                                                                                                           \
    X(BT_SWITCH_CALL, "切換通話模式...", "Switching to call mode...")                                                                                                                      \
    X(BT_SWITCH_MUSIC, "切換音樂模式...", "Switching to music mode...")                                                                                                                    \
    X(BT_PWR_RESET_OK, "藍牙電源已復位", "BT power reset")                                                                                                                                 \
    X(BT_PWR_RESETTING, "正在復位，請稍候...", "Resetting, please wait...")                                                                                                                \
    X(BT_PWR_RESET_RECONNECT, "已復位，正在重新連線...", "Reset complete, reconnecting...")                                                                                                \
    X(BT_PWR_RESET_FAILED, "復位失敗，請重試", "Reset failed, please retry")                                                                                                               \
    X(BT_NEED_MODE2, "請先切換到模式2", "Switch to mode 2 first")                                                                                                                          \
    X(BT_SCAN_START, "開始掃描...", "Starting scan...")                                                                                                                                    \
    X(BT_NEED_CONNECT, "請先連線藍牙裝置", "Connect a Bluetooth device first")                                                                                                             \
    X(SETTINGS_FRONTLIGHT_TITLE, "前光", "Frontlight")                                                                                                                                     \
    X(SETTINGS_FRONTLIGHT_COOL, "冷光", "Cool")                                                                                                                                            \
    X(SETTINGS_FRONTLIGHT_WARM, "暖光", "Warm")                                                                                                                                            \
    X(SETTINGS_FRONTLIGHT_BOTH, "雙色", "Dual")                                                                                                                                   \
    X(SETTINGS_FRONTLIGHT_OFF, "關閉", "Off")                                                                                                                                              \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_FMT, "亮度：%d", "Brightness: %d")                                                                                                                    \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_DEC, "-", "-")                                                                                                                                        \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_INC, "+", "+")                                                                                                                                        \
    X(SETTINGS_ABOUT_MODEL, "裝置型號", "Device model")                                                                                                                                    \
    X(SETTINGS_ABOUT_CHIP, "晶片型號", "Chip")                                                                                                                                             \
    X(SETTINGS_ABOUT_CORES, "CPU 核心", "CPU cores")                                                                                                                                       \
    X(SETTINGS_ABOUT_CORES_FMT, "%u 核", "%u cores")                                                                                                                                       \
    X(OTA_CHECK_FAILED, "偵測失敗，請檢查網路後重試", "Check failed. Check network and retry.")                                                                                            \
    X(OTA_ALREADY_LATEST, "目前已是最新版本", "Firmware is up to date")                                                                                                                    \
    X(SETTINGS_ABOUT_FW, "系統版本", "Firmware version")                                                                                                                                   \
    X(SETTINGS_ABOUT_FW_VER_FMT, "v%s", "v%s")                                                                                                                                             \
    X(SETTINGS_ABOUT_BUILD, "編譯時間", "Build time")                                                                                                                                      \
    X(SETTINGS_ABOUT_MAC, "MAC 位址", "MAC")                                                                                                                                               \
    X(SETTINGS_ABOUT_FLASH, "Flash 容量", "Flash")                                                                                                                                         \
    X(SETTINGS_ABOUT_PSRAM, "PSRAM 總大小", "PSRAM")                                                                                                                                       \
    X(SETTINGS_ABOUT_NONE, "無", "None")                                                                                                                                                   \
    X(SETTINGS_TEST_AUTO, "自動測試", "Auto test")                                                                                                                                         \
    X(SETTINGS_TEST_TOUCH, "觸控測試", "Touch test")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY, "電池測試", "Battery test")                                                                                                                                   \
    X(SETTINGS_TEST_AGING, "老化測試", "Aging test")                                                                                                                                       \
    X(SETTINGS_TEST_OK, "正常", "OK")                                                                                                                                                      \
    X(SETTINGS_TEST_FAIL, "失敗", "Failed")                                                                                                                                                \
    X(SETTINGS_TEST_NOT_DETECTED, "未偵測到", "Not found")                                                                                                                                 \
    X(SETTINGS_TEST_READ_FAIL, "讀取失敗", "Read failed")                                                                                                                                  \
    X(SETTINGS_TEST_SDCARD, "SD卡", "SD card")                                                                                                                                             \
    X(SETTINGS_TEST_SD_MOUNT_FAIL, "未插卡/掛載失敗", "No card / mount fail")                                                                                                              \
    X(SETTINGS_TEST_AUDIO_TITLE, "音訊", "Audio")                                                                                                                                          \
    X(SETTINGS_TEST_AUDIO_HOLD, "按住說話", "Hold to talk")                                                                                                                                \
    X(SETTINGS_TEST_AUDIO_RECORDING, "錄音中…", "Recording…")                                                                                                                              \
    X(SETTINGS_TEST_AUDIO_CONFIRM, "錄音、喇叭是否正常？", "Mic and speaker OK?")                                                                                                          \
    X(SETTINGS_TEST_YES, "是", "Yes")                                                                                                                                                      \
    X(SETTINGS_TEST_NO, "否", "No")                                                                                                                                                        \
    X(RECORD_PLAYING, "播放中…", "Playing…")                                                                                                                                               \
    X(SETTINGS_TEST_CAMERA, "相機", "Camera")                                                                                                                                            \
    X(SETTINGS_TEST_BACK, "返回", "Back")                                                                                                                                                  \
    X(SETTINGS_TEST_BATTERY_HINT, "SOC: 3.30~4.30V; ≥4.30需穩30s→100%", "SOC: 3.30~4.30V; ≥4.30 hold 30s→100%")                                                                            \
    X(SETTINGS_TEST_BATTERY_GAUGE, "電量計", "Fuel gauge")                                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_SOC_SMOOTH, "電量(平滑)", "SOC (smooth)")                                                                                                                      \
    X(SETTINGS_TEST_BATTERY_SOC_RAW, "電量(瞬時)", "SOC (instant)")                                                                                                                        \
    X(SETTINGS_TEST_BATTERY_VOLT, "電壓", "Voltage")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_VOLT_RANGE, "電壓波動", "Voltage swing")                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_CURR, "電流", "Current")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_GAUGE_STAT, "表計狀態", "Gauge state")                                                                                                                         \
    X(SETTINGS_TEST_BATTERY_CHARGING, "充電中", "Charging")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_DISCHARGING, "放電中", "Discharging")                                                                                                                          \
    X(SETTINGS_TEST_BATTERY_IDLE_LOAD, "空載", "Idle")                                                                                                                                     \
    X(SETTINGS_TEST_BATTERY_VBUS, "VBUS", "VBUS")                                                                                                                                          \
    X(SETTINGS_TEST_BATTERY_CHIP_CHG, "晶片充電", "Chip charge")                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_CHG_EN, "充電使能", "Charge enable")                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_ICHG, "設定電流", "Charge current")                                                                                                                            \
    X(SETTINGS_TEST_BATTERY_VREG, "截止電壓", "Charge voltage")                                                                                                                            \
    X(SETTINGS_TEST_BATTERY_MATCH, "一致性", "Consistency")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_CHG_NOT, "未充電/已滿", "Not charging / full")                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_CHG_CC, "涓流/預充/CC", "Trickle/pre/CC")                                                                                                                      \
    X(SETTINGS_TEST_BATTERY_CHG_CV, "恆壓降流", "CV taper")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_CHG_TOPOFF, "Top-off", "Top-off")                                                                                                                              \
    X(SETTINGS_TEST_BATTERY_EN_ON, "開", "On")                                                                                                                                             \
    X(SETTINGS_TEST_BATTERY_EN_OFF, "關", "Off")                                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_VBUS_NONE, "無輸入", "No input")                                                                                                                               \
    X(SETTINGS_TEST_BATTERY_VBUS_SDP, "USB SDP", "USB SDP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_CDP, "USB CDP", "USB CDP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_DCP, "USB DCP", "USB DCP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_UNK_ADP, "未知介面卡", "Unknown adapter")                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_VBUS_NONSTD, "非標介面卡", "Non-std adapter")                                                                                                                  \
    X(SETTINGS_TEST_BATTERY_VBUS_OTG, "OTG", "OTG")                                                                                                                                        \
    X(SETTINGS_TEST_BATTERY_VBUS_ADP, "介面卡", "Adapter")                                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_VBUS_UNKNOWN_IN, "有輸入(未辨識)", "Input (unknown)")                                                                                                          \
    X(SETTINGS_TEST_BATTERY_MATCH_OK, "一致", "Match")                                                                                                                                     \
    X(SETTINGS_TEST_BATTERY_MATCH_DPDM, "一致(DPDM關)", "Match (DPDM off)")                                                                                                                \
    X(SETTINGS_TEST_BATTERY_MISMATCH_CHIP, "晶片在充/表計否", "Chip chg / gauge no")                                                                                                       \
    X(SETTINGS_TEST_BATTERY_MISMATCH_GAUGE, "表計在充/晶片否", "Gauge chg / chip no")                                                                                                      \
    X(SETTINGS_TEST_BATTERY_MISMATCH_NO_CHG, "有輸入未在充", "Input, not charging")                                                                                                        \
    X(SETTINGS_TEST_BATTERY_MISMATCH_NO_IN, "無輸入卻在充?", "No input but charging?")                                                                                                     \
    X(SETTINGS_TEST_AGING_NO_WALLPAPER, "暫無桌布", "No wallpaper")                                                                                                                         \
    X(SETTINGS_TEST_AGING_SD_FILE_READ, "桌布檔案讀取失敗，請檢查 SD 卡", "Cannot read wallpaper file. Check SD card.")                                                                     \
    X(SETTINGS_TEST_AGING_SD_IMAGE_INVALID, "桌布損壞或不完整，請更換圖片", "Image damaged or incomplete. Replace wallpaper.")                                                             \
    X(SETTINGS_TEST_AGING_SD_IMAGE_UNSUPPORTED, "桌布格式或尺寸不支援，請更換圖片", "Format or size unsupported. Replace wallpaper.")                                                       \
    X(SETTINGS_TEST_AGING_SD_DECODE, "桌布解碼失敗，請更換圖片後重試", "Cannot decode wallpaper. Replace image, retry.")                                                                   \
    X(SETTINGS_TEST_AGING_SD_MEMORY, "桌布解碼記憶體不足，稍後重試", "Not enough memory to decode. Retrying.")                                                                               \
    X(SETTINGS_TEST_AGING_SD_TASK, "桌布讀取任務建立失敗，稍後重試", "Cannot start wallpaper read task. Retrying.")                                                                       \
    X(SETTINGS_TEST_AGING_RESTART_COUNT_FMT, "重新啟動次數：%d", "Restarts: %d")                                                                                                               \
    X(SETTINGS_TEST_AGING_SAVE_FAILED, "老化狀態儲存失敗，正在重試", "Cannot save aging state. Retrying.")                                                                                 \
    X(SETTINGS_TEST_AGING_RUNNING, "老化測試中（震動迴圈）", "Aging in progress")                                                                                                          \
    X(STANDBY, "待命", "Standby")                                                                                                                                                          \
    X(CONNECTING, "連線中...", "Connecting...")                                                                                                                                            \
    X(LISTENING, "聆聽中...", "Listening...")                                                                                                                                              \
    X(SPEAKING, "回答中...", "Speaking...")                                                                                                                                                \
    X(PLEASE_WAIT, "請稍候...", "Please wait...")                                                                                                                                          \
    X(LOADING_PROTOCOL, "登入服務...", "Logging in...")                                                                                                                                    \
    X(VOICE_STARTING_NET, "正在聯網啟動，完成後自動開始", "Connecting; will start automatically")                                                                                          \
    X(SERVER_NOT_CONNECTED, "無法連線服務，請稍後再試", "Unable to connect to service")                                                                                                    \
    X(WIFI_CONFIG_MODE, "配網模式", "Wi-Fi Setup")                                                                                                                                         \
    X(NEED_WIFI_CFG, "請先完成配網", "Set up Wi-Fi first")                                                                                                                                 \
    X(VERSION, "版本 ", "Ver ")                                                                                                                                                            \
    X(ERROR, "錯誤", "Error")                                                                                                                                                              \
    X(CHECKING_NEW_VERSION, "檢查新版本...", "Checking for new version...")                                                                                                                \
    X(ACTIVATION, "啟用裝置", "Activation")                                                                                                                                                \
    X(ACTIVATION_CODE_FMT, "驗證碼:%s", "Code:%s")                                                                                                                                         \
    X(OTA_UPGRADE, "OTA 升級", "OTA Upgrade")                                                                                                                                              \
    X(UPGRADING, "正在升級系統...", "System is upgrading...")                                                                                                                              \
    X(UPGRADE_FAILED, "升級失敗", "Upgrade failed")                                                                                                                                        \
    X(OTA_SUCCESS_REBOOT, "升級成功，即將重新啟動", "Upgrade OK, rebooting")                                                                                                                   \
    X(OTA_MANUAL, "手動升級", "Manual upgrade")                                                                                                                                            \
    X(SERVER_ERROR, "服務錯誤", "Server error")                                                                                                                                            \
    X(SERVER_TIMEOUT, "服務逾時", "Server timeout")                                                                                                                                        \
    X(OTA_TITLE, "系統升級", "System upgrade")                                                                                                                                             \
    X(OTA_CUR_VER_FMT, "目前版本: %s", "Current: %s")                                                                                                                                      \
    X(OTA_NEW_VER_FMT, "新版本: %s", "New: %s")                                                                                                                                            \
    X(OTA_HINT, "升級過程請勿斷電", "Do not power off during upgrade")                                                                                                                     \
    X(OTA_CONFIRM_FMT, "發現新版本 %s\n是否升級？", "New version %s\nUpgrade?")                                                                                                            \
    X(OTA_SD_CONFIRM_FMT, "SD 系統升級\n目前 %s\n是否升級？", "SD firmware\nCurrent %s\nUpgrade?")                                                                                         \
    X(OTA_UPGRADE_NOW, "立即升級", "Upgrade now")                                                                                                                                          \
    X(OTA_IGNORE_VERSION, "忽略此版本", "Ignore version")                                                                                                                                  \
    X(OTA_REMIND_LATER, "稍後提醒", "Remind later")                                                                                                                                        \
    X(COMMON_CANCEL, "取消", "Cancel")                                                                                                                                                     \
    X(COMMON_REMOVE, "刪除", "Delete")                                                                                                                                                     \
    X(COMMON_SELECT_ALL, "全選", "Select all")                                                                                                                                             \
    X(TASK_API_ERROR, "介面返回錯誤", "API error")                                                                                                                                         \
    X(TASK_BATCH_COMPLETING, "批次完成中...", "Batch completing...")                                                                                                                       \
    X(TASK_BATCH_FAIL, "批次操作失敗", "Batch failed")                                                                                                                                     \
    X(TASK_BATCH_REMOVING, "批次刪除中...", "Deleting selected items...")                                                                                                                           \
    X(TASK_BATCH_RESULT_FMT, "成功 %d，失敗 %d", "%d ok, %d failed")                                                                                                                       \
    X(TASK_BATCH_START_FAIL, "批次任務啟動失敗", "Failed to start batch")                                                                                                                  \
    X(TASK_CHOOSE_ACTION, "選擇操作", "Choose action")                                                                                                                                     \
    X(TASK_COMPLETE, "完成", "Done")                                                                                                                                                       \
    X(TASK_COMPLETED, "已完成", "Completed")                                                                                                                                               \
    X(TASK_COMPLETED_N_FMT, "已完成 %d 項", "Completed %d")                                                                                                                                \
    X(TASK_COMPLETE_FAIL, "完成失敗", "Complete failed")                                                                                                                                   \
    X(TASK_COMPLETE_START_FAIL, "完成任務啟動失敗", "Failed to start complete")                                                                                                            \
    X(TASK_COMPLETE_TODO, "完成待辦", "Complete")                                                                                                                                          \
    X(TASK_COMPLETING, "完成中...", "Completing...")                                                                                                                                       \
    X(TASK_CONNECTING_NET, "正在聯網…", "Connecting…")                                                                                                                                     \
    X(TASK_CONN_FAIL, "建立連線失敗", "Connection failed")                                                                                                                                 \
    X(TASK_DATA_FORMAT_ERR, "資料格式錯誤", "Bad data format")                                                                                                                             \
    X(TASK_DELETED, "已刪除", "Deleted")                                                                                                                                                   \
    X(TASK_DELETE_FAIL, "刪除失敗", "Delete failed")                                                                                                                                       \
    X(TASK_DELETE_START_FAIL, "刪除任務啟動失敗", "Failed to start delete")                                                                                                                \
    X(TASK_DELETE_TODO, "刪除待辦", "Delete")                                                                                                                                              \
    X(TASK_DELETING, "刪除中...", "Deleting...")                                                                                                                                           \
    X(TASK_DONE_OK, "任務已完成", "Task completed")                                                                                                                                        \
    X(TASK_EMPTY_DONE, "暫無已完成任務", "No completed tasks")                                                                                                                             \
    X(TASK_EMPTY_TODO, "暫無待辦", "No todos")                                                                                                                                             \
    X(TASK_INVALID, "無效待辦", "Invalid todo")                                                                                                                                            \
    X(TASK_LOAD_FAIL, "載入失敗", "Load failed")                                                                                                                                           \
    X(TASK_NEED_WIFI_CFG, "請先完成配網", "Set up Wi-Fi first")                                                                                                                            \
    X(TASK_NET_NOT_READY, "網路未就緒", "Network not ready")                                                                                                                               \
    X(TASK_NO_COMPLETABLE, "沒有可完成的待辦", "Nothing to complete")                                                                                                                      \
    X(TASK_NO_NETWORK, "無網路", "No network")                                                                                                                                             \
    X(TASK_PARSE_FAIL, "回應解析失敗", "Response parse failed")                                                                                                                            \
    X(TASK_PLEASE_WAIT, "請稍候...", "Please wait...")                                                                                                                                     \
    X(TASK_REFRESH, "重新整理", "Refresh")                                                                                                                                                     \
    X(TASK_REFRESHED, "已重新整理", "Refreshed")                                                                                                                                               \
    X(TASK_REFRESHING, "重新整理中...", "Refreshing...")                                                                                                                                       \
    X(TASK_REFRESH_START_FAIL, "重新整理啟動失敗", "Failed to start refresh")                                                                                                                  \
    X(TASK_REMOVED_N_FMT, "已刪除 %d 項", "Deleted %d")                                                                                                                                    \
    X(TASK_REQUEST_FAIL, "請求失敗", "Request failed")                                                                                                                                     \
    X(TASK_SELECTED_FMT, "已選 %d", "Selected %d")                                                                                                                                         \
    X(TASK_SELECT_FIRST, "請先選擇", "Select items first")                                                                                                                                 \
    X(TASK_TAB_DONE, "已完成", "Done")                                                                                                                                                     \
    X(TASK_TAB_TODO, "待辦", "Todo")                                                                                                                                                       \
    X(TASK_TITLE_DONE, "已完成", "Done")                                                                                                                                                   \
    X(TASK_TITLE_TODO, "待辦事項", "Schedule")                                                                                                                                             \
    X(CONNECTED_TO, "已連線 ", "Connected ")                                                                                                                                               \
    X(SETTINGS_NET_WIFI_CFG_HINT, "掃描附近 WiFi，選擇後輸入密碼", "Scan nearby Wi-Fi and enter the password")                                                                             \
    X(SETTINGS_NET_REBOOT_COUNT_FMT, "%s\n%d 秒後重新啟動…", "%s\nRebooting in %d s…")                                                                                                         \
    X(SETTINGS_NET_REBOOTING, "正在重新啟動…", "Rebooting…")                                                                                                                                   \
    X(NETWORK_TITLE, "設定 WIFI", "Configure Wi-Fi")                                                                                                                                       \
    X(NETWORK_TAB_NEARBY, "附近", "Nearby")                                                                                                                                                \
    X(NETWORK_TAB_SAVED, "已儲存", "Saved")                                                                                                                                                \
    X(NETWORK_SCAN, "重新整理", "Refresh")                                                                                                                                                     \
    X(NETWORK_SCANNING, "正在掃描附近 WiFi…", "Scanning nearby Wi-Fi…")                                                                                                                    \
    X(NETWORK_WIFI_INIT, "正在初始化 WiFi…", "Initializing Wi-Fi…")                                                                                                                        \
    X(NETWORK_WIFI_INIT_FAIL, "WiFi 初始化失敗", "Wi-Fi init failed")                                                                                                                      \
    X(NETWORK_SCAN_FAIL, "啟動掃描失敗", "Failed to start scan")                                                                                                                           \
    X(NETWORK_SCAN_TIMEOUT, "掃描逾時", "Scan timed out")                                                                                                                                  \
    X(NETWORK_SCAN_DONE_FMT, "掃描完成，共 %d 個網路", "Scan done, %d networks")                                                                                                           \
    X(NETWORK_SCAN_TASK_FAIL, "無法啟動掃描任務", "Cannot start scan task")                                                                                                                \
    X(NETWORK_NEARBY_EMPTY, "未發現網路，點「重新整理」重試", "No networks. Tap Refresh to retry")                                                                                             \
    X(NETWORK_SAVED_EMPTY, "暫無已儲存的 WiFi", "No saved Wi-Fi yet")                                                                                                                      \
    X(NETWORK_AUTH_OPEN, "[開放]", "[Open]")                                                                                                                                               \
    X(NETWORK_AUTH_SECURE, "[加密]", "[Secured]")                                                                                                                                          \
    X(NETWORK_CONNECT_TO_FMT, "連線到：%s", "Connect to: %s")                                                                                                                              \
    X(NETWORK_PWD_HINT, "請輸入 WiFi 密碼（8~63 字元）", "Enter Wi-Fi password (8–63 chars)")                                                                                              \
    X(NETWORK_CANCEL, "取消", "Cancel")                                                                                                                                                    \
    X(NETWORK_CONNECTING_FMT, "正在連線 %s …", "Connecting to %s …")                                                                                                                       \
    X(NETWORK_CONNECTED_FMT, "已連線 %s", "Connected to %s")                                                                                                                               \
    X(NETWORK_CONNECT_FAIL, "連線失敗", "Connection failed")                                                                                                                               \
    X(NETWORK_CONNECT_FAIL_REFRESH, "請重新重新整理 WiFi 清單", "Please refresh the Wi-Fi list")                                                                                               \
    X(NETWORK_CONNECT_TIMEOUT, "連線逾時", "Connection timed out")                                                                                                                         \
    X(NETWORK_CONNECT_TIMEOUT_HINT, "未能在 15 秒內完成連線，請重試", "Could not connect within 15s; retry")                                                                               \
    X(NETWORK_CONNECT_TASK_FAIL, "無法啟動連線任務", "Cannot start connect task")                                                                                                          \
    X(NETWORK_SSID_INVALID, "SSID 不合法", "Invalid SSID")                                                                                                                                 \
    X(NETWORK_PWD_TOO_LONG, "密碼超長", "Password too long")                                                                                                                               \
    X(NETWORK_ERR_BAD_PASSWORD, "密碼錯誤，請重新輸入", "Wrong password; try again")                                                                                                       \
    X(NETWORK_ERR_AP_GONE, "未找到該 WiFi（訊號丟失）", "Wi-Fi not found (signal lost)")                                                                                                   \
    X(NETWORK_ERR_ASSOC, "關聯失敗，路由器拒絕連線", "Association failed; AP rejected")                                                                                                    \
    X(NETWORK_ERR_WEAK, "訊號太弱，連線逾時", "Signal too weak; timed out")                                                                                                                \
    X(NETWORK_ERR_REASON_FMT, "連線被拒絕 (reason=%u)", "Rejected (reason=%u)")                                                                                                            \
    X(NETWORK_DEFAULT_FMT, "%s（預設）", "%s (default)")                                                                                                                                   \
    X(NETWORK_SET_DEFAULT, "置頂", "Default")                                                                                                                                              \
    X(NETWORK_DELETE, "刪除", "Delete")                                                                                                                                                    \
    X(NETWORK_CLEAR_ALL, "清空", "Clear")                                                                                                                                                  \
    X(NETWORK_SET_DEFAULT_OK, "已設為預設網路", "Set as default network")                                                                                                                  \
    X(NETWORK_DELETED_OK, "已刪除該網路", "Network deleted")                                                                                                                               \
    X(NETWORK_CLEARED_OK, "已清空已儲存網路", "Cleared saved networks")                                                                                                                    \
    X(WIFI_STATUS_SCANNING, "WiFi掃描中", "WiFi scanning")                                                                                                                                 \
    X(WIFI_STATUS_CONNECTING, "WiFi連線中", "WiFi connecting")                                                                                                                             \
    X(VOLUME, "音量 ", "Volume ")                                                                                                                                                          \
    X(BOOK_ANTIALIAS, "字型平滑", "Anti-aliasing")                                                                                                                                           \
    X(BOOK_BAD_ARG, "引數錯誤", "Invalid argument")                                                                                                                                        \
    X(BOOK_BLANK, "（空白）", "(Blank)")                                                                                                                                                   \
    X(BOOK_BODY, "正文", "Body")                                                                                                                                                           \
    X(BOOK_CANCELLED, "已取消", "Cancelled")                                                                                                                                               \
    X(BOOK_CHAPTER_FMT, "第%d章", "Ch.%d")                                                                                                                                                 \
    X(BOOK_CHAPTER_NO_TEXT, "（本章無文字）", "(No text in chapter)")                                                                                                                      \
    X(BOOK_CHAPTER_PROGRESS, "底欄資訊", "Footer info")                                                                                                                                    \
    X(BOOK_CHECKSUM_FAIL, "校驗失敗", "Checksum failed")                                                                                                                                   \
    X(BOOK_CONN_FAIL, "建立連線失敗", "Connection failed")                                                                                                                                 \
    X(BOOK_CONTINUE, "繼續閱讀", "Continue")                                                                                                                                               \
    X(BOOK_COUNT_FMT, "%d本", "%d")                                                                                                                                                        \
    X(BOOK_DELETE_FAILED, "刪除失敗", "Delete failed")                                                                                                                                     \
    X(BOOK_DETAIL, "詳情", "Details")                                                                                                                                                      \
    X(BOOK_DOWNLOAD_FAIL, "下載失敗", "Download failed")                                                                                                                                   \
    X(BOOK_EMPTY_FILE, "空檔案", "Empty file")                                                                                                                                             \
    X(BOOK_FINISHED, "已看完", "Finished")                                                                                                                                                 \
    X(BOOK_FONT_EMPTY, "無可用字型", "No fonts")                                                                                                                                           \
    X(BOOK_FONT_NAME_INVALID, "檔名無效", "Invalid filename")                                                                                                                            \
    X(BOOK_FONT_TITLE, "字型", "Font")                                                                                                                                                     \
    X(BOOK_FOOTER_BATTERY, "電量", "Battery")                                                                                                                                              \
    X(BOOK_FOOTER_PROGRESS, "進度", "Progress")                                                                                                                                            \
    X(BOOK_FOOTER_TIME, "時間", "Time")                                                                                                                                                    \
    X(BOOK_FOOTER_TITLE, "章節名", "Chapter")                                                                                                                                              \
    X(BOOK_LINE_GAP, "行距", "Line spacing")                                                                                                                                               \
    X(BOOK_MARGIN_TOP, "上", "Top")                                                                                                                                                        \
    X(BOOK_MARGIN_BOTTOM, "下", "Bottom")                                                                                                                                                  \
    X(BOOK_MARGIN_LEFT, "左", "Left")                                                                                                                                                      \
    X(BOOK_MARGIN_RIGHT, "右", "Right")                                                                                                                                                    \
    X(BOOK_MARGIN, "邊距", "Margin")                                                                                                                                                       \
    X(BOOK_NET_NOT_READY, "網路未就緒", "Network not ready")                                                                                                                               \
    X(BOOK_NO_CONTINUE, "暫無可續", "Nothing to continue")                                                                                                                                 \
    X(BOOK_NO_DOWNLOAD_URL, "缺少下載位址", "Missing download URL")                                                                                                                        \
    X(BOOK_NO_LOCAL_FILE, "無本機檔案", "No local file")                                                                                                                                   \
    X(BOOK_NO_NETWORK, "無網路", "No network")                                                                                                                                             \
    X(BOOK_NO_RECENT, "暫無最近閱讀", "No recent books")                                                                                                                                   \
    X(BOOK_NO_SD, "未偵測到 SD 卡\n請插入後重試", "No SD card\nInsert and retry")                                                                                                          \
    X(BOOK_NO_SD_SHORT, "未偵測到 SD 卡", "No SD card")                                                                                                                                    \
    X(BOOK_OPEN_FAILED, "開啟失敗", "Open failed")                                                                                                                                         \
    X(BOOK_OPEN_FAILED_IO, "開啟失敗\n檔案不存在或 SD 讀取失敗", "Open failed\nFile missing or SD read failed")                                                                            \
    X(BOOK_OPEN_FAILED_DATA, "開啟失敗\n書籍損壞或正文格式無效", "Open failed\nDamaged book or invalid content")                                                                           \
    X(BOOK_OPEN_FAILED_MEMORY, "開啟失敗\n可用記憶體不足", "Open failed\nNot enough memory")                                                                                                 \
    X(BOOK_OPEN_FAILED_CACHE, "開啟失敗\n無法建立或讀取閱讀快取，請檢查儲存卡和剩餘空間",                                                                                                  \
      "Open failed\nCannot create or read the cache. Check the SD card and free space")                                                                                                    \
    X(BOOK_OPEN_FAILED_UNSUPPORTED, "開啟失敗\n暫不支援此書籍格式或檔案引數",                                                                                                              \
      "Open failed\nUnsupported book format or file parameters")                                                                                                                           \
    X(BOOK_OPEN_CANCELLED, "已取消開啟", "Opening cancelled")                                                                                                                              \
    X(BOOK_OPEN_FAILED_TASK, "開啟失敗\n無法啟動解析任務", "Open failed\nCannot start parse task")                                                                                         \
    X(BOOK_OPENING, "正在開啟", "Opening")                                                                                                                                                 \
    X(STORAGE_MOUNT_FAILED, "SD 卡初始化或掛載失敗，請重試", "Cannot initialize or mount SD card. Retry.") \
    X(STORAGE_NOT_READY, "SD 卡未就緒，請檢查後重試", "SD card not ready. Check it and retry.") \
    X(STORAGE_BUSY, "儲存暫不可用，請稍後重試", "Storage is busy. Try again shortly.") \
    X(STORAGE_USB_OWNED, "SD 卡正由 USB 使用，請先退出傳輸", "SD card is in use by USB. Stop transfer first.") \
    X(STORAGE_TIMEOUT, "儲存回應逾時，請檢查後重試", "Storage timed out. Check it and retry.") \
    X(STORAGE_NOT_FOUND, "檔案或目錄不存在，請重新整理後重試", "File or folder not found. Refresh and retry.") \
    X(STORAGE_ACCESS_DENIED, "無法存取檔案或目錄，請檢查許可權", "Access denied. Check file or folder permissions.") \
    X(STORAGE_FULL, "儲存空間不足，請清理後重試", "Storage is full. Free some space and retry.") \
    X(STORAGE_READ_ONLY, "儲存為只讀，無法儲存更改", "Storage is read-only. Changes cannot be saved.") \
    X(STORAGE_MEMORY, "儲存操作記憶體不足，請稍後重試", "Not enough memory. Try again shortly.") \
    X(STORAGE_CONFLICT, "目標檔案已存在，請重新整理後重試", "Target file already exists. Refresh and retry.") \
    X(BOOK_FOLDER, "資料夾", "Folder")                                                                                                                                                     \
    X(BOOK_LOADING, "載入中...", "Loading...")                                                                                                                                             \
    X(BOOK_ORIENT_LAND_LEFT, "左橫", "Left")                                                                                                                                               \
    X(BOOK_ORIENT_LAND_RIGHT, "右橫", "Right")                                                                                                                                             \
    X(BOOK_ORIENT_PORTRAIT, "直向", "Port.")                                                                                                                                               \
    X(BOOK_OUT_OF_MEMORY, "記憶體不足", "Out of memory")                                                                                                                                     \
    X(BOOK_PAGE_LOAD_FAILED, "無法載入頁面", "Cannot load page")                                                                                                                           \
    X(BOOK_PATH_INVALID, "路徑無效", "Invalid path")                                                                                                                                       \
    X(BOOK_READ_DURATION, "閱讀時長", "Total time")                                                                                                                                        \
    X(BOOK_READ_FAIL, "讀取失敗", "Read failed")                                                                                                                                           \
    X(BOOK_READ_PCT_FMT, "已閱讀%d.%d%%", "Read %d.%d%%")                                                                                                                                  \
    X(BOOK_RECENT, "最近閱讀", "Recent")                                                                                                                                                   \
    X(BOOK_SELECTED_FMT, "已選 %d", "Selected %d")                                                                                                                                         \
    X(BOOK_DELETING, "正在刪除，請等待操作結束...", "Deleting. Please wait for the operation to finish...")                                                                                \
    X(BOOK_DELETE_STOPPING, "正在停止，請等待目前檔案清理完成...",                                                                                                                         \
      "Stopping. Please wait for the current file cleanup to finish...")                                                                                                                   \
    X(BOOK_SHELF_TITLE, "我的書架", "My bookshelf")                                                                                                                                        \
    X(BOOK_SEARCH_HINT, "搜尋全部書籍", "Search all books") \
    X(PINYIN_DICT_UNAVAILABLE, "中文詞表不可用，請檢查詞表", "Chinese dictionary unavailable. Check dictionary.") \
    X(PINYIN_MODE_KEY, "中", "CN") \
    X(PINYIN_INPUT_FULL, "關鍵詞已達長度上限，請刪除部分文字", "Keyword is too long. Delete some text.") \
    X(PINYIN_TOO_LONG, "連續字母過長，請先選擇候選詞", "Too many letters. Select a candidate first.") \
    X(BOOK_SEARCH_EMPTY, "未找到匹配的書籍", "No matching books.") \
    X(BOOK_FOLDER_EMPTY, "資料夾為空", "Folder is empty") \
    X(BOOK_START, "開始閱讀", "Start reading")                                                                                                                                             \
    X(BOOK_STORAGE_UNAVAIL, "儲存目錄不可用", "Storage unavailable")                                                                                                                       \
    X(BOOK_TAP_ZONE_BACK, "返回", "Back")                                                                                                                                                  \
    X(BOOK_TAP_ZONE_FULL_REFRESH, "全刷一次", "Full refresh")                                                                                                                              \
    X(BOOK_TAP_ZONE_MENU, "選單", "Menu")                                                                                                                                                  \
    X(BOOK_TAP_ZONE_NEXT, "下一頁", "Next")                                                                                                                                                \
    X(BOOK_TAP_ZONE_NONE, "無", "None")                                                                                                                                                    \
    X(BOOK_TAP_ZONE_PREV, "上一頁", "Prev")                                                                                                                                                \
    X(BOOK_TAP_ZONES_PICK, "選擇動作", "Choose action")                                                                                                                                    \
    X(BOOK_TAP_ZONES_RESET, "恢復預設", "Reset")                                                                                                                                           \
    X(BOOK_TAP_ZONES_TITLE, "觸控分割槽", "Tap zones")                                                                                                                                       \
    X(BOOK_TOC, "目錄", "Contents")                                                                                                                                                        \
    X(BOOK_TOC_BUILDING, "目錄辨識中…", "Finding contents...")                                                                                                                             \
    X(BOOK_TOC_HOME, "首頁", "Home")                                                                                                                                                       \
    X(BOOK_TOC_EMPTY, "暫無目錄", "No contents")                                                                                                                                           \
    X(BOOK_TOC_PAGE_FMT, "目錄 %d/%d", "Contents %d/%d")                                                                                                                                   \
    X(BOOK_TODAY_DURATION, "今日時長", "Today")                                                                                                                                            \
    X(BOOK_UNDERLINE, "下劃線", "Underline")                                                                                                                                               \
    X(BOOK_UNDERLINE_DASHED, "虛線", "Dashed")                                                                                                                                             \
    X(BOOK_UNDERLINE_SOLID, "實線", "Solid")                                                                                                                                               \
    X(BOOK_WRITE_FAIL, "寫檔案失敗", "Write failed")                                                                                                                                       \
    X(CLOUD_API_ERROR, "介面返回錯誤", "API error")                                                                                                                                        \
    X(CLOUD_CANCELLED, "已取消", "Cancelled")                                                                                                                                              \
    X(CLOUD_CANCELLING, "正在取消…", "Cancelling…")                                                                                                                                        \
    X(CLOUD_CONN_FAIL, "建立連線失敗", "Connection failed")                                                                                                                                \
    X(CLOUD_CONNECT_NET, "連線網路…", "Connecting…")                                                                                                                                       \
    X(CLOUD_CONNECTING_NET, "正在聯網…", "Connecting…")                                                                                                                                    \
    X(CLOUD_COVER_FAIL, "封面載入失敗", "Cover load failed")                                                                                                                               \
    X(CLOUD_DATA_FORMAT_ERR, "資料格式錯誤", "Bad data format")                                                                                                                            \
    X(CLOUD_DELETE_FAIL, "刪除失敗", "Delete failed")                                                                                                                                      \
    X(CLOUD_DOWNLOAD_FAIL, "下載失敗", "Download failed")                                                                                                                                  \
    X(CLOUD_EMPTY_ALL, "暫無待傳輸資源", "Nothing to transfer")                                                                                                                            \
    X(CLOUD_EMPTY_BOOK, "暫無書籍", "No books")                                                                                                                                            \
    X(CLOUD_EMPTY_FONT, "暫無字型", "No fonts")                                                                                                                                            \
    X(CLOUD_EMPTY_WALLPAPER, "暫無桌布", "No Walls")                                                                                                                                       \
    X(CLOUD_FETCHING_LIST, "正在拉取清單…", "Fetching list…")                                                                                                                              \
    X(CLOUD_JSON_CREATE_FAIL, "JSON 建立失敗", "JSON create failed")                                                                                                                       \
    X(CLOUD_JSON_PARSE_FAIL, "JSON 解析失敗", "JSON parse failed")                                                                                                                         \
    X(CLOUD_JSON_SERIALIZE_FAIL, "JSON 序列化失敗", "JSON serialize failed")                                                                                                               \
    X(CLOUD_LOAD_COVER, "載入封面…", "Loading covers…")                                                                                                                                    \
    X(CLOUD_LOADING, "載入中…", "Loading…")                                                                                                                                                \
    X(CLOUD_MISSING_TASK_ID, "缺少 taskId", "Missing taskId")                                                                                                                              \
    X(CLOUD_NEED_WIFI_CFG, "請先完成配網", "Set up Wi-Fi first")                                                                                                                           \
    X(CLOUD_NET_NOT_READY, "網路未就緒", "Network not ready")                                                                                                                              \
    X(CLOUD_NO_COVER, "暫無封面", "No cover")                                                                                                                                              \
    X(CLOUD_NO_DOWNLOAD_URL, "缺少下載位址", "Missing download URL")                                                                                                                       \
    X(CLOUD_NO_LOCAL_FILE, "無本機檔案", "No local file")                                                                                                                                  \
    X(CLOUD_NO_NETWORK, "無網路", "No network")                                                                                                                                            \
    X(CLOUD_NO_SD, "未偵測到 SD 卡", "No SD card")                                                                                                                                         \
    X(CLOUD_PATH_INVALID, "路徑無效", "Invalid path")                                                                                                                                      \
    X(CLOUD_PENDING, "待接收", "Incoming")                                                                                                                                                 \
    X(CLOUD_PLEASE_WAIT, "請稍候", "Please wait")                                                                                                                                          \
    X(CLOUD_PREVIEW_FAIL, "無法預覽", "Cannot preview")                                                                                                                                    \
    X(CLOUD_PREVIEW_START_FAIL, "預覽啟動失敗", "Failed to start preview")                                                                                                                 \
    X(CLOUD_REFRESH, "重新整理", "Refresh")                                                                                                                                                    \
    X(CLOUD_REFRESHED, "已重新整理", "Refreshed")                                                                                                                                              \
    X(CLOUD_REFRESHING, "重新整理中…", "Refreshing…")                                                                                                                                          \
    X(CLOUD_REQUEST_FAIL, "請求失敗", "Request failed")                                                                                                                                    \
    X(CLOUD_FETCH_FAIL, "取得推送內容失敗，請檢查網路後重試",                                                                                                                              \
      "Failed to fetch incoming content. Check your network and try again.")                                                                                                               \
    X(CLOUD_SAVE, "儲存", "Save")                                                                                                                                                          \
    X(CLOUD_FILE_EXISTS, "此位置已有同名檔案", "A file with this name already exists")                                                                                                     \
    X(CLOUD_CONFLICT_FMT, "此位置已有同名檔案\n%s\n請選擇儲存方式", "File already exists\n%s\nChoose how to save")                                                                         \
    X(CLOUD_KEEP_BOTH, "保留兩份", "Keep both")                                                                                                                                            \
    X(CLOUD_SKIP_FILE, "跳過此檔案", "Skip file")                                                                                                                                          \
    X(CLOUD_REPLACE_FILE, "覆蓋原檔案", "Replace file")                                                                                                                                    \
    X(CLOUD_SAVE_FAIL, "儲存失敗", "Save failed")                                                                                                                                          \
    X(CLOUD_SAVE_LOCAL, "儲存到本機", "Save to device")                                                                                                                                    \
    X(CLOUD_SAVED_0_1, "已儲存 0 / 共 1", "Saved 0 / 1")                                                                                                                                   \
    X(CLOUD_SAVED_FMT, "已儲存 %d / 共 %d", "Saved %d / %d")                                                                                                                               \
    X(CLOUD_SAVED_SYNC_FAIL, "已儲存(同步失敗)", "Saved (sync failed)")                                                                                                                    \
    X(CLOUD_SAVING, "正在儲存", "Saving")                                                                                                                                                  \
    X(CLOUD_SAVING_NAME_FMT, "正在儲存\n%s", "Saving\n%s")                                                                                                                                 \
    X(CLOUD_SELECT_FIRST, "請先選擇", "Select items first")                                                                                                                                \
    X(CLOUD_SELECTED_FMT, "已選 %d", "Selected %d")                                                                                                                                        \
    X(CLOUD_STORAGE_UNAVAIL, "儲存目錄不可用", "Storage unavailable")                                                                                                                      \
    X(CLOUD_SYNC_FAIL, "同步失敗", "Sync failed")                                                                                                                                          \
    X(CLOUD_TAB_ALL, "全部", "All")                                                                                                                                                        \
    X(CLOUD_TAB_APP, "APP推送", "APP Push")                                                                                                                                                \
    X(CLOUD_TAB_AP, "AP傳輸", "Hotspot")                                                                                                                                                   \
    X(CLOUD_TAB_USB, "USB傳輸", "USB")                                                                                                                                                     \
    X(CLOUD_AP_STEP1, "第一步", "Step 1")                                                                                                                                                  \
    X(CLOUD_AP_JOIN, "連線裝置熱點，或掃描 QR Code連線", "Join the hotspot, or scan to join")                                                                                                      \
    X(CLOUD_AP_SSID_FMT, "WiFi名稱：%s", "Wi-Fi: %s")                                                                                                                                      \
    X(CLOUD_AP_STEP2, "第二步", "Step 2")                                                                                                                                                  \
    X(CLOUD_AP_OPEN, "用瀏覽器開啟以下位址：", "Open this address in a browser:")                                                                                                          \
    X(CLOUD_AP_HINT, "或掃描 QR Code開啟位址", "Or scan to open it")                                                                                                                               \
    X(CLOUD_AP_OPENING, "AP開啟中...", "Starting hotspot...")                                                                                                                              \
    X(CLOUD_AP_FAIL, "熱點啟動失敗", "Hotspot failed to start")                                                                                                                            \
    X(CLOUD_AP_FAIL_INIT, "WiFi初始化失敗", "Wi-Fi init failed")                                                                                                                           \
    X(CLOUD_AP_FAIL_START, "熱點開啟失敗", "Hotspot failed to start")                                                                                                                      \
    X(CLOUD_AP_FAIL_HTTP, "網頁服務啟動失敗", "Web page failed to start")                                                                                                                  \
    X(CLOUD_WIFI_FAIL, "WiFi連線失敗", "Wi-Fi connection failed")                                                                                                                          \
    X(CLOUD_CELLULAR_NEED_WIFI, "目前為4G聯網，請切換到Wi-Fi後重試", "Using 4G. Switch to Wi-Fi and try again.")                                                                           \
    X(CLOUD_USB_WAY, "方式一", "Method")                                                                                                                                                   \
    X(CLOUD_TAB_BOOK, "書籍", "Books")                                                                                                                                                     \
    X(CLOUD_TAB_FONT, "字型", "Fonts")                                                                                                                                                     \
    X(CLOUD_TAB_WALLPAPER, "桌布", "Walls")                                                                                                                                                \
    X(CLOUD_TASK_FAIL, "任務失敗", "Task failed")                                                                                                                                          \
    X(CLOUD_TYPE_BOOK, "書籍", "Book")                                                                                                                                                     \
    X(CLOUD_TYPE_FONT, "字型", "Font")                                                                                                                                                     \
    X(CLOUD_TYPE_WALLPAPER, "桌布", "Walls")                                                                                                                                               \
    X(CLOUD_UNKNOWN_TYPE, "未知型別", "Unknown type")                                                                                                                                      \
    X(CLOUD_WAIT_DOWNLOAD, "請等待下載任務結束", "Wait for download to finish")                                                                                                            \
    X(COMMON_DELETE, "刪除", "Delete")                                                                                                                                                     \
    X(COMMON_DELETE_CONFIRM, "確認刪除所選內容？", "Delete the selected content?") \
    X(COMMON_OFF, "關閉", "Off")                                                                                                                                                           \
    X(COMMON_ON, "開啟", "On")                                                                                                                                                             \
    X(STANDBY_CONN_FAIL, "建立連線失敗", "Connection failed")                                                                                                                              \
    X(STANDBY_DATE_FMT, "%02d月%02d日", "%02d/%02d")                                                                                                                                       \
    X(STANDBY_DATE_PLACEHOLDER, "--月--日", "--/--")                                                                                                                                       \
    X(STANDBY_DECODE_FAIL, "解碼失敗", "Decode failed")                                                                                                                                    \
    X(STANDBY_EMPTY_TODO, "暫無待辦", "No todos")                                                                                                                                          \
    X(STANDBY_NO_DATA, "無資料", "No data")                                                                                                                                                \
    X(STANDBY_NO_NETWORK, "無網路", "No network")                                                                                                                                          \
    X(STANDBY_NO_TODO_CACHE, "暫無清單快取", "No task cache")                                                                                                                              \
    X(STANDBY_NO_WEATHER, "無天氣", "No weather")                                                                                                                                          \
    X(STANDBY_PARSE_FAIL, "解析失敗", "Parse failed")                                                                                                                                      \
    X(STANDBY_REQUEST_FAIL, "請求失敗", "Request failed")                                                                                                                                  \
    X(STANDBY_WEATHER_FAIL, "天氣失敗", "Weather failed")                                                                                                                                  \
    X(STANDBY_WP_NOT_FOUND, "未找到待機桌布", "Standby wallpaper not found")                                                                                                               \
    X(WALLPAPER_ADJUST, "調整", "Adjust")                                                                                                                                                  \
    X(WALLPAPER_CHIP_SHUTDOWN, "關機", "Power-off")                                                                                                                                        \
    X(WALLPAPER_CHIP_STANDBY, "待機", "Standby")                                                                                                                                           \
    X(WALLPAPER_DELETE_BTN, "刪除桌布", "Delete wallpaper")                                                                                                                                \
    X(WALLPAPER_DELETE_FAIL, "刪除失敗", "Delete failed")                                                                                                                                  \
    X(WALLPAPER_DELETE_START_FAIL, "刪除啟動失敗", "Failed to start delete")                                                                                                               \
    X(WALLPAPER_DELETING, "正在刪除…", "Deleting…")                                                                                                                                        \
    X(WALLPAPER_EMPTY_FMT, "暫無桌布\n請放到 %s", "No wallpapers\nPlace in %s")                                                                                                            \
    X(WALLPAPER_ENABLE_FAIL, "啟用失敗", "Enable failed")                                                                                                                                  \
    X(WALLPAPER_FILE_MISSING, "檔案不存在", "File not found")                                                                                                                              \
    X(WALLPAPER_LOADING, "載入中…", "Loading…")                                                                                                                                            \
    X(WALLPAPER_ENTER_LOADING, "待機圖檔載入中...", "Loading standby image...")                                                                                                                \
    X(WALLPAPER_MIRROR_H, "映象", "Mirror")                                                                                                                                                \
    X(WALLPAPER_NAME_INVALID, "檔名無效", "Invalid filename")                                                                                                                            \
    X(WALLPAPER_OVERWRITE, "覆蓋", "Overwrite")                                                                                                                                            \
    X(WALLPAPER_PATH_INVALID, "路徑無效", "Invalid path")                                                                                                                                  \
    X(WALLPAPER_ROTATE_LEFT, "左轉", "Left")                                                                                                                                               \
    X(WALLPAPER_ROTATE_RIGHT, "右轉", "Right")                                                                                                                                             \
    X(WALLPAPER_SAVE, "儲存", "Save")                                                                                                                                                      \
    X(WALLPAPER_SAVE_AS, "另存為", "Save as")                                                                                                                                              \
    X(WALLPAPER_SAVE_FAIL, "儲存失敗", "Save failed")                                                                                                                                      \
    X(WALLPAPER_SAVING, "正在儲存…", "Saving…")                                                                                                                                            \
    X(WALLPAPER_SELECTED_FMT, "已選 %d", "Selected %d")                                                                                                                                    \
    X(WALLPAPER_SET_SHUTDOWN, "設為關機", "Set as power-off")                                                                                                                              \
    X(WALLPAPER_SET_STANDBY, "設為待機", "Set as standby")                                                                                                                                 \
    X(WALLPAPER_SET_READING, "設為閱讀背景", "Set as reading background")                                                                                                                  \
    X(WALLPAPER_READING_ON, "已設為閱讀背景", "Reading background selected")                                                                                                               \
    X(WALLPAPER_DISPLAY_MODE, "顯示方式", "Display mode")                                                                                                                                  \
    X(WALLPAPER_DECODE_FAIL_CODE, "解碼失敗（%u）", "Decode failed (%u)")                                                                                                                  \
    X(WALLPAPER_MODE_FULLSCREEN, "全畫面桌布", "Fullscreen wallpaper")                                                                                                                       \
    X(WALLPAPER_MODE_OVERLAY, "透明桌布", "Transparent wallpaper")                                                                                                                         \
    X(WALLPAPER_CLEAR_SELECTION, "取消設定", "Clear selection")                                                                                                                            \
    X(WALLPAPER_SHUTDOWN_ON, "已設為關機", "Power-off selected")                                                                                                                           \
    X(WALLPAPER_STANDBY_ON, "已設為待機", "Standby selected") \
    X(SETTINGS_DEVICE_INFORMATION, "裝置資訊", "Device information") \
    X(SETTINGS_CONVERSATION_SPEECH_SETTINGS, "語音設定", "Speech settings") \
    X(SETTINGS_CONVERSATION_CLOUD_SERVICE, "雲服務", "Cloud service") \
    X(SETTINGS_CONVERSATION_BAIWEN_AI, "百問AI", "Baiwen AI") \
    X(SETTINGS_CONVERSATION_XIAOZHI_AI, "小智AI", "Xiaozhi AI") \
    X(SETTINGS_CONVERSATION_NETEASE_AI, "網易AI", "NetEase AI") \
    X(SETTINGS_FONT_DEFAULT_FONT, "預設字型", "Default font") \
    X(SETTINGS_FONT_THE_WORLD_IS_FULL_OF_STORIES_MAKE_TIME_FOR_A_LITTLE_READING_01234, "山川湖海，萬物有聲。\n閱讀，讓每一刻更從容。\n0123456789  ABCDEFG\n設定 · 首頁 · 返回", "The world is full of stories.\nMake time for a little reading.\n0123456789  ABCDEFG\nSettings · Home · Back") \
    X(SETTINGS_FONT_APPLY, "應用", "Apply") \
    X(SETTINGS_FONT_UNABLE_TO_APPLY_TRY_AGAIN, "暫時無法應用，請重試", "Unable to apply. Try again.") \
    X(SETTINGS_FONT_UNABLE_TO_PREVIEW_TRY_AGAIN, "暫時無法預覽，請重試", "Unable to preview. Try again.") \
    X(SETTINGS_FONT_NOT_ENOUGH_MEMORY_TRY_AGAIN_LATER, "記憶體暫不足，請稍後重試", "Not enough memory. Try again later.") \
    X(SETTINGS_FONT_SYSTEM_FONT, "系統字型", "System font") \
    X(SETTINGS_FONT_UNABLE_TO_APPLY_THE_FONT_TRY_AGAIN, "無法應用字型，請重試", "Unable to apply the font. Try again.") \
    X(SETTINGS_FONT_FONT_UNAVAILABLE_CHECK_THE_FONT_FILE, "字型不可用，請檢查字型檔案", "Font unavailable. Check the font file.") \
    X(SETTINGS_FONT_UNABLE_TO_READ_THE_FONT_LIST_TRY_AGAIN_LATER, "暫時無法讀取字型清單，請稍後重試", "Unable to read the font list. Try again later.") \
    X(SETTINGS_FONT_AVAILABLE_FONTS, "可用字型", "Available fonts") \
    X(SETTINGS_SCREEN_CALIBRATION, "畫面校準", "Screen calibration") \
    X(SETTINGS_VCOM_CALIBRATION, "VCOM 校準值", "VCOM calibration") \
    X(SETTINGS_HAPTIC_SWITCH, "震動開關", "Haptic switch") \
    X(SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD, "儲存失敗，請檢查 SD 卡", "Could not save. Check the SD card.") \
    X(SETTINGS_KEYS_SD_UNAVAILABLE_CHANGES_APPLY_TO_THIS_SESSION_ONLY, "SD 卡不可用，設定僅本次生效", "SD unavailable. Changes apply to this session only.") \
    X(SETTINGS_KEYS_ASSIGNMENTS_CHANGED_PLEASE_CHOOSE_AGAIN, "繫結已變化，請重新選擇", "Assignments changed. Please choose again.") \
    X(SETTINGS_KEYS_ASSIGN_EXIT_STANDBY_TO_ANOTHER_PHYSICAL_KEY_FIRST, "請先將退出待機繫結到其它實體按鍵", "Assign exit standby to another physical key first.") \
    X(SETTINGS_KEYS_ASSIGN_POWER_OFF_TO_ANOTHER_KEY_FIRST, "請先將關機繫結到其它按鍵", "Assign power off to another key first.") \
    X(SETTINGS_KEYS_ASSIGN_ANYWAY, "仍然設定", "Assign anyway") \
    X(SETTINGS_KEYS_THIS_FUNCTION_IS_ALREADY_ASSIGNED_SHARE_IT, "功能已被其他按鍵使用，是否共用？", "This function is already assigned. Share it?") \
    X(SETTINGS_KEYS_LONG_PRESS, "長按", "Long press") \
    X(SETTINGS_KEYS_SHORT_PRESS, "短按", "Short press") \
    X(SETTINGS_KEYS_PAGE_FUNCTIONS, "區域性功能", "Page functions") \
    X(SETTINGS_KEYS_GLOBAL_FUNCTIONS, "全域性功能", "Global functions") \
    X(SETTINGS_KEYS_EXIT_STANDBY_REQUIRES_A_PHYSICAL_KEY_S_SHORT_PRESS_BOTTOM_KEYS_AN, "退出待機僅支援實體鍵短按，底部按鍵和長按不可設定。\n退出待機和關機須保留按鍵繫結。\n按住錄音僅支援非電源鍵長按。\n更換必留功能前，先繫結其他按鍵。\n全域性與區域性功能可同時設定，適用頁面優先執行區域性功能，其他頁面執行全域性功能。\n再次選擇可取消該功能，「不執行操作」清空目前短按或長按繫結。", "Exit standby requires a physical key's short press; bottom keys and long presses are unavailable.\nKeep bindings for exit standby and power off.\nHold to record requires a non-power key's long press.\nAssign a replacement before removing a required binding.\nGlobal and page functions can coexist. Page functions take priority on supported pages; other pages use the global function.\nSelect again to remove a function; No action clears this press assignment.") \
    X(SETTINGS_KEYS_FUNCTION_HELP, "功能說明", "Function help") \
    X(SETTINGS_KEYS_NOTE, "注意", "Note") \
    X(SETTINGS_KEYS_RESTORE_DEFAULT_SETTINGS, "恢復預設設定", "Restore default settings") \
    X(SETTINGS_KEYS_GESTURE_SWITCH, "手勢開關", "Gesture switch") \
    X(SETTINGS_KEYS_GESTURE_RECOGNITION, "手勢辨識", "Gesture recognition") \
    X(SETTINGS_KEYS_CUSTOMIZATION_GUIDE, "功能自訂說明", "Customization guide") \
    X(SETTINGS_KEYS_NOTES_ON_CUSTOMIZING_KEY_FUNCTIONS, "一些按鍵自訂功能時需要注意的事項", "Notes on customizing key functions.") \
    X(SETTINGS_KEYS_CUSTOM_FUNCTIONS, "自訂功能", "Custom functions") \
    X(SETTINGS_KEYS_RESTORE_DEFAULTS, "恢復預設設定", "Restore defaults") \
    X(SETTINGS_KEYS_RESET_KEY_FUNCTIONS, "重置按鍵功能", "Reset key functions") \
    X(SETTINGS_LOG_LOG_SETTINGS, "記錄檔設定", "Log settings") \
    X(SETTINGS_LOG_COLLECT_LOGS, "採集執行記錄檔", "Collect logs") \
    X(SETTINGS_LOG_LOCAL_LOGS, "本機記錄檔", "Local logs") \
    X(SETTINGS_LOG_LAST_UPDATED, "最近更新時間", "Last updated") \
    X(SETTINGS_LOG_LOG_ACTIONS, "記錄檔操作", "Log actions") \
    X(SETTINGS_NOT_CONNECTED, "未連線", "Not connected") \
    X(SETTINGS_4G_SIGNAL, "4G 訊號", "4G signal") \
    X(SETTINGS_WI_FI_SIGNAL, "Wi-Fi 訊號", "Wi-Fi signal") \
    X(SETTINGS_CONNECTION_MODE, "連線方式", "Connection mode") \
    X(SETTINGS_NETWORK_INFORMATION, "網路資訊", "Network information") \
    X(SETTINGS_PAGE_TURNER_SETTINGS, "翻頁器設定", "Page turner settings") \
    X(SETTINGS_D_MIN, "%d 分鐘", "%d min") \
    X(SETTINGS_ENGLISH, "繁體中文", "English") \
    X(SETTINGS_CONNECTIONS, "連線", "Connections") \
    X(SETTINGS_DISPLAY, "顯示", "Display") \
    X(SETTINGS_PREFERENCES, "使用偏好", "Preferences") \
    X(SETTINGS_SYSTEM, "系統", "System") \
    X(SETTINGS_KEYS_GESTURES, "按鍵與手勢", "Keys & gestures") \
    X(SETTINGS_SCREEN, "畫面", "Screen") \
    X(SETTINGS_PREPARING_NETWORK, "正在準備網路…", "Preparing network...") \
    X(SETTINGS_WI_FI_IS_OFF, "Wi-Fi 已關閉", "Wi-Fi is off.") \
    X(SETTINGS_WIFI_NETWORK_NAME, "網路名稱", "Network name") \
    X(SETTINGS_WIFI_STATUS, "狀態", "Status") \
    X(SETTINGS_WIFI_NOT_NEARBY, "未在附近", "Not nearby") \
    X(SETTINGS_WIFI_SIGNAL_STRENGTH, "訊號強度", "Signal strength") \
    X(SETTINGS_WIFI_SECURITY, "安全性", "Security") \
    X(SETTINGS_WIFI_FORGET_NETWORK, "忘記網路", "Forget network") \
    X(SETTINGS_WIFI_SAVED_NETWORKS, "已儲存的網路", "Saved networks") \
    X(SETTINGS_WIFI_OTHER_NETWORKS, "其它網路", "Other networks") \
    X(SETTINGS_WIFI_SCANNING_NEARBY_NETWORKS, "正在掃描附近網路…", "Scanning nearby networks...") \
    X(SETTINGS_WIFI_NO_NEARBY_NETWORKS, "未發現附近網路", "No nearby networks") \
    X(SETTINGS_TEST_MODES, "測試模式", "Test modes") \
    X(SETTINGS_SYSTEM_ACTIONS, "系統操作", "System actions") \
    X(BOOK_BOOKMARK_CANNOT_READ_BOOKMARKS, "無法讀取書簽檔案", "Cannot read bookmarks") \
    X(BOOK_BOOKMARK_BOOKMARK_FILE_IS_DAMAGED, "書簽檔案損壞", "Bookmark file is damaged") \
    X(BOOK_BOOKMARK_BOOKMARK_VERIFICATION_FAILED, "書簽檔案校驗失敗", "Bookmark verification failed") \
    X(BOOK_BOOKMARK_UNSUPPORTED_BOOKMARK_FILE, "不支援的書簽檔案", "Unsupported bookmark file") \
    X(BOOK_BOOKMARK_THE_BOOK_HAS_CHANGED_ORIGINAL_BOOKMARKS_CANNOT_BE_LOCATED, "書籍已變更，原書簽無法定位", "The book has changed. Original bookmarks cannot be located.") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_READ_BOOKMARKS, "記憶體不足，無法讀取書簽", "Not enough memory to read bookmarks") \
    X(BOOK_BOOKMARK_CANNOT_SAVE_BOOKMARKS_CHECK_THE_SD_CARD, "書簽儲存失敗，請檢查 SD 卡", "Cannot save bookmarks. Check the SD card.") \
    X(BOOK_BOOKMARK_NO_VALID_TEXT_POSITION, "無有效正文位置", "No valid text position") \
    X(BOOK_BOOKMARK_BOOKMARK_LIMIT_REACHED_256, "書簽已滿（最多256條）", "Bookmark limit reached (256)") \
    X(BOOK_BOOKMARK_NO_MORE_BOOKMARK_IDS_AVAILABLE, "書簽編號已滿", "No more bookmark IDs available") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_SAVE_BOOKMARKS, "記憶體不足，無法儲存書簽", "Not enough memory to save bookmarks") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_REMOVE_BOOKMARKS, "記憶體不足，無法移除書簽", "Not enough memory to remove bookmarks") \
    X(SETTINGS_SYSTEM_FONT_APPLIED_SUCCESSFULLY, "系統字型應用成功", "System font applied successfully") \
    X(SETTINGS_OK, "確定", "OK") \
    X(SETTINGS_FONT_RESTORE_FAILED, "系統字型恢復失敗，已使用預設字型。請檢查 SD 卡和字型檔案。", "Could not restore the system font. Using the default font. Check the SD card and font file.") \
    X(SETTINGS_KEYS_NO_ACTION, "不執行操作", "No action") \
    X(SETTINGS_KEYS_HELP_DO_NOTHING, "不執行操作。", "Do nothing.") \
    X(SETTINGS_KEYS_FULL_REFRESH, "全刷", "Full refresh") \
    X(SETTINGS_KEYS_HELP_REFRESH_THE_SCREEN_TO_CLEAR_GHOSTING, "全畫面重新整理一次，清除殘影。", "Refresh the screen to clear ghosting.") \
    X(SETTINGS_KEYS_HELP_GO_BACK_ONE_LEVEL_OR_CLOSE_THE_DIALOG, "返回上一層或關閉目前彈出視窗。", "Go back one level or close the dialog.") \
    X(SETTINGS_KEYS_GO_TO_HOME, "回到首頁", "Go to Home") \
    X(SETTINGS_KEYS_HELP_RETURN_TO_HOME, "回到系統首頁。", "Return to Home.") \
    X(SETTINGS_KEYS_VOLUME_UP, "音量＋", "Volume up") \
    X(SETTINGS_KEYS_HELP_INCREASE_MEDIA_VOLUME, "增加媒體音量。", "Increase media volume.") \
    X(SETTINGS_KEYS_VOLUME_DOWN, "音量－", "Volume down") \
    X(SETTINGS_KEYS_HELP_DECREASE_MEDIA_VOLUME, "降低媒體音量。", "Decrease media volume.") \
    X(SETTINGS_KEYS_MAXIMUM_VOLUME, "最大音量", "Maximum volume") \
    X(SETTINGS_KEYS_HELP_SET_MEDIA_VOLUME_TO_MAXIMUM, "設為最大音量。", "Set media volume to maximum.") \
    X(SETTINGS_KEYS_MINIMUM_VOLUME, "最小音量", "Minimum volume") \
    X(SETTINGS_KEYS_HELP_SET_MEDIA_VOLUME_TO_MINIMUM, "設為最小音量。", "Set media volume to minimum.") \
    X(SETTINGS_KEYS_BRIGHTER, "前光調亮", "Brighter") \
    X(SETTINGS_KEYS_HELP_INCREASE_FRONTLIGHT_BRIGHTNESS, "提高前光亮度。", "Increase frontlight brightness.") \
    X(SETTINGS_KEYS_DIMMER, "前光調暗", "Dimmer") \
    X(SETTINGS_KEYS_HELP_DECREASE_FRONTLIGHT_BRIGHTNESS, "降低前光亮度。", "Decrease frontlight brightness.") \
    X(SETTINGS_KEYS_ENTER_STANDBY, "進入待機", "Enter standby") \
    X(SETTINGS_KEYS_HELP_PUT_THE_DEVICE_INTO_STANDBY, "讓裝置進入待機。", "Put the device into standby.") \
    X(SETTINGS_KEYS_EXIT_STANDBY, "退出待機", "Exit standby") \
    X(SETTINGS_KEYS_HELP_WAKE_THE_DEVICE_FROM_STANDBY, "退出待機，恢復使用。", "Wake the device from standby.") \
    X(SETTINGS_KEYS_TOGGLE_MUTE, "靜音開關", "Toggle mute") \
    X(SETTINGS_KEYS_HELP_MUTE_OR_RESTORE_THE_PREVIOUS_VOLUME, "切換靜音，關閉靜音時恢復原音量。", "Mute or restore the previous volume.") \
    X(SETTINGS_KEYS_TOGGLE_FRONTLIGHT, "前光開關", "Toggle frontlight") \
    X(SETTINGS_KEYS_HELP_TURN_THE_FRONTLIGHT_OFF_OR_RESTORE_ITS_BRIGHTNESS, "切換前光，開啟時恢復原亮度。", "Turn the frontlight off or restore its brightness.") \
    X(SETTINGS_KEYS_HELP_POWER_OFF_TURN_ON_WITH_THE_POWER_KEY, "關閉裝置；再次開機使用電源鍵。", "Power off; turn on with the power key.") \
    X(SETTINGS_KEYS_HELP_GO_TO_THE_PREVIOUS_PAGE_HOLD_TO_REPEAT, "檢視上一頁，按住可連續翻頁。", "Go to the previous page; hold to repeat.") \
    X(SETTINGS_KEYS_HELP_GO_TO_THE_NEXT_PAGE_HOLD_TO_REPEAT, "檢視下一頁，按住可連續翻頁。", "Go to the next page; hold to repeat.") \
    X(SETTINGS_KEYS_OPEN_AI_APP, "快捷進入AI應用", "Open AI app") \
    X(SETTINGS_KEYS_HELP_OPEN_AI_FROM_HOME_OR_READING, "從首頁或閱讀頁開啟 AI 應用。", "Open AI from Home or reading.") \
    X(SETTINGS_KEYS_HOLD_TO_RECORD, "按住錄音", "Hold to record") \
    X(SETTINGS_KEYS_HELP_HOLD_TO_SPEAK_ON_AN_AI_PAGE_RELEASE_TO_FINISH, "在 AI 頁面按住說話，鬆開結束。", "Hold to speak on an AI page; release to finish.") \
    X(SETTINGS_KEYS_HELP_SHOW_OR_HIDE_SETTINGS_WHILE_READING_A_BOOK, "在正文中展開或收起閱讀設定。", "Show or hide settings while reading a book.") \
    X(SETTINGS_KEYS_STOP_SPEAKING, "打斷播報", "Stop speaking") \
    X(SETTINGS_KEYS_HELP_STOP_ASSISTANT_SPEECH_AND_RETURN_TO_IDLE, "停止助手目前播報，回到待命。", "Stop assistant speech and return to idle.") \
    X(SETTINGS_KEY_BOOT_KEY, "BOOT鍵", "BOOT key") \
    X(SETTINGS_KEY_POWER_KEY, "電源鍵", "Power key") \
    X(SETTINGS_KEY_VOLUME_UP_KEY, "音量加鍵", "Volume up key") \
    X(SETTINGS_KEY_VOLUME_DOWN_KEY, "音量減鍵", "Volume down key") \
    X(SETTINGS_KEY_BOTTOM_PREVIOUS_KEY, "底部上頁鍵", "Bottom previous key") \
    X(SETTINGS_KEY_BOTTOM_NEXT_KEY, "底部下頁鍵", "Bottom next key") \
    X(SETTINGS_KEY_HOME_KEY, "Home鍵", "Home key") \
    X(ASSISTANT_TO_DO_LIST, "記錄待辦", "To-do list") \
    X(ASSISTANT_ORGANIZE_IMPORTANT_THINGS_INTO_TASKS, "幫我把重要的事項整理成待辦", "Organize important things into tasks") \
    X(ASSISTANT_TRAVEL_ASSISTANT, "旅遊助手", "Travel assistant") \
    X(ASSISTANT_PLAN_FOOD_WEATHER_AND_TRANSPORT, "攻略、美食、天氣、交通，一鍵規劃", "Plan food, weather and transport") \
    X(ASSISTANT_EXPLORE_THE_WORLD, "探索世界", "Explore the world") \
    X(ASSISTANT_ASK_QUESTIONS_AND_DISCOVER_MORE, "解答各種疑問，探索未知", "Ask questions and discover more") \
    X(ASSISTANT_LET_S_CHAT, "陪伴聊天", "Let's chat") \
    X(ASSISTANT_RELAX_SHARE_FEELINGS_AND_PASS_THE_TIME, "放鬆交流、分享心情、打發時間", "Relax, share feelings and pass the time") \
    X(ASSISTANT_XZ_AI, "小智AI", "XZ AI") \
    X(ASSISTANT_NE_AI, "網易AI", "NE AI") \
    X(ASSISTANT_BW_AI, "百問AI", "BW AI") \
    X(ASSISTANT_HOLD_TO_TALK, "長\n按\n對\n話", "Hold\nto talk") \
    X(ASSISTANT_HELLO_I_M_YOUR_AI_ASSISTANT, "你好，\n我是你的智慧助手", "Hello,\nI'm your AI assistant") \
    X(ASSISTANT_HOW_CAN_I_HELP_YOU, "有什麼可以幫你？", "How can I help you?") \
    X(COMMON_WIFI, "Wi-Fi", "Wi-Fi") \
    X(COMMON_CELLULAR_4G, "4G", "4G") \
    X(COMMON_VCOM, "VCOM", "VCOM") \
    X(WORKBUDDY_TITLE, "WorkBuddy", "WorkBuddy")

// 构建时导出，网页及协议文案不进入固件运行时语言指针表。
#define LANG_EXTERNAL_LITERAL_LIST(X) \
    X(SD_UPLOAD_CONVERSION_HINT_EN, "\xEF\xBB\xBF" "Before uploading books and fonts, convert them with the tools at %s, then copy them into the corresponding SD folders. This can greatly improve book open efficiency and reading experience.\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_EN, "\xEF\xBB\xBF" "Before uploading books and fonts, convert them with the appropriate tools, then copy them into the corresponding SD folders. This can greatly improve book open efficiency and reading experience.\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_ZH, "\xEF\xBB\xBF" "書籍和字型在上傳前建議經過此網站 %s 的工具轉換後再上傳到SD對應目錄中，可大幅提升書籍開啟效率和閱讀體驗。\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_ZH, "\xEF\xBB\xBF" "書籍和字型在上傳前建議經過轉換工具處理後再上傳到SD對應目錄中，可大幅提升書籍開啟效率和閱讀體驗。\r\n") \
    X(VISION_PHOTO_UPLOAD_FAILED, "Photo upload failed / 照片上傳失敗，請重試") \
    X(VISION_SERVICE_NOT_CONFIGURED, "Vision service is not configured / 未設定視覺服務") \
    X(VISION_CAMERA_CAPTURE_UNAVAILABLE_RETRY, "Camera capture unavailable: retry / 無法拍攝，請重試") \
    X(VISION_NETWORK_IS_UNAVAILABLE, "Network is unavailable / 網路不可用，請重試") \
    X(VISION_CANNOT_CONNECT_TO_VISION_SERVICE, "Cannot connect to vision service / 無法連線視覺服務") \
    X(VISION_HTTP_ERROR, "Vision service HTTP error / 視覺服務 HTTP 錯誤: ") \
    X(VISION_RESPONSE_TOO_LARGE, "Vision response is too large / 視覺辨識結果過長") \
    X(VISION_RESPONSE_FAILED, "Vision response failed / 未能取得視覺辨識結果，請重試") \
    X(VISION_REQUEST_FAILED, "Vision request failed / 視覺請求失敗，請重試") \
    X(MCP_TOOL_GET_DEVICE_STATUS, "Get the current device status, including audio, screen, battery and network.\n查詢目前裝置狀態，包括音訊、螢幕、電池和網路。") \
    X(MCP_TOOL_SET_SPEAKER_VOLUME, "Set speaker volume. Query device status first if the current volume is unknown.\n設定揚聲器音量；目前音量未知時先查詢裝置狀態。") \
    X(MCP_TOOL_SET_SCREEN_BRIGHTNESS, "Set screen brightness.\n設定螢幕亮度。") \
    X(MCP_TOOL_TAKE_PHOTO, "Take a photo and explain it when asked to see or identify something.\n拍照並辨識畫面，適用於檢視或辨認眼前事物。") \
    X(MCP_TOOL_GET_SYSTEM_INFORMATION, "Get system information.\n取得系統資訊。") \
    X(MCP_TOOL_REBOOT_THE_SYSTEM, "Reboot the system.\n重新啟動裝置。") \
    X(MCP_TOOL_DOWNLOAD_AND_INSTALL_FIRMWARE_THEN_REBOOT, "Download and install firmware, then reboot.\n下載並安裝韌體，完成後重新啟動。") \
    X(MCP_TOOL_READER_STATUS, "Get which e-book voice reading uses: the one chosen by open_book, otherwise the most recently read (source=voice_selected/recent), with title, chapter and progress. Tell the user which case it is.\n查詢語音朗讀目前用哪本書：open_book 選的書（source=voice_selected），沒選過則為最近閱讀的書（source=recent），含書名、章節、進度；回覆時講清楚是哪一種。") \
    X(MCP_TOOL_READER_READ_PAGE, "Read one page of the current e-book aloud, verbatim. direction: stay = read the current page (start reading / read again); next = turn to the next page, then read it (continue / next page); prev = go back one page, then read it (previous page). mode: page (default) = read just this one page; chapter = keep reading page after page until the chapter ends (the server turns pages automatically; the user interrupts by waking the device) — use for 'read the whole chapter', 'keep reading', 'read to the end of the chapter'.\n逐字朗讀目前電子書的一頁。direction：stay＝念目前這頁（「念書」「開始念」「再念一次」）；next＝翻到下一頁再念（「繼續」「下一頁」）；prev＝回上一頁再念（「上一頁」）。mode：page（預設）＝只念這一頁（「念這頁」）；chapter＝一頁接一頁連續念到本章結束，伺服器自動翻頁、使用者喚醒即打斷（「念完這一章」「一直念下去」「繼續念到章末」），通常搭配 direction=stay 從目前這頁開始。") \
    X(MCP_TOOL_READER_LIST_BOOKS, "List e-books in the library (recently read first, at most 20) with progress. Use when the user asks what books there are.\n列出書庫的電子書（最近閱讀優先，最多 20 本）與進度；使用者問「有哪些書」時使用。") \
    X(MCP_TOOL_READER_OPEN_BOOK, "Choose an e-book by title (fuzzy match) for voice reading; later read_page and status use this book. Returns title and progress only. If the user asked to read a book (e.g. read Romance of the Three Kingdoms), call open_book first, then read_page with direction=stay. If not found, tell the user the candidates.\n依書名選書供語音朗讀（模糊比對），之後 read_page／status 都用這本；只回書名與進度。使用者說「念三國演義」時先 open_book，再 read_page(direction=stay)；找不到時把候選書名告訴使用者。") \
    X(MCP_TOOL_FRONTLIGHT_SET, "Control the reading frontlight. Only the given fields change. brightness 0-100 (raising is capped at +30 per call to avoid glare at night, so brighten step by step, e.g. +10 to +20; limited=true means the cap applied); warmth 0-100 (0 cool, 50 mixed, 100 warm); enabled: on / off / keep. Use for: too dark, dimmer, turn off the light, warmer light.\n調整閱讀前光，只改有給的欄位。brightness 0-100（調亮每次最多 +30，避免夜間刺眼，請漸進調整如 +10～+20；limited=true 表示有被限制）；warmth 0-100（0 冷光、50 冷暖混、100 暖光）；enabled：on／off／keep。用於「太暗了」「調暗一點」「關燈」「黃光一點」。目前值可先查 self.get_device_status 的 screen。") \
    X(MCP_TOOL_UI_OPEN, "Switch the device screen: home, bookshelf, todo, settings, assistant. Switching happens only after your reply finishes speaking, and leaving the assistant screen ENDS this voice conversation, so tell the user first (e.g. OK, switching to the bookshelf; the conversation will end).\n切換裝置畫面：home 首頁、bookshelf 書架、todo 待辦、settings 設定、assistant 百問。會等你這句回覆念完才切；離開百問畫面會結束這次語音對話，請先告訴使用者（例如「好，幫你切到書架，對話會先結束」）。") \
    X(MCP_TOOL_UPDATE_CHECK, "Check whether a newer firmware version exists. Query only: it never downloads or installs. status: available (new_version), up_to_date, deferred (busy, try later), failed. Installing must be done by the user on the device.\n查詢有沒有新版韌體，只查不裝。status：available（附 new_version）、up_to_date（目前已是最新版）、deferred（系統忙，稍後再試）、failed（查詢失敗）。要安裝請使用者在裝置上操作。") \
    X(MCP_TOOL_READER_ADD_BOOKMARK, "Bookmark the current page of the e-book used for voice reading (same book as read_page/status). already_bookmarked=true means the page already had one.\n幫語音朗讀那本書（同 read_page／status）目前這頁加書籤；already_bookmarked=true 表示這頁原本就有書籤。") \
    X(MCP_TOOL_READER_LIST_BOOKMARKS, "List bookmarks of the e-book used for voice reading, newest first (at most 10, each a short excerpt); total is the full count.\n列出語音朗讀那本書的書籤（新到舊，最多 10 筆，每筆為開頭摘要）；total 為書籤總數。") \
    X(MCP_READER_BOOKMARK_BUSY, "書籤正在儲存中，請稍後再試。") \
    X(MCP_READER_NO_BOOK, "目前沒有開著的書，請先在閱讀裡打開一本書。") \
    X(MCP_READER_BUSY, "這本書正在閱讀畫面裡開著，請先離開閱讀畫面再叫我念。") \
    X(MCP_READER_OPEN_FAILED, "這本書打不開，請到閱讀裡重新打開看看。") \
    X(MCP_READER_IMAGE_PAGE, "這頁是圖片，沒有文字可以念。") \
    X(MCP_READER_BOOK_END, "這本書已經念完了。") \
    X(MCP_READER_AT_START, "沒辦法再往前翻了：這是第一頁，或這頁之前的內容要到閱讀畫面往回翻。") \
    X(MCP_ERROR_INVALID_TOOL_ARGUMENTS, "工具引數無效，請檢查請求。Invalid tool arguments.") \
    X(MCP_ERROR_TOOL_EXECUTION_FAILED_PLEASE_RETRY, "工具執行失敗，請重試。Tool execution failed. Please retry.")

// X(name, zh, en)
#define LANG_WEB_STRING_LIST(X) \
    X(WEB_FILEMAN_CLOUDZAO_FILE_MANAGER, "CloudZao檔案管理", "CloudZao File Manager") \
    X(WEB_FILEMAN_SWITCH_THEME, "切換外觀", "Switch theme") \
    X(WEB_FILEMAN_READING_SD_CARD_STATUS, "正在讀取 SD 卡狀態…", "Reading SD card status...") \
    X(WEB_FILEMAN_UPLOAD_FILES_TO_THEIR_DESIGNATED_FOLDERS, "需注意上傳的檔案需放在指定目錄下", "Upload files to their designated folders") \
    X(WEB_FILEMAN_FONTS_TO_CONVERT, "待轉換字型", "Fonts to convert") \
    X(WEB_FILEMAN_BOOKS, "書籍", "Books") \
    X(WEB_FILEMAN_WALLPAPERS, "桌布", "Wallpapers") \
    X(WEB_FILEMAN_FONTS, "字型", "Fonts") \
    X(WEB_FILEMAN_AUTO_SORT, "自動分類", "Auto-sort") \
    X(WEB_FILEMAN_DETECT_FILE_TYPES_AND_UPLOAD_THEM_TO_THEIR_DESIGNATED_FOLDERS, "開啟後自動辨識檔案字尾，上傳時自動儲存到對應目錄", "Detect file types and upload them to their designated folders.") \
    X(WEB_FILEMAN_SELECTED_0, "已選 0 項", "Selected 0") \
    X(WEB_FILEMAN_FILE_NAME_CONTAINS_INVALID_CHARACTERS, "檔名含無效字元", "File name contains invalid characters") \
    X(WEB_FILEMAN_FILE_NAME_EXCEEDS_246_BYTES_SHORTEN_IT_A_CHINESE_CHARACTER_USUALL, "檔名超過 246 位元組，請縮短名稱（中文通常佔 3 位元組）", "File name exceeds 246 bytes. Shorten it (a Chinese character usually uses 3 bytes).") \
    X(WEB_FILEMAN_SAVE_PATH_IS_TOO_LONG_CHOOSE_A_FOLDER_CLOSER_TO_THE_ROOT, "儲存路徑過長，請選擇更淺的目錄", "Save path is too long. Choose a folder closer to the root.") \
    X(WEB_FILEMAN_OPERATION_INCOMPLETE, "操作未完成", "Operation incomplete") \
    X(WEB_FILEMAN_RELOAD, "重新載入", "Reload") \
    X(WEB_FILEMAN_ROOT_FOLDER, "根目錄", "Root folder") \
    X(WEB_FILEMAN_UPLOAD_FILES, "上傳檔案", "Upload files") \
    X(WEB_FILEMAN_NEW_FOLDER, "新建資料夾", "New folder") \
    X(WEB_FILEMAN_FOLDER_NAME, "資料夾名稱", "Folder name") \
    X(WEB_FILEMAN_FOLDER, "資料夾", "Folder") \
    X(WEB_FILEMAN_CREATE, "建立", "Create") \
    X(WEB_FILEMAN_DOWNLOAD, "下載", "Download") \
    X(WEB_FILEMAN_RENAME, "重新命名", "Rename") \
    X(WEB_FILEMAN_MOVE_HERE, "移動到此處", "Move here") \
    X(WEB_FILEMAN_MOVE_TO, "移動到", "Move to") \
    X(WEB_FILEMAN_MOVE, "移動", "Move") \
    X(WEB_FILEMAN_LOADING, "載入中", "Loading") \
    X(WEB_FILEMAN_CANNOT_READ_FOLDER, "無法讀取目錄", "Cannot read folder") \
    X(WEB_FILEMAN_PARENT_FOLDER, "上級目錄", "Parent folder") \
    X(WEB_FILEMAN_SAVE_TO, "儲存到：", "Save to: ") \
    X(WEB_FILEMAN_SAVE_TO_2, "儲存到", "Save to") \
    X(WEB_FILEMAN_CHOOSE_FILES, "選擇檔案", "Choose files") \
    X(WEB_FILEMAN_NO_MORE_FOLDERS, "已到底~", "No more folders") \
    X(WEB_FILEMAN_OPERATION_FAILED_REFRESH_TO_CHECK_THEN_RETRY, "操作失敗，請重新整理確認後重試", "Operation failed. Refresh to check, then retry.") \
    X(WEB_FILEMAN_WAIT_FOR_THE_UPLOAD_TO_FINISH_BEFORE_DOWNLOADING, "上傳期間暫不支援下載，請完成後重試", "Wait for the upload to finish before downloading.") \
    X(WEB_FILEMAN_SELECTED, "已選 ", "Selected ") \
    X(WEB_FILEMAN_ITEMS, " 項", " items") \
    X(WEB_FILEMAN_THIS_FOLDER_IS_EMPTY, "目前為空目錄", "This folder is empty") \
    X(WEB_FILEMAN_SD_CARD_FREE, "SD 卡剩餘 ", "SD card free: ") \
    X(WEB_FILEMAN_NO_SD_CARD_INSERT_ONE_AND_REFRESH, "未偵測到 SD 卡，請插卡後重新整理", "No SD card. Insert one and refresh.") \
    X(WEB_FILEMAN_CANNOT_READ_SD_CARD_STATUS, "SD 卡狀態讀取失敗：", "Cannot read SD card status: ") \
    X(WEB_FILEMAN_TRY_AGAIN, "請重試", "Try again") \
    X(WEB_FILEMAN_CANNOT_LOAD_FOLDER_REFRESH_TO_RETRY, "目錄未能載入，請重新整理重試", "Cannot load folder. Refresh to retry.") \
    X(WEB_FILEMAN_FOLDERS, " 個資料夾，", " folders, ") \
    X(WEB_FILEMAN_FILES, " 個檔案", " files") \
    X(WEB_FILEMAN_SHOWING_THE_FIRST, "只列出前 ", "Showing the first ") \
    X(WEB_FILEMAN_SAVING_ON_DEVICE, "裝置儲存中", "Saving on device") \
    X(WEB_FILEMAN_WAITING, "等待中", "Waiting") \
    X(WEB_FILEMAN_COMPLETED, "已完成", "Completed") \
    X(WEB_FILEMAN_CANCELLED, "已取消", "Cancelled") \
    X(WEB_FILEMAN_FAILED, "失敗", "Failed") \
    X(WEB_FILEMAN_NAME_CONFLICTS, "同名檔案 · ", "Name conflicts · ") \
    X(WEB_FILEMAN_UPLOAD_HISTORY, "上傳記錄 ", "Upload history ") \
    X(WEB_FILEMAN_COMPLETED_2, "完成 ", "Completed ") \
    X(WEB_FILEMAN_FAILED_2, " · 失敗 ", " · Failed ") \
    X(WEB_FILEMAN_CANCELLED_2, " · 取消 ", " · Cancelled ") \
    X(WEB_FILEMAN_CANCEL_REMAINING_UPLOADS, "取消剩餘上傳", "Cancel remaining uploads") \
    X(WEB_FILEMAN_CLEAR_HISTORY, "清除記錄", "Clear history") \
    X(WEB_FILEMAN_THE_CURRENT_FILE_IS_BEING_SAVED_AND_CANNOT_BE_CANCELLED_QUEUED_UP, "目前檔案正在裝置儲存，無法取消；可取消後續等待任務。", "The current file is being saved and cannot be cancelled. Queued uploads can be cancelled.") \
    X(WEB_FILEMAN_FILES_UPLOAD_AND_SAVE_IN_ORDER_KEEP_THIS_PAGE_IN_THE_FOREGROUND, "依次上傳並儲存，傳輸期間請保持頁面在前臺。", "Files upload and save in order. Keep this page in the foreground.") \
    X(WEB_FILEMAN_DEVICE_PROGRESS_UNAVAILABLE_RETRYING, "裝置進度暫不可用，正在重試…", "Device progress unavailable. Retrying...") \
    X(WEB_FILEMAN_CAPACITY_CHECK_FAILED_TRY_AGAIN, "容量校驗失敗，請重試", "Capacity check failed. Try again.") \
    X(WEB_FILEMAN_CANCELLING, "取消中", "Cancelling") \
    X(WEB_FILEMAN_UPLOADING, "上傳中", "Uploading") \
    X(WEB_FILEMAN_UPLOAD_FAILED, "上傳失敗", "Upload failed") \
    X(WEB_FILEMAN_CAPACITY_CHECK_TIMED_OUT_CONNECT_TO_THE_DEVICE_HOTSPOT_OR_THE_WI, "容量檢查逾時，請確認已連線裝置熱點或傳輸頁所示 WIFI 後重試", "Capacity check timed out. Connect to the device hotspot or the Wi-Fi shown on the transfer page and retry.") \
    X(WEB_FILEMAN_CANNOT_CONNECT_TO_THE_DEVICE_CONNECT_TO_ITS_HOTSPOT_OR_THE_WI_FI, "無法連線裝置，請確認已連線裝置熱點或傳輸頁所示 WIFI 後重試", "Cannot connect to the device. Connect to its hotspot or the Wi-Fi shown on the transfer page and retry.") \
    X(WEB_FILEMAN_NO_SD_CARD_INSERT_ONE_AND_RETRY, "未偵測到 SD 卡，請插卡後重試", "No SD card. Insert one and retry.") \
    X(WEB_FILEMAN_CANNOT_READ_FREE_SPACE_TRY_AGAIN, "剩餘容量讀取失敗，請重試", "Cannot read free space. Try again.") \
    X(WEB_FILEMAN_NOT_ENOUGH_SD_CARD_SPACE_NSELECTED_FILES, "SD 卡空間不足\\n所選檔案：", "Not enough SD card space\\nSelected files: ") \
    X(WEB_FILEMAN_RESERVED_FOR_QUEUE, "，佇列預留：", ", reserved for queue: ") \
    X(WEB_FILEMAN_FREE, "，剩餘：", ", free: ") \
    X(WEB_FILEMAN_UPLOAD_HAS_NOT_STARTED_SELECT_FEWER_FILES_OR_FREE_UP_SPACE, "。本次未開始上傳，請減少檔案或清理空間。", ". Upload has not started. Select fewer files or free up space.") \
    X(WEB_FILEMAN_UPLOAD_TIMED_OUT_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH_THE, "上傳逾時，儲存結果未知，請重新連線後重新整理目錄確認", "Upload timed out. Save result is unknown. Reconnect and refresh the folder to check.") \
    X(WEB_FILEMAN_UPLOAD_DISCONNECTED_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH, "上傳連線中斷，儲存結果未知，請重新連線後重新整理目錄確認", "Upload disconnected. Save result is unknown. Reconnect and refresh the folder to check.") \
    X(WEB_FILEMAN_CANNOT_START_UPLOAD, "無法開始上傳", "Cannot start upload") \
    X(WEB_FILEMAN_INVALID_DEVICE_UPLOAD_PROGRESS, "裝置上傳進度資料無效", "Invalid device upload progress") \
    X(WEB_FILEMAN_INVALID_DEVICE_UPLOAD_CHUNK, "裝置上傳分塊無效", "Invalid device upload chunk") \
    X(WEB_FILEMAN_HEARTBEAT_TIMED_OUT_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH, "心跳逾時，儲存結果未知，請重新連線後重新整理目錄確認", "Heartbeat timed out. Save result is unknown. Reconnect and refresh the folder to check.") \
    X(WEB_FILEMAN_INVALID_DEVICE_RESPONSE_REFRESH_THE_FOLDER_TO_CHECK_THE_RESULT, "裝置回應無效，請重新整理目錄確認結果", "Invalid device response. Refresh the folder to check the result.") \
    X(WEB_FILEMAN_UPLOAD_CONNECTION_FAILED_CHECK_THE_HOTSPOT_CONNECTION_AND_RETRY, "上傳連線失敗，請檢查熱點連線後重試", "Upload connection failed. Check the hotspot connection and retry.") \
    X(WEB_FILEMAN_SKIP_THIS_FILE_OR_CANCEL_AND_SHORTEN_ITS_NAME, "，請跳過或取消後縮短檔名。", ". Skip this file, or cancel and shorten its name.") \
    X(WEB_FILEMAN_KEEP_BOTH, "保留兩份", "Keep both") \
    X(WEB_FILEMAN_NEW_FILE_WILL_BE_SAVED_AS, "新檔案將儲存為 ", "New file will be saved as ") \
    X(WEB_FILEMAN_REPLACE_ORIGINAL, "替換原檔案", "Replace original") \
    X(WEB_FILEMAN_REPLACE_THE_ORIGINAL_AFTER_THE_NEW_FILE_IS_SAVED_SUCCESSFULLY, "新檔案儲存成功後替換原檔案", "Replace the original after the new file is saved successfully") \
    X(WEB_FILEMAN_SKIP_FILE, "跳過此檔案", "Skip file") \
    X(WEB_FILEMAN_KEEP_THE_ORIGINAL_ON_THE_DEVICE_AND_SKIP_THIS_UPLOAD, "保留裝置上的原檔案，不上傳此檔案", "Keep the original on the device and skip this upload") \
    X(WEB_FILEMAN_HOW_TO_HANDLE_NAME_CONFLICTS, "同名檔案處理方式", "How to handle name conflicts") \
    X(WEB_FILEMAN_COLLAPSE_NAME_CONFLICTS, "收起同名檔案處理", "Collapse name conflicts") \
    X(WEB_FILEMAN_NAME_CONFLICTS_2, "同名檔案 ", "Name conflicts ") \
    X(WEB_FILEMAN_PENDING, "待處理 ", "Pending ") \
    X(WEB_FILEMAN_AN_ITEM_WITH_THIS_NAME_ALREADY_EXISTS_HERE, "此位置已有同名項目 · ", "An item with this name already exists here · ") \
    X(WEB_FILEMAN_ALSO_APPLY_TO_THE_REMAINING, "也應用於其餘 ", "Also apply to the remaining ") \
    X(WEB_FILEMAN_CONFLICTING_FILES, " 個同名檔案", " conflicting files") \
    X(WEB_FILEMAN_CANCEL_THIS_BATCH, "取消本次新增", "Cancel this batch") \
    X(WEB_FILEMAN_CONTINUE, "繼續", "Continue") \
    X(WEB_FILEMAN_FINISH_THE_CURRENT_OPERATION_FIRST, "請先完成目前操作", "Finish the current operation first.") \
    X(WEB_FILEMAN_UNSUPPORTED_FILE_TYPE_CANNOT_AUTO_SORT_THIS_FILE, "檔案型別不支援，此檔案無法進行分類", "Unsupported file type. Cannot auto-sort this file.") \
    X(WEB_FILEMAN_CAPACITY_CHECK_FAILED, "容量校驗失敗", "Capacity check failed") \
    X(WEB_FILEMAN_FOLDER_LISTING_IS_INCOMPLETE_CHOOSE_ANOTHER_FOLDER_AND_RETRY, "目錄清單不完整，請更換目錄後重試", "Folder listing is incomplete. Choose another folder and retry.") \
    X(WEB_FILEMAN_FINISH_CHOOSING_FILES_OR_RESOLVING_NAME_CONFLICTS_FIRST, "請先完成檔案選擇或衝突處理", "Finish choosing files or resolving name conflicts first.") \
    X(WEB_FILEMAN_DELETE, "刪除 ", "Delete ") \
    X(WEB_FILEMAN_ITEMS_2, " 項？", " items?") \
    X(WEB_FILEMAN_DESELECT, "取消選中 ", "Deselect ") \
    X(WEB_FILEMAN_FOLDERS_AND_ALL_THEIR_CONTENTS_WILL_BE_PERMANENTLY_DELETED_IF_DEL, "資料夾及全部子項將一併刪除，無法恢復。中途失敗時，已刪除內容無法撤銷。", "Folders and all their contents will be permanently deleted. If deletion fails partway through, deleted items cannot be restored.") \
    X(WEB_FILEMAN_DELETING, "正在刪除", "Deleting") \
    X(WEB_FILEMAN_PROCESSING_SELECTED_ITEM, "處理所選項目 ", "Processing selected item ") \
    X(WEB_FILEMAN_KEEP_THIS_PAGE_IN_THE_FOREGROUND_AND_STAY_CONNECTED_DURING_DELETI, "請保持頁面在前臺，刪除期間請勿斷開裝置。", "Keep this page in the foreground and stay connected during deletion.") \
    X(WEB_FILEMAN_SOME_ITEMS_WERE_NOT_DELETED, "部分項目未刪除", "Some items were not deleted") \
    X(WEB_FILEMAN_OPERATION_FAILED, "操作失敗", "Operation failed") \
    X(WEB_FILEMAN_THE_RESULT_IS_UNKNOWN_REFRESH_TO_CHECK, "。目前操作結果未知，請重新整理確認。", ". The result is unknown. Refresh to check.") \
    X(WEB_FILEMAN_DELETION_INCOMPLETE, "刪除未全部完成", "Deletion incomplete") \
    X(WEB_FILEMAN_DELETION_COMPLETE, "刪除完成", "Deletion complete") \
    X(WEB_FILEMAN_DELETED, "已刪除 ", "Deleted ") \
    X(WEB_FILEMAN_FILES_OR_FOLDERS_PROCESSED, " 個檔案或資料夾，已處理 ", " files or folders; processed ") \
    X(WEB_FILEMAN_OK, "確定", "OK") \
    X(WEB_FILEMAN_REFRESH, "重新整理", "Refresh") \
    X(WEB_FILEMAN_NEW, "新建", "New") \
    X(WEB_FILEMAN_RETRY, "重試", "Retry") \
    X(WEB_FILEMAN_UPLOAD, "上傳", "Upload") \
    X(WEB_FILEMAN_DELETE_2, "刪除", "Delete") \
    X(WEB_FILEMAN_CANCEL, "取消", "Cancel") \
    X(WEB_FILEMAN_TEXT, "。", ".")

static const WeatherPhenom kPhenoms[] = {
    {"00", "晴", "Sunny", "Clear", "晴"},
    {"01", "多雲", "Cloudy", "Cloudy", "多云"},
    {"02", "陰", "Overcast", "Overcast", "阴"},
    {"03", "陣雨", "Shower", "Shower", "阵雨"},
    {"04", "雷陣雨", "Thundershower", "Thundershower", "雷阵雨"},
    {"05", "雷陣雨伴有冰雹", "Thundershower with hail", "Thundershower with hail", "雷阵雨伴有冰雹"},
    {"06", "雨夾雪", "Sleet", "Sleet", "雨夹雪"},
    {"07", "小雨", "Light rain", "Light rain", "小雨"},
    {"08", "中雨", "Moderate rain", "Moderate rain", "中雨"},
    {"09", "大雨", "Heavy rain", "Heavy rain", "大雨"},
    {"10", "暴雨", "Storm", "Storm", "暴雨"},
    {"11", "大暴雨", "Heavy storm", "Heavy storm", "大暴雨"},
    {"12", "特大暴雨", "Severe storm", "Severe storm", "特大暴雨"},
    {"13", "陣雪", "Snow flurry", "Snow flurry", "阵雪"},
    {"14", "小雪", "Light snow", "Light snow", "小雪"},
    {"15", "中雪", "Moderate snow", "Moderate snow", "中雪"},
    {"16", "大雪", "Heavy snow", "Heavy snow", "大雪"},
    {"17", "暴雪", "Snowstorm", "Snowstorm", "暴雪"},
    {"18", "霧", "Fog", "Fog", "雾"},
    {"19", "凍雨", "Ice rain", "Ice rain", "冻雨"},
    {"20", "沙塵暴", "Duststorm", "Duststorm", "沙尘暴"},
    {"21", "小到中雨", "Light to moderate rain", "Light to moderate rain", "小到中雨"},
    {"22", "中到大雨", "Moderate to heavy rain", "Moderate to heavy rain", "中到大雨"},
    {"23", "大到暴雨", "Heavy rain to storm", "Heavy rain to storm", "大到暴雨"},
    {"24", "暴雨到大暴雨", "Storm to heavy storm", "Storm to heavy storm", "暴雨到大暴雨"},
    {"25", "大暴雨到特大暴雨", "Heavy to severe storm", "Heavy to severe storm", "大暴雨到特大暴雨"},
    {"26", "小到中雪", "Light to moderate snow", "Light to moderate snow", "小到中雪"},
    {"27", "中到大雪", "Moderate to heavy snow", "Moderate to heavy snow", "中到大雪"},
    {"28", "大到暴雪", "Heavy snow to snowstorm", "Heavy snow to snowstorm", "大到暴雪"},
    {"29", "浮塵", "Dust", "Dust", "浮尘"},
    {"30", "揚沙", "Sand", "Sand", "扬沙"},
    {"31", "強沙塵暴", "Sandstorm", "Sandstorm", "强沙尘暴"},
    {"32", "濃霧", "Dense fog", "Dense fog", "浓雾"},
    {"33", "龍捲風", "Tornado", "Tornado", "龙卷风"},
    {"34", "弱高吹雪", "Weak high blow snow", "Weak high blow snow", "弱高吹雪"},
    {"35", "輕霧", "Mist", "Mist", "轻雾"},
    {"49", "強濃霧", "Heavy dense fog", "Heavy dense fog", "强浓雾"},
    {"53", "霾", "Haze", "Haze", "霾"},
    {"54", "中度霾", "Moderate haze", "Moderate haze", "中度霾"},
    {"55", "重度霾", "Severe haze", "Severe haze", "重度霾"},
    {"56", "嚴重霾", "Hazardous haze", "Hazardous haze", "严重霾"},
    {"57", "大霧", "Heavy fog", "Heavy fog", "大雾"},
    {"58", "特強濃霧", "Extra-heavy dense fog", "Extra-heavy dense fog", "特强浓雾"},
    {"301", "雨", "Rain", "Rain", "雨"},
    {"302", "雪", "Snow", "Snow", "雪"},
};

enum class LangStringId : size_t {
#define LANG_ENUM(name, zh, en) name,
    LANG_STRING_LIST(LANG_ENUM)
#undef LANG_ENUM
        kCount,
};

static constexpr size_t kLangStringCount = static_cast<size_t>(LangStringId::kCount);

static const char* const kLangZh[kLangStringCount] = {
#define LANG_ZH(name, zh, en) zh,
    LANG_STRING_LIST(LANG_ZH)
#undef LANG_ZH
};

static const char* const kLangEn[kLangStringCount] = {
#define LANG_EN(name, zh, en) en,
    LANG_STRING_LIST(LANG_EN)
#undef LANG_EN
};

const char* LangCode = LANG_DEFAULT_CODE;

const char* LangBookHomeLabel(bool chinese) {
    const size_t index = static_cast<size_t>(LangStringId::BOOK_TOC_HOME);
    return chinese ? kLangZh[index] : kLangEn[index];
}

#define LANG_DECL(name, zh, en) const char* LangString_##name = "";
LANG_STRING_LIST(LANG_DECL)
#undef LANG_DECL

static const char* LangNormalizeCode(const char* code) {
    if (code != nullptr && std::strcmp(code, "zh-CN") == 0) {
        return "zh-CN";
    }
    return "en-US";
}

static const char* const* LangLiteralsFor(const char* code) {
    if (code != nullptr && std::strcmp(code, "zh-CN") == 0) {
        return kLangZh;
    }
    return kLangEn;
}

static const char** const kLangTargets[] = {
#define LANG_TARGET(name, zh, en) &LangString_##name,
    LANG_STRING_LIST(LANG_TARGET)
#undef LANG_TARGET
};

static_assert(sizeof(kLangTargets) / sizeof(kLangTargets[0]) == sizeof(kLangZh) / sizeof(kLangZh[0]));
static_assert(sizeof(kLangTargets) / sizeof(kLangTargets[0]) == sizeof(kLangEn) / sizeof(kLangEn[0]));

static void LangApplyLiterals(const char* const* literals) {
    for (size_t i = 0; i < sizeof(kLangTargets) / sizeof(kLangTargets[0]); ++i) {
        *kLangTargets[i] = literals[i];
    }
}

static void LangPersistTask(void*) {
    unsigned failures = 0;
    for (;;) {
        const char* code;
        {
            std::lock_guard<std::mutex> lock(s_language_persist_mutex);
            code = s_pending_language;
        }
        bool saved = false;
        try {
            Settings settings("ui", true);
            const bool written = settings.SetString("language", code);
            saved = settings.Commit() && written;
        } catch (const std::bad_alloc&) {
            ESP_LOGE(TAG, "operation=save_language stage=allocate result=no_memory");
        }
        {
            std::lock_guard<std::mutex> lock(s_language_persist_mutex);
            if (code != s_pending_language) {
                failures = 0;
                continue;
            }
            if (saved) {
                s_pending_language = nullptr;
            }
            if (saved || ++failures >= 3) {
                s_language_writer = false;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(250 * failures));
    }
}

const char* LangCurrent() {
    return LangCode;
}

bool LangSetLanguage(const char* code, bool persist) {
    const char* normalized = LangNormalizeCode(code);
    const bool changed = (LangCode == nullptr) || (std::strcmp(LangCode, normalized) != 0);
    LangApplyLiterals(LangLiteralsFor(normalized));
    LangCode = normalized;
    if (persist) {
        std::lock_guard<std::mutex> lock(s_language_persist_mutex);
        s_pending_language = normalized;
        if (!s_language_writer) {
            s_language_writer = true;
            if (!TaskExecutor::Schedule([] { LangPersistTask(nullptr); }, TaskDomain::Storage)) {
                s_language_writer = false;
                ESP_LOGE(TAG, "operation=save_language stage=create_task result=no_memory; RAM retained");
            }
        }
    }
    return changed;
}

void LangInitFromNvs() {
    Settings settings("ui", false);
    const std::string saved = settings.GetString("language", "");
    if (saved.empty()) {
        LangSetLanguage(LANG_DEFAULT_CODE, false);
    } else {
        LangSetLanguage(saved.c_str(), false);
    }
}

struct LangStaticInit {
    LangStaticInit() {
        LangSetLanguage(LANG_DEFAULT_CODE, false);
    }
};
static LangStaticInit g_lang_static_init;


bool WeatherCodeKnown(const char* code) {
    if (code == nullptr || code[0] == '\0') {
        return false;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(p.code, code) == 0) {
            return true;
        }
    }
    return false;
}

const char* WeatherMapTextToCode(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return nullptr;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(text, p.zh) == 0 || std::strcmp(text, p.zh_src) == 0 || std::strcmp(text, p.en_day) == 0 || std::strcmp(text, p.en_night) == 0) {
            return p.code;
        }
    }
    return nullptr;
}

const WeatherPhenom* WeatherFindPhenom(const char* code) {
    if (code == nullptr || code[0] == '\0') {
        return nullptr;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(p.code, code) == 0) {
            return &p;
        }
    }
    return nullptr;
}
