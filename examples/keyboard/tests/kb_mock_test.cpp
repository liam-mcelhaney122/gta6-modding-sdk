// kb_mock_test.exe <gta6mod_mock.dll> <keyboard.dll>
// The keyboard mod in the mock: scripted keys through g6_mock_input_set_key, LarpCity's page simulated in mock memory
// (extension 1, then 2), the vehicle seat through g6_mock_vehicle_seat, IS_CINEMATIC_CAM_RENDERING faked here, ticks
// of 16 ms. What the mod writes is read back from the page as LarpCity would read it (docs/larp_input_page_v2.md:
// claim_flags 0x50, inject block 0xC0, GameInput button bits). The mock does not simulate LarpCity's own mapping.
//
// Shows: nothing without the page or on extension 1 (LarpCity keeps the keyboard); the host keymap bit on extension 2;
// Classic PC keys on foot (W stick, Space A, walk); a tap faster than a frame held two ticks; at the wheel W = RT, Q =
// D-pad Left, Shift leans, the cinematic native asked only there; F5 back to on-foot keys; the pilot seat; a controller
// in use wins for 300 ms; focus loss and the overlay menu; settings changes (a row rebound, the mod switched off); the
// package's settings.json equals the built-in defaults; stop gives the keyboard back.
#include "gta6mod/gta6mod.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "kb_check.hpp"
#include "kb_config.hpp"
#include "kb_settings_g6.hpp"

namespace {

template <class F> F get(HMODULE m, const char* n) { return reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, n))); }

using StepFn = g6_status(G6_CALL*)(std::uint32_t);
using SetKeyFn = g6_status(G6_CALL*)(std::uint32_t, std::int32_t);
using SetPadFn = g6_status(G6_CALL*)(std::uint32_t, const g6_pad_state*);
using GateFn = void(G6_CALL*)(std::uint32_t);
using PageFn = void(G6_CALL*)(std::int32_t);
using PagePtrFn = void*(G6_CALL*)(void);
using U32Fn = void(G6_CALL*)(std::uint32_t);
using SeatFn = g6_status(G6_CALL*)(std::int32_t, std::uint64_t, std::int32_t);
using RegFn = g6_status(G6_CALL*)(std::uint64_t, g6_mock_native_fn, void*);

StepFn mock_step;
SetKeyFn set_key;
SetPadFn set_pad;
GateFn set_gate;
PageFn set_page;
PagePtrFn page_ptr;
U32Fn page_version, page_tap;
SeatFn set_seat;
const g6_host_api* api;
const g6_input_api* in;

constexpr std::uint64_t kCinematic = 0xBF7C780731AADBF8ull;   // IS_CINEMATIC_CAM_RENDERING
bool g_cinematic = false;
int g_cinematic_asked = 0;
void G6_CALL n_cinematic(g6_native_call* c, void*) { ++g_cinematic_asked; c->ret[0] = g_cinematic ? 1 : 0; }

// GameInput bits (the page's)
constexpr std::uint32_t GI_A = 0x4, GI_X = 0x10, GI_Y = 0x20, GI_LEFT = 0x100, GI_RB = 0x800, GI_LS = 0x1000;

std::uint32_t u32(std::size_t off) { std::uint32_t v; std::memcpy(&v, static_cast<const char*>(page_ptr()) + off, 4); return v; }
float f32(std::size_t off) { float v; std::memcpy(&v, static_cast<const char*>(page_ptr()) + off, 4); return v; }
std::uint32_t flags() { return u32(0x50); }
std::uint32_t buttons() { return u32(0xC4); }
float axis(int i) { return f32(0xC8 + 4 * static_cast<std::size_t>(i)); }   // 0 lt, 1 rt, 2 lx, 3 ly, 4 rx, 5 ry
bool nothing_injected() {
    for (int i = 0; i < 6; ++i) if (axis(i) != 0.f) return false;
    return buttons() == 0;
}

void run(int ticks) { for (int i = 0; i < ticks; ++i) mock_step(16); }
void key(std::uint32_t vk, bool down) { set_key(vk, down ? 1 : 0); }
// hold a key for one tick, read the page, let go
std::uint32_t press1(std::uint32_t vk) {
    key(vk, true);
    run(1);
    const std::uint32_t b = buttons();
    key(vk, false);
    run(3);   // let the two-tick hold run out
    return b;
}

