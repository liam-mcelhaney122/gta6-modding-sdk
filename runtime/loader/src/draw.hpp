// The draw layer of gta6mod_runtime.dll (gta6mod.h "Draw layer", sdk/docs/draw.md): boxes, text and images put on
// the game's own script draw list. The logic is runtime/src/g6_draw_engine.h (shared with the mock); this module
// is its game backend: texture create/release through the title's texture factory, entries through the title's
// sprite worker under the native lock. Evidence: findings/phase5/41_native_draw.md; anchors: native-draw.json.
#pragma once
#include <cstddef>
#include <cstdint>

#include "gta6mod/gta6mod.h"

namespace g6rt::draw {

struct Anchors {
    const std::uint8_t* texture_create = nullptr;    // gfx.texture.create
    const std::uint8_t* texture_release = nullptr;   // gfx.texture.release
    const std::uint8_t* queue_sprite = nullptr;      // script.draw.queue_sprite
    const std::uint8_t* native_lock = nullptr;       // script.native.lock (the lock object)
    const std::uint8_t* lock_fn = nullptr;           // script.native.lock_fn
    const std::uint8_t* unlock_fn = nullptr;         // script.native.unlock_fn
    const std::uint8_t* screen_resolution = nullptr; // gfx.screen.resolution ({int32 w, int32 h}); may be null
};

struct Config {
    bool enabled = true;                             // [draw] enabled=0 turns the layer off
    std::uint32_t max_items = 200;                   // [draw] max_items: entries per frame for all plugins
    bool (*on_script_thread)() = nullptr;            // calls are refused elsewhere
    bool (*guard_open)() = nullptr;                  // single-player guard
    void* (*owner)() = nullptr;                      // the calling plugin (its images go with it)
    // SET_SCRIPT_GFX_DRAW_ORDER(layer) through the native table; false = not available
    bool (*set_draw_order)(std::int32_t layer) = nullptr;
};

// Checks the anchors (all present, inside the image's code, the expected prologue bytes) and keeps them. `why`
// gets a one-line result for the log. Read-only.
bool derive(const Anchors& a, const std::uint8_t* text_lo, const std::uint8_t* text_hi, char* why, std::size_t cap) noexcept;

// Once, in [runtime] mode=full, after derive succeeded (else the table stays a stub that refuses every call).
void start(const Config& cfg) noexcept;
const g6_draw_api* api() noexcept;

// Script thread, inside the tick window, before the plugin scripts: a new draw frame.
void tick_begin() noexcept;
// Plugin unload: its images go.
void unregister_owner(void* owner) noexcept;
// Teardown: nothing is drawn any more; images not drawn in the last frames are released, the rest are kept.
void stop() noexcept;

// ---- offline self-test (g6rt_test_api): the engine over a recording backend, no game calls
int self_test(char* report, std::size_t cap) noexcept;

} // namespace g6rt::draw
