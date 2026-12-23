#pragma once

#include <cstdint>

namespace bnp::native {

constexpr std::uint32_t ABI_VERSION = 1;
constexpr std::uint32_t MAX_PRODUCTS = 8;
constexpr std::uint32_t MAX_LOCALES = 32;
constexpr std::uint32_t EVENT_CAPACITY = 64;

enum State : std::uint32_t {
    StateEmpty = 0,
    StateConfigReady = 1,
    StateAttaching = 2,
    StateReady = 3,
    StateError = 4,
    StateStopped = 5,
};

enum EventKind : std::uint32_t {
    EventProtected = 1,
    EventProductError = 2,
};

enum ProductKind : std::uint32_t {
    ProductOther = 1,
    ProductTitan = 2,
};

#pragma pack(push, 4)
struct ProductTarget {
    char uid[32];
    char product[64];
    std::uint32_t kind;
    std::uint32_t reserved;
};

struct Locale {
    char code[16];
    std::uint32_t mask;
};

struct Event {
    std::uint32_t kind;
    char uid[32];
    char layer[16];
    char code[64];
    std::uint32_t unchanged;
    std::uint32_t localeCount;
    Locale locales[MAX_LOCALES];
};

struct SharedBlock {
    std::uint32_t abiVersion;
    std::uint32_t size;
    std::uint32_t state;
    std::uint32_t hostPid;
    std::uint32_t agentPid;
    std::uint32_t agentBase;
    std::uint32_t rootRva;
    std::uint32_t overlayRva;
    std::uint32_t effectiveRva;
    std::uint32_t appendRva;
    std::uint32_t assignRva;
    std::uint32_t supportedOffset;
    std::uint32_t displayOffset;
    std::uint32_t elementSize;
    std::uint32_t maskOffset;
    std::uint32_t productCount;
    std::uint32_t queueDrops;
    std::uint32_t reserved;
    ProductTarget products[MAX_PRODUCTS];
    volatile std::uint32_t writeIndex;
    volatile std::uint32_t readIndex;
    Event events[EVENT_CAPACITY];
    char error[128];
    volatile std::uint32_t rootCalls;
    volatile std::uint32_t overlayCalls;
    volatile std::uint32_t effectiveCalls;
    volatile std::uint32_t rootTargetCalls;
    volatile std::uint32_t overlayTargetCalls;
    volatile std::uint32_t effectiveTargetCalls;
};
#pragma pack(pop)

static_assert(sizeof(Locale) == 20);
static_assert(sizeof(ProductTarget) == 104);
static_assert(sizeof(std::uint32_t) == 4);

} // namespace bnp::native
