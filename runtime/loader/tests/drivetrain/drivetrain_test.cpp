// Offline test of the drivetrain module (src/drivetrain*.{hpp,cpp}). Nothing here touches the game:
//   1. pure parts: gear numbering, throttle composition, reverse clamp, limiter bounce, rev match, shift timer;
//   2. the target table: expiry per target, generation keys, slot reuse, restore bookkeeping, and a two-thread
//      seqlock run that must never see a torn snapshot;
//   3. the hooks on a fake image: each hook site is a byte-exact copy of the real prologue and signature bytes
//      (from drivetrain_consts.hpp; with G6_DUMP also compared with the exe file) followed by a small synthetic body
//      that behaves like the game function in the respects the hook depends on. The real install path patches them
//      and the test calls them the way the physics step does;
//   4. with G6_DUMP (folder with game_scarlett_master.exe): the exe FILE mapped section by section (no code runs),
//      every signature unique and at its RVA, every pin, the component globals, the direct-branch callers of each
//      site, and the same after the host's gs:[0x58] rewrite of the one site that has such a load.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "drivetrain.hpp"
#include "drivetrain_consts.hpp"
#include "pattern_scan.hpp"

namespace dt = g6rt::drivetrain;
namespace bd = g6rt::build::dt;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (cond) { ++g_pass; }                                                 \
        else { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__);       \
               std::printf(__VA_ARGS__); std::printf("\n"); }                   \
    } while (0)

