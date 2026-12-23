#define DllMain BnpPayloadDllMainForTests
#include "../agent_hook.cpp"
#undef DllMain

#include <iostream>
#include <string>

namespace {

struct FakeVector {
    std::uint32_t begin;
    std::uint32_t end;
    std::uint32_t capacity;
};

int failures = 0;

void check(bool condition, const char* name) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << name << '\n';
    }
}

void setInline(void* item, const char* code, std::uint32_t mask) {
    std::memset(item, 0, 28);
    const auto length = std::strlen(code);
    std::memcpy(item, code, length + 1);
    const auto size = static_cast<std::uint32_t>(length);
    const std::uint32_t capacity = 15;
    std::memcpy(static_cast<unsigned char*>(item) + 16, &size, 4);
    std::memcpy(static_cast<unsigned char*>(item) + 20, &capacity, 4);
    std::memcpy(static_cast<unsigned char*>(item) + 24, &mask, 4);
}

void setProduct(void* configuration, const char* code, void* heap) {
    const auto length = std::strlen(code);
    if (length < 16) {
        setInline(configuration, code, 0);
        return;
    }
    std::memset(configuration, 0, 28);
    std::memset(heap, 0, 64);
    std::memcpy(heap, code, length + 1);
    const auto pointer = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(heap));
    const auto size = static_cast<std::uint32_t>(length);
    const std::uint32_t capacity = 63;
    std::memcpy(configuration, &pointer, 4);
    std::memcpy(static_cast<unsigned char*>(configuration) + 16, &size, 4);
    std::memcpy(static_cast<unsigned char*>(configuration) + 20, &capacity, 4);
}

FakeVector makeVector(void* storage, std::uint32_t count, std::uint32_t capacity) {
    return {static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(storage)),
        static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(storage) + count * 28), capacity};
}

void* __fastcall fakeAssign(void* destination, void*, const void* source) {
    auto* output = static_cast<FakeVector*>(destination);
    const auto* input = static_cast<const FakeVector*>(source);
    const auto bytes = input->end - input->begin;
    if (bytes > output->capacity * 28) return destination;
    std::memcpy(reinterpret_cast<void*>(output->begin), reinterpret_cast<const void*>(input->begin), bytes);
    output->end = output->begin + bytes;
    return destination;
}

void __fastcall fakeAppend(void* vector, void*, const void* text, const void* mask) {
    auto* output = static_cast<FakeVector*>(vector);
    auto* item = reinterpret_cast<void*>(output->end);
    std::memset(item, 0, 28);
    std::memcpy(item, text, 24);
    std::memcpy(static_cast<unsigned char*>(item) + 24, mask, 4);
    output->end += 28;
}

const FakeVector* g_fakeEffectiveSource = nullptr;

void* __fastcall fakeEffective(void*, void*, void* output, void*, std::uint8_t) {
    fakeAssign(output, nullptr, g_fakeEffectiveSource);
    return output;
}

} // namespace

