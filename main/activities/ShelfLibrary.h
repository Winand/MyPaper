#pragma once

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace shelf {
using Paths = std::set<std::string>;

std::string search_key(std::string input);
bool matches(const std::string &key,const std::string &title,const std::string &alias,const std::string &path);

// The empty group is the shelf root. Group names are unique and never paths.
struct Entry {
    std::string group, alias;
};
// Keep the persisted group list and recent books index independent of display order.
struct Folder {
    size_t index;
    int count=0;
    size_t first=std::string::npos;
};
template<class Book>
void order_books(std::vector<Book> &books,bool by_name) {
    if(!by_name) return; // Already in descending order of last open.
    std::sort(books.begin(),books.end(),[](const Book &a,const Book &b) {
        return a.title==b.title ? a.path<b.path : a.title<b.title;
    });
}
void order_folders(std::vector<Folder> &folders,const std::vector<std::string> &names,bool by_name);
struct Library {
    std::vector<std::string> groups;
    std::map<std::string,Entry> entries;
    bool has(const std::string &name) const;
    bool create(const std::string &name);
    bool rename_group(const std::string &from,const std::string &to);
    bool remove_group(const std::string &name);
    bool move(const Paths &paths,const std::string &group);
    void rename_path(const std::string &from,const std::string &to);
    bool load(const std::string &file);
    bool save(const std::string &file) const;
};
}
