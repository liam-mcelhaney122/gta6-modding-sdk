// Offline test of vehicle_state.cpp: a fake 1.0.2.1 image (the real SizeOfImage reserved, only the pages of the
// globals committed) with fake ped / vehicle / ECS / pool / camera records, covering every branch of the readers.
// Reserved-but-uncommitted pages, a PAGE_GUARD page and non-canonical values stand in for bad pointers; the reads
// must fail cleanly (SEH) and never crash the process.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "build_consts.hpp"
#include "manifest_1_0_2_1.inc"
#include "vehicle_state.hpp"

namespace bc = g6rt::build;
namespace v = g6rt::vehicle;
using v::Seat;
using v::Why;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (cond) { ++g_pass; }                                                 \
        else { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__);       \
               std::printf(__VA_ARGS__); std::printf("\n"); }                   \
    } while (0)

static std::uint8_t* commit(void* at, std::size_t n) {
    return static_cast<std::uint8_t*>(VirtualAlloc(at, n, MEM_COMMIT, PAGE_READWRITE));
}
static std::uint8_t* heap(std::size_t n) {
    return static_cast<std::uint8_t*>(VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
}
template <class T> static void put(std::uint8_t* p, std::size_t off, T val) { std::memcpy(p + off, &val, sizeof val); }
template <class T> static void put(std::uint64_t p, std::size_t off, T val) { put(reinterpret_cast<std::uint8_t*>(p), off, val); }
static std::uint64_t addr(const void* p) { return reinterpret_cast<std::uint64_t>(p); }

static const char* seat_name(Seat s) {
    switch (s) {
    case Seat::none: return "none";
    case Seat::driver: return "driver";
    case Seat::aircraft_pilot: return "aircraft_pilot";
    case Seat::passenger: return "passenger";
    }
    return "?";
}

// ------------------------------------------------------------------ the fake world
constexpr std::uint32_t kPedRow = 5;          // player's ECS row in the ped store
constexpr std::uint32_t kVehRow = 7;          // vehicle's ECS row in archetype 2
constexpr std::uint32_t kStride = 0x80;       // columns per row (both stores)
constexpr std::uint16_t kCol47Slot = 2;
constexpr std::uint16_t kSeatSlot = 1;
constexpr std::uint8_t kSeatSel = 0x3f;
constexpr std::uint32_t kCol47Size = 0xb30;
constexpr std::uint32_t kSeatSize = 0xf88;
constexpr std::uint32_t kPoolItem = 0x100;
constexpr std::uint32_t kPlayerPoolRow = 9, kOtherPoolRow = 3;
constexpr std::uint32_t kGen = 0x00a20000;    // generation bits of the pool refs
constexpr std::uint32_t kOccupied = 0x1;

struct World {
    std::uint8_t* img = nullptr;       // reserved SizeOfImage
    std::uint8_t* ped_map = nullptr;   // u16 map
    std::uint8_t* ped_cols = nullptr;
    std::uint8_t* col47 = nullptr;     // column base
    std::uint8_t* arch_map = nullptr;
    std::uint8_t* arch_cols = nullptr;
    std::uint8_t* seats = nullptr;     // column base
    std::uint8_t* pool = nullptr;
    std::uint8_t* pool_storage = nullptr;
    std::uint8_t* pool_flags = nullptr;
    std::uint8_t* veh = nullptr;
    std::uint8_t* model = nullptr;
    std::uint8_t* dir_game = nullptr;
    std::uint8_t* dir_cin = nullptr;
    std::uint8_t* dir_other = nullptr;
    std::uint8_t* guard_page = nullptr;
    std::uint64_t player = 0, other_ped = 0;

    std::uint8_t* g(std::uint32_t rva) const { return img + rva; }
    std::uint8_t* col47_comp() const { return col47 + kCol47Slot * kCol47Size; }
    std::uint8_t* seat_comp() const { return seats + kSeatSlot * kSeatSize; }
    std::uint8_t* arch_rec(std::uint32_t arch) const { return g(bc::kArchTableRva + arch * bc::kArchRecordSize); }
};

static bool build_world(World& w) {
    w.img = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, g6rt::manifest::kSizeOfImage, MEM_RESERVE, PAGE_NOACCESS));
    if (!w.img) return false;
    const std::uint32_t pages[] = { bc::kGamePausedRva, bc::kPauseTokenMaskRva, bc::kFrontendActiveRva, bc::kLocalPlayerPedRva,
                                    bc::kPedStoreStrideRva, bc::kPedPoolRva, bc::kCamGameplayDirectorRva,
                                    bc::kCamCinematicDirectorRva };
    for (std::uint32_t rva : pages)
        if (!commit(w.img + rva, 0x10)) return false;
    if (!commit(w.img + bc::kArchTableRva, bc::kArchRecordSize * bc::kArchCount)) return false;

    // Ped store and column 0x47.
    w.ped_map = heap((kPedRow + 1) * kStride * 2);
    w.ped_cols = heap(kStride * 0x10);
    w.col47 = heap((kCol47Slot + 1) * kCol47Size);
    // Generic archetype 2 (vehicles): seat component.
    w.arch_map = heap((kVehRow + 1) * kStride * 2);
    w.arch_cols = heap(kStride * 0x10);
    w.seats = heap((kSeatSlot + 1) * kSeatSize);
    // Ped pool.
    w.pool = heap(0x40);
    w.pool_storage = heap(16 * kPoolItem);
    w.pool_flags = heap(16 * 4);
    w.veh = heap(0x100);
    w.model = heap(0x200);
    w.dir_game = heap(0x300);
    w.dir_cin = heap(0x300);
    w.dir_other = heap(0x300);
    w.guard_page = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD));
    if (!w.ped_map || !w.ped_cols || !w.col47 || !w.arch_map || !w.arch_cols || !w.seats || !w.pool || !w.pool_storage ||
        !w.pool_flags || !w.veh || !w.model || !w.dir_game || !w.dir_cin || !w.dir_other || !w.guard_page)
        return false;
    w.player = addr(w.pool_storage + kPlayerPoolRow * kPoolItem);
    w.other_ped = addr(w.pool_storage + kOtherPoolRow * kPoolItem);
    return true;
}

