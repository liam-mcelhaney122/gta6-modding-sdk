#include "ui_apps.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "manifest_1_0_2_1.inc"
#include "ui_apps_consts.hpp"

namespace g6rt::uiapps {
namespace uc = g6rt::build::uiapp;
namespace m = g6rt::manifest;

namespace {

std::atomic<std::uintptr_t> g_base{0};
std::atomic<bool> g_calls{false};
std::atomic<bool> g_latched{false};

// ---------------------------------------------------------------- guarded reads (vehicle_state.cpp's pattern)
int read_filter(const EXCEPTION_POINTERS* ep, std::uintptr_t* guard_hit) noexcept {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == STATUS_GUARD_PAGE_VIOLATION) {
        if (ep->ExceptionRecord->NumberParameters >= 2)
            *guard_hit = static_cast<std::uintptr_t>(ep->ExceptionRecord->ExceptionInformation[1]);
        return EXCEPTION_EXECUTE_HANDLER;
    }
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) return EXCEPTION_EXECUTE_HANDLER;
    return EXCEPTION_CONTINUE_SEARCH;
}

// clang-cl (no /EHa) only catches a fault in a call made from the __try body: the copy is a separate, never-inlined
// function. Aligned 1/2/4/8-byte reads are one load.
template <class T>
__declspec(noinline) void load_one(void* out, std::uintptr_t src) {
    const T v = *reinterpret_cast<const volatile T*>(src);
    std::memcpy(out, &v, sizeof v);
}
__declspec(noinline) void copy_bytes(void* out, std::uint64_t addr, std::size_t n) {
    const std::uintptr_t src = static_cast<std::uintptr_t>(addr);
    if (n == 8 && (src & 7) == 0) return load_one<std::uint64_t>(out, src);
    if (n == 4 && (src & 3) == 0) return load_one<std::uint32_t>(out, src);
    if (n == 2 && (src & 1) == 0) return load_one<std::uint16_t>(out, src);
    const volatile std::uint8_t* s = reinterpret_cast<const volatile std::uint8_t*>(src);
    std::uint8_t* d = static_cast<std::uint8_t*>(out);
    for (std::size_t i = 0; i < n; ++i) d[i] = s[i];
}
bool copy_guarded(std::uint64_t addr, void* out, std::size_t n, std::uintptr_t* guard_hit) noexcept {
    __try {
        copy_bytes(out, addr, n);
        return true;
    } __except (read_filter(GetExceptionInformation(), guard_hit)) {
        return false;
    }
}
void rearm_guard(std::uintptr_t addr) noexcept {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof mbi) != sizeof mbi) return;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD)) return;
    DWORD old = 0;
    VirtualProtect(reinterpret_cast<void*>(addr), 1, mbi.Protect | PAGE_GUARD, &old);
}
bool read_bytes(std::uint64_t addr, void* out, std::size_t n) noexcept {
    std::uintptr_t guard_hit = 0;
    const bool ok = copy_guarded(addr, out, n, &guard_hit);
    if (guard_hit) rearm_guard(guard_hit);
    return ok;
}
template <class T>
bool rd(std::uint64_t addr, T& v) noexcept {
    return read_bytes(addr, &v, sizeof v);
}

// ---------------------------------------------------------------- registry walk
struct Registry {
    std::uint64_t entries = 0;
    std::uint32_t count = 0;
};

// Why::ok with the registry, or the reason there is none.
Why read_registry(std::uintptr_t base, Registry& r) noexcept {
    std::uint64_t reg = 0;
    if (!rd(static_cast<std::uint64_t>(base) + uc::kRegistryRva, reg)) return Why::bad_registry;
    if (reg == 0) return Why::no_registry;
    std::uint16_t count = 0;
    if (!pure::user_ptr(reg, 8) || !rd(reg + uc::kRegEntries, r.entries) || !rd(reg + uc::kRegCount, count))
        return Why::bad_registry;
    r.count = count;
    if (r.count > uc::kMaxEntries) return Why::bad_registry;
    if (r.count == 0) return Why::ok;
    if (!pure::user_ptr(r.entries, 8) ||
        !pure::range_in(r.entries, static_cast<std::uint64_t>(r.count) * uc::kEntrySize, 0x10000, 0x00007FFFFFFF0000ull))
        return Why::bad_registry;
    return Why::ok;
}

