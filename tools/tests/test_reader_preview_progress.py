"""抽出 BookSession::CurrentTocIndex / ReadingProgressX10 原始碼，配 stub 原生編譯驗證：
結構掃描未完成（語音朗讀每次新開 session）時，epub 仍要有章名索引與非 0 進度。

Linux: python3 tools/tests/test_reader_preview_progress.py（需 g++）
"""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "main/business/reader/book_session.cc"


def function(source: str, signature: str) -> str:
    start = source.index(signature)
    depth = 0
    for i in range(source.index("{", start), len(source)):
        depth += {"{": 1, "}": -1}.get(source[i], 0)
        if depth == 0:
            return source[start:i + 1]
    raise ValueError(signature)


STUB = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>
struct TocEntry { std::string title; };
struct Pos { uint32_t chapter = 0, block = 0, offset = 0; };
struct Anchor { uint32_t source_chapter = 0; };
struct Item { uint64_t source_progress = 0; };
struct Page { std::vector<Item> items; };
struct Epub { std::vector<int> toc; const std::vector<int>& Toc() const { return toc; } };
struct Info { uint64_t file_size = 0; };
struct ReadingChapter { int toc_index = -1; };
struct BookSession {
    bool structure_pending_ = true, txt_mode_ = false, live_preview_active_ = true, live_preview_has_next_ = true, open_ = true;
    int preview_toc_index_ = -1, chapter_index_ = 0, chapter_count_ = 1, page_index_ = 0;
    int restored_progress_x10_ = 0, restored_chapter_index_ = -1, source_chapter_count_ = 0;
    uint32_t live_preview_byte_off_ = 0;
    Info info_;
    std::unique_ptr<Epub> epub_;
    std::vector<Pos> epub_toc_positions_;
    std::vector<TocEntry> toc_;
    Anchor source_preview_anchor_;
    std::shared_ptr<std::vector<uint64_t>> source_sizes_;
    std::shared_ptr<std::vector<ReadingChapter>> reading_chapters_;
    const std::vector<TocEntry>& TocEntries() const { return toc_; }
    int PageCount() const { return 1; }
    const Page* CurrentPageData() const { return nullptr; }
    int CurrentTocIndex() const;
    int ReadingProgressX10() const;
};
"""

MAIN = r"""
int main() {
    BookSession s;  // epub：10 個 spine、目錄指到 spine 1/4/7，.pos 舊百分比 0，還原在 spine 5
    s.epub_ = std::make_unique<Epub>();
    s.epub_->toc = {1, 4, 7};
    s.epub_toc_positions_ = {{1, UINT32_MAX, 0}, {4, UINT32_MAX, 0}, {7, UINT32_MAX, 0}};
    s.toc_ = {{"一"}, {"二"}, {"三"}};
    s.source_chapter_count_ = s.chapter_count_ = 10;
    s.chapter_index_ = 5; s.source_preview_anchor_.source_chapter = 5; s.restored_chapter_index_ = 5;
    assert(s.CurrentTocIndex() == 1);         // 原本回 -1 → chapter 空字串
    assert(s.ReadingProgressX10() == 500);    // 原本回 .pos 舊值 0
    s.restored_progress_x10_ = 537;           // 同章且舊值有效 → 沿用精準舊值
    assert(s.ReadingProgressX10() == 537);
    s.chapter_index_ = 8; s.source_preview_anchor_.source_chapter = 8;  // 語音翻到別章
    assert(s.CurrentTocIndex() == 2);
    assert(s.ReadingProgressX10() == 800);
    s.chapter_index_ = 0; s.source_preview_anchor_.source_chapter = 0;  // 封面不在目錄
    assert(s.CurrentTocIndex() == -1);
    s.preview_toc_index_ = 0;                 // 目錄跳轉的結果優先
    assert(s.CurrentTocIndex() == 0);
    s.live_preview_has_next_ = false;
    assert(s.ReadingProgressX10() == 1000);
    std::puts("ok");
}
"""


def main() -> int:
    source = SRC.read_text(encoding="utf-8")
    code = STUB + function(source, "int BookSession::CurrentTocIndex() const {") + "\n" \
        + function(source, "int BookSession::ReadingProgressX10() const {") + "\n" + MAIN
    with tempfile.TemporaryDirectory() as tmp:
        cc, exe = Path(tmp) / "t.cc", Path(tmp) / "t"
        cc.write_text(code, encoding="utf-8")
        subprocess.run(["g++", "-std=gnu++17", "-O0", str(cc), "-o", str(exe)], check=True)
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    sys.exit(main())
