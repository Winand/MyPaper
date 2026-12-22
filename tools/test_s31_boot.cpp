#include "../main/boards/MyPaperS31/BootProbe.h"
using namespace s31_probe;
constexpr uint64_t id = 0x123456789abcULL;
constexpr auto record = encode(id, State::Present3M);
static_assert(decode(id, record) == State::Present3M);
static_assert(decode(id ^ 1, record) == State::Unknown);
static_assert(decode(id, record ^ 256) == State::Unknown);
static_assert(decode(id, record | 255) == State::Unknown);
static_assert(!cached(State::Unknown) && !cached(miss(State::Unknown)));
static_assert(cached(miss(miss(State::Unknown))) && !present(State::Absent));
static_assert(!cached(miss(State::Present)));
static_assert(cached(State::Present) && cached(State::Present3M));
static_assert(!cached(State::Present, true) && !cached(State::Present3M, true));
static_assert(cached(State::Absent, true));
static_assert(baud(State::Unknown) == 2000000 && baud(State::Present3M) == 3000000);
static_assert(alternate(2000000) == 3000000 && alternate(3000000) == 2000000);
int main() {}