static bool approx(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

// ------------------------------------------------------------------ pure
static void test_gears() {
    const dt::GearLayout car{ 7, 0, 1 };   // R, 1..6
    CHECK(dt::layout_ok(car, 16) && dt::forward_gears(car) == 6, "car layout");
    CHECK(dt::gear_to_index(car, -1, 16) == 0 && dt::gear_to_index(car, 1, 16) == 1 && dt::gear_to_index(car, 6, 16) == 6, "car gears");
    CHECK(dt::gear_to_index(car, 0, 16) == -1 && dt::gear_to_index(car, 7, 16) == -1 && dt::gear_to_index(car, -2, 16) == -1, "car refusals");
    CHECK(dt::index_to_gear(car, 0, 16) == -1 && dt::index_to_gear(car, 1, 16) == 1 && dt::index_to_gear(car, 6, 16) == 6 &&
          dt::index_to_gear(car, 7, 16) == 0 && dt::index_to_gear(car, -1, 16) == 0, "car numbers");
    const dt::GearLayout gap{ 8, 0, 2 };   // R, unknown slot 1, forward from 2
    CHECK(dt::index_to_gear(gap, 1, 16) == 0 && dt::index_to_gear(gap, 2, 16) == 1 && dt::gear_to_index(gap, 6, 16) == 7, "slot between R and 1st is not numbered");
    const dt::GearLayout no_rev{ 5, -1, 0 };
    CHECK(dt::gear_to_index(no_rev, -1, 16) == -1 && dt::gear_to_index(no_rev, 5, 16) == 4 && dt::index_to_gear(no_rev, 0, 16) == 1, "no reverse");
    CHECK(!dt::layout_ok({ 0, -1, 0 }, 16) && !dt::layout_ok({ 17, 0, 1 }, 16) && !dt::layout_ok({ 6, 3, 1 }, 16) &&
          !dt::layout_ok({ 6, 0, 6 }, 16) && !dt::layout_ok({ 6, -2, 0 }, 16), "implausible layouts refused");
    CHECK(dt::gear_to_index({ 6, 3, 1 }, 1, 16) == -1, "reverse after forward is refused");
}

static void test_throttle() {
    using M = dt::ThrottleMode;
    CHECK(approx(dt::compose_throttle(0.3f, M::absolute, 0.8f, 0, 0), 0.8f) && approx(dt::compose_throttle(0.3f, M::absolute, 2.0f, 0, 0), 1.0f) &&
          approx(dt::compose_throttle(0.3f, M::absolute, -3.0f, 0, 0), -1.0f), "absolute");
    CHECK(approx(dt::compose_throttle(0.8f, M::scale, 0.5f, 0.0f, 1.0f), 0.4f), "scale");
    CHECK(approx(dt::compose_throttle(0.8f, M::scale, 1.0f, 0.0f, 0.25f), 0.25f), "scale with max (shift cut)");
    CHECK(approx(dt::compose_throttle(0.1f, M::scale, 1.0f, 0.6f, 1.0f), 0.6f), "scale with min (blip)");
    CHECK(approx(dt::compose_throttle(-0.8f, M::scale, 1.0f, 0.0f, 1.0f), 0.0f), "scale clamps a negative game throttle");
    CHECK(approx(dt::compose_throttle(0.5f, M::scale, 1.0f, 1.0f, 0.2f), 0.5f), "min > max is swapped");
    CHECK(approx(dt::compose_throttle(0.5f, M::scale, 1.0f, -5.0f, 5.0f), 0.5f), "min/max bounded to [-1,1]");
    CHECK(approx(dt::compose_throttle(0.5f, M::absolute, NAN, 0, 0), 0.5f) && std::isnan(dt::compose_throttle(NAN, M::absolute, 1.0f, 0, 0)),
          "non-finite input keeps the game value");
    using R = dt::ReverseClamp;
    CHECK(approx(dt::reverse_clamp(-0.7f, 3, 0, R::forward_gears), 0.0f) && approx(dt::reverse_clamp(-0.7f, 0, 0, R::forward_gears), -0.7f),
          "reverse clamp: forward gear vs reverse gear");
    CHECK(approx(dt::reverse_clamp(-0.7f, 0, 0, R::all_gears), 0.0f) && approx(dt::reverse_clamp(0.7f, 3, 0, R::all_gears), 0.7f) &&
          approx(dt::reverse_clamp(-0.7f, 3, 0, R::off), -0.7f), "reverse clamp: all gears / positive / off");
    CHECK(approx(dt::reverse_clamp(-0.7f, 0, -1, R::forward_gears), 0.0f), "no reverse gear: every gear is forward");
}

static void test_bounce() {
    dt::BounceState s;
    const float lim = 700.0f, band = 30.0f;
    // rising to the limit, cut, fall through the band, release at limit - band (inclusive), cut again at the limit
    const float trace[] = { 650, 690, 700, 705, 690, 675, 671, 670.5f, 670, 680, 699, 700 };
    const bool want[] = { false, false, true, true, true, true, true, true, false, false, false, true };
    bool ok = true;
    for (size_t i = 0; i < sizeof trace / sizeof trace[0]; ++i) ok &= dt::limiter_step(s, trace[i], lim, band) == want[i];
    CHECK(ok, "bounce hysteresis pattern");
    dt::BounceState z;
    CHECK(dt::limiter_step(z, 700, lim, 0) && !dt::limiter_step(z, 699.9f, lim, 0), "band 0 = plain cut");
    dt::BounceState n;
    CHECK(!dt::limiter_step(n, NAN, lim, band) && !dt::limiter_step(n, 800, 0, band) && !dt::limiter_step(n, 800, NAN, band), "bad input never cuts");
    dt::BounceState c; c.cut = true;
    CHECK(!dt::limiter_step(c, 650, lim, -5.0f), "negative band treated as 0");
}

static void test_rev_match() {
    // 20 m/s on 0.33 m wheels = 60.6 rad/s; 2nd 2.1, final 3.9 -> 496.4 rad/s (4740 rpm)
    const float w = 20.0f / 0.33f;
    CHECK(approx(dt::rev_match_omega(w, 2.1f, 3.9f), w * 2.1f * 3.9f, 1e-2f), "rev match forward");
    CHECK(approx(dt::rev_match_omega(-w, -3.2f, 3.9f), w * 3.2f * 3.9f, 1e-2f) && approx(dt::rev_match_omega(w, -3.2f, 3.9f), w * 3.2f * 3.9f, 1e-2f),
          "rev match is a magnitude");
    CHECK(std::isnan(dt::rev_match_omega(NAN, 1, 1)) && std::isnan(dt::rev_match_omega(INFINITY, 1, 1)), "rev match non-finite");
    CHECK(approx(dt::wheel_omega_from_engine_side(300.0f, 3.0f), 100.0f) && std::isnan(dt::wheel_omega_from_engine_side(300.0f, 0.0f)),
          "wheel omega from the engine-side speed");
    CHECK(approx(dt::clamp_engine_omega(900, 80, 700), 700) && approx(dt::clamp_engine_omega(10, 80, 700), 80) &&
          approx(dt::clamp_engine_omega(300, 80, 700), 300) && std::isnan(dt::clamp_engine_omega(NAN, 80, 700)), "engine clamp");
    CHECK(dt::clutch_is_open(3, 1.0f) && dt::clutch_is_open(1, 0.0f) && dt::clutch_is_open(2, 0.01f) && !dt::clutch_is_open(1, 0.5f) &&
          !dt::clutch_is_open(0, 0.0f) && !dt::clutch_is_open(4, 0.0f), "clutch open by mode");
    CHECK(dt::shift_timer_value(0.05f, 0.1f, 1e4f) == 0.0f && dt::shift_timer_value(0.1f, 0.1f, 1e4f) == 1e4f, "shift timer");
}

// ------------------------------------------------------------------ table
static void test_table() {
    static dt::TargetTable t;   // static: large, and the hooks test uses its own module instance
    const dt::VehicleKey a{ 0x10000, 1 }, a2{ 0x10000, 2 };
    const dt::ObjectRefs ra{ 0x50000, 0x60000, 0x10000, 0x40001 };
    dt::TargetValues v{};
    v.set = dt::kGear | dt::kClutch;
    v.gear_index = 3;
    v.clutch = 0.25f;
    CHECK(t.set(a, ra, v, 0, 250, 1000) >= 0 && t.live_slots() == 1, "claim");
    CHECK(t.live_bits_of(a, 1100) == static_cast<int>(dt::kGear | dt::kClutch), "both live");
    dt::TargetValues w{};
    w.set = dt::kClutch;
    w.clutch = 0.5f;
    t.set(a, ra, w, 0, 250, 1200);   // refresh clutch only
    CHECK(t.live_bits_of(a, 1260) == static_cast<int>(dt::kClutch), "gear lapsed at 1250, clutch refreshed to 1450");
    CHECK(t.live_bits_of(a, 1450) == 0, "everything lapsed");
    dt::Slot* s = t.enter(0x50000);
    CHECK(s != nullptr, "physics finds the slot by tx");
    dt::TargetValues got{};
    CHECK(s && s->targets.read(got) && got.gear_index == 3 && approx(got.clutch, 0.5f), "values kept per bit");
    if (s) dt::TargetTable::leave(s);
    CHECK(t.enter(0x50008) == nullptr, "other tx: no slot");
    t.set(a, ra, w, dt::kClutch, 250, 1500);   // set and clear the same bit: set wins (clear first)
    CHECK(t.live_bits_of(a, 1600) == static_cast<int>(dt::kClutch), "clear then set in one call");
    t.clear(a, 1600, dt::kClutch);
    CHECK(t.live_bits_of(a, 1600) == 0, "clear");
    // pending restore keeps the slot until restored
    s = t.enter(0x50000);
    if (s) { s->pending.store(dt::kPendMode); s->last_physics_ms.store(1600); dt::TargetTable::leave(s); }
    CHECK(t.maintain(1700) == 0 && t.live_slots() == 1, "pending restore keeps the slot");
    CHECK(t.maintain(1600 + dt::kEvictAfterMs + 1) == 1 && t.live_slots() == 0 && t.lost_restores() == 1, "evicted after the grace time, counted lost");
    // generation: same entity, new generation, same tx -> new key, originals carried over
    t.set(a, ra, v, 0, 250, 2000);
    s = t.enter(0x50000);
    if (s) { s->phys.mode_saved = true; s->phys.saved_mode = 4; s->pending.store(dt::kPendMode); dt::TargetTable::leave(s); }
    t.set(a2, ra, v, 0, 250, 2010);
    CHECK(t.live_slots() == 1 && t.live_bits_of(a, 2020) == -1 && t.live_bits_of(a2, 2020) >= 0, "a new generation replaces the old key");
    s = t.enter(0x50000);
    CHECK(s && s->phys.mode_saved && s->phys.saved_mode == 4 && s->pending.load() == dt::kPendMode, "originals carried to the new generation");
    if (s) dt::TargetTable::leave(s);
    // another entity on the same tx: originals dropped (the game re-initialised the component)
    const dt::VehicleKey c{ 0x30000, 1 };
    const dt::ObjectRefs rc{ 0x50000, 0x60000, 0x30000, 0x40003 };
    const std::uint32_t lost0 = t.lost_restores();
    t.set(c, rc, v, 0, 250, 2030);
    s = t.enter(0x50000);
    CHECK(s && !s->phys.mode_saved && s->pending.load() == 0 && t.lost_restores() == lost0 + 1, "another entity on the same tx: originals dropped");
    if (s) dt::TargetTable::leave(s);
    // the same key with moved objects: the slot follows them, originals carried, counted
    t.reset();
    t.set(a, ra, v, 0, 250, 2100);
    s = t.enter(0x50000);
    if (s) { s->phys.limits_saved = true; s->phys.saved_max = 6; s->pending.store(dt::kPendLimits); dt::TargetTable::leave(s); }
    const dt::ObjectRefs moved{ 0x58000, 0x68000, 0x10000, 0x40001 };
    CHECK(t.set(a, moved, w, 0, 250, 2110) >= 0 && t.refs_refreshed() == 1 && t.live_slots() == 1, "moved objects refresh the slot");
    CHECK(t.enter(0x50000) == nullptr, "the old transmission no longer matches");
    s = t.enter(0x58000);
    CHECK(s && s->eng.load() == 0x68000 && s->phys.limits_saved && s->phys.saved_max == 6 && s->pending.load() == dt::kPendLimits &&
          t.live_bits_of(a, 2120) == static_cast<int>(dt::kGear | dt::kClutch), "new transmission, originals and targets kept");
    if (s) dt::TargetTable::leave(s);
    t.set(a, moved, w, 0, 250, 2130);
    CHECK(t.refs_refreshed() == 1, "unchanged refs: no refresh");
    const dt::ObjectRefs eng_only{ 0x58000, 0x69000, 0x10000, 0x40001 };
    t.set(a, eng_only, w, 0, 250, 2140);
    s = t.enter(0x58000);
    CHECK(t.refs_refreshed() == 2 && s && s->eng.load() == 0x69000 && s->phys.limits_saved, "engine alone moved: refreshed in place");
    if (s) dt::TargetTable::leave(s);
    // the moved transmission was another key's: that slot is freed (counted lost if it held originals)
    const dt::VehicleKey b{ 0x70000, 1 };
    t.set(b, { 0x78000, 0, 0x70000, 0x40007 }, v, 0, 250, 2150);
    s = t.enter(0x78000);
    if (s) { s->pending.store(dt::kPendMode); dt::TargetTable::leave(s); }
    const std::uint32_t lost1 = t.lost_restores();
    t.set(a, { 0x78000, 0x69000, 0x10000, 0x40001 }, w, 0, 250, 2160);
    CHECK(t.live_slots() == 1 && t.live_bits_of(b, 2170) == -1 && t.lost_restores() == lost1 + 1 && t.refs_refreshed() == 3,
          "the other key holding the new transmission is freed");
    // the "table full" warning latch: once per state change
    dt::EdgeLatch full;
    CHECK(full.set() && !full.set() && !full.set() && full.on(), "full: true once");
    CHECK(full.clear() && !full.clear() && !full.on(), "room again: true once");
    CHECK(full.set(), "full again: true again");
    // capacity: 8 live keys, a 9th is refused while all live; a lapsed one is evicted
    t.reset();
    CHECK(t.refs_refreshed() == 0, "reset clears the refresh count");
    for (std::uint64_t i = 0; i < dt::kSlots; ++i)
        t.set({ 0x100000 + i * 0x1000, 1 }, { 0x900000 + i * 0x1000, 0, 0x100000 + i * 0x1000, 0x40000 }, v, 0, 250, 3000);
    CHECK(t.live_slots() == dt::kSlots, "eight live");
    CHECK(t.set({ 0x200000, 1 }, { 0xA00000, 0, 0x200000, 0x40000 }, v, 0, 250, 3100) < 0, "full table refuses");
    CHECK(t.set({ 0x200000, 1 }, { 0xA00000, 0, 0x200000, 0x40000 }, v, 0, 250, 3300) >= 0 && t.live_slots() == dt::kSlots, "a lapsed slot is evicted");
    // drain calls back for pending slots only
    s = t.enter(0xA00000);
    if (s) { s->pending.store(dt::kPendLimits); dt::TargetTable::leave(s); }
    int cb = 0;
    t.drain([&](dt::Slot& x) noexcept { cb += x.pending.load() == dt::kPendLimits; });
    CHECK(cb == 1 && t.live_slots() == 0, "drain");
}

// Two threads: the writer publishes values whose fields all derive from one counter; the reader must never see a mix.
static void test_seqlock() {
    static dt::Seqlock<dt::TargetValues> q;
    std::atomic<bool> stop{ false };
    std::atomic<std::uint64_t> reads{ 0 }, torn{ 0 }, misses{ 0 };
    std::thread reader([&] {
        dt::TargetValues v;
        while (!stop.load(std::memory_order_relaxed)) {
            if (!q.read(v, 1)) { misses.fetch_add(1, std::memory_order_relaxed); continue; }
            const std::uint32_t k = static_cast<std::uint32_t>(v.gear_index);
            bool ok = v.set == k && v.throttle_mode == k && v.reverse_clamp == k && v.engine_mode == k && v.expires_ms[6] == k * 3ull &&
                      v.clutch == static_cast<float>(k & 0xffff) && v.pad1 == ~k;
            if (!ok) torn.fetch_add(1, std::memory_order_relaxed);
            reads.fetch_add(1, std::memory_order_relaxed);
        }
    });
    dt::TargetValues w{};
    for (std::uint32_t k = 1; k <= 2000000; ++k) {
        w.gear_index = static_cast<std::int32_t>(k);
        w.set = w.throttle_mode = w.reverse_clamp = w.engine_mode = k;
        for (auto& e : w.expires_ms) e = k * 3ull;
        w.clutch = static_cast<float>(k & 0xffff);
        w.pad1 = ~k;
        q.write(w);
    }
    stop = true;
    reader.join();
    std::printf("seqlock: %llu consistent reads, %llu retries exhausted, %llu torn\n", static_cast<unsigned long long>(reads.load()),
                static_cast<unsigned long long>(misses.load()), static_cast<unsigned long long>(torn.load()));
    CHECK(torn.load() == 0 && reads.load() > 1000, "no torn snapshot (%llu torn of %llu)", static_cast<unsigned long long>(torn.load()),
          static_cast<unsigned long long>(reads.load()));
}

// The table under real concurrency: script thread sets/refreshes/clears, a "physics" thread enters and checks that a
// slot found for tx X always belongs to X's key and that values are consistent.
static void test_table_threads() {
    static dt::TargetTable t;
    std::atomic<bool> stop{ false };
    std::atomic<std::uint64_t> hits{ 0 }, bad{ 0 };
    std::thread phys([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            for (std::uint64_t i = 0; i < 4; ++i) {
                const std::uint64_t tx = 0x500000 + i * 0x1000;
                dt::Slot* s = t.enter(tx);
                if (!s) continue;
                dt::TargetValues v;
                if (s->targets.read(v) && v.set != 0 && v.gear_index != static_cast<std::int32_t>(i)) bad.fetch_add(1);
                if (s->entity.load() != 0x100000 + i * 0x1000) bad.fetch_add(1);
                hits.fetch_add(1, std::memory_order_relaxed);
                dt::TargetTable::leave(s);
            }
        }
    });
    std::uint64_t now = 10000;
    for (int round = 0; round < 20000; ++round) {
        const std::uint64_t i = static_cast<std::uint64_t>(round) % 4;
        dt::TargetValues v{};
        v.set = dt::kGear;
        v.gear_index = static_cast<std::int32_t>(i);
        t.set({ 0x100000 + i * 0x1000, static_cast<std::uint32_t>(round / 7) }, { 0x500000 + i * 0x1000, 0, 0x100000 + i * 0x1000, 0x40000 },
              v, 0, 50, now);
        if (round % 5 == 0) t.clear({ 0x100000 + i * 0x1000, static_cast<std::uint32_t>(round / 7) }, now);
        now += 7;
        t.maintain(now);
    }
    stop = true;
    phys.join();
    CHECK(bad.load() == 0 && hits.load() > 0, "table under concurrency: %llu wrong of %llu physics hits",
          static_cast<unsigned long long>(bad.load()), static_cast<unsigned long long>(hits.load()));
}

