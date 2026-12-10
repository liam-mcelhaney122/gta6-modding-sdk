// Offline test of the read-only inventory module (inventory.cpp, API 0.9).
//   1. pure parts: the game's total, the special class, fail-reason names
//   2. the self-check on a fake 1.0.2.1 image arena (pins and vtable slots written where the exe has them): passes;
//      one changed byte per group, a wrong vtable slot, a missing native and enable=0 each keep the table off
//   3. the C table on fake game functions and a fake native invoker: thread rule, arguments, the id lookup's
//      fallback refused, balances, owned cars, record_of, can_store
//   4. the record reader on fake item / component memory
//   5. with G6_DUMP (folder holding game_scarlett_master.exe): the exe's sections mapped into an arena, the three
//      vtable slots relocated as the loader would: every pin must match ("dump: skipped" without it)
// Nothing here runs game code.
#include "inventory.hpp"
#include "inventory_consts.hpp"
#include "manifest_1_0_2_1.inc"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace inv = g6rt::inventory;
namespace bi = g6rt::build::inv;
namespace m = g6rt::manifest;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

// ---------------------------------------------------------------- fake environment
static bool g_on_thread = true;
static bool g_native_ok = true;
static int g_invokes = 0;
static std::uint64_t g_last_hash = 0;
static g6_native_call g_last_call;
static std::uint32_t g_ped_inventory_answer = 0xC0000002u;
static std::uint32_t g_decor_answer = 0;
static std::uint8_t g_store_reason = 0;
static bool g_store_answer = false;

static bool fake_on_thread() { return g_on_thread; }
static bool fake_native_ready(std::uint64_t) { return g_native_ok; }
static g6_status fake_invoke(std::uint64_t hash, g6_native_call* c) {
    ++g_invokes;
    g_last_hash = hash;
    g_last_call = *c;
    if (hash == bi::kNativeInvIdFromPed) c->ret[0] = g_ped_inventory_answer;
    else if (hash == bi::kNativeDecorGetInt) c->ret[0] = g_decor_answer;
    else if (hash == bi::kNativeCanStore) {
        *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(c->args[4])) = g_store_reason;
        c->ret[0] = g_store_answer ? 1 : 0;
    } else return G6_E_UNKNOWN_NATIVE;
    return G6_OK;
}

static inv::Config config(bool enable = true) {
    inv::Config c;
    c.enable = enable;
    c.on_script_thread = fake_on_thread;
    c.invoke = fake_invoke;
    c.native_ready = fake_native_ready;
    return c;
}

// fake inventories: objects are small structs; the fake GameFns read them directly
struct FakeInv { std::uint32_t id; std::int64_t cash, stash, a545, c3cc, d060; };
static FakeInv g_local{ 0xC0000001u, 1500, 250, 10000, 5, 7 };
static FakeInv g_other{ 0xC0000003u, 42, 0, 0, 0, 0 };
static FakeInv g_special{ 0xD0000001u, 99, 1000, 1000, 1000, 1000 };
static bool g_have_local = true;

static bool f_local(void*& out) { out = g_have_local ? &g_local : nullptr; return true; }
static bool f_by_id(std::uint32_t id, void*& out) {
    // as 0x1b16390: unknown ids fall back to the local player's inventory
    out = id == g_other.id ? static_cast<void*>(&g_other) : id == g_special.id ? static_cast<void*>(&g_special) : &g_local;
    return true;
}
static bool f_id(void* p, std::uint32_t& id) { id = static_cast<FakeInv*>(p)->id; return true; }
static bool f_count(void* p, std::uint32_t slot, std::int64_t& out) {
    const FakeInv* f = static_cast<FakeInv*>(p);
    out = slot == bi::kSlotCash ? f->cash : slot == bi::kSlotStash ? f->stash : slot == bi::kSlot545aa73a ? f->a545
        : slot == bi::kSlot3cc9bcdc ? f->c3cc : slot == bi::kSlot060676cb ? f->d060 : 0;
    return true;
}
static bool f_special(void* p, bool& out) { out = inv::pure::id_is_special(static_cast<FakeInv*>(p)->id); return true; }
static bool f_total(void* p, std::int64_t& out) {
    const FakeInv* f = static_cast<FakeInv*>(p);
    out = inv::pure::total(inv::pure::id_is_special(f->id), f->cash, f->stash, f->a545, f->c3cc, f->d060);
    return true;
}
static bool f_count_fault(void*, std::uint32_t, std::int64_t&) { return false; }

