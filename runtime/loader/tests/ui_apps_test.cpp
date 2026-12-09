// Offline test of ui_apps.cpp: a fake 1.0.2.1 image (the real SizeOfImage reserved; only the pages of the two globals
// and of the pinned functions committed) holding the pinned code bytes at their RVAs, synthesized getters, and a fake
// registry of apps. The reads must answer what the game's IsActive / IsRunning / GetState answer for each record,
// refuse a changed pin, and fail cleanly (never crash) on bad pointers. The calls run the game's own Launch / Close
// bytes against three small stand-in functions at the RVAs those bytes call (0x1423098a0, 0x1423c17d0, 0x14224cd60).
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "manifest_1_0_2_1.inc"
#include "ui_apps.hpp"
#include "ui_apps_consts.hpp"

namespace uc = g6rt::build::uiapp;
namespace ua = g6rt::uiapps;
using ua::Why;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (cond) { ++g_pass; }                                                 \
        else { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__);       \
               std::printf(__VA_ARGS__); std::printf("\n"); }                   \
    } while (0)

template <class T> static void put(std::uint8_t* p, std::size_t off, T val) { std::memcpy(p + off, &val, sizeof val); }
static std::uint64_t addr(const void* p) { return reinterpret_cast<std::uint64_t>(p); }
static std::uint8_t* heap(std::size_t n) {
    return static_cast<std::uint8_t*>(VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
}

// Stand-ins at the RVAs the pinned Launch / Close bytes call:
//   0x1423098a0 (launch dispatch): mov eax, [r9 + 0x18]; ret   -> Launch returns the args block's entry point
//   0x1423c17d0 (message base ctor): mov rax, rcx; ret
//   0x14224cd60 (hub post): mov eax,[rdx+0x10]; mov [rcx],eax; mov al,[rdx+0x14]; mov [rcx+4],al; inc dword [rcx+8]; ret
//      -> records the close message's app and flag in the fake hub
constexpr std::uint32_t kDispatchRva = 0x23098a0;
constexpr std::uint32_t kMsgCtorRva = 0x23c17d0;
constexpr std::uint32_t kHubPostRva = 0x224cd60;
constexpr std::uint8_t kDispatchStub[] = { 0x41, 0x8B, 0x41, 0x18, 0xC3 };
constexpr std::uint8_t kDispatchFault[] = { 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0xC3 };   // mov rax, [0]
constexpr std::uint8_t kMsgCtorStub[] = { 0x48, 0x89, 0xC8, 0xC3 };
constexpr std::uint8_t kHubPostStub[] = { 0x8B, 0x42, 0x10, 0x89, 0x01, 0x8A, 0x42, 0x14, 0x88, 0x41, 0x04, 0xFF, 0x41, 0x08, 0xC3 };

constexpr std::uint32_t kAppA = 0x10000001;                 // generic app, inactive
constexpr std::uint32_t kAppPhone = uc::kAppCellphone;      // generic app, the one the cases change
constexpr std::uint32_t kAppOdd = 0xF0000000;               // an app whose slot +0x28 is another function
constexpr std::uint32_t kAppNullValue = 0x20000000;         // entry with a null app pointer (the game skips it)

struct App {
    std::uint8_t* obj = nullptr;     // app object (0x100 bytes); controller at +0x18
    std::uint8_t* stack = nullptr;   // state stack {pad, i32 count, items*}
    std::uint8_t* items = nullptr;   // 8 item pointers
    std::uint8_t* item_mem = nullptr;   // 8 items of 0x10 bytes
    std::uint8_t* ctl() const { return obj + uc::kAppInlineController; }
};

struct World {
    std::uint8_t* img = nullptr;
    std::uint8_t* registry = nullptr;   // 0x100 bytes
    std::uint8_t* entries = nullptr;    // 16 entries
    std::uint8_t* hub = nullptr;        // 0x40 bytes: [0] app, [4] flag, [8] count
    std::uint8_t* vt_generic = nullptr; // vtable whose +0x28 is the inline controller getter
    std::uint8_t* vt_odd = nullptr;     // vtable whose +0x28 is something else
    std::uint8_t* guard_page = nullptr;
    App a, phone, odd;
    std::uint8_t* g(std::uint32_t rva) const { return img + rva; }
};

static bool commit_code(World& w, std::uint32_t rva, const std::uint8_t* bytes, std::size_t n) {
    void* p = VirtualAlloc(w.img + rva, n, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!p) return false;
    std::memcpy(w.img + rva, bytes, n);
    return true;
}

static bool put_getter(World& w, std::uint32_t rva, std::uint32_t target) {
    std::uint8_t b[8] = { 0x48, 0x8B, 0x05, 0, 0, 0, 0, 0xC3 };
    const std::int32_t disp = static_cast<std::int32_t>(static_cast<std::int64_t>(target) - (static_cast<std::int64_t>(rva) + 7));
    std::memcpy(b + 3, &disp, 4);
    return commit_code(w, rva, b, sizeof b);
}

static bool make_app(App& a) {
    a.obj = heap(0x100);
    a.stack = heap(0x20);
    a.items = heap(8 * 8);
    a.item_mem = heap(8 * 0x10);
    return a.obj && a.stack && a.items && a.item_mem;
}

// One app record: vtable, controller fields, a stack of `depth` states (the top = states[depth-1]).
static void set_app(World& w, App& a, std::uint8_t* vt, std::uint32_t id, std::uint8_t phase, std::uint16_t blocker,
                    std::uint32_t flags, const std::vector<std::uint32_t>& states) {
    put(a.obj, 0, addr(vt));
    put(a.ctl(), uc::kCtlStateStack, addr(a.stack));
    put(a.ctl(), uc::kCtlDefaultState, id);
    put(a.ctl(), uc::kCtlFlags, flags);
    put(a.ctl(), uc::kCtlBlocker, blocker);
    put(a.ctl(), uc::kCtlPhase, phase);
    put(a.stack, uc::kStackCount, static_cast<std::int32_t>(states.size()));
    put(a.stack, uc::kStackItems, addr(a.items));
    for (std::size_t i = 0; i < states.size() && i < 8; ++i) {
        std::uint8_t* item = a.item_mem + i * 0x10;
        put(item, uc::kItemState, states[i]);
        put(a.items, i * 8, addr(item));
    }
    (void)w;
}

static void set_entries(World& w, const std::vector<std::pair<std::uint32_t, std::uint64_t>>& e) {
    for (std::size_t i = 0; i < e.size(); ++i) {
        put(w.entries, i * uc::kEntrySize + uc::kEntryKey, e[i].first);
        put(w.entries, i * uc::kEntrySize + uc::kEntryApp, e[i].second);
    }
    put(w.registry, uc::kRegEntries, addr(w.entries));
    put(w.registry, uc::kRegCount, static_cast<std::uint16_t>(e.size()));
}

static bool build_world(World& w) {
    w.img = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, g6rt::manifest::kSizeOfImage, MEM_RESERVE, PAGE_NOACCESS));
    if (!w.img) return false;
    if (!VirtualAlloc(w.g(uc::kRegistryRva), 8, MEM_COMMIT, PAGE_READWRITE)) return false;
    if (!VirtualAlloc(w.g(uc::kMessageHubRva), 8, MEM_COMMIT, PAGE_READWRITE)) return false;
    for (const auto& p : uc::kReadPins)
        if (!commit_code(w, p.rva, p.bytes, p.len)) return false;
    for (const auto& p : uc::kCallPins)
        if (!commit_code(w, p.rva, p.bytes, p.len)) return false;
    for (const auto& gt : uc::kGetters)
        if (!put_getter(w, gt.rva, gt.target_rva)) return false;
    if (!commit_code(w, kDispatchRva, kDispatchStub, sizeof kDispatchStub) ||
        !commit_code(w, kMsgCtorRva, kMsgCtorStub, sizeof kMsgCtorStub) ||
        !commit_code(w, kHubPostRva, kHubPostStub, sizeof kHubPostStub))
        return false;
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    w.registry = heap(0x100);
    w.entries = heap(16 * uc::kEntrySize);
    w.hub = heap(0x40);
    w.vt_generic = heap(0x100);
    w.vt_odd = heap(0x100);
    w.guard_page = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD));
    if (!w.registry || !w.entries || !w.hub || !w.vt_generic || !w.vt_odd || !w.guard_page) return false;
    put(w.vt_generic, uc::kAppVtControllerSlot, addr(w.g(uc::kInlineControllerFnRva)));
    put(w.vt_odd, uc::kAppVtControllerSlot, addr(w.g(0x1234560)));
    return make_app(w.a) && make_app(w.phone) && make_app(w.odd);
}

