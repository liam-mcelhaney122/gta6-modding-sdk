// menu_draw_log: the native_menu example (sdk/luau/examples/native_menu, sdk/examples/python/trainer_native_menu.py)
// rebuilt on the C++ gta6mod/menu.hpp and driven like g6_luau_runner drives a Luau mod: per 16 ms tick the scenario
// events due, the tick (outside g6_mock_step, as the Luau host and the Python scheduler run), the draw transcript,
// g6_mock_step, g6mock::end_tick. Its draw log must equal sdk/tests/draw/native_menu.draw.txt, which the Luau run
// (--expect-draw-log) and the Python twin on gta6mod_mock.dll (test_menu.py) are checked against too: the Python and
// Luau menus draw what the C++ menu draws, line for line.
//   menu_draw_log <expected.draw.txt> [--write FILE]      exit code 0 = equal
// The example's natives (god mode, heal, time scale, clock, wanted level) do not change what the menu draws; this
// twin keeps the values only.
#include "gta6mod/gta6mod.h"
#include "gta6mod/menu.hpp"
#include "mock_world.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

g6::Menu* g_menu = nullptr;
bool g_god = false;
float g_time_scale = 1.0f;
int g_clock = 1;   // Noon
int g_max_wanted = 5;

void tick() {
    g6::Menu& menu = *g_menu;
    if (!menu.begin()) return;
    menu.toggle("God mode", g_god, "You take no damage");
    menu.button("Heal", "Back to full health");
    menu.slider("Time scale", g_time_scale, 0.25f, 1.0f, 0.25f);
    menu.choice("Clock", g_clock, { "Morning", "Noon", "Night" });
    if (menu.submenu("Wanted level", "Police settings")) {
        menu.button("Clear wanted level");
        menu.slider("Max wanted level", g_max_wanted, 0, 5);
        menu.end_submenu();
    }
    menu.end();
}

// The scenario of the shared log (sdk/tests/draw/native_menu.draw.txt's header).
const char* const kPresses[] = {
    "KEY_F4@96", "KEY_ENTER@160", "KEY_DOWN@224", "KEY_ENTER@256", "KEY_DOWN@320", "KEY_LEFT@352", "KEY_LEFT@384",
    "KEY_DOWN@448", "KEY_RIGHT@480", "KEY_DOWN@544", "KEY_ENTER@576", "KEY_DOWN@640", "KEY_LEFT@672", "KEY_UP@736",
    "KEY_ENTER@768", "KEY_BACKSPACE@832", "KEY_DOWN@896+600", "KEY_BACKSPACE@1600",
};
constexpr std::uint64_t kRunMs = 1700;

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <expected.draw.txt> [--write FILE]\n", argv[0]);
        return 2;
    }
    const char* write_path = argc >= 4 && !std::strcmp(argv[2], "--write") ? argv[3] : nullptr;
    const g6_host_api* host = g6_get_host_api();
    if (!host || !g6_draw_get(host) || !g6_input_get(host)) { std::fprintf(stderr, "mock host has no draw or input table\n"); return 1; }
    if (!g6mock::install(host)) { std::fprintf(stderr, "mock world: native registration failed\n"); return 1; }
    std::vector<g6mock::Event> events;
    for (const char* spec : kPresses) {
        g6mock::Event ev{};
        std::string err;
        if (!g6mock::parse_event("press", spec, ev, err)) { std::fprintf(stderr, "bad event %s: %s\n", spec, err.c_str()); return 1; }
        events.push_back(ev);
    }
    g6::Menu menu(host, "Native Trainer");
    g_menu = &menu;

    g6mock::UiLog log;
    while (g6mock::now_ms() < kRunMs) {
        const std::uint64_t t = g6mock::now_ms();
        for (const g6mock::Event& ev : events) if (ev.at == t) g6mock::fire(ev);
        tick();
        const std::string tr = g6_mock_draw_transcript();
        if (tr.empty()) log.gap();
        else log.add(t, tr);
        g6_mock_step(16);
        g6mock::end_tick();
    }
    if (write_path) {
        std::FILE* f = std::fopen(write_path, "wb");
        const std::string text = log.text();
        const bool ok = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
        if (f) std::fclose(f);
        if (!ok) { std::fprintf(stderr, "cannot write %s\n", write_path); return 1; }
    }
    const std::string diff = g6mock::compare_ui_log(log.text(), argv[1]);
    std::printf("menu_draw_log: %zu frames; god %d, time scale %.2f, clock %d, max wanted %d\n", log.frames(), g_god ? 1 : 0,
                static_cast<double>(g_time_scale), g_clock, g_max_wanted);
    if (!diff.empty()) { std::fprintf(stderr, "FAIL: draw transcript differs from %s: %s\n", argv[1], diff.c_str()); return 1; }
    std::printf("menu_draw_log: equal to %s\n", argv[1]);
    return 0;
}
