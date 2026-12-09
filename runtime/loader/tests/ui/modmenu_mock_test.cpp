// modmenu_mock_test.exe <g6modmenu.dll> <g6settingsdemo.dll> <sdk folder> [preview folder]
// The Mods menu and the settings demo on the C mock (gta6mod_mock.dll, linked, built with mod settings): both DLLs
// are copied into a fresh <temp>\plugins folder, loaded, and driven with scripted keys. The menu and the demo share
// the demo's settings through g6_settings_api: the menu sets, the demo's subscribe callback follows, the runtime's
// settings core writes settings.user.json. Also the manual transmission example package (its settings.json through
// the menu, visible_if), a package whose settings.json is broken, key capture, the colour page and the controller.
#include "gta6mod/gta6mod.h"

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...)                                                                                       \
    do {                                                                                                       \
        if (cond) { ++g_pass; }                                                                                \
        else { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } \
    } while (0)

constexpr std::uint32_t VK_F5_ = 0x74, VK_DOWN_ = 0x28, VK_RIGHT_ = 0x27, VK_ENTER_ = 0x0D, VK_BACK_ = 0x08;

void step(int n = 1) { for (int i = 0; i < n; ++i) g6_mock_step(16); }
void tap(std::uint32_t vk) { g6_mock_input_set_key(vk, 1); step(); g6_mock_input_set_key(vk, 0); step(); }
std::string tr() { return g6_mock_draw_transcript(); }
bool has(const std::string& t, const char* s) { return t.find(s) != std::string::npos; }

struct Plugin {
    HMODULE m = nullptr;
    void (G6_CALL* unload)(void) = nullptr;
};

bool load(const std::wstring& path, const g6_host_api* host, Plugin& p) {
    p.m = LoadLibraryW(path.c_str());
    if (!p.m) return false;
    auto ld = reinterpret_cast<g6_status (G6_CALL*)(const g6_host_api*)>(reinterpret_cast<void*>(GetProcAddress(p.m, "g6_plugin_load")));
    p.unload = reinterpret_cast<void (G6_CALL*)(void)>(reinterpret_cast<void*>(GetProcAddress(p.m, "g6_plugin_unload")));
    return ld && ld(host) == G6_OK;
}

// A whole file as text ("" when it cannot be read).
std::string file_text(const std::wstring& path) {
    std::string out;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof buf, &got, nullptr) && got) out.append(buf, got);
    CloseHandle(h);
    return out;
}
bool write_file(const std::wstring& path, const std::string& text) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &put, nullptr) && put == text.size();
    CloseHandle(h);
    return ok;
}
std::string utf8(const std::wstring& w) {
    char b[2048];
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, b, sizeof b, nullptr, nullptr);
    return n > 0 ? std::string(b) : std::string();
}

// A dusk-coloured gradient to preview the menu over (the panels are see-through).
std::string g_preview_dir;
std::vector<std::uint8_t> g_backdrop;
void preview(const char* name) {
    if (g_preview_dir.empty()) return;
    if (g_backdrop.empty()) {
        g_backdrop.resize(1920u * 1080u * 4u);
        for (int y = 0; y < 1080; ++y)
            for (int x = 0; x < 1920; ++x) {
                const double t = y / 1079.0, s = x / 1919.0;
                std::uint8_t* p = &g_backdrop[(static_cast<std::size_t>(y) * 1920 + x) * 4];
                p[0] = static_cast<std::uint8_t>(40 + 170 * t + 30 * s);
                p[1] = static_cast<std::uint8_t>(30 + 60 * t);
                p[2] = static_cast<std::uint8_t>(90 + 40 * (1 - t));
                p[3] = 255;
            }
    }
    const std::string path = g_preview_dir + "\\" + name + ".bmp";
    CHECK(g6_mock_draw_save_bmp(path.c_str(), 0, g_backdrop.data()) == G6_OK, "preview %s", path.c_str());
}

// Xbox controller in pad slot 0 (the mock starts with a pad connected there).
void pad(std::uint32_t buttons, float lx = 0.0f, float ly = 0.0f) {
    g6_pad_state st{};
    st.size = sizeof st;
    st.connected = 1;
    st.buttons = buttons;
    st.lx = lx;
    st.ly = ly;
    g6_mock_input_set_pad(0, &st);
}
void pad_tap(std::uint32_t buttons) { pad(buttons); step(); pad(0); step(); }
void stick_tap(float lx, float ly) { pad(0, lx, ly); step(); pad(0); step(); }

