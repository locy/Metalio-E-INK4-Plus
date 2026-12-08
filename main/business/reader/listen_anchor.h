#pragma once

// 語音朗讀續聽用的純函式（不依賴 LVGL／ESP-IDF，tests/reader_listen 主機測試直接編譯）。
// 錨點是書檔內的穩定源位置，與排版、視口、裝置無關：同一本書在任何裝置都能定位到同一處。
//   章節書：s<source_chapter>/<block>/<byte_offset>/<para>
//   TXT：  t<byte_offset>/<para>
// para＝該位置是否段首（決定排版首行縮排）。

#include <cstdint>
#include <cstdlib>
#include <string>

struct ListenAnchor {
    bool txt = false;
    uint32_t chapter = 0;  // source_chapter（TXT 不用）
    uint32_t block = 0;    // 內容塊（TXT 不用）
    uint32_t offset = 0;   // 章節書：塊內位元組偏移；TXT：檔案位元組偏移
    bool para = true;
};

inline std::string EncodeListenAnchor(const ListenAnchor& a) {
    if (a.txt) {
        return "t" + std::to_string(a.offset) + "/" + (a.para ? "1" : "0");
    }
    return "s" + std::to_string(a.chapter) + "/" + std::to_string(a.block) + "/" + std::to_string(a.offset) + "/" +
           (a.para ? "1" : "0");
}

namespace listen_detail {
// 讀一個十進位數字，後面必須接 sep（sep=0 表示字串結尾）
inline bool ReadU32(const char*& p, char sep, uint32_t& out) {
    if (*p < '0' || *p > '9') {
        return false;
    }
    char* end = nullptr;
    const unsigned long v = std::strtoul(p, &end, 10);
    if (v > 0xFFFFFFFFul || *end != sep) {
        return false;
    }
    out = static_cast<uint32_t>(v);
    p = sep ? end + 1 : end;
    return true;
}
}  // namespace listen_detail

inline bool DecodeListenAnchor(const std::string& s, ListenAnchor& out) {
    if (s.size() < 4) {
        return false;
    }
    ListenAnchor a;
    const char* p = s.c_str() + 1;
    uint32_t para = 0;
    if (s[0] == 't') {
        a.txt = true;
        if (!listen_detail::ReadU32(p, '/', a.offset) || !listen_detail::ReadU32(p, 0, para)) {
            return false;
        }
    } else if (s[0] == 's') {
        if (!listen_detail::ReadU32(p, '/', a.chapter) || !listen_detail::ReadU32(p, '/', a.block) ||
            !listen_detail::ReadU32(p, '/', a.offset) || !listen_detail::ReadU32(p, 0, para)) {
            return false;
        }
    } else {
        return false;
    }
    if (para > 1) {
        return false;
    }
    a.para = para == 1;
    out = a;
    return true;
}

// 「第十二章」「第 567 章」「第二百零五回」→ 章號；不是第N章（節／回）回 -1。
// 規則同 eink-devtools ebook.chapter_number，多收「回」。
inline int ListenChapterNumber(const std::string& title) {
    static const char* const kDigits[] = {"零", "一", "二", "三", "四", "五", "六", "七", "八", "九"};
    size_t i = 0;
    while (i < title.size() && (title[i] == ' ' || title[i] == '\t')) {
        ++i;
    }
    if (title.compare(i, 3, "第") != 0) {
        return -1;
    }
    i += 3;
    while (i < title.size() && title[i] == ' ') {
        ++i;
    }
    long value = 0;
    bool any = false;
    if (i < title.size() && title[i] >= '0' && title[i] <= '9') {
        while (i < title.size() && title[i] >= '0' && title[i] <= '9' && value < 1000000) {
            value = value * 10 + (title[i] - '0');
            ++i;
            any = true;
        }
    } else {
        long section = 0;  // 千位以下累計
        long digit = -1;   // 尚未乘單位的數字
        while (i + 3 <= title.size()) {
            const std::string ch = title.substr(i, 3);
            int d = -1;
            for (int k = 0; k < 10; ++k) {
                if (ch == kDigits[k]) {
                    d = k;
                }
            }
            if (ch == "〇") {
                d = 0;
            } else if (ch == "兩") {
                d = 2;
            }
            int unit = 0;
            if (ch == "十") {
                unit = 10;
            } else if (ch == "百") {
                unit = 100;
            } else if (ch == "千") {
                unit = 1000;
            }
            if (d >= 0) {
                digit = d;
            } else if (unit) {
                section += (digit < 0 ? 1 : digit) * unit;  // 「十二」的十前面沒有數字＝一十
                digit = -1;
            } else {
                break;
            }
            any = true;
            i += 3;
        }
        value = section + (digit < 0 ? 0 : digit);
    }
    while (i < title.size() && title[i] == ' ') {
        ++i;
    }
    if (!any || !(title.compare(i, 3, "章") == 0 || title.compare(i, 3, "節") == 0 || title.compare(i, 3, "回") == 0)) {
        return -1;
    }
    return static_cast<int>(value);
}