// The app object of `key` (0 when absent), as 0x14006e5d0's search.
Why find_app(const Registry& r, std::uint32_t key, std::uint64_t& app) noexcept {
    app = 0;
    std::uint32_t idx = 0;
    const auto key_at = [&](std::uint32_t i, std::uint32_t& k) noexcept {
        return rd(r.entries + static_cast<std::uint64_t>(i) * uc::kEntrySize + uc::kEntryKey, k);
    };
    if (!pure::lower_bound(r.count, key, key_at, idx)) return Why::bad_registry;
    if (idx >= r.count) return Why::not_registered;
    std::uint32_t k = 0;
    const std::uint64_t e = r.entries + static_cast<std::uint64_t>(idx) * uc::kEntrySize;
    if (!rd(e + uc::kEntryKey, k)) return Why::bad_registry;
    if (k != key) return Why::not_registered;
    if (!rd(e + uc::kEntryApp, app)) return Why::bad_registry;
    if (app == 0) return Why::not_registered;   // the game skips a null value the same way
    if (!pure::user_ptr(app, 8)) { app = 0; return Why::bad_app; }
    return Why::ok;
}

// The controller of `app` through the inline form only.
Why controller_of(std::uintptr_t base, std::uint64_t app, std::uint64_t& ctl) noexcept {
    std::uint64_t vt = 0, slot = 0;
    if (!rd(app, vt) || !pure::user_ptr(vt, 8) || !rd(vt + uc::kAppVtControllerSlot, slot)) return Why::bad_app;
    if (slot != static_cast<std::uint64_t>(base) + uc::kInlineControllerFnRva) return Why::unknown_layout;
    ctl = app + uc::kAppInlineController;
    return Why::ok;
}

bool rva_in_section(const char* name, std::uint32_t rva, std::uint32_t len) noexcept {
    for (const auto& s : m::kSections)
        if (std::strcmp(s.name, name) == 0 && pure::range_in(rva, len, s.rva, static_cast<std::uint64_t>(s.rva) + s.vsize))
            return true;
    return false;
}

bool check_pin(const std::uint8_t* base, const uc::Pin& p, char* why, std::size_t cap) noexcept {
    if (!rva_in_section(".text", p.rva, p.len)) {
        std::snprintf(why, cap, "pin '%s' at 0x%x is outside .text", p.name, p.rva);
        return false;
    }
    if (std::memcmp(base + p.rva, p.bytes, p.len) != 0) {
        std::snprintf(why, cap, "pin '%s' at 0x%x differs from build %s", p.name, p.rva, m::kGameBuild);
        return false;
    }
    return true;
}

std::int32_t disp_at(const std::uint8_t* p) noexcept {
    std::int32_t d = 0;
    std::memcpy(&d, p, 4);
    return d;
}

