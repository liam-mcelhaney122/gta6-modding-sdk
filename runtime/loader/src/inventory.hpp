// Read-only inventory, money and owned cars for build 1.0.2.1 (host API 0.9, g6_inventory_api in gta6mod.h).
// Reference: sdk/docs/inventory.md. Build values and the code pins: inventory_consts.hpp.
//
// Unlike vehicle_state (pure memory reads), the answers come from the title's own functions (GetItemCountInSlot,
// the balance total, the owned-vehicle iterator) and three natives. Those take TLS-dependent scope objects and
// locks, so every query runs on the game script thread inside a script fiber, the same rule as a native; the
// thread test is the runtime's (Config::on_script_thread). Every game call is SEH-guarded; a caught fault turns the
// table off for the session (a fault inside game code can leave a lock held, so retrying is not safe).
#pragma once
#include <cstddef>
#include <cstdint>

#include "gta6mod/gta6mod.h"

namespace g6rt::inventory {

struct Config {
    bool enable = true;                                      // [inventory] enable
    bool (*on_script_thread)() = nullptr;                    // script thread AND inside a script fiber
    // The runtime's native invoker (script thread, identity, single-player guard, verified handler), and whether a
    // hash is in the native table with a usable verification state.
    g6_status (*invoke)(std::uint64_t hash, g6_native_call* call) = nullptr;
    bool (*native_ready)(std::uint64_t hash) = nullptr;
};

// Runs the self-check (pins, vtables, globals in their sections) on the mapped image. Returns true when the table is
// available; otherwise status().reason says why. `accepted_build` must be the manifest's build. `text_lo/hi` bound
// .text (vtable targets must fall inside it).
bool bind(const std::uint8_t* base, std::size_t size, const char* accepted_build, const Config& cfg) noexcept;
void unbind() noexcept;
bool available() noexcept;

const g6_inventory_api* table() noexcept;

// The game functions behind the table. bind() points them at the image; the offline test replaces them (after a
// successful bind) to drive the table without running game code. Each returns false when the call faulted.
struct GameFns {
    bool (*local_inventory)(void*& inv) = nullptr;                          // [ped]+0x9c -> 0x50ab0d0; null = none
    bool (*inventory_by_id)(std::uint32_t id, void*& inv) = nullptr;        // 0x1b16390 on the manager
    bool (*inventory_id)(void* inv, std::uint32_t& id) = nullptr;           // vt[1](); false also for a bad vtable
    bool (*count)(void* inv, std::uint32_t slot, std::int64_t& out) = nullptr;   // 0xb1ef00 with CURRENCY_CASH
    bool (*total)(void* inv, std::int64_t& out) = nullptr;                  // 0xb7caa0
    bool (*special)(void* inv, bool& out) = nullptr;                        // 0xb7cb20
    // 0x2b22a80: calls `each(ctx, item, component)` per owned car; `each` returns false to stop.
    bool (*iterate_owned)(void* ctx, bool (*each)(void*, void*, void*)) = nullptr;
    // reads used on the items the iterator hands out (guarded memory reads in the runtime)
    bool (*read_record)(void* item, void* comp, g6_owned_vehicle& out) = nullptr;
};
namespace testing {
void set_game_fns(const GameFns& f) noexcept;
GameFns game_fns() noexcept;
// Fills `out` from fake item/component memory the way the runtime does (vtables compared with base + RVA).
bool read_record_at(const std::uint8_t* base, const void* item, const void* comp, g6_owned_vehicle& out) noexcept;
} // namespace testing

// ---------------------------------------------------------------- pure parts (no game memory; tested offline)
namespace pure {

struct CheckReport {
    bool money_ok = false, garage_ok = false, natives_ok = false, globals_ok = false;
    char why[200] = {};
};
// Compares every pin and vtable slot against the image mapped at `base` (`size` bytes); reads only inside it.
// Natives are checked separately by the caller (natives_ok is left to it).
void check_code(const std::uint8_t* base, std::size_t size, CheckReport& out) noexcept;

// The title's total (+0xb7caa0) from the five slot counts: 64-bit wrap-around adds, as the game's `add rax, rdi`.
std::int64_t total(bool special, std::int64_t cash, std::int64_t stash, std::int64_t s545aa73a, std::int64_t s3cc9bcdc,
                   std::int64_t s060676cb) noexcept;
bool id_is_special(std::uint32_t id) noexcept;   // class 0xD0 (0xb7cb40 for ids the game accepts)

// Canonical user-mode pointer aligned to `align`.
bool user_ptr(std::uint64_t p, std::uint64_t align) noexcept;

// Name of a can_store fail reason (G6_STORE_*), or nullptr when the enum gives none.
const char* store_reason_name(std::int32_t reason) noexcept;

} // namespace pure

} // namespace g6rt::inventory