struct FakeCar { std::uint32_t vehicle_id, estate, item_id; };
static std::vector<FakeCar> g_cars;
static bool f_iterate(void* ctx, bool (*each)(void*, void*, void*)) {
    for (auto& c : g_cars)
        if (!each(ctx, &c, &c)) break;
    return true;
}
static bool f_read(void* item, void*, g6_owned_vehicle& out) {
    const FakeCar* c = static_cast<FakeCar*>(item);
    out = g6_owned_vehicle{};
    out.guid_lo = 0x1000 + c->vehicle_id;
    out.item_id = c->item_id;
    out.vehicle_id = c->vehicle_id;
    out.estate_id = c->estate;
    out.flags = G6_OWNED_ITEM_ID | G6_OWNED_COMPONENT;
    return true;
}

static void use_fakes() {
    inv::GameFns f;
    f.local_inventory = f_local;
    f.inventory_by_id = f_by_id;
    f.inventory_id = f_id;
    f.count = f_count;
    f.total = f_total;
    f.special = f_special;
    f.iterate_owned = f_iterate;
    f.read_record = f_read;
    inv::testing::set_game_fns(f);
}

// ---------------------------------------------------------------- fake image arena
struct Arena {
    std::uint8_t* base = nullptr;
    bool commit(std::uint32_t rva, std::size_t n) {
        const std::uintptr_t lo = (reinterpret_cast<std::uintptr_t>(base) + rva) & ~std::uintptr_t(0xfff);
        const std::uintptr_t hi = reinterpret_cast<std::uintptr_t>(base) + rva + n;
        return VirtualAlloc(reinterpret_cast<void*>(lo), hi - lo, MEM_COMMIT, PAGE_READWRITE) != nullptr;
    }
};

static bool build_fake(Arena& a) {
    a.base = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, m::kSizeOfImage, MEM_RESERVE, PAGE_NOACCESS));
    if (!a.base) return false;
    for (const bi::Pin& p : bi::kPins) {
        if (!a.commit(p.rva, p.len)) return false;
        std::memcpy(a.base + p.rva, p.bytes, p.len);
    }
    for (const bi::VtPin& v : bi::kVtPins) {
        const std::uint32_t at = v.vtable + v.slot * 8;
        if (!a.commit(at, 8)) return false;
        const std::uint64_t target = reinterpret_cast<std::uintptr_t>(a.base) + v.target;
        std::memcpy(a.base + at, &target, 8);
    }
    return a.commit(bi::kRvaInventoryManager, 8) && a.commit(bi::kRvaLocalPlayerPed, 8);
}

static std::string reason() {
    g6_inventory_status st{};
    st.size = sizeof st;
    inv::table()->status(&st);
    return st.reason;
}

// ---------------------------------------------------------------- 1. pure
static void test_pure() {
    using namespace inv::pure;
    CHECK(total(false, 1, 2, 3, 4, 5) == 15);
    CHECK(total(true, 1, 2, 3, 4, 5) == 1);
    CHECK(total(false, INT64_MAX, 1, 0, 0, 0) == INT64_MIN);   // the game's 64-bit add wraps
    CHECK(total(false, -100, 50, 0, 0, 0) == -50);
    CHECK(id_is_special(0xD0000001u) && !id_is_special(0xC0000001u) && !id_is_special(0xB0000001u));
    CHECK(std::strcmp(store_reason_name(G6_STORE_TOO_BIG), "TooBig") == 0);
    CHECK(std::strcmp(store_reason_name(G6_STORE_SAFEHOUSE_VEHICLE), "SafehouseVehicle") == 0);
    CHECK(store_reason_name(G6_STORE_UNNAMED_6) == nullptr && store_reason_name(G6_STORE_UNNAMED_12) == nullptr);
    CHECK(user_ptr(0x10000, 8) && !user_ptr(0, 8) && !user_ptr(0x10004, 8) && !user_ptr(0xFFFF800000000000ull, 8));
}

