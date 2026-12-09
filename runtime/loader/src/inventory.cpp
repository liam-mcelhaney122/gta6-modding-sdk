#include "inventory.hpp"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "inventory_consts.hpp"
#include "manifest_1_0_2_1.inc"

namespace g6rt::inventory {
namespace bi = g6rt::build::inv;
namespace m = g6rt::manifest;

namespace {

std::atomic<std::uintptr_t> g_base{0};
std::atomic<bool> g_available{false};
std::atomic<std::uint64_t> g_calls{0}, g_faults{0};
Config g_cfg;
GameFns g_fns;
pure::CheckReport g_report;
bool g_natives_ok = false;
SRWLOCK g_reason_lock = SRWLOCK_INIT;
char g_reason[200] = "not bound";
std::uintptr_t g_text_lo = 0, g_text_hi = 0;

void set_reason(const char* fmt, ...) noexcept {
    char buf[sizeof g_reason];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    AcquireSRWLockExclusive(&g_reason_lock);
    std::memcpy(g_reason, buf, sizeof buf);
    ReleaseSRWLockExclusive(&g_reason_lock);
}

// ---------------------------------------------------------------- guarded reads (as vehicle_state.cpp)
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

// A separate, never-inlined copy: clang-cl only catches a fault inside __try that happens in a call made from it.
__declspec(noinline) void copy_bytes(void* out, std::uintptr_t src, std::size_t n) {
    if (n == 8 && (src & 7) == 0) { const std::uint64_t v = *reinterpret_cast<const volatile std::uint64_t*>(src); std::memcpy(out, &v, 8); return; }
    if (n == 4 && (src & 3) == 0) { const std::uint32_t v = *reinterpret_cast<const volatile std::uint32_t*>(src); std::memcpy(out, &v, 4); return; }
    const volatile std::uint8_t* s = reinterpret_cast<const volatile std::uint8_t*>(src);
    std::uint8_t* d = static_cast<std::uint8_t*>(out);
    for (std::size_t i = 0; i < n; ++i) d[i] = s[i];
}

bool copy_guarded(std::uintptr_t addr, void* out, std::size_t n, std::uintptr_t* guard_hit) noexcept {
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

bool read_bytes(std::uintptr_t addr, void* out, std::size_t n) noexcept {
    std::uintptr_t guard_hit = 0;
    const bool ok = copy_guarded(addr, out, n, &guard_hit);
    if (guard_hit) rearm_guard(guard_hit);
    return ok;
}

template <class T>
bool rd(std::uintptr_t addr, T& v) noexcept {
    return pure::user_ptr(addr, 1) && read_bytes(addr, &v, sizeof v);
}

const m::SectionPin* section(const char* name) noexcept {
    for (const auto& s : m::kSections)
        if (std::strcmp(s.name, name) == 0) return &s;
    return nullptr;
}

bool rva_in(const char* sec, std::uint64_t rva, std::uint64_t len) noexcept {
    const m::SectionPin* s = section(sec);
    return s && rva >= s->rva && len <= s->vsize && rva - s->rva <= s->vsize - len;
}

// ---------------------------------------------------------------- game calls
// Every call goes through one of these noinline thunks from inside a __try. Game code may throw anything (access
// violation, a C++ exception, a fail-fast is not catchable anyway): the filter catches all of it, the fault turns
// the table off for the session.
using CountFn = std::int64_t (*)(void*, std::uint32_t, std::uint32_t);
using TotalFn = std::int64_t (*)(void*);
using SpecialFn = bool (*)(void*);
using OfEcsFn = void* (*)(std::uint32_t);
using ByIdFn = void* (*)(void*, std::int32_t);
using GetIdFn = std::uint32_t (*)(void*);
struct IterCb {
    void* ctx;
    bool (*fn)(void*, void*, void*);
};
using IterFn = void (*)(IterCb*);

__declspec(noinline) std::int64_t thunk_count(std::uintptr_t fn, void* inv, std::uint32_t slot) {
    return reinterpret_cast<CountFn>(fn)(inv, bi::kItemCurrencyCash, slot);
}
__declspec(noinline) std::int64_t thunk_total(std::uintptr_t fn, void* inv) { return reinterpret_cast<TotalFn>(fn)(inv); }
__declspec(noinline) bool thunk_special(std::uintptr_t fn, void* inv) { return reinterpret_cast<SpecialFn>(fn)(inv); }
__declspec(noinline) void* thunk_of_ecs(std::uintptr_t fn, std::uint32_t id) { return reinterpret_cast<OfEcsFn>(fn)(id); }
__declspec(noinline) void* thunk_by_id(std::uintptr_t fn, void* mgr, std::uint32_t id) {
    return reinterpret_cast<ByIdFn>(fn)(mgr, static_cast<std::int32_t>(id));
}
__declspec(noinline) std::uint32_t thunk_get_id(std::uintptr_t fn, void* inv) { return reinterpret_cast<GetIdFn>(fn)(inv); }
__declspec(noinline) void thunk_iterate(std::uintptr_t fn, IterCb* cb) { reinterpret_cast<IterFn>(fn)(cb); }

std::atomic<DWORD> g_fault_code{0};
int call_filter(DWORD code) noexcept {
    g_fault_code.store(code, std::memory_order_relaxed);
    return EXCEPTION_EXECUTE_HANDLER;
}

void faulted(const char* where) noexcept {
    g_faults.fetch_add(1, std::memory_order_relaxed);
    g_available.store(false, std::memory_order_release);
    set_reason("disabled: the game faulted in %s (exception 0x%08lX); restart the game to use the table again", where,
               static_cast<unsigned long>(g_fault_code.load(std::memory_order_relaxed)));
}

std::uintptr_t fn_at(std::uint32_t rva) noexcept { return g_base.load(std::memory_order_acquire) + rva; }

bool real_count(void* inv, std::uint32_t slot, std::int64_t& out) {
    __try { out = thunk_count(fn_at(bi::kRvaGetItemCountInSlot), inv, slot); return true; }
    __except (call_filter(GetExceptionCode())) { faulted("GetItemCountInSlot (+0xb1ef00)"); return false; }
}
bool real_total(void* inv, std::int64_t& out) {
    __try { out = thunk_total(fn_at(bi::kRvaTotal), inv); return true; }
    __except (call_filter(GetExceptionCode())) { faulted("the balance total (+0xb7caa0)"); return false; }
}
bool real_special(void* inv, bool& out) {
    __try { out = thunk_special(fn_at(bi::kRvaIsSpecial), inv); return true; }
    __except (call_filter(GetExceptionCode())) { faulted("the special-inventory test (+0xb7cb20)"); return false; }
}
bool call_of_ecs(std::uint32_t id, void*& out) {
    __try { out = thunk_of_ecs(fn_at(bi::kRvaInventoryOfEcsId), id); return true; }
    __except (call_filter(GetExceptionCode())) { faulted("the ped inventory lookup (+0x50ab0d0)"); return false; }
}
bool call_by_id(void* mgr, std::uint32_t id, void*& out) {
    __try { out = thunk_by_id(fn_at(bi::kRvaInventoryById), mgr, id); return true; }
    __except (call_filter(GetExceptionCode())) { faulted("the inventory id lookup (+0x1b16390)"); return false; }
}
bool call_get_id(std::uintptr_t fn, void* inv, std::uint32_t& out) {
    __try { out = thunk_get_id(fn, inv); return true; }
    __except (call_filter(GetExceptionCode())) { faulted("an inventory's GetId (vtable slot 1)"); return false; }
}
bool call_iterate(IterCb* cb) {
    __try { thunk_iterate(fn_at(bi::kRvaOwnedIterator), cb); return true; }
    __except (call_filter(GetExceptionCode())) { faulted("the owned-vehicle iterator (+0x2b22a80)"); return false; }
}

bool real_local_inventory(void*& inv) {
    inv = nullptr;
    const std::uintptr_t base = g_base.load(std::memory_order_acquire);
    std::uint64_t ped = 0;
    std::uint32_t ecs = 0;
    if (!rd(base + bi::kRvaLocalPlayerPed, ped)) return true;   // unreadable global: "none"
    if (ped == 0 || !pure::user_ptr(ped, 8) || !rd(static_cast<std::uintptr_t>(ped) + bi::kEntityEcsId, ecs)) return true;
    return call_of_ecs(ecs, inv);
}

bool real_inventory_by_id(std::uint32_t id, void*& inv) {
    inv = nullptr;
    const std::uintptr_t base = g_base.load(std::memory_order_acquire);
    std::uint64_t mgr = 0;
    if (!rd(base + bi::kRvaInventoryManager, mgr) || !pure::user_ptr(mgr, 8)) return true;
    return call_by_id(reinterpret_cast<void*>(static_cast<std::uintptr_t>(mgr)), id, inv);
}

// vt[1]() after checking that the vtable lies in the image and slot 1 points into .text. `ok` = false only for a
// fault; an implausible object answers id 0 (never a real id).
bool real_inventory_id(void* inv, std::uint32_t& id) {
    id = 0;
    const std::uintptr_t base = g_base.load(std::memory_order_acquire);
    const std::uintptr_t p = reinterpret_cast<std::uintptr_t>(inv);
    std::uint64_t vt = 0, fn = 0;
    if (!pure::user_ptr(p, 8) || !rd(p, vt) || !pure::user_ptr(vt, 8)) return true;
    const m::SectionPin* rdata = section(".rdata");
    if (!rdata || vt < base + rdata->rva || vt + 16 > base + rdata->rva + rdata->vsize) return true;
    if (!rd(static_cast<std::uintptr_t>(vt) + bi::kInvVtGetId, fn) || fn < g_text_lo || fn >= g_text_hi) return true;
    return call_get_id(static_cast<std::uintptr_t>(fn), inv, id);
}

struct IterState {
    void* ctx;
    bool (*each)(void*, void*, void*);
};
bool iter_trampoline(void* ctx, void* item, void* comp) {
    const IterState* s = static_cast<const IterState*>(ctx);
    return s->each(s->ctx, item, comp);
}
bool real_iterate_owned(void* ctx, bool (*each)(void*, void*, void*)) {
    IterState st{ ctx, each };
    IterCb cb{ &st, iter_trampoline };   // ctx != 0: the iterator calls fn(ctx, item, comp)
    return call_iterate(&cb);
}

bool record_from(std::uintptr_t base, const void* item_p, const void* comp_p, g6_owned_vehicle& out) noexcept {
    out = g6_owned_vehicle{};
    const std::uintptr_t item = reinterpret_cast<std::uintptr_t>(item_p), comp = reinterpret_cast<std::uintptr_t>(comp_p);
    if (!pure::user_ptr(item, 8)) return false;
    std::uint64_t vt = 0, def = 0;
    if (!rd(item + bi::kItemGuidLo, out.guid_lo) || !rd(item + bi::kItemGuidHi, out.guid_hi) || !rd(item + bi::kItemSlot, out.slot))
        return false;
    if (rd(item, vt) && vt == base + bi::kRvaVehicleItemVtable && rd(item + bi::kItemDef, def)) {
        // GetItemId (0x2ebb570): def ? [def+0x28] : 0
        std::uint32_t id = 0;
        if (def == 0 || (pure::user_ptr(def, 8) && rd(static_cast<std::uintptr_t>(def) + bi::kItemDefId, id))) {
            out.item_id = id;
            out.flags |= G6_OWNED_ITEM_ID;
        }
    }
    std::uint64_t cvt = 0;
    if (pure::user_ptr(comp, 8) && rd(comp, cvt) && cvt == base + bi::kRvaVehicleCompVtable) {
        g6_owned_vehicle t = out;
        if (rd(comp + bi::kCompVehicleId, t.vehicle_id) && rd(comp + bi::kCompEstateId, t.estate_id) &&
            rd(comp + bi::kCompCarSlot, t.car_slot)) {
            t.flags |= G6_OWNED_COMPONENT;
            out = t;
        }
    }
    return true;
}
bool real_read_record(void* item, void* comp, g6_owned_vehicle& out) {
    return record_from(g_base.load(std::memory_order_acquire), item, comp, out);
}

// ---------------------------------------------------------------- table
g6_status gate() noexcept {
    if (!g_cfg.on_script_thread || !g_cfg.on_script_thread()) return G6_E_NOT_ON_SCRIPT_THREAD;
    if (!g_available.load(std::memory_order_acquire)) return G6_E_NOT_IMPLEMENTED;
    g_calls.fetch_add(1, std::memory_order_relaxed);
    return G6_OK;
}

// Resolve an inventory id (G6_INV_LOCAL_PLAYER included) to the game's object. NOT_FOUND also covers the lookup's
// fallback answering another inventory.
g6_status resolve(std::uint32_t id, void*& inv, std::uint32_t& real_id) noexcept {
    inv = nullptr;
    real_id = 0;
    if (id == G6_INV_LOCAL_PLAYER) {
        if (!g_fns.local_inventory(inv)) return G6_E_INTERNAL;
    } else if (!g_fns.inventory_by_id(id, inv)) {
        return G6_E_INTERNAL;
    }
    if (!inv) return G6_E_NOT_FOUND;
    if (!g_fns.inventory_id(inv, real_id)) return G6_E_INTERNAL;
    if (real_id == 0 || (id != G6_INV_LOCAL_PLAYER && real_id != id)) return G6_E_NOT_FOUND;
    return G6_OK;
}

g6_status G6_CALL t_status(g6_inventory_status* out) {
    if (!out || out->size < sizeof(g6_inventory_status)) return G6_E_INVALID_ARG;
    const std::uint32_t size = out->size;
    std::memset(out, 0, sizeof(g6_inventory_status));
    out->size = size;
    out->available = g_available.load(std::memory_order_acquire) ? 1 : 0;
    out->money_ok = g_report.money_ok ? 1 : 0;
    out->garage_ok = g_report.garage_ok ? 1 : 0;
    out->natives_ok = g_natives_ok ? 1 : 0;
    out->calls = g_calls.load(std::memory_order_relaxed);
    out->faults = g_faults.load(std::memory_order_relaxed);
    AcquireSRWLockShared(&g_reason_lock);
    std::memcpy(out->reason, g_reason, sizeof out->reason);
    ReleaseSRWLockShared(&g_reason_lock);
    out->reason[sizeof out->reason - 1] = 0;
    return G6_OK;
}

g6_status G6_CALL t_local_player(std::uint32_t* out_id) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    if (!out_id) return G6_E_INVALID_ARG;
    *out_id = 0;
    void* inv = nullptr;
    std::uint32_t id = 0;
    const g6_status s = resolve(G6_INV_LOCAL_PLAYER, inv, id);
    if (s == G6_OK) *out_id = id;
    return s;
}

g6_status call_native(std::uint64_t hash, g6_native_call& c) noexcept {
    c.size = sizeof c;
    return g_cfg.invoke ? g_cfg.invoke(hash, &c) : G6_E_NOT_IMPLEMENTED;
}

g6_status G6_CALL t_from_ped(const g6_entity* ped, std::uint32_t* out_id) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    if (!ped || !out_id) return G6_E_INVALID_ARG;
    *out_id = 0;
    if (ped->lo == 0) return G6_E_NOT_FOUND;
    g6_native_call c{};
    c.argc = 2;
    c.args[0] = ped->lo;
    c.args[1] = ped->hi;
    if (const g6_status s = call_native(bi::kNativeInvIdFromPed, c); s != G6_OK) return s;
    const std::uint32_t id = static_cast<std::uint32_t>(c.ret[0]);
    if (id == 0xffffffffu || id == 0) return G6_E_NOT_FOUND;
    *out_id = id;
    return G6_OK;
}

g6_status G6_CALL t_from_id(std::uint32_t id) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    void* inv = nullptr;
    std::uint32_t real = 0;
    return resolve(id, inv, real);
}