// Registry with four keys (sorted), the phone closed. Every case starts from here.
static void reset_world(World& w) {
    put(w.g(uc::kRegistryRva), 0, addr(w.registry));
    put(w.g(uc::kMessageHubRva), 0, addr(w.hub));
    std::memset(w.hub, 0, 0x40);
    set_app(w, w.a, w.vt_generic, kAppA, 0, 0, 0, {});
    set_app(w, w.phone, w.vt_generic, kAppPhone, 0, 0, 0, {});
    set_app(w, w.odd, w.vt_odd, kAppOdd, 2, 0, 0, {});
    set_entries(w, { { kAppA, addr(w.a.obj) }, { kAppNullValue, 0 }, { kAppPhone, addr(w.phone.obj) }, { kAppOdd, addr(w.odd.obj) } });
}

static ua::AppInfo info(std::uint32_t app) {
    ua::AppInfo i;
    ua::read(app, i);
    return i;
}

static void test_pure() {
    char why[160];
    CHECK(ua::pure::consts_self_check(why, sizeof why) == 0, "pins encode the branch targets claimed: %s", why);
    CHECK(ua::pure::active_decision(2) && !ua::pure::active_decision(1) && !ua::pure::active_decision(3), "active = phase 2");
    // running = phase 2 && blocker 0 && (!(flags & 1) || (flags & 2))
    CHECK(ua::pure::running_decision(2, 0, 0), "running: plain");
    CHECK(!ua::pure::running_decision(2, 1, 0), "running: blocker");
    CHECK(!ua::pure::running_decision(2, 0, 1), "running: flag bit 0 alone");
    CHECK(ua::pure::running_decision(2, 0, 3), "running: bits 0 and 1");
    CHECK(ua::pure::running_decision(2, 0, 2), "running: bit 1");
    CHECK(!ua::pure::running_decision(1, 0, 0), "running needs phase 2");
    CHECK(ua::pure::running_decision(2, 0, 0x100), "running: other bits ignored (the game reads al & 1)");
    CHECK(ua::pure::state_decision(0, false, 7, 9) == 9, "empty stack -> default");
    CHECK(ua::pure::state_decision(2, true, 7, 9) == 7, "top state");
    CHECK(ua::pure::state_decision(2, false, 7, 9) == 0, "unreadable top -> 0");
    CHECK(ua::pure::rel_target(0x1883db0, 7, 0x085a1059) == uc::kRegistryRva, "getter disp of 0x141883db0");
    // lower_bound against a plain array: every key, below, between, above
    const std::uint32_t keys[] = { 3, 7, 7, 10, 0xFFFFFFF0u };
    const auto at = [&](std::uint32_t i, std::uint32_t& k) { k = keys[i]; return true; };
    const std::uint32_t probe[][2] = { { 0, 0 }, { 3, 0 }, { 4, 1 }, { 7, 1 }, { 8, 3 }, { 10, 3 }, { 11, 4 }, { 0xFFFFFFF0u, 4 },
                                       { 0xFFFFFFFFu, 5 } };
    for (const auto& p : probe) {
        std::uint32_t idx = 99;
        CHECK(ua::pure::lower_bound(5, p[0], at, idx) && idx == p[1], "lower_bound(%u) = %u, want %u", p[0], idx, p[1]);
    }
    std::uint32_t idx = 99;
    CHECK(ua::pure::lower_bound(0, 5, at, idx) && idx == 0, "lower_bound on empty");
    const auto fail_at = [](std::uint32_t, std::uint32_t&) { return false; };
    CHECK(!ua::pure::lower_bound(5, 5, fail_at, idx), "a failed read fails the search");
    CHECK(ua::pure::user_ptr(0x10000, 8) && !ua::pure::user_ptr(0xFFFF, 1) && !ua::pure::user_ptr(0x00007FFFFFFF0000ull, 1) &&
              !ua::pure::user_ptr(0x10004, 8), "user_ptr");
}