// ---------------------------------------------------------------- 2. self-check
static void test_unbound_table() {
    const g6_inventory_api* t = inv::table();
    CHECK(t->size == sizeof(g6_inventory_api) && t->abi_major == G6_INVENTORY_ABI_MAJOR);
    g6_inventory_status st{};
    st.size = sizeof st - 1;
    CHECK(t->status(&st) == G6_E_INVALID_ARG);
    st.size = sizeof st;
    CHECK(t->status(&st) == G6_OK && st.available == 0);
    std::uint32_t id = 1;
    CHECK(t->local_player(&id) == G6_E_NOT_ON_SCRIPT_THREAD);   // nothing bound: no thread test either
}

static void test_selfcheck(Arena& a) {
    const std::size_t size = m::kSizeOfImage;
    CHECK(!inv::bind(a.base, size, "1.0.2.0", config()));
    CHECK(reason().find("not build") != std::string::npos);
    CHECK(!inv::bind(a.base, size - 0x1000, "1.0.2.1", config()));

    CHECK(inv::bind(a.base, size, "1.0.2.1", config()));
    CHECK(inv::available());
    CHECK(reason().rfind("available", 0) == 0);

    // one byte in each group
    const struct { std::uint32_t rva; const char* word; } flips[] = {
        { bi::kRvaGetItemCountInSlot + 0x30, "GetItemCountInSlot" },
        { bi::kRvaOwnedIterator + 0x50, "owned iterator" },
        { 0x445cd60 + 0x10, "FA8911FD693DB08B" },
    };
    for (const auto& f : flips) {
        a.base[f.rva] ^= 0xff;
        CHECK(!inv::bind(a.base, size, "1.0.2.1", config()));
        CHECK(!inv::available());
        CHECK(reason().find(f.word) != std::string::npos);
        a.base[f.rva] ^= 0xff;
    }
    g6_inventory_status st{};
    st.size = sizeof st;
    a.base[bi::kRvaTotal + 3] ^= 0x01;
    inv::bind(a.base, size, "1.0.2.1", config());
    inv::table()->status(&st);
    CHECK(st.money_ok == 0 && st.garage_ok == 1 && st.natives_ok == 1);
    a.base[bi::kRvaTotal + 3] ^= 0x01;

    // a vtable slot that does not hold base + RVA
    std::uint64_t* slot = reinterpret_cast<std::uint64_t*>(a.base + bi::kRvaVehicleCompVtable + bi::kCompVtSlotGetType * 8);
    const std::uint64_t keep = *slot;
    *slot = 0x1419ac420ull;   // the file's unrelocated value
    CHECK(!inv::bind(a.base, size, "1.0.2.1", config()));
    CHECK(reason().find("vehicle component GetType") != std::string::npos);
    *slot = keep;

    g_native_ok = false;
    CHECK(!inv::bind(a.base, size, "1.0.2.1", config()));
    CHECK(reason().find("native") != std::string::npos);
    g_native_ok = true;

    CHECK(!inv::bind(a.base, size, "1.0.2.1", config(false)));
    CHECK(reason().find("enable=0") != std::string::npos);
    std::uint32_t id = 0;
    CHECK(inv::table()->local_player(&id) == G6_E_NOT_IMPLEMENTED);

    CHECK(inv::bind(a.base, size, "1.0.2.1", config()));
}

