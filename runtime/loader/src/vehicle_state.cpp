#include "vehicle_state.hpp"

#include <windows.h>

#include <atomic>
#include <cstring>

#include "build_consts.hpp"
#include "manifest_1_0_2_1.inc"

namespace g6rt::vehicle {
namespace bc = g6rt::build;
namespace m = g6rt::manifest;

namespace {

std::atomic<std::uintptr_t> g_base{0};
std::atomic<bool> g_map_open{false};

// ---------------------------------------------------------------- guarded reads
// Access violations and in-page errors fail the read. A guard-page hit fails it too and the guard is put back, so
// a stray pointer into a thread's stack guard cannot break that stack's growth.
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

// clang-cl (no /EHa) only catches a fault inside __try when it happens in a call made from the __try body; a load
// inlined into the body can be moved or is not covered. So the copy is a separate, never-inlined function.
// Not noexcept: the SEH unwind passes through this frame. Aligned 2/4/8-byte reads are one load (never torn).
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

// Globals: bind() proved every RVA lies in .data of an image of the pinned size.
template <class T>
bool rd_global(std::uintptr_t base, std::uint32_t rva, T& v) noexcept {
    return rd(static_cast<std::uint64_t>(base) + rva, v);
}

// ---------------------------------------------------------------- plausibility bounds (not game values)
constexpr std::uint32_t kMaxRowStride = 1024;        // columns per ECS row; 0x47 and 0x77 must fit below it
constexpr std::uint64_t kMaxElemSize = 0x10000;      // component sizes seen: 0xb30 (col47), 0xf88 (sel77)
constexpr std::int32_t kMinPedItemSize = 0xa0;       // the reader needs +0x30 and +0x9c; pool items are 0x100
constexpr std::int32_t kMaxPedItemSize = 0x8000;     // keeps row * size below 2^32, as the game's 32-bit multiply

// ---------------------------------------------------------------- steps
struct Ctx {
    std::uintptr_t base;
};

std::uint64_t read_player(const Ctx& c, Why& why) noexcept {
    std::uint64_t p = 0;
    if (!rd_global(c.base, bc::kLocalPlayerPedRva, p)) { why = Why::bad_player; return 0; }
    if (p == 0) { why = Why::no_player; return 0; }
    std::uint8_t kind = 0;
    if (!pure::user_ptr(p, 8) || !rd(p + bc::kEntityKind, kind) || kind != bc::kKindPed) { why = Why::bad_player; return 0; }
    return p;
}

// Vehicle the ped is in, as 0x144dd7510 (IS_PED_IN_ANY_VEHICLE without the "getting in" alternatives).
std::uint64_t read_ped_vehicle(const Ctx& c, std::uint64_t ped, Why& why) noexcept {
    std::uint32_t id = 0, stride = 0;
    std::uint64_t map = 0, cols = 0;
    if (!rd(ped + bc::kEntityEcsId, id)) { why = Why::bad_player; return 0; }
    if ((id & bc::kPedArchMask) != bc::kPedArchMaskedValue) { why = Why::bad_ecs; return 0; }
    if (!rd_global(c.base, bc::kPedStoreStrideRva, stride) || !rd_global(c.base, bc::kPedStoreMapRva, map) ||
        !rd_global(c.base, bc::kPedStoreColumnsRva, cols) || !pure::user_ptr(map, 2) || !pure::user_ptr(cols, 8)) {
        why = Why::bad_ecs;
        return 0;
    }
    std::uint64_t index = 0;
    if (!pure::ecs_map_index(id & bc::kEcsRowMask, stride, bc::kPedColVehicle, index)) { why = Why::bad_ecs; return 0; }
    std::uint16_t slot = 0;
    if (!rd(map + index * 2, slot)) { why = Why::bad_ecs; return 0; }
    if (slot == 0xffff) { why = Why::on_foot; return 0; }
    std::uint64_t col_base = 0, elem = 0, comp = 0;
    const std::uint64_t entry = cols + static_cast<std::uint64_t>(bc::kPedColVehicle) * bc::kColumnEntrySize;
    if (!rd(entry, col_base) || !rd(entry + 8, elem) ||
        !pure::ecs_component(slot, col_base, elem, bc::kColVehMinSize, comp)) {
        why = Why::bad_ecs;
        return 0;
    }
    std::uint8_t flags = 0;
    std::uint64_t veh = 0;
    if (!rd(comp + bc::kColVehFlags, flags) || !rd(comp + bc::kColVehVehicle, veh)) { why = Why::bad_ecs; return 0; }
    if (!(flags & bc::kColVehInVehicleBit) || veh == 0) { why = Why::on_foot; return 0; }
    std::uint8_t kind = 0;
    if (!pure::user_ptr(veh, 8) || !rd(veh + bc::kEntityKind, kind) || kind != bc::kKindVehicle) {
        why = Why::bad_vehicle;
        return 0;
    }
    return veh;
}

// Driver of `veh` against `player`, as GET_DRIVER_OF_VEHICLE (0x144eb3750 -> 0x144eb37f0). Where the game answers
// "no driver" (no seat component, seat index >= 16, empty or dead ref) this answers `other`; a failed read or an
// implausible table answers `unknown`.
pure::Driver read_driver(const Ctx& c, std::uint64_t veh, std::uint64_t player) noexcept {
    using pure::Driver;
    std::uint32_t id = 0;
    if (!rd(veh + bc::kEntityEcsId, id)) return Driver::unknown;
    const std::uint32_t arch = (id >> bc::kEcsArchShift) & bc::kEcsArchMask;
    const std::uint32_t rec = bc::kArchTableRva + arch * bc::kArchRecordSize;
    std::int32_t stride = 0;
    std::uint8_t sel = 0;
    std::uint64_t map = 0, cols = 0;
    if (!rd_global(c.base, rec + bc::kArchStride, stride) || !rd_global(c.base, rec + bc::kArchSeatSelector, sel))
        return Driver::unknown;
    if (stride == 0 || sel == 0xff) return Driver::other;
    if (stride < 0 || !rd_global(c.base, rec + bc::kArchMap, map) || !rd_global(c.base, rec + bc::kArchColumns, cols) ||
        !pure::user_ptr(map, 2) || !pure::user_ptr(cols, 8))
        return Driver::unknown;
    std::uint64_t index = 0;
    if (!pure::ecs_map_index(id & bc::kEcsRowMask, static_cast<std::uint32_t>(stride), sel, index)) return Driver::unknown;
    std::uint16_t slot = 0;
    if (!rd(map + index * 2, slot)) return Driver::unknown;
    if (slot == 0xffff) return Driver::other;
    std::uint64_t col_base = 0, elem = 0, comp = 0;
    const std::uint64_t entry = cols + static_cast<std::uint64_t>(sel) * bc::kColumnEntrySize;
    if (!rd(entry, col_base) || !rd(entry + 8, elem) || !pure::ecs_component(slot, col_base, elem, bc::kSeatMinSize, comp))
        return Driver::unknown;
    const std::uint64_t seats = comp + bc::kSeatBlock;
    std::uint8_t drv = 0;
    if (!rd(seats, drv)) return Driver::unknown;
    if (drv >= bc::kSeatCount) return Driver::other;
    std::uint32_t ref = 0;
    if (!rd(seats + bc::kSeatRefs + static_cast<std::uint64_t>(drv) * 4, ref)) return Driver::unknown;
    if (ref == bc::kSeatEmptyRef) return Driver::other;

    std::uint64_t pool = 0, storage = 0, flags = 0;
    std::int32_t item = 0;
    std::uint32_t mask = 0;
    if (!rd_global(c.base, bc::kPedPoolRva, pool) || !pure::user_ptr(pool, 8) || !rd(pool + bc::kPoolStorage, storage) ||
        !rd(pool + bc::kPoolItemSize, item) || !rd(pool + bc::kPoolFlags, flags) || !rd(pool + bc::kPoolOccupiedMask, mask) ||
        !pure::user_ptr(storage, 8) || !pure::user_ptr(flags, 4) || item < kMinPedItemSize || item > kMaxPedItemSize)
        return Driver::unknown;
    const std::uint32_t row = ref & bc::kEcsRowMask;
    std::uint32_t row_flags = 0;
    if (!rd(flags + static_cast<std::uint64_t>(row) * 4, row_flags)) return Driver::unknown;
    if (!pure::pool_ref_live(ref, row_flags, mask)) return Driver::other;
    const std::uint64_t ped = storage + static_cast<std::uint64_t>(row) * static_cast<std::uint64_t>(item);
    return ped == player ? Driver::player : Driver::other;
}

bool read_aircraft(std::uint64_t veh, std::uint32_t& type) noexcept {
    std::uint64_t mi = 0;
    std::uint8_t kind = 0;
    if (!rd(veh + bc::kEntityModelInfo, mi) || !pure::user_ptr(mi, 8) || !rd(mi + bc::kModelKindByte, kind) ||
        !rd(mi + bc::kModelVehicleType, type)) {
        type = 0xffffffffu;
        return false;
    }
    if ((kind & bc::kModelKindMask) != bc::kModelKindVehicle) type = 0xffffffffu;
    return pure::vehicle_type_is_aircraft(kind, type);
}

bool read_cinematic(const Ctx& c) noexcept {
    std::uint64_t dominant = 0, gameplay = 0, cinematic = 0;
    if (!rd_global(c.base, bc::kCamDominantDirectorRva, dominant) || !rd_global(c.base, bc::kCamGameplayDirectorRva, gameplay) ||
        !rd_global(c.base, bc::kCamCinematicDirectorRva, cinematic))
        return false;
    std::int32_t state = 0;
    std::uint8_t paused = 0;
    const bool state_ok = pure::user_ptr(cinematic, 8) && rd(cinematic + bc::kCamDirRenderState, state) &&
                          rd(cinematic + bc::kCamDirPaused, paused);
    return pure::cinematic_decision(dominant, gameplay, cinematic, state_ok, state, paused);
}

Why read_play(const Ctx& c) noexcept {
    pure::PlayFlags f;
    f.frontend_gate = bc::kFrontendGateOn;
    if (f.frontend_gate && !rd_global(c.base, bc::kFrontendActiveRva, f.frontend)) return Why::bad_ecs;
    if (!rd_global(c.base, bc::kGamePausedRva, f.game_paused) || !rd_global(c.base, bc::kSecondPauseRva, f.second_pause) ||
        !rd_global(c.base, bc::kPauseTokenMaskRva, f.pause_tokens) || !rd_global(c.base, bc::kLocalPlayerPedRva, f.local_player))
        return Why::bad_ecs;
    f.map_open = g_map_open.load(std::memory_order_relaxed);
    return pure::play_decision(f);
}

bool rva_in_data(std::uint32_t rva, std::uint32_t len) noexcept {
    for (const auto& s : m::kSections) {
        if (std::strcmp(s.name, ".data") == 0)
            return pure::range_in(rva, len, s.rva, static_cast<std::uint64_t>(s.rva) + s.vsize);
    }
    return false;
}

} // namespace

// ---------------------------------------------------------------- pure
namespace pure {

Why play_decision(const PlayFlags& f) noexcept {
    if (f.frontend_gate && f.frontend) return Why::frontend;
    if (f.game_paused) return Why::game_paused;
    if (f.second_pause) return Why::second_pause;
    if (f.pause_tokens) return Why::pause_tokens;
    if (f.map_open) return Why::map_open;
    if (f.local_player == 0) return Why::no_player;
    return Why::ok;
}

bool user_ptr(std::uint64_t p, std::uint64_t align) noexcept {
    return p >= 0x10000 && p < 0x00007FFFFFFF0000ull && (p & (align - 1)) == 0;
}

bool range_in(std::uint64_t p, std::uint64_t n, std::uint64_t lo, std::uint64_t hi) noexcept {
    return p >= lo && p <= hi && n <= hi - p;
}

bool ecs_map_index(std::uint32_t row, std::uint32_t stride, std::uint32_t column, std::uint64_t& index) noexcept {
    if (row >= bc::kEcsRowMask || stride == 0 || stride > kMaxRowStride || column >= stride) return false;
    index = static_cast<std::uint64_t>(row) * stride + column;
    return true;
}

bool ecs_component(std::uint16_t slot, std::uint64_t column_base, std::uint64_t elem_size, std::uint64_t min_size,
                   std::uint64_t& out) noexcept {
    if (slot == 0xffff || elem_size < min_size || elem_size > kMaxElemSize || !user_ptr(column_base, 8)) return false;
    const std::uint64_t p = column_base + static_cast<std::uint64_t>(slot) * elem_size;   // < 2^16 * 2^16 + 2^47
    if (!user_ptr(p, 8) || !range_in(p, min_size, 0x10000, 0x00007FFFFFFF0000ull)) return false;
    out = p;
    return true;
}

bool pool_ref_live(std::uint32_t ref, std::uint32_t row_flags, std::uint32_t occupied_mask) noexcept {
    return (row_flags & bc::kPoolFlagGenMask) == (ref & bc::kPoolRefGenMask) && (~row_flags & occupied_mask) == 0;
}

bool vehicle_type_is_aircraft(std::uint8_t model_kind_byte, std::uint32_t vehicle_type) noexcept {
    if ((model_kind_byte & bc::kModelKindMask) != bc::kModelKindVehicle) return false;
    return vehicle_type < 32 && ((bc::kAircraftTypeMask >> vehicle_type) & 1u) != 0;
}

Seat seat_decision(bool in_play, bool in_vehicle, Driver driver, bool aircraft) noexcept {
    if (!in_play || !in_vehicle) return Seat::none;
    switch (driver) {
    case Driver::player: return aircraft ? Seat::aircraft_pilot : Seat::driver;
    case Driver::other: return Seat::passenger;
    default: return Seat::none;
    }
}

bool cinematic_decision(std::uint64_t dominant, std::uint64_t gameplay, std::uint64_t cinematic, bool cin_state_ok,
                        std::int32_t cin_render_state, std::uint8_t cin_paused) noexcept {
    const bool dom_ok = user_ptr(dominant, 8), game_ok = user_ptr(gameplay, 8), cin_ok = user_ptr(cinematic, 8);
    if (cin_ok) {
        if (dominant == cinematic) return true;
        // Blending in or out: not paused and render state not "off" (3). Values above 3 are not a known state.
        if (cin_state_ok && cin_paused == 0 && cin_render_state >= 0 && cin_render_state < bc::kCamRenderStateOff)
            return true;
    }
    return dom_ok && game_ok && dominant != gameplay;
}

} // namespace pure

// ---------------------------------------------------------------- binding
bool bind(const std::uint8_t* base, std::size_t size, const char* accepted_build) noexcept {
    g_base.store(0, std::memory_order_release);
    if (!base || !accepted_build || std::strcmp(accepted_build, m::kGameBuild) != 0 || size != m::kSizeOfImage) return false;
    if (!pure::user_ptr(reinterpret_cast<std::uintptr_t>(base), 0x10000)) return false;
    const struct { std::uint32_t rva, len; } globals[] = {
        { bc::kGamePausedRva, 1 }, { bc::kSecondPauseRva, 1 }, { bc::kPauseTokenMaskRva, 1 }, { bc::kFrontendActiveRva, 1 },
        { bc::kLocalPlayerPedRva, 8 }, { bc::kPedStoreStrideRva, 4 }, { bc::kPedStoreMapRva, 8 }, { bc::kPedStoreColumnsRva, 8 },
        { bc::kArchTableRva, bc::kArchRecordSize * bc::kArchCount }, { bc::kPedPoolRva, 8 },
        { bc::kCamGameplayDirectorRva, 8 }, { bc::kCamCinematicDirectorRva, 8 }, { bc::kCamDominantDirectorRva, 8 },
    };
    for (const auto& g : globals)
        if (!rva_in_data(g.rva, g.len)) return false;
    g_base.store(reinterpret_cast<std::uintptr_t>(base), std::memory_order_release);
    return true;
}

void unbind() noexcept { g_base.store(0, std::memory_order_release); }
bool bound() noexcept { return g_base.load(std::memory_order_acquire) != 0; }
void note_map_open(bool open) noexcept { g_map_open.store(open, std::memory_order_relaxed); }

// ---------------------------------------------------------------- queries
void read_state(State& out) noexcept {
    out = State{};
    const Ctx c{ g_base.load(std::memory_order_acquire) };
    if (!c.base) return;
    out.bound = true;
    const Why play = read_play(c);
    Why chain = Why::ok;
    out.player = read_player(c, chain);
    out.in_play = play == Why::ok && out.player != 0;   // same answer as in_play()
    if (out.player) out.vehicle = read_ped_vehicle(c, out.player, chain);
    pure::Driver driver = pure::Driver::unknown;
    if (out.vehicle) {
        out.aircraft = read_aircraft(out.vehicle, out.vehicle_type);
        if (out.in_play) {
            driver = read_driver(c, out.vehicle, out.player);
            if (driver == pure::Driver::unknown) chain = Why::driver_unknown;
        }
    }
    out.seat = pure::seat_decision(out.in_play, out.vehicle != 0, driver, out.aircraft);
    out.cinematic = out.in_play && read_cinematic(c);
    out.why = play != Why::ok ? play : chain;
}

bool in_play() noexcept {
    const Ctx c{ g_base.load(std::memory_order_acquire) };
    if (!c.base || read_play(c) != Why::ok) return false;
    Why why = Why::ok;
    return read_player(c, why) != 0;
}

Seat seat() noexcept {
    State s;
    read_state(s);
    return s.seat;
}

std::uint64_t player_vehicle() noexcept {
    const Ctx c{ g_base.load(std::memory_order_acquire) };
    if (!c.base) return 0;
    Why why = Why::ok;
    const std::uint64_t p = read_player(c, why);
    return p ? read_ped_vehicle(c, p, why) : 0;
}

bool vehicle_is_aircraft(std::uint64_t vehicle) noexcept {
    if (!g_base.load(std::memory_order_acquire) || !pure::user_ptr(vehicle, 8)) return false;
    std::uint8_t kind = 0;
    if (!rd(vehicle + bc::kEntityKind, kind) || kind != bc::kKindVehicle) return false;
    std::uint32_t type = 0;
    return read_aircraft(vehicle, type);
}

bool cinematic_camera_active() noexcept {
    const Ctx c{ g_base.load(std::memory_order_acquire) };
    if (!c.base || read_play(c) != Why::ok) return false;
    Why why = Why::ok;
    return read_player(c, why) != 0 && read_cinematic(c);   // the same "in play" as in_play() and read_state()
}

} // namespace g6rt::vehicle