g6_status G6_CALL t_money_get(std::uint32_t id, std::uint32_t slot, std::int64_t* out) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    if (!out) return G6_E_INVALID_ARG;
    *out = 0;
    void* inv = nullptr;
    std::uint32_t real = 0;
    if (const g6_status s = resolve(id, inv, real); s != G6_OK) return s;
    std::int64_t v = 0;
    if (!g_fns.count(inv, slot, v)) return G6_E_INTERNAL;
    *out = v;
    return G6_OK;
}

g6_status G6_CALL t_money_read(std::uint32_t id, g6_money* out) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    if (!out || out->size < sizeof(g6_money)) return G6_E_INVALID_ARG;
    const std::uint32_t size = out->size;
    std::memset(out, 0, sizeof(g6_money));
    out->size = size;
    void* inv = nullptr;
    std::uint32_t real = 0;
    if (const g6_status s = resolve(id, inv, real); s != G6_OK) return s;
    g6_money r{};
    bool special = false;
    if (!g_fns.special(inv, special) || !g_fns.count(inv, bi::kSlotCash, r.cash) || !g_fns.count(inv, bi::kSlotStash, r.stash) ||
        !g_fns.count(inv, bi::kSlot545aa73a, r.unnamed_545aa73a) || !g_fns.count(inv, bi::kSlot3cc9bcdc, r.unnamed_3cc9bcdc) ||
        !g_fns.count(inv, bi::kSlot060676cb, r.unnamed_060676cb) || !g_fns.total(inv, r.total))
        return G6_E_INTERNAL;
    r.size = size;
    r.inventory_id = real;
    r.special = special ? 1 : 0;
    *out = r;
    return G6_OK;
}

