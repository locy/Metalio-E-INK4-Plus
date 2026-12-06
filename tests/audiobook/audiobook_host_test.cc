// 主機端最小測試：自然排序、書庫上限、進度 sidecar、降取樣、M4A 拆檔與章節。
// 執行：tests/audiobook/run.sh（需要 g++ 與 ffmpeg）
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>
#include "business/audiobook/audiobook_core.h"
#include "business/audiobook/m4a_demux.h"

using namespace audiobook;

static bool FileRead(void* ctx, uint64_t pos, void* dst, size_t len) {
    auto* f = static_cast<FILE*>(ctx);
    return fseek(f, long(pos), SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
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

int main(int argc, char** argv) {
    // 關螢幕模式：沒播放時電源鍵不進入（交回原本待機）、播放中切換、播放停止自動退出
    assert(!NextScreenOff(false, false, true) && NextScreenOff(false, true, true));
    assert(!NextScreenOff(true, true, true) && !NextScreenOff(true, false, true));
    assert(NextScreenOff(true, true, false) && !NextScreenOff(true, false, false) && !NextScreenOff(false, true, false));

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

    for (int i = 1; i + 1 < argc; i += 2) TestDemux(argv[i], argv[i + 1][0] == '1');
    printf("all ok\n");
    return 0;
}
