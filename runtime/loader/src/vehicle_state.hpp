// Player vehicle state for build 1.0.2.1, read straight from the title's memory: no natives, no locks, no
// allocation. Safe to call from any thread (script thread, hooks, polling threads), see sdk/docs/vehicle_state_abi.md.
// Every value is a snapshot of memory the game thread is writing; the answer can be one frame stale, and a vehicle
// pointer can be freed right after it is returned (it is a value to compare, not to dereference without a guard).
// Offsets and their provenance: build_consts.hpp, findings/vehicle/05_player_vehicle_state.md.
#pragma once
#include <cstddef>
#include <cstdint>

namespace g6rt::vehicle {

enum class Seat : int { none = 0, driver = 1, aircraft_pilot = 2, passenger = 3 };

// Why the last answer is what it is (diagnostics; stable numbers, the ABI doc lists them).
enum class Why : int {
    ok = 0,
    unbound = 1,           // bind() was not called or refused the image
    frontend = 2,          // front-end flag set (only when the gate is on)
    game_paused = 3,       // 0x14abbe2e0
    second_pause = 4,      // 0x14abbe2e1
    pause_tokens = 5,      // 0x147446278 != 0
    map_open = 6,          // note_map_open(true) from a hook (nothing in the runtime sets it yet)
    no_player = 7,         // local player pointer 0
    bad_player = 8,        // pointer out of range, unreadable, or not a ped (kind != 3)
    on_foot = 9,           // column 0x47 says not in a vehicle (or the ped has no column 0x47 row)
    bad_ecs = 10,          // a store/column/map value failed its plausibility check or could not be read
    bad_vehicle = 11,      // the vehicle pointer is out of range, unreadable, or kind != 2
    driver_unknown = 12,   // the seat component or the ped pool could not be read: seat() answers none
};

struct State {
    bool bound = false;
    bool in_play = false;
    Seat seat = Seat::none;
    std::uint64_t player = 0;      // CPed* (0 if none or invalid)
    std::uint64_t vehicle = 0;     // CEntity* of the vehicle the player is in (0 if none)
    bool aircraft = false;         // vehicle model type 1 (plane) or 5 (helicopter)
    std::uint32_t vehicle_type = 0xffffffffu;   // model info +0x1dc, 0xffffffff = not read
    bool cinematic = false;        // cinematic_camera_active()
    Why why = Why::unbound;
};

// ---------------------------------------------------------------- binding
// Called by the runtime after identity accepted the image. Refuses (returns false, stays unbound) unless
// `accepted_build` is "1.0.2.1", `size` is the pinned SizeOfImage and every global lies in the pinned .data range.
bool bind(const std::uint8_t* base, std::size_t size, const char* accepted_build) noexcept;
void unbind() noexcept;
bool bound() noexcept;

// The world map is not visible to a pure reader (LarpCity learns it from a hook on the map update). A future hook
// can report it here; until then in_play() does not know about the map.
void note_map_open(bool open) noexcept;

// ---------------------------------------------------------------- queries (all noexcept, all thread-safe)
bool in_play() noexcept;
Seat seat() noexcept;
std::uint64_t player_vehicle() noexcept;          // independent of pause: 0 if on foot / unknown
bool vehicle_is_aircraft(std::uint64_t vehicle) noexcept;
bool cinematic_camera_active() noexcept;          // false when not in play
void read_state(State& out) noexcept;             // everything above from one pass

// ---------------------------------------------------------------- pure decisions (no memory access; tested offline)
namespace pure {

struct PlayFlags {
    std::uint8_t frontend = 0;       // ignored unless frontend_gate
    bool frontend_gate = false;
    std::uint8_t game_paused = 0;
    std::uint8_t second_pause = 0;
    std::uint8_t pause_tokens = 0;
    bool map_open = false;
    std::uint64_t local_player = 0;
};
Why play_decision(const PlayFlags& f) noexcept;   // Why::ok = in play

// Canonical user-mode pointer, aligned to `align` (a power of two).
bool user_ptr(std::uint64_t p, std::uint64_t align) noexcept;
// [p, p+n) inside [lo, hi) without overflow.
bool range_in(std::uint64_t p, std::uint64_t n, std::uint64_t lo, std::uint64_t hi) noexcept;

// ECS: slot map index for `row` and `column` with row stride `stride`; false if out of plausible bounds.
bool ecs_map_index(std::uint32_t row, std::uint32_t stride, std::uint32_t column, std::uint64_t& index) noexcept;
// Component address from slot, column base and element size; `min_size` = bytes the reader needs.
bool ecs_component(std::uint16_t slot, std::uint64_t column_base, std::uint64_t elem_size, std::uint64_t min_size,
                   std::uint64_t& out) noexcept;

// Ped pool reference check (0x144eb37f0).
bool pool_ref_live(std::uint32_t ref, std::uint32_t row_flags, std::uint32_t occupied_mask) noexcept;

bool vehicle_type_is_aircraft(std::uint8_t model_kind_byte, std::uint32_t vehicle_type) noexcept;

enum class Driver : int { unknown = 0, player = 1, other = 2 };
Seat seat_decision(bool in_play, bool in_vehicle, Driver driver, bool aircraft) noexcept;

// Cinematic / non-gameplay camera. cin_state_ok = the cinematic director's +0x258/+0x25e were read.
bool cinematic_decision(std::uint64_t dominant, std::uint64_t gameplay, std::uint64_t cinematic, bool cin_state_ok,
                        std::int32_t cin_render_state, std::uint8_t cin_paused) noexcept;

} // namespace pure

} // namespace g6rt::vehicle