// Owned list into a runtime buffer (script thread only, so one buffer serves every caller).
struct Collect {
    void* items[bi::kMaxOwned];
    void* comps[bi::kMaxOwned];
    std::uint32_t n;
    bool overflow;
};
Collect g_collect;

bool collect_each(void* ctx, void* item, void* comp) {
    Collect* c = static_cast<Collect*>(ctx);
    if (c->n >= bi::kMaxOwned) { c->overflow = true; return false; }
    c->items[c->n] = item;
    c->comps[c->n] = comp;
    ++c->n;
    return true;
}

g6_status collect_owned() noexcept {
    g_collect.n = 0;
    g_collect.overflow = false;
    if (!g_fns.iterate_owned(&g_collect, collect_each)) return G6_E_INTERNAL;
    return g_collect.overflow ? G6_E_BAD_DATA : G6_OK;
}

g6_status G6_CALL t_owned_vehicles(g6_owned_vehicle* out, std::uint32_t cap, std::uint32_t* found) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    if (!found || (cap && !out)) return G6_E_INVALID_ARG;
    *found = 0;
    if (const g6_status s = collect_owned(); s != G6_OK) return s;
    std::uint32_t w = 0;
    for (std::uint32_t i = 0; i < g_collect.n; ++i) {
        g6_owned_vehicle r{};
        if (!g_fns.read_record(g_collect.items[i], g_collect.comps[i], r)) continue;   // unreadable item: skipped
        if (w < cap) out[w] = r;
        ++w;
    }
    *found = w;
    return G6_OK;
}

