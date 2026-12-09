// g6modmenu.dll: the in-game Mods menu. Press F5 (or RB + D-pad right).
//
// One page per mod package the runtime's settings API knows (g6_settings_api, host API 0.8: every packages\<mod>
// folder and every loaded plugin's package; sdk/docs/mod_package.md sections 4 and 6). A page has one row per
// setting of the package's settings.json, under its group headings:
//   bool -> toggle, int / float -> slider, enum -> choice, key -> "press a key", color -> a page of R G B (A) sliders,
//   keybind -> a page with its key and its Xbox button ("press a key" / "press a button"),
//   string -> shown only (this menu has no text entry).
// A change goes to the mod at once through the API (set_*: the mod's subscribe callback runs on the next tick) and is
// saved to the package's settings.user.json shortly after the last change and when the menu closes (save()).
// This menu reads and writes no settings file itself.
//
// Drawn by the game itself (gta6mod/menu.hpp, native theme). Button glyphs in the hints: Kenney's Input Prompts (CC0),
// loaded from plugins\g6modmenu\glyphs\.
#include "gta6mod/gta6mod.h"
#include "gta6mod/menu.hpp"

#include "../common/g6_module_path.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr std::uint64_t kSaveDelayMs = 400;     // save a package this long after its last change
constexpr std::uint32_t kMaxMods = 64, kMaxSettings = 256;
constexpr std::uint32_t kVkEscape = 0x1B, kVkDelete = 0x2E;
constexpr std::uint64_t kCaptureTimeoutMs = 8000;   // "press a key / button" gives up after this long

const g6_host_api* g_api = nullptr;
const g6_settings_api* g_set = nullptr;   // NULL on a runtime older than API 0.8 (or a mock built without settings)
const g6_input_api* g_in = nullptr;
g6_script_id g_script = 0;
g6::Menu g_menu;

// What the menu remembers about a package between ticks (the values themselves live in the runtime).
struct Pending {
    g6_settings s = nullptr;
    std::uint64_t changed_ms = 0;
    bool refused_logged = false;
};
std::vector<Pending> g_pending;

// "Press a key" / "press a button" for a key or keybind setting. While it runs the menu's own controls are not read.
struct Capture {
    enum class Phase { off, wait_release, listen, wait_done } phase = Phase::off;
    enum class Want { key, bind_key, bind_button } want = Want::key;   // a key setting; one half of a keybind
    g6_settings s = nullptr;
    std::string key, label;
    bool allow_none = false;
    std::uint64_t started_ms = 0;
} g_cap;

void log(g6_log_level lvl, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_api) g_api->log(lvl, "modmenu", buf);
}

std::uint64_t now_ms() { return g_api && g_api->game_time_ms ? g_api->game_time_ms() : GetTickCount64(); }

Pending& pending_of(g6_settings s) {
    for (Pending& p : g_pending) if (p.s == s) return p;
    g_pending.push_back(Pending{ s, 0, false });
    return g_pending.back();
}

// After a set_*: remember the change time (for the delayed save), or log a refusal once per package.
void wrote(g6_settings s, const char* key, g6_status st) {
    Pending& p = pending_of(s);
    if (st == G6_OK) { p.changed_ms = now_ms(); return; }
    if (!p.refused_logged) {
        p.refused_logged = true;
        log(G6_LOG_WARN, "setting '%s' refused the menu's value (status %d); logged once per mod", key, static_cast<int>(st));
    }
}

std::string text_of(g6_settings s, const char* key) {
    char buf[1100];
    size_t len = 0;
    return g_set->get_text(s, key, buf, sizeof buf, &len) == G6_OK ? std::string(buf, len) : std::string();
}

// The Xbox button that is down now on any pad, as a keybind button code (a G6_PAD_* bit, G6_KEYBIND_LT / _RT); 0 = none.
std::uint32_t first_button_down() {
    if (!g_in) return 0;
    g6_pad_state p{};
    p.size = sizeof p;
    if (g_in->pad_state(G6_PAD_ANY, &p) != G6_OK || !p.connected) return 0;
    static constexpr std::uint32_t kOrder[] = { G6_PAD_A, G6_PAD_B, G6_PAD_X, G6_PAD_Y, G6_PAD_LB, G6_PAD_RB, G6_PAD_LS, G6_PAD_RS,
                                                G6_PAD_BACK, G6_PAD_START, G6_PAD_UP, G6_PAD_DOWN, G6_PAD_LEFT, G6_PAD_RIGHT };
    for (std::uint32_t b : kOrder)
        if (p.buttons & b) return b;
    if (p.lt > 0.5f) return G6_KEYBIND_LT;
    if (p.rt > 0.5f) return G6_KEYBIND_RT;
    return 0;
}