static void test_binding(World& w) {
    const std::size_t size = g6rt::manifest::kSizeOfImage;
    ua::unbind();
    reset_world(w);
    ua::AppInfo i = info(kAppPhone);
    CHECK(!i.bound && i.why == Why::unbound && !i.registered && i.state == 0, "unbound answers");
    CHECK(!ua::bind(w.img, size, "1.0.2.2").reads && !ua::bound(), "other build refused");
    CHECK(!ua::bind(w.img, size - 0x1000, "1.0.2.1").reads, "other SizeOfImage refused");
    CHECK(!ua::bind(nullptr, size, "1.0.2.1").reads && !ua::bind(w.img, size, nullptr).reads, "null inputs refused");
    // a changed byte in a read pin refuses everything
    std::uint8_t* p = w.g(uc::kReadPins[3].rva + 5);
    const std::uint8_t keep = *p;
    *p ^= 0xFF;
    ua::BindResult r = ua::bind(w.img, size, "1.0.2.1");
    CHECK(!r.reads && !r.calls && std::strstr(r.why, "differs") != nullptr, "changed read pin refused: %s", r.why);
    *p = keep;
    // a changed byte in a call pin keeps the reads
    std::uint8_t* q = w.g(uc::kLaunchFnRva + 0x30);
    const std::uint8_t keep_q = *q;
    *q ^= 0xFF;
    r = ua::bind(w.img, size, "1.0.2.1");
    CHECK(r.reads && !r.calls && ua::bound() && !ua::calls_bound(), "changed call pin: reads only (%s)", r.why);
    *q = keep_q;
    // a getter pointing elsewhere
    std::int32_t disp = 0;
    std::memcpy(&disp, w.g(0x5f183a0 + 3), 4);
    const std::int32_t bad = disp + 8;
    std::memcpy(w.g(0x5f183a0 + 3), &bad, 4);
    r = ua::bind(w.img, size, "1.0.2.1");
    CHECK(!r.reads && std::strstr(r.why, "getter") != nullptr, "moved getter refused: %s", r.why);
    std::memcpy(w.g(0x5f183a0 + 3), &disp, 4);
    r = ua::bind(w.img, size, "1.0.2.1");
    CHECK(r.reads && r.calls && ua::calls_bound(), "1.0.2.1 accepted: %s", r.why);
}

