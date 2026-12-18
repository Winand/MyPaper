#include "renderer/DocumentLayout.h"

#include <cassert>
#include <utility>

using namespace document_layout;

static std::vector<text_layout::Line> wrap(void *, const std::string &text, int width, int)
{
    std::vector<text_layout::Line> lines;
    const size_t stride = width == 240 ? 120 : 60;
    for (size_t start = 0; start < text.size(); start += stride) {
        text_layout::Line line{};
        line.byte_start = start;
        line.text = text.substr(start, stride);
        line.byte_end = start + line.text.size();
        line.paragraph_last = line.byte_end == text.size();
        lines.push_back(std::move(line));
    }
    return lines;
}

static size_t original(size_t offset)
{
    return offset < 240 ? offset : offset < 600 ? offset + 3 : offset - 3;
}

int main()
{
    Options opt;
    opt.vertical = true;
    opt.content_width = 100;
    opt.content_height = 240;
    opt.line_height = 10;
    opt.layout_paragraph = wrap;
    opt.resolve_image = [](void *, const std::string &, ImageInfo *image) {
        *image = {600, 800};
        return true;
    };

    Block paragraph;
    paragraph.blank_after = 0;
    for (int i = 0; i < 400; ++i) paragraph.text += "書";
    for (size_t i = 0; i <= paragraph.text.size(); i += 3)
        paragraph.append_source_offset(i, i);
    assert(paragraph.source_points.empty());
    for (size_t i = 0; i <= paragraph.text.size(); i += 3)
        paragraph.append_source_offset(i, original(i));
    assert(paragraph.source_points.size() == 3);
    paragraph.footnotes.push_back({123, 126, "#note", "注"});
    std::vector<Block> chapter(625, paragraph);
    for (size_t i = 0; i < chapter.size(); ++i) chapter[i].content_position = i * 1201;
    const auto pages = paginate_owned(std::move(chapter), opt);
    assert(pages.size() == 625);
    for (size_t i = 0; i < pages.size(); ++i) {
        assert(pages[i].size() == 10);
        for (size_t j = 0; j < 10; ++j) {
            const auto &item = pages[i][j];
            assert(item.vertical && item.text.size() == 120);
            assert(item.content_position == i * 1201 + original(j * 120));
            assert(item.footnotes.size() == (j == 1 ? 1 : 0));
            if (j == 1) assert(item.footnotes.front().byte_start == 3);
        }
    }

    Block picture;
    picture.type = BlockType::Image;
    picture.resource = "picture";
    picture.image_width = 90;
    picture.image_height = 120;
    Block title;
    title.text = "章";
    title.heading = title.page_break_before = true;
    const std::vector<Block> mixed{title, picture, title};
    const auto result = paginate(mixed, opt);
    assert(result.size() == 3 && result[1].size() == 1);
    const auto &image = result[1][0];
    assert(image.type == PageItemType::Image && image.vertical);
    assert(image.source_width == 600 && image.source_height == 800);
    assert(image.declared_width == 90 && image.declared_height == 120);
    assert(image.width <= 100 && image.height <= 240);
    assert(mixed[1].image_width == 90 && mixed[0].page_break_before);
    return 0;
}
