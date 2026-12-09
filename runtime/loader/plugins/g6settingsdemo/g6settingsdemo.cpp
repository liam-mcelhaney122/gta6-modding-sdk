// g6settingsdemo.dll: a small test mod for the settings API (gta6mod/settings.hpp) and the Mods menu (g6modmenu).
//
// A loose plugin: plugins\g6settingsdemo.dll keeps its package files in plugins\g6settingsdemo\ (mod.json and
// settings.json; sdk/docs/mod_package.md). On first load it writes those two files when they are missing, then opens
// its settings with g6::Settings::open_self and draws a small panel that follows them. Open the Mods menu (F5), pick
// "Settings Demo" and change something: the menu calls set_* on the same settings, this mod's subscribe callback runs
// on the next tick and the panel changes. The player's values are kept in settings.user.json by the runtime.
#include "gta6mod/draw.hpp"
#include "gta6mod/gta6mod.h"
#include "gta6mod/settings.hpp"

#include "../common/g6_module_path.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string>

namespace {

constexpr const char* kModJson = R"json({
  "format": 1,
  "id": "g6settingsdemo",
  "name": "Settings Demo",
  "version": "0.2.0",
  "description": "A test mod: a panel that follows its settings.",
  "requires": { "api": { "major": 0, "minor": 8 } }
}
)json";

// What this mod's settings are (the mod author's file; the player's values go to settings.user.json).
constexpr const char* kSettingsJson = R"json({
  "format": 1,
  "groups": [
    { "id": "panel", "label": "Panel" },
    { "id": "content", "label": "Content" }
  ],
  "settings": [
    { "key": "show_panel", "type": "bool", "label": "Show panel", "description": "The demo panel on screen",
      "group": "panel", "default": true },
    { "key": "position", "type": "enum", "label": "Position", "description": "Which corner the panel sits in",
      "group": "panel", "default": "top_right",
      "options": [ { "value": "top_right", "label": "Top right" }, { "value": "top_left", "label": "Top left" },
                   { "value": "bottom_right", "label": "Bottom right" }, { "value": "bottom_left", "label": "Bottom left" } ] },
    { "key": "scale", "type": "float", "label": "Size", "description": "Panel size", "group": "panel",
      "default": 1.0, "min": 0.6, "max": 1.6, "step": 0.1, "decimals": 1, "unit": "x" },
    { "key": "accent", "type": "color", "label": "Accent colour", "group": "panel", "default": "#E8457A" },
    { "key": "show_clock", "type": "bool", "label": "Show game time", "group": "content", "default": true },
    { "key": "lines", "type": "int", "label": "Lines", "description": "How many example lines to show",
      "group": "content", "default": 3, "min": 1, "max": 6, "step": 1 },
    { "key": "toggle_key", "type": "key", "label": "Hide / show key", "description": "Press it to hide or show the panel",
      "group": "content", "default": "F7", "allow_none": true }
  ]
}
)json";

const g6_host_api* g_api = nullptr;
const g6_input_api* g_in = nullptr;
g6_script_id g_script = 0;
g6::draw::Draw g_draw;
g6::Settings g_cfg;
std::uint32_t g_sub = 0;
bool g_key_was_down = false;

// The settings, as this mod uses them (read at load and again whenever one changes).
struct Values {
    bool show_panel = true;
    std::string position = "top_right";
    float scale = 1.0f;
    std::uint32_t accent = 0xE8457AFFu;
    bool show_clock = true;
    int lines = 3;
    std::uint32_t toggle_key = 0x76;   // F7
} g_val;

void log(g6_log_level lvl, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_api) g_api->log(lvl, "settingsdemo", buf);
}

// Without settings (an older runtime, a missing file) every getter gives the fallback, so the panel still works.
void read_values() {
    Values n;
    n.show_panel = g_cfg.get_bool("show_panel", n.show_panel);
    n.position = g_cfg.get_text("position", n.position.c_str());
    n.scale = std::clamp(static_cast<float>(g_cfg.get_float("scale", n.scale)), 0.6f, 1.6f);
    n.accent = g_cfg.get_color("accent", n.accent);
    n.show_clock = g_cfg.get_bool("show_clock", n.show_clock);
    n.lines = std::clamp(static_cast<int>(g_cfg.get_int("lines", n.lines)), 1, 6);
    n.toggle_key = g_cfg.get_key("toggle_key", n.toggle_key);
    g_val = n;
}

// Script thread, the tick after a value changed.
void G6_CALL on_setting(g6_settings, const char* key, void*) {
    read_values();
    log(G6_LOG_INFO, "setting '%s' changed: panel %s, %s, size %.1f, accent #%08X, clock %s, %d line(s)", key ? key : "?",
        g_val.show_panel ? "on" : "off", g_val.position.c_str(), static_cast<double>(g_val.scale), g_val.accent,
        g_val.show_clock ? "on" : "off", g_val.lines);
}