// ------------------------------------------------------------------ fake image
// Fake game objects: an entity, a component index with columns 0x10 and 0x12, a transmission, an engine and the
// physics context. The component globals use the same layout as the accessor reads.
struct FakeWorld {
    alignas(16) std::uint8_t entity[0x200] = {};
    alignas(16) std::uint8_t col10[0x200] = {};   // tx = col10 + 0x10
    alignas(16) std::uint8_t col12[0x200] = {};
    alignas(16) std::uint8_t engine[0x200] = {};
    alignas(16) std::uint8_t veh_data[0x400] = {};
    alignas(16) std::uint8_t ctx[0x40] = {};
    alignas(16) float ratios[8] = { -3.2f, 3.5f, 2.1f, 1.5f, 1.15f, 0.92f, 0.75f, 0.0f };
    std::uint32_t row_stride = 0x20;
    alignas(16) std::uint16_t index[0x20 * 8] = {};
    alignas(16) std::uint8_t columns[0x200] = {};
    const std::uint16_t* index_ptr = nullptr;
    const std::uint8_t* columns_ptr = nullptr;
    std::uint8_t* tx() { return col10 + 0x10; }
};

template <class T> static void put(std::uint8_t* p, std::uint32_t off, T v) { std::memcpy(p + off, &v, sizeof v); }
template <class T> static T get(const std::uint8_t* p, std::uint32_t off) { T v; std::memcpy(&v, p + off, sizeof v); return v; }

static void world_init(FakeWorld& w, std::uint32_t row) {
    std::memset(w.index, 0xff, sizeof w.index);
    w.index[row * w.row_stride + 0x10] = 0;
    w.index[row * w.row_stride + 0x12] = 0;
    const auto c10 = reinterpret_cast<std::uint64_t>(w.col10), c12 = reinterpret_cast<std::uint64_t>(w.col12);
    put<std::uint64_t>(w.columns, 0x10 * 0x10, c10);
    put<std::uint64_t>(w.columns, 0x10 * 0x10 + 8, 0x200);
    put<std::uint64_t>(w.columns, 0x12 * 0x10, c12);
    put<std::uint64_t>(w.columns, 0x12 * 0x10 + 8, 0x200);
    w.index_ptr = w.index;
    w.columns_ptr = w.columns;
    put<std::uint32_t>(w.entity, bd::kEntityId, 0x40000 | row);
    std::uint8_t* tx = w.tx();
    put<std::uint64_t>(tx, bd::kTxOwner, reinterpret_cast<std::uint64_t>(w.entity));
    put<std::uint64_t>(tx, bd::kTxRatios, reinterpret_cast<std::uint64_t>(w.ratios));
    put<std::int32_t>(tx, bd::kTxGearCount, 7);
    put<std::int32_t>(tx, bd::kTxReverseIndex, 0);
    put<std::int32_t>(tx, bd::kTxFirstForward, 1);
    put<std::int32_t>(tx, bd::kTxGear, 2);
    put<std::int32_t>(tx, bd::kTxTargetGear, 2);
    put<std::int32_t>(tx, bd::kTxMaxGear, 6);
    put<std::int32_t>(tx, bd::kTxMinGear, 0);
    put<std::int32_t>(tx, bd::kTxClutchMode, 0);
    put<float>(tx, bd::kTxClutchEngage, 1.0f);
    put<float>(tx, bd::kTxClutchPos, 1.0f);
    put<float>(tx, bd::kTxClutchTarget, 1.0f);
    put<float>(tx, bd::kTxFinalDrive, 3.9f);
    put<float>(tx, bd::kTxOverallRatio, 2.1f * 3.9f);
    put<std::uint32_t>(w.col12, bd::kCol12EngineCount, 1);
    put<std::uint64_t>(w.col12, bd::kCol12Engines, reinterpret_cast<std::uint64_t>(w.engine));
    put<float>(w.engine, bd::kEngOmega, 300.0f);
    put<float>(w.engine, bd::kEngMaxOmega, 700.0f);
    put<float>(w.engine, bd::kEngIdleOmega, 80.0f);
    put<float>(w.engine, bd::kEngLimitFactor, 1.0f);
    put<float>(w.engine, bd::kEngThrottle, 0.4f);
    put<std::uint64_t>(w.veh_data, bd::kVehDataTx, reinterpret_cast<std::uint64_t>(tx));
    put<std::uint64_t>(w.veh_data, bd::kVehDataEng, reinterpret_cast<std::uint64_t>(w.engine));
    put<std::uint64_t>(w.ctx, bd::kCtxVehData, reinterpret_cast<std::uint64_t>(w.veh_data));
}

