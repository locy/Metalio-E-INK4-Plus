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
# MP3（CBR 無 Xing、VBR 有 Xing、單聲道）與 WAV（8 kHz 單聲道、48 kHz 雙聲道）；ffmpeg 預設寫 ID3v2
ffmpeg -v error "${SRC[@]}" -ac 2 -c:a libmp3lame -b:a 128k -write_xing 0 "$TMP/cbr.mp3"
ffmpeg -v error "${SRC[@]}" -ac 2 -c:a libmp3lame -q:a 4 "$TMP/vbr.mp3"
ffmpeg -v error -f lavfi -i "sine=frequency=440:duration=6:sample_rate=22050" -ac 1 -c:a libmp3lame -b:a 64k "$TMP/mono22.mp3"
# 串流格式同 server（EdgeTTS 24 kHz mono 48 kbps CBR），不寫 ID3／Xing
ffmpeg -v error -f lavfi -i "sine=frequency=440:duration=6:sample_rate=24000" -ac 1 -c:a libmp3lame -b:a 48k -write_xing 0 -id3v2_version 0 -f mp3 "$TMP/stream24.mp3"
ffmpeg -v error -f lavfi -i "sine=frequency=440:duration=6:sample_rate=8000" -ac 1 -c:a pcm_s16le "$TMP/a.wav"
ffmpeg -v error -f lavfi -i "sine=frequency=440:duration=6:sample_rate=48000" -ac 2 -c:a pcm_s16le "$TMP/b.wav"
g++ -std=c++17 -Wall -Wextra -O1 -I "$ROOT/main" -o "$TMP/t" "$ROOT/tests/audiobook/audiobook_host_test.cc" \
    "$ROOT/main/business/audiobook/audiobook_core.cc" "$ROOT/main/business/audiobook/m4a_demux.cc" "$ROOT/main/business/audiobook/mp3_reader.cc" \
    "$ROOT/main/business/audiobook/wav_reader.cc"
"$TMP/t" "$TMP/book.m4b" 1 "$TMP/nero.m4a" 1 "$TMP/plain.m4a" 0 "$TMP/book.m4b.qt.m4b" 1 \
    "$TMP/cbr.mp3" 44100:2 "$TMP/vbr.mp3" 44100:2 "$TMP/mono22.mp3" 22050:1 "$TMP/a.wav" 8000:1 "$TMP/b.wav" 48000:2 "$TMP/stream24.mp3" s
