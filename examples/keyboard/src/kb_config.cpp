// Keyboard mod: settings -> Config (kb_config.hpp).
#include "kb_config.hpp"

#include <algorithm>
#include <cmath>

namespace kb {

namespace {
constexpr const char* kGeneral[] = { "enabled", "pad_priority", "keyboard_driving", "flight_keys", "walk_scale",
                                     "force_on_foot", "steer_ramp_ms", "pedal_ramp_ms" };

bool valid_output(std::uint32_t o) {
    switch (o) {
    case G6_PAD_A: case G6_PAD_B: case G6_PAD_X: case G6_PAD_Y: case G6_PAD_LB: case G6_PAD_RB: case G6_PAD_LS:
    case G6_PAD_RS: case G6_PAD_START: case G6_PAD_BACK: case G6_PAD_UP: case G6_PAD_DOWN: case G6_PAD_LEFT:
    case G6_PAD_RIGHT: case G6_KEYBIND_LT: case G6_KEYBIND_RT:
        return true;
    default:
        return false;
    }
}
}  // namespace

Config load_config(const SettingsSource& s) {
    Config c;
    c.enabled = s.get_bool("enabled", true);
    c.pad_priority = s.get_bool("pad_priority", true);
    c.opt.keyboard_driving = s.get_bool("keyboard_driving", true);
    c.opt.flight_keys = s.get_bool("flight_keys", true);
    const double ws = s.get_float("walk_scale", 0.4);
    c.opt.walk_scale = std::isfinite(ws) ? std::clamp(ws, 0.1, 0.95) : 0.4;
    c.force_on_foot_vk = s.get_key("force_on_foot", vk::F5);
    c.ramps.steer_ms = std::clamp(s.get_int("steer_ramp_ms", 0), 0, 1000);
    c.ramps.pedal_ms = std::clamp(s.get_int("pedal_ramp_ms", 0), 0, 1000);
    for (const RowDef& r : kRows) {
        const Bind b = s.get_keybind(r.key, r.def);
        if (b.vk && b.vk < 256 && valid_output(b.button)) c.layout.rows.push_back(Row{ b.vk, b.button });
    }
    for (const KeyDef& k : kKeys) {
        Keys& dst = c.layout.*(k.field);
        const std::uint32_t a = s.get_key(k.key, k.def);
        if (a && a < 256) dst.push_back(a);
        if (k.has2) {
            const std::string second = std::string(k.key) + "_2";
            const std::uint32_t b = s.get_key(second.c_str(), k.def2);
            if (b && b < 256 && !contains(dst, b)) dst.push_back(b);
        }
    }
    return c;
}

std::string settings_keys_text() {
    std::string out;
    auto add = [&](const std::string& k) {
        if (!out.empty()) out += ',';
        out += k;
    };
    for (const char* k : kGeneral) add(k);
    for (const RowDef& r : kRows) add(r.key);
    for (const KeyDef& k : kKeys) {
        add(k.key);
        if (k.has2) add(std::string(k.key) + "_2");
    }
    return out;
}

}  // namespace kb
