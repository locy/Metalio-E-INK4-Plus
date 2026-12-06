#!/usr/bin/env bash
# 主機端測試：產生含章節的 M4B／M4A 測試檔後編譯執行
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
printf ';FFMETADATA1\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=3000\ntitle=第一章\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=3000\nEND=6000\ntitle=第二章\n' > "$TMP/meta.txt"
SRC=(-f lavfi -i "sine=frequency=440:duration=6:sample_rate=44100")
ENC=(-ac 2 -c:a aac -b:a 64k)
ffmpeg -v error "${SRC[@]}" -i "$TMP/meta.txt" -map 0 -map_chapters 1 "${ENC[@]}" -f ipod "$TMP/book.m4b"
ffmpeg -v error "${SRC[@]}" -i "$TMP/meta.txt" -map 0 -map_chapters 1 "${ENC[@]}" -f mp4 "$TMP/nero.m4a"
ffmpeg -v error "${SRC[@]}" "${ENC[@]}" -movflags +faststart "$TMP/plain.m4a"
# 把 chpl 改名成 free，強制走 QuickTime 章節文字軌
python3 -c "import sys;p=sys.argv[1];d=open(p,'rb').read();assert d.count(b'chpl')==1;open(p+'.qt.m4b','wb').write(d.replace(b'chpl',b'free'))" "$TMP/book.m4b"
g++ -std=c++17 -Wall -Wextra -O1 -I "$ROOT/main" -o "$TMP/t" "$ROOT/tests/audiobook/audiobook_host_test.cc" \
    "$ROOT/main/business/audiobook/audiobook_core.cc" "$ROOT/main/business/audiobook/m4a_demux.cc"
"$TMP/t" "$TMP/book.m4b" 1 "$TMP/nero.m4a" 1 "$TMP/plain.m4a" 0 "$TMP/book.m4b.qt.m4b" 1