// A driver sitting in a car, in play, gameplay camera. Every test starts from here.
static void reset_world(World& w) {
    const std::uint8_t zero1 = 0;
    put(w.g(bc::kGamePausedRva), 0, zero1);
    put(w.g(bc::kSecondPauseRva), 0, zero1);
    put(w.g(bc::kPauseTokenMaskRva), 0, zero1);
    put(w.g(bc::kFrontendActiveRva), 0, zero1);
    put(w.g(bc::kLocalPlayerPedRva), 0, w.player);
    v::note_map_open(false);

    for (std::uint64_t p : { w.player, w.other_ped }) {
        put(p, bc::kEntityKind, bc::kKindPed);
        put(p, bc::kEntityEcsId, static_cast<std::uint32_t>(bc::kPedArchMaskedValue | kPedRow));
    }
    put(w.other_ped, bc::kEntityEcsId, static_cast<std::uint32_t>(bc::kPedArchMaskedValue | (kPedRow + 100)));

    put(w.g(bc::kPedStoreStrideRva), 0, kStride);
    put(w.g(bc::kPedStoreMapRva), 0, addr(w.ped_map));
    put(w.g(bc::kPedStoreColumnsRva), 0, addr(w.ped_cols));
    std::memset(w.ped_map, 0xff, (kPedRow + 1) * kStride * 2);
    put(w.ped_map, (kPedRow * kStride + bc::kPedColVehicle) * 2, kCol47Slot);
    put(w.ped_cols, bc::kPedColVehicle * 0x10, addr(w.col47));
    put(w.ped_cols, bc::kPedColVehicle * 0x10 + 8, static_cast<std::uint64_t>(kCol47Size));
    std::memset(w.col47, 0, (kCol47Slot + 1) * kCol47Size);
    put(w.col47_comp(), bc::kColVehFlags, static_cast<std::uint8_t>(0x20 | 0x01));
    put(w.col47_comp(), bc::kColVehVehicle, addr(w.veh));

    std::memset(w.veh, 0, 0x100);
    put(w.veh, bc::kEntityKind, bc::kKindVehicle);
    put(w.veh, bc::kEntityEcsId, static_cast<std::uint32_t>((2u << 17) | kVehRow));
    put(w.veh, bc::kEntityModelInfo, addr(w.model));
    std::memset(w.model, 0, 0x200);
    put(w.model, bc::kModelKindByte, static_cast<std::uint8_t>(0x10 | bc::kModelKindVehicle));
    put(w.model, bc::kModelVehicleType, 0u);   // car

    std::memset(w.arch_rec(0), 0, bc::kArchRecordSize * bc::kArchCount);
    std::uint8_t* rec = w.arch_rec(2);
    put(rec, bc::kArchStride, static_cast<std::int32_t>(kStride));
    put(rec, bc::kArchMap, addr(w.arch_map));
    put(rec, bc::kArchColumns, addr(w.arch_cols));
    put(rec, bc::kArchSeatSelector, kSeatSel);
    std::memset(w.arch_map, 0xff, (kVehRow + 1) * kStride * 2);
    put(w.arch_map, (kVehRow * kStride + kSeatSel) * 2, kSeatSlot);
    put(w.arch_cols, kSeatSel * 0x10, addr(w.seats));
    put(w.arch_cols, kSeatSel * 0x10 + 8, static_cast<std::uint64_t>(kSeatSize));
    std::memset(w.seats, 0, (kSeatSlot + 1) * kSeatSize);
    std::uint8_t* sb = w.seat_comp() + bc::kSeatBlock;
    put(sb, 0, static_cast<std::uint8_t>(0));   // driver seat index
    for (std::uint32_t i = 0; i < bc::kSeatCount; ++i) put(sb, bc::kSeatRefs + i * 4, bc::kSeatEmptyRef);
    put(sb, bc::kSeatRefs, kGen | kPlayerPoolRow);

    put(w.g(bc::kPedPoolRva), 0, addr(w.pool));
    std::memset(w.pool, 0, 0x40);
    put(w.pool, bc::kPoolStorage, addr(w.pool_storage));
    put(w.pool, bc::kPoolItemSize, static_cast<std::int32_t>(kPoolItem));
    put(w.pool, bc::kPoolFlags, addr(w.pool_flags));
    put(w.pool, bc::kPoolOccupiedMask, kOccupied);
    std::memset(w.pool_flags, 0, 16 * 4);
    put(w.pool_flags, kPlayerPoolRow * 4, kGen | kOccupied);
    put(w.pool_flags, kOtherPoolRow * 4, kGen | kOccupied);

    for (std::uint8_t* d : { w.dir_game, w.dir_cin, w.dir_other }) {
        std::memset(d, 0, 0x300);
        put(d, bc::kCamDirRenderState, static_cast<std::int32_t>(3));
    }
    put(w.g(bc::kCamGameplayDirectorRva), 0, addr(w.dir_game));
    put(w.g(bc::kCamCinematicDirectorRva), 0, addr(w.dir_cin));
    put(w.g(bc::kCamDominantDirectorRva), 0, addr(w.dir_game));
}