// ---------------------------------------------------------------- 3. the table on fakes
static void test_table() {
    use_fakes();
    const g6_inventory_api* t = inv::table();
    std::uint32_t id = 0;

    g_on_thread = false;
    CHECK(t->local_player(&id) == G6_E_NOT_ON_SCRIPT_THREAD);
    std::int64_t v = -1;
    CHECK(t->money_get(0, G6_SLOT_CASH, &v) == G6_E_NOT_ON_SCRIPT_THREAD);
    g_on_thread = true;

    CHECK(t->local_player(nullptr) == G6_E_INVALID_ARG);
    CHECK(t->local_player(&id) == G6_OK && id == g_local.id);
    g_have_local = false;
    CHECK(t->local_player(&id) == G6_E_NOT_FOUND && id == 0);
    CHECK(t->money_get(G6_INV_LOCAL_PLAYER, G6_SLOT_CASH, &v) == G6_E_NOT_FOUND);
    g_have_local = true;

    // from_id: the lookup's fallback (another inventory) is refused
    CHECK(t->from_id(g_other.id) == G6_OK);
    CHECK(t->from_id(0xC0000007u) == G6_E_NOT_FOUND);
    CHECK(t->from_id(G6_INV_LOCAL_PLAYER) == G6_OK);
    CHECK(t->money_get(0xC0000007u, G6_SLOT_CASH, &v) == G6_E_NOT_FOUND && v == 0);

    CHECK(t->money_get(G6_INV_LOCAL_PLAYER, G6_SLOT_CASH, &v) == G6_OK && v == 1500);
    CHECK(t->money_get(g_other.id, G6_SLOT_CASH, &v) == G6_OK && v == 42);
    CHECK(t->money_get(g_local.id, G6_SLOT_UNNAMED_54A4FBDB, &v) == G6_OK && v == 0);
    CHECK(t->money_get(g_local.id, G6_SLOT_CASH, nullptr) == G6_E_INVALID_ARG);

    g6_money mo{};
    mo.size = sizeof mo - 8;
    CHECK(t->money_read(0, &mo) == G6_E_INVALID_ARG);
    mo.size = sizeof mo;
    CHECK(t->money_read(0, &mo) == G6_OK);
    CHECK(mo.inventory_id == g_local.id && mo.special == 0 && mo.cash == 1500 && mo.stash == 250 &&
          mo.unnamed_545aa73a == 10000 && mo.unnamed_3cc9bcdc == 5 && mo.unnamed_060676cb == 7 && mo.total == 11762);
    CHECK(t->money_read(g_special.id, &mo) == G6_OK && mo.special == 1 && mo.total == 99 && mo.size == sizeof mo);

    // a game call that faults (the real wrapper also disables the table; the fake only reports it)
    inv::GameFns f = inv::testing::game_fns();
    f.count = f_count_fault;
    inv::testing::set_game_fns(f);
    CHECK(t->money_get(0, G6_SLOT_CASH, &v) == G6_E_INTERNAL);
    use_fakes();

    // from_ped: the native's -1 is "no inventory"
    g6_entity ped{ 0x100, 0x7 };
    g_ped_inventory_answer = 0xC0000002u;
    CHECK(t->from_ped(&ped, &id) == G6_OK && id == 0xC0000002u);
    CHECK(g_last_hash == bi::kNativeInvIdFromPed && g_last_call.argc == 2 && g_last_call.args[0] == 0x100 && g_last_call.args[1] == 0x7);
    g_ped_inventory_answer = 0xffffffffu;
    CHECK(t->from_ped(&ped, &id) == G6_E_NOT_FOUND && id == 0);
    g6_entity none{ 0, 0 };
    const int before = g_invokes;
    CHECK(t->from_ped(&none, &id) == G6_E_NOT_FOUND && g_invokes == before);
    CHECK(t->from_ped(nullptr, &id) == G6_E_INVALID_ARG);

    // owned cars
    g_cars = { { 11, 0, 0xAAAA0001u }, { 22, 0x1234, 0xAAAA0002u }, { 33, 0, 0xAAAA0003u } };
    std::uint32_t found = 99;
    CHECK(t->owned_vehicles(nullptr, 0, &found) == G6_OK && found == 3);
    g6_owned_vehicle cars[2]{};
    CHECK(t->owned_vehicles(cars, 2, &found) == G6_OK && found == 3 && cars[0].vehicle_id == 11 && cars[1].estate_id == 0x1234);
    CHECK(t->owned_vehicles(nullptr, 2, &found) == G6_E_INVALID_ARG);
    g_cars.assign(bi::kMaxOwned + 1, FakeCar{ 1, 0, 0 });
    CHECK(t->owned_vehicles(nullptr, 0, &found) == G6_E_BAD_DATA);
    g_cars = { { 11, 0, 0xAAAA0001u }, { 22, 0x1234, 0xAAAA0002u } };

    // record_of: DECOR_GET_INT 0x45eebd7d, then the owned list
    g6_entity car{ 0x200, 0x9 };
    g6_owned_vehicle rec{};
    g_decor_answer = 22;
    CHECK(t->record_of(&car, &rec) == G6_OK && rec.vehicle_id == 22 && rec.item_id == 0xAAAA0002u);
    CHECK(g_last_hash == bi::kNativeDecorGetInt && g_last_call.argc == 3 && g_last_call.args[2] == 0x45eebd7du);
    std::uint32_t vid = 0;
    CHECK(t->vehicle_id_of(&car, &vid) == G6_OK && vid == 22);
    g_decor_answer = 0;
    CHECK(t->record_of(&car, &rec) == G6_E_NOT_FOUND);
    g_decor_answer = 77;
    CHECK(t->record_of(&car, &rec) == G6_E_NOT_FOUND);

    // can_store: slot layout and the reason byte
    std::int32_t can = -1, why = -1;
    g_store_answer = false;
    g_store_reason = G6_STORE_STORAGE_FULL;
    CHECK(t->can_store(&car, 0x55, 0, &can, &why) == G6_OK && can == 0 && why == G6_STORE_STORAGE_FULL);
    CHECK(g_last_hash == bi::kNativeCanStore && g_last_call.argc == 5 && g_last_call.args[0] == 0x55 &&
          g_last_call.args[1] == 0x200 && g_last_call.args[2] == 0x9 && g_last_call.args[3] == 0);
    g_store_answer = true;
    g_store_reason = 0;
    CHECK(t->can_store(&car, 0, 1, &can, &why) == G6_OK && can == 1 && why == 0);
    CHECK(t->can_store(&car, 0, 2, &can, &why) == G6_E_INVALID_ARG);
    CHECK(t->can_store(&none, 0, 0, &can, &why) == G6_E_INVALID_ARG);

    g6_inventory_status st{};
    st.size = sizeof st;
    CHECK(t->status(&st) == G6_OK && st.available == 1 && st.calls > 10 && st.faults == 0);
}

