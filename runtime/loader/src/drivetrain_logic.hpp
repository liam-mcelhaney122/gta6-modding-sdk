// Drivetrain module, pure parts: gear numbering, throttle composition, limiter bounce, rev match, shift timer and the
// per-vehicle target table. Nothing here touches game memory; drivetrain_test.cpp checks all of it offline.
#pragma once
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace g6rt::drivetrain {

// ---------------------------------------------------------------- gear numbering
// API gear numbers: -1 = reverse, 1..N = forward gears from the first forward index (tx+0xe8). There is no neutral
// gear: neutral is the clutch held open (04 §5). 0 is "not a numbered gear" (an index between reverse and first forward,
// or an implausible layout) and is never accepted as a target.
struct GearLayout {
    std::int32_t count = 0;          // tx+0xd4
    std::int32_t reverse_index = -1; // tx+0xe4, -1 = no reverse
    std::int32_t first_forward = 0;  // tx+0xe8
};
inline bool layout_ok(const GearLayout& g, std::int32_t max_gears) noexcept {
    if (g.count <= 0 || g.count > max_gears) return false;
    if (g.first_forward < 0 || g.first_forward >= g.count) return false;
    if (g.reverse_index < -1 || g.reverse_index >= g.count) return false;
    return g.reverse_index < g.first_forward;   // the code tests c4 <= e4 for reverse and c4 > e4 for forward
}
inline std::int32_t forward_gears(const GearLayout& g) noexcept { return g.count - g.first_forward; }
// gear number -> ratio index, or -1 if it does not exist on this vehicle
inline std::int32_t gear_to_index(const GearLayout& g, std::int32_t gear, std::int32_t max_gears) noexcept {
    if (!layout_ok(g, max_gears)) return -1;
    if (gear == -1) return g.reverse_index;   // -1 when the vehicle has none
    if (gear >= 1 && gear <= forward_gears(g)) return g.first_forward + gear - 1;
    return -1;
}
inline std::int32_t index_to_gear(const GearLayout& g, std::int32_t index, std::int32_t max_gears) noexcept {
    if (!layout_ok(g, max_gears) || index < 0 || index >= g.count) return 0;
    if (index == g.reverse_index) return -1;
    if (index >= g.first_forward) return index - g.first_forward + 1;
    return 0;
}

// ---------------------------------------------------------------- throttle
enum class ThrottleMode : std::uint32_t { absolute = 0, scale = 1 };
// absolute: the value replaces the game's shaped throttle (clamped to [-1, 1]); scale: game * value, then clamped to
// [min, max] (each within [-1, 1]). Non-finite inputs yield the game's value unchanged.
inline float compose_throttle(float game, ThrottleMode mode, float value, float lo, float hi) noexcept {
    if (!std::isfinite(game) || !std::isfinite(value)) return game;
    auto clamp = [](float v, float a, float b) { return v < a ? a : (v > b ? b : v); };
    if (mode == ThrottleMode::absolute) return clamp(value, -1.0f, 1.0f);
    if (!std::isfinite(lo) || !std::isfinite(hi)) return game;
    lo = clamp(lo, -1.0f, 1.0f);
    hi = clamp(hi, -1.0f, 1.0f);
    if (lo > hi) { const float t = lo; lo = hi; hi = t; }
    return clamp(game * value, lo, hi);
}

// The engine uses |throttle| (0x14519bf20), so a negative throttle (the drive task turns the brake into negative
// throttle below a speed threshold, part 03) drives the car in whatever gear is pinned. forward_gears: negative -> 0
// when the current gear is not reverse; all_gears: negative -> 0 always (the mod drives reverse with a positive input).
enum class ReverseClamp : std::uint32_t { off = 0, forward_gears = 1, all_gears = 2 };
inline float reverse_clamp(float throttle, std::int32_t gear_index, std::int32_t reverse_index, ReverseClamp mode) noexcept {
    if (!(throttle < 0.0f)) return throttle;   // also passes NaN through untouched
    switch (mode) {
    case ReverseClamp::all_gears: return 0.0f;
    case ReverseClamp::forward_gears: return (reverse_index >= 0 && gear_index <= reverse_index) ? throttle : 0.0f;
    default: return throttle;
    }
}

// Limiter bounce with hysteresis, evaluated per substep: cut when omega >= limit, hold the cut until
// omega <= limit - band. Returns true while the throttle is cut. band <= 0 means a plain cut at the limit.
struct BounceState { bool cut = false; };
inline bool limiter_step(BounceState& s, float omega, float limit, float band) noexcept {
    if (!std::isfinite(omega) || !std::isfinite(limit) || limit <= 0.0f) { s.cut = false; return false; }
    if (!std::isfinite(band) || band < 0.0f) band = 0.0f;
    if (s.cut) { if (omega <= limit - band) s.cut = false; }
    else if (omega >= limit) s.cut = true;
    return s.cut;
}

// Engine speed (rad/s) that matches the gearbox side in a gear: |wheel omega * gear ratio * final drive|. wheel_omega
// is the driven wheels' mean angular speed in rad/s. Returns NaN on non-finite input.
inline float rev_match_omega(float wheel_omega, float gear_ratio, float final_drive) noexcept {
    const float r = wheel_omega * gear_ratio * final_drive;
    return std::isfinite(r) ? std::fabs(r) : NAN;
}
// The pre-step hands the throttle function the engine-side vehicle speed for the CURRENT overall ratio
// (0x14519b5a5..0x14519b5ed: ratio * ground speed / mean driven radius). Wheel omega = that / overall ratio.
inline float wheel_omega_from_engine_side(float veh_omega_at_engine, float overall_ratio) noexcept {
    if (!std::isfinite(veh_omega_at_engine) || !std::isfinite(overall_ratio) || std::fabs(overall_ratio) < 1e-4f) return NAN;
    return veh_omega_at_engine / overall_ratio;
}
inline float clamp_engine_omega(float target, float idle, float limit) noexcept {
    if (!std::isfinite(target)) return NAN;
    if (std::isfinite(limit) && limit > 0.0f && target > limit) target = limit;
    if (std::isfinite(idle) && idle > 0.0f && target < idle) target = idle;   // the integrator clamps to idle anyway
    return target;
}

// Clutch open as the coupling sees it (04 §1.3, §4.2): mode 3 never couples; modes 1/2 with engagement ~0 transmit
// nothing (capacity = engagement * ...); modes 0 and 4 always sync the engine.
inline bool clutch_is_open(std::int32_t mode, float engagement) noexcept {
    if (mode == 3) return true;
    if (mode == 1 || mode == 2) return engagement <= 0.02f;
    return false;
}

// Shift-time override. While a shift is in progress (c4 != cc) the game engages when tx+0x70 >= its delay. The
// override holds tx+0x70 at 0 until our own elapsed time reaches `wanted`, then writes a value above any delay.
// Returns the value to write to tx+0x70.
inline float shift_timer_value(float elapsed, float wanted, float engage_now) noexcept {
    return elapsed >= wanted ? engage_now : 0.0f;
}

// ---------------------------------------------------------------- targets
enum TargetBit : std::uint32_t {
    kGear = 1u << 0,          // pin tx+0xd8/+0xdc to an index; gate the instant upshift
    kClutch = 1u << 1,        // engagement 0..1; mode forced to 1
    kThrottle = 1u << 2,      // absolute, or scale + min/max
    kLimiter = 1u << 3,       // bounce: cut at limit, release below limit - band
    kReverseClamp = 1u << 4,  // negative throttle -> 0 (see ReverseClamp)
    kEngine = 1u << 5,        // engine speed target, only while the clutch is open
    kShiftTime = 1u << 6,     // shift duration
};
inline constexpr unsigned kTargetKinds = 7;
inline constexpr std::uint32_t kAllTargets = (1u << kTargetKinds) - 1;

enum class EngineMode : std::uint32_t { absolute = 0, match_gear = 1 };

struct TargetValues {   // copied whole through the seqlock; trivially copyable, multiple of 4 bytes
    std::uint32_t set = 0;                 // bits that were set (each lapses at its own expiry)
    std::uint32_t pad0 = 0;
    std::uint64_t expires_ms[kTargetKinds] = {};
    std::int32_t gear_index = -1;
    float clutch = 1.0f;
    std::uint32_t throttle_mode = 0;
    float throttle_value = 0.0f, throttle_min = -1.0f, throttle_max = 1.0f;
    float limiter_rad_s = 0.0f, limiter_band_rad_s = 0.0f;
    std::uint32_t reverse_clamp = 0;
    std::uint32_t engine_mode = 0;
    float engine_rad_s = 0.0f;
    std::int32_t engine_match_index = -1;
    float engine_offset_rad_s = 0.0f;
    float shift_time_s = 0.0f;
    std::uint32_t pad1 = 0;
};
static_assert(std::is_trivially_copyable_v<TargetValues> && sizeof(TargetValues) % 4 == 0, "seqlock payload");

// bits of `v` still live at `now_ms`
inline std::uint32_t live_bits(const TargetValues& v, std::uint64_t now_ms) noexcept {
    std::uint32_t out = 0;
    for (unsigned i = 0; i < kTargetKinds; ++i)
        if ((v.set & (1u << i)) && v.expires_ms[i] > now_ms) out |= 1u << i;
    return out;
}

// Single writer (serialised by the table's lock), any number of readers that never block. The payload is held in
// relaxed atomic words so a torn copy is detected by the sequence check, never undefined behaviour.
template <class T>
class Seqlock {
    static constexpr std::size_t kWords = sizeof(T) / 4;
public:
    void write(const T& v) noexcept {
        std::uint32_t w[kWords];
        std::memcpy(w, &v, sizeof(T));
        const std::uint32_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t i = 0; i < kWords; ++i) words_[i].store(w[i], std::memory_order_relaxed);
        seq_.store(s + 2, std::memory_order_release);
    }
    // false if every attempt overlapped a write (the caller keeps its previous copy)
    bool read(T& out, int attempts = 8) const noexcept {
        std::uint32_t w[kWords];
        for (int a = 0; a < attempts; ++a) {
            const std::uint32_t s1 = seq_.load(std::memory_order_acquire);
            if (s1 & 1u) continue;
            for (std::size_t i = 0; i < kWords; ++i) w[i] = words_[i].load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (seq_.load(std::memory_order_relaxed) == s1) { std::memcpy(&out, w, sizeof(T)); return true; }
        }
        return false;
    }
private:
    std::atomic<std::uint32_t> seq_{ 0 };
    std::atomic<std::uint32_t> words_[kWords] = {};
};

