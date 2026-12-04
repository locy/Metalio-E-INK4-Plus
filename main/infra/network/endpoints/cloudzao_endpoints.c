#include "sdkconfig.h"
#include "cloudzao_endpoints.h"

// Production endpoints.
const char cloudzao_app_store_url[] = "https://claw.cloudzao.cn/xiaozhi/api/v1/device/app-store";
const char cloudzao_host[] = "http://192.168.7.5:8010";
const char cloudzao_ota_url[] = "";
const char xiaozhi_ota_url[] = "http://192.168.7.5:8003/xiaozhi/ota/";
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

const char cloudzao_workbuddy_host[] = "";
const char cloudzao_path_workbuddy_authorization[] = "";
const char cloudzao_path_workbuddy_authorization_sessions[] = "";
const char cloudzao_path_workbuddy_text_turn[] = "";
const char cloudzao_path_workbuddy_asr_stream[] = "";
const char cloudzao_path_workbuddy_local_messages[] = "";
const char cloudzao_path_workbuddy_local_status[] = "";
const char cloudzao_path_workbuddy_local_reply[] = "";