// Getters and branches against bytes laid out at their RVAs (`code(rva)` returns the byte pointer of an RVA).
template <class CodeAt>
int check_targets(CodeAt code, char* why, std::size_t cap) noexcept {
    int bad = 0;
    for (const auto& g : uc::kGetters) {
        const std::uint8_t* p = code(g.rva, uc::kGetterLen);
        if (!p || std::memcmp(p, uc::kGetterHead, 3) != 0 || p[7] != 0xC3 ||
            pure::rel_target(g.rva, uc::kGetterNext, disp_at(p + uc::kGetterDispOff)) != g.target_rva) {
            if (!bad++) std::snprintf(why, cap, "getter '%s' at 0x%x does not load 0x%x", g.name, g.rva, g.target_rva);
        }
    }
    for (int i = 0; i < 3; ++i) {
        const std::uint8_t* p = code(uc::kActiveOfAppRva, uc::kActiveLeaNext[i]);
        if (!p || pure::rel_target(uc::kActiveOfAppRva, uc::kActiveLeaNext[i], disp_at(p + uc::kActiveLeaDisp[i])) !=
                      uc::kInlineControllerFnRva) {
            if (!bad++) std::snprintf(why, cap, "active-of-app compare %d does not name 0x%x", i, uc::kInlineControllerFnRva);
        }
    }
    for (const auto& b : uc::kBranches) {
        const std::uint8_t* p = code(b.site_rva, b.next_off);
        if (!p || pure::rel_target(b.site_rva, b.next_off, disp_at(p + b.disp_off)) != b.target_rva) {
            if (!bad++) std::snprintf(why, cap, "branch '%s' does not reach 0x%x", b.name, b.target_rva);
        }
    }
    return bad;
}

// SEH around the game's functions: a fault latches the calls off (a lock the game held may stay held; the log says so).
int call_filter(unsigned code) noexcept {
    return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER
                                                                                  : EXCEPTION_CONTINUE_SEARCH;
}
using LaunchFn = std::int32_t (*)(std::uint32_t app, std::uint32_t arg);
using CloseFn = void (*)(std::uint32_t app, std::uint32_t flag);
__declspec(noinline) std::int32_t do_launch(LaunchFn fn, std::uint32_t app, std::uint32_t arg) { return fn(app, arg); }
__declspec(noinline) void do_close(CloseFn fn, std::uint32_t app, std::uint32_t flag) { fn(app, flag); }
bool guarded_launch(LaunchFn fn, std::uint32_t app, std::uint32_t arg, std::int32_t& out) noexcept {
    __try {
        out = do_launch(fn, app, arg);
        return true;
    } __except (call_filter(GetExceptionCode())) {
        return false;
    }
}
bool guarded_close(CloseFn fn, std::uint32_t app, std::uint32_t flag) noexcept {
    __try {
        do_close(fn, app, flag);
        return true;
    } __except (call_filter(GetExceptionCode())) {
        return false;
    }
}

} // namespace

// ---------------------------------------------------------------- pure
namespace pure {

bool user_ptr(std::uint64_t p, std::uint64_t align) noexcept {
    return p >= 0x10000 && p < 0x00007FFFFFFF0000ull && (p & (align - 1)) == 0;
}
bool range_in(std::uint64_t p, std::uint64_t n, std::uint64_t lo, std::uint64_t hi) noexcept {
    return p >= lo && p <= hi && n <= hi - p;
}
bool active_decision(std::uint8_t phase) noexcept { return phase == uc::kPhaseActive; }
bool running_decision(std::uint8_t phase, std::uint16_t blocker, std::uint32_t flags) noexcept {
    if (phase != uc::kPhaseActive || blocker != 0) return false;
    return !(flags & uc::kFlagBit0) || (flags & uc::kFlagBit1);
}
std::uint32_t state_decision(std::int32_t depth, bool top_ok, std::uint32_t top_state, std::uint32_t default_state) noexcept {
    if (depth == 0) return default_state;
    return top_ok ? top_state : 0;
}
std::uint32_t rel_target(std::uint32_t site_rva, std::uint32_t next_off, std::int32_t disp) noexcept {
    return static_cast<std::uint32_t>(static_cast<std::int64_t>(site_rva) + next_off + disp);
}

int consts_self_check(char* why, std::size_t cap) noexcept {
    // Lay the pinned functions out by RVA: a branch's bytes come from the pin that holds its site.
    const auto code = [](std::uint32_t rva, std::uint32_t need) noexcept -> const std::uint8_t* {
        for (const auto& p : uc::kReadPins)
            if (p.rva == rva && need <= p.len) return p.bytes;
        for (const auto& p : uc::kCallPins)
            if (p.rva == rva && need <= p.len) return p.bytes;
        return nullptr;
    };
    if (why && cap) why[0] = 0;
    int bad = 0;
    for (const auto& b : uc::kBranches) {
        const std::uint8_t* p = code(b.site_rva, b.next_off);
        if (!p || rel_target(b.site_rva, b.next_off, disp_at(p + b.disp_off)) != b.target_rva) {
            if (!bad++ && why) std::snprintf(why, cap, "branch '%s' does not reach 0x%x", b.name, b.target_rva);
        }
    }
    for (int i = 0; i < 3; ++i) {
        const std::uint8_t* p = code(uc::kActiveOfAppRva, uc::kActiveLeaNext[i]);
        if (!p || rel_target(uc::kActiveOfAppRva, uc::kActiveLeaNext[i], disp_at(p + uc::kActiveLeaDisp[i])) !=
                      uc::kInlineControllerFnRva) {
            if (!bad++ && why) std::snprintf(why, cap, "active-of-app compare %d does not name 0x%x", i, uc::kInlineControllerFnRva);
        }
    }
    return bad;
}

} // namespace pure

