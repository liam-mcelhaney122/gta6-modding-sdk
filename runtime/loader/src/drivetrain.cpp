#include "drivetrain.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

#include "drivetrain_consts.hpp"
#include "hook.hpp"
#include "log.hpp"
#include "pattern_scan.hpp"

#define DTLOG(lvl, ...) ::g6rt::log::write(::g6rt::log::Level::lvl, "drivetrain", __VA_ARGS__)

namespace g6rt::drivetrain {
namespace bd = g6rt::build::dt;

namespace {

void say(char* out, std::size_t cap, const char* fmt, ...) noexcept {
    if (!out || !cap) return;
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(out, cap, fmt, ap);
    va_end(ap);
}

template <class T>
T rd(const std::uint8_t* p, std::uint32_t off) noexcept {
    T v;
    std::memcpy(&v, p + off, sizeof v);
    return v;
}
template <class T>
void wr(std::uint8_t* p, std::uint32_t off, T v) noexcept {
    std::memcpy(p + off, &v, sizeof v);
}
float f32(std::uint64_t slot) noexcept {   // a float passed in a stack slot (low 4 bytes)
    float f;
    const std::uint32_t lo = static_cast<std::uint32_t>(slot);
    std::memcpy(&f, &lo, 4);
    return f;
}
bool plausible(std::uint64_t p) noexcept { return p >= 0x10000 && p < 0x7FFFFFFFFFFFull && (p & 7) == 0; }

// ---------------------------------------------------------------- state
using PrestepFn = void (*)(void*, float, float, std::uint32_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
using ThrottleFn = void (*)(void*, float*, float, std::uint32_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
using ClutchFn = void (*)(void*, float, float, float, std::uint64_t);
using UpshiftFn = bool (*)(void*, float, float, float, std::uint64_t, std::uint64_t);

TargetTable g_table;
Sites g_sites;
VehicleSource* g_source = nullptr;
Config g_cfg;
std::atomic<bool> g_running{ false };    // module published (reads/targets accepted)
std::atomic<bool> g_apply{ false };      // hooks apply targets (cleared at the end of stop and on a fault)
std::atomic<std::uint32_t> g_hook_state{ static_cast<std::uint32_t>(HookState::off) };
SRWLOCK g_hook_lock = SRWLOCK_INIT;      // install / remove
SRWLOCK g_api_lock = SRWLOCK_INIT;       // start / stop against the script-side calls
char g_hook_error[200] = {};

PrestepFn g_orig_prestep = nullptr;
ThrottleFn g_orig_throttle = nullptr;
ClutchFn g_orig_clutch = nullptr;
UpshiftFn g_orig_upshift = nullptr;
// Never deleted once created: a thread may still return through a trampoline (the runtime DLL is pinned).
hook::InlineHook* g_hooks[4] = {};
enum { kHPrestep = 0, kHThrottle = 1, kHClutch = 2, kHUpshift = 3 };

EdgeLatch g_full;                        // "target table full": logged when it starts and when it ends
std::atomic<std::uint32_t> g_full_events{ 0 };

struct Counters {
    std::atomic<std::uint64_t> prestep{ 0 }, throttle{ 0 }, clutch{ 0 }, upshift{ 0 };
    std::atomic<std::uint64_t> gear{ 0 }, clutch_applied{ 0 }, throttle_applied{ 0 }, engine{ 0 }, shift{ 0 };
    std::atomic<std::uint64_t> blocked{ 0 }, unmatched{ 0 }, owner{ 0 };
    std::atomic<std::uint32_t> faults{ 0 };
} g_n;

std::uint64_t now_ms() noexcept { return g_cfg.now_ms ? g_cfg.now_ms() : GetTickCount64(); }
void bump(std::atomic<std::uint64_t>& c) noexcept { c.fetch_add(1, std::memory_order_relaxed); }

void fault(const char* where, unsigned long code) noexcept {
    g_apply.store(false, std::memory_order_release);   // pass-through from now on
    if (g_n.faults.fetch_add(1) == 0)
        DTLOG(error, "exception 0x%08lX in the %s hook; targets are no longer applied (pass-through)", code, where);
}

// ---------------------------------------------------------------- physics side
// Snapshot of a slot's targets; keeps the last consistent copy when every read overlapped a write.
std::uint32_t snapshot(Slot* s, TargetValues& v, std::uint64_t now) noexcept {
    if (s->targets.read(v)) { s->phys.last = v; s->phys.have_last = true; }
    else if (s->phys.have_last) v = s->phys.last;
    else return 0;
    return live_bits(v, now);
}
// The slot's vehicle still owns this component object.
bool owner_ok(const Slot* s, const std::uint8_t* tx) noexcept {
    const std::uint64_t owner = rd<std::uint64_t>(tx, bd::kTxOwner);
    if (owner != s->entity.load(std::memory_order_relaxed) || !plausible(owner)) return false;
    return rd<std::uint32_t>(reinterpret_cast<const std::uint8_t*>(owner), bd::kEntityId) == s->entity_id.load(std::memory_order_relaxed);
}
Slot* enter_checked(std::uint8_t* tx) noexcept {
    if (!tx) return nullptr;
    Slot* s = g_table.enter(reinterpret_cast<std::uint64_t>(tx));
    if (!s) { bump(g_n.unmatched); return nullptr; }
    if (!owner_ok(s, tx)) { bump(g_n.owner); TargetTable::leave(s); return nullptr; }
    return s;
}

// Clutch mode: forced to 1 while a clutch target lives, the original restored once it lapsed.
void apply_clutch_mode(Slot* s, std::uint8_t* tx, std::uint32_t live) noexcept {
    PhysState& p = s->phys;
    if (live & kClutch) {
        if (!p.mode_saved) {
            p.saved_mode = rd<std::int32_t>(tx, bd::kTxClutchMode);
            p.mode_saved = true;
            s->pending.fetch_or(kPendMode, std::memory_order_release);
        }
        wr<std::int32_t>(tx, bd::kTxClutchMode, 1);
    } else if (p.mode_saved) {
        wr<std::int32_t>(tx, bd::kTxClutchMode, p.saved_mode);
        p.mode_saved = false;
        s->pending.fetch_and(~kPendMode, std::memory_order_release);
    }
}

// Before the original pre-step: gear pin, clutch mode, shift timer.
void prestep_pre(std::uint8_t* tx, float dt) noexcept {
    Slot* s = enter_checked(tx);
    if (!s) return;
    const std::uint64_t now = now_ms();
    s->last_physics_ms.store(now, std::memory_order_relaxed);
    TargetValues v;
    const std::uint32_t live = snapshot(s, v, now);
    PhysState& p = s->phys;
    p.veh_omega_fresh = false;

    // Gear pin: per substep on the physics thread, before the gearbox clamp (0x14519a547) of this substep reads
    // [dc, d8]. The pair is never seen half-written by the clamp, and a script that changes the limits is overridden
    // within one substep.
    if (live & kGear) {
        const std::int32_t n = rd<std::int32_t>(tx, bd::kTxGearCount);
        if (v.gear_index >= 0 && v.gear_index < n) {
            if (!p.limits_saved) {
                p.saved_max = rd<std::int32_t>(tx, bd::kTxMaxGear);
                p.saved_min = rd<std::int32_t>(tx, bd::kTxMinGear);
                p.limits_saved = true;
                s->pending.fetch_or(kPendLimits, std::memory_order_release);
            }
            wr<std::int32_t>(tx, bd::kTxMaxGear, v.gear_index);
            wr<std::int32_t>(tx, bd::kTxMinGear, v.gear_index);
            bump(g_n.gear);
        }
    } else if (p.limits_saved) {
        wr<std::int32_t>(tx, bd::kTxMaxGear, p.saved_max);
        wr<std::int32_t>(tx, bd::kTxMinGear, p.saved_min);
        p.limits_saved = false;
        s->pending.fetch_and(~kPendLimits, std::memory_order_release);
    }

    // The coupling of this substep must see mode 1 even when the clutch function is skipped (no driven wheel in
    // contact: 0x14519b58c jle 0x14519bbdd skips the throttle and clutch calls).
    apply_clutch_mode(s, tx, live);

    const std::int32_t c4 = rd<std::int32_t>(tx, bd::kTxGear), cc = rd<std::int32_t>(tx, bd::kTxTargetGear);
    if ((live & kShiftTime) && c4 != cc && std::isfinite(dt) && dt >= 0.0f && dt < 1.0f) {
        if (!p.shifting) { p.shifting = true; p.shift_elapsed = 0.0f; }
        p.shift_elapsed += dt;
        wr<float>(tx, bd::kTxShiftTimer, shift_timer_value(p.shift_elapsed, v.shift_time_s, bd::kShiftEngageNow));
        bump(g_n.shift);
    } else if (c4 == cc || !(live & kShiftTime)) {
        p.shifting = false;
    }
    TargetTable::leave(s);
}

// After the original pre-step: engine speed target while the clutch is open.
void prestep_post(std::uint8_t* tx, std::uint8_t* eng) noexcept {
    Slot* s = enter_checked(tx);
    if (!s) return;
    const std::uint64_t now = now_ms();
    TargetValues v;
    const std::uint32_t live = snapshot(s, v, now);
    if ((live & kEngine) && eng &&
        clutch_is_open(rd<std::int32_t>(tx, bd::kTxClutchMode), rd<float>(tx, bd::kTxClutchEngage))) {
        float target = NAN;
        if (v.engine_mode == static_cast<std::uint32_t>(EngineMode::absolute)) {
            target = v.engine_rad_s;
        } else if (s->phys.veh_omega_fresh) {
            const std::int32_t n = rd<std::int32_t>(tx, bd::kTxGearCount);
            const std::uint64_t ratios = rd<std::uint64_t>(tx, bd::kTxRatios);
            if (v.engine_match_index >= 0 && v.engine_match_index < n && plausible(ratios)) {
                const float wheel = wheel_omega_from_engine_side(s->phys.veh_omega, rd<float>(tx, bd::kTxOverallRatio));
                const float ratio = rd<float>(reinterpret_cast<const std::uint8_t*>(ratios), static_cast<std::uint32_t>(v.engine_match_index) * 4u);
                target = rev_match_omega(wheel, ratio, rd<float>(tx, bd::kTxFinalDrive)) + v.engine_offset_rad_s;
            }
        }
        const float limit = rd<float>(eng, bd::kEngLimitFactor) * rd<float>(eng, bd::kEngMaxOmega);
        target = clamp_engine_omega(target, rd<float>(eng, bd::kEngIdleOmega), limit);
        if (std::isfinite(target)) { wr<float>(eng, bd::kEngOmega, target); bump(g_n.engine); }
    }
    TargetTable::leave(s);
}

// After the original throttle shaping: compose, reverse clamp, limiter bounce; capture the engine-side speed.
void throttle_post(std::uint8_t* tx, float* thr, float omega, float veh_omega) noexcept {
    Slot* s = enter_checked(tx);
    if (!s) return;
    const std::uint64_t now = now_ms();
    TargetValues v;
    const std::uint32_t live = snapshot(s, v, now);
    PhysState& p = s->phys;
    p.veh_omega = veh_omega;
    p.veh_omega_fresh = std::isfinite(veh_omega);
    if (thr && (live & (kThrottle | kReverseClamp | kLimiter))) {
        float t = *thr;
        if (live & kThrottle)
            t = compose_throttle(t, static_cast<ThrottleMode>(v.throttle_mode), v.throttle_value, v.throttle_min, v.throttle_max);
        if (live & kReverseClamp)
            t = reverse_clamp(t, rd<std::int32_t>(tx, bd::kTxGear), rd<std::int32_t>(tx, bd::kTxReverseIndex),
                              static_cast<ReverseClamp>(v.reverse_clamp));
        if ((live & kLimiter) && limiter_step(p.bounce, omega, v.limiter_rad_s, v.limiter_band_rad_s)) t = 0.0f;
        *thr = t;
        bump(g_n.throttle_applied);
    }
    if (!(live & kLimiter)) p.bounce.cut = false;
    TargetTable::leave(s);
}

// Before the original stick/slip test: clutch engagement.
void clutch_pre(std::uint8_t* tx) noexcept {
    Slot* s = enter_checked(tx);
    if (!s) return;
    const std::uint64_t now = now_ms();
    TargetValues v;
    const std::uint32_t live = snapshot(s, v, now);
    apply_clutch_mode(s, tx, live);
    if (live & kClutch) {
        float e = std::isfinite(v.clutch) ? v.clutch : 1.0f;
        e = e < 0.0f ? 0.0f : (e > 1.0f ? 1.0f : e);
        wr<float>(tx, bd::kTxClutchPos, e);
        wr<float>(tx, bd::kTxClutchEngage, e);
        wr<float>(tx, bd::kTxClutchTarget, e);
        bump(g_n.clutch_applied);
    }
    TargetTable::leave(s);
}

// true: block this instant upshift (a gear target is live).
bool upshift_blocked(std::uint8_t* tx) noexcept {
    Slot* s = enter_checked(tx);
    if (!s) return false;
    TargetValues v;
    const bool block = (snapshot(s, v, now_ms()) & kGear) != 0;
    TargetTable::leave(s);
    return block;
}

// SEH wrappers: a fault in our own reads or writes turns the module off; the game's function still runs (outside).
void prestep_pre_seh(void* ctx, float dt, std::uint8_t** tx_out, std::uint8_t** eng_out) noexcept {
    __try {
        const auto* c = static_cast<const std::uint8_t*>(ctx);
        const std::uint64_t veh = rd<std::uint64_t>(c, bd::kCtxVehData);
        if (!plausible(veh)) return;
        const std::uint64_t tx = rd<std::uint64_t>(reinterpret_cast<const std::uint8_t*>(veh), bd::kVehDataTx);
        const std::uint64_t eng = rd<std::uint64_t>(reinterpret_cast<const std::uint8_t*>(veh), bd::kVehDataEng);
        if (!plausible(tx)) return;
        *tx_out = reinterpret_cast<std::uint8_t*>(tx);
        *eng_out = plausible(eng) ? reinterpret_cast<std::uint8_t*>(eng) : nullptr;
        prestep_pre(*tx_out, dt);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *tx_out = nullptr;
        fault("pre-step (before)", GetExceptionCode());
    }
}
void prestep_post_seh(std::uint8_t* tx, std::uint8_t* eng) noexcept {
    __try { prestep_post(tx, eng); } __except (EXCEPTION_EXECUTE_HANDLER) { fault("pre-step (after)", GetExceptionCode()); }
}
void throttle_post_seh(std::uint8_t* tx, float* thr, float omega, float veh) noexcept {
    __try { throttle_post(tx, thr, omega, veh); } __except (EXCEPTION_EXECUTE_HANDLER) { fault("throttle", GetExceptionCode()); }
}
void clutch_pre_seh(std::uint8_t* tx) noexcept {
    __try { clutch_pre(tx); } __except (EXCEPTION_EXECUTE_HANDLER) { fault("clutch", GetExceptionCode()); }
}
bool upshift_blocked_seh(std::uint8_t* tx) noexcept {
    __try { return upshift_blocked(tx); } __except (EXCEPTION_EXECUTE_HANDLER) { fault("instant upshift", GetExceptionCode()); return false; }
}

bool applying() noexcept { return g_apply.load(std::memory_order_acquire) && g_table.live_slots() != 0; }

// ---------------------------------------------------------------- detours (prototypes: drivetrain_consts.hpp)
// Stack arguments are forwarded as whole 8-byte slots; register floats as float (the callees use scalar lanes only).
void detour_prestep(void* ctx, float input, float brake, std::uint32_t flag, std::uint64_t a5, std::uint64_t a6,
                    std::uint64_t a7, std::uint64_t a8, std::uint64_t a9) {
    if (!applying()) { g_orig_prestep(ctx, input, brake, flag, a5, a6, a7, a8, a9); return; }
    bump(g_n.prestep);
    std::uint8_t* tx = nullptr;
    std::uint8_t* eng = nullptr;
    prestep_pre_seh(ctx, f32(a9), &tx, &eng);
    g_orig_prestep(ctx, input, brake, flag, a5, a6, a7, a8, a9);
    if (tx && g_apply.load(std::memory_order_acquire)) prestep_post_seh(tx, eng);
}
void detour_throttle(void* tx, float* thr, float brake, std::uint32_t flag, std::uint64_t omega, std::uint64_t veh,
                     std::uint64_t air, std::uint64_t norm, std::uint64_t dt) {
    g_orig_throttle(tx, thr, brake, flag, omega, veh, air, norm, dt);
    if (!applying()) return;
    bump(g_n.throttle);
    throttle_post_seh(static_cast<std::uint8_t*>(tx), thr, f32(omega), f32(veh));
}
void detour_clutch(void* tx, float a, float b, float c, std::uint64_t d) {
    if (applying()) {
        bump(g_n.clutch);
        clutch_pre_seh(static_cast<std::uint8_t*>(tx));
    }
    g_orig_clutch(tx, a, b, c, d);
}
bool detour_upshift(void* tx, float a, float b, float c, std::uint64_t d, std::uint64_t e) {
    if (applying()) {
        bump(g_n.upshift);
        if (upshift_blocked_seh(static_cast<std::uint8_t*>(tx))) {
            bump(g_n.blocked);
            return false;   // == the function's own "gate closed" result (0x14519b0f4), no stores
        }
    }
    return g_orig_upshift(tx, a, b, c, d, e);
}

// ---------------------------------------------------------------- hooks: install / remove
bool hook_enabled(int i) noexcept {
    switch (i) {
    case kHPrestep: return g_cfg.hook_prestep;
    case kHThrottle: return g_cfg.hook_throttle;
    case kHClutch: return g_cfg.hook_clutch;
    case kHUpshift: return g_cfg.hook_upshift;
    default: return false;
    }
}
const char* const kHookNames[4] = { "pre-step 0x14519b420", "throttle 0x14519da80", "clutch 0x14519c6a0", "instant upshift 0x14519b080" };

bool install_locked(char* err, std::size_t cap) noexcept {
    void* const targets[4] = { g_sites.prestep, g_sites.throttle, g_sites.clutch, g_sites.upshift };
    void* const detours[4] = { reinterpret_cast<void*>(&detour_prestep), reinterpret_cast<void*>(&detour_throttle),
                               reinterpret_cast<void*>(&detour_clutch), reinterpret_cast<void*>(&detour_upshift) };
    char e[256];
    // 1. prepare every enabled hook (no byte of the game changes)
    for (int i = 0; i < 4; ++i) {
        if (!hook_enabled(i) || g_hooks[i]) continue;
        auto* h = new (std::nothrow) hook::InlineHook();
        if (!h) { say(err, cap, "%s: out of memory", kHookNames[i]); return false; }
        hook::Options opt;
        if (!h->create(targets[i], detours[i], opt, e, sizeof e)) {
            say(err, cap, "%s: %s", kHookNames[i], e);
            delete h;   // never enabled: nothing can be inside it
            return false;
        }
        switch (i) {
        case kHPrestep: g_orig_prestep = reinterpret_cast<PrestepFn>(h->original()); break;
        case kHThrottle: g_orig_throttle = reinterpret_cast<ThrottleFn>(h->original()); break;
        case kHClutch: g_orig_clutch = reinterpret_cast<ClutchFn>(h->original()); break;
        default: g_orig_upshift = reinterpret_cast<UpshiftFn>(h->original()); break;
        }
        g_hooks[i] = h;
    }
    // 2. publish them one by one; on any failure unpublish the ones this call published, in reverse
    int done[4];
    int nd = 0;
    for (int i = 0; i < 4; ++i) {
        if (!hook_enabled(i) || !g_hooks[i] || g_hooks[i]->enabled()) continue;
        if (!g_hooks[i]->enable(e, sizeof e)) {
            say(err, cap, "%s: %s", kHookNames[i], e);
            for (int k = nd - 1; k >= 0; --k) {
                char e2[256];
                if (!g_hooks[done[k]]->disable(e2, sizeof e2))
                    DTLOG(error, "rollback: %s could not be removed (%s); it stays as a pass-through", kHookNames[done[k]], e2);
            }
            return false;
        }
        done[nd++] = i;
        DTLOG(info, "%s hooked (%s, %zu bytes relocated, %u thread(s) suspended, %u attempt(s), %u ms)", kHookNames[i],
              g_hooks[i]->kind() == hook::PatchKind::rel32_via_relay ? "rel32" : "abs14", g_hooks[i]->stolen(),
              g_hooks[i]->last_freeze().threads, g_hooks[i]->last_freeze().attempts, g_hooks[i]->last_freeze().elapsed_ms);
    }
    return true;
}

void remove_locked(const char* why) noexcept {
    for (int i = 3; i >= 0; --i) {
        if (!g_hooks[i] || !g_hooks[i]->enabled()) continue;
        char e[256];
        if (g_hooks[i]->disable(e, sizeof e)) DTLOG(info, "%s removed (%s); trampoline kept", kHookNames[i], why);
        else DTLOG(error, "%s NOT removed (%s): %s; it stays as a pass-through", kHookNames[i], why, e);
    }
}

void do_install() noexcept {
    AcquireSRWLockExclusive(&g_hook_lock);
    if (g_hook_state.load() == static_cast<std::uint32_t>(HookState::pending) && g_running.load()) {
        g_hook_state.store(static_cast<std::uint32_t>(HookState::installing));
        char err[200] = {};
        const ULONGLONG t0 = GetTickCount64();
        if (install_locked(err, sizeof err)) {
            g_hook_state.store(static_cast<std::uint32_t>(HookState::live));
            DTLOG(info, "hooks live (%llu ms)", static_cast<unsigned long long>(GetTickCount64() - t0));
        } else {
            std::snprintf(g_hook_error, sizeof g_hook_error, "%s", err);
            g_hook_state.store(static_cast<std::uint32_t>(HookState::failed));
            DTLOG(error, "hooks NOT installed: %s; targets are refused", err);
        }
    }
    ReleaseSRWLockExclusive(&g_hook_lock);
}
DWORD WINAPI install_worker(void*) {
    do_install();
    return 0;
}
// First use: queue the install (a worker freezes the process's threads for each patch; the script tick does not wait).
void ensure_hooks() noexcept {
    std::uint32_t off = static_cast<std::uint32_t>(HookState::off);
    std::uint32_t removed = static_cast<std::uint32_t>(HookState::removed);
    if (!g_hook_state.compare_exchange_strong(off, static_cast<std::uint32_t>(HookState::pending)) &&
        !g_hook_state.compare_exchange_strong(removed, static_cast<std::uint32_t>(HookState::pending)))
        return;
    if (g_cfg.install_sync) { do_install(); return; }
    HANDLE t = CreateThread(nullptr, 0, &install_worker, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    else {
        g_hook_state.store(static_cast<std::uint32_t>(HookState::failed));
        std::snprintf(g_hook_error, sizeof g_hook_error, "CreateThread failed (%lu)", GetLastError());
        DTLOG(error, "hook worker not started: %s", g_hook_error);
    }
}

// ---------------------------------------------------------------- script side
struct Resolved {
    VehicleKey key{};
    ObjectRefs refs{};
    std::uint32_t engine_count = 0;
};

const std::uint8_t* component_impl(const Sites& s, const std::uint8_t* entity, std::uint32_t column) noexcept {
    const std::uint32_t id = rd<std::uint32_t>(entity, bd::kEntityId);
    if ((id & bd::kIdKindMask) != bd::kIdKindVehicleComp) return nullptr;
    const std::uint32_t stride = *s.row_stride;
    const std::uint16_t* idx = *s.index_table;
    const std::uint8_t* table = *s.column_table;
    if (stride == 0 || stride > 0x1000 || !plausible(reinterpret_cast<std::uint64_t>(idx) & ~7ull) || !plausible(reinterpret_cast<std::uint64_t>(table)))
        return nullptr;
    const std::uint64_t at = static_cast<std::uint64_t>(id & bd::kIdRowMask) * stride + column;
    const std::uint16_t slot = idx[at];
    if (slot == bd::kNoSlot) return nullptr;
    const std::uint64_t base = rd<std::uint64_t>(table, column * 0x10);
    const std::uint64_t es = rd<std::uint64_t>(table, column * 0x10 + 8);
    const std::uint64_t p = base + slot * es;
    return plausible(base) && es != 0 && es < 0x100000 ? reinterpret_cast<const std::uint8_t*>(p) : nullptr;
}

// entity -> tx, engine 0. Returns a G6 status; guarded by the caller.
int resolve_objects_impl(const void* entity, Resolved& r) noexcept {
    const auto e = reinterpret_cast<std::uint64_t>(entity);
    if (!plausible(e)) return G6_E_INVALID_ARG;
    const std::uint8_t* col10 = component_impl(g_sites, static_cast<const std::uint8_t*>(entity), bd::kColTx);
    if (!col10) return G6_E_INVALID_ARG;   // not a vehicle with a drivetrain
    const std::uint64_t tx = reinterpret_cast<std::uint64_t>(col10) + bd::kTxFromCol10;
    if (!plausible(tx) || rd<std::uint64_t>(reinterpret_cast<const std::uint8_t*>(tx), bd::kTxOwner) != e) return G6_E_INVALID_ARG;
    r.refs.tx = tx;
    r.refs.entity = e;
    r.refs.entity_id = rd<std::uint32_t>(static_cast<const std::uint8_t*>(entity), bd::kEntityId);
    const std::uint8_t* col12 = component_impl(g_sites, static_cast<const std::uint8_t*>(entity), bd::kColEngine);
    if (col12) {
        const std::uint32_t n = rd<std::uint32_t>(col12, bd::kCol12EngineCount);
        const std::uint64_t eng = rd<std::uint64_t>(col12, bd::kCol12Engines);
        if (n >= 1 && n <= 16 && plausible(eng)) { r.refs.eng = eng; r.engine_count = n; }
    }
    return G6_OK;
}
int resolve_objects_seh(const void* entity, Resolved& r) noexcept {
    __try { return resolve_objects_impl(entity, r); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return G6_E_INVALID_ARG; }
}

g6_status resolve(std::int32_t handle, bool for_targets, Resolved& r) noexcept {
    if (!g_source) return G6_E_NOT_IMPLEMENTED;
    VehicleRef v{};
    const bool got = handle == kPlayerVehicle ? g_source->player_vehicle(v) : g_source->vehicle(handle, v);
    if (!got || !v.entity) return G6_E_INVALID_ARG;
    if (for_targets && g_cfg.player_only && handle != kPlayerVehicle) {
        VehicleRef pv{};
        if (!g_source->player_vehicle(pv) || pv.entity != v.entity || pv.generation != v.generation) return G6_E_INVALID_ARG;
    }
    r.key.entity = reinterpret_cast<std::uint64_t>(v.entity);
    r.key.generation = v.generation;
    return static_cast<g6_status>(resolve_objects_seh(v.entity, r));
}

bool read_objects_impl(const std::uint8_t* tx, const std::uint8_t* eng, Reading& o, char* why, std::size_t cap) noexcept {
    o = Reading{};
    o.uncertain = kUncRedline | kUncIdle | kUncFinalDrive | kUncClutchMode | kUncClutchPos | kUncGearMap | kUncThrottle;
    const std::int32_t n = rd<std::int32_t>(tx, bd::kTxGearCount);
    if (n < 0 || n > static_cast<std::int32_t>(bd::kMaxGears)) { say(why, cap, "gear count %d outside 0..%u", n, bd::kMaxGears); return false; }
    o.gear_count = n;
    o.gear_index = rd<std::int32_t>(tx, bd::kTxGear);
    o.target_gear_index = rd<std::int32_t>(tx, bd::kTxTargetGear);
    o.max_gear_index = rd<std::int32_t>(tx, bd::kTxMaxGear);
    o.min_gear_index = rd<std::int32_t>(tx, bd::kTxMinGear);
    o.reverse_index = rd<std::int32_t>(tx, bd::kTxReverseIndex);
    o.first_forward_index = rd<std::int32_t>(tx, bd::kTxFirstForward);
    o.continuous_ratio = rd<std::uint8_t>(tx, bd::kTxContinuous);
    o.shifting = o.gear_index != o.target_gear_index;
    o.final_drive = rd<float>(tx, bd::kTxFinalDrive);
    o.overall_ratio = rd<float>(tx, bd::kTxOverallRatio);
    o.clutch_mode = rd<std::int32_t>(tx, bd::kTxClutchMode);
    o.clutch_position = rd<float>(tx, bd::kTxClutchPos);
    o.clutch_engagement = rd<float>(tx, bd::kTxClutchEngage);
    o.clutch_target = rd<float>(tx, bd::kTxClutchTarget);
    o.shift_timer_s = rd<float>(tx, bd::kTxShiftTimer);
    if (n > 0) {
        if (o.gear_index < 0 || o.gear_index >= n || o.target_gear_index < 0 || o.target_gear_index >= n) {
            say(why, cap, "gear index %d / target %d outside 0..%d", o.gear_index, o.target_gear_index, n - 1);
            return false;
        }
        const std::uint64_t ratios = rd<std::uint64_t>(tx, bd::kTxRatios);
        if (!plausible(ratios & ~7ull) || (ratios & 3)) { say(why, cap, "ratio array pointer 0x%llx", static_cast<unsigned long long>(ratios)); return false; }
        o.ratio_count = static_cast<std::uint32_t>(n) < kMaxRatios ? static_cast<std::uint32_t>(n) : kMaxRatios;
        std::memcpy(o.ratios, reinterpret_cast<const void*>(ratios), o.ratio_count * sizeof(float));
        for (std::uint32_t i = 0; i < o.ratio_count; ++i)
            if (!std::isfinite(o.ratios[i])) { say(why, cap, "ratio %u is not finite", i); return false; }
    }
    const GearLayout gl{ n, o.reverse_index, o.first_forward_index };
    o.gear = index_to_gear(gl, o.gear_index, static_cast<std::int32_t>(bd::kMaxGears));
    o.target_gear = index_to_gear(gl, o.target_gear_index, static_cast<std::int32_t>(bd::kMaxGears));
    o.forward_gears = layout_ok(gl, static_cast<std::int32_t>(bd::kMaxGears)) ? forward_gears(gl) : 0;
    if (!eng) { say(why, cap, "no engine"); return false; }
    o.engine_count = 1;
    o.engine_rad_s = rd<float>(eng, bd::kEngOmega);
    o.engine_rpm = o.engine_rad_s * bd::kRadPerSecToRpm;
    o.redline_rad_s = rd<float>(eng, bd::kEngMaxOmega);
    o.idle_rad_s = rd<float>(eng, bd::kEngIdleOmega);
    o.rev_limit_rad_s = rd<float>(eng, bd::kEngLimitFactor) * o.redline_rad_s;
    o.throttle = rd<float>(eng, bd::kEngThrottle);
    const float fs[] = { o.final_drive, o.overall_ratio, o.clutch_position, o.clutch_engagement, o.clutch_target, o.shift_timer_s,
                         o.engine_rad_s, o.redline_rad_s, o.idle_rad_s, o.rev_limit_rad_s, o.throttle };
    for (float f : fs)
        if (!std::isfinite(f)) { say(why, cap, "a float field is not finite"); return false; }
    o.valid = 1;
    return true;
}
bool read_objects_seh(const std::uint8_t* tx, const std::uint8_t* eng, Reading& o, char* why, std::size_t cap) noexcept {
    __try { return read_objects_impl(tx, eng, o, why, cap); }
    __except (EXCEPTION_EXECUTE_HANDLER) { o.valid = 0; say(why, cap, "access fault 0x%08lX", GetExceptionCode()); return false; }
}

// Restore what the physics side never got to restore (stop() only; hooks removed and the slot quiesced).
void restore_from_here_impl(Slot& s) noexcept {
    auto* tx = reinterpret_cast<std::uint8_t*>(s.tx.load());
    if (!tx || !owner_ok(&s, tx)) return;
    if (s.phys.mode_saved) wr<std::int32_t>(tx, bd::kTxClutchMode, s.phys.saved_mode);
    if (s.phys.limits_saved) {
        wr<std::int32_t>(tx, bd::kTxMaxGear, s.phys.saved_max);
        wr<std::int32_t>(tx, bd::kTxMinGear, s.phys.saved_min);
    }
    s.pending.store(0);
}
bool restore_from_here_seh(Slot& s) noexcept {
    __try { restore_from_here_impl(s); return s.pending.load() == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::uint32_t lapse_of(const TargetRequest& r) noexcept {
    std::uint32_t l = r.lapse_ms ? r.lapse_ms : g_cfg.default_lapse_ms;
    return l < kMinLapseMs ? kMinLapseMs : (l > kMaxLapseMs ? kMaxLapseMs : l);
}

} // namespace

// ---------------------------------------------------------------- public
const std::uint8_t* component(const Sites& s, const std::uint8_t* entity, std::uint32_t column) noexcept {
    return component_impl(s, entity, column);
}

bool read_objects(const std::uint8_t* tx, const std::uint8_t* eng, Reading& out, char* why, std::size_t cap) noexcept {
    if (!tx) { out = Reading{}; say(why, cap, "no transmission"); return false; }
    return read_objects_seh(tx, eng, out, why, cap);
}

bool resolve_sites(const std::uint8_t* base, std::size_t size, const std::uint8_t* text_lo, const std::uint8_t* text_hi,
                   Sites& out) noexcept {
    out = Sites{};
    if (!base || !text_lo || text_hi <= text_lo || text_lo < base || text_hi > base + size) { say(out.why, sizeof out.why, "bad ranges"); return false; }
    const bd::Site* const sites[6] = { &bd::kPrestep, &bd::kThrottle, &bd::kClutch, &bd::kUpshift, &bd::kAccessorTx, &bd::kAccessorEngine };
    std::vector<scan::Compiled> pats(6);
    for (int i = 0; i < 6; ++i)
        if (!scan::parse(sites[i]->signature, pats[i])) { say(out.why, sizeof out.why, "%s: bad signature", sites[i]->name); return false; }
    std::vector<scan::Hit> hits;
    scan::scan_all(text_lo, static_cast<std::size_t>(text_hi - text_lo), pats, hits);
    const std::uint8_t* at[6] = {};
    for (int i = 0; i < 6; ++i) {
        if (!pats[i].usable) { say(out.why, sizeof out.why, "%s: signature has no concrete byte pair", sites[i]->name); return false; }
        if (hits[i].count != 1) { say(out.why, sizeof out.why, "%s: %u signature matches (want 1)", sites[i]->name, hits[i].count); return false; }
        at[i] = text_lo + hits[i].first;
        if (at[i] != base + sites[i]->rva) {
            say(out.why, sizeof out.why, "%s: found at rva 0x%llx, expected 0x%x", sites[i]->name,
                static_cast<unsigned long long>(at[i] - base), sites[i]->rva);
            return false;
        }
        if (sites[i]->prologue_len && std::memcmp(at[i], sites[i]->prologue, sites[i]->prologue_len) != 0) {
            say(out.why, sizeof out.why, "%s: prologue differs from the pinned bytes", sites[i]->name);
            return false;
        }
    }
    for (const bd::Pin& p : bd::kPins) {
        if (static_cast<std::size_t>(p.rva) + p.len > size || std::memcmp(base + p.rva, p.bytes, p.len) != 0) {
            say(out.why, sizeof out.why, "pin differs: %s", p.what);
            return false;
        }
        if (p.rel_off >= 0) {
            std::int32_t rel;
            std::memcpy(&rel, base + p.rva + p.rel_off, 4);
            const std::int64_t tgt = static_cast<std::int64_t>(p.rva) + p.rel_off + 4 + rel;
            const std::uint32_t want = p.rel_to == bd::kToPrestep ? bd::kPrestep.rva
                                     : p.rel_to == bd::kToThrottle ? bd::kThrottle.rva
                                     : p.rel_to == bd::kToClutch ? bd::kClutch.rva
                                     : p.rel_to == bd::kToUpshift ? bd::kUpshift.rva
                                     : bd::kRvaClutchFn;
            if (tgt != static_cast<std::int64_t>(want)) {
                say(out.why, sizeof out.why, "pin branch target 0x%llx (want 0x%x): %s", static_cast<long long>(tgt), want, p.what);
                return false;
            }
        }
    }
    // component globals, decoded from both accessors; they must agree with each other and with the pinned RVAs
    auto rip = [&](const std::uint8_t* fn, std::uint32_t rel_at) -> std::int64_t {
        std::int32_t rel;
        std::memcpy(&rel, fn + rel_at, 4);
        return (fn - base) + rel_at + 4 + rel;
    };
    const std::int64_t g1[2] = { rip(at[4], bd::kAccRowStrideRip), rip(at[5], bd::kAccRowStrideRip) };
    const std::int64_t g2[2] = { rip(at[4], bd::kAccIndexRip), rip(at[5], bd::kAccIndexRip) };
    const std::int64_t g3[2] = { rip(at[4], bd::kAccTableRip), rip(at[5], bd::kAccTableRip) };
    if (g1[0] != g1[1] || g2[0] != g2[1] || g3[0] != g3[1] || g1[0] != bd::kRvaRowStride || g2[0] != bd::kRvaIndexTable ||
        g3[0] != bd::kRvaColumnTable || static_cast<std::size_t>(g3[0]) + 8 > size) {
        say(out.why, sizeof out.why, "component globals: row stride 0x%llx/0x%llx, index 0x%llx/0x%llx, table 0x%llx/0x%llx",
            static_cast<long long>(g1[0]), static_cast<long long>(g1[1]), static_cast<long long>(g2[0]), static_cast<long long>(g2[1]),
            static_cast<long long>(g3[0]), static_cast<long long>(g3[1]));
        return false;
    }
    out.prestep = const_cast<std::uint8_t*>(at[0]);
    out.throttle = const_cast<std::uint8_t*>(at[1]);
    out.clutch = const_cast<std::uint8_t*>(at[2]);
    out.upshift = const_cast<std::uint8_t*>(at[3]);
    out.row_stride = reinterpret_cast<const std::uint32_t*>(base + g1[0]);
    out.index_table = reinterpret_cast<const std::uint16_t* const*>(base + g2[0]);
    out.column_table = reinterpret_cast<const std::uint8_t* const*>(base + g3[0]);
    out.ok = true;
    say(out.why, sizeof out.why, "4 hook sites, 2 accessors and %zu pins verified", sizeof bd::kPins / sizeof bd::kPins[0]);
    return true;
}

bool start(const Sites& sites, VehicleSource* source, const Config& cfg, char* report, std::size_t cap) noexcept {
    AcquireSRWLockExclusive(&g_api_lock);
    bool ok = false;
    if (g_running.load()) say(report, cap, "already running");
    else if (!sites.ok || !sites.prestep || !sites.throttle || !sites.clutch || !sites.upshift) say(report, cap, "sites not resolved");
    else if (!source) say(report, cap, "no vehicle source");
    else if (cfg.hook_prestep && !cfg.hook_upshift) say(report, cap, "the gear pin needs the instant-upshift gate (hook_upshift=1)");
    else {
        g_sites = sites;
        g_source = source;
        g_cfg = cfg;
        g_table.reset();
        g_full.clear();
        g_full_events.store(0);
        g_n.faults.store(0);
        g_hook_error[0] = 0;
        g_apply.store(true, std::memory_order_release);
        g_running.store(true, std::memory_order_release);
        say(report, cap, "drivetrain ready (hooks install on first use: pre-step %d, throttle %d, clutch %d, upshift gate %d; lapse %u ms)",
            cfg.hook_prestep, cfg.hook_throttle, cfg.hook_clutch, cfg.hook_upshift, cfg.default_lapse_ms);
        ok = true;
    }
    ReleaseSRWLockExclusive(&g_api_lock);
    return ok;
}

void stop(const char* why, std::uint32_t wait_ms) noexcept {
    AcquireSRWLockExclusive(&g_api_lock);
    if (!g_running.exchange(false)) { ReleaseSRWLockExclusive(&g_api_lock); return; }
    // 1. every target lapses now; the physics side restores mode and limits at its next substep
    g_table.clear_all(now_ms());
    const bool live = g_hook_state.load() == static_cast<std::uint32_t>(HookState::live) && g_apply.load();
    for (std::uint32_t waited = 0; live && waited < wait_ms && g_table.pending_slots() != 0; waited += 5) Sleep(5);
    // 2. no more applying; remove the patches (waits for an install in progress)
    g_apply.store(false, std::memory_order_release);
    AcquireSRWLockExclusive(&g_hook_lock);
    remove_locked(why ? why : "stop");
    if (g_hook_state.load() != static_cast<std::uint32_t>(HookState::off))
        g_hook_state.store(static_cast<std::uint32_t>(HookState::removed));
    ReleaseSRWLockExclusive(&g_hook_lock);
    // 3. what the physics side did not restore: from here, owner-checked (each slot is quiesced before it is read)
    unsigned restored = 0, lost = 0;
    g_table.drain([&](Slot& s) noexcept { if (restore_from_here_seh(s)) ++restored; else ++lost; });
    DTLOG(info, "stopped (%s): %u original(s) restored from the stopping thread, %u not restored; %u slot refresh(es) after "
                "objects moved", why ? why : "stop", restored, lost, g_table.refs_refreshed());
    ReleaseSRWLockExclusive(&g_api_lock);
}

bool running() noexcept { return g_running.load(std::memory_order_acquire); }

g6_status read(std::int32_t vehicle, Reading& out) noexcept {
    out = Reading{};
    AcquireSRWLockShared(&g_api_lock);
    g6_status st = G6_E_NOT_IMPLEMENTED;
    if (g_running.load()) {
        Resolved r;
        st = resolve(vehicle, false, r);
        if (st == G6_OK) {
            char why[160];
            if (!read_objects(reinterpret_cast<const std::uint8_t*>(r.refs.tx), reinterpret_cast<const std::uint8_t*>(r.refs.eng), out, why, sizeof why))
                st = G6_E_INVALID_ARG;
            out.engine_count = static_cast<std::uint8_t>(r.engine_count);
            const int bits = g_table.live_bits_of(r.key, now_ms());
            out.live_targets = bits < 0 ? 0u : static_cast<std::uint32_t>(bits);
        }
    }
    ReleaseSRWLockShared(&g_api_lock);
    return st;
}

g6_status set_targets(std::int32_t vehicle, const TargetRequest& q) noexcept {
    if ((q.set | q.clear) & ~kAllTargets) return G6_E_INVALID_ARG;
    AcquireSRWLockShared(&g_api_lock);
    g6_status st = G6_OK;
    Resolved r;
    TargetValues v{};
    if (!g_running.load()) st = G6_E_NOT_IMPLEMENTED;
    else {
        const std::uint32_t hs = g_hook_state.load();
        const bool need_pre = (q.set & (kGear | kEngine | kShiftTime)) != 0, need_thr = (q.set & (kThrottle | kLimiter | kReverseClamp)) != 0;
        if (hs == static_cast<std::uint32_t>(HookState::failed) || g_n.faults.load() != 0 || (need_pre && !g_cfg.hook_prestep) ||
            ((q.set & kGear) && !g_cfg.hook_upshift) || (need_thr && !g_cfg.hook_throttle) || ((q.set & kClutch) && !g_cfg.hook_clutch) ||
            ((q.set & kEngine) && q.engine_mode == EngineMode::match_gear && !g_cfg.hook_throttle))
            st = G6_E_NOT_IMPLEMENTED;
    }
    if (st == G6_OK && q.set) st = resolve(vehicle, true, r);
    if (st == G6_OK && q.set) {
        // read the layout once (guarded) to map gear numbers and refuse continuously variable vehicles
        Reading rd_{};
        char why[160];
        if (!read_objects(reinterpret_cast<const std::uint8_t*>(r.refs.tx), reinterpret_cast<const std::uint8_t*>(r.refs.eng), rd_, why, sizeof why))
            st = G6_E_INVALID_ARG;
        else if (rd_.continuous_ratio || rd_.gear_count <= 0) st = G6_E_INVALID_ARG;
        else {
            const GearLayout gl{ rd_.gear_count, rd_.reverse_index, rd_.first_forward_index };
            const auto maxg = static_cast<std::int32_t>(bd::kMaxGears);
            v.set = q.set;
            if (q.set & kGear) {
                v.gear_index = gear_to_index(gl, q.gear, maxg);
                if (v.gear_index < 0) st = G6_E_INVALID_ARG;
            }
            if (q.set & kClutch) {
                if (!std::isfinite(q.clutch)) st = G6_E_INVALID_ARG;
                v.clutch = q.clutch < 0.0f ? 0.0f : (q.clutch > 1.0f ? 1.0f : q.clutch);
            }
            if (q.set & kThrottle) {
                if ((q.throttle_mode != ThrottleMode::absolute && q.throttle_mode != ThrottleMode::scale) || !std::isfinite(q.throttle_value) ||
                    !std::isfinite(q.throttle_min) || !std::isfinite(q.throttle_max))
                    st = G6_E_INVALID_ARG;
                v.throttle_mode = static_cast<std::uint32_t>(q.throttle_mode);
                v.throttle_value = q.throttle_value;
                v.throttle_min = q.throttle_min;
                v.throttle_max = q.throttle_max;
            }
            if (q.set & kReverseClamp) {
                if (static_cast<std::uint32_t>(q.reverse_clamp) > 2) st = G6_E_INVALID_ARG;
                v.reverse_clamp = static_cast<std::uint32_t>(q.reverse_clamp);
            }
            if (q.set & kLimiter) {
                if (!std::isfinite(q.limiter_rad_s) || q.limiter_rad_s <= 0.0f || !std::isfinite(q.limiter_band_rad_s) || q.limiter_band_rad_s < 0.0f)
                    st = G6_E_INVALID_ARG;
                v.limiter_rad_s = q.limiter_rad_s;
                v.limiter_band_rad_s = q.limiter_band_rad_s;
            }
            if (q.set & kEngine) {
                v.engine_mode = static_cast<std::uint32_t>(q.engine_mode);
                if (q.engine_mode == EngineMode::absolute) {
                    if (!std::isfinite(q.engine_rad_s) || q.engine_rad_s <= 0.0f) st = G6_E_INVALID_ARG;
                    v.engine_rad_s = q.engine_rad_s;
                } else if (q.engine_mode == EngineMode::match_gear) {
                    v.engine_match_index = gear_to_index(gl, q.engine_match_gear, maxg);
                    if (v.engine_match_index < 0 || !std::isfinite(q.engine_offset_rad_s)) st = G6_E_INVALID_ARG;
                    v.engine_offset_rad_s = q.engine_offset_rad_s;
                } else {
                    st = G6_E_INVALID_ARG;
                }
            }
            if (q.set & kShiftTime) {
                if (!std::isfinite(q.shift_time_s) || q.shift_time_s <= 0.0f || q.shift_time_s > 10.0f) st = G6_E_INVALID_ARG;
                v.shift_time_s = q.shift_time_s;
            }
        }
    }
    if (st == G6_OK && (q.set || q.clear)) {
        if (!q.set) {   // clear only: never claims a slot
            if (resolve(vehicle, false, r) == G6_OK) g_table.clear(r.key, now_ms(), q.clear);
        } else if (g_table.set(r.key, r.refs, v, q.clear, lapse_of(q), now_ms()) < 0) {
            st = G6_E_INTERNAL;   // eight vehicles with live targets
            if (g_full.set()) {
                g_full_events.fetch_add(1, std::memory_order_relaxed);
                DTLOG(warn, "target table full (%zu vehicles with live targets): targets for more vehicles are refused "
                            "until one lapses (logged once)", kSlots);
            }
        } else {
            if (g_full.clear()) DTLOG(info, "target table has room again");
            ensure_hooks();
        }
    }
    ReleaseSRWLockShared(&g_api_lock);
    return st;
}

g6_status clear_targets(std::int32_t vehicle) noexcept {
    AcquireSRWLockShared(&g_api_lock);
    g6_status st = G6_E_NOT_IMPLEMENTED;
    if (g_running.load()) {
        Resolved r;
        st = resolve(vehicle, false, r);
        if (st == G6_OK) g_table.clear(r.key, now_ms(), kAllTargets);
    }
    ReleaseSRWLockShared(&g_api_lock);
    return st;
}

void tick() noexcept {
    if (!g_running.load(std::memory_order_acquire)) return;
    const unsigned lost = g_table.maintain(now_ms());
    if (lost) DTLOG(warn, "%u vehicle(s) left without a physics visit for %u ms: their original clutch mode / gear limits were not restored",
                    lost, kEvictAfterMs);
}

Stats stats() noexcept {
    Stats s;
    s.hooks = static_cast<HookState>(g_hook_state.load());
    s.live_slots = g_table.live_slots();
    s.lost_restores = g_table.lost_restores();
    s.refs_refreshed = g_table.refs_refreshed();
    s.table_full_events = g_full_events.load();
    s.prestep_calls = g_n.prestep.load();
    s.throttle_calls = g_n.throttle.load();
    s.clutch_calls = g_n.clutch.load();
    s.upshift_calls = g_n.upshift.load();
    s.applied_gear = g_n.gear.load();
    s.applied_clutch = g_n.clutch_applied.load();
    s.applied_throttle = g_n.throttle_applied.load();
    s.applied_engine = g_n.engine.load();
    s.applied_shift = g_n.shift.load();
    s.upshift_blocked = g_n.blocked.load();
    s.unmatched = g_n.unmatched.load();
    s.owner_mismatch = g_n.owner.load();
    s.faults = g_n.faults.load();
    std::snprintf(s.hook_error, sizeof s.hook_error, "%s", g_hook_error);
    return s;
}

bool install_hooks(char* err, std::size_t cap) noexcept {
    AcquireSRWLockExclusive(&g_hook_lock);
    const bool ok = install_locked(err, cap);
    if (ok) g_hook_state.store(static_cast<std::uint32_t>(HookState::live));
    ReleaseSRWLockExclusive(&g_hook_lock);
    return ok;
}

} // namespace g6rt::drivetrain