void draw_panel() {
    using namespace g6::draw;
    const float k = g_val.scale;
    const float w = 360.0f * k, row = 34.0f * k, head = 56.0f * k, pad = 18.0f * k;
    const int lines = g_val.lines + (g_val.show_clock ? 1 : 0);
    const float h = head + row * static_cast<float>(lines) + pad * 0.6f;
    const bool right = g_val.position.find("right") != std::string::npos;
    const bool bottom = g_val.position.find("bottom") != std::string::npos;
    const float x = right ? 1920.0f - 64.0f - w : 64.0f;
    const float y = bottom ? 1080.0f - 64.0f - h : 64.0f;
    const Color accent(static_cast<std::uint8_t>(g_val.accent >> 24), static_cast<std::uint8_t>(g_val.accent >> 16),
                       static_cast<std::uint8_t>(g_val.accent >> 8), static_cast<std::uint8_t>(g_val.accent));
    const TextStyle title{ .size = 26 * k, .font = "Bahnschrift", .bold = true, .shadow = true };
    const TextStyle text{ .size = 22 * k, .font = "Bahnschrift" };
    TextStyle value = text;
    value.align = Align::right;

    g_draw.rect(x, y, w, 4 * k, accent);
    g_draw.rect(x, y + 4 * k, w, h - 4 * k, Color(0, 0, 0, 170));
    g_draw.text("SETTINGS DEMO", x + pad, y + 16 * k, white, title);
    float ly = y + head;
    if (g_val.show_clock) {
        char t[48];
        const std::uint64_t ms = g_api->game_time_ms ? g_api->game_time_ms() : 0;
        std::snprintf(t, sizeof t, "%llu:%02llu", static_cast<unsigned long long>(ms / 60000), static_cast<unsigned long long>(ms / 1000 % 60));
        g_draw.text("Game time", x + pad, ly, Color(200, 200, 205), text);
        g_draw.text(t, x + w - pad, ly, white, value);   // whole seconds: one new text image a second
        ly += row;
    }
    for (int i = 1; i <= g_val.lines; ++i) {
        g_draw.text("Example line " + std::to_string(i), x + pad, ly, Color(200, 200, 205), text);
        g_draw.rect(x + w - pad - 10 * k, ly + 8 * k, 10 * k, 10 * k, accent);
        ly += row;
    }
}

void G6_CALL tick(void*) {
    // The hide / show key writes the setting itself, so the menu's row and the saved file follow it.
    const bool down = g_in && g_val.toggle_key && g_in->key_down(g_val.toggle_key) != 0;
    if (down && !g_key_was_down && g_cfg.valid()) {
        if (g_cfg.set_bool("show_panel", !g_val.show_panel) == G6_OK) g_cfg.save();
    }
    g_key_was_down = down;
    if (g_val.show_panel) draw_panel();
}

}  // namespace

extern "C" {

__declspec(dllexport) const g6_plugin_info* G6_CALL g6_plugin_query(void) {
    static const g6_plugin_info info = { sizeof(g6_plugin_info), "settingsdemo", "0.2.0", G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR };
    return &info;
}

__declspec(dllexport) g6_status G6_CALL g6_plugin_load(const g6_host_api* api) {
    if (!api || api->version_major != G6_API_VERSION_MAJOR) return G6_E_UNSUPPORTED_BUILD;
    g_api = api;
    g_in = g6_input_get(api);
    g_draw = g6::draw::Draw(api);
    // first run: the package files of this loose plugin (never overwritten)
    const void* self = reinterpret_cast<const void*>(&tick);
    const std::wstring folder = g6path::module_dir(self) + g6path::module_stem(self) + L"\\";
    CreateDirectoryW(folder.c_str(), nullptr);
    if (g6path::write_new_file(folder + L"mod.json", kModJson)) log(G6_LOG_INFO, "wrote %smod.json", g6path::narrow(folder).c_str());
    if (g6path::write_new_file(folder + L"settings.json", kSettingsJson)) log(G6_LOG_INFO, "wrote %ssettings.json", g6path::narrow(folder).c_str());

    g_cfg = g6::Settings::open_self(api);
    if (!g_cfg.valid()) log(G6_LOG_WARN, "no settings (needs host API 0.8 and plugins\\g6settingsdemo\\settings.json): built-in values used");
    read_values();
    if (g_cfg.valid() && g_cfg.subscribe(on_setting, nullptr, &g_sub) != G6_OK) log(G6_LOG_WARN, "subscribe failed: changes need a restart");
    const g6_script_desc d{ sizeof(g6_script_desc), "settingsdemo", tick, nullptr };
    return api->script_register(&d, &g_script);
}

__declspec(dllexport) void G6_CALL g6_plugin_unload(void) {
    if (g_sub) g_cfg.unsubscribe(g_sub);
    g_sub = 0;
    if (g_api && g_script) g_api->script_unregister(g_script);
    g_script = 0;
    g_cfg = g6::Settings();
    g_draw = g6::draw::Draw();
    g_in = nullptr;
    g_api = nullptr;
}

}  // extern "C"
