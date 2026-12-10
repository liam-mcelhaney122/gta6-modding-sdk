// keyboard.dll: LarpCity's keyboard-to-controller mapping rebuilt as a gta6mod plugin, built ONLY on the SDK's C ABI:
// the input layer (key_down with taps, pad_state, inject_set, the host keymap hold of input ABI 1.2), the vehicle-state
// reader, the mod settings and one observed native (IS_CINEMATIC_CAM_RENDERING). No offsets, no hooks, no host code:
// LarpCity is reached only through the runtime's page writer. The mapping itself is pure (kb_map, kb_config).
//
// Threads: everything runs in tick() on the game script thread.
#include "gta6mod/gta6mod.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "kb_config.hpp"
#include "kb_map.hpp"
#include "kb_settings_g6.hpp"

namespace {

// BOOL CAMERA::IS_CINEMATIC_CAM_RENDERING() ">b" [observed] (sdk/include/gta6mod/natives.h). Its answer in GTA VI is
// not verified: LarpCity also counts any non-gameplay camera director as cinematic (vehicle.rs), the native may not.
constexpr std::uint64_t kIsCinematicCamRendering = 0xBF7C780731AADBF8ull;

constexpr const char* kName = "keyboard";   // the plugin, the injection source and the host keymap owner
constexpr double kMaxDtMs = 250.0;          // a ramp step after a stall is capped

struct State {
    const g6_host_api* api = nullptr;
    const g6_input_api* in = nullptr;
    const g6_vehicle_state_api* vs = nullptr;
    std::unique_ptr<kb::G6Settings> settings;
    kb::Config cfg;
    std::vector<std::uint32_t> keys;   // every key to read: the layout's and the toggle's
    g6_script_id script = 0;
    kb::KeySet prev;
    kb::PressHold hold;
    kb::Smoother smooth;
    bool force_on_foot = false;
    bool keymap_held = false;
    bool injecting = false;
    bool stopped = false;
    bool have_last = false;
    double last_ms = 0;
    double last_pad_ms = -1e18;
    int told = -1;   // what the log last said about availability (see tell)
    bool taps_told = false;
} g;

void logf(g6_log_level level, const char* fmt, ...) {
    if (!g.api || !g.api->log) return;
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g.api->log(level, kName, buf);
}

void rebuild_keys() {
    g.keys = g.cfg.layout.all_keys();
    for (std::uint32_t k : kb::keys_of(g.cfg.force_on_foot_vk))
        if (k && std::find(g.keys.begin(), g.keys.end(), k) == g.keys.end()) g.keys.push_back(k);
}

void end_inject() {
    if (g.injecting && g.in) g.in->inject_set(kName, nullptr);
    g.injecting = false;
    g.hold.reset();
    g.smooth.reset();
    g.have_last = false;
}

void set_keymap(bool on) {
    if (on == g.keymap_held || !g.in || !g6_input_has_host_keymap(g.in)) return;
    if (g.in->host_keymap_set(kName, on ? 1 : 0) == G6_OK) {
        g.keymap_held = on;
        logf(G6_LOG_INFO, on ? "took the keyboard: LarpCity's key stand-in pad steps aside (the mouse stays LarpCity's)"
                             : "gave the keyboard back to LarpCity");
    }
}

void release_all() {
    end_inject();
    set_keymap(false);
    g.prev = kb::KeySet{};
}

void G6_CALL on_setting(void*, const char* key) {
    logf(G6_LOG_DEBUG, "setting changed: %s", key ? key : "?");
    g.cfg = kb::load_config(*g.settings);
    rebuild_keys();
}

kb::Seat seat_now() {
    if (!g.vs) return kb::Seat::None;
    g6_vehicle_state s{};
    s.size = sizeof s;
    if (g.vs->read(&s) != G6_OK || !s.in_play) return kb::Seat::None;
    if (s.seat == G6_SEAT_DRIVER && !s.aircraft) return kb::Seat::Driver;
    if (s.seat == G6_SEAT_AIRCRAFT_PILOT) return kb::Seat::Pilot;
    return kb::Seat::None;
}

bool cinematic_now() {
    g6_native_call c{};
    c.size = sizeof c;
    return g.api->native_invoke_hash(kIsCinematicCamRendering, &c) == G6_OK && (c.ret[0] & 0xFF) != 0;
}

// availability: 0 off by setting, 1 no input table / old runtime, 2 host without page extension 2, 3 working
void tell(int what) {
    if (what == g.told) return;
    g.told = what;
    switch (what) {
    case 0: logf(G6_LOG_INFO, "off (setting 'enabled'): LarpCity maps the keyboard"); break;
    case 1: logf(G6_LOG_WARN, "the runtime has no input ABI 1.2 (host keymap): the mod stays off, LarpCity maps the keyboard"); break;
    case 2:
        logf(G6_LOG_INFO, "waiting for LarpCity's input page with extension 2 (LARP_TRAINER=1 and a LarpCity with "
                          "HOST_KEYMAP_OFF): until then LarpCity maps the keyboard itself");
        break;
    default: break;
    }
}

void G6_CALL tick(void*) {
    if (g.stopped) return;
    if (!g.cfg.enabled) { tell(0); release_all(); return; }
    if (!g.in || !g6_input_has_host_keymap(g.in)) { tell(1); release_all(); return; }
    const std::uint32_t caps = g.in->caps();
    const std::uint32_t need = G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_INJECT;
    if ((caps & need) != need) { tell(2); release_all(); return; }   // injecting now would press every key twice
    tell(3);
    set_keymap(true);
    if (!g.keymap_held) return;
    if (!(caps & G6_INPUT_CAP_KEY_TAPS) && !g.taps_told) {
        g.taps_told = true;
        logf(G6_LOG_INFO, "the page has no key taps: a key pressed and released within one frame is missed");
    }

    g6_input_frame f{};
    f.size = sizeof f;
    const std::uint32_t closed = G6_INPUT_GATE_UNFOCUSED | G6_INPUT_GATE_MENU | G6_INPUT_GATE_STOPPED | G6_INPUT_GATE_MODAL;
    if (g.in->frame_info(&f) != G6_OK || (f.gate & closed)) {
        // a menu has the input or the window is in the background: inject nothing; the keymap hold stays (the
        // runtime drops it itself on focus loss), so the title gets no keyboard pad while a menu is open
        end_inject();
        g.prev = kb::KeySet{};
        return;
    }
    const double now = static_cast<double>(f.time_ms);
    const double dt = g.have_last ? std::fmin(kMaxDtMs, std::fmax(0.0, now - g.last_ms)) : 0.0;
    g.last_ms = now;
    g.have_last = true;

    kb::KeySet down;
    for (std::uint32_t k : g.keys) if (g.in->key_down(k) == 1) down.set(k);
    if (g.cfg.force_on_foot_vk && kb::held(down, g.cfg.force_on_foot_vk) && !kb::held(g.prev, g.cfg.force_on_foot_vk)) {
        g.force_on_foot = !g.force_on_foot;
        logf(G6_LOG_INFO, "on-foot keys in vehicles: %s", g.force_on_foot ? "on" : "off");
    }
    g.prev = down;

    kb::Context ctx;
    ctx.seat = seat_now();
    ctx.force_on_foot = g.force_on_foot;
    if (kb::driving(g.cfg.layout, g.cfg.opt, ctx)) ctx.cinematic = cinematic_now();

    // a host controller in use wins (LarpCity maps_keys in auto mode)
    g6_pad_state p{};
    p.size = sizeof p;
    if (g.in->pad_state(G6_PAD_ANY, &p) == G6_OK && p.connected) {
        const float axes[6] = { p.lt, p.rt, p.lx, p.ly, p.rx, p.ry };
        if (kb::pad_pressed(p.buttons, axes)) g.last_pad_ms = now;
    }
    kb::Pad target;
    if (!(g.cfg.pad_priority && now - g.last_pad_ms < kb::kPadPriorityMs)) target = kb::map(g.cfg.layout, g.cfg.opt, down, ctx);
    // the press hold acts on the keys' target, before the ramps (a ramping trigger crossing 0.5 is not a tap)
    const kb::Pad held = g.hold.step(target);
    const kb::Pad out = g.smooth.step(held, kb::driving(g.cfg.layout, g.cfg.opt, ctx), g.cfg.ramps, dt);

    if (out.any()) {
        g6_pad_state s{};
        s.size = sizeof s;
        s.buttons = out.buttons;
        s.lt = out.lt; s.rt = out.rt; s.lx = out.lx; s.ly = out.ly; s.rx = out.rx; s.ry = out.ry;
        const g6_status st = g.in->inject_set(kName, &s);
        g.injecting = st == G6_OK;
        if (st != G6_OK) logf(G6_LOG_WARN, "inject_set refused (status %d)", static_cast<int>(st));
    } else if (g.injecting) {
        g.in->inject_set(kName, nullptr);
        g.injecting = false;
    }
}

}  // namespace