bool any_key_down() {
    if (!g_in) return false;
    for (std::uint32_t vk = 0x08; vk <= 0xFE; ++vk)
        if (g_in->key_down(vk)) return true;
    return false;
}
bool any_input_down() { return any_key_down() || first_button_down() != 0; }

// "E" and "B" of a keybind setting ("NONE" for an empty half).
void bind_names(g6_settings s, const char* key, std::string& key_name, std::string& button_name) {
    const std::string t = text_of(s, key);   // "<key>/<button>"
    const std::size_t cut = t.find('/');
    key_name = cut == std::string::npos ? t : t.substr(0, cut);
    button_name = cut == std::string::npos ? std::string("NONE") : t.substr(cut + 1);
}

// The key that is down now, preferring left/right modifiers over the generic ones; 0 = none.
std::uint32_t first_key_down() {
    if (!g_in) return 0;
    for (std::uint32_t vk = 0xA0; vk <= 0xA5; ++vk)
        if (g_in->key_down(vk)) return vk;
    for (std::uint32_t vk = 0x08; vk <= 0xFE; ++vk) {
        if (vk >= 0x10 && vk <= 0x12) continue;   // SHIFT / CONTROL / MENU: reported as their left or right key above
        if (g_in->key_down(vk)) return vk;
    }
    return 0;
}

void start_capture(g6_settings s, const g6_setting_desc& d, Capture::Want want) {
    g_cap = Capture{};
    g_cap.phase = Capture::Phase::wait_release;
    g_cap.want = want;
    g_cap.s = s;
    g_cap.key = d.key;
    g_cap.label = d.label;
    g_cap.allow_none = (d.flags & G6_SETTING_ALLOW_NONE) != 0;
    g_cap.started_ms = now_ms();
}

// One tick of "press a key" / "press a button". Draws its own small panel; the menu is drawn again when it is over.
void capture_tick() {
    using namespace g6::draw;
    const bool button = g_cap.want == Capture::Want::bind_button;
    const Draw d(g_api);
    const float w = 760.0f, h = 150.0f, x = (1920.0f - w) * 0.5f, y = (1080.0f - h) * 0.5f;
    d.rect(x, y, w, h, Color(0, 0, 0, 215));
    d.rect(x, y, w, 4.0f, Color::hex(0xE8457A));
    const TextStyle title{ .size = 30, .font = "Bahnschrift", .bold = true };
    const TextStyle hint{ .size = 22, .font = "Bahnschrift" };
    d.text((button ? "Press an Xbox button for " : "Press a key for ") + g_cap.label, x + 24.0f, y + 26.0f, white, title);
    d.text(button ? "Esc cancels (or wait a few seconds)."
                  : g_cap.want == Capture::Want::key && g_cap.allow_none ? "Esc cancels.  Delete sets no key." : "Esc cancels.",
           x + 24.0f, y + 88.0f, Color(200, 200, 205), hint);

    switch (g_cap.phase) {
    case Capture::Phase::wait_release:   // the key or button that chose the row is still down
        if (!any_input_down()) g_cap.phase = Capture::Phase::listen;
        break;
    case Capture::Phase::listen: {
        const std::uint32_t vk = first_key_down();
        const std::uint32_t pad = button ? first_button_down() : 0u;
        if (vk == kVkEscape || now_ms() - g_cap.started_ms >= kCaptureTimeoutMs) {
            log(G6_LOG_INFO, "%s: not changed", g_cap.key.c_str());
            g_cap.phase = Capture::Phase::wait_done;
            break;
        }
        g6_status st = G6_OK;
        if (g_cap.want == Capture::Want::key) {
            if (!vk) break;
            st = g_set->set_key(g_cap.s, g_cap.key.c_str(), (vk == kVkDelete && g_cap.allow_none) ? 0u : vk);
        } else {
            std::uint32_t cur_vk = 0, cur_button = 0;
            if (g_set->get_keybind(g_cap.s, g_cap.key.c_str(), &cur_vk, &cur_button) != G6_OK) { g_cap.phase = Capture::Phase::wait_done; break; }
            if (button) { if (!pad) break; cur_button = pad; }
            else { if (!vk) break; cur_vk = vk; }
            st = g_set->set_keybind(g_cap.s, g_cap.key.c_str(), cur_vk, cur_button);
        }
        wrote(g_cap.s, g_cap.key.c_str(), st);
        if (st == G6_OK) log(G6_LOG_INFO, "%s: set to %s", g_cap.key.c_str(), text_of(g_cap.s, g_cap.key.c_str()).c_str());
        g_cap.phase = Capture::Phase::wait_done;
        break;
    }
    case Capture::Phase::wait_done:      // do not hand the menu a key or button that is still held
        if (!any_input_down()) g_cap = Capture{};
        break;
    case Capture::Phase::off:
        break;
    }
}

