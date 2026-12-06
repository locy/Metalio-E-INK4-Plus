#pragma once

/** @brief BOOT 键按下 */
void BootKey_OnPressDown();

/** @brief BOOT 键抬起 */
void BootKey_OnPressUp();

/** @brief BOOT 键短按单击 */
void BootKey_OnClick();

/** @brief BOOT 键双击 */
void BootKey_OnDoubleClick();

/** @brief BOOT 键长按 */
void BootKey_OnLongPress();

/** @brief 电源键短按：进入低功耗待机 Overlay */
void PowerKey_OnClick();

/**
 * @brief 註冊電源鍵短按攔截（待機喚醒之後、進待機之前呼叫）；回傳 true 表示已接手，不進待機
 * @note 供應用層掛入（如有聲書關螢幕模式），避免 common 反向依賴 apps；只保留一個，重複註冊覆蓋
 */
void PowerKey_SetInterceptor(bool (*interceptor)());

/** @brief 只詢問攔截器（不進待機）；供在 UiModal 之前處理電源鍵，因為攔截者自己的遮罩可能就是 modal */
bool PowerKey_Intercept();

/** @brief 当前 BOOT 键是否仍按住 */
bool BootKey_IsHeld();

/** @brief 本轮按下是否已触发过长按（用于抑制短按） */
bool BootKey_DidLongPress();