// Physics-side state of one slot. Only the physics thread stepping that vehicle touches it, inside a busy section.
struct PhysState {
    TargetValues last{};                 // last consistent snapshot
    bool have_last = false;
    bool mode_saved = false;
    std::int32_t saved_mode = 0;
    bool limits_saved = false;
    std::int32_t saved_max = 0, saved_min = 0;
    bool shifting = false;
    float shift_elapsed = 0.0f;
    BounceState bounce{};
    bool veh_omega_fresh = false;
    float veh_omega = 0.0f;
};

// Pending-restore bits, visible to the script side (set/cleared by the physics side).
inline constexpr std::uint32_t kPendMode = 1, kPendLimits = 2;

struct VehicleKey {
    std::uint64_t entity = 0;       // CEntity*
    std::uint32_t generation = 0;   // from the vehicle source; distinguishes a reused entity slot
    bool operator==(const VehicleKey& o) const noexcept { return entity == o.entity && generation == o.generation; }
};

struct Slot {
    enum : std::uint32_t { kFree = 0, kLive = 1, kRetiring = 2 };
    std::atomic<std::uint32_t> state{ kFree };
    std::atomic<std::uint32_t> busy{ 0 };          // physics sections in flight
    std::atomic<std::uint32_t> pending{ 0 };       // kPend* bits: original values the physics side still has to restore
    std::atomic<std::uint64_t> tx{ 0 }, eng{ 0 }, entity{ 0 };
    std::atomic<std::uint32_t> entity_id{ 0 }, generation{ 0 };
    std::atomic<std::uint64_t> last_physics_ms{ 0 };
    std::atomic<std::uint64_t> last_set_ms{ 0 };
    Seqlock<TargetValues> targets;
    TargetValues script_copy{};                    // writer-side master copy (under the table lock)
    PhysState phys{};
};