struct FakeSource : dt::VehicleSource {
    const void* player = nullptr;
    const void* second = nullptr;
    std::uint32_t gen = 1;
    bool player_vehicle(dt::VehicleRef& out) noexcept override {
        if (!player) return false;
        out.entity = player;
        out.generation = gen;
        return true;
    }
    bool vehicle(std::int32_t handle, dt::VehicleRef& out) noexcept override {
        if (handle == 88 && second) { out.entity = second; out.generation = 1; return true; }   // another vehicle
        if (handle != 77 || !player) return false;   // 77 = the player's car's script handle in this fake
        out.entity = player;
        out.generation = gen;
        return true;
    }
};

static std::uint64_t g_now = 100000;
static std::uint64_t fake_now() noexcept { return g_now; }

// Signature bytes of a site with each wildcard replaced by `fill[i]` (or 0x90).
static std::vector<std::uint8_t> sig_bytes(const char* sig, const std::uint8_t* fill = nullptr) {
    g6rt::scan::Compiled c;
    g6rt::scan::parse(sig, c);
    std::vector<std::uint8_t> out(c.bytes);
    for (size_t i = 0; i < out.size(); ++i)
        if (!c.mask[i]) out[i] = fill ? fill[i] : 0x90;
    return out;
}

// Synthetic bodies (hand-assembled; each comment is the instruction):
//   clutch  (+0x1e fallthrough = mode 1/2, +0x52 = the original's `ja` target for other modes)
static const std::uint8_t kClutchBodyMode12[] = {
    0xC5, 0xFA, 0x10, 0x7C, 0x24, 0x70,                    // vmovss xmm7,[rsp+0x70]  (5th argument)
    0xC5, 0xFA, 0x11, 0xBE, 0x00, 0x01, 0x00, 0x00,        // vmovss [rsi+0x100],xmm7
    0xC5, 0xFA, 0x11, 0x96, 0x04, 0x01, 0x00, 0x00,        // vmovss [rsi+0x104],xmm2
    0xC6, 0x46, 0x6C, 0x5A,                                // mov byte [rsi+0x6c],0x5A
    0xEB, 0x1C };                                          // jmp +0x56
static const std::uint8_t kClutchBodyOther[] = { 0xC6, 0x46, 0x6C, 0xA5 };   // +0x52: mov byte [rsi+0x6c],0xA5
static const std::uint8_t kClutchEpilogue[] = {           // +0x56
    0xC5, 0xF8, 0x28, 0x74, 0x24, 0x20, 0xC5, 0xF8, 0x28, 0x7C, 0x24, 0x30, 0x48, 0x83, 0xC4, 0x40, 0x5E, 0xC3 };
//   upshift (+0x41): record the stack arguments, "fire" (al = 1), epilogue
static const std::uint8_t kUpshiftBody[] = {
    0xC5, 0xFA, 0x10, 0x84, 0x24, 0xA0, 0x00, 0x00, 0x00,  // vmovss xmm0,[rsp+0xa0]  (5th)
    0xC5, 0xFA, 0x11, 0x86, 0x14, 0x01, 0x00, 0x00,        // vmovss [rsi+0x114],xmm0
    0x8A, 0x84, 0x24, 0xA8, 0x00, 0x00, 0x00,              // mov al,[rsp+0xa8]  (6th)
    0x88, 0x86, 0x18, 0x01, 0x00, 0x00,                    // mov [rsi+0x118],al
    0xC6, 0x86, 0x10, 0x01, 0x00, 0x00, 0x01,              // mov byte [rsi+0x110],1  (the original ran)
    0xB0, 0x01,                                            // mov al,1
    0xC5, 0xF8, 0x28, 0x74, 0x24, 0x20, 0xC5, 0xF8, 0x28, 0x7C, 0x24, 0x30, 0xC5, 0x78, 0x28, 0x44, 0x24, 0x40,
    0x48, 0x83, 0xC4, 0x50, 0x5B, 0x5F, 0x5E, 0x41, 0x5E, 0x41, 0x5F, 0xC3 };
//   throttle (+0x3b forward: *rsi = 0.5; +0x43 reverse (jle target): *rsi = -0.5; +0x49 record args, epilogue)
static const std::uint8_t kThrottleBody[] = {
    0xC7, 0x06, 0x00, 0x00, 0x00, 0x3F,                    // +0x3b mov dword [rsi],0.5f
    0xEB, 0x06,                                            // +0x41 jmp +0x49
    0xC7, 0x06, 0x00, 0x00, 0x00, 0xBF,                    // +0x43 mov dword [rsi],-0.5f
    0xC5, 0xFA, 0x10, 0x84, 0x24, 0xA0, 0x00, 0x00, 0x00,  // +0x49 vmovss xmm0,[rsp+0xa0] (5th omega)
    0xC5, 0xFA, 0x11, 0x87, 0x20, 0x01, 0x00, 0x00,        // vmovss [rdi+0x120],xmm0
    0xC5, 0xFA, 0x10, 0x84, 0x24, 0xA8, 0x00, 0x00, 0x00,  // vmovss xmm0,[rsp+0xa8] (6th)
    0xC5, 0xFA, 0x11, 0x87, 0x24, 0x01, 0x00, 0x00,        // vmovss [rdi+0x124],xmm0
    0xC5, 0xFA, 0x10, 0x84, 0x24, 0xC0, 0x00, 0x00, 0x00,  // vmovss xmm0,[rsp+0xc0] (9th dt)
    0xC5, 0xFA, 0x11, 0x87, 0x28, 0x01, 0x00, 0x00,        // vmovss [rdi+0x128],xmm0
    0xC5, 0xF8, 0x28, 0x74, 0x24, 0x20, 0xC5, 0xF8, 0x28, 0x7C, 0x24, 0x30, 0xC5, 0x78, 0x28, 0x44, 0x24, 0x40,
    0x48, 0x83, 0xC4, 0x50, 0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5E, 0xC3 };
//   prestep (+0x7f): call [ctx+0x18](ctx) like the real one calls the throttle and clutch functions, record the max
//   gear limit it saw, integrate (eng+0x34 = 100), record dt, epilogue copied from 0x14519bb2c
static const std::uint8_t kPrestepBody[] = {
    0x48, 0x89, 0xF1,                                      // mov rcx,rsi
    0xFF, 0x56, 0x18,                                      // call [rsi+0x18]
    0x48, 0x8B, 0x4E, 0x10,                                // mov rcx,[rsi+0x10]
    0x48, 0x8B, 0x81, 0xA0, 0x02, 0x00, 0x00,              // mov rax,[rcx+0x2a0]
    0x4C, 0x8B, 0x81, 0xA8, 0x02, 0x00, 0x00,              // mov r8,[rcx+0x2a8]
    0x41, 0x8B, 0x90, 0xD8, 0x00, 0x00, 0x00,              // mov edx,[r8+0xd8]
    0x41, 0x89, 0x90, 0x30, 0x01, 0x00, 0x00,              // mov [r8+0x130],edx
    0xC7, 0x40, 0x34, 0x00, 0x00, 0xC8, 0x42,              // mov dword [rax+0x34],100.0f
    0xC5, 0xFA, 0x10, 0x84, 0x24, 0xD0, 0x01, 0x00, 0x00,  // vmovss xmm0,[rsp+0x1d0] (9th dt)
    0xC4, 0xC1, 0x7A, 0x11, 0x80, 0x34, 0x01, 0x00, 0x00,  // vmovss [r8+0x134],xmm0
    0xC5, 0xF8, 0x28, 0xB4, 0x24, 0xA0, 0x00, 0x00, 0x00, 0xC5, 0xF8, 0x28, 0xBC, 0x24, 0xB0, 0x00, 0x00, 0x00, 0xC5, 0x78, 0x28,
    0x84, 0x24, 0xC0, 0x00, 0x00, 0x00, 0xC5, 0x78, 0x28, 0x8C, 0x24, 0xD0, 0x00, 0x00, 0x00, 0xC5, 0x78, 0x28, 0x94, 0x24, 0xE0,
    0x00, 0x00, 0x00, 0xC5, 0x78, 0x28, 0x9C, 0x24, 0xF0, 0x00, 0x00, 0x00, 0xC5, 0x78, 0x28, 0xA4, 0x24, 0x00, 0x01, 0x00, 0x00,
    0xC5, 0x78, 0x28, 0xAC, 0x24, 0x10, 0x01, 0x00, 0x00, 0xC5, 0x78, 0x28, 0xB4, 0x24, 0x20, 0x01, 0x00, 0x00, 0xC5, 0x78, 0x28,
    0xBC, 0x24, 0x30, 0x01, 0x00, 0x00, 0x48, 0x81, 0xC4, 0x48, 0x01, 0x00, 0x00, 0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5C, 0x41, 0x5D,
    0x41, 0x5E, 0x41, 0x5F, 0xC3 };