static void test_reads(World& w) {
    reset_world(w);
    ua::AppInfo i = info(kAppPhone);
    CHECK(i.bound && i.registered && !i.active && !i.running && i.state == kAppPhone && i.stack_depth == 0 && i.why == Why::ok,
          "phone closed: active %d running %d state %08X why %d", i.active, i.running, i.state, static_cast<int>(i.why));
    // phone open on its default screen
    set_app(w, w.phone, w.vt_generic, kAppPhone, 2, 0, 0, { 0x7045f1b6 });
    i = info(kAppPhone);
    CHECK(i.active && i.running && i.state == 0x7045f1b6 && i.stack_depth == 1, "phone open: state %08X", i.state);
    // camera pushed on top
    set_app(w, w.phone, w.vt_generic, kAppPhone, 2, 0, 0, { 0x7045f1b6, uc::kStatePhoneAppCamera });
    i = info(kAppPhone);
    CHECK(i.state == uc::kStatePhoneAppCamera && i.stack_depth == 2, "camera on top: %08X", i.state);
    // active but blocked: not running
    set_app(w, w.phone, w.vt_generic, kAppPhone, 2, 1, 0, { 0x7045f1b6 });
    i = info(kAppPhone);
    CHECK(i.active && !i.running && i.blocker == 1, "blocked");
    // flag bit 0 without bit 1: not running
    set_app(w, w.phone, w.vt_generic, kAppPhone, 2, 0, 1, {});
    i = info(kAppPhone);
    CHECK(i.active && !i.running && i.flags == 1, "flag bit 0");
    // other phases
    set_app(w, w.phone, w.vt_generic, kAppPhone, 1, 0, 0, {});
    CHECK(!info(kAppPhone).active, "phase 1 inactive");
    // every key of the registry, absent keys and the null-valued entry
    CHECK(info(kAppA).registered && !info(kAppA).active, "first key");
    i = info(kAppNullValue);
    CHECK(!i.registered && i.why == Why::not_registered && i.state == 0, "null app value = not registered");
    i = info(0x00000001);
    CHECK(!i.registered && i.why == Why::not_registered, "key below all");
    i = info(0x30000000);
    CHECK(!i.registered && i.why == Why::not_registered, "key between");
    i = info(0xFFFFFFFF);
    CHECK(!i.registered && i.why == Why::not_registered, "key above all");
    // another controller getter: unknown, not guessed
    i = info(kAppOdd);
    CHECK(i.registered && !i.active && i.why == Why::unknown_layout && i.state == 0, "odd vtable -> unknown layout");
    // list
    std::uint32_t ids[8] = {};
    CHECK(ua::list(ids, 8) == 4 && ids[0] == kAppA && ids[1] == kAppNullValue && ids[2] == kAppPhone && ids[3] == kAppOdd, "list");
    CHECK(ua::list(ids, 2) == 4 && ua::list(nullptr, 0) == 4, "list with a small buffer");
    // empty registry
    set_entries(w, {});
    CHECK(info(kAppPhone).why == Why::not_registered && ua::list(ids, 8) == 0, "empty registry");
    // no registry yet
    reset_world(w);
    put(w.g(uc::kRegistryRva), 0, std::uint64_t{ 0 });
    i = info(kAppPhone);
    CHECK(i.why == Why::no_registry && !i.registered && ua::list(ids, 8) == 0, "no registry");
}

