#include "ShelfLibrary.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

namespace shelf {
// The embedded C locale only folds ASCII. Fold Russian UTF-8 letters in place too.
std::string search_key(std::string input) {
    const auto first=input.find_first_not_of(" \t\r\n");
    if(first==input.npos) return {};
    input.erase(input.find_last_not_of(" \t\r\n")+1);
    input.erase(0,first);
    for(size_t i=0;i<input.size();++i) {
        unsigned char ch=input[i];
        if(ch>='A' && ch<='Z') input[i]+=32;
        else if(ch==0xd0 && i+1<input.size()) {
            const unsigned char tail=input[i+1];
            if(tail==0x81) { input[i]=char(0xd1); input[i+1]=char(0x91); } // Ё
            else if(tail>=0x90 && tail<=0x9f) input[i+1]=char(tail+32);
            else if(tail>=0xa0 && tail<=0xaf) { input[i]=char(0xd1); input[i+1]=char(tail-32); }
        }
    }
    return input;
}
bool matches(const std::string &key,const std::string &title,const std::string &alias,const std::string &path) {
    if(key.empty()) return true;
    if(search_key(title).find(key)!=std::string::npos ||
       (!alias.empty() && search_key(alias).find(key)!=std::string::npos)) return true;
    const auto slash=path.rfind('/');
    return search_key(path.substr(slash==path.npos?0:slash+1)).find(key)!=std::string::npos;
}

void order_folders(std::vector<Folder> &folders,const std::vector<std::string> &names,bool by_name) {
    std::sort(folders.begin(),folders.end(),[&](const Folder &a,const Folder &b) {
        if(by_name) return names[a.index]<names[b.index];
        return a.first==b.first ? a.index<b.index : a.first<b.first;
    });
}

bool Library::has(const std::string &name) const {
    return name.empty() || std::find(groups.begin(),groups.end(),name)!=groups.end();
}
bool Library::create(const std::string &name) {
    if(has(name)) return false;
    groups.insert(groups.begin(),name);
    return true;
}
bool Library::rename_group(const std::string &from,const std::string &to) {
    auto pos=std::find(groups.begin(),groups.end(),from);
    if(pos==groups.end() || (from!=to && has(to))) return false;
    if(from==to) return true;
    for(auto &[path,entry]:entries) if(entry.group==from) entry.group=to;
    *pos=to;
    return true;
}
bool Library::remove_group(const std::string &name) {
    auto pos=std::find(groups.begin(),groups.end(),name);
    if(pos==groups.end()) return false;
    // Drop orphaned metadata too, but never use stale entries for file deletion.
    for(auto it=entries.begin();it!=entries.end();) {
        if(it->second.group==name) it=entries.erase(it);
        else ++it;
    }
    groups.erase(pos);
    return true;
}
bool Library::move(const Paths &paths,const std::string &group) {
    if(!has(group)) return false;
    for(const auto &path:paths) {
        auto &entry=entries[path];
        entry.group=group;
        if(group.empty() && entry.alias.empty()) entries.erase(path);
    }
    return true;
}
void Library::rename_path(const std::string &from,const std::string &to) {
    if(from==to) return;
    const auto it=entries.find(from);
    if(it!=entries.end()) {
        entries[to]=std::move(it->second);
        entries.erase(it);
    }
}

static bool line(FILE *f,std::string &s) {
    s.clear();
    char buf[128];
    while(std::fgets(buf,sizeof(buf),f)) {
        s+=buf;
        if(s.size()>4097) return false;
        if(!s.empty() && s.back()=='\n') { s.pop_back(); return true; }
    }
    return false;
}

bool Library::load(const std::string &file) {
    FILE *f=std::fopen(file.c_str(),"rb");
    if(!f && errno==ENOENT) {
        if(std::rename((file+".bak").c_str(),file.c_str())==0) f=std::fopen(file.c_str(),"rb");
        else if(errno==ENOENT) { groups.clear(); entries.clear(); return true; }
    }
    if(!f) return false;
    Library next;
    std::string tag,key;
    bool ok=line(f,tag) && tag=="Shelf1";
    while(ok && line(f,tag) && tag!="End") {
        if(!line(f,key) || key.empty()) { ok=false; break; }
        if(tag=="G" && !next.has(key)) next.groups.push_back(key);
        else if(tag=="B" && !next.entries.count(key)) {
            Entry e;
            ok=line(f,e.group) && next.has(e.group) && line(f,e.alias);
            if(ok) next.entries.emplace(key,std::move(e));
        } else ok=false;
    }
    ok=ok && tag=="End" && std::fgetc(f)==EOF && !std::ferror(f);
    std::fclose(f);
    if(ok) *this=std::move(next);
    return ok;
}

bool Library::save(const std::string &file) const {
    const auto tmp=file+".tmp", bak=file+".bak";
    FILE *f=std::fopen(tmp.c_str(),"wb");
    if(!f) return false;
    auto put=[&](const std::string &s) {
        return s.size()<=4096 && s.find_first_of("\r\n\0",0,3)==s.npos &&
               std::fprintf(f,"%s\n",s.c_str())>=0;
    };
    bool ok=put("Shelf1");
    for(const auto &name:groups) ok=ok && put("G") && put(name);
    for(const auto &[path,e]:entries)
        ok=ok && put("B") && put(path) && put(e.group) && put(e.alias);
    ok=ok && put("End") && !std::ferror(f);
    if(std::fclose(f)!=0) ok=false;
    // FAT cannot rename over an existing file. Keep the last valid copy until commit.
    if(ok && std::remove(bak.c_str())!=0 && errno!=ENOENT) ok=false;
    const bool replaced=ok && std::rename(file.c_str(),bak.c_str())==0;
    if(ok && (replaced || errno==ENOENT) && std::rename(tmp.c_str(),file.c_str())==0) {
        if(replaced) std::remove(bak.c_str());
        return true;
    }
    if(replaced) std::rename(bak.c_str(),file.c_str());
    std::remove(tmp.c_str());
    return false;
}
}