// DECOR_GET_INT(vehicle, 0x45eebd7d); the game answers 0 when the entity or the decorator is missing.
g6_status vehicle_id(const g6_entity& vehicle, std::uint32_t& out) noexcept {
    out = 0;
    if (vehicle.lo == 0) return G6_E_NOT_FOUND;
    g6_native_call c{};
    c.argc = 3;
    c.args[0] = vehicle.lo;
    c.args[1] = vehicle.hi;
    c.args[2] = bi::kDecorVehicleId;
    if (const g6_status s = call_native(bi::kNativeDecorGetInt, c); s != G6_OK) return s;
    out = static_cast<std::uint32_t>(c.ret[0]);
    return G6_OK;
}

g6_status G6_CALL t_vehicle_id_of(const g6_entity* vehicle, std::uint32_t* out) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    if (!vehicle || !out) return G6_E_INVALID_ARG;
    return vehicle_id(*vehicle, *out);
}

g6_status G6_CALL t_record_of(const g6_entity* vehicle, g6_owned_vehicle* out) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    if (!vehicle || !out) return G6_E_INVALID_ARG;
    *out = g6_owned_vehicle{};
    std::uint32_t vid = 0;
    if (const g6_status s = vehicle_id(*vehicle, vid); s != G6_OK) return s;
    if (vid == 0) return G6_E_NOT_FOUND;
    if (const g6_status s = collect_owned(); s != G6_OK) return s;
    for (std::uint32_t i = 0; i < g_collect.n; ++i) {
        g6_owned_vehicle r{};
        if (g_fns.read_record(g_collect.items[i], g_collect.comps[i], r) && (r.flags & G6_OWNED_COMPONENT) && r.vehicle_id == vid) {
            *out = r;
            return G6_OK;
        }
    }
    return G6_E_NOT_FOUND;
}