int g_glyph_files = 0;   // glyph PNGs found next to g6modmenu.dll

// Image entries of 44 x 44 units: the hint glyphs.
int glyph_entries(const std::string& t) {
    int n = 0;
    for (std::size_t p = 0; (p = t.find("\nimage ", p)) != std::string::npos; ++p)
        if (t.find(" 44.0 44.0 #FFFFFFFF", p) < t.find('\n', p + 1)) ++n;
    return n;
}

std::wstring widen(const char* s) {
    wchar_t b[1024];
    MultiByteToWideChar(CP_ACP, 0, s, -1, b, 1024);
    return b;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) { std::printf("usage: modmenu_mock_test <g6modmenu.dll> <g6settingsdemo.dll> <sdk folder> [preview folder]\n"); return 2; }
    if (argc > 4) g_preview_dir = argv[4];
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = std::wstring(tmp) + L"g6modmenu_test_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    const std::wstring plugins = root + L"plugins\\";
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW(plugins.c_str(), nullptr);
    {   // the glyph folder next to the built g6modmenu.dll, if there is one: plugins\g6modmenu\glyphs\ here
        std::wstring src = widen(argv[1]);
        src = src.substr(0, src.find_last_of(L"\\/") + 1) + L"glyphs\\";
        const std::wstring dst = plugins + L"g6modmenu\\glyphs\\";
        CreateDirectoryW((plugins + L"g6modmenu").c_str(), nullptr);
        CreateDirectoryW(dst.c_str(), nullptr);
        WIN32_FIND_DATAW fd{};
        HANDLE f = FindFirstFileW((src + L"*.png").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do { CopyFileW((src + fd.cFileName).c_str(), (dst + fd.cFileName).c_str(), FALSE); ++g_glyph_files; } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
    }
    CHECK(CopyFileW(widen(argv[1]).c_str(), (plugins + L"g6modmenu.dll").c_str(), FALSE) &&
          CopyFileW(widen(argv[2]).c_str(), (plugins + L"g6settingsdemo.dll").c_str(), FALSE), "plugins copied");
    // the manual transmission example package, as the runtime would find it in packages\manual_transmission
    const std::wstring mt = root + L"packages\\manual_transmission\\";
    const std::wstring mt_src = widen(argv[3]) + L"\\examples\\manual_transmission\\package\\";
    CreateDirectoryW((root + L"packages").c_str(), nullptr);
    CreateDirectoryW(mt.c_str(), nullptr);
    CHECK(CopyFileW((mt_src + L"mod.json").c_str(), (mt + L"mod.json").c_str(), FALSE) &&
          CopyFileW((mt_src + L"settings.json").c_str(), (mt + L"settings.json").c_str(), FALSE), "transmission package copied");
    // a package whose settings.json is broken
    CreateDirectoryW((root + L"packages\\broken").c_str(), nullptr);
    write_file(root + L"packages\\broken\\settings.json", "{ \"settings\": [ oops ] }");

    const g6_host_api* host = g6_get_host_api();
    const g6_settings_api* S = g6_settings_get(host);
    CHECK(S != nullptr, "the mock has the settings API (built with G6_MOCK_SETTINGS)");
    if (!S) { std::printf("modmenu_mock_test: %d passed, %d failed\n", g_pass, g_fail + 1); return 1; }
    Plugin demo, menu;
    CHECK(load(plugins + L"g6settingsdemo.dll", host, demo), "demo loads");
    const std::wstring demo_dir = plugins + L"g6settingsdemo\\";
    const std::wstring user = demo_dir + L"settings.user.json";
    CHECK(GetFileAttributesW((demo_dir + L"settings.json").c_str()) != INVALID_FILE_ATTRIBUTES &&
          GetFileAttributesW((demo_dir + L"mod.json").c_str()) != INVALID_FILE_ATTRIBUTES, "the demo wrote its package files on first load");
    CHECK(S->package_count() == 1, "the demo opened its package (open_self): %u package(s)", S->package_count());
    g6_settings ds = nullptr, ms = nullptr, bs = nullptr;
    CHECK(S->open_dir(utf8(demo_dir).c_str(), &ds) == G6_OK && ds, "the demo's package by folder: the same settings");
    CHECK(S->open_dir(utf8(mt).c_str(), &ms) == G6_OK && ms && S->package_count() == 2, "transmission package opened");
    CHECK(S->open_dir(utf8(root + L"packages\\broken\\").c_str(), &bs) != G6_OK && !bs, "a broken settings.json is refused");
    auto get_b = [&](g6_settings s, const char* k) { std::int32_t v = -1; S->get_bool(s, k, &v); return v; };
    auto get_i = [&](g6_settings s, const char* k) { std::int32_t v = -1; S->get_int(s, k, &v); return v; };
    auto get_f = [&](g6_settings s, const char* k) { double v = -1; S->get_float(s, k, &v); return v; };
    auto get_t = [&](g6_settings s, const char* k) { char b[128] = {}; size_t n = 0; S->get_text(s, k, b, sizeof b, &n); return std::string(b, n); };
    CHECK(get_b(ds, "show_panel") == 1 && get_t(ds, "position") == "top_right" && get_f(ds, "scale") == 1.0 && get_i(ds, "lines") == 3 &&
          get_t(ds, "toggle_key") == "F7" && get_t(ds, "accent") == "#E8457A", "the demo's defaults");
    CHECK(load(plugins + L"g6modmenu.dll", host, menu), "Mods menu loads");

    step(2);
    std::string t = tr();
    CHECK(has(t, "text \"SETTINGS DEMO\"") && has(t, "text \"Example line 3\"") && !has(t, "text \"Example line 4\""),
          "the demo panel is drawn with 3 lines");
    CHECK(!has(t, "text \"MODS\""), "menu closed at start");

    // open with F5: native theme
    g6_mock_input_set_key(VK_F5_, 1); step(); g6_mock_input_set_key(VK_F5_, 0); step();
    t = tr();
    std::printf("--- Mods menu, main page ---\n%s", t.c_str());
    preview("modmenu_main");
    CHECK(has(t, "text \"MODS\"") && has(t, "text \"GTA6MOD\"") && has(t, "text \"INSTALLED MODS\""), "title, subtitle, section");
    CHECK(has(t, "text \"Settings Demo\"") && has(t, "text \"Manual Transmission\"") && !has(t, "broken"),
          "one page per package the settings API knows");
    CHECK(has(t, "text \"1 / 3\""), "position counts selectable rows only (2 mods + About)");
    CHECK(t.find("text \"Settings Demo\"") < t.find("text \"Manual Transmission\""), "in the order the packages were opened");

    tap(VK_ENTER_);   // Settings Demo
    t = tr();
    std::printf("--- Settings Demo page ---\n%s", t.c_str());
    preview("modmenu_settings_demo");
    CHECK(has(t, "text \"Show panel\"") && has(t, "text \"Accent colour\"") && has(t, "text \"Reset to defaults\"") &&
          has(t, "text \"Size (x)\"") && has(t, "text \"Hide / show key\"") && has(t, "text \"F7\""), "the demo's rows");
    CHECK(has(t, "text \"PANEL\"") && has(t, "text \"CONTENT\"") && has(t, "text \"THIS MOD\""), "group headings");
    CHECK(has(t, "text \"1 / 8\""), "eight rows that can be selected");

    // toggle "Show panel" off: the demo follows on the next tick (subscribe), the file is saved after the delay
    tap(VK_ENTER_);
    CHECK(get_b(ds, "show_panel") == 0, "toggle reached the settings API");
    step(2);
    t = tr();
    CHECK(!has(t, "text \"Example line 1\""), "the demo hid its panel (change event)");
    step(40);
    CHECK(has(file_text(user), "\"show_panel\": false"), "toggle saved to settings.user.json (%s)", file_text(user).c_str());
    tap(VK_ENTER_);   // back on
    step(2);
    CHECK(has(tr(), "text \"Example line 1\""), "the panel is back");

    // Position: Right -> "Top left"
    tap(VK_DOWN_);
    tap(VK_RIGHT_);
    step(30);
    CHECK(get_t(ds, "position") == "top_left" && has(file_text(user), "\"position\": \"top_left\"") &&
          !has(file_text(user), "show_panel"), "choice saved as its value; a value back at its default is not kept (%s)",
          file_text(user).c_str());
    CHECK(has(tr(), "Top left"), "the row shows the option's label");

    // Size: Right twice -> 1.2
    tap(VK_DOWN_);
    tap(VK_RIGHT_);
    tap(VK_RIGHT_);
    step(30);
    CHECK(get_f(ds, "scale") == 1.2 && has(file_text(user), "\"scale\": 1.2"), "slider saved on its step (%.17g; %s)", get_f(ds, "scale"),
          file_text(user).c_str());

    // Accent colour: its own page of sliders; Red 232 -> 237
    tap(VK_DOWN_);
    tap(VK_ENTER_);
    t = tr();
    CHECK(has(t, "text \"Red\"") && has(t, "text \"Green\"") && has(t, "text \"Blue\"") && !has(t, "text \"Opacity\""), "colour page: R G B");
    tap(VK_RIGHT_);
    std::uint32_t rgba = 0;
    CHECK(S->get_color(ds, "accent", &rgba) == G6_OK && rgba == 0xED457AFFu, "colour set through the API (%08X)", rgba);
    step(2);
    CHECK(has(tr(), "#ED457AFF"), "the demo draws with the new accent");
    tap(VK_BACK_);

    // Down skips the "Content" heading onto "Show game time"
    tap(VK_DOWN_);
    tap(VK_ENTER_);
    CHECK(get_b(ds, "show_clock") == 0, "Down skipped the heading (show_clock %d)", get_b(ds, "show_clock"));

    // Lines: Right -> 4; the demo shows 4 lines
    tap(VK_DOWN_);
    tap(VK_RIGHT_);
    step(3);
    CHECK(get_i(ds, "lines") == 4 && has(tr(), "text \"Example line 4\""), "int slider; the demo shows 4 lines");

    // Hide / show key: Enter, then the new key
    tap(VK_DOWN_);
    tap(VK_ENTER_);
    step();
    t = tr();
    CHECK(has(t, "text \"Press a key for Hide / show key\"") && !has(t, "text \"MODS\""), "key capture panel");
    tap(0x48);        // H
    step(2);
    t = tr();
    CHECK(get_t(ds, "toggle_key") == "H" && has(t, "text \"MODS\"") && has(t, "text \"H\""), "key bound (%s); menu back", get_t(ds, "toggle_key").c_str());
    tap(0x48);        // the demo's own key now hides the panel, through the same settings
    step(2);
    CHECK(get_b(ds, "show_panel") == 0 && !has(tr(), "text \"Example line 1\""), "the new key hides the panel");
    tap(0x48);
    step(2);
    CHECK(get_b(ds, "show_panel") == 1, "and shows it again");
    tap(VK_ENTER_);   // capture again, Esc cancels
    step();
    tap(0x1B);
    step(2);
    CHECK(get_t(ds, "toggle_key") == "H" && has(tr(), "text \"MODS\""), "Esc leaves the key alone (%s)", get_t(ds, "toggle_key").c_str());

    // Reset to defaults
    tap(VK_DOWN_);
    tap(VK_ENTER_);
    step(30);
    CHECK(get_b(ds, "show_clock") == 1 && get_i(ds, "lines") == 3 && get_f(ds, "scale") == 1.0 && get_t(ds, "position") == "top_right" &&
          get_t(ds, "toggle_key") == "F7" && get_t(ds, "accent") == "#E8457A", "Reset to defaults");
    CHECK(!has(file_text(user), "scale") && !has(file_text(user), "lines") && has(file_text(user), "\"values\""),
          "the saved file holds no changed value (%s)", file_text(user).c_str());

    // the manual transmission package: its settings.json through the same menu
    tap(VK_BACK_);
    tap(VK_DOWN_);
    tap(VK_ENTER_);
    t = tr();
    std::printf("--- Manual Transmission page ---\n%s", t.c_str());
    preview("modmenu_manual_transmission");
    CHECK(has(t, "text \"Gearbox mode\"") && has(t, "  Manual  ") && has(t, "text \"Shift time (ms)\"") && has(t, "text \"GEARBOX\"") &&
          has(t, "text \"CONTROLS\"") && has(t, "text \"Shift up\"") && has(t, "text \"Shift down\"") && has(t, "text \"Gauge size\""), "transmission rows");
    CHECK(!has(t, "text \"Clutch\"") && !has(t, "text \"Engine can stall\""), "clutch rows hidden in Manual mode");
    tap(VK_RIGHT_);   // Gearbox mode -> Manual with clutch
    step();
    t = tr();
    CHECK(get_t(ms, "mode") == "manual_clutch" && has(t, "text \"Clutch\"") && has(t, "text \"Engine can stall\""),
          "mode %s; the clutch rows appear", get_t(ms, "mode").c_str());
    tap(VK_DOWN_);    // Shift time
    tap(VK_RIGHT_);
    step(30);
    CHECK(get_i(ms, "shift_time_ms") == 190 && has(file_text(mt + L"settings.user.json"), "\"mode\": \"manual_clutch\"") &&
          has(file_text(mt + L"settings.user.json"), "\"shift_time_ms\": 190"), "transmission settings saved (%s)",
          file_text(mt + L"settings.user.json").c_str());

    // a keybind setting (a key and an Xbox button): its own page; each half is captured on its own
    std::uint32_t bvk = 0, bbtn = 0;
    CHECK(S->get_keybind(ms, "shift_up", &bvk, &bbtn) == G6_OK && bvk == 0x45 && bbtn == G6_PAD_B && get_t(ms, "shift_up") == "E/B",
          "shift_up default: E and B (%s)", get_t(ms, "shift_up").c_str());
    tap(VK_DOWN_);    // Rev matching
    tap(VK_DOWN_);    // Engine can stall
    tap(VK_DOWN_);    // Shift up
    t = tr();
    CHECK(has(t, "Key E, Xbox button B"), "the keybind row's description names both halves");
    tap(VK_ENTER_);
    t = tr();
    std::printf("--- Shift up page ---\n%s", t.c_str());
    preview("modmenu_keybind");
    CHECK(has(t, "SHIFT UP\"") && has(t, "text \"Key\"") && has(t, "text \"E\"") && has(t, "text \"Xbox button\"") && has(t, "text \"B\"") &&
          has(t, "text \"No key\"") && has(t, "text \"No Xbox button\""), "keybind page: key, button and the two clear rows");
    tap(VK_DOWN_);    // Xbox button
    tap(VK_ENTER_);
    step();
    CHECK(has(tr(), "text \"Press an Xbox button for Shift up\""), "button capture panel");
    tap(0x52);        // a key is not a button: nothing changes
    step();
    CHECK(get_t(ms, "shift_up") == "E/B" && has(tr(), "text \"Press an Xbox button for Shift up\""), "a key does not end a button capture");
    pad_tap(G6_PAD_Y);
    step(2);
    CHECK(S->get_keybind(ms, "shift_up", &bvk, &bbtn) == G6_OK && bvk == 0x45 && bbtn == G6_PAD_Y && has(tr(), "text \"Y\""),
          "button half set from the pad (%s); the key half is kept", get_t(ms, "shift_up").c_str());
    g6_mock_input_set_key(0x26, 1); step(); g6_mock_input_set_key(0x26, 0); step();   // Up: Key
    tap(VK_ENTER_);
    step();
    CHECK(has(tr(), "text \"Press a key for Shift up\""), "key capture panel");
    tap(0x52);        // R
    step(2);
    CHECK(get_t(ms, "shift_up") == "R/Y", "key half set (%s)", get_t(ms, "shift_up").c_str());
    tap(VK_DOWN_);    // Xbox button
    tap(VK_DOWN_);    // No key
    tap(VK_DOWN_);    // No Xbox button
    tap(VK_ENTER_);
    step(30);
    CHECK(get_t(ms, "shift_up") == "R/NONE" && has(file_text(mt + L"settings.user.json"), "\"shift_up\": { \"key\": \"R\", \"button\": \"NONE\" }"),
          "button cleared and saved (%s; %s)", get_t(ms, "shift_up").c_str(), file_text(mt + L"settings.user.json").c_str());
    CHECK(!has(tr(), "text \"No key\""), "the last half cannot be cleared (allow_none is not set)");
    CHECK(S->set_keybind(ms, "shift_up", 0, 0) == G6_E_INVALID_ARG && S->set_keybind(ms, "shift_up", 0x45, 0x40000u) == G6_E_INVALID_ARG &&
          S->set_text(ms, "shift_up", "E/B") == G6_OK && get_t(ms, "shift_up") == "E/B", "empty and unknown binds refused; text form accepted");
    tap(VK_BACK_);    // back on the mod's page, at Shift up
    for (int i = 0; i < 3; ++i) { g6_mock_input_set_key(0x26, 1); step(); g6_mock_input_set_key(0x26, 0); step(); }   // up to Shift time

    // a change still pending when the menu closes is written at once
    tap(VK_RIGHT_);   // 200
    tap(VK_BACK_);
    tap(VK_BACK_);    // closed within the save delay
    step();
    CHECK(!has(tr(), "text \"MODS\""), "Backspace on the main page closes");
    CHECK(has(file_text(mt + L"settings.user.json"), "\"shift_time_ms\": 200"), "saved on close");

    // ---- Xbox controller only: RB + D-pad right opens, D-pad / left stick move and change, A selects, B goes back
    pad(G6_PAD_RB);                   // hold RB, then press D-pad right
    step();
    pad(G6_PAD_RB | G6_PAD_RIGHT);
    step();
    pad(0);
    step();
    t = tr();
    CHECK(has(t, "text \"MODS\""), "RB + D-pad right opens the Mods menu");
    if (g_glyph_files >= 12) CHECK(glyph_entries(t) == 4 && has(t, "text \"SELECT\"") && has(t, "text \"CLOSE\""),
                                   "opened with the pad: four glyph images in the hints (%d)", glyph_entries(t));
    else CHECK(has(t, "#107C10FF") && has(t, "text \"SELECT\"") && has(t, "text \"CLOSE\""),
               "opened with the pad: hints show Xbox badges (A green)");
    pad_tap(G6_PAD_A);                // into its page
    CHECK(has(tr(), "text \"Show panel\""), "A opens the mod's page");
    preview("modmenu_pad");
    pad_tap(G6_PAD_A);                // Show panel off
    stick_tap(0.0f, -0.9f);           // left stick down: Position
    stick_tap(0.9f, 0.0f);            // left stick right: Top left
    pad_tap(G6_PAD_DOWN);             // Size
    pad_tap(G6_PAD_RIGHT);            // 1.1
    step(30);
    CHECK(get_b(ds, "show_panel") == 0 && get_t(ds, "position") == "top_left" && get_f(ds, "scale") == 1.1,
          "pad edits (panel %d, position %s, scale %.17g)", get_b(ds, "show_panel"), get_t(ds, "position").c_str(), get_f(ds, "scale"));
    CHECK(has(file_text(user), "\"scale\": 1.1"), "pad edits saved (%s)", file_text(user).c_str());
    // holding the stick down repeats
    pad(0, 0.0f, -0.9f);
    step(40);
    pad(0);
    step();
    CHECK(!has(tr(), "text \"3 / 7\"") && !has(tr(), "text \"4 / 7\""), "held stick moves several rows");
    pad_tap(G6_PAD_B);
    pad_tap(G6_PAD_B);
    CHECK(!has(tr(), "text \"MODS\""), "B, B closes the menu");
    // the keyboard brings the keyboard hints back
    g6_mock_input_set_key(VK_F5_, 1); step(); g6_mock_input_set_key(VK_F5_, 0); step();
    t = tr();
    if (g_glyph_files >= 12) CHECK(glyph_entries(t) == 4 && !has(t, "#107C10FF"), "opened with the keyboard: keyboard glyphs");
    else CHECK(has(t, "text \"ENTER  SELECT") && !has(t, "#107C10FF"), "opened with the keyboard: key hints");
    tap(VK_BACK_);

    if (menu.unload) menu.unload();
    if (demo.unload) demo.unload();
    FreeLibrary(menu.m);
    FreeLibrary(demo.m);
    std::error_code ec;
    std::filesystem::remove_all(root, ec);   // the temporary plugins and packages folders
    std::printf("modmenu_mock_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
