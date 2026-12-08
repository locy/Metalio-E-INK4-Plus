// 主機端測試：續聽錨點編解碼往返、壞字串拒收、章號解析。
// 執行：tests/reader_listen/run.sh
#include <cassert>
#include <cstdio>
#include "business/reader/listen_anchor.h"

static void RoundTrip(const ListenAnchor& a) {
    ListenAnchor b;
    const std::string s = EncodeListenAnchor(a);
    assert(DecodeListenAnchor(s, b));
    assert(b.txt == a.txt && b.offset == a.offset && b.para == a.para);
    if (!a.txt) {
        assert(b.chapter == a.chapter && b.block == a.block);
    }
}

int main() {
    RoundTrip({false, 3, 12, 40, false});
    RoundTrip({false, 0, 0, 0, true});
    RoundTrip({true, 0, 0, 4294967295u, true});
    ListenAnchor a;
    assert(EncodeListenAnchor({false, 3, 12, 40, false}) == "s3/12/40/0");
    assert(EncodeListenAnchor({true, 0, 0, 1024, true}) == "t1024/1");
    for (const char* bad : {"", "s3/12/40", "s3/12/40/2", "x1/1", "t/1", "s3/12/40/1/9", "t4294967296/1", "s-1/0/0/1"}) {
        assert(!DecodeListenAnchor(bad, a));
    }
    assert(ListenChapterNumber("第十二章 風雲") == 12);
    assert(ListenChapterNumber("第一百零五章") == 105);
    assert(ListenChapterNumber("第二百五十四章") == 254);
    assert(ListenChapterNumber("第 567 章 標題") == 567);
    assert(ListenChapterNumber("第十回") == 10);
    assert(ListenChapterNumber("第兩千零一節") == 2001);
    assert(ListenChapterNumber("內容簡介") == -1);
    assert(ListenChapterNumber("第一卷") == -1);
    assert(ListenChapterNumber("第章") == -1);
    std::puts("reader listen host test OK");
    return 0;
}
