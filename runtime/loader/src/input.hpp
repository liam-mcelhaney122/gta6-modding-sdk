// The input layer of gta6mod_runtime.dll (gta6mod.h "Input layer", sdk/docs/input.md): host sampling (XInput,
// keys, LarpCity's shared input page v2) around the shared engine runtime/src/g6_input_engine.h.
#pragma once
#include <cstddef>
#include <cstdint>

#include "gta6mod/gta6mod.h"

namespace g6rt::input {

struct Config {
    bool xinput = true;                  // [input] xinput=0 turns XInput off
    bool page = true;                    // [input] page=off ignores LarpCity's page
    const wchar_t* ini_path = nullptr;   // gta6mod_input.ini
    bool (*on_script_thread)() = nullptr;             // queries are refused elsewhere
    void* (*owner)() = nullptr;                       // the registering plugin (its actions go with it)
    bool (*menu_open)() = nullptr;                    // the UI overlay's menu has the input (may be null)
    void (*disable_action)(std::uint32_t action) = nullptr;   // DISABLE_CONTROL_ACTION(0, action, false), claim fallback
};

// Once, before plugins load: loads XInput (dynamically), starts the empty-slot watcher, reads the ini.
void start(const Config& cfg) noexcept;
const g6_input_api* api() noexcept;

// Script thread, inside the tick window: before the plugin scripts (the frame's one snapshot) and after them
// (claims and injection to the page, the claim fallback's disables, a pending ini save).
void tick_begin(std::uint64_t game_ms) noexcept;
void tick_end() noexcept;

// Plugin unload: its actions go.
void unregister_owner(void* owner) noexcept;
// Teardown: every action reads released from now on; the page's claim and inject fields are cleared.
void stop() noexcept;

// ---- offline self-test (g6rt_test_api)
// force_focus: -1 real foreground check, 0 unfocused, 1 focused. page_address: where to look for the page
// (0 = the spec's fixed address). Returns the caps after a fresh page probe.
std::uint32_t test_setup(int force_focus, std::uintptr_t page_address) noexcept;
void test_set_key(std::uint32_t vk, int down) noexcept;   // keys read in place of GetAsyncKeyState when no page

} // namespace g6rt::input
