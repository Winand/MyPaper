#pragma once
#include "opds/Catalog.h"
#include "ui/UiLocale.h"
#include <atomic>
#include <memory>

namespace opds {
constexpr int max_servers=4;
struct Server {
    std::string name, url, user, password;
    int slot=-1;
};
std::vector<Server> servers();
bool store(const Server &server, bool remove=false);

std::string local_book(const std::string &url);
std::string local_image(const std::string &url);
struct Job {
    bool image=false, waiting=false; // waiting belongs to the UI only
    Search search;
    std::string query, parentUrl, coverPath;
    std::atomic<unsigned> total{0};
    std::atomic<bool> done{false}, cancel{false};
    std::atomic<unsigned> received{0};
    Server server;
    Entry request;
    Catalog catalog;
    std::string path;
    int status=0;
    ui_locale::TextId error=ui_locale::TextId::Count;
};
bool start(const std::shared_ptr<Job> &job);
}