// ---------------------------------------------------------------- 4. record reader
static void test_record_reader(const Arena& a) {
    alignas(16) std::uint8_t item[0x60] = {}, comp[bi::kCompSize] = {}, def[0x40] = {};
    const std::uint64_t ivt = reinterpret_cast<std::uintptr_t>(a.base) + bi::kRvaVehicleItemVtable;
    const std::uint64_t cvt = reinterpret_cast<std::uintptr_t>(a.base) + bi::kRvaVehicleCompVtable;
    const std::uint64_t defp = reinterpret_cast<std::uintptr_t>(def);
    const std::uint64_t glo = 0x1111, ghi = 0x2222;
    const std::uint32_t item_id = 0xBEEF0001u, slot = 0x6b5ed08cu, vid = 4242, estate = 0x77, car_slot = 0x99;
    std::memcpy(item, &ivt, 8);
    std::memcpy(item + bi::kItemGuidLo, &glo, 8);
    std::memcpy(item + bi::kItemGuidHi, &ghi, 8);
    std::memcpy(item + bi::kItemDef, &defp, 8);
    std::memcpy(item + bi::kItemSlot, &slot, 4);
    std::memcpy(def + bi::kItemDefId, &item_id, 4);
    std::memcpy(comp, &cvt, 8);
    std::memcpy(comp + bi::kCompVehicleId, &vid, 4);
    std::memcpy(comp + bi::kCompEstateId, &estate, 4);
    std::memcpy(comp + bi::kCompCarSlot, &car_slot, 4);
    g6_owned_vehicle r{};
    CHECK(inv::testing::read_record_at(a.base, item, comp, r));
    CHECK(r.guid_lo == glo && r.guid_hi == ghi && r.item_id == item_id && r.slot == slot && r.vehicle_id == vid &&
          r.estate_id == estate && r.car_slot == car_slot && r.flags == (G6_OWNED_ITEM_ID | G6_OWNED_COMPONENT));
    const std::uint64_t zero = 0;
    std::memcpy(item + bi::kItemDef, &zero, 8);   // no definition: the game's GetItemId answers 0
    CHECK(inv::testing::read_record_at(a.base, item, comp, r) && r.item_id == 0 && (r.flags & G6_OWNED_ITEM_ID));
    const std::uint64_t other = ivt + 0x100;
    std::memcpy(item, &other, 8);
    std::memcpy(comp, &other, 8);
    CHECK(inv::testing::read_record_at(a.base, item, comp, r) && r.flags == 0 && r.vehicle_id == 0 && r.guid_lo == glo);
    CHECK(!inv::testing::read_record_at(a.base, reinterpret_cast<void*>(8), comp, r));
}

