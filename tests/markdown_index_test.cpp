#include "parser/markdown_parser.h"
#include <cassert>
#include <cstdio>
#include <algorithm>

int main()
{
    const char *path = "markdown_index_fixture.tmp";
    FILE *file = std::fopen(path, "wb");
    assert(file);
    std::fputs("\xef\xbb\xbf# Book\r\n~~~txt\n", file);
    for (int i = 0; i < 8000; ++i) std::fputs("# code\n", file);
    std::fputs("~~~\n## Next\n", file);
    for (int i = 0; i < 100000; ++i) std::fputs("字", file);
    std::fputs("\n### Last\n", file);
    for (int i = 0; i < 105000; ++i) std::fputc('\n', file);
    assert(!std::fclose(file));
    MarkdownSections sections;
    assert(markdown_index(path, sections));
    size_t headings = 0, markers = 0, bytes = 0;
    for (const auto &section : sections) {
        if (!section.title.empty()) {
            assert(section.depth == int(headings));
            ++headings;
        }
        std::string source;
        assert(markdown_read(path, section, &source));
        assert(section.bytes <= 96 * 1024);
        std::vector<EpubContentBlock> blocks;
        assert(markdown_parse_blocks(source, path, &blocks));
        for (const auto &block : blocks) {
            markers += std::count(block.text.begin(), block.text.end(), '#');
            if (block.text.find("字") != std::string::npos) bytes += block.text.size();
        }
    }
    assert(headings == 3 && markers == 8000 && bytes == 300000);
    std::remove(path);
}
