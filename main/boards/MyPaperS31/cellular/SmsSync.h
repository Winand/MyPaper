#pragma once
#include <algorithm>
#include <bitset>
#include <charconv>
#include <cstdint>
#include <string_view>

namespace nt26::sms_sync {
enum class Store { Other, ME, SM };
inline Store store(std::string_view name) {
    return name == "ME" ? Store::ME : name == "SM" ? Store::SM : Store::Other;
}
inline uint64_t scope(std::string_view card, Store area) {
    if (card.empty() || area == Store::Other) return 0;
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char b : card) hash = (hash ^ b) * 1099511628211ULL;
    return (hash ^ uint64_t(area)) * 1099511628211ULL;
}

// RX owns no message buffers. One pending bit per slot, including index zero.
struct Indications {
    using Slots = std::bitset<257>;
    Slots me, sm;
    bool unknown = false;
    bool empty() const { return !unknown && me.none() && sm.none(); }
    void merge(const Indications &other) {
        me |= other.me;
        sm |= other.sm;
        unknown |= other.unknown;
    }
    unsigned parse(std::string_view data) {
        constexpr std::string_view marker = "+CMTI:";
        unsigned count = 0;
        while (true) {
            auto pos = data.find(marker);
            if (pos == data.npos) break;
            data.remove_prefix(pos + marker.size());
            auto line = data.substr(0, data.find_first_of("\r\n"));
            auto trim = [&] {
                while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
            };
            trim();
            Store area = Store::Other;
            if (line.size() >= 4 && line[0] == '"' && line[3] == '"') {
                area = store(line.substr(1, 2));
                line.remove_prefix(4);
            }
            trim();
            if (area == Store::Other || line.empty() || line.front() != ',') {
                unknown = true; ++count; continue;
            }
            line.remove_prefix(1);
            trim();
            unsigned index = 0;
            auto end = line.data() + line.size();
            const auto parsed = std::from_chars(line.data(), end, index);
            if (parsed.ec != std::errc{} || index >= me.size() ||
                !std::all_of(parsed.ptr, end, [](char ch) { return ch == ' ' || ch == '\t'; })) {
                unknown = true; ++count; continue;
            }
            auto &slots = area == Store::ME ? me : sm;
            if (!slots.test(index)) ++count;
            slots.set(index);
        }
        return count;
    }
};

// Infer missing indices only when every occupied slot was represented in
// the previous snapshot. Prefer one-based slots, try zero last.
template<class Message>
Indications::Slots gaps(const Message *items, size_t count, unsigned used,
                       unsigned now, unsigned limit) {
    Indications::Slots result;
    if (count != used || now <= used || now > limit || limit >= result.size()) return result;
    for (unsigned i = 0; i <= limit; ++i) result.set(i);
    for (size_t i = 0; i < count; ++i) {
        if (unsigned(items[i].index) > limit) return {};
        result.reset(items[i].index);
    }
    return result;
}

template<class Message>
bool upsert(Message *items, size_t &count, size_t capacity, const Message &message) {
    auto entry = std::find_if(items, items + count, [&](const auto &m){return m.index == message.index;});
    const bool added = entry == items + count;
    if (added && count < capacity) ++count;
    else if (added) {
        entry = std::min_element(items, items + count,
            [](const auto &a, const auto &b){return a.sort_key < b.sort_key;});
        if (entry == items + count || entry->sort_key > message.sort_key) return true;
    }
    *entry = message;
    return added;
}
}
