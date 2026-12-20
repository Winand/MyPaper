#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace opds {
enum class Images { Unknown, With, Without };
struct Search {
    std::string pattern, description;
    bool available() const { return !pattern.empty() || !description.empty(); }
    std::string expand(std::string_view query) const;
};
struct Edition {
    std::string url, ext, format;
    Images images=Images::Unknown;
    uint64_t bytes=0;
};
struct Entry {
    std::string title, author, url, ext;
    bool book = false;
    std::string id, cover, summary, language, published;
    std::vector<Edition> editions;
};
struct Catalog {
    std::string title, next, prev, first, last;
    Search search;
    std::vector<Entry> entries;
    size_t memory() const;
};
std::string origin(const std::string &url);
std::string resolve(const std::string &base, std::string href);
bool parse(std::string_view xml, const std::string &url, Catalog &out);
bool parse_description(std::string_view xml,const std::string &url,Search &search);
std::string filename(const Entry &entry);
}
