// 主機端最小測試：自然排序、書庫上限、進度 sidecar、降取樣、M4A 拆檔與章節。
// 執行：tests/audiobook/run.sh（需要 g++ 與 ffmpeg）
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "business/audiobook/audiobook_core.h"
#include "business/audiobook/m4a_demux.h"
#include "business/audiobook/pcm_source.h"

using namespace audiobook;

static bool FileRead(void* ctx, uint64_t pos, void* dst, size_t len) {
    auto* f = static_cast<FILE*>(ctx);
    return fseek(f, long(pos), SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
}

// 串流：每次只給一點資料、穿插逾時（回 0），結尾可選擇正常結束或中斷
struct Feed {
    std::vector<uint8_t> data;
    size_t pos = 0, calls = 0;
    bool fail = false;  // true：讀到一半就斷線
};

static int FeedPull(void* ctx, uint8_t* dst, size_t len) {
    auto* f = static_cast<Feed*>(ctx);
    if (++f->calls % 3 == 0) return 0;  // 模擬 server 合成空檔
    const size_t limit = f->fail ? f->data.size() / 2 : f->data.size();
    if (f->pos >= limit) return f->fail ? kPullError : kPullEnd;
    const size_t n = std::min<size_t>({len, 700, limit - f->pos});
    memcpy(dst, f->data.data() + f->pos, n);
    f->pos += n;
    return int(n);
}

static void TestStream(const char* path) {
    FILE* file = fopen(path, "rb");
    assert(file);
    Feed feed;
    uint8_t chunk[4096];
    for (size_t n; (n = fread(chunk, 1, sizeof(chunk), file)) > 0;) feed.data.insert(feed.data.end(), chunk, chunk + n);
    fclose(file);
    for (const bool fail : {false, true}) {
        feed.pos = feed.calls = 0;
        feed.fail = fail;
        auto s = MakeMp3Stream(FeedPull, &feed);
        std::vector<int16_t> pcm;
        uint64_t samples = 0, last_end = 0;
        int r;
        while ((r = s->Next(pcm)) == 1 || r == Mp3Stream::kWait) {
            if (r == Mp3Stream::kWait) continue;  // 手上沒有完整幀又逾時
            assert(s->FrameEnd() > last_end && s->FrameEnd() <= feed.pos);  // 只算已解碼、不超過已下載
            last_end = s->FrameEnd();
            samples += pcm.size();
        }
        assert(s->SampleRate() == 24000 && s->Channels() == 1);
        if (fail) {
            assert(r == -1 && last_end <= feed.data.size() / 2 && last_end + 200 >= feed.data.size() / 2);
        } else {
            // 24k CBR 48 kbps 每幀 144 位元組：除最後殘幀外全部解完
            assert(r == 0 && last_end + 144 >= feed.data.size() && samples >= 24000 * 5);
            printf("stream ok: %llu bytes played of %zu, %llu ms\n", (unsigned long long)last_end, feed.data.size(),
                   (unsigned long long)s->PositionMs());
        }
    }
}

static void TestDemux(const char* path, bool expect_chapters) {
    FILE* f = fopen(path, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    const uint64_t size = uint64_t(ftell(f));
    M4aDemux d;
    const bool ok = d.Open(FileRead, f, size);
    if (!ok) printf("%s: %s\n", path, d.Error());
    assert(ok);
    assert(d.SampleRate() == 44100 && d.Channels() == 2 && d.ObjectType() == 2);
    assert(d.DurationMs() > 5900 && d.DurationMs() < 6200);  // 6 秒測試檔
    std::vector<uint8_t> frame;
    std::vector<std::vector<uint8_t>> all;
    std::vector<uint64_t> starts;
    for (uint64_t ms = d.PositionMs(); d.Next(frame) > 0; ms = d.PositionMs()) {
        all.push_back(frame);
        starts.push_back(ms);
    }
    assert(all.size() > 250 && all.size() < 270);  // 6 s × 44100 / 1024 ≈ 259
    // 跳轉後讀到的幀要與循序讀的同一幀一致
    const uint64_t at = d.SeekMs(3000);
    assert(at <= 3000 && at > 2950);
    size_t index = 0;
    while (index < starts.size() && starts[index] != at) ++index;
    assert(index < starts.size());
    assert(d.Next(frame) > 0 && frame == all[index]);
    assert(d.PositionMs() > at);
    d.SeekMs(999999);
    assert(d.Next(frame) == 0);
    if (expect_chapters) {
        assert(d.Chapters().size() == 2);
        assert(d.Chapters()[0].start_ms == 0 && d.Chapters()[1].start_ms == 3000);
        assert(d.Chapters()[1].title == "第二章");
    }
    printf("%s: frames=%zu chapters=%zu ok\n", path, all.size(), d.Chapters().size());
    fclose(f);
}

// MP3／WAV：6 秒測試檔，檢查規格、長度估算、循序解碼量與跳轉後位置／剩餘量
static void TestPcm(const char* path, bool wav, uint32_t rate, uint8_t ch) {
    FILE* f = fopen(path, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    const uint64_t size = uint64_t(ftell(f));
    auto src = wav ? MakeWavSource() : MakeMp3Source();
    const bool ok = src->Open(FileRead, f, size);
    if (!ok) printf("%s: %s\n", path, src->Error());
    assert(ok && src->SampleRate() == rate && src->Channels() == ch);
    const uint64_t dur = src->DurationMs();
    assert(dur > 5800 && dur < 6200);  // 估算誤差 ±3%
    std::vector<int16_t> pcm;
    uint64_t frames = 0;
    while (src->Next(pcm) > 0) frames += pcm.size() / ch;
    assert(frames > rate * 5.8 && frames < rate * 6.2);
    assert(src->PositionMs() > 5800 && src->PositionMs() < 6200);
    const uint64_t at = src->SeekMs(3000);
    assert(at > 2900 && at < 3100 && src->PositionMs() == at);
    uint64_t rest = 0;
    while (src->Next(pcm) > 0) rest += pcm.size() / ch;
    assert(rest > rate * 2.7 && rest < rate * 3.3);  // 約剩 3 秒
    assert(src->SeekMs(0) == 0);
    assert(src->Next(pcm) > 0);
    fclose(f);
    printf("%s: ok dur=%llu frames=%llu rest=%llu\n", path, (unsigned long long)dur, (unsigned long long)frames,
           (unsigned long long)rest);
}

int main(int argc, char** argv) {
    // 混合格式自然排序：不分副檔名，依檔名數字段
    {
        std::vector<BookEntry> mix = {{"b", "", true, {"10.mp3", "2.m4a", "1.WAV", "a.txt"}}};
        assert(IsAudioFile("x.MP3") && IsAudioFile("x.wav") && !IsAudioFile("x.jpg") && !IsAudioFile(".a.mp3"));
        ApplyLimits(mix);
        assert(mix[0].tracks[0] == "1.WAV" && mix[0].tracks[1] == "2.m4a" && mix[0].tracks[2] == "10.mp3");
    }

    // 關螢幕模式：沒播放時電源鍵不進入（交回原本待機）、播放中切換、播放停止自動退出
    assert(!NextScreenOff(false, false, true) && NextScreenOff(false, true, true));
    assert(!NextScreenOff(true, true, true) && !NextScreenOff(true, false, true));
    assert(NextScreenOff(true, true, false) && !NextScreenOff(true, false, false) && !NextScreenOff(false, true, false));

    // 封面配對：資料夾書認 cover.jpg／png（不分大小寫、jpg 優先），單檔書認同檔名 stem
    {
        assert(FindCoverName("", true, {"01.mp3", "Cover.PNG"}) == "Cover.PNG");
        assert(FindCoverName("", true, {"cover.png", "cover.jpg"}) == "cover.jpg");
        assert(FindCoverName("", true, {"01.mp3", "front.jpg"}).empty());
        assert(FindCoverName("我的書", false, {"我的書.m4b", "我的書.PNG", "別本.jpg"}) == "我的書.PNG");
        assert(FindCoverName("我的書", false, {"cover.jpg", "我的書2.jpg"}).empty());
        assert(FindCoverName("a", false, {".a.jpg"}).empty());
    }
    // 封面快取檔：來源大小／mtime 任一不同就失效，長度或魔數不對也失效
    {
        const uint8_t px[6] = {1, 2, 3, 4, 5, 6};
        const CoverKey key{12345, 1700000000};
        auto blob = EncodeCover(3, 2, key, px);
        uint16_t w = 0, h = 0;
        const uint8_t* out = nullptr;
        assert(ParseCover(blob.data(), blob.size(), key, w, h, out) && w == 3 && h == 2 && out[5] == 6);
        assert(!ParseCover(blob.data(), blob.size(), CoverKey{12346, 1700000000}, w, h, out));
        assert(!ParseCover(blob.data(), blob.size(), CoverKey{12345, 1700000001}, w, h, out));
        assert(!ParseCover(blob.data(), blob.size() - 1, key, w, h, out));
        blob[0] = 'X';
        assert(!ParseCover(blob.data(), blob.size(), key, w, h, out));
    }
    assert(NaturalLess("第2章", "第10章") && !NaturalLess("第10章", "第2章"));
    assert(NaturalLess("a02", "a3") && NaturalLess("A1", "b1"));

    std::vector<BookEntry> books;
    for (int i = 70; i > 0; --i) books.push_back({"書" + std::to_string(i), "", true, {"1.m4b"}});
    books.push_back({"大書", "", true, std::vector<std::string>(300, "x.m4a")});
    books.push_back({"空", "", true, {}});
    ApplyLimits(books);
    assert(books.size() == 64 && books[0].title == "大書" && books[0].tracks.size() == 256);
    assert(books[1].title == "書1" && books[2].title == "書2");
    std::vector<BookEntry> many;
    for (int i = 0; i < 3; ++i) many.push_back({"b" + std::to_string(i), "", true, std::vector<std::string>(200, "x")});
    ApplyLimits(many);
    assert(many.size() == 2);  // 600 > 512：第三本略過

    Progress p{"第03章.m4a", 2, 123456};
    Progress q;
    assert(ParseProgress(FormatProgress(p), q) && q.file == p.file && q.track == 2 && q.ms == 123456);
    assert(!ParseProgress("track=1\nms=2\n", q) && !ParseProgress("v=1\ntrack=x\nms=2\n", q));
    std::vector<std::string> tracks = {"第01章.m4a", "第02章.m4a", "第03章.m4a"};
    q = {"第03章.m4a", 0, 50};
    ResolveProgress(tracks, q);
    assert(q.track == 2 && q.ms == 50);
    q = {"不見了.m4a", 1, 50};
    ResolveProgress(tracks, q);
    assert(q.track == 1 && q.ms == 0 && q.file == "第02章.m4a");

    // P3 串流位置：存讀往返、換行清掉；make audiobook 檔名章號；書名比對；比例換算毫秒；離線估算
    {
        StreamMark m{"全金屬風暴", "第三章 出發", "他推開門\n走了出去", 3, 4321, true};
        StreamMark n;
        assert(ParseStreamMark(FormatStreamMark(m), n) && n.title == m.title && n.chapter == m.chapter);
        assert(n.sentence == "他推開門 走了出去" && n.number == 3 && n.ratio == 4321 && n.pending);
        assert(!ParseStreamMark("title=x\n", n) && !ParseStreamMark("v=1\nnumber=2\n", n));
        assert(ParseStreamMark("v=1\ntitle=x\nratio=99999\n", n) && n.ratio == kRatioOne && !n.pending);

        assert(ChapterNumberOfFile("第012章 出發.m4a") == 12 && ChapterNumberOfFile("第7章.mp3") == 7);
        assert(ChapterNumberOfFile("第一章.m4a") == 0 && ChapterNumberOfFile("01.mp3") == 0 && ChapterNumberOfFile("第章.m4a") == 0);
        const std::vector<std::string> ch = {"第001章 序.m4a", "第002章 甲.m4a", "第010章 乙.m4a"};
        assert(FindChapterTrack(ch, 10) == 2 && FindChapterTrack(ch, 1) == 0 && FindChapterTrack(ch, 3) == -1);
        assert(FindChapterTrack(ch, 0) == -1);

        assert(SameBookTitle("《全金屬風暴》", "全金屬風暴") && SameBookTitle("Full Metal", "fullmetal"));
        assert(!SameBookTitle("全金屬風暴", "全金屬狂潮") && !SameBookTitle("", ""));
        // SD 名被截短：前綴至少 4 字才算
        assert(SameBookTitle("一二三四五六七八九十", "一二三四五") && !SameBookTitle("一二三四五", "一二三"));

        assert(RatioToMs(5000, 600000, 2000) == 298000 && RatioToMs(0, 600000, 2000) == 0);
        assert(RatioToMs(kRatioOne * 2, 1000, 0) == 1000);
        // 6000 B/s × 60 秒 × 4.5 字/秒 = 270 字；全章 2700 字 → +1000（萬分比）
        assert(EstimateRatio(2000, 2700, 6000 * 60) == 3000);
        assert(EstimateRatio(2000, 0, 6000 * 60) == 2000 && EstimateRatio(9000, 100, 6000 * 600) == kRatioOne);
    }
    q = {"", 9, 50};
    ResolveProgress(tracks, q);
    assert(q.track == 0 && q.ms == 0);

    Resampler r;
    r.Configure(44100, 2, 16000);
    std::vector<int16_t> in(44100 * 2, 1000), out;
    r.Push(in.data(), 44100, out);
    assert(out.size() >= 15999 && out.size() <= 16001 && out[100] == 1000);
    r.Configure(8000, 1, 16000);
    out.clear();
    r.Push(in.data(), 8000, out);
    assert(out.size() == 16000);

    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string path = argv[i];
        const std::string ext = path.substr(path.size() - 4);
        if (argv[i + 1][0] == 's') {
            TestStream(argv[i]);
        } else if (ext == ".mp3" || ext == ".wav") {  // 旗標格式：「取樣率:聲道」
            TestPcm(argv[i], ext == ".wav", uint32_t(atoi(argv[i + 1])), uint8_t(atoi(strchr(argv[i + 1], ':') + 1)));
        } else {
            TestDemux(argv[i], argv[i + 1][0] == '1');
        }
    }
    printf("all ok\n");
    return 0;
}