// ---------------------------------------------------------------- binding
BindResult bind(const std::uint8_t* base, std::size_t size, const char* accepted_build) noexcept {
    BindResult r;
    g_base.store(0, std::memory_order_release);
    g_calls.store(false, std::memory_order_release);
    if (!base || !accepted_build || std::strcmp(accepted_build, m::kGameBuild) != 0 || size != m::kSizeOfImage) {
        std::snprintf(r.why, sizeof r.why, "not build %s or SizeOfImage differs", m::kGameBuild);
        return r;
    }
    if (!pure::user_ptr(reinterpret_cast<std::uintptr_t>(base), 0x10000)) {
        std::snprintf(r.why, sizeof r.why, "image base not plausible");
        return r;
    }
    if (!rva_in_section(".data", uc::kRegistryRva, 8) || !rva_in_section(".data", uc::kMessageHubRva, 8)) {
        std::snprintf(r.why, sizeof r.why, "a global lies outside .data");
        return r;
    }
    for (const auto& p : uc::kReadPins)
        if (!check_pin(base, p, r.why, sizeof r.why)) return r;
    const auto code = [base](std::uint32_t rva, std::uint32_t need) noexcept -> const std::uint8_t* {
        return rva_in_section(".text", rva, need) ? base + rva : nullptr;
    };
    if (check_targets(code, r.why, sizeof r.why) != 0) return r;
    r.reads = true;
    g_base.store(reinterpret_cast<std::uintptr_t>(base), std::memory_order_release);
    for (const auto& p : uc::kCallPins)
        if (!check_pin(base, p, r.why, sizeof r.why)) return r;
    r.calls = true;
    g_calls.store(true, std::memory_order_release);
    return r;
}

void unbind() noexcept {
    g_calls.store(false, std::memory_order_release);
    g_base.store(0, std::memory_order_release);
}
bool bound() noexcept { return g_base.load(std::memory_order_acquire) != 0; }
bool calls_bound() noexcept { return bound() && g_calls.load(std::memory_order_acquire); }