static void test_bad_pointers(World& w) {
    std::uint8_t* reserved = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE, PAGE_NOACCESS));
    reset_world(w);
    put(w.g(uc::kRegistryRva), 0, addr(reserved));
    CHECK(info(kAppPhone).why == Why::bad_registry, "registry in reserved memory");
    put(w.g(uc::kRegistryRva), 0, std::uint64_t{ 0xFFFF800000001000ull });
    CHECK(info(kAppPhone).why == Why::bad_registry, "kernel registry pointer");
    reset_world(w);
    put(w.registry, uc::kRegCount, static_cast<std::uint16_t>(uc::kMaxEntries + 1));
    CHECK(info(kAppPhone).why == Why::bad_registry, "implausible count");
    reset_world(w);
    put(w.registry, uc::kRegEntries, addr(reserved));
    CHECK(info(kAppPhone).why == Why::bad_registry, "entries in reserved memory");
    reset_world(w);
    put(w.registry, uc::kRegEntries, addr(w.guard_page));
    CHECK(info(kAppPhone).why == Why::bad_registry, "entries on a guard page");
    CHECK(info(kAppPhone).why == Why::bad_registry, "guard page re-armed (second read fails the same way)");
    reset_world(w);
    put(w.entries, 2 * uc::kEntrySize + uc::kEntryApp, addr(reserved));
    CHECK(info(kAppPhone).why == Why::bad_app, "app object in reserved memory");
    reset_world(w);
    put(w.phone.obj, 0, addr(reserved));
    CHECK(info(kAppPhone).why == Why::bad_app, "vtable in reserved memory");
    reset_world(w);
    put(w.phone.ctl(), uc::kCtlStateStack, std::uint64_t{ 0 });
    ua::AppInfo i = info(kAppPhone);
    CHECK(i.why == Why::bad_app && i.state == 0, "null state stack");
    reset_world(w);
    set_app(w, w.phone, w.vt_generic, kAppPhone, 2, 0, 0, { 5 });
    put(w.phone.stack, uc::kStackItems, addr(reserved));
    i = info(kAppPhone);
    CHECK(i.why == Why::bad_app && i.state == 0 && i.active, "unreadable stack items: state 0, active stands");
    reset_world(w);
    put(w.phone.stack, uc::kStackCount, std::int32_t{ -1 });
    CHECK(info(kAppPhone).why == Why::bad_app, "negative depth");
    put(w.phone.stack, uc::kStackCount, static_cast<std::int32_t>(uc::kMaxStackDepth + 1));
    CHECK(info(kAppPhone).why == Why::bad_app, "implausible depth");
    VirtualFree(reserved, 0, MEM_RELEASE);
}