// A keybind setting: a page with its two halves.
void keybind_rows(g6_settings s, const g6_setting_desc& d) {
    std::uint32_t vk = 0, button = 0;
    if (g_set->get_keybind(s, d.key, &vk, &button) != G6_OK) { g_menu.info(d.label, "?"); return; }
    std::string key_name, button_name;
    bind_names(s, d.key, key_name, button_name);
    const std::string both = "Key " + key_name + ", Xbox button " + button_name;
    const std::string desc = d.description && *d.description ? std::string(d.description) + "  (" + both + ")" : both;
    if (!g_menu.submenu(d.label, desc)) return;
    if (g_menu.action("Key", key_name, "Select, then press the new key")) start_capture(s, d, Capture::Want::bind_key);
    if (g_menu.action("Xbox button", button_name, "Select, then press the new button")) start_capture(s, d, Capture::Want::bind_button);
    const bool may_empty = (d.flags & G6_SETTING_ALLOW_NONE) != 0;
    if (vk && (button || may_empty) && g_menu.button("No key", "This control then has only its Xbox button"))
        wrote(s, d.key, g_set->set_keybind(s, d.key, 0, button));
    if (button && (vk || may_empty) && g_menu.button("No Xbox button", "This control then has only its key"))
        wrote(s, d.key, g_set->set_keybind(s, d.key, vk, 0));
    g_menu.end_submenu();
}

std::string with_unit(const g6_setting_desc& d) {
    std::string label = d.label ? d.label : "?";
    if (d.unit && *d.unit) { label += " ("; label += d.unit; label += ")"; }
    return label;
}

// "%.<decimals>f" (the unit goes in the label, so a '%' in it cannot become a format).
std::string float_format(const g6_setting_desc& d) {
    const int decimals = d.decimals >= 0 ? std::min(d.decimals, 6) : 2;
    return "%." + std::to_string(decimals) + "f";
}

void color_rows(g6_settings s, const g6_setting_desc& d) {
    std::uint32_t rgba = 0;
    if (g_set->get_color(s, d.key, &rgba) != G6_OK) { g_menu.info(d.label, "?"); return; }
    if (!g_menu.submenu(d.label, text_of(s, d.key))) return;
    static const char* const kNames[4] = { "Red", "Green", "Blue", "Opacity" };
    const int channels = (d.flags & G6_SETTING_ALPHA) ? 4 : 3;
    for (int c = 0; c < channels; ++c) {
        const int shift = 24 - 8 * c;
        int v = static_cast<int>((rgba >> shift) & 0xFFu);
        if (g_menu.slider(kNames[c], v, 0, 255, 5)) {
            rgba = (rgba & ~(0xFFu << shift)) | (static_cast<std::uint32_t>(v) << shift);
            wrote(s, d.key, g_set->set_color(s, d.key, rgba));
        }
    }
    g_menu.info("Value", text_of(s, d.key));
    g_menu.end_submenu();
}

