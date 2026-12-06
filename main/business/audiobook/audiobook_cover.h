#pragma once
#include "audiobook_core.h"
#include "infra/image/raster_image.h"

// 有聲書封面：解碼成 L8 灰度並以 SD sidecar 快取（/metalio/e-ink/audiobooks/.cache/），書庫與播放頁共用。
namespace Audiobook {

/**
 * @brief 取得 box×box 內等比縮放的灰度封面（阻塞讀 SD 與解碼，須在背景任務呼叫）
 * @return 沒有封面或解碼失敗回 false；快取寫入失敗不影響回傳（下次再解碼）
 */
bool LoadCover(const audiobook::BookEntry& book, int box, RasterImage& out);

/** @brief 刪掉某本書所有尺寸的封面快取（呼叫端須已取得 SD 准入） */
void DropCoverCache(const audiobook::BookEntry& book);

/** @brief 書庫檢視偏好：true＝縮圖，false＝清單（預設）；存在 SD，讀不到就用預設 */
bool LoadGridPref();
void SaveGridPref(bool grid);

}  // namespace Audiobook
