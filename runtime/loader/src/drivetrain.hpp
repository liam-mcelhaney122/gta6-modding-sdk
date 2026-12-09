// Drivetrain module: everything a manual-transmission mod needs, behind targets the scripts refresh every tick.
//   - reads (script thread): gear, ratios, final drive, engine speed, clutch, throttle, limits;
//   - targets per vehicle (script thread writes, physics thread reads, seqlock, lapse after lapse_ms);
//   - four inline hooks on the physics substep that apply the targets (drivetrain_consts.hpp has sites, prototypes
//     and evidence). Hooks are installed on first use on a worker thread and removed by stop().
// Threading model (docs/sdk_needs_manual_transmission.md): scripts never run on the physics thread; they set targets,
// the hooks apply them on every substep, and targets lapse when not refreshed, so a dead mod hands control back.
// Proposed ABI: sdk/docs/drivetrain_abi.md. The runtime glue (host API table, ini, Python/Luau) is wired separately.
#pragma once
#include <cstddef>
#include <cstdint>

#include "drivetrain_logic.hpp"
#include "gta6mod/gta6mod.h"

namespace g6rt::drivetrain {

// ---------------------------------------------------------------- vehicle identity (supplied by the runtime)
// The vehicle-state module implements this; the drivetrain module never resolves handles or the player itself.
struct VehicleRef {
    const void* entity = nullptr;     // CEntity* of the vehicle
    std::uint32_t generation = 0;     // changes when the entity slot is reused for another vehicle
};
class VehicleSource {
public:
    virtual ~VehicleSource() = default;
    // Script thread. The vehicle the player is driving now; false on foot, in an aircraft the source refuses, etc.
    virtual bool player_vehicle(VehicleRef& out) noexcept = 0;
    // Script thread. A script Vehicle handle -> its entity; false if the handle is not a live vehicle.
    virtual bool vehicle(std::int32_t handle, VehicleRef& out) noexcept = 0;
};
inline constexpr std::int32_t kPlayerVehicle = 0;   // API handle 0 = the player's current vehicle

// ---------------------------------------------------------------- engine (game addresses)
struct Sites {
    void* prestep = nullptr;           // 0x14519b420
    void* throttle = nullptr;          // 0x14519da80
    void* clutch = nullptr;            // 0x14519c6a0
    void* upshift = nullptr;           // 0x14519b080
    const std::uint32_t* row_stride = nullptr;            // component index: u32 at 0x14abbdfe4
    const std::uint16_t* const* index_table = nullptr;    // u16* at 0x14abbdff0
    const std::uint8_t* const* column_table = nullptr;    // u8* at 0x14abbe000
    bool ok = false;
    char why[320] = {};
};
// Finds every site by signature over [text_lo, text_hi) (exactly one match each), requires its RVA and pinned
// prologue, checks every pin of drivetrain_consts.hpp (bytes and rel32 targets) and decodes the component globals
// from both accessors (they must agree). Reads only; `base`/`size` is the image laid out at its RVAs.
bool resolve_sites(const std::uint8_t* base, std::size_t size, const std::uint8_t* text_lo, const std::uint8_t* text_hi,
                   Sites& out) noexcept;

// ---------------------------------------------------------------- reads
inline constexpr std::uint32_t kMaxRatios = 16;
// Bits of Reading::uncertain: values read from fields whose meaning is inferred from static code only.
enum UncertainBit : std::uint32_t {
    kUncRedline = 1u << 0,      // eng+0x70 as "redline" (the limit is +0xd0 * +0x70, observed)
    kUncIdle = 1u << 1,         // eng+0x74 as "idle" (observed: omega is clamped to it while the engine runs)
    kUncFinalDrive = 1u << 2,   // tx+0x78 (observed math, divided by the top-speed multiplier)
    kUncClutchMode = 1u << 3,   // tx+0x50 enum names (behaviour per value observed, names inferred)
    kUncClutchPos = 1u << 4,    // tx+0x54 / +0x60
    kUncGearMap = 1u << 5,      // gear numbers from tx+0xe4 / +0xe8 (no neutral index proven)
    kUncThrottle = 1u << 6,     // eng+0x30 = |throttle| of the last substep
};
struct Reading {
    std::uint32_t valid = 0;            // 1 if every field below was read
    std::uint32_t uncertain = 0;        // UncertainBit
    std::int32_t gear = 0, target_gear = 0;           // -1 reverse, 1..N forward, 0 = not a numbered gear
    std::int32_t gear_index = 0, target_gear_index = 0, gear_count = 0;
    std::int32_t reverse_index = -1, first_forward_index = 0, min_gear_index = 0, max_gear_index = 0;
    std::int32_t forward_gears = 0;
    std::uint32_t ratio_count = 0;
    float ratios[kMaxRatios] = {};      // signed; a negative entry is reverse
    float final_drive = 0, overall_ratio = 0;
    float engine_rad_s = 0, engine_rpm = 0;
    float redline_rad_s = 0, idle_rad_s = 0, rev_limit_rad_s = 0;
    std::int32_t clutch_mode = 0;
    float clutch_engagement = 0, clutch_position = 0, clutch_target = 0;
    float throttle = 0;                 // |throttle| the engine used last substep
    float shift_timer_s = 0;
    std::uint8_t continuous_ratio = 0;  // tx+0xf5: the stepped gearbox does not run (targets are refused)
    std::uint8_t shifting = 0;          // gear_index != target_gear_index
    std::uint8_t engine_count = 0;
    std::uint8_t pad = 0;
    std::uint32_t live_targets = 0;     // TargetBit of this vehicle still live (0 when it has no slot)
};
// Fills `out` from a transmission and an engine object (null eng: engine fields stay 0 and valid = 0).
// Pure over the two buffers (guarded against access faults); used by read() and the offline test.
bool read_objects(const std::uint8_t* tx, const std::uint8_t* eng, Reading& out, char* why, std::size_t cap) noexcept;

// ---------------------------------------------------------------- targets (script side)
struct TargetRequest {
    std::uint32_t set = 0;              // TargetBit: set or refresh
    std::uint32_t clear = 0;            // TargetBit: drop now
    std::uint32_t lapse_ms = 0;         // 0 = kDefaultLapseMs; clamped to [kMinLapseMs, kMaxLapseMs]
    std::int32_t gear = 0;              // -1 reverse, 1..N
    float clutch = 1.0f;                // 0 open .. 1 closed
    ThrottleMode throttle_mode = ThrottleMode::absolute;
    float throttle_value = 0.0f, throttle_min = -1.0f, throttle_max = 1.0f;
    ReverseClamp reverse_clamp = ReverseClamp::forward_gears;
    float limiter_rad_s = 0.0f, limiter_band_rad_s = 0.0f;
    EngineMode engine_mode = EngineMode::absolute;
    float engine_rad_s = 0.0f;          // absolute target
    std::int32_t engine_match_gear = 0; // match_gear: gear number to match (-1, 1..N)
    float engine_offset_rad_s = 0.0f;   // match_gear: added to the matched speed
    float shift_time_s = 0.0f;          // > 0
};

struct Config {
    bool hook_prestep = true;           // gear pin, shift time, engine speed
    bool hook_throttle = true;          // throttle, limiter, reverse clamp, engine-side speed capture
    bool hook_clutch = true;            // clutch
    bool hook_upshift = true;           // instant-upshift gate (gear pin depends on it)
    bool player_only = true;            // targets only on the player's current vehicle
    std::uint32_t default_lapse_ms = kDefaultLapseMs;
    std::uint64_t (*now_ms)() noexcept = nullptr;   // monotonic ms; null = GetTickCount64
    bool install_sync = false;          // install hooks on the calling thread (tests); default: a worker thread
};

// Publishes the module (no patching yet). `source` must outlive stop(). A second start while running is refused.
bool start(const Sites& sites, VehicleSource* source, const Config& cfg, char* report, std::size_t cap) noexcept;
// Drops every target, waits up to `wait_ms` for the physics side to restore the originals it changed, restores the
// rest from this thread (owner-checked, guarded), then removes the hooks. Trampolines and detours stay allocated.
void stop(const char* why, std::uint32_t wait_ms = 500) noexcept;
bool running() noexcept;

g6_status read(std::int32_t vehicle, Reading& out) noexcept;
g6_status set_targets(std::int32_t vehicle, const TargetRequest& req) noexcept;
g6_status clear_targets(std::int32_t vehicle) noexcept;
void tick() noexcept;   // script tick: frees lapsed slots (call once per tick from the script thread)

enum class HookState : std::uint32_t { off = 0, pending = 1, installing = 2, live = 3, failed = 4, removed = 5 };
struct Stats {
    HookState hooks = HookState::off;
    std::uint32_t live_slots = 0;
    std::uint32_t lost_restores = 0;      // originals that were never restored (vehicle gone before a physics visit)
    std::uint32_t refs_refreshed = 0;     // a vehicle's transmission / engine / id found moved and its slot refreshed
    std::uint32_t table_full_events = 0;  // times the target table became full (logged once each, with its end)
    std::uint64_t prestep_calls = 0, throttle_calls = 0, clutch_calls = 0, upshift_calls = 0;   // while any slot lived
    std::uint64_t applied_gear = 0, applied_clutch = 0, applied_throttle = 0, applied_engine = 0, applied_shift = 0;
    std::uint64_t upshift_blocked = 0;
    std::uint64_t unmatched = 0;          // physics calls with live slots but none for that tx (live check 1)
    std::uint64_t owner_mismatch = 0;     // a slot's tx stepped with another owner entity
    std::uint32_t faults = 0;             // access faults inside the hooks (the module turns itself off on the first)
    char hook_error[200] = {};
};
Stats stats() noexcept;

// ---------------------------------------------------------------- test surface
// Component lookup as the accessor does it (pure over the three globals); null when the entity has no component.
const std::uint8_t* component(const Sites& s, const std::uint8_t* entity, std::uint32_t column) noexcept;
// Install/remove only the hooks (tests): returns false and rolls back on any failure.
bool install_hooks(char* err, std::size_t cap) noexcept;

} // namespace g6rt::drivetrain
