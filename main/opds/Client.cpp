#include "opds/Client.h"
#include "wifi/wifi_setting.h"
#include <nvs.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cerrno>
#include <esp_vfs_fat.h>
#include "parser/epub_parser.h"

namespace opds {
using Id=ui_locale::TextId;
namespace {
constexpr size_t catalog_limit=512*1024, book_limit=512*1024*1024;
const char *keys[max_servers]={"opds0","opds1","opds2","opds3"};
// One atomic settings record per verified server. Settings reset clears bookshelf_ui.
struct Record {
    char name[97], url[513], user[97], password[161];
};
std::string key_path(const std::string &url) {
    uint64_t key=14695981039346656037ULL;
    for(unsigned char c:url) key=(key^c)*1099511628211ULL;
    char name[64];
    std::snprintf(name,sizeof(name),"/sdcard/.reader/opds/%016llx",(unsigned long long)key);
    return name;
}
// CoverThumbnail stores a fixed thumbnail filename beside each original.
// Give every image its own directory, including the EPUB-extracted covers.
std::string image_base(const std::string &key,bool create) {
    auto dir=key_path(key);
    if(create) mkdir(dir.c_str(),0775);
    return dir+"/cover";
}
bool exists(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(),&st)==0 && S_ISREG(st.st_mode) && st.st_size>0;
}
void save_index(const std::string &url,const std::string &path) {
    if(url.empty()) return;
    auto key=key_path(url)+".book";
    if(auto f=std::fopen(key.c_str(),"wb")) {
        std::fwrite(path.data(),1,path.size(),f);
        std::fclose(f);
    }
}
void make_cache() {
    mkdir("/sdcard/.reader",0775);
    mkdir("/sdcard/.reader/opds",0775);
}
struct Headers { std::string location, type; };
esp_err_t header(esp_http_client_event_t *e) {
    if(e->event_id==HTTP_EVENT_ON_HEADER && e->header_key && e->header_value) {
        auto &h=*static_cast<Headers*>(e->user_data);
        if(!strcasecmp(e->header_key,"Location")) h.location=e->header_value;
        if(!strcasecmp(e->header_key,"Content-Type")) h.type=e->header_value;
    }
    return ESP_OK;
}
struct Connection {
    esp_http_client_handle_t http;
    ~Connection() { if(http) esp_http_client_cleanup(http); }
};
struct Temp {
    std::string name;
    FILE *file=nullptr;
    ~Temp() {
        if(file) std::fclose(file);
        if(!name.empty()) std::remove(name.c_str());
    }
};
bool valid_prefix(const Entry &entry, const std::string &s) {
    const auto &ext=entry.ext;
    if(ext=="epub" || ext=="docx" || ext=="cbz") return s.compare(0,4,"PK\x03\x04")==0;
    if(ext=="azw" || ext=="azw3" || ext=="mobi")
        return s.size()>=68 && (s.compare(60,8,"BOOKMOBI")==0 || s.compare(60,8,"TEXtREAd")==0);
    auto i=s.find_first_not_of(" \r\n\t\xef\xbb\xbf");
    return i!=s.npos && strncasecmp(s.c_str()+i,"<html",5) && strncasecmp(s.c_str()+i,"<!doctype html",14);
}

Id read_body(Job &job, esp_http_client_handle_t http, const std::string &url, int64_t len,bool description) {
    const bool book=!job.request.ext.empty() && !job.image;
    const bool file=book || job.image;
    const size_t limit=book?book_limit:job.image?2*1024*1024:catalog_limit;
    if(book && len>0 && len<=int64_t(limit)) job.total=unsigned(len);
    if(len>int64_t(limit)) return Id::OpdsLarge;
    const size_t capacity=file?8192:(len>0?size_t(len):limit);
    std::unique_ptr<char,decltype(&heap_caps_free)> buf(static_cast<char*>(
        heap_caps_malloc(capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)),heap_caps_free);
    if(!buf) return Id::DownloadBufferUnavailable;
    Temp tmp;
    std::string prefix;
    if(file) {
        uint64_t capacityBytes=0,available=0;
        if(esp_vfs_fat_info("/sdcard",&capacityBytes,&available)!=ESP_OK) return Id::OpdsStorage;
        if(available<uint64_t(len>0?len:job.total.load())+65536) return Id::OpdsSpace;
        make_cache();
        if(book && mkdir("/sdcard/books",0775)!=0 && errno!=EEXIST) return Id::OpdsStorage;
        tmp.name=std::string(book?"/sdcard/books/.opds-":"/sdcard/.reader/opds/.image-")+std::to_string(esp_random())+".part";
        struct stat st{};
        if(stat(tmp.name.c_str(),&st)==0) { tmp.name.clear(); return Id::OpdsStorage; }
        tmp.file=std::fopen(tmp.name.c_str(),"wb");
        if(!tmp.file) return Id::OpdsStorage;
    }
    size_t total=0;
    // Even a complete response can still have unread bytes cached by fetch_headers().
    while(!job.cancel) {
        char extra;
        const size_t left=file?capacity:capacity-total;
        char *p=left?buf.get()+(file?0:total):&extra;
        int n=esp_http_client_read(http,p,left?std::min<size_t>(8192,left):1);
        if(n<0) return Id::OpdsFailed;
        if(!n) break;
        if(!left || total+n>limit) return Id::OpdsLarge;
        if(file) {
            if(prefix.size()<256) prefix.append(p,std::min<size_t>(n,256-prefix.size()));
            if(std::fwrite(p,1,n,tmp.file)!=size_t(n)) return Id::OpdsStorage;
        }
        total+=n;
        job.received=total;
    }
    if(job.cancel) return Id::Canceled;
    if(!total || (len>0 && total!=size_t(len)) ||
       !esp_http_client_is_complete_data_received(http)) return Id::OpdsFailed;
    if(description) return parse_description({buf.get(),total},url,job.search)?Id::Count:Id::OpdsSearchFailed;
    if(!file) return parse({buf.get(),total},url,job.catalog)?Id::Count:Id::OpdsInvalid;
    if(job.image) {
        int err=std::fclose(tmp.file);
        tmp.file=nullptr;
        std::string ext;
        if(prefix.compare(0,3,"\xff\xd8\xff")==0) ext=".jpg";
        else if(prefix.compare(0,8,"\x89PNG\r\n\x1a\n")==0) ext=".png";
        else return Id::OpdsFormat;
        auto dest=image_base(job.request.url,true)+ext;
        if(err || std::rename(tmp.name.c_str(),dest.c_str())) return Id::OpdsStorage;
        tmp.name.clear();
        job.coverPath=dest;
        return Id::Count;
    }
    if(!valid_prefix(job.request,prefix)) return Id::OpdsFormat;
    int err=std::fclose(tmp.file);
    tmp.file=nullptr;
    if(err) return Id::OpdsStorage;
    auto name=filename(job.request);
    for(int i=0;i<100 && !job.cancel;++i) {
        auto path="/sdcard/books/"+name;
        if(i) path.insert(path.rfind('.')," ("+std::to_string(i)+")");
        struct stat st{};
        if(stat(path.c_str(),&st)==0) continue;
        if(errno!=ENOENT || std::rename(tmp.name.c_str(),path.c_str())!=0) return Id::OpdsStorage;
        tmp.name.clear();
        job.path=path;
        return Id::Count;
    }
    return Id::OpdsStorage;
}

Id transfer(Job &job,std::string url,bool description=false) {
    const auto &s=job.server;
    for(int hop=0;hop<=5 && !job.cancel;++hop) {
        if(origin(url).empty()) return Id::OpdsConfigError;
        Headers h;
        esp_http_client_config_t cfg{};
        cfg.url=url.c_str();
        cfg.timeout_ms=job.image?5000:15000;
        cfg.crt_bundle_attach=esp_crt_bundle_attach;
        cfg.disable_auto_redirect=true;
        cfg.event_handler=header;
        cfg.user_data=&h;
        cfg.buffer_size=4096;
        cfg.buffer_size_tx=2048;
        // Never forward saved Basic credentials to a CDN or redirect on another origin.
        if(!s.user.empty() && origin(url)==origin(s.url)) {
            if(url.find("https://")!=0) return Id::OpdsSecurity;
            cfg.username=s.user.c_str();
            cfg.password=s.password.c_str();
            cfg.auth_type=HTTP_AUTH_TYPE_BASIC;
        }
        Connection c{esp_http_client_init(&cfg)};
        if(!c.http) return Id::OpdsFailed;
        esp_http_client_set_header(c.http,"Accept-Encoding","identity");
        esp_http_client_set_header(c.http,"Connection","close");
        if(description) esp_http_client_set_header(c.http,"Accept","application/opensearchdescription+xml, application/xml");
        else if(job.image) esp_http_client_set_header(c.http,"Accept","image/jpeg, image/png");
        else if(job.request.ext.empty()) esp_http_client_set_header(c.http,"Accept","application/atom+xml, application/xml, */*");
        if(esp_http_client_open(c.http,0)!=ESP_OK) return Id::OpdsFailed;
        auto len=esp_http_client_fetch_headers(c.http);
        int code=esp_http_client_get_status_code(c.http);
        if(code==301 || code==302 || code==303 || code==307 || code==308) {
            auto next=resolve(url,h.location);
            if(next.empty() || (url.find("https://")==0 && next.find("https://")!=0)) return Id::OpdsFailed;
            url=std::move(next);
            continue;
        }
        if(len<0) return Id::OpdsFailed;
        if(code!=200) { job.status=code; return Id::OpdsFailed; }
        if(!strncasecmp(h.type.c_str(),"text/html",9) || !strncasecmp(h.type.c_str(),"application/json",16))
            return Id::OpdsInvalid;
        return read_body(job,c.http,url,len,description);
    }
    return Id::OpdsFailed;
}

Id run(Job &job) {
    if(!job.query.empty()) {
        if(job.search.pattern.empty()) {
            auto status=transfer(job,job.search.description,true);
            if(status!=Id::Count) return status;
        }
        job.request.url=job.search.expand(job.query);
        if(job.request.url.empty()) return Id::OpdsSearchFailed;
        job.received=0;
    }
    return transfer(job,job.request.url);
}
void register_file(Job &job) {
    save_index(job.request.url,job.path);
    save_index(job.parentUrl,job.path);
    if(job.cancel || job.request.ext!="epub" || heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<3*1024*1024) return;
    EpubBook book;
    if(book.open(job.path.c_str())) {
        auto href=book.cover_image_href();
        auto dot=href.rfind('.');
        if(dot!=href.npos) {
            auto ext=href.substr(dot);
            if(!strcasecmp(ext.c_str(),".jpg") || !strcasecmp(ext.c_str(),".jpeg") || !strcasecmp(ext.c_str(),".png")) {
                auto path=image_base(job.path,true)+(!strcasecmp(ext.c_str(),".png")?".png":".jpg");
                if(book.extract_item_to_file(href,path)) job.coverPath=path;
                else std::remove(path.c_str());
            }
        }
    }
    book.close();
}
// Serialise network ownership without allocating a second task stack while
// a cancelled cover fetch still has its socket or Wi-Fi lease.
std::atomic<bool> active{false};
void worker(void *ctx) {
    auto ptr=static_cast<std::shared_ptr<Job>*>(ctx);
    auto job=std::move(*ptr);
    delete ptr;
    bool connected=wifi_setting_is_connected();
    if(connected || wifi_setting_connect_saved(CONFIG_WIFI_SETTING_CONNECT_TIMEOUT_MS)==ESP_OK) {
        job->error=run(*job);
        if(!connected) wifi_setting_release();
    } else job->error=Id::OpdsFailed;
    if(!job->path.empty()) register_file(*job);
    if(job->cancel && job->path.empty()) job->error=Id::Canceled;
    active.store(false,std::memory_order_release);
    job->done.store(true,std::memory_order_release);
    job.reset();
    vTaskDelete(nullptr);
}
}