inline constexpr std::size_t kSlots = 8;
inline constexpr std::uint32_t kDefaultLapseMs = 250;
inline constexpr std::uint32_t kMinLapseMs = 50, kMaxLapseMs = 2000;
inline constexpr std::uint32_t kEvictAfterMs = 5000;   // a slot with pending restores the physics never visits again

struct ObjectRefs {          // resolved on the script thread at set time
    std::uint64_t tx = 0, eng = 0, entity = 0;
    std::uint32_t entity_id = 0;
};

// Fixed table, no allocation. Writers (script side) serialise on a spin lock; the physics side never takes it.
class TargetTable {
public:
    // Physics side: find the live slot for `tx` and pin it (busy++). Returns nullptr when none. Callers must call
    // leave() on a non-null result. Cost with no live slot: one relaxed load.
    Slot* enter(std::uint64_t tx) noexcept {
        if (live_.load(std::memory_order_relaxed) == 0 || tx == 0) return nullptr;
        for (Slot& s : slots_) {
            if (s.tx.load(std::memory_order_relaxed) != tx || s.state.load(std::memory_order_relaxed) != Slot::kLive) continue;
            s.busy.fetch_add(1, std::memory_order_seq_cst);
            if (s.state.load(std::memory_order_seq_cst) == Slot::kLive && s.tx.load(std::memory_order_relaxed) == tx) return &s;
            s.busy.fetch_sub(1, std::memory_order_release);
        }
        return nullptr;
    }
    static void leave(Slot* s) noexcept { s->busy.fetch_sub(1, std::memory_order_release); }