// One row per visible setting of a package, under its group headings.
void setting_rows(g6_settings s, const g6_settings_info& info) {
    std::string group;
    bool first = true;
    const std::uint32_t n = std::min(info.count, kMaxSettings);
    for (std::uint32_t i = 0; i < n; ++i) {
        g6_setting_desc d{};
        d.size = sizeof d;
        if (g_set->describe(s, i, &d) != G6_OK || !d.key || !d.label) continue;
        if (!g_set->is_visible(s, i)) continue;
        const std::string g = d.group ? d.group : "";
        if (first || g != group) {
            if (!g.empty()) g_menu.section(d.group_label && *d.group_label ? d.group_label : d.group);
            group = g;
            first = false;
        }
        const std::string desc = d.description ? d.description : "";
        switch (d.type) {
        case G6_SETTING_BOOL: {
            std::int32_t v = 0;
            g_set->get_bool(s, d.key, &v);
            bool b = v != 0;
            if (g_menu.toggle(d.label, b, desc)) wrote(s, d.key, g_set->set_bool(s, d.key, b ? 1 : 0));
            break;
        }
        case G6_SETTING_INT: {
            std::int32_t v = 0;
            g_set->get_int(s, d.key, &v);
            int iv = v;
            const int step = std::max(1, static_cast<int>(d.step));
            if (g_menu.slider(with_unit(d), iv, static_cast<int>(d.min), static_cast<int>(d.max), step, desc))
                wrote(s, d.key, g_set->set_int(s, d.key, iv));
            break;
        }
        case G6_SETTING_FLOAT: {
            double v = 0;
            g_set->get_float(s, d.key, &v);
            const double step = d.step > 0 ? d.step : (d.max - d.min) / 20.0;
            float fv = static_cast<float>(v);
            const std::string fmt = float_format(d);
            if (g_menu.slider(with_unit(d), fv, static_cast<float>(d.min), static_cast<float>(d.max), static_cast<float>(step),
                              fmt.c_str(), desc)) {
                // back onto the step grid in double: the slider works in float
                double nv = step > 0 ? d.min + std::round((static_cast<double>(fv) - d.min) / step) * step : static_cast<double>(fv);
                if (d.decimals >= 0) {   // and to the digits shown, so the saved number reads as the menu shows it
                    const double k = std::pow(10.0, std::min(d.decimals, 6));
                    nv = std::round(nv * k) / k;
                }
                nv = std::clamp(nv, d.min, d.max);
                wrote(s, d.key, g_set->set_float(s, d.key, nv));
            }
            break;
        }
        case G6_SETTING_ENUM: {
            std::vector<const char*> values, labels;
            for (std::uint32_t o = 0; o < d.option_count; ++o) {
                const char* value = nullptr;
                const char* label = nullptr;
                if (g_set->option(s, i, o, &value, &label) == G6_OK && value) {
                    values.push_back(value);
                    labels.push_back(label && *label ? label : value);
                }
            }
            if (values.empty()) { g_menu.info(d.label, "no options"); break; }
            const std::string cur = text_of(s, d.key);
            int idx = 0;
            for (std::size_t o = 0; o < values.size(); ++o) if (cur == values[o]) idx = static_cast<int>(o);
            if (g_menu.choice(d.label, idx, std::span<const char* const>(labels.data(), labels.size()), desc))
                wrote(s, d.key, g_set->set_text(s, d.key, values[static_cast<std::size_t>(idx)]));
            break;
        }
        case G6_SETTING_KEY:
            if (g_menu.action(d.label, text_of(s, d.key), desc.empty() ? "Select, then press the new key" : desc))
                start_capture(s, d, Capture::Want::key);
            break;
        case G6_SETTING_KEYBIND:
            keybind_rows(s, d);
            break;
        case G6_SETTING_COLOR:
            color_rows(s, d);
            break;
        case G6_SETTING_STRING:
            g_menu.info(d.label, text_of(s, d.key));   // no text entry in this menu
            break;
        default:
            g_menu.info(d.label, "unsupported");
            break;
        }
    }
}

void about_rows(std::uint32_t mods) {
    char v[64];
    std::snprintf(v, sizeof v, "%u.%u", static_cast<unsigned>(g_api->version_major), static_cast<unsigned>(g_api->version_minor));
    g_menu.info("SDK API", v);
    g_menu.info("Mods", std::to_string(mods));
    const g6::draw::Draw d(g_api);
    g_menu.info("Draw entries left", std::to_string(d.screen().items_left));
    g_menu.info("Open this menu", "F5  /  RB + \xE2\x86\x92");
}

// Saves every package the menu changed: after the delay, or at once (`now`).
void save_pending(bool now, const char* why) {
    if (!g_set) return;
    const std::uint64_t t = now_ms();
    for (Pending& p : g_pending) {
        if (!p.changed_ms || (!now && t - p.changed_ms < kSaveDelayMs)) continue;
        p.changed_ms = 0;
        g6_settings_info info{};
        info.size = sizeof info;
        if (g_set->info(p.s, &info) != G6_OK) continue;
        const g6_status st = g_set->save(p.s);
        if (st == G6_OK) log(G6_LOG_INFO, "saved %s (%s)", info.id ? info.id : "?", why);
        else log(G6_LOG_WARN, "could not save the settings of %s (status %d)", info.id ? info.id : "?", static_cast<int>(st));
    }
}

