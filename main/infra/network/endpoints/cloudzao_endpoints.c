#include "sdkconfig.h"
#include "cloudzao_endpoints.h"

// 自架 server 網址放在不進 git 的 cloudzao_endpoints.local.h（LOCAL_CLOUDZAO_HOST／LOCAL_XIAOZHI_OTA_URL）；
// 沒有該檔時留空，裝置會自動略過這些端點
#if __has_include("cloudzao_endpoints.local.h")
#include "cloudzao_endpoints.local.h"
#endif
#ifndef LOCAL_CLOUDZAO_HOST
#define LOCAL_CLOUDZAO_HOST ""
#endif
#ifndef LOCAL_XIAOZHI_OTA_URL
#define LOCAL_XIAOZHI_OTA_URL ""
#endif

// Production endpoints.
const char cloudzao_app_store_url[] = "https://claw.cloudzao.cn/xiaozhi/api/v1/device/app-store";
const char cloudzao_host[] = LOCAL_CLOUDZAO_HOST;
const char cloudzao_ota_url[] = "";
const char xiaozhi_ota_url[] = LOCAL_XIAOZHI_OTA_URL;
const char yunxin_binding_url[] = "";
#if CONFIG_PRODUCT_GLOBAL
const char yunxin_ota_url[] = "";
const char yunxin_app_key[] = "";
#else
const char yunxin_ota_url[] = "";
const char yunxin_app_key[] = "";
#endif
const char yunxin_websocket_url[] = "";
const char yunxin_token[] = "";
const char cloudzao_book_tools_url[] = "";
const char cloudzao_path_sinicloud_token[] = "";
const char cloudzao_path_asr_transcribe[] = "";
const char cloudzao_path_asr_audio_records[] = "";
const char cloudzao_path_checklist_items_all[] = "/checklist/items";
const char cloudzao_path_checklist_item_prefix[] = "/checklist/items/";
const char cloudzao_path_checklist_item_complete_suffix[] = "/complete";
const char cloudzao_path_weather_latest[] = "";
const char cloudzao_path_device_settings_tts[] = "";
const char cloudzao_push_host[] = "https://claw.cloudzao.cn";
const char cloudzao_path_push_resources_next[] = "/xiaozhi/api/ink-screen/device/push-resources/next";
const char cloudzao_path_push_resources[] = "/xiaozhi/api/ink-screen/device/push-resources";
const char cloudzao_path_library_sync[] = "";
const char cloudzao_path_device_location_wifi[] = "";
const char cloudzao_vision_upload_host[] = "";
const char cloudzao_path_vision_upload[] = "";

const char cloudzao_log_upload_host[] = "";
const char cloudzao_path_device_logs[] = "";