static v::State state() {
    v::State s;
    v::read_state(s);
    return s;
}

#define EXPECT_SEAT(want, why_want, label)                                                                         \
    do {                                                                                                           \
        const v::State s_ = state();                                                                               \
        CHECK(s_.seat == (want) && v::seat() == (want), "%s: seat %s, want %s", label, seat_name(s_.seat),         \
              seat_name(want));                                                                                    \
        CHECK(s_.why == (why_want), "%s: why %d, want %d", label, static_cast<int>(s_.why), static_cast<int>(why_want)); \
    } while (0)

// ------------------------------------------------------------------ tests
static void test_pure() {
    using namespace v::pure;
    CHECK(user_ptr(0x10000, 8) && !user_ptr(0xffff, 1) && !user_ptr(0, 1), "user_ptr low bound");
    CHECK(!user_ptr(0x00007FFFFFFF0000ull, 1) && user_ptr(0x00007FFFFFFEFFF8ull, 8), "user_ptr high bound");
    CHECK(!user_ptr(0xFFFF800000000000ull, 8) && !user_ptr(0x10004, 8) && user_ptr(0x10004, 4), "user_ptr canonical / align");
    CHECK(range_in(0x100, 0x10, 0x100, 0x110) && !range_in(0x100, 0x11, 0x100, 0x110) && !range_in(0xff, 1, 0x100, 0x110),
          "range_in edges");
    CHECK(!range_in(0xfffffffffffffff0ull, 0x20, 0, 0xffffffffffffffffull), "range_in overflow");
    std::uint64_t idx = 0;
    CHECK(ecs_map_index(5, 0x80, 0x47, idx) && idx == 5 * 0x80 + 0x47, "map index");
    CHECK(!ecs_map_index(5, 0, 0x47, idx) && !ecs_map_index(5, 0x40, 0x47, idx) && !ecs_map_index(5, 2000, 0x47, idx) &&
          !ecs_map_index(0x1ffff, 0x80, 0x47, idx), "map index bounds");
    std::uint64_t c = 0;
    CHECK(ecs_component(2, 0x100000, 0xb30, 0x8a0, c) && c == 0x100000 + 2 * 0xb30, "component address");
    CHECK(!ecs_component(0xffff, 0x100000, 0xb30, 0x8a0, c) && !ecs_component(2, 0x100000, 0x800, 0x8a0, c) &&
          !ecs_component(2, 0x100000, 0x20000, 0x8a0, c) && !ecs_component(2, 0, 0xb30, 0x8a0, c) &&
          !ecs_component(2, 0x100001, 0xb30, 0x8a0, c), "component bounds");
    CHECK(!ecs_component(0xfffe, 0x00007FFFFFF00000ull, 0xb30, 0x8a0, c), "component past user space");
    CHECK(pool_ref_live(kGen | 9, kGen | 1, 1) && !pool_ref_live(kGen | 9, kGen, 1) &&
          !pool_ref_live(0x00a40009, kGen | 1, 1) && !pool_ref_live(0xf8a20009, kGen | 1, 1), "pool ref");
    CHECK(vehicle_type_is_aircraft(5, 1) && vehicle_type_is_aircraft(0x15, 5) && !vehicle_type_is_aircraft(5, 6) &&
          !vehicle_type_is_aircraft(5, 0) && !vehicle_type_is_aircraft(4, 1), "aircraft types");
    CHECK(seat_decision(true, true, Driver::player, false) == Seat::driver &&
          seat_decision(true, true, Driver::player, true) == Seat::aircraft_pilot &&
          seat_decision(true, true, Driver::other, true) == Seat::passenger &&
          seat_decision(true, true, Driver::unknown, false) == Seat::none &&
          seat_decision(false, true, Driver::player, false) == Seat::none &&
          seat_decision(true, false, Driver::player, false) == Seat::none, "seat decisions");
    PlayFlags f;
    f.local_player = 0x10000;
    CHECK(play_decision(f) == Why::ok, "play ok");
    f.frontend = 1;
    CHECK(play_decision(f) == Why::ok, "front end ignored while its gate is off");
    f.frontend_gate = true;
    CHECK(play_decision(f) == Why::frontend, "front end with the gate on");
    f = PlayFlags{};
    CHECK(play_decision(f) == Why::no_player, "no player");
    f.local_player = 0x10000;
    f.map_open = true;
    CHECK(play_decision(f) == Why::map_open, "map open");
    const std::uint64_t G = 0x20000, C = 0x30000, O = 0x40000;
    CHECK(!cinematic_decision(G, G, C, true, 3, 0), "gameplay dominant, cinematic off");
    CHECK(cinematic_decision(C, G, C, true, 3, 0), "cinematic dominant");
    CHECK(cinematic_decision(G, G, C, true, 1, 0) && cinematic_decision(G, G, C, true, 0, 0), "cinematic blending");
    CHECK(!cinematic_decision(G, G, C, true, 1, 1), "cinematic paused");
    CHECK(!cinematic_decision(G, G, C, true, 7, 0) && !cinematic_decision(G, G, C, true, -1, 0), "unknown render state");
    CHECK(!cinematic_decision(G, G, C, false, 1, 0), "state unread");
    CHECK(cinematic_decision(O, G, C, true, 3, 0), "another director dominant");
    CHECK(!cinematic_decision(0, G, C, true, 3, 0) && !cinematic_decision(O, 0, 0, false, 0, 0) &&
          !cinematic_decision(0x13, 0x2000, 0x17, false, 0, 0), "invalid director pointers");
}

