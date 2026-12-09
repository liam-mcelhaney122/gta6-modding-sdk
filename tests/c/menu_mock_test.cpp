// menu_mock_test: gta6mod/menu.hpp driven through the C mock (gta6mod_mock.dll): the real input engine with scripted
// keys, the real draw engine with GDI text, the draw transcript checked line by line. Exit code 0 = all passed.
#include "gta6mod/gta6mod.h"
#include "gta6mod/menu.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...)                                                                                       \
    do {                                                                                                       \
        if (cond) { ++g_pass; }                                                                                \
        else { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } \
    } while (0)

constexpr std::uint32_t VK_F4_ = 0x73, VK_DOWN_ = 0x28, VK_UP_ = 0x26, VK_RIGHT_ = 0x27, VK_ENTER_ = 0x0D, VK_BACK_ = 0x08;

g6::Menu* g_menu = nullptr;
bool g_god = false, g_healed = false, g_spawned = false;
float g_speed = 1.0f;
int g_weather = 0, g_items = 3;
bool g_was_open = false;

void G6_CALL tick(void*) {
    g6::Menu& m = *g_menu;
    g_was_open = m.begin();
    if (!g_was_open) return;
    m.toggle("God mode", g_god, "You take no damage");
    if (m.button("Heal")) g_healed = true;
    m.slider("Speed", g_speed, 0.5f, 3.0f, 0.25f);
    m.choice("Weather", g_weather, { "Sunny", "Rain", "Fog" });
    if (m.submenu("Vehicles", "Spawn and fix vehicles")) {
        if (m.button("Spawn a car")) g_spawned = true;
        for (int i = 0; i < g_items; ++i) m.info("Slot " + std::to_string(i), "empty");
        m.end_submenu();
    }
    m.end();
}

void step(int frames = 1) { for (int i = 0; i < frames; ++i) g6_mock_step(16); }
void tap(std::uint32_t vk) {
    g6_mock_input_set_key(vk, 1);
    step();
    g6_mock_input_set_key(vk, 0);
    step();
}
std::string tr() { return g6_mock_draw_transcript(); }
bool has(const std::string& t, const char* s) { return t.find(s) != std::string::npos; }

}  // namespace

int main() {
    const g6_host_api* host = g6_get_host_api();
    CHECK(host && g6_draw_get(host) && g6_input_get(host), "mock host has draw and input tables");
    g6::Menu menu(host, "Test Trainer");
    g_menu = &menu;
    g6_script_desc d{ sizeof d, "menu_test", tick, nullptr };
    g6_script_id sid = 0;
    CHECK(host->script_register(&d, &sid) == G6_OK, "script registered");

    step(3);
    CHECK(!menu.is_open() && tr().empty(), "closed: nothing drawn");

    // open with F4: the opening tick draws nothing, the next one draws the menu
    g6_mock_input_set_key(VK_F4_, 1);
    step();
    CHECK(menu.is_open() && !g_was_open, "F4 opens the menu (shown from the next tick)");
    g6_mock_input_set_key(VK_F4_, 0);
    step();
    std::string t = tr();
    std::printf("--- first menu frame ---\n%s", t.c_str());
    CHECK(has(t, "rect 80.0 80.0 480.0 84.0 #2F6FB0FF"), "header bar");
    CHECK(has(t, "text \"Test Trainer\""), "title text");
    CHECK(has(t, "text \"MAIN\"") && has(t, "text \"1 / 5\""), "subtitle: page and position");
    CHECK(has(t, "rect 80.0 202.0 480.0 42.0 #F0F0F0EB"), "first row highlighted");
    CHECK(has(t, "text \"God mode\"") && has(t, "text \"Off\"") && has(t, "text \"< 1.00 >\"") && has(t, "text \"< Sunny >\""),
          "rows with values");
    CHECK(has(t, "text \"You take no damage\""), "description of the selected row");

    // toggle with Enter
    tap(VK_ENTER_);
    CHECK(g_god, "Enter on 'God mode' turns it on");
    CHECK(has(tr(), "text \"On\""), "row shows On");

    // down to Heal, Enter
    tap(VK_DOWN_);
    CHECK(has(tr(), "rect 80.0 244.0 480.0 42.0 #F0F0F0EB") && has(tr(), "text \"2 / 5\""), "Down moves the highlight");
    tap(VK_ENTER_);
    CHECK(g_healed, "Enter on 'Heal' fires the button");

    // slider: Right twice
    tap(VK_DOWN_);
    tap(VK_RIGHT_);
    tap(VK_RIGHT_);
    CHECK(g_speed == 1.5f && has(tr(), "text \"< 1.50 >\""), "Right steps the slider (%.2f)", static_cast<double>(g_speed));

    // choice wraps from Fog to Sunny
    tap(VK_DOWN_);
    tap(VK_RIGHT_); tap(VK_RIGHT_); tap(VK_RIGHT_);
    CHECK(g_weather == 0, "choice cycles and wraps (%d)", g_weather);

    // Up from the first row wraps to the last
    for (int i = 0; i < 3; ++i) tap(VK_UP_);
    tap(VK_UP_);
    CHECK(has(tr(), "text \"5 / 5\""), "Up from the first row wraps to the last");

    // into the submenu
    tap(VK_ENTER_);
    t = tr();
    CHECK(has(t, "text \"VEHICLES\"") && has(t, "text \"Spawn a car\"") && !has(t, "text \"God mode\""), "submenu page shown");
    tap(VK_ENTER_);
    CHECK(g_spawned, "button in the submenu");

    // a long page scrolls: 1 + 20 rows, 10 visible
    g_items = 20;
    for (int i = 0; i < 15; ++i) tap(VK_DOWN_);
    t = tr();
    CHECK(has(t, "text \"16 / 21\"") && has(t, "text \"Slot 14\"") && !has(t, "text \"Spawn a car\""), "list scrolls with the selection");
    CHECK(has(t, "\xE2\x96\xB2"), "scroll hint shown");

    // holding Down repeats after the delay
    g6_mock_input_set_key(VK_DOWN_, 1);
    step(40);   // 640 ms
    g6_mock_input_set_key(VK_DOWN_, 0);
    step();
    t = tr();
    CHECK(!has(t, "text \"16 / 21\"") && !has(t, "text \"17 / 21\""), "held Down moved more than one row");

    // back to the main page, selection kept
    tap(VK_BACK_);
    t = tr();
    CHECK(has(t, "text \"MAIN\"") && has(t, "text \"5 / 5\""), "Backspace returns to the main page with its selection");

    // back on the main page closes
    tap(VK_BACK_);
    CHECK(!menu.is_open() && tr().empty(), "Backspace on the main page closes the menu");

    // budget: the menu stays far below the per-frame item budget
    g6_mock_input_set_key(VK_F4_, 1); step(); g6_mock_input_set_key(VK_F4_, 0); step();
    g6_draw_screen s{};
    s.size = sizeof s;
    g6_draw_get(host)->screen(&s);
    CHECK(s.items_left > 140, "menu uses few draw entries (%u left of 200)", s.items_left);

    host->script_unregister(sid);
    std::printf("menu_mock_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