using PrestepF = void (*)(void*, float, float, std::uint32_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
using ThrottleF = void (*)(void*, float*, float, std::uint32_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
using ClutchF = void (*)(void*, float, float, float, std::uint64_t);
using UpshiftF = bool (*)(void*, float, float, float, std::uint64_t, std::uint64_t);

static std::uint64_t fbits(float f) { std::uint32_t u; std::memcpy(&u, &f, 4); return 0xABCD000000000000ull | u; }   // garbage high half

struct Fake {
    std::uint8_t* P = nullptr;
    void* prestep = nullptr; void* throttle = nullptr; void* clutch = nullptr; void* upshift = nullptr;
    std::uint32_t data = 0;   // the dword the upshift's `mov eax,[rip+x]` reads
};
static FakeWorld* g_w = nullptr;
static Fake g_fake;
static float g_cb_throttle = 0.0f;
// What the real pre-step does between its prologue and the integration: shape the throttle, then the clutch.
static void prestep_callback(void* ctx) {
    (void)ctx;
    float thr = 0.9f;   // the driver's input; the fake shaping writes 0.5 (forward) / -0.5 (reverse)
    reinterpret_cast<ThrottleF>(g_fake.throttle)(g_w->tx(), &thr, 0.0f, 1, fbits(get<float>(g_w->engine, bd::kEngOmega)), fbits(330.0f),
                                                  0, fbits(0.5f), fbits(0.004f));
    g_cb_throttle = thr;
    reinterpret_cast<ClutchF>(g_fake.clutch)(g_w->tx(), 1.0f, 2.0f, 3.0f, fbits(5.0f));
}

static bool build_fake(Fake& f, const std::uint8_t* dump_img) {
    f.P = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x4000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!f.P) return false;
    std::memset(f.P, 0xCC, 0x4000);
    auto place = [&](std::uint32_t off, const bd::Site& s, std::vector<std::uint8_t> head) {
        if (dump_img) {   // the prologue copied byte-exact from the exe file must equal the pinned constants
            CHECK(std::memcmp(dump_img + s.rva, s.prologue, s.prologue_len) == 0, "%s: exe prologue == pinned bytes", s.name);
            g6rt::scan::Compiled c;
            g6rt::scan::parse(s.signature, c);
            for (size_t i = 0; i < head.size(); ++i)
                if (c.mask[i]) head[i] = dump_img[s.rva + i];   // concrete bytes from the file
            std::memcpy(head.data(), dump_img + s.rva, s.prologue_len);
        }
        std::memcpy(f.P + off, head.data(), head.size());
        return f.P + off;
    };
    // clutch @0x000
    {
        std::vector<std::uint8_t> h = sig_bytes(bd::kClutch.signature);
        f.clutch = place(0x000, bd::kClutch, h);
        std::memcpy(f.P + 0x000 + h.size(), kClutchBodyMode12, sizeof kClutchBodyMode12);
        std::memcpy(f.P + 0x52, kClutchBodyOther, sizeof kClutchBodyOther);
        std::memcpy(f.P + 0x56, kClutchEpilogue, sizeof kClutchEpilogue);
    }
    // upshift @0x200: of the 13 wildcards, +0x22..+0x25 are the disp32 of `mov ecx,[rip+x]` (pointed at our data dword)
    // and +0x26..+0x2e the host-rewritable gs:[0x58] load (a 9-byte NOP here); the trailing `8B 05` gets a disp32 too
    {
        std::uint8_t fill[0x40] = {};
        const std::int32_t d1 = static_cast<std::int32_t>(0x3000 - (0x200 + 0x26));
        std::memcpy(fill + 0x22, &d1, 4);
        const std::uint8_t nop9[9] = { 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 };
        std::memcpy(fill + 0x26, nop9, sizeof nop9);
        std::vector<std::uint8_t> h = sig_bytes(bd::kUpshift.signature, fill);
        f.upshift = place(0x200, bd::kUpshift, h);   // wildcards keep the fill: the file's operands are never executed
        const std::int32_t rel = static_cast<std::int32_t>(0x3000 - (0x200 + 0x41));
        std::memcpy(f.P + 0x200 + 0x3d, &rel, 4);
        std::memcpy(f.P + 0x200 + 0x41, kUpshiftBody, sizeof kUpshiftBody);
    }
    // throttle @0x400: the jle rel32 at +0x37 goes to the reverse block at +0x43
    {
        std::vector<std::uint8_t> h = sig_bytes(bd::kThrottle.signature);
        f.throttle = place(0x400, bd::kThrottle, h);
        const std::int32_t rel = 0x43 - 0x3b;
        std::memcpy(f.P + 0x400 + 0x37, &rel, 4);
        std::memcpy(f.P + 0x400 + 0x3b, kThrottleBody, sizeof kThrottleBody);
    }
    // prestep @0x800
    {
        std::vector<std::uint8_t> h = sig_bytes(bd::kPrestep.signature);
        f.prestep = place(0x800, bd::kPrestep, h);
        std::memcpy(f.P + 0x800 + h.size(), kPrestepBody, sizeof kPrestepBody);
    }
    std::memcpy(f.P + 0x3000, &f.data, 4);
    DWORD old;
    VirtualProtect(f.P, 0x4000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), f.P, 0x4000);
    return true;
}