static void test_binding(World& w) {
    v::unbind();
    reset_world(w);   // a valid driver in memory: the answers below come from the binding alone
    const v::State s = state();
    CHECK(!s.bound && s.why == Why::unbound && s.seat == Seat::none, "unbound state");
    CHECK(!v::in_play() && v::player_vehicle() == 0 && v::seat() == Seat::none && !v::cinematic_camera_active() &&
          !v::vehicle_is_aircraft(addr(w.veh)), "unbound queries");
    const std::size_t size = g6rt::manifest::kSizeOfImage;
    CHECK(!v::bind(w.img, size, "1.0.2.2") && !v::bound(), "other build refused");
    CHECK(!v::bind(w.img, size, nullptr) && !v::bind(nullptr, size, "1.0.2.1"), "null inputs refused");
    CHECK(!v::bind(w.img, size - 0x1000, "1.0.2.1"), "other SizeOfImage refused");
    CHECK(!v::bind(w.img + 8, size, "1.0.2.1"), "unaligned base refused");
    CHECK(!v::bound() && v::seat() == Seat::none, "refusals leave it unbound");
    CHECK(v::bind(w.img, size, "1.0.2.1") && v::bound(), "1.0.2.1 accepted");
    // A refused re-bind drops the earlier binding.
    CHECK(!v::bind(w.img, size, "1.0.3.0") && !v::bound() && v::seat() == Seat::none, "refused re-bind unbinds");
    CHECK(v::bind(w.img, size, "1.0.2.1"), "bind again");
}