void G6_CALL tick(void*) {
    if (g_cap.phase != Capture::Phase::off) {
        if (g_menu.is_open() && g_set) { capture_tick(); return; }
        g_cap = Capture{};
    }
    if (g_menu.begin()) {
        std::uint32_t shown = 0;
        g_menu.section("Installed mods");
        if (!g_set) {
            g_menu.info("This runtime has no mod settings", "needs API 0.8");
        } else {
            const std::uint32_t count = std::min(g_set->package_count(), kMaxMods);
            std::vector<std::string> used;
            for (std::uint32_t i = 0; i < count; ++i) {
                g6_settings s = nullptr;
                g6_settings_info info{};
                info.size = sizeof info;
                if (g_set->package_at(i, &s) != G6_OK || !s || g_set->info(s, &info) != G6_OK) continue;
                // page names: the mod's name, made unique (pages are found by name)
                const std::string name = info.name && *info.name ? info.name : (info.id ? info.id : "?");
                std::string label = name;
                for (int k = 2; std::find(used.begin(), used.end(), label) != used.end(); ++k) label = name + " (" + std::to_string(k) + ")";
                used.push_back(label);
                ++shown;
                const std::string version = info.version && *info.version ? std::string("Version ") + info.version : std::string();
                if (!g_menu.submenu(label, version)) continue;
                if (info.count == 0) g_menu.info("This mod has no settings", "");
                else setting_rows(s, info);
                g_menu.section("This mod");
                if (info.flags & G6_SETTINGS_RESTART_NEEDED) g_menu.info("Restart the game to apply every change", "");
                if (info.flags & G6_SETTINGS_USER_FILE_BAD) g_menu.info("The saved settings could not be read", "defaults used");
                if (info.count != 0 && g_menu.button("Reset to defaults", "Every setting of this mod back to its default")) {
                    wrote(s, "*", g_set->reset(s, nullptr));
                    log(G6_LOG_INFO, "%s: every setting back to its default", label.c_str());
                }
                g_menu.end_submenu();
            }
            if (shown == 0) g_menu.info("No mods found", "");
        }
        g_menu.section("gta6mod");
        if (g_menu.submenu("About", "The SDK and this menu")) {
            about_rows(shown);
            g_menu.end_submenu();
        }
        g_menu.end();
    }
    save_pending(!g_menu.is_open(), g_menu.is_open() ? "changed" : "menu closed");
}

}  // namespace

extern "C" {

__declspec(dllexport) const g6_plugin_info* G6_CALL g6_plugin_query(void) {
    static const g6_plugin_info info = { sizeof(g6_plugin_info), "modmenu", "0.2.0", G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR };
    return &info;
}

__declspec(dllexport) g6_status G6_CALL g6_plugin_load(const g6_host_api* api) {
    if (!api || api->version_major != G6_API_VERSION_MAJOR) return G6_E_UNSUPPORTED_BUILD;
    g_api = api;
    g_set = g6_settings_get(api);
    g_in = g6_input_get(api);
    const std::wstring plugins_dir = g6path::module_dir(reinterpret_cast<const void*>(&tick));
    g6::MenuStyle style = g6::native_menu_style();
    style.subtitle = "gta6mod";
    style.open_keys = "KEY_F5, PAD_RB+PAD_RIGHT";
    g_menu.init(api, "Mods", style);
    // button glyphs for the hints (CC0 Kenney Input Prompts, copied here by build_ui.cmd); text hints without them
    const int glyphs = g_menu.load_glyphs(plugins_dir + L"g6modmenu\\glyphs\\");
    if (glyphs < 8) log(G6_LOG_INFO, "%d of 8 button glyphs in plugins\\g6modmenu\\glyphs; text hints where missing", glyphs);
    if (g_set) log(G6_LOG_INFO, "%u mod package(s) known to the settings API; press F5 (or RB + D-pad right)", g_set->package_count());
    else log(G6_LOG_WARN, "the runtime has no settings API (needs host API 0.8): the menu opens but lists no mod");
    const g6_script_desc d{ sizeof(g6_script_desc), "modmenu", tick, nullptr };
    return api->script_register(&d, &g_script);
}

__declspec(dllexport) void G6_CALL g6_plugin_stop(void) { save_pending(true, "stopping"); }

__declspec(dllexport) void G6_CALL g6_plugin_unload(void) {
    save_pending(true, "unloading");
    if (g_api && g_script) g_api->script_unregister(g_script);
    g_script = 0;
    g_menu.init(nullptr, {});
    g_pending.clear();
    g_cap = Capture{};
    g_set = nullptr;
    g_in = nullptr;
    g_api = nullptr;
}

}  // extern "C"