int main() {
    unsigned char sourceItems[3 * 28]{};
    setInline(sourceItems, "enUS", 3);
    setInline(sourceItems + 28, "deDE", 1);
    setInline(sourceItems + 56, "frFR", 2);
    auto source = makeVector(sourceItems, 3, 3);
    const auto parsed = readVector(&source);
    check(parsed.valid && parsed.count == 3, "read synthetic Agent vector");
    check(std::strcmp(parsed.items[1].code, "deDE") == 0 && parsed.items[1].mask == 1,
        "preserve text-only mask");
    check(std::strcmp(parsed.items[2].code, "frFR") == 0 && parsed.items[2].mask == 2,
        "preserve speech-only mask");

    unsigned char destinationItems[3 * 28]{};
    setInline(destinationItems, "zhCN", 3);
    auto destination = makeVector(destinationItems, 1, 3);
    g_assign = reinterpret_cast<AssignFn>(fakeAssign);
    const auto restored = restoreProduct(&destination, &source, true);
    check(restored.ok && !restored.unchanged && restored.after.count == 3,
        "restore product from own supported vector");
    check(std::strcmp(reinterpret_cast<char*>(destinationItems) + 28, "deDE") == 0 &&
        *reinterpret_cast<std::uint32_t*>(destinationItems + 28 + 24) == 1,
        "restored bytes retain original masks");

    unsigned char inherited[32]{};
    unsigned char inheritedStorage[64]{};
    const std::uint32_t marker = 0x3f800000U, seven = 7, eight = 8;
    const auto inheritedBegin = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(inheritedStorage));
    const auto inheritedEnd = inheritedBegin + sizeof(inheritedStorage);
    std::memcpy(inherited, &marker, 4);
    std::memcpy(inherited + 12, &inheritedBegin, 4);
    std::memcpy(inherited + 16, &inheritedEnd, 4);
    std::memcpy(inherited + 20, &inheritedEnd, 4);
    std::memcpy(inherited + 24, &seven, 4);
    std::memcpy(inherited + 28, &eight, 4);
    const auto inheritedResult = restoreProduct(inherited, &source, false, true);
    check(inheritedResult.ok && inheritedResult.unchanged && inheritedResult.before.inherit,
        "Agent inherited display variant remains untouched");
    const auto inheritedTitan = patchTitan(inherited, false, true);
    check(inheritedTitan.ok && inheritedTitan.unchanged && inheritedTitan.before.inherit,
        "Titan inherited display variant remains untouched");

    auto unexpectedSource = makeVector(sourceItems, 3, 3);
    setInline(destinationItems + 28, "enUS", 3);
    auto unexpectedDestination = makeVector(destinationItems, 2, 3);
    const auto rejected = restoreProduct(&unexpectedDestination, &unexpectedSource, true);
    check(!rejected.ok && std::strcmp(rejected.error, "unexpected_product_display_source") == 0,
        "unexpected display source fails without a write");

    unsigned char titanItems[10 * 28]{};
    setInline(titanItems, "zhCN", 3);
    auto titan = makeVector(titanItems, 1, 10);
    g_append = reinterpret_cast<AppendFn>(fakeAppend);
    prepareTemplates();
    const auto patched = patchTitan(&titan, true);
    check(patched.ok && patched.after.count == 10, "Titan fixed ten-locale patch");
    check(std::strcmp(patched.after.items[0].code, "enUS") == 0 &&
        std::strcmp(patched.after.items[9].code, "zhCN") == 0,
        "Titan fixed locale order");
    bool masksValid = true;
    for (std::uint32_t i = 0; i < patched.after.count; ++i) {
        if (patched.after.items[i].mask != 3) masksValid = false;
    }
    check(masksValid, "Titan all masks are general");

    static SharedBlock testShared{};
    g_shared = &testShared;
    testShared.productCount = 1;
    testShared.supportedOffset = 0x2c0;
    testShared.displayOffset = 0x2dc;
    testShared.elementSize = 28;
    testShared.maskOffset = 24;
    g_effectiveOriginal = reinterpret_cast<EffectiveFn>(fakeEffective);

    alignas(16) unsigned char configuration[920]{};
    char productHeap[64]{};
    unsigned char restrictedItems[28]{};
    setInline(restrictedItems, "zhCN", 3);
    auto restricted = makeVector(restrictedItems, 1, 1);
    g_fakeEffectiveSource = &restricted;

    setProduct(configuration, "wow_classic_titan", productHeap);
    copyText(testShared.products[0].uid, sizeof(testShared.products[0].uid), "titan");
    copyText(testShared.products[0].product, sizeof(testShared.products[0].product), "wow_classic_titan");
    testShared.products[0].kind = ProductTitan;
    auto titanSupported = makeVector(titanItems, 1, 10);
    std::memcpy(configuration + testShared.supportedOffset, &titanSupported, sizeof(FakeVector));
    unsigned char effectiveTitanItems[10 * 28]{};
    auto effectiveTitan = makeVector(effectiveTitanItems, 0, 10);
    effectiveHook(configuration + testShared.supportedOffset, nullptr, &effectiveTitan, nullptr, 0);
    const auto effectiveTitanResult = readVector(&effectiveTitan);
    check(effectiveTitanResult.valid && effectiveTitanResult.count == 10,
        "effective hook expands late Titan output to fixed ten locales");

    setProduct(configuration, "WoW", productHeap);
    copyText(testShared.products[0].uid, sizeof(testShared.products[0].uid), "wow");
    copyText(testShared.products[0].product, sizeof(testShared.products[0].product), "WoW");
    testShared.products[0].kind = ProductOther;
    std::memcpy(configuration + testShared.supportedOffset, &source, sizeof(FakeVector));
    unsigned char effectiveProductItems[3 * 28]{};
    auto effectiveProduct = makeVector(effectiveProductItems, 0, 3);
    effectiveHook(configuration + testShared.supportedOffset, nullptr, &effectiveProduct, nullptr, 0);
    const auto effectiveProductResult = readVector(&effectiveProduct);
    check(effectiveProductResult.valid && effectiveProductResult.count == 3 &&
        effectiveProductResult.items[1].mask == 1 && effectiveProductResult.items[2].mask == 2,
        "effective hook restores product locales and original masks");
    check(testShared.effectiveTargetCalls == 2, "effective hook target diagnostics");

    char output[16]{};
    check(!safeRead(reinterpret_cast<const void*>(1), output, 4), "invalid memory read fails closed");
    check(titanTarget().count == 10, "Titan target remains fixed");
    if (!failures) std::cout << "Native x86 policy tests passed\n";
    return failures ? 1 : 0;
}