static void test_seats(World& w) {
    reset_world(w);
    EXPECT_SEAT(Seat::driver, Why::ok, "car driver");
    CHECK(v::player_vehicle() == addr(w.veh) && v::in_play() && !v::vehicle_is_aircraft(addr(w.veh)), "car driver queries");
    {
        const v::State s = state();
        CHECK(s.player == w.player && s.vehicle == addr(w.veh) && s.vehicle_type == 0 && !s.aircraft && !s.cinematic,
              "car driver state");
    }

    // On foot: flag cleared, then vehicle pointer 0 with the flag set, then no column-0x47 row.
    reset_world(w);
    put(w.col47_comp(), bc::kColVehFlags, static_cast<std::uint8_t>(0x01));
    EXPECT_SEAT(Seat::none, Why::on_foot, "on foot (flag)");
    CHECK(v::player_vehicle() == 0 && v::in_play(), "on foot queries");
    reset_world(w);
    put(w.col47_comp(), bc::kColVehVehicle, std::uint64_t{0});
    EXPECT_SEAT(Seat::none, Why::on_foot, "on foot (null vehicle)");
    reset_world(w);
    put(w.ped_map, (kPedRow * kStride + bc::kPedColVehicle) * 2, static_cast<std::uint16_t>(0xffff));
    EXPECT_SEAT(Seat::none, Why::on_foot, "on foot (no column row)");

    // Passenger: another ped drives; the driver seat is empty; the driver index is past the table; a dead ref.
    reset_world(w);
    put(w.seat_comp() + bc::kSeatBlock, bc::kSeatRefs, kGen | kOtherPoolRow);
    put(w.seat_comp() + bc::kSeatBlock, bc::kSeatRefs + 4, kGen | kPlayerPoolRow);
    EXPECT_SEAT(Seat::passenger, Why::ok, "passenger, other driver");
    CHECK(v::player_vehicle() == addr(w.veh), "passenger vehicle");
    reset_world(w);
    put(w.seat_comp() + bc::kSeatBlock, bc::kSeatRefs, bc::kSeatEmptyRef);
    EXPECT_SEAT(Seat::passenger, Why::ok, "passenger, empty driver seat");
    reset_world(w);
    put(w.seat_comp() + bc::kSeatBlock, 0, static_cast<std::uint8_t>(0x10));
    EXPECT_SEAT(Seat::passenger, Why::ok, "driver index 16");
    reset_world(w);
    put(w.pool_flags, kPlayerPoolRow * 4, 0x00a40000u | kOccupied);
    EXPECT_SEAT(Seat::passenger, Why::ok, "stale driver ref (generation)");
    reset_world(w);
    put(w.pool_flags, kPlayerPoolRow * 4, kGen);
    EXPECT_SEAT(Seat::passenger, Why::ok, "driver slot not occupied");
    // The player sits in seat 3 and seat 3 is the driver seat.
    reset_world(w);
    put(w.seat_comp() + bc::kSeatBlock, bc::kSeatRefs, bc::kSeatEmptyRef);
    put(w.seat_comp() + bc::kSeatBlock, bc::kSeatRefs + 12, kGen | kPlayerPoolRow);
    put(w.seat_comp() + bc::kSeatBlock, 0, static_cast<std::uint8_t>(3));
    EXPECT_SEAT(Seat::driver, Why::ok, "driver seat index 3");
    // No seat component in the archetype: the game says "no driver".
    reset_world(w);
    put(w.arch_rec(2), bc::kArchSeatSelector, static_cast<std::uint8_t>(0xff));
    EXPECT_SEAT(Seat::passenger, Why::ok, "archetype without seats");
    reset_world(w);
    put(w.arch_rec(2), bc::kArchStride, std::int32_t{0});
    EXPECT_SEAT(Seat::passenger, Why::ok, "unused archetype");

    // Aircraft: plane 1 and helicopter 5 are pilots; 6 (LarpCity's blimp) is not counted; a non-vehicle model is not.
    for (std::uint32_t type : { 1u, 5u }) {
        reset_world(w);
        put(w.model, bc::kModelVehicleType, type);
        EXPECT_SEAT(Seat::aircraft_pilot, Why::ok, "pilot");
        CHECK(v::vehicle_is_aircraft(addr(w.veh)) && state().vehicle_type == type, "aircraft type %u", type);
        put(w.seat_comp() + bc::kSeatBlock, bc::kSeatRefs, kGen | kOtherPoolRow);
        EXPECT_SEAT(Seat::passenger, Why::ok, "aircraft passenger");
    }
    reset_world(w);
    put(w.model, bc::kModelVehicleType, 6u);
    EXPECT_SEAT(Seat::driver, Why::ok, "type 6 not counted as aircraft");
    reset_world(w);
    put(w.model, bc::kModelVehicleType, 1u);
    put(w.model, bc::kModelKindByte, static_cast<std::uint8_t>(3));
    EXPECT_SEAT(Seat::driver, Why::ok, "plane type on a non-vehicle model");
    CHECK(state().vehicle_type == 0xffffffffu, "non-vehicle model has no vehicle type");
    reset_world(w);
    put(w.veh, bc::kEntityModelInfo, std::uint64_t{0});
    EXPECT_SEAT(Seat::driver, Why::ok, "no model info");
    CHECK(!v::vehicle_is_aircraft(addr(w.veh)), "no model info is not aircraft");
    CHECK(!v::vehicle_is_aircraft(0) && !v::vehicle_is_aircraft(addr(w.veh) + 1) && !v::vehicle_is_aircraft(w.player),
          "vehicle_is_aircraft rejects null, misaligned, a ped");
}