bool same(const kb::Keys& a, const kb::Keys& b) { return a == b; }

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 3) { std::printf("usage: kb_mock_test <gta6mod_mock.dll> <keyboard.dll>\n"); return 2; }
    std::string pkg;
    {
        std::string dll = argv[2];   // <package>/bin/keyboard.dll
        std::size_t cut = dll.find_last_of("\\/");
        if (cut != std::string::npos && cut > 0) cut = dll.find_last_of("\\/", cut - 1);
        pkg = cut == std::string::npos ? std::string(".") : dll.substr(0, cut);
    }
    HMODULE mock = LoadLibraryA(argv[1]);
    HMODULE plug = LoadLibraryA(argv[2]);
    if (!mock || !plug) { std::printf("cannot load %s / %s\n", argv[1], argv[2]); return 2; }
    auto host = get<const g6_host_api*(G6_CALL*)(void)>(mock, "g6_get_host_api");
    auto reg = get<RegFn>(mock, "g6_mock_register_native");
    mock_step = get<StepFn>(mock, "g6_mock_step");
    set_key = get<SetKeyFn>(mock, "g6_mock_input_set_key");
    set_pad = get<SetPadFn>(mock, "g6_mock_input_set_pad");
    set_gate = get<GateFn>(mock, "g6_mock_input_set_gate");
    set_page = get<PageFn>(mock, "g6_mock_input_page");
    page_ptr = get<PagePtrFn>(mock, "g6_mock_input_page_ptr");
    page_version = get<U32Fn>(mock, "g6_mock_input_page_version");
    page_tap = get<U32Fn>(mock, "g6_mock_input_page_tap");
    set_seat = get<SeatFn>(mock, "g6_mock_vehicle_seat");
    auto query = get<g6_plugin_query_fn>(plug, "g6_plugin_query");
    auto load = get<g6_plugin_load_fn>(plug, "g6_plugin_load");
    auto stop = get<g6_plugin_stop_fn>(plug, "g6_plugin_stop");
    auto unload = get<g6_plugin_unload_fn>(plug, "g6_plugin_unload");
    if (!host || !reg || !mock_step || !set_key || !set_pad || !set_gate || !set_page || !page_ptr || !page_version ||
        !page_tap || !set_seat || !query || !load || !stop || !unload) {
        std::printf("missing exports (a mock older than input ABI 1.2?)\n");
        return 2;
    }
    reg(kCinematic, n_cinematic, nullptr);
    api = host();
    in = g6_input_get(api);
    CHECK(in && g6_input_has_host_keymap(in), "mock input table with input ABI 1.2");
    const g6_plugin_info* info = query();
    CHECK(info && std::strcmp(info->name, "keyboard") == 0 && info->api_major == G6_API_VERSION_MAJOR, "plugin info");
    CHECK(load(api) == G6_OK, "plugin loads");

    // ---- the package's settings.json gives exactly the built-in defaults (Classic PC)
    {
        kb::G6Settings pkgs(g6::Settings::open_dir(api, pkg.c_str()));
        CHECK(pkgs.valid(), "the package's settings (%s)", pkg.c_str());
        const kb::Config a = kb::load_config(pkgs), b = kb::load_config(kb::DefaultSettings{});
        bool rows = a.layout.rows.size() == b.layout.rows.size();
        for (std::size_t i = 0; rows && i < a.layout.rows.size(); ++i)
            rows = a.layout.rows[i].vk == b.layout.rows[i].vk && a.layout.rows[i].output == b.layout.rows[i].output;
        CHECK(rows, "settings.json rows = built-in rows");
        for (const kb::KeyDef& k : kb::kKeys) CHECK(same(a.layout.*(k.field), b.layout.*(k.field)), "settings.json %s = built-in", k.key);
        CHECK(a.enabled == b.enabled && a.pad_priority == b.pad_priority && a.opt.keyboard_driving == b.opt.keyboard_driving &&
                  a.opt.flight_keys == b.opt.flight_keys && a.opt.walk_scale == b.opt.walk_scale &&
                  a.force_on_foot_vk == b.force_on_foot_vk && a.ramps.steer_ms == b.ramps.steer_ms && a.ramps.pedal_ms == b.ramps.pedal_ms,
              "settings.json general = built-in");
    }

    // ---- no page: LarpCity keeps the keyboard; nothing held
    run(3);
    CHECK(in->host_keymap_held(nullptr) == 0, "no page: no host keymap hold");
    // ---- page extension 1: still nothing (injecting would press every key twice)
    set_page(1);
    key('W', true);
    run(3);
    CHECK(in->host_keymap_held(nullptr) == 0 && flags() == 0 && nothing_injected(), "extension 1: the mod waits");
    key('W', false);
    // ---- extension 2: the mod takes the keyboard
    page_version(2);
    run(2);
    CHECK(in->host_keymap_held("keyboard") == 1 && flags() == 0x4u, "extension 2: HOST_KEYMAP_OFF written (flags 0x%x)", flags());
    const std::uint32_t hb = u32(0x4C);
    run(1);
    CHECK(u32(0x4C) == hb + 1, "the hold keeps the claim heartbeat running");

    // ---- on foot, Classic PC
    key('W', true);
    run(1);
    CHECK(axis(3) == 1.0f && buttons() == 0 && axis(1) == 0.f, "W: left stick up (ly %f)", axis(3));
    key('G', true);
    run(1);
    CHECK(axis(3) > 0.399f && axis(3) < 0.401f, "W + G: walk at 0.4 (ly %f)", axis(3));
    key('G', false);
    key('W', false);
    run(1);
    CHECK(nothing_injected(), "released: nothing injected");
    CHECK(press1(kb::vk::Space) == GI_A, "Space: A");
    CHECK(press1(kb::vk::LShift) == GI_LS, "Shift: LS (sprint)");
    CHECK(press1('F') == GI_Y && press1('E') == GI_Y, "F / E: Y");
    // a tap between two snapshots (LarpCity's keys_pressed): seen, and held two ticks
    page_tap(kb::vk::Space);
    run(1);
    CHECK(buttons() == GI_A, "tap: A on the first tick");
    run(1);
    CHECK(buttons() == GI_A, "tap: A held a second tick");
    run(1);
    CHECK(nothing_injected(), "tap: then released");

    // ---- at the wheel
    set_seat(G6_SEAT_DRIVER, 1, 0);
    const int asked = g_cinematic_asked;
    key('W', true);
    run(1);
    CHECK(axis(1) == 1.0f && axis(3) == 0.f, "wheel: W is gas (RT), not the stick");
    CHECK(g_cinematic_asked > asked, "wheel: the cinematic camera is asked");
    key('W', false);
    CHECK(press1('Q') == GI_LEFT, "wheel: Q radio (D-pad Left)");
    CHECK(press1('G') == GI_LS && press1('H') == GI_X && press1(kb::vk::Space) == GI_A, "wheel: horn, headlights, handbrake");
    key(kb::vk::LShift, true);
    run(1);
    CHECK(axis(3) == 1.0f && buttons() == 0, "wheel: Shift leans (ly %f, buttons 0x%x)", axis(3), buttons());
    key(kb::vk::LShift, false);
    g_cinematic = true;
    key('S', true);
    key('Z', true);
    run(1);
    CHECK(axis(0) == 1.0f, "cinematic: S and Z both LT");
    key('S', false);
    key('Z', false);
    g_cinematic = false;
    run(3);
    // F5: on-foot keys at the wheel until pressed again
    press1(kb::vk::F5);
    CHECK(press1('Q') == GI_RB, "F5: Q is cover again at the wheel");
    press1(kb::vk::F5);
    CHECK(press1('Q') == GI_LEFT, "F5 again: Q is the radio");

    // ---- pilot seat
    set_seat(G6_SEAT_AIRCRAFT_PILOT, 9, 1);
    key('W', true);
    key('I', true);
    run(1);
    CHECK(axis(1) == 1.0f && axis(3) == 1.0f && axis(4) == 0.f && axis(5) == 0.f, "pilot: W throttle, I nose down, camera still");
    key('W', false);
    key('I', false);
    run(3);
    set_seat(G6_SEAT_NONE, 0, 0);
    run(1);

    // ---- a controller in use wins for 300 ms
    {
        g6_pad_state p{};
        p.size = sizeof p;
        p.connected = 1;
        p.buttons = G6_PAD_A;
        set_pad(0, &p);
        key('W', true);
        run(1);
        CHECK(nothing_injected(), "controller pressed: the keys press nothing");
        p.buttons = 0;
        set_pad(0, &p);
        run(17);   // 272 ms after the last press
        CHECK(nothing_injected(), "still within 300 ms of the controller");
        run(3);
        CHECK(axis(3) == 1.0f, "300 ms later the keys drive again");
        key('W', false);
        run(1);
    }

    // ---- gates
    key('W', true);
    run(1);
    set_gate(G6_INPUT_GATE_UNFOCUSED);
    run(1);
    CHECK(nothing_injected() && flags() == 0, "focus loss: nothing injected, LarpCity gets its keymap back");
    set_gate(G6_INPUT_GATE_MENU);
    run(1);
    CHECK(nothing_injected() && flags() == 0x4u, "overlay menu: nothing injected, the hold stays");
    set_gate(0);
    run(1);
    CHECK(axis(3) == 1.0f && flags() == 0x4u, "back: driving again");
    key('W', false);
    run(3);

    // ---- settings changes (mock settings over the test package; events at the start of the next step)
    {
        const g6_settings_api* st = g6_settings_get(api);
        g6_settings sh = nullptr;
        CHECK(st && st->open_dir(pkg.c_str(), &sh) == G6_OK, "open the test package's settings");
        if (st && sh) {
            CHECK(st->set_keybind(sh, "btn_jump", 'J', G6_PAD_Y) == G6_OK, "rebind btn_jump");
            run(1);
            CHECK(press1('J') == GI_Y && press1(kb::vk::Space) == 0, "J now presses Y, Space nothing on foot");
            CHECK(st->set_bool(sh, "enabled", 0) == G6_OK, "switch the mod off");
            run(2);
            CHECK(in->host_keymap_held(nullptr) == 0 && flags() == 0, "off: the keyboard goes back to LarpCity");
            CHECK(press1('W') == 0 && nothing_injected(), "off: nothing injected");
            CHECK(st->reset(sh, nullptr) == G6_OK, "settings back to the defaults");
            run(2);
            CHECK(in->host_keymap_held("keyboard") == 1 && flags() == 0x4u, "on again");
        }
    }

    // ---- stop gives the keyboard back
    stop();
    run(2);
    CHECK(in->host_keymap_held(nullptr) == 0 && flags() == 0, "stop: hold given back");
    unload();
    run(1);

    std::printf("kb_mock_test: %d passed, %d failed\n", kb_test::g_pass, kb_test::g_fail);
    return kb_test::g_fail ? 1 : 0;
}