// ---------------------------------------------------------------- 5. the exe file
static bool read_file(const std::string& path, std::vector<std::uint8_t>& out) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER n{};
    bool ok = GetFileSizeEx(h, &n) && n.QuadPart > 0 && n.QuadPart < (1ll << 31);
    if (ok) {
        out.resize(static_cast<std::size_t>(n.QuadPart));
        std::size_t done = 0;
        while (ok && done < out.size()) {
            DWORD got = 0;
            const DWORD want = static_cast<DWORD>(out.size() - done < (1u << 24) ? out.size() - done : (1u << 24));
            ok = ReadFile(h, out.data() + done, want, &got, nullptr) && got > 0;
            done += got;
        }
    }
    CloseHandle(h);
    return ok;
}

static void test_dump() {
    char dir[1024] = {};
    const DWORD dn = GetEnvironmentVariableA("G6_DUMP", dir, sizeof dir);
    if (dn == 0 || dn >= sizeof dir) { std::printf("dump: skipped (set G6_DUMP to the folder of game_scarlett_master.exe)\n"); return; }
    std::vector<std::uint8_t> file;
    if (!read_file(std::string(dir) + "\\game_scarlett_master.exe", file)) { std::printf("FAIL: cannot read the exe in %s\n", dir); ++g_fail; return; }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + dos->e_lfanew);
    CHECK(nt->OptionalHeader.SizeOfImage == m::kSizeOfImage);
    const std::uint64_t pref = nt->OptionalHeader.ImageBase;
    std::uint8_t* img = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, m::kSizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!img) { std::printf("FAIL: VirtualAlloc for the exe arena\n"); ++g_fail; return; }
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const std::uint32_t n = sec[i].SizeOfRawData < sec[i].Misc.VirtualSize ? sec[i].SizeOfRawData : sec[i].Misc.VirtualSize;
        if (sec[i].PointerToRawData + static_cast<std::uint64_t>(n) <= file.size() && sec[i].VirtualAddress + static_cast<std::uint64_t>(n) <= m::kSizeOfImage)
            std::memcpy(img + sec[i].VirtualAddress, file.data() + sec[i].PointerToRawData, n);
    }
    // the loader relocates absolute pointers; only the slots the self-check reads are relocated here
    for (const bi::VtPin& v : bi::kVtPins) {
        std::uint64_t val = 0;
        std::memcpy(&val, img + v.vtable + v.slot * 8, 8);
        CHECK(val == pref + v.target);
        val = val - pref + reinterpret_cast<std::uintptr_t>(img);
        std::memcpy(img + v.vtable + v.slot * 8, &val, 8);
    }
    inv::pure::CheckReport r;
    r.natives_ok = true;
    inv::pure::check_code(img, m::kSizeOfImage, r);
    CHECK(r.money_ok && r.garage_ok && r.natives_ok && r.globals_ok);
    if (r.why[0]) std::printf("dump check: %s\n", r.why);
    std::printf("dump: %zu pins and %zu vtable slots match game_scarlett_master.exe\n", sizeof bi::kPins / sizeof bi::kPins[0],
                sizeof bi::kVtPins / sizeof bi::kVtPins[0]);
    VirtualFree(img, 0, MEM_RELEASE);
}

int main() {
    test_pure();
    test_unbound_table();
    Arena a;
    if (!build_fake(a)) {
        std::printf("FAIL: could not build the fake image (VirtualAlloc %lu)\n", GetLastError());
        return 1;
    }
    test_selfcheck(a);
    test_table();
    test_record_reader(a);
    inv::unbind();
    CHECK(!inv::available());
    test_dump();
    if (g_fail) { std::printf("inventory_test: %d FAILED\n", g_fail); return 1; }
    std::printf("inventory_test: all passed\n");
    return 0;
}
