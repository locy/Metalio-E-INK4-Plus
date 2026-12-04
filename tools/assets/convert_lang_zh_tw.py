"""把 lang_home.cc 中 X(name, zh, en) 的 zh 欄以 OpenCC s2twp 轉成繁體台灣用語。

只處理 LANG_STRING_LIST 與 LANG_WEB_STRING_LIST；name、en 欄與其他程式碼不動。
需要：pip install opencc
用法：python tools/assets/convert_lang_zh_tw.py main/assets/lang_home.cc
"""

import os
import re
import sys
import tempfile
from pathlib import Path

import opencc

MACROS = ("LANG_STRING_LIST", "LANG_WEB_STRING_LIST")
LIT = r'"(?:\\.|[^"\\])*"'
# 第 2 組為 zh 欄（可能是多段相鄰字串常值），第 3 組為 en 欄
ENTRY = re.compile(r"X\(\s*(\w+)\s*,[\s\\]*(" + LIT + r"(?:\s*" + LIT + r")*)([\s\\]*,[\s\\]*" + LIT + ")", re.S)
OVERRIDES: dict[str, str] = {
    # s2twp 轉錯或不合台灣用語時在這裡手動修正：{"轉換後": "修正後"}，依序套用
    "專案": "項目",  # 傳輸頁指檔案項目，非 project
    "當前": "目前",
    "獲取": "取得",
    "生成": "產生",
    "地址": "位址",
    "檢測": "偵測",
    "響應": "回應",
    "超時": "逾時",
    "記憶體卡": "記憶卡",
    "清屏": "清除畫面",
    "豎屏": "直向",
    "全屏": "全螢幕",
    "觸控式螢幕": "觸控螢幕",
    "攝像頭": "相機",
    "賬號": "帳號",
    "重啟": "重新啟動",
    "二維碼": "QR Code",
    "掃碼": "掃描 QR Code",
    " U 盤": "隨身碟",
    "U 盤": "隨身碟",
    "配置": "設定",
    "列表": "清單",
    "日誌": "記錄檔",
    "回復": "回覆",
    "返回回覆": "傳回回覆",
    "不匹配": "不相符",
    "本地": "本機",
    "\u201c": "「",
    "\u201d": "」",
    "文本框": "文字方塊",
    "文本": "文字",
    "單擊": "點一下",
    "回車": "Enter",
    "自定義": "自訂",
    "彈窗": "彈出視窗",
    "識別": "辨識",
    "模板": "範本",
    "訪問": "存取",
    # 以下因內建 font.fontpack 缺字（螢韌籤豎鈕鋸饋）改用字型內有的台灣用語
    "觸控螢幕": "觸控面板",
    "全螢幕": "全畫面",
    "螢幕壽命": "面板壽命",
    "螢幕忙": "顯示忙碌",
    "螢幕": "畫面",
    "韌體": "系統",
    "書籤": "書簽",
    "便籤": "便條",
    "豎排": "直排",
    "反饋": "回應",
    "抗鋸齒": "字型平滑",
    "按鈕": "按鍵",
}


def macro_span(text: str, macro: str) -> tuple[int, int]:
    start = text.index("#define " + macro + "(X)")
    pos = start
    while True:
        end = text.index("\n", pos)
        if not text[:end].rstrip().endswith("\\"):
            return start, end
        pos = end + 1


def convert(text: str) -> tuple[str, int]:
    cc = opencc.OpenCC("s2twp")
    total = 0
    for macro in MACROS:
        start, end = macro_span(text, macro)
        body = text[start:end]
        expected = len(re.findall(r"\bX\(\s*\w+\s*,", body))

        def repl(m: re.Match[str]) -> str:
            zh = cc.convert(m[2])
            for old, new in OVERRIDES.items():
                zh = zh.replace(old, new)
            return m[0][: m.start(2) - m.start(0)] + zh + m[3]

        new_body, count = ENTRY.subn(repl, body)
        if count != expected:
            raise SystemExit(f"{macro}: matched {count} entries, expected {expected}")
        text = text[:start] + new_body + text[end:]
        total += count
    return text, total


def main() -> None:
    path = Path(sys.argv[1])
    text, total = convert(path.read_text(encoding="utf-8"))
    fd, tmp = tempfile.mkstemp(dir=path.parent, prefix=path.name + ".")
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        f.write(text)
    os.chmod(tmp, path.stat().st_mode)
    os.replace(tmp, path)
    print(f"converted {total} entries in {path}")


if __name__ == "__main__":
    main()