extern "C" {

__declspec(dllexport) const g6_plugin_info* G6_CALL g6_plugin_query(void) {
    static const g6_plugin_info info = { sizeof(g6_plugin_info), kName, "0.1.0", G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR };
    return &info;
}

__declspec(dllexport) g6_status G6_CALL g6_plugin_load(const g6_host_api* api) {
    if (!api) return G6_E_INVALID_ARG;
    g.api = api;
    g.stopped = false;
    g.told = -1;
    g.taps_told = false;
    g.in = g6_input_get(api);
    g.vs = g6_vehicle_state_get(api);
    bool real = false;
    g.settings = kb::make_settings_source(api, &real);
    g.cfg = kb::load_config(*g.settings);
    rebuild_keys();
    if (!real) logf(G6_LOG_INFO, "no settings table or package: using the built-in Classic PC defaults");
    if (!g.vs) logf(G6_LOG_WARN, "the runtime has no vehicle-state table (API 0.6): the keys always use the on-foot rules");

    g6_script_desc sd{};
    sd.size = sizeof sd;
    sd.name = kName;
    sd.tick = tick;
    const g6_status s = api->script_register(&sd, &g.script);
    if (s != G6_OK) return s;
    if (real && !g.settings->subscribe(on_setting, nullptr)) logf(G6_LOG_WARN, "settings change events unavailable: changes apply at the next start");
    return G6_OK;
}

__declspec(dllexport) void G6_CALL g6_plugin_stop(void) {
    release_all();
    g.stopped = true;
}

__declspec(dllexport) void G6_CALL g6_plugin_unload(void) {
    if (!g.stopped) release_all();
    g.stopped = true;
    if (g.script) g.api->script_unregister(g.script);
    g.script = 0;
    if (g.settings) g.settings->unsubscribe();
    g.settings.reset();
}

}  // extern "C"