static void test_fake_hooks(const std::uint8_t* dump_img) {
    static FakeWorld w;
    g_w = &w;
    world_init(w, 5);
    Fake& f = g_fake;
    CHECK(build_fake(f, dump_img), "fake image");
    if (!f.P) return;
    put<std::uint64_t>(w.ctx, 0x18, reinterpret_cast<std::uint64_t>(&prestep_callback));
    std::uint8_t* tx = w.tx();

    // the fake functions behave as designed before any hook
    put<std::int32_t>(tx, bd::kTxClutchMode, 0);
    reinterpret_cast<ClutchF>(f.clutch)(tx, 1.0f, 2.0f, 3.0f, fbits(5.0f));
    CHECK(tx[bd::kTxSlipFlag] == 0xA5, "fake clutch: mode 0 takes the other path");
    put<std::int32_t>(tx, bd::kTxClutchMode, 2);
    reinterpret_cast<ClutchF>(f.clutch)(tx, 1.0f, 2.0f, 3.0f, fbits(5.0f));
    CHECK(tx[bd::kTxSlipFlag] == 0x5A && approx(get<float>(tx, 0x100), 5.0f) && approx(get<float>(tx, 0x104), 2.0f), "fake clutch: mode 2 path, args");
    put<std::int32_t>(tx, bd::kTxClutchMode, 0);
    CHECK(reinterpret_cast<UpshiftF>(f.upshift)(tx, 1, 2, 3, fbits(7.0f), 0x55) && tx[0x110] == 1 && approx(get<float>(tx, 0x114), 7.0f) &&
          tx[0x118] == 0x55, "fake upshift fires and sees its stack arguments");
    tx[0x110] = 0;
    float thr = 0.9f;
    reinterpret_cast<ThrottleF>(f.throttle)(tx, &thr, 0, 1, fbits(300), fbits(330), 0, fbits(0.5f), fbits(0.004f));
    CHECK(approx(thr, 0.5f) && approx(get<float>(tx, 0x120), 300) && approx(get<float>(tx, 0x124), 330) && approx(get<float>(tx, 0x128), 0.004f),
          "fake throttle: forward shaping and arguments");

    // resolve a Sites struct by hand over the fake image (resolve_sites itself is tested on the real file below)
    dt::Sites s;
    s.prestep = f.prestep; s.throttle = f.throttle; s.clutch = f.clutch; s.upshift = f.upshift;
    s.row_stride = &w.row_stride;
    s.index_table = &w.index_ptr;
    s.column_table = &w.columns_ptr;
    s.ok = true;
    CHECK(dt::component(s, w.entity, 0x10) == w.col10 && dt::component(s, w.entity, 0x12) == w.col12, "component lookup");
    put<std::uint32_t>(w.entity, bd::kEntityId, 0x20005);
    CHECK(dt::component(s, w.entity, 0x10) == nullptr, "component lookup refuses another id kind");
    put<std::uint32_t>(w.entity, bd::kEntityId, 0x40005);
    w.index[5 * w.row_stride + 0x12] = 0xffff;
    CHECK(dt::component(s, w.entity, 0x12) == nullptr, "component lookup: no slot");
    w.index[5 * w.row_stride + 0x12] = 0;

    static FakeSource src;
    src.player = nullptr;
    dt::Config cfg;
    cfg.now_ms = &fake_now;
    cfg.install_sync = true;
    char rep[256];
    std::uint8_t saved[4][24];   // the original bytes of each site before any hook
    std::memcpy(saved[0], f.prestep, 19); std::memcpy(saved[1], f.throttle, 16); std::memcpy(saved[2], f.clutch, 17); std::memcpy(saved[3], f.upshift, 17);
    CHECK(dt::start(s, &src, cfg, rep, sizeof rep), "start: %s", rep);
    CHECK(!dt::start(s, &src, cfg, rep, sizeof rep), "second start refused");

    dt::Reading r;
    CHECK(dt::read(dt::kPlayerVehicle, r) == G6_E_INVALID_ARG, "no player vehicle");
    src.player = w.entity;
    CHECK(dt::read(dt::kPlayerVehicle, r) == G6_OK && r.valid && r.gear == 2 && r.target_gear == 2 && r.gear_count == 7 && r.forward_gears == 6 &&
          r.reverse_index == 0 && r.ratio_count == 7 && approx(r.ratios[0], -3.2f) && approx(r.final_drive, 3.9f) && approx(r.engine_rad_s, 300) &&
          approx(r.engine_rpm, 300 * 9.549296f, 0.05f) && approx(r.rev_limit_rad_s, 700) && approx(r.idle_rad_s, 80) && r.engine_count == 1 &&
          r.live_targets == 0, "read the player's car");
    CHECK(dt::read(77, r) == G6_OK && r.valid, "read by handle");
    CHECK(dt::read(78, r) == G6_E_INVALID_ARG, "unknown handle");
    CHECK(dt::stats().hooks == dt::HookState::off, "no hook before the first target");

    // a garbage layout is refused by read() and by set_targets()
    put<std::int32_t>(tx, bd::kTxGearCount, 40);
    CHECK(dt::read(dt::kPlayerVehicle, r) == G6_E_INVALID_ARG && !r.valid, "implausible gear count");
    dt::TargetRequest q;
    q.set = dt::kGear;
    q.gear = 3;
    CHECK(dt::set_targets(dt::kPlayerVehicle, q) == G6_E_INVALID_ARG, "targets refused on a garbage layout");
    put<std::int32_t>(tx, bd::kTxGearCount, 7);
    tx[bd::kTxContinuous] = 1;
    CHECK(dt::set_targets(dt::kPlayerVehicle, q) == G6_E_INVALID_ARG, "targets refused on a continuous-ratio vehicle");
    tx[bd::kTxContinuous] = 0;
    q.gear = 9;
    CHECK(dt::set_targets(dt::kPlayerVehicle, q) == G6_E_INVALID_ARG, "gear 9 does not exist");
    q.gear = 0;
    CHECK(dt::set_targets(dt::kPlayerVehicle, q) == G6_E_INVALID_ARG, "gear 0 (neutral) is not a gear");
    src.second = w.entity + 0x100;   // handle 88: another vehicle (player_only refuses it before any lookup)
    q.gear = 3;
    CHECK(dt::set_targets(88, q) == G6_E_INVALID_ARG, "player_only: another vehicle is refused");
    CHECK(dt::stats().hooks == dt::HookState::off && std::memcmp(saved[0], f.prestep, 19) == 0, "refused targets install nothing");
    src.gen = 2;   // handle 77 resolves to generation 2 now, the player too: fine
    CHECK(dt::set_targets(77, q) == G6_OK, "set by handle when it is the player's car");
    CHECK(dt::stats().hooks == dt::HookState::live, "hooks live after the first accepted target (%s)", dt::stats().hook_error);
    dt::clear_targets(77);
    src.gen = 1;

    // ---- the substep sequence
    q = dt::TargetRequest{};
    q.set = dt::kGear | dt::kClutch | dt::kShiftTime;
    q.gear = 4;          // index 4
    q.clutch = 0.25f;
    q.shift_time_s = 0.010f;
    CHECK(dt::set_targets(dt::kPlayerVehicle, q) == G6_OK, "gear 4, clutch 0.25, shift 10 ms");
    CHECK(std::memcmp(saved[0], f.prestep, 5) != 0 && std::memcmp(saved[1], f.throttle, 5) != 0 && std::memcmp(saved[2], f.clutch, 5) != 0 &&
          std::memcmp(saved[3], f.upshift, 5) != 0, "all four sites patched");

    PrestepF pre = reinterpret_cast<PrestepF>(f.prestep);
    auto substep = [&](float dt_s) { pre(w.ctx, 0.9f, 0.0f, 1, 0, fbits(1.0f), 0, 0, fbits(dt_s)); };
    put<std::int32_t>(tx, bd::kTxClutchMode, 0);
    substep(0.004f);
    CHECK(get<std::int32_t>(tx, bd::kTxMaxGear) == 4 && get<std::int32_t>(tx, bd::kTxMinGear) == 4 && get<std::int32_t>(tx, 0x130) == 4,
          "gear pin written before the original ran");
    CHECK(approx(get<float>(tx, 0x134), 0.004f), "pre-step dt forwarded (9th argument)");
    CHECK(get<std::int32_t>(tx, bd::kTxClutchMode) == 1 && tx[bd::kTxSlipFlag] == 0x5A, "clutch mode forced to 1 before the stick/slip test");
    CHECK(approx(get<float>(tx, bd::kTxClutchEngage), 0.25f) && approx(get<float>(tx, bd::kTxClutchPos), 0.25f) &&
          approx(get<float>(tx, bd::kTxClutchTarget), 0.25f), "clutch engagement written");
    CHECK(approx(get<float>(tx, 0x100), 5.0f) && approx(get<float>(tx, 0x104), 2.0f), "clutch arguments forwarded");
    CHECK(approx(g_cb_throttle, 0.5f), "no throttle target: the game's shaping stands");
    CHECK(approx(get<float>(w.engine, bd::kEngOmega), 100.0f), "no engine target: the integration stands");
    // the instant upshift is blocked while the gear target lives
    tx[0x110] = 0;
    CHECK(!reinterpret_cast<UpshiftF>(f.upshift)(tx, 1, 2, 3, fbits(7.0f), 1) && tx[0x110] == 0, "instant upshift blocked (original not called)");
    // shift: c4 = 2, cc = 4 (the clamp would have set it) -> timer held at 0, then engage-now after 10 ms
    put<std::int32_t>(tx, bd::kTxTargetGear, 4);
    put<float>(tx, bd::kTxShiftTimer, 0.003f);
    substep(0.004f);
    CHECK(get<float>(tx, bd::kTxShiftTimer) == 0.0f, "shift timer held while our time runs (4 ms of 10)");
    substep(0.004f);
    CHECK(get<float>(tx, bd::kTxShiftTimer) == 0.0f, "held (8 ms)");
    substep(0.004f);
    CHECK(get<float>(tx, bd::kTxShiftTimer) == bd::kShiftEngageNow, "engage now (12 ms >= 10 ms)");
    put<std::int32_t>(tx, bd::kTxGear, 4);   // the gearbox engaged
    put<float>(tx, bd::kTxShiftTimer, 0.0f);
    substep(0.004f);
    CHECK(get<float>(tx, bd::kTxShiftTimer) == 0.0f, "no shift in progress: timer untouched");

    // ---- throttle: absolute blip, then scale + max, reverse clamp, limiter bounce
    g_now += 10;
    q = dt::TargetRequest{};
    q.set = dt::kGear | dt::kClutch | dt::kThrottle;
    q.gear = 4; q.clutch = 0.0f;
    q.throttle_mode = dt::ThrottleMode::absolute;
    q.throttle_value = 1.0f;
    CHECK(dt::set_targets(dt::kPlayerVehicle, q) == G6_OK, "blip: clutch open, throttle 1");
    substep(0.004f);
    CHECK(approx(g_cb_throttle, 1.0f), "absolute throttle replaces the shaped value");
    q.throttle_mode = dt::ThrottleMode::scale;
    q.throttle_value = 1.0f; q.throttle_min = 0.0f; q.throttle_max = 0.2f;
    dt::set_targets(dt::kPlayerVehicle, q);
    substep(0.004f);
    CHECK(approx(g_cb_throttle, 0.2f), "scale with max");
    // reverse: c4 = reverse index -> the fake shaping writes -0.5; forward-gear clamp keeps it, all-gears clamp zeroes it
    put<std::int32_t>(tx, bd::kTxGear, 0);
    put<std::int32_t>(tx, bd::kTxTargetGear, 0);
    q = dt::TargetRequest{};
    q.clear = dt::kThrottle;   // the scale target above would turn -0.5 into 0 by itself
    q.set = dt::kReverseClamp;
    q.reverse_clamp = dt::ReverseClamp::forward_gears;
    dt::set_targets(dt::kPlayerVehicle, q);
    substep(0.004f);
    CHECK(approx(g_cb_throttle, -0.5f), "reverse gear: forward-gear clamp leaves the negative throttle");
    q.reverse_clamp = dt::ReverseClamp::all_gears;
    dt::set_targets(dt::kPlayerVehicle, q);
    substep(0.004f);
    CHECK(approx(g_cb_throttle, 0.0f), "all-gears clamp");
    put<std::int32_t>(tx, bd::kTxGear, 4);
    put<std::int32_t>(tx, bd::kTxTargetGear, 4);
    q.clear = dt::kReverseClamp | dt::kThrottle;
    q.set = dt::kLimiter;
    q.limiter_rad_s = 650.0f; q.limiter_band_rad_s = 30.0f;
    dt::set_targets(dt::kPlayerVehicle, q);
    const float omegas[] = { 640, 655, 630, 619, 640 };
    const float want[] = { 0.5f, 0.0f, 0.0f, 0.5f, 0.5f };
    bool bounce_ok = true;
    for (int i = 0; i < 5; ++i) {
        put<float>(w.engine, bd::kEngOmega, omegas[i]);   // the callback passes eng+0x34 as the 5th argument
        substep(0.004f);
        bounce_ok &= approx(g_cb_throttle, want[i]);
    }
    CHECK(bounce_ok, "limiter bounce through the hook");

    // ---- engine speed: only while the clutch is open
    g_now += 10;
    q = dt::TargetRequest{};
    q.set = dt::kGear | dt::kClutch | dt::kEngine;
    q.gear = 4; q.clutch = 0.0f;
    q.engine_mode = dt::EngineMode::absolute;
    q.engine_rad_s = 420.0f;
    dt::set_targets(dt::kPlayerVehicle, q);
    substep(0.004f);
    CHECK(approx(get<float>(w.engine, bd::kEngOmega), 420.0f), "absolute engine target with the clutch open");
    q.clutch = 1.0f;
    dt::set_targets(dt::kPlayerVehicle, q);
    substep(0.004f);
    CHECK(approx(get<float>(w.engine, bd::kEngOmega), 100.0f), "clutch closed: the engine target is not applied");
    q.clutch = 0.0f;
    q.engine_rad_s = 5000.0f;
    dt::set_targets(dt::kPlayerVehicle, q);
    substep(0.004f);
    CHECK(approx(get<float>(w.engine, bd::kEngOmega), 700.0f), "engine target clamped to the rev limit");
    // match 2nd gear: veh omega at engine 330 (callback), overall ratio 2.1*3.9 -> wheel 40.29; 2nd = index 2 ratio 2.1
    q.engine_mode = dt::EngineMode::match_gear;
    q.engine_match_gear = 3;   // index 3, ratio 1.5
    q.engine_offset_rad_s = 5.0f;
    dt::set_targets(dt::kPlayerVehicle, q);
    substep(0.004f);
    const float want_match = 330.0f / (2.1f * 3.9f) * 1.5f * 3.9f + 5.0f;
    CHECK(approx(get<float>(w.engine, bd::kEngOmega), want_match, 0.01f), "rev match to 3rd: %.3f (want %.3f)", get<float>(w.engine, bd::kEngOmega), want_match);

    // ---- lapse: no refresh for > lapse -> originals restored at the next substep, the upshift passes again
    put<std::int32_t>(tx, bd::kTxMaxGear, 4);
    g_now += dt::kDefaultLapseMs + 1;
    substep(0.004f);
    CHECK(get<std::int32_t>(tx, bd::kTxMaxGear) == 6 && get<std::int32_t>(tx, bd::kTxMinGear) == 0, "gear limits restored on lapse");
    CHECK(get<std::int32_t>(tx, bd::kTxClutchMode) == 0, "clutch mode restored on lapse");
    CHECK(approx(g_cb_throttle, 0.5f) && approx(get<float>(w.engine, bd::kEngOmega), 100.0f), "throttle and engine back to the game");
    CHECK(reinterpret_cast<UpshiftF>(f.upshift)(tx, 1, 2, 3, fbits(7.0f), 1) && tx[0x110] == 1, "instant upshift passes again");
    dt::tick();
    CHECK(dt::stats().live_slots == 0, "slot freed after the restore");

    // ---- owner check: the tx now belongs to another entity -> nothing applied
    q = dt::TargetRequest{};
    q.set = dt::kGear;
    q.gear = 2;
    dt::set_targets(dt::kPlayerVehicle, q);
    static std::uint8_t other[0x200] = {};
    put<std::uint32_t>(other, bd::kEntityId, 0x40005);
    put<std::uint64_t>(tx, bd::kTxOwner, reinterpret_cast<std::uint64_t>(other));
    const std::uint64_t om = dt::stats().owner_mismatch;
    substep(0.004f);
    CHECK(get<std::int32_t>(tx, bd::kTxMaxGear) == 6 && dt::stats().owner_mismatch > om, "another owner: no write");
    put<std::uint64_t>(tx, bd::kTxOwner, reinterpret_cast<std::uint64_t>(w.entity));

    // ---- stop: a pending restore the physics side never got to is restored from the stopping thread
    substep(0.004f);   // pins gear 2 and saves 6/0
    CHECK(get<std::int32_t>(tx, bd::kTxMaxGear) == 2, "pinned again");
    dt::stop("test", 0);   // wait 0: no substep runs, so the stop thread restores
    CHECK(get<std::int32_t>(tx, bd::kTxMaxGear) == 6 && get<std::int32_t>(tx, bd::kTxMinGear) == 0, "stop restores from its own thread");
    CHECK(std::memcmp(saved[0], f.prestep, 19) == 0 && std::memcmp(saved[1], f.throttle, 16) == 0 && std::memcmp(saved[2], f.clutch, 17) == 0 &&
          std::memcmp(saved[3], f.upshift, 17) == 0, "stop restored every original byte");
    CHECK(dt::stats().hooks == dt::HookState::removed, "hooks removed");
    put<std::int32_t>(tx, bd::kTxClutchMode, 0);
    reinterpret_cast<ClutchF>(f.clutch)(tx, 1.0f, 2.0f, 3.0f, fbits(5.0f));
    CHECK(tx[bd::kTxSlipFlag] == 0xA5, "unhooked clutch behaves as before");
    CHECK(dt::set_targets(dt::kPlayerVehicle, q) == G6_E_NOT_IMPLEMENTED, "targets refused after stop");

    // ---- restart: hooks re-enable on first use; player_only refuses another vehicle
    CHECK(dt::start(s, &src, cfg, rep, sizeof rep), "restart: %s", rep);
    CHECK(dt::set_targets(dt::kPlayerVehicle, q) == G6_OK && dt::stats().hooks == dt::HookState::live, "hooks live again");
    substep(0.004f);
    CHECK(get<std::int32_t>(tx, bd::kTxMaxGear) == 2, "pin after restart");
    g_now += 1000;
    substep(0.004f);   // lapse -> restore by the physics side
    CHECK(get<std::int32_t>(tx, bd::kTxMaxGear) == 6, "restored by the physics side before stop");
    dt::stop("test end", 50);
    CHECK(get<std::int32_t>(tx, bd::kTxMaxGear) == 6 && std::memcmp(saved[0], f.prestep, 19) == 0, "final stop");

    // ---- gating: a disabled hook refuses the targets that need it
    dt::Config c2 = cfg;
    c2.hook_clutch = false;
    CHECK(dt::start(s, &src, c2, rep, sizeof rep), "start without the clutch hook");
    dt::TargetRequest qc;
    qc.set = dt::kClutch;
    qc.clutch = 0.5f;
    CHECK(dt::set_targets(dt::kPlayerVehicle, qc) == G6_E_NOT_IMPLEMENTED, "clutch target refused when its hook is off");
    dt::stop("gating", 0);
    dt::Config c3 = cfg;
    c3.hook_upshift = false;
    CHECK(!dt::start(s, &src, c3, rep, sizeof rep), "the gear pin without the upshift gate is refused at start");
    std::printf("fake-image hooks: done (%s)\n", dump_img ? "prologues from the exe file" : "prologues from the pinned constants");
}