static void test_play_gates(World& w) {
    struct G { std::uint32_t rva; Why why; const char* name; };
    const G gates[] = { { bc::kGamePausedRva, Why::game_paused, "game paused" },
                        { bc::kSecondPauseRva, Why::second_pause, "second pause" },
                        { bc::kPauseTokenMaskRva, Why::pause_tokens, "pause tokens" } };
    for (const G& g : gates) {
        reset_world(w);
        put(w.g(g.rva), 0, static_cast<std::uint8_t>(g.rva == bc::kPauseTokenMaskRva ? 2 : 1));
        EXPECT_SEAT(Seat::none, g.why, g.name);
        CHECK(!v::in_play() && v::player_vehicle() == addr(w.veh), "%s: in_play false, vehicle still known", g.name);
    }
    reset_world(w);
    put(w.g(bc::kFrontendActiveRva), 0, static_cast<std::uint8_t>(1));
    EXPECT_SEAT(bc::kFrontendGateOn ? Seat::none : Seat::driver, bc::kFrontendGateOn ? Why::frontend : Why::ok, "front end");
    reset_world(w);
    v::note_map_open(true);
    EXPECT_SEAT(Seat::none, Why::map_open, "map open");
    v::note_map_open(false);
    EXPECT_SEAT(Seat::driver, Why::ok, "map closed");
    reset_world(w);
    put(w.g(bc::kLocalPlayerPedRva), 0, std::uint64_t{0});
    EXPECT_SEAT(Seat::none, Why::no_player, "no local player (front end / loading)");
    CHECK(!v::in_play() && v::player_vehicle() == 0, "no player queries");
}

