#pragma once
#include <cstdint>

namespace s31_probe {
enum class State : uint8_t { Unknown, Miss, Absent, Present, Present3M };
constexpr uint8_t version = 1;
constexpr bool present(State s) { return s == State::Present || s == State::Present3M; }
constexpr bool cached(State s, bool radio_off = false) {
    return s == State::Absent || (present(s) && !radio_off);
}
constexpr State miss(State previous) {
    return previous == State::Miss ? State::Absent : State::Miss;
}
constexpr int baud(State s) { return s == State::Present3M ? 3000000 : 2000000; }
constexpr int alternate(int rate) { return rate == 3000000 ? 2000000 : 3000000; }
constexpr uint64_t encode(uint64_t mac, State s) {
    return (mac << 16) | (uint64_t(version) << 8) | uint8_t(s);
}
constexpr State decode(uint64_t mac, uint64_t value) {
    const auto s = State(uint8_t(value));
    return s <= State::Present3M && encode(mac, s) == value ? s : State::Unknown;
}
}