    // Script side: set/refresh the bits of `in.set` with `lapse_ms`, drop the bits of `clear`. Values of bits not in
    // in.set are kept. A key not in the table claims a free slot (or evicts a stale one). Returns the slot index or -1
    // when the table is full of live vehicles.
    int set(const VehicleKey& key, const ObjectRefs& refs, const TargetValues& in, std::uint32_t clear,
            std::uint32_t lapse_ms, std::uint64_t now_ms) noexcept {
        lock();
        int idx = find_key_locked(key);
        if (idx < 0) {
            // The same component object under another key. Same entity (only the generation changed): carry the saved
            // originals over so they are still restored. Another entity: the game re-initialised the component; drop them.
            PhysState carried{};
            std::uint32_t carried_pend = 0;
            for (Slot& s : slots_) {
                if (s.state.load(std::memory_order_relaxed) != Slot::kLive || s.tx.load(std::memory_order_relaxed) != refs.tx) continue;
                const bool same_entity = s.entity.load(std::memory_order_relaxed) == key.entity;
                quiesce_locked(s);   // no physics section can be inside s from here on
                if (same_entity) { carried = s.phys; carried_pend = s.pending.load(std::memory_order_relaxed); }
                free_locked(s, !same_entity);
            }
            idx = claim_locked(key, refs, now_ms);
            if (idx >= 0 && carried_pend) {
                Slot& n = slots_[idx];
                n.phys.mode_saved = carried.mode_saved;
                n.phys.saved_mode = carried.saved_mode;
                n.phys.limits_saved = carried.limits_saved;
                n.phys.saved_max = carried.saved_max;
                n.phys.saved_min = carried.saved_min;
                n.pending.store(carried_pend, std::memory_order_release);
            }
        }
        if (idx >= 0) refresh_refs_locked(slots_[idx], refs);
        if (idx >= 0) {
            Slot& s = slots_[idx];
            TargetValues v = s.script_copy;
            v.set &= ~clear;
            const std::uint64_t exp = now_ms + lapse_ms;
            for (unsigned i = 0; i < kTargetKinds; ++i) {
                const std::uint32_t b = 1u << i;
                if (!(in.set & b)) continue;
                v.set |= b;
                v.expires_ms[i] = exp;
                copy_fields(v, in, b);
            }
            s.script_copy = v;
            s.targets.write(v);
            s.last_set_ms.store(now_ms, std::memory_order_relaxed);
        }
        unlock();
        return idx;
    }
    // Script side: drop the targets `bits` of `key` now (the physics side restores at its next substep). Never claims.
    bool clear(const VehicleKey& key, std::uint64_t now_ms, std::uint32_t bits = kAllTargets) noexcept {
        lock();
        const int idx = find_key_locked(key);
        if (idx >= 0) {
            Slot& s = slots_[idx];
            s.script_copy.set &= ~bits;
            s.targets.write(s.script_copy);
            s.last_set_ms.store(now_ms, std::memory_order_relaxed);
        }
        unlock();
        return idx >= 0;
    }
    void clear_all(std::uint64_t now_ms) noexcept {
        lock();
        for (Slot& s : slots_)
            if (s.state.load(std::memory_order_relaxed) == Slot::kLive) {
                s.script_copy.set = 0;
                s.targets.write(s.script_copy);
                s.last_set_ms.store(now_ms, std::memory_order_relaxed);
            }
        unlock();
    }
    // Script side, once per tick: free slots whose targets all lapsed and whose originals were restored; evict slots
    // with pending restores the physics side has not visited for kEvictAfterMs (returns how many were evicted that way).
    unsigned maintain(std::uint64_t now_ms) noexcept {
        unsigned lost = 0;
        lock();
        for (Slot& s : slots_) {
            if (s.state.load(std::memory_order_relaxed) != Slot::kLive) continue;
            if (live_bits(s.script_copy, now_ms) != 0) continue;
            // Quiesce before reading `pending`: a physics section that still saw a live target (its clock read a
            // moment earlier) may save an original right now; after this no section is inside.
            quiesce_locked(s);
            const bool pend = s.pending.load(std::memory_order_acquire) != 0;
            const std::uint64_t seen = s.last_physics_ms.load(std::memory_order_relaxed);
            const std::uint64_t set = s.last_set_ms.load(std::memory_order_relaxed);
            const std::uint64_t ref = seen > set ? seen : set;
            if (pend && now_ms - ref < kEvictAfterMs) {   // back to live: the physics side restores at its next visit
                s.state.store(Slot::kLive, std::memory_order_release);
                live_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            if (pend) ++lost;
            free_locked(s, true);
        }
        unlock();
        return lost;
    }
    // Snapshot for the script side (reads, status): live bits of `key` at now_ms, -1 if not in the table.
    int live_bits_of(const VehicleKey& key, std::uint64_t now_ms) noexcept {
        lock();
        const int idx = find_key_locked(key);
        const int out = idx < 0 ? -1 : static_cast<int>(live_bits(slots_[idx].script_copy, now_ms));
        unlock();
        return out;
    }
    std::uint32_t live_slots() const noexcept { return live_.load(std::memory_order_relaxed); }
    std::uint32_t lost_restores() const noexcept { return lost_.load(std::memory_order_relaxed); }
    // Times set() found a key whose transmission / engine / entity id had changed and refreshed them.
    std::uint32_t refs_refreshed() const noexcept { return refreshed_.load(std::memory_order_relaxed); }
    Slot& slot(std::size_t i) noexcept { return slots_[i]; }
    // Slots that still hold originals to restore (script side, for stop()).
    unsigned pending_slots() noexcept {
        unsigned n = 0;
        for (Slot& s : slots_)
            if (s.state.load(std::memory_order_acquire) == Slot::kLive && s.pending.load(std::memory_order_acquire)) ++n;
        return n;
    }
    // Quiesce and free every slot; `on_pending(slot)` runs first for a slot that still holds originals (stop()).
    template <class F>
    void drain(F&& on_pending) noexcept {
        lock();
        for (Slot& s : slots_) {
            if (s.state.load(std::memory_order_relaxed) == Slot::kFree) continue;
            quiesce_locked(s);
            if (s.pending.load(std::memory_order_acquire)) on_pending(s);
            free_locked(s, false);
        }
        unlock();
    }
    // Forget everything (offline tests and a fresh start only).
    void reset() noexcept {
        lock();
        for (Slot& s : slots_) free_locked(s, false);
        lost_.store(0, std::memory_order_relaxed);
        refreshed_.store(0, std::memory_order_relaxed);
        unlock();
    }

private:
    // The same vehicle (key) whose objects were found at other addresses (e.g. a component column reallocated): the
    // slot follows them. A new transmission address is switched under quiesce, so no physics section sees half of it;
    // the saved originals are carried over (a moved object holds a copy of our pinned values, so they are still its
    // originals). Another slot that held the new transmission is freed first, as claim does.
    void refresh_refs_locked(Slot& s, const ObjectRefs& r) noexcept {
        const bool tx_moved = s.tx.load(std::memory_order_relaxed) != r.tx;
        if (!tx_moved && s.eng.load(std::memory_order_relaxed) == r.eng &&
            s.entity_id.load(std::memory_order_relaxed) == r.entity_id)
            return;
        if (tx_moved) {
            for (Slot& o : slots_)
                if (&o != &s && o.state.load(std::memory_order_relaxed) == Slot::kLive && o.tx.load(std::memory_order_relaxed) == r.tx)
                    free_locked(o, true);
            quiesce_locked(s);   // state retiring, no section inside from here on
        }
        s.eng.store(r.eng, std::memory_order_relaxed);
        s.entity_id.store(r.entity_id, std::memory_order_relaxed);
        if (tx_moved) {
            s.tx.store(r.tx, std::memory_order_relaxed);
            s.phys.have_last = false;   // the per-substep state belonged to the old object; originals stay
            s.phys.shifting = false;
            s.phys.bounce = BounceState{};
            s.phys.veh_omega_fresh = false;
            s.state.store(Slot::kLive, std::memory_order_release);
            live_.fetch_add(1, std::memory_order_relaxed);
        }
        refreshed_.fetch_add(1, std::memory_order_relaxed);
    }

    void lock() noexcept {
        while (lock_.exchange(true, std::memory_order_acquire))
            while (lock_.load(std::memory_order_relaxed)) {}
    }
    void unlock() noexcept { lock_.store(false, std::memory_order_release); }
    int find_key_locked(const VehicleKey& k) const noexcept {
        for (std::size_t i = 0; i < kSlots; ++i) {
            const Slot& s = slots_[i];
            if (s.state.load(std::memory_order_relaxed) == Slot::kLive && s.entity.load(std::memory_order_relaxed) == k.entity &&
                s.generation.load(std::memory_order_relaxed) == k.generation)
                return static_cast<int>(i);
        }
        return -1;
    }
    int claim_locked(const VehicleKey& k, const ObjectRefs& r, std::uint64_t now_ms) noexcept {
        int pick = -1;
        for (std::size_t i = 0; i < kSlots && pick < 0; ++i)
            if (slots_[i].state.load(std::memory_order_relaxed) == Slot::kFree) pick = static_cast<int>(i);
        if (pick < 0) {   // evict the stalest fully lapsed slot
            std::uint64_t best = ~0ull;
            for (std::size_t i = 0; i < kSlots; ++i) {
                Slot& s = slots_[i];
                if (live_bits(s.script_copy, now_ms) != 0) continue;
                const std::uint64_t t = s.last_set_ms.load(std::memory_order_relaxed);
                if (t < best) { best = t; pick = static_cast<int>(i); }
            }
            if (pick < 0) return -1;
            free_locked(slots_[pick], true);
        }
        Slot& s = slots_[pick];
        s.tx.store(r.tx, std::memory_order_relaxed);
        s.eng.store(r.eng, std::memory_order_relaxed);
        s.entity.store(k.entity, std::memory_order_relaxed);
        s.entity_id.store(r.entity_id, std::memory_order_relaxed);
        s.generation.store(k.generation, std::memory_order_relaxed);
        s.pending.store(0, std::memory_order_relaxed);
        s.last_physics_ms.store(0, std::memory_order_relaxed);
        s.script_copy = TargetValues{};
        s.targets.write(s.script_copy);
        s.phys = PhysState{};
        s.state.store(Slot::kLive, std::memory_order_release);
        live_.fetch_add(1, std::memory_order_relaxed);
        return pick;
    }
    // Dekker handshake with enter(): state first, then wait for in-flight physics sections (microseconds).
    void quiesce_locked(Slot& s) noexcept {
        const std::uint32_t st = s.state.load(std::memory_order_relaxed);
        if (st == Slot::kFree || st == Slot::kRetiring) return;
        s.state.store(Slot::kRetiring, std::memory_order_seq_cst);
        live_.fetch_sub(1, std::memory_order_relaxed);
        while (s.busy.load(std::memory_order_seq_cst) != 0) {}
    }
    // count_lost: originals still pending are dropped and counted (stats().lost_restores)
    void free_locked(Slot& s, bool count_lost) noexcept {
        if (s.state.load(std::memory_order_relaxed) == Slot::kFree) return;
        quiesce_locked(s);
        if (count_lost && s.pending.load(std::memory_order_relaxed) != 0) lost_.fetch_add(1, std::memory_order_relaxed);
        s.tx.store(0, std::memory_order_relaxed);
        s.pending.store(0, std::memory_order_relaxed);
        s.script_copy = TargetValues{};
        s.state.store(Slot::kFree, std::memory_order_release);
    }
    static void copy_fields(TargetValues& v, const TargetValues& in, std::uint32_t bit) noexcept {
        switch (bit) {
        case kGear: v.gear_index = in.gear_index; break;
        case kClutch: v.clutch = in.clutch; break;
        case kThrottle: v.throttle_mode = in.throttle_mode; v.throttle_value = in.throttle_value;
                        v.throttle_min = in.throttle_min; v.throttle_max = in.throttle_max; break;
        case kLimiter: v.limiter_rad_s = in.limiter_rad_s; v.limiter_band_rad_s = in.limiter_band_rad_s; break;
        case kReverseClamp: v.reverse_clamp = in.reverse_clamp; break;
        case kEngine: v.engine_mode = in.engine_mode; v.engine_rad_s = in.engine_rad_s;
                      v.engine_match_index = in.engine_match_index; v.engine_offset_rad_s = in.engine_offset_rad_s; break;
        case kShiftTime: v.shift_time_s = in.shift_time_s; break;
        default: break;
        }
    }

    Slot slots_[kSlots];
    std::atomic<std::uint32_t> live_{ 0 };
    std::atomic<std::uint32_t> lost_{ 0 };
    std::atomic<std::uint32_t> refreshed_{ 0 };
    std::atomic<bool> lock_{ false };
};

// A condition logged on its edges only ("target table full"): set() is true when it just became true, clear() when it
// just ended. Any thread.
class EdgeLatch {
public:
    bool set() noexcept { return !on_.exchange(true, std::memory_order_acq_rel); }
    bool clear() noexcept { return on_.exchange(false, std::memory_order_acq_rel); }
    bool on() const noexcept { return on_.load(std::memory_order_acquire); }
private:
    std::atomic<bool> on_{ false };
};

} // namespace g6rt::drivetrain
