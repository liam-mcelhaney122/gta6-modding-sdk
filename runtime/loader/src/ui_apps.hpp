// The game's fwui app registry for build 1.0.2.1 (host API 0.10, sdk/docs/ui_apps.md): is an app (the phone, the
// shop menu, ...) active or running, and which flow state is on top of its stack. The reads re-implement the game's
// own IsActive / IsRunning / GetState (0x14006e5d0 / 0x1400e87b0 / 0x1406affb0) as SEH-guarded memory reads: no
// natives, no locks, no allocation, no call into the game, so they are safe from any thread. The answer is a snapshot
// of memory the UI thread writes; it can be one frame stale.
// Launch and close call the game's own functions (0x141db5050 / 0x1423555d0) exactly as the script builtins do; the
// runtime allows that only from a plugin tick on the script thread (runtime.cpp).
// Offsets, pins and provenance: ui_apps_consts.hpp, findings/phone/20_ui_app_layer_evidence.md.
#pragma once
#include <cstddef>
#include <cstdint>

namespace g6rt::uiapps {

// Why a read answered what it did (stable numbers: G6_UIWHY_* in gta6mod.h).
enum class Why : int {
    ok = 0,
    unbound = 1,          // bind() was not called or refused the image (build, size, .data range or a pinned byte)
    no_registry = 2,      // the registry pointer is 0 (the UI manager does not exist yet)
    not_registered = 3,   // no entry with that key (the game answers inactive / state 0 too)
    bad_registry = 4,     // the registry pointer, count or entry array failed a plausibility check or a read
    unknown_layout = 5,   // the app's vtable slot +0x28 is not the inline controller getter: the game would call a
                          // virtual function the SDK does not run, so active / running / state are not known
    bad_app = 6,          // the app object, its controller or its state stack could not be read
};

struct AppInfo {
    std::uint32_t app = 0;          // the key asked for
    bool bound = false;
    bool registered = false;
    bool active = false;            // game IsActive: controller phase byte == 2
    bool running = false;           // game IsRunning: active, blocker 0 and (!(flags & 1) || (flags & 2))
    std::uint32_t state = 0;        // game GetState: top of the state stack, the default (the app id) when empty, 0
                                    // when not registered or not readable
    std::uint32_t stack_depth = 0;  // entries in the state stack
    std::uint32_t flags = 0;        // raw controller +0x1c
    std::uint16_t blocker = 0;      // raw controller +0x20
    std::uint8_t phase = 0;         // raw controller +0x22
    Why why = Why::unbound;
};

// ---------------------------------------------------------------- binding
// Called by the runtime after identity accepted the image. The reads bind when the build string, SizeOfImage, the
// .data range of both globals, every read pin, the getters and the branch targets check out; the calls additionally
// need the call pins. On a refusal `why` names the first failed check.
struct BindResult {
    bool reads = false;
    bool calls = false;
    char why[160] = {};
};
BindResult bind(const std::uint8_t* base, std::size_t size, const char* accepted_build) noexcept;
void unbind() noexcept;
bool bound() noexcept;
bool calls_bound() noexcept;

// ---------------------------------------------------------------- reads (noexcept, any thread)
void read(std::uint32_t app, AppInfo& out) noexcept;
// Registered app keys in registry order (ascending). Writes min(total, cap) keys; returns the total, 0 when the
// registry is absent or unreadable.
std::uint32_t list(std::uint32_t* out, std::uint32_t cap) noexcept;

// ---------------------------------------------------------------- calls (the caller checks thread, mode and guard)
enum class Call : int {
    ok = 0,
    unbound = 1,          // calls not bound (a call pin differs, or bind() refused)
    not_found = 2,        // the app key is not in the registry (nothing sent)
    no_registry = 3,      // registry pointer 0 (nothing sent)
    no_hub = 4,           // close: message hub pointer 0 (nothing sent; Close itself would fault)
    gated = 5,            // close flag != 0: meaning unknown (ui_apps_consts.hpp kCloseFlagGateOn)
    faulted = 6,          // the game's function raised an access violation; calls are latched off afterwards
    latched = 7,          // an earlier call faulted
};
// Launch(app, entry_point): `result` receives the game's return value (0 launched, 3 not found / no registry, 1 queued
// because this thread is not the registry's owner, or the app's own answer; see ui_apps_consts.hpp).
Call launch(std::uint32_t app, std::uint32_t entry_point, std::int32_t& result) noexcept;
Call close(std::uint32_t app, std::int32_t flag) noexcept;

// ---------------------------------------------------------------- pure decisions (no memory access; tested offline)
namespace pure {

bool user_ptr(std::uint64_t p, std::uint64_t align) noexcept;
bool range_in(std::uint64_t p, std::uint64_t n, std::uint64_t lo, std::uint64_t hi) noexcept;

// The game's lower_bound over the sorted entry array (0x14006e5d0): first index whose key >= `key`, or n. `key_at(i)`
// reads entry i's key; it returns false on a failed read, which fails the search.
template <class KeyAt>
bool lower_bound(std::uint32_t n, std::uint32_t key, KeyAt key_at, std::uint32_t& index) noexcept {
    std::uint32_t lo = 0, count = n;
    while (count > 0) {
        const std::uint32_t half = count >> 1;
        std::uint32_t k = 0;
        if (!key_at(lo + half, k)) return false;
        if (k < key) {
            lo += half + 1;
            count -= half + 1;
        } else {
            count = half;
        }
    }
    index = lo;
    return true;
}

bool active_decision(std::uint8_t phase) noexcept;
bool running_decision(std::uint8_t phase, std::uint16_t blocker, std::uint32_t flags) noexcept;
// GetState: the top item's state when the stack has one, else the default (controller +0x18).
std::uint32_t state_decision(std::int32_t depth, bool top_ok, std::uint32_t top_state, std::uint32_t default_state) noexcept;
// x64 rel32 / rip-relative target: site + next + disp.
std::uint32_t rel_target(std::uint32_t site_rva, std::uint32_t next_off, std::int32_t disp) noexcept;
// The pin/branch/getter self-consistency of ui_apps_consts.hpp, without an image (the branches and getters are
// checked against the pinned bytes): returns the number of failed checks and names the first in `why`.
int consts_self_check(char* why, std::size_t cap) noexcept;

} // namespace pure

} // namespace g6rt::uiapps