std::string local_book(const std::string &url) {
    if(url.empty()) return {};
    auto f=std::fopen((key_path(url)+".book").c_str(),"rb");
    if(!f) return {};
    char buf[256]={};
    size_t n=std::fread(buf,1,sizeof(buf)-1,f);
    std::fclose(f);
    std::string path(buf,n);
    if(path.find("/sdcard/books/")!=0 || path.find_first_of("/\\",14)!=path.npos ||
       path.find('\0')!=path.npos || !exists(path)) return {};
    return path;
}
std::string local_image(const std::string &url) {
    if(url.empty()) return {};
    auto base=image_base(url,false);
    for(auto ext:{".jpg",".png"}) if(exists(base+ext)) return base+ext;
    return {};
}

bool start(const std::shared_ptr<Job> &job) {
    if(job->cancel) {
        job->waiting=false;
        job->error=Id::Canceled;
        job->done.store(true,std::memory_order_release);
        return true;
    }
    if(active.exchange(true,std::memory_order_acq_rel)) {
        job->waiting=true;
        return true;
    }
    job->waiting=false;
    auto ptr=new(std::nothrow) std::shared_ptr<Job>(job);
    if(ptr && xTaskCreate(worker,"opds",14336,ptr,3,nullptr)==pdPASS) return true;
    delete ptr;
    active=false;
    return false;
}

