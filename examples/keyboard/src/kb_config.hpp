// Keyboard mod: the settings the mod offers (package/settings.json) turned into a Layout and options. Pure C++20: the
// plugin passes an adapter over g6::Settings (kb_settings_g6.hpp), tests pass fakes. The defaults below equal
// settings.json, which mirrors LarpCity's Classic PC profile (CLASSIC_PRESET, dexnom-larp merge/mod-claim 70df159).
#pragma once
#include <cstdint>
#include <string>

#include "gta6mod/settings.hpp"   // g6::KeyBind (header-only, no runtime calls)
#include "kb_map.hpp"

namespace kb {

using Bind = g6::KeyBind;   // vk + one output: a G6_PAD_* bit or G6_KEYBIND_LT / _RT
using ChangeFn = void (*)(void* user, const char* key);

// Read side of the mod's settings; every getter returns `fallback` when the key is missing or of another type.
class SettingsSource {
public:
    virtual ~SettingsSource() = default;
    virtual bool get_bool(const char* key, bool fallback) const = 0;
    virtual std::int32_t get_int(const char* key, std::int32_t fallback) const = 0;
    virtual double get_float(const char* key, double fallback) const = 0;
    virtual std::uint32_t get_key(const char* key, std::uint32_t fallback_vk) const = 0;   // 0 = NONE
    virtual Bind get_keybind(const char* key, Bind fallback) const = 0;
    virtual bool subscribe(ChangeFn, void*) { return false; }
};

class DefaultSettings final : public SettingsSource {
public:
    bool get_bool(const char*, bool f) const override { return f; }
    std::int32_t get_int(const char*, std::int32_t f) const override { return f; }
    double get_float(const char*, double f) const override { return f; }
    std::uint32_t get_key(const char*, std::uint32_t f) const override { return f; }
    Bind get_keybind(const char*, Bind f) const override { return f; }
};

// Windows virtual keys used by the defaults.
namespace vk {
inline constexpr std::uint32_t Backspace = 0x08, Tab = 0x09, Enter = 0x0D, CapsLock = 0x14, Esc = 0x1B, Space = 0x20,
                               Left = 0x25, Up = 0x26, Right = 0x27, Down = 0x28, Num0 = 0x60, Add = 0x6B,
                               Subtract = 0x6D, F5 = 0x74, LShift = 0xA0, LCtrl = 0xA2;
inline constexpr std::uint32_t key(char c) { return static_cast<std::uint32_t>(c); }   // 'A'..'Z', '0'..'9'
inline constexpr std::uint32_t num(int n) { return Num0 + static_cast<std::uint32_t>(n); }
}  // namespace vk

// The button table: one keybind setting per row, "<key> presses <button>". Order = settings.json order.
struct RowDef {
    const char* key;
    Bind def;
};
inline constexpr RowDef kRows[] = {
    { "btn_menu", { vk::Esc, G6_PAD_START } },
    { "btn_pause", { vk::key('P'), G6_PAD_START } },
    { "btn_view", { vk::key('V'), G6_PAD_BACK } },
    { "btn_view_2", { vk::key('M'), G6_PAD_BACK } },
    { "btn_jump", { vk::Space, G6_PAD_A } },
    { "btn_confirm", { vk::Enter, G6_PAD_A } },
    { "btn_melee", { vk::key('B'), G6_PAD_X } },
    { "btn_crouch", { vk::LCtrl, G6_PAD_B } },
    { "btn_cancel", { vk::Backspace, G6_PAD_B } },
    { "btn_enter", { vk::key('F'), G6_PAD_Y } },
    { "btn_enter_2", { vk::key('E'), G6_PAD_Y } },
    { "btn_weapon_wheel", { vk::Tab, G6_PAD_LB } },
    { "btn_cover", { vk::key('Q'), G6_PAD_RB } },
    { "btn_sprint", { vk::LShift, G6_PAD_LS } },
    { "btn_look_behind", { vk::key('C'), G6_PAD_RS } },
    { "btn_dpad_up", { vk::Up, G6_PAD_UP } },
    { "btn_dpad_up_2", { vk::key('T'), G6_PAD_UP } },
    { "btn_dpad_down", { vk::Down, G6_PAD_DOWN } },
    { "btn_dpad_left", { vk::Left, G6_PAD_LEFT } },
    { "btn_dpad_right", { vk::Right, G6_PAD_RIGHT } },
    { "btn_aim", { vk::key('Z'), G6_KEYBIND_LT } },
    { "btn_shoot", { vk::key('X'), G6_KEYBIND_RT } },
    { "btn_digit_1", { vk::key('1'), G6_PAD_UP } },      // LarpCity build_bindings: always, in every profile
    { "btn_digit_2", { vk::key('2'), G6_PAD_DOWN } },
    { "btn_digit_3", { vk::key('3'), G6_PAD_LEFT } },
    { "btn_digit_4", { vk::key('4'), G6_PAD_RIGHT } },
    { "btn_extra_1", { 0, 0 } },                         // spare rows for the player
    { "btn_extra_2", { 0, 0 } },
    { "btn_extra_3", { 0, 0 } },
};

// Single-key controls: up to two keys each ("<key>" and "<key>_2"). Order = settings.json order.
struct KeyDef {
    const char* key;
    Keys Layout::*field;
    std::uint32_t def;
    std::uint32_t def2;   // default of "<key>_2"; only read when has2
    bool has2;
};
inline constexpr KeyDef kKeys[] = {
    { "move_forward", &Layout::move_up, vk::key('W'), 0, false },
    { "move_back", &Layout::move_down, vk::key('S'), 0, false },
    { "move_left", &Layout::move_left, vk::key('A'), 0, false },
    { "move_right", &Layout::move_right, vk::key('D'), 0, false },
    { "walk", &Layout::walk, vk::key('G'), 0, false },
    { "focus", &Layout::focus, vk::CapsLock, 0, false },
    { "look_up", &Layout::look_up, vk::key('I'), 0, false },
    { "look_down", &Layout::look_down, vk::key('K'), 0, false },
    { "look_left", &Layout::look_left, vk::key('J'), 0, false },
    { "look_right", &Layout::look_right, vk::key('L'), 0, false },
    { "handbrake", &Layout::handbrake, vk::Space, 0, false },
    { "horn", &Layout::horn, vk::key('G'), 0, false },
    { "radio", &Layout::radio, vk::key('Q'), 0, false },
    { "headlights", &Layout::headlights, vk::key('H'), 0, false },
    { "lean_forward", &Layout::lean_forward, vk::LShift, 0, false },
    { "lean_back", &Layout::lean_back, vk::LCtrl, 0, false },
    { "flight_throttle_up", &Layout::throttle_up, vk::key('W'), vk::Add, true },
    { "flight_throttle_down", &Layout::throttle_down, vk::key('S'), vk::Subtract, true },
    { "flight_yaw_left", &Layout::yaw_left, vk::key('A'), vk::num(7), true },
    { "flight_yaw_right", &Layout::yaw_right, vk::key('D'), vk::num(9), true },
    { "flight_pitch_down", &Layout::pitch_down, vk::num(8), vk::key('I'), true },
    { "flight_pitch_up", &Layout::pitch_up, vk::num(5), vk::key('K'), true },
    { "flight_roll_left", &Layout::roll_left, vk::num(4), vk::key('J'), true },
    { "flight_roll_right", &Layout::roll_right, vk::num(6), vk::key('L'), true },
    { "flight_fire", &Layout::fire, vk::Space, vk::num(0), true },
    { "flight_gear", &Layout::gear, vk::key('G'), 0, false },
};

struct Config {
    bool enabled = true;                  // "enabled"
    bool pad_priority = true;             // "pad_priority": a host pad in use wins for 300 ms (LarpCity auto mode)
    Options opt;                          // "keyboard_driving", "flight_keys", "walk_scale"
    Ramps ramps;                          // "steer_ramp_ms", "pedal_ramp_ms" (0 = LarpCity: instant)
    std::uint32_t force_on_foot_vk = vk::F5;   // "force_on_foot": toggles on-foot keys in a vehicle (LarpCity F5)
    Layout layout;
};

Config load_config(const SettingsSource& s);

// Every settings key the mod reads, in settings.json order (a test checks the package declares exactly these).
std::string settings_keys_text();

}  // namespace kb