// ------------------------------------------------------------------ dump (optional)
static std::uint8_t* map_image(std::size_t& img_size, const std::uint8_t*& tlo, const std::uint8_t*& thi) {
    char dir[1024];
    if (!GetEnvironmentVariableA("G6_DUMP", dir, sizeof dir)) return nullptr;
    char path[1100];
    std::snprintf(path, sizeof path, "%s\\game_scarlett_master.exe", dir);
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE, "open %s", path);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER sz; GetFileSizeEx(f, &sz);
    std::vector<std::uint8_t> file(static_cast<size_t>(sz.QuadPart));
    DWORD got = 0; size_t off = 0;
    while (off < file.size() && ReadFile(f, file.data() + off, static_cast<DWORD>(std::min<size_t>(1u << 26, file.size() - off)), &got, nullptr) && got)
        off += got;
    CloseHandle(f);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + dos->e_lfanew);
    img_size = nt->OptionalHeader.SizeOfImage;
    auto* img = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, img_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(img != nullptr, "alloc image");
    if (!img) return nullptr;
    std::memcpy(img, file.data(), nt->OptionalHeader.SizeOfHeaders);
    const auto* sh = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const size_t n = std::min<size_t>(sh[i].SizeOfRawData, sh[i].Misc.VirtualSize);
        if (sh[i].PointerToRawData + n <= file.size() && sh[i].VirtualAddress + n <= img_size)
            std::memcpy(img + sh[i].VirtualAddress, file.data() + sh[i].PointerToRawData, n);
    }
    const auto* ish = IMAGE_FIRST_SECTION(reinterpret_cast<const IMAGE_NT_HEADERS64*>(img + reinterpret_cast<const IMAGE_DOS_HEADER*>(img)->e_lfanew));
    tlo = img + ish[0].VirtualAddress;
    thi = tlo + ish[0].Misc.VirtualSize;
    return img;
}