static void test_bad_pointers(World& w) {
    const std::uint64_t uncommitted = addr(w.img) + 0x10000;   // reserved, never committed
    const std::uint64_t bad_players[] = { uncommitted, 0xFFFF800000001000ull, w.player + 4, 0x1000 };
    for (std::uint64_t p : bad_players) {
        reset_world(w);
        put(w.g(bc::kLocalPlayerPedRva), 0, p);
        EXPECT_SEAT(Seat::none, Why::bad_player, "bad player pointer");
        CHECK(!v::in_play() && v::player_vehicle() == 0, "bad player 0x%llx", static_cast<unsigned long long>(p));
    }
    reset_world(w);
    put(w.player, bc::kEntityKind, bc::kKindVehicle);
    EXPECT_SEAT(Seat::none, Why::bad_player, "player not a ped");

    const std::uint64_t bad_vehicles[] = { uncommitted, 0x00008000'00000000ull, addr(w.veh) + 2 };
    for (std::uint64_t p : bad_vehicles) {
        reset_world(w);
        put(w.col47_comp(), bc::kColVehVehicle, p);
        EXPECT_SEAT(Seat::none, Why::bad_vehicle, "bad vehicle pointer");
        CHECK(v::player_vehicle() == 0 && !v::vehicle_is_aircraft(p), "bad vehicle 0x%llx", static_cast<unsigned long long>(p));
    }
    reset_world(w);
    put(w.veh, bc::kEntityKind, bc::kKindPed);
    EXPECT_SEAT(Seat::none, Why::bad_vehicle, "vehicle not kind 2");

    // A guard page: the read fails and the guard is put back.
    reset_world(w);
    put(w.col47_comp(), bc::kColVehVehicle, addr(w.guard_page));
    EXPECT_SEAT(Seat::none, Why::bad_vehicle, "vehicle in a guard page");
    MEMORY_BASIC_INFORMATION mbi{};
    CHECK(VirtualQuery(w.guard_page, &mbi, sizeof mbi) == sizeof mbi && (mbi.Protect & PAGE_GUARD), "guard re-armed");

    // ECS tables.
    reset_world(w);
    put(w.player, bc::kEntityEcsId, static_cast<std::uint32_t>((2u << 17) | kPedRow));
    EXPECT_SEAT(Seat::none, Why::bad_ecs, "player id not archetype 3");
    reset_world(w);
    put(w.g(bc::kPedStoreStrideRva), 0, 0u);
    EXPECT_SEAT(Seat::none, Why::bad_ecs, "ped stride 0");
    reset_world(w);
    put(w.g(bc::kPedStoreStrideRva), 0, 0x40u);
    EXPECT_SEAT(Seat::none, Why::bad_ecs, "column 0x47 beyond the stride");
    reset_world(w);
    put(w.g(bc::kPedStoreMapRva), 0, uncommitted);
    EXPECT_SEAT(Seat::none, Why::bad_ecs, "ped map unreadable");
    reset_world(w);
    put(w.g(bc::kPedStoreColumnsRva), 0, std::uint64_t{0});
    EXPECT_SEAT(Seat::none, Why::bad_ecs, "ped columns null");
    reset_world(w);
    put(w.ped_cols, bc::kPedColVehicle * 0x10 + 8, std::uint64_t{0x100});
    EXPECT_SEAT(Seat::none, Why::bad_ecs, "column 0x47 element too small");
    reset_world(w);
    put(w.ped_cols, bc::kPedColVehicle * 0x10, uncommitted);
    EXPECT_SEAT(Seat::none, Why::bad_ecs, "column 0x47 base unreadable");

    // Seat component and pool: unreadable or implausible -> driver unknown -> seat none (never a guessed passenger).
    reset_world(w);
    put(w.arch_rec(2), bc::kArchColumns, uncommitted);
    EXPECT_SEAT(Seat::none, Why::driver_unknown, "seat columns unreadable");
    CHECK(v::player_vehicle() == addr(w.veh) && v::in_play(), "vehicle still known when the driver is unknown");
    reset_world(w);
    put(w.arch_rec(2), bc::kArchStride, std::int32_t{-1});
    EXPECT_SEAT(Seat::none, Why::driver_unknown, "negative archetype stride");
    reset_world(w);
    put(w.arch_cols, kSeatSel * 0x10 + 8, std::uint64_t{0x80});
    EXPECT_SEAT(Seat::none, Why::driver_unknown, "seat element too small");
    reset_world(w);
    put(w.g(bc::kPedPoolRva), 0, std::uint64_t{0});
    EXPECT_SEAT(Seat::none, Why::driver_unknown, "ped pool null");
    reset_world(w);
    put(w.pool, bc::kPoolItemSize, std::int32_t{0x10});
    EXPECT_SEAT(Seat::none, Why::driver_unknown, "ped pool item size implausible");
    reset_world(w);
    put(w.pool, bc::kPoolFlags, uncommitted);
    EXPECT_SEAT(Seat::none, Why::driver_unknown, "ped pool flags unreadable");
    reset_world(w);
    put(w.veh, bc::kEntityEcsId, static_cast<std::uint32_t>((2u << 17) | 0x1ffff));
    EXPECT_SEAT(Seat::none, Why::driver_unknown, "vehicle row 0x1ffff");
}

static void test_cinematic(World& w) {
    reset_world(w);
    CHECK(!v::cinematic_camera_active() && !state().cinematic, "gameplay camera");
    put(w.g(bc::kCamDominantDirectorRva), 0, addr(w.dir_cin));
    CHECK(v::cinematic_camera_active() && state().cinematic, "cinematic dominant");
    put(w.g(bc::kCamDominantDirectorRva), 0, addr(w.dir_game));
    put(w.dir_cin, bc::kCamDirRenderState, std::int32_t{1});
    CHECK(v::cinematic_camera_active(), "cinematic blending in");
    put(w.dir_cin, bc::kCamDirPaused, static_cast<std::uint8_t>(1));
    CHECK(!v::cinematic_camera_active(), "cinematic paused");
    reset_world(w);
    put(w.g(bc::kCamDominantDirectorRva), 0, addr(w.dir_other));
    CHECK(v::cinematic_camera_active(), "other director dominant");
    put(w.g(bc::kGamePausedRva), 0, static_cast<std::uint8_t>(1));
    CHECK(!v::cinematic_camera_active() && !state().cinematic, "not in play -> false");
    reset_world(w);
    put(w.g(bc::kCamCinematicDirectorRva), 0, addr(w.img) + 0x10000);   // unreadable
    CHECK(!v::cinematic_camera_active(), "cinematic director unreadable, gameplay dominant");
    put(w.g(bc::kCamDominantDirectorRva), 0, std::uint64_t{0});
    put(w.g(bc::kCamGameplayDirectorRva), 0, std::uint64_t{0x13});
    CHECK(!v::cinematic_camera_active(), "garbage director pointers");
}

// Readers on several threads while the "game" rewrites the world; answers must stay in the allowed set and nothing
// may fault. A smoke test for the threading notes, not a proof.
static void test_threads(World& w) {
    reset_world(w);
    std::atomic<bool> stop{false};
    std::atomic<std::uint32_t> bad{0}, reads{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t)
        readers.emplace_back([&] {
            while (!stop.load()) {
                v::State s;
                v::read_state(s);
                const bool ok_seat = s.seat == Seat::none || s.seat == Seat::driver || s.seat == Seat::passenger ||
                                     s.seat == Seat::aircraft_pilot;
                if (!ok_seat || (s.vehicle && s.vehicle != addr(w.veh))) bad.fetch_add(1);
                (void)v::cinematic_camera_active();
                reads.fetch_add(1);
            }
        });
    const ULONGLONG until = GetTickCount64() + 300;
    std::uint32_t i = 0;
    while (GetTickCount64() < until) {
        ++i;
        put(w.col47_comp(), bc::kColVehFlags, static_cast<std::uint8_t>(i & 1 ? 0x21 : 0x01));
        put(w.model, bc::kModelVehicleType, i % 7);
        put(w.seat_comp() + bc::kSeatBlock, bc::kSeatRefs, i & 2 ? (kGen | kPlayerPoolRow) : (kGen | kOtherPoolRow));
        put(w.g(bc::kGamePausedRva), 0, static_cast<std::uint8_t>((i >> 3) & 1));
        put(w.g(bc::kCamDominantDirectorRva), 0, addr(i & 4 ? w.dir_cin : w.dir_game));
    }
    stop.store(true);
    for (auto& t : readers) t.join();
    CHECK(bad.load() == 0 && reads.load() > 100, "threads: %u bad answers in %u reads", bad.load(), reads.load());
}

int main() {
    World w;
    if (!build_world(w)) {
        std::printf("FAIL: could not build the fake image (VirtualAlloc %lu)\n", GetLastError());
        return 1;
    }
    test_pure();
    test_binding(w);
    reset_world(w);
    test_seats(w);
    test_play_gates(w);
    test_bad_pointers(w);
    test_cinematic(w);
    test_threads(w);
    v::unbind();
    CHECK(v::seat() == Seat::none && !v::in_play(), "unbind");
    std::printf("vehicle_state_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
