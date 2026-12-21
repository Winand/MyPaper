#include "activities/ShelfLibrary.h"
#include "ui/BookshelfLayout.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <chrono>

int main() {
    using namespace shelf;
    namespace fs=std::filesystem;
    auto dir=fs::temp_directory_path()/("s31-shelf-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(fs::create_directory(dir));
    const auto file=(dir/"index").string();
    assert(search_key("  AБВ ЁЯ \t")=="aбв ёя");
    assert(search_key("  ").empty());
    assert(matches("万历","万历十五年","","/sdcard/a.epub"));
    assert(matches("полка","title","Моя Полка","/sdcard/a.epub"));
    assert(matches("book","title","alias","/sdcard/MyBook.epub"));
    assert(!matches("book","title","alias","/sdcard/book/file.epub"));
    struct Book { std::string title,path; };
    std::vector<Book> books={{"Z","/z"},{"A","/b"},{"A","/a"}};
    order_books(books,false);
    assert(books.front().path=="/z");
    order_books(books,true);
    assert(books[0].path=="/a" && books[1].path=="/b" && books[2].path=="/z");
    const std::vector<std::string> names={"C","A","D","B"};
    std::vector<Folder> folders={{0,4,1},{1},{2,2,0},{3}};
    order_folders(folders,names,false);
    assert(names[folders[0].index]=="D" && folders[0].count==2);
    assert(folders[1].index==0 && folders[2].index==1 && folders[3].index==3);
    order_folders(folders,names,true);
    assert(folders[0].index==1 && folders[1].index==3 && folders[2].count==4);
    order_folders(folders,names,false);
    assert(folders[0].index==2 && folders[0].count==2);
    Library library;
    assert(library.load(file));
    assert(!library.create(""));
    assert(library.create("文学") && !library.create("文学"));
    assert(library.create("История"));
    for(int i=0;i<13;++i) assert(library.create(std::to_string(i)));
    assert(library.groups.front()=="12");
    Paths selected={"/sdcard/a/book.epub","/sdcard/b/book.epub"};
    assert(!library.move(selected,"missing"));
    assert(library.move({*selected.begin()},"文学"));
    assert(library.move({*selected.rbegin()},"История"));
    library.entries[*selected.begin()].alias="长书名 · История";
    assert(library.save(file));
    Library restored;
    assert(restored.load(file) && restored.groups==library.groups);
    assert(restored.entries.at(*selected.rbegin()).group=="История");
    assert(restored.create("new") && restored.move(selected,"new"));
    assert(restored.save(file));
    assert(library.load(file));
    for(const auto &path:selected) assert(library.entries.at(path).group=="new");
    {
        Library groups=library;
        assert(!groups.rename_group("new","文学"));
        assert(!groups.rename_group("new",""));
        assert(groups.rename_group("new","renamed"));
        assert(groups.groups.front()=="renamed" && !groups.has("new"));
        for(const auto &path:selected) assert(groups.entries.at(path).group=="renamed");
        assert(groups.entries.at(*selected.begin()).alias=="长书名 · История");
        assert(groups.move(selected,"文学") && groups.has("renamed"));
        assert(groups.rename_group("renamed","empty") && groups.remove_group("empty"));
        assert(groups.entries.size()==2);
        groups.entries["other"]={"История","alias"};
        assert(groups.remove_group("文学"));
        assert(!groups.remove_group("") && !groups.remove_group("文学"));
        assert(groups.entries.size()==1 && groups.entries.at("other").alias=="alias");
        assert(groups.save(file) && groups.load(file));
        assert(!groups.has("文学") && groups.has("История") && groups.entries.size()==1);
    }
    assert(library.move(selected,""));
    assert(library.entries.size()==1);
    library.rename_path(*selected.begin(),"/sdcard/renamed.epub");
    assert(library.entries.at("/sdcard/renamed.epub").alias=="长书名 · История");
    assert(library.save(file));
    fs::rename(file,file+".bak");
    assert(restored.load(file) && restored.entries.size()==1);
    restored.entries["x"].alias="bad\nname";
    assert(!restored.save(file));
    assert(restored.load(file) && restored.entries.size()==1);
    std::ofstream(file)<<"Shelf1\nG\npartial\n";
    assert(!restored.load(file));
    fs::remove(file);
    fs::remove(dir);
}