// ---------------------------------------------------------------- reads
void read(std::uint32_t app, AppInfo& out) noexcept {
    out = AppInfo{};
    out.app = app;
    const std::uintptr_t base = g_base.load(std::memory_order_acquire);
    if (!base) return;
    out.bound = true;
    Registry reg;
    out.why = read_registry(base, reg);
    if (out.why != Why::ok) return;
    std::uint64_t obj = 0;
    out.why = find_app(reg, app, obj);
    if (out.why != Why::ok) return;
    out.registered = true;
    std::uint64_t ctl = 0;
    out.why = controller_of(base, obj, ctl);
    if (out.why != Why::ok) return;
    if (!rd(ctl + uc::kCtlPhase, out.phase) || !rd(ctl + uc::kCtlBlocker, out.blocker) || !rd(ctl + uc::kCtlFlags, out.flags)) {
        out.why = Why::bad_app;
        return;
    }
    out.active = pure::active_decision(out.phase);
    out.running = pure::running_decision(out.phase, out.blocker, out.flags);
    // State: as 0x142307af0 -> 0x142307b30 -> 0x14131c350. A null stack pointer would fault in the game; here it is
    // a bad read (state 0), while active / running stand.
    std::uint64_t stack = 0, items = 0, top = 0;
    std::int32_t depth = 0;
    std::uint32_t def = 0, top_state = 0;
    if (!rd(ctl + uc::kCtlStateStack, stack) || !rd(ctl + uc::kCtlDefaultState, def) || !pure::user_ptr(stack, 4) ||
        !rd(stack + uc::kStackCount, depth) || depth < 0 || static_cast<std::uint32_t>(depth) > uc::kMaxStackDepth) {
        out.why = Why::bad_app;
        return;
    }
    out.stack_depth = static_cast<std::uint32_t>(depth);
    bool top_ok = false;
    if (depth > 0)
        top_ok = rd(stack + uc::kStackItems, items) && pure::user_ptr(items, 8) &&
                 rd(items + static_cast<std::uint64_t>(depth - 1) * 8, top) && pure::user_ptr(top, 4) &&
                 rd(top + uc::kItemState, top_state);
    out.state = pure::state_decision(depth, top_ok, top_state, def);
    if (depth > 0 && !top_ok) out.why = Why::bad_app;
}

std::uint32_t list(std::uint32_t* out, std::uint32_t cap) noexcept {
    const std::uintptr_t base = g_base.load(std::memory_order_acquire);
    if (!base) return 0;
    Registry reg;
    if (read_registry(base, reg) != Why::ok) return 0;
    for (std::uint32_t i = 0; i < reg.count && i < cap && out; ++i) {
        std::uint32_t k = 0;
        if (!rd(reg.entries + static_cast<std::uint64_t>(i) * uc::kEntrySize + uc::kEntryKey, k)) return 0;
        out[i] = k;
    }
    return reg.count;
}

// ---------------------------------------------------------------- calls
Call launch(std::uint32_t app, std::uint32_t entry_point, std::int32_t& result) noexcept {
    result = 0;
    if (!calls_bound()) return Call::unbound;
    if (g_latched.load(std::memory_order_acquire)) return Call::latched;
    const std::uintptr_t base = g_base.load(std::memory_order_acquire);
    Registry reg;
    const Why w = read_registry(base, reg);
    if (w == Why::no_registry) return Call::no_registry;
    if (w != Why::ok) return Call::no_registry;
    std::uint64_t obj = 0;
    if (find_app(reg, app, obj) != Why::ok) return Call::not_found;
    const auto fn = reinterpret_cast<LaunchFn>(base + uc::kLaunchFnRva);
    if (!guarded_launch(fn, app, entry_point, result)) {
        g_latched.store(true, std::memory_order_release);
        return Call::faulted;
    }
    return Call::ok;
}

Call close(std::uint32_t app, std::int32_t flag) noexcept {
    if (!calls_bound()) return Call::unbound;
    if (flag != 0 && !uc::kCloseFlagGateOn) return Call::gated;
    if (g_latched.load(std::memory_order_acquire)) return Call::latched;
    const std::uintptr_t base = g_base.load(std::memory_order_acquire);
    Registry reg;
    if (read_registry(base, reg) != Why::ok) return Call::no_registry;   // the builtin 0x1444d0b30 checks it too
    std::uint64_t obj = 0;
    if (find_app(reg, app, obj) != Why::ok) return Call::not_found;
    std::uint64_t hub = 0;
    if (!rd(static_cast<std::uint64_t>(base) + uc::kMessageHubRva, hub) || !pure::user_ptr(hub, 8)) return Call::no_hub;
    const auto fn = reinterpret_cast<CloseFn>(base + uc::kCloseFnRva);
    if (!guarded_close(fn, app, flag != 0 ? 1u : 0u)) {
        g_latched.store(true, std::memory_order_release);
        return Call::faulted;
    }
    return Call::ok;
}

} // namespace g6rt::uiapps