static void test_calls(World& w) {
    reset_world(w);
    std::int32_t r = -1;
    CHECK(ua::launch(kAppPhone, 0x5a77e648, r) == ua::Call::ok && r == 0x5a77e648, "launch reaches the dispatch with the entry (%d)", r);
    CHECK(ua::launch(kAppPhone, 0, r) == ua::Call::ok && r == 0, "launch with the default entry");
    CHECK(ua::launch(0x12345678, 0, r) == ua::Call::not_found, "unregistered app: nothing sent");
    CHECK(ua::launch(kAppNullValue, 0, r) == ua::Call::not_found, "null-valued entry: nothing sent");
    CHECK(ua::close(kAppPhone, 0) == ua::Call::ok, "close");
    std::uint32_t got_app = 0, got_count = 0;
    std::memcpy(&got_app, w.hub, 4);
    std::memcpy(&got_count, w.hub + 8, 4);
    CHECK(got_app == kAppPhone && w.hub[4] == 0 && got_count == 1, "close message: app %08X flag %u count %u", got_app, w.hub[4], got_count);
    CHECK(ua::close(kAppPhone, 1) == ua::Call::gated, "close flag 1 gated");
    std::memcpy(&got_count, w.hub + 8, 4);
    CHECK(got_count == 1, "gated close sent nothing");
    CHECK(ua::close(0x12345678, 0) == ua::Call::not_found, "close unregistered");
    put(w.g(uc::kMessageHubRva), 0, std::uint64_t{ 0 });
    CHECK(ua::close(kAppPhone, 0) == ua::Call::no_hub, "no hub: nothing sent");
    reset_world(w);
    put(w.g(uc::kRegistryRva), 0, std::uint64_t{ 0 });
    CHECK(ua::launch(kAppPhone, 0, r) == ua::Call::no_registry && ua::close(kAppPhone, 0) == ua::Call::no_registry, "no registry");
    reset_world(w);
    ua::unbind();
    CHECK(ua::launch(kAppPhone, 0, r) == ua::Call::unbound && ua::close(kAppPhone, 0) == ua::Call::unbound, "unbound calls");
    CHECK(ua::bind(w.img, g6rt::manifest::kSizeOfImage, "1.0.2.1").calls, "rebind");
    // last: a fault inside the game's code latches the calls off; reads go on
    std::memcpy(w.g(kDispatchRva), kDispatchFault, sizeof kDispatchFault);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    CHECK(ua::launch(kAppPhone, 0, r) == ua::Call::faulted, "fault caught");
    CHECK(ua::launch(kAppPhone, 0, r) == ua::Call::latched && ua::close(kAppPhone, 0) == ua::Call::latched, "latched");
    CHECK(info(kAppPhone).why == Why::ok, "reads after the latch");
}

// Readers on several threads while a writer rewrites the registry (counts, entry order, pointers): no crash, and
// every answer is one of the states the writer produced.
static void test_threads(World& w) {
    reset_world(w);
    std::atomic<bool> stop{ false };
    std::atomic<unsigned> reads{ 0 }, bad{ 0 };
    std::vector<std::thread> readers;
    for (int t = 0; t < 3; ++t)
        readers.emplace_back([&] {
            while (!stop.load()) {
                const ua::AppInfo i = info(kAppPhone);
                if (i.active && !(i.state == 0x11 || i.state == kAppPhone || i.state == 0)) bad.fetch_add(1);
                std::uint32_t ids[8];
                (void)ua::list(ids, 8);
                reads.fetch_add(1);
            }
        });
    // The writer runs until the readers have done enough reads (they may start late on a busy machine), at least 20000
    // rewrites, at most 10 s.
    const ULONGLONG t0 = GetTickCount64();
    for (int k = 0; k < 20000 || (reads.load() < 2000 && GetTickCount64() - t0 < 10000); ++k) {
        put(w.registry, uc::kRegCount, static_cast<std::uint16_t>(k % 5));
        set_app(w, w.phone, w.vt_generic, kAppPhone, static_cast<std::uint8_t>(k & 2), 0, 0,
                k & 4 ? std::vector<std::uint32_t>{ 0x11 } : std::vector<std::uint32_t>{});
        put(w.g(uc::kRegistryRva), 0, k % 7 == 0 ? std::uint64_t{ 0 } : addr(w.registry));
    }
    stop.store(true);
    for (auto& t : readers) t.join();
    CHECK(bad.load() == 0 && reads.load() >= 2000, "threads: %u bad answers in %u reads", bad.load(), reads.load());
}

int main() {
    World w;
    if (!build_world(w)) {
        std::printf("FAIL: could not build the fake image (VirtualAlloc %lu)\n", GetLastError());
        return 1;
    }
    test_pure();
    test_binding(w);
    test_reads(w);
    test_bad_pointers(w);
    test_threads(w);
    test_calls(w);   // last: it latches the calls off
    ua::unbind();
    CHECK(!info(kAppPhone).bound, "unbind");
    std::printf("ui_apps_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