g6_status G6_CALL t_can_store(const g6_entity* vehicle, std::uint32_t estate, std::uint32_t flag, std::int32_t* can,
                              std::int32_t* reason) {
    if (const g6_status s = gate(); s != G6_OK) return s;
    if (!vehicle || !can || !reason || flag > 1) return G6_E_INVALID_ARG;
    *can = 0;
    *reason = 0;
    if (vehicle->lo == 0) return G6_E_INVALID_ARG;
    alignas(8) std::uint8_t why[8] = {};   // the game writes one byte (`mov byte [r9], ...`)
    g6_native_call c{};
    c.argc = 5;
    c.args[0] = estate;
    c.args[1] = vehicle->lo;
    c.args[2] = vehicle->hi;
    c.args[3] = flag;
    c.args[4] = reinterpret_cast<std::uintptr_t>(why);
    if (const g6_status s = call_native(bi::kNativeCanStore, c); s != G6_OK) return s;
    *can = (c.ret[0] & 0xff) ? 1 : 0;
    *reason = why[0];
    return G6_OK;
}

const g6_inventory_api g_table = {
    sizeof(g6_inventory_api), G6_INVENTORY_ABI_MAJOR, G6_INVENTORY_ABI_MINOR,
    t_status, t_local_player, t_from_ped, t_from_id, t_money_get, t_money_read,
    t_owned_vehicles, t_vehicle_id_of, t_record_of, t_can_store,
};

