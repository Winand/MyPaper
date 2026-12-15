#include "renderer/TextLayout.h"
#include <cassert>
#include <fstream>
#include <iostream>

static int measure(void *, uint32_t) { return 1; }

int main(int argc, char **argv)
{
    text_layout::Options opts;
    opts.max_width = 7;
    for (std::string word : {"литература", "путешествие", "представление", "information"}) {
        const auto lines = text_layout::break_utf8(word, opts, measure, nullptr);
        assert(lines.front().text.back() == '-');
        std::string restored;
        for (auto &line : lines) {
            restored += line.text.substr(0, line.text.size() - (line.text.back() == '-'));
            assert(restored.size() == line.byte_end);
        }
        assert(restored == word);
    }
    // Choose a width that fits the first legal prefix plus the printed dash.
    struct Sample { const char *language, *word, *prefix; int width; };
    const Sample samples[] = {
        {"de-DE", "Überraschungen", "Über-", 5},
        {"FRA", "développement", "dé-", 3},
        {"pt_BR", "informação", "in-", 3},
        {"pl", "doświadczenie", "do-", 3},
        {"fi", "järjestelmä", "jär-", 4},
        {"es", "educación", "edu-", 4},
        {"it", "informazione", "in-", 3},
        {"sv", "försäkring", "för-", 4},
        {"uk-UA", "український", "укра-", 5},
        {"en", "information", "infor-", 6},
        {"rus", "литература", "ли-", 3},
    };
    for (const auto &sample : samples) {
        opts.language = sample.language;
        opts.max_width = sample.width;
        opts.optimize_western_lines = false;
        const auto lines = text_layout::break_utf8(sample.word, opts, measure, nullptr);
        assert(lines.front().text == sample.prefix);
        assert(lines.front().byte_end == lines.front().text.size() - 1);
        assert(lines[1].byte_start == lines.front().byte_end);
    }
    opts.language = {};
    opts.optimize_western_lines = true;
    opts.max_width = 6;
    assert(text_layout::break_utf8("кни\u00adгами", opts, measure, nullptr).front().text == "кни-");
    opts.hyphenate_words = false;
    assert(text_layout::break_utf8("литература", opts, measure, nullptr).front().text.back() != '-');
    if (argc < 2) return 0;

    opts.hyphenate_words = true;
    opts.max_width = 32;
    std::ifstream input(argv[1]);
    std::string paragraph;
    size_t count = 0, breaks = 0;
    while (std::getline(input, paragraph)) {
        ++count;
        for (const auto &line : text_layout::break_utf8(paragraph, opts, measure, nullptr)) {
            const auto source = paragraph.substr(line.byte_start, line.byte_end - line.byte_start);
            if (line.text != source) {
                assert(line.text == source + "-");
                ++breaks;
            }
        }
    }
    std::cout << count << " paragraphs, " << breaks << " inserted hyphens\n";
    assert(breaks > 0);
}