// Direct callers (E8/E9 rel32) of `rva` over [tlo, thi): the evidence that each hook site has only the callers the
// prototypes were confirmed at.
static std::vector<std::uint32_t> direct_branches(const std::uint8_t* img, const std::uint8_t* tlo, const std::uint8_t* thi, std::uint32_t rva) {
    std::vector<std::uint32_t> out;
    for (const std::uint8_t* p = tlo; p + 5 <= thi; ++p) {
        if (*p != 0xE8 && *p != 0xE9) continue;
        std::int32_t rel;
        std::memcpy(&rel, p + 1, 4);
        if ((p - img) + 5 + static_cast<std::int64_t>(rel) == rva) out.push_back(static_cast<std::uint32_t>(p - img));
    }
    return out;
}

static void test_dump(std::uint8_t* img, std::size_t size, const std::uint8_t* tlo, const std::uint8_t* thi) {
    dt::Sites s;
    const ULONGLONG t0 = GetTickCount64();
    const bool ok = dt::resolve_sites(img, size, tlo, thi, s);
    std::printf("dump: resolve_sites (%llu ms): %s\n", static_cast<unsigned long long>(GetTickCount64() - t0), s.why);
    CHECK(ok && s.ok, "resolve_sites on the exe file: %s", s.why);
    CHECK(s.prestep == img + 0x519b420 && s.throttle == img + 0x519da80 && s.clutch == img + 0x519c6a0 && s.upshift == img + 0x519b080,
          "site RVAs");
    CHECK(reinterpret_cast<const std::uint8_t*>(s.row_stride) == img + 0xabbdfe4 && reinterpret_cast<const std::uint8_t*>(s.index_table) == img + 0xabbdff0 &&
          reinterpret_cast<const std::uint8_t*>(s.column_table) == img + 0xabbe000, "component globals");
    const struct { std::uint32_t rva; std::vector<std::uint32_t> want; const char* name; } callers[] = {
        { 0x519b420, { 0x26fa7a, 0x5190ac6 }, "pre-step" },
        { 0x519da80, { 0x519b73e }, "throttle" },
        { 0x519c6a0, { 0x519c615 }, "clutch (tail jump)" },
        { 0x519b080, { 0x5199df6 }, "instant upshift" },
    };
    for (const auto& c : callers) {
        const auto got = direct_branches(img, tlo, thi, c.rva);
        CHECK(got == c.want, "%s: %zu direct branch(es) to rva 0x%x (want %zu)", c.name, got.size(), c.rva, c.want.size());
    }
    // no absolute pointer to any site anywhere in the image (not virtual, not in a table)
    for (std::uint32_t rva : { 0x519b420u, 0x519da80u, 0x519c6a0u, 0x519b080u }) {
        const std::uint64_t va = 0x140000000ull + rva;
        unsigned n = 0;
        for (std::size_t i = 0; i + 8 <= size; i += 1)
            if (img[i] == static_cast<std::uint8_t>(va) && std::memcmp(img + i, &va, 8) == 0) ++n;
        CHECK(n == 0, "rva 0x%x: %u absolute pointer(s) in the image", rva, n);
    }
    // a changed pin byte is refused
    const std::uint8_t keep = img[0x519a547 + 2];
    img[0x519a547 + 2] = 0xDC;
    dt::Sites bad;
    CHECK(!dt::resolve_sites(img, size, tlo, thi, bad) && std::strstr(bad.why, "clamp"), "a changed pin is refused: %s", bad.why);
    img[0x519a547 + 2] = keep;
    // the host's TLS rewrite of the upshift's gs:[0x58] load (G-091: call <thunk>; nop4) must not matter
    std::uint8_t* gs = img + 0x519b080 + 0x26;
    CHECK(gs[0] == 0x65 && gs[1] == 0x48 && gs[2] == 0x8B && gs[3] == 0x14 && gs[4] == 0x25, "gs:[0x58] load at upshift+0x26");
    const std::uint8_t rewrite[9] = { 0xE8, 0x11, 0x22, 0x33, 0x04, 0x0F, 0x1F, 0x40, 0x00 };
    std::memcpy(gs, rewrite, 9);
    dt::Sites hs;
    CHECK(dt::resolve_sites(img, size, tlo, thi, hs) && hs.upshift == img + 0x519b080, "simulated host rewrite: %s", hs.why);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    test_gears();
    test_throttle();
    test_bounce();
    test_rev_match();
    test_table();
    test_seqlock();
    test_table_threads();
    std::size_t size = 0;
    const std::uint8_t *tlo = nullptr, *thi = nullptr;
    std::uint8_t* img = map_image(size, tlo, thi);
    if (!img) std::printf("dump: skipped (G6_DUMP not set); fake image built from the pinned constants\n");
    test_fake_hooks(img);
    if (img) {
        test_dump(img, size, tlo, thi);
        VirtualFree(img, 0, MEM_RELEASE);
    }
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