std::vector<Server> servers() {
    std::vector<Server> list;
    nvs_handle_t h;
    if(nvs_open("bookshelf_ui",NVS_READONLY,&h)!=ESP_OK) return list;
    for(int i=0;i<max_servers;++i) {
        Record r{};
        size_t n=sizeof(r);
        if(nvs_get_blob(h,keys[i],&r,&n)!=ESP_OK || n!=sizeof(r) || !r.url[0] ||
           r.url[512] || r.name[96] || r.user[96] || r.password[160]) continue;
        list.push_back({r.name,r.url,r.user,r.password,i});
    }
    nvs_close(h);
    return list;
}
bool store(const Server &s,bool remove) {
    if(s.slot<0 || s.slot>=max_servers) return false;
    Record r{};
    if(s.name.size()>=sizeof(r.name) || s.url.size()>=sizeof(r.url) ||
       s.user.size()>=sizeof(r.user) || s.password.size()>=sizeof(r.password)) return false;
    std::strcpy(r.name,s.name.c_str());
    std::strcpy(r.url,s.url.c_str());
    std::strcpy(r.user,s.user.c_str());
    std::strcpy(r.password,s.password.c_str());
    nvs_handle_t h;
    if(nvs_open("bookshelf_ui",NVS_READWRITE,&h)!=ESP_OK) return false;
    auto err=remove?nvs_erase_key(h,keys[s.slot]):nvs_set_blob(h,keys[s.slot],&r,sizeof(r));
    if(err==ESP_OK) err=nvs_commit(h);
    nvs_close(h);
    return err==ESP_OK;
}
}