GameFns real_fns() noexcept {
    GameFns f;
    f.local_inventory = real_local_inventory;
    f.inventory_by_id = real_inventory_by_id;
    f.inventory_id = real_inventory_id;
    f.count = real_count;
    f.total = real_total;
    f.special = real_special;
    f.iterate_owned = real_iterate_owned;
    f.read_record = real_read_record;
    return f;
}

bool guarded_equal(const std::uint8_t* p, const std::uint8_t* want, std::size_t n) noexcept {
    std::uint8_t buf[256];
    for (std::size_t off = 0; off < n; off += sizeof buf) {
        const std::size_t k = n - off < sizeof buf ? n - off : sizeof buf;
        if (!read_bytes(reinterpret_cast<std::uintptr_t>(p + off), buf, k) || std::memcmp(buf, want + off, k) != 0) return false;
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------- pure
namespace pure {

bool user_ptr(std::uint64_t p, std::uint64_t align) noexcept {
    return p >= 0x10000 && p < 0x00007FFFFFFF0000ull && (p & (align - 1)) == 0;
}

std::int64_t total(bool special, std::int64_t cash, std::int64_t stash, std::int64_t s545aa73a, std::int64_t s3cc9bcdc,
                   std::int64_t s060676cb) noexcept {
    if (special) return cash;
    // 0xb7caa0 adds in this order with 64-bit `add`: ((stash + cash) + (545aa73a + 3cc9bcdc)) + 060676cb
    const std::uint64_t a = static_cast<std::uint64_t>(stash) + static_cast<std::uint64_t>(cash);
    const std::uint64_t b = static_cast<std::uint64_t>(s545aa73a) + static_cast<std::uint64_t>(s3cc9bcdc);
    return static_cast<std::int64_t>(a + b + static_cast<std::uint64_t>(s060676cb));
}

bool id_is_special(std::uint32_t id) noexcept { return (id >> 24) == bi::kSpecialIdClass; }

const char* store_reason_name(std::int32_t reason) noexcept {
    switch (reason) {
    case G6_STORE_OK: return "ok";
    case G6_STORE_INVALID_VEHICLE: return "InvalidVehicle";
    case G6_STORE_HOT_VEHICLE: return "HotVehicle";
    case G6_STORE_BLOCKED: return "Blocked";
    case G6_STORE_STOLEN_VEHICLE: return "StolenVehicle";
    case G6_STORE_TOO_BIG: return "TooBig";
    case G6_STORE_STORAGE_FULL: return "StorageFull";
    case G6_STORE_SAFEHOUSE_VEHICLE: return "SafehouseVehicle";
    default: return nullptr;
    }
}

void check_code(const std::uint8_t* base, std::size_t size, CheckReport& out) noexcept {
    const bool natives = out.natives_ok;
    out = CheckReport{};
    out.natives_ok = natives;
    bool group_ok[3] = { true, true, true };
    const auto fail = [&](int group, const char* fmt, const char* what, unsigned long long a, unsigned long long b) {
        if (group_ok[0] && group_ok[1] && group_ok[2]) std::snprintf(out.why, sizeof out.why, fmt, what, a, b);
        group_ok[group] = false;
    };
    if (!base || size < m::kSizeOfImage) {
        std::snprintf(out.why, sizeof out.why, "image smaller than the pinned SizeOfImage");
        return;
    }
    for (const bi::Pin& p : bi::kPins) {
        if (!rva_in(".text", p.rva, p.len)) { fail(p.group, "pin %s at +0x%llx (len 0x%llx) is not in .text", p.what, p.rva, p.len); continue; }
        if (!guarded_equal(base + p.rva, p.bytes, p.len)) fail(p.group, "code of %s at +0x%llx differs (len 0x%llx)", p.what, p.rva, p.len);
    }
    const std::uintptr_t b = reinterpret_cast<std::uintptr_t>(base);
    for (const bi::VtPin& v : bi::kVtPins) {
        std::uint64_t got = 0;
        const std::uint64_t at = static_cast<std::uint64_t>(v.vtable) + v.slot * 8ull;
        if (!rva_in(".rdata", at, 8) || !rva_in(".text", v.target, 1)) { fail(v.group, "vtable pin %s: 0x%llx / 0x%llx out of section", v.what, at, v.target); continue; }
        if (!read_bytes(b + at, &got, 8) || got != b + v.target)
            fail(v.group, "vtable %s holds 0x%llx, expected base+0x%llx", v.what, got, v.target);
    }
    out.globals_ok = rva_in(".data", bi::kRvaInventoryManager, 8) && rva_in(".data", bi::kRvaLocalPlayerPed, 8);
    if (!out.globals_ok) {
        fail(0, "global %s 0x%llx/0x%llx is not in .data", "manager/local ped", bi::kRvaInventoryManager, bi::kRvaLocalPlayerPed);
    }
    out.money_ok = group_ok[0] && out.globals_ok;
    out.garage_ok = group_ok[1];
    if (!group_ok[2]) out.natives_ok = false;
}

} // namespace pure

// ---------------------------------------------------------------- binding
bool bind(const std::uint8_t* base, std::size_t size, const char* accepted_build, const Config& cfg) noexcept {
    g_available.store(false, std::memory_order_release);
    g_base.store(0, std::memory_order_release);
    g_cfg = cfg;
    g_report = pure::CheckReport{};
    g_natives_ok = false;
    if (!base || !accepted_build || std::strcmp(accepted_build, m::kGameBuild) != 0 || size != m::kSizeOfImage ||
        !pure::user_ptr(reinterpret_cast<std::uintptr_t>(base), 0x10000)) {
        set_reason("not bound: the image is not build %s", m::kGameBuild);
        return false;
    }
    const m::SectionPin* text = section(".text");
    if (!text) { set_reason("not bound: no .text in the manifest"); return false; }
    g_text_lo = reinterpret_cast<std::uintptr_t>(base) + text->rva;
    g_text_hi = g_text_lo + text->vsize;

    bool natives = cfg.native_ready != nullptr;
    const std::uint64_t hashes[3] = { bi::kNativeInvIdFromPed, bi::kNativeDecorGetInt, bi::kNativeCanStore };
    const char* missing = nullptr;
    for (std::uint64_t h : hashes)
        if (natives && !cfg.native_ready(h)) { natives = false; missing = h == hashes[0] ? "_INVENTORY_GET_INVENTORY_ID_FROM_PED" : h == hashes[1] ? "DECOR_GET_INT" : "FA8911FD693DB08B"; }
    g_report.natives_ok = natives;
    pure::check_code(base, size, g_report);
    g_natives_ok = g_report.natives_ok;
    g_base.store(reinterpret_cast<std::uintptr_t>(base), std::memory_order_release);
    g_fns = real_fns();

    if (!g_report.money_ok || !g_report.garage_ok || !g_report.natives_ok) {
        if (g_report.why[0]) set_reason("self-check failed: %s", g_report.why);
        else set_reason("self-check failed: native %s is not in the native table or not verified", missing ? missing : "(none given)");
        return false;
    }
    if (!cfg.enable) { set_reason("disabled: [inventory] enable=0 in gta6mod_runtime.ini"); return false; }
    if (!cfg.on_script_thread || !cfg.invoke) { set_reason("not bound: no script-thread test or native invoker"); return false; }
    set_reason("available (self-check passed: %u code pins, %u vtable slots, 3 natives)",
               static_cast<unsigned>(sizeof bi::kPins / sizeof bi::kPins[0]), static_cast<unsigned>(sizeof bi::kVtPins / sizeof bi::kVtPins[0]));
    g_available.store(true, std::memory_order_release);
    return true;
}

void unbind() noexcept {
    g_available.store(false, std::memory_order_release);
    g_base.store(0, std::memory_order_release);
    set_reason("not bound (runtime stopped)");
}

bool available() noexcept { return g_available.load(std::memory_order_acquire); }

const g6_inventory_api* table() noexcept { return &g_table; }

namespace testing {
void set_game_fns(const GameFns& f) noexcept { g_fns = f; }
GameFns game_fns() noexcept { return g_fns; }
bool read_record_at(const std::uint8_t* base, const void* item, const void* comp, g6_owned_vehicle& out) noexcept {
    return record_from(reinterpret_cast<std::uintptr_t>(base), item, comp, out);
}
} // namespace testing

} // namespace g6rt::inventory
