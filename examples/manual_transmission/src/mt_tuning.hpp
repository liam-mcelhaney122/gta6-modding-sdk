// Manual transmission: every tunable value, where it comes from (the package's settings through SettingsSource),
// and the input binding texts built from it. Pure C++20: no SDK calls, so tests run it without the game.
//
// Every number below is UNCALIBRATED: chosen for feel in the mock car (sdk/docs/vehicle.md, "Mock car"), not measured
// in GTA VI. Tune them live; the Mods menu changes them while the game runs (SettingsSource::revision).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "gta6mod/settings.hpp"   // g6::KeyBind and g6::binding_text (header-only, no runtime calls)

namespace mt {

using Bind = g6::KeyBind;   // a keyboard key (vk) and one Xbox button (G6_PAD_* bit or G6_KEYBIND_LT/RT); 0 = none
using ChangeFn = void (*)(void* user, const char* key);

enum class Mode : std::uint8_t { Automatic, Manual, ManualClutch };
enum class SpeedUnit : std::uint8_t { Kmh, Mph };

// Read side of the mod's settings. The plugin passes an adapter over g6::Settings (mt_settings_g6.hpp); tests pass a
// fake. Every getter returns `fallback` when the key is missing or has another type, exactly as g6::Settings does.
class SettingsSource {
public:
    virtual ~SettingsSource() = default;
    virtual bool get_bool(const char* key, bool fallback) const = 0;
    virtual std::int32_t get_int(const char* key, std::int32_t fallback) const = 0;
    virtual double get_float(const char* key, double fallback) const = 0;
    virtual std::uint32_t get_key(const char* key, std::uint32_t fallback_vk) const = 0;
    virtual std::uint32_t get_color(const char* key, std::uint32_t fallback_rgba) const = 0;   // 0xRRGGBBAA
    virtual std::string get_text(const char* key, const char* fallback) const = 0;
    virtual Bind get_keybind(const char* key, Bind fallback) const = 0;
    // Change events (g6::Settings::subscribe): fn(user, key) on the script thread after a value changed. false when
    // the source has none (then nothing ever changes).
    virtual bool subscribe(ChangeFn, void*) { return false; }
};

// No settings (a runtime without the settings table, or a package without settings.json): every default.
class DefaultSettings final : public SettingsSource {
public:
    bool get_bool(const char*, bool f) const override { return f; }
    std::int32_t get_int(const char*, std::int32_t f) const override { return f; }
    double get_float(const char*, double f) const override { return f; }
    std::uint32_t get_key(const char*, std::uint32_t f) const override { return f; }
    std::uint32_t get_color(const char*, std::uint32_t f) const override { return f; }
    std::string get_text(const char*, const char* f) const override { return f; }
    Bind get_keybind(const char*, Bind f) const override { return f; }
};

// Fallbacks equal to the package's settings.json defaults (E/B, Q/X, LSHIFT/LB). The settings own the layout; these
// only apply when the runtime has no settings table.
inline constexpr std::uint32_t kVkE = 0x45, kVkQ = 0x51, kVkLShift = 0xA0;
inline constexpr Bind kShiftUpDefault{ kVkE, G6_PAD_B };
inline constexpr Bind kShiftDownDefault{ kVkQ, G6_PAD_X };
inline constexpr Bind kClutchDefault{ kVkLShift, G6_PAD_LB };

struct Tuning {
    // ---- package keys (sdk/examples/manual_transmission/package/settings.json)
    Mode mode = Mode::Manual;                 // "mode": auto | manual | manual_clutch
    std::int32_t shift_time_ms = 180;         // "shift_time_ms" 50..600: one upshift, clutch open to clutch closed
    bool rev_match = true;                    // "rev_match": blip and engine-speed match on a downshift
    bool stall = false;                       // "stall": NOT SUPPORTED (no SDK target can stop the engine); ignored
    Bind shift_up = kShiftUpDefault;          // "shift_up" keybind
    Bind shift_down = kShiftDownDefault;      // "shift_down" keybind
    Bind clutch = kClutchDefault;             // "clutch" keybind (an analog LT clutch is an ini extra, see clutch_text)
    bool show_gauges = true;                  // "show_gauges"
    double gauge_scale = 1.0;                 // "gauge_scale" 0.5..2
    std::uint32_t needle_rgba = 0xFF6A00FFu;  // "needle_color" 0xRRGGBBAA

    // ---- keys this mod adds to settings.json (README "Settings")
    SpeedUnit unit = SpeedUnit::Kmh;          // "speed_unit": kmh | mph
    bool rumble = true;                       // "rumble"
    double open_share = 0.40;                 // "shift_open_share" 0.1..0.9: part of the shift time with the clutch open
    double downshift_factor = 1.20;           // "downshift_time_factor" 0.5..3: downshifts take this much longer
    double clutchless_factor = 2.00;          // "clutchless_shift_factor" 1..4: manual_clutch, shift without the pedal
    double blip_throttle = 0.70;              // "blip_throttle" 0..1: absolute throttle while a downshift is open
    std::int32_t overrev_margin_rpm = 300;    // "overrev_margin_rpm" 0..2000: refuse a downshift above limit + this
    double limiter_fraction = 0.97;           // "limiter_fraction" 0.85..1: bounce limiter at this part of the rev limit
    std::int32_t limiter_band_rpm = 300;      // "limiter_band_rpm" 50..1500: the bounce falls this far before power returns
    double shift_light_fraction = 0.92;       // "shift_light_fraction" 0.5..1: shift light from this part of the rev limit
    double reverse_max_kmh = 5.0;             // "reverse_max_kmh" 1..20: R <-> 1 only below this speed
    double clutch_deadzone = 0.05;            // "clutch_deadzone" 0..0.3: pedal travel ignored at the top
    double clutch_full = 0.90;                // "clutch_full" 0.5..1: pedal at or past this = clutch fully open (N)
    std::int32_t clutch_release_ms = 60;      // "clutch_release_ms" 0..500: fastest pedal release (clutch kick dump)
    std::int32_t clutch_match_ms = 150;       // "clutch_match_ms" 0..1000: rev match after a pedal downshift
    std::int32_t engage_timeout_ms = 600;     // "engage_timeout_ms" 200..3000: a shift not engaged by then is missed
    std::int32_t shift_rumble_ms = 60;        // "shift_rumble_ms" 0..1000
    double shift_rumble_strength = 0.35;      // "shift_rumble_strength" 0..1
    std::int32_t missed_rumble_ms = 220;      // "missed_rumble_ms" 0..1000
    double missed_rumble_strength = 1.0;      // "missed_rumble_strength" 0..1
};

namespace detail {
inline double clampd(double v, double lo, double hi, double fallback) {
    if (!std::isfinite(v)) return fallback;
    return v < lo ? lo : (v > hi ? hi : v);
}
inline std::int32_t clampi(std::int32_t v, std::int32_t lo, std::int32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline Bind valid_bind(Bind b, Bind fallback) {
    if (!(b.vk == 0 || (b.vk >= 0x08 && b.vk <= 0xFE))) return fallback;   // 0 = no key; input grammar: 0x08..0xFE
    return b;
}
}  // namespace detail

inline Mode parse_mode(std::string_view s, Mode fallback) {
    if (s == "auto") return Mode::Automatic;
    if (s == "manual") return Mode::Manual;
    if (s == "manual_clutch") return Mode::ManualClutch;
    return fallback;
}
inline const char* mode_text(Mode m) {
    switch (m) {
    case Mode::Automatic: return "auto";
    case Mode::Manual: return "manual";
    default: return "manual_clutch";
    }
}

// Reads every key and clamps it into its documented range (a value out of range or not finite takes the bound or
// the default), so the state machine never sees a nonsensical tuning.
inline Tuning load_tuning(const SettingsSource& s) {
    using namespace detail;
    const Tuning d;
    Tuning t;
    t.mode = parse_mode(s.get_text("mode", mode_text(d.mode)), d.mode);
    t.shift_time_ms = clampi(s.get_int("shift_time_ms", d.shift_time_ms), 50, 600);
    t.rev_match = s.get_bool("rev_match", d.rev_match);
    t.stall = s.get_bool("stall", d.stall);
    t.shift_up = valid_bind(s.get_keybind("shift_up", d.shift_up), d.shift_up);
    t.shift_down = valid_bind(s.get_keybind("shift_down", d.shift_down), d.shift_down);
    t.clutch = valid_bind(s.get_keybind("clutch", d.clutch), d.clutch);
    t.show_gauges = s.get_bool("show_gauges", d.show_gauges);
    t.gauge_scale = clampd(s.get_float("gauge_scale", d.gauge_scale), 0.5, 2.0, d.gauge_scale);
    t.needle_rgba = s.get_color("needle_color", d.needle_rgba);

    t.unit = s.get_text("speed_unit", "kmh") == "mph" ? SpeedUnit::Mph : SpeedUnit::Kmh;
    t.rumble = s.get_bool("rumble", d.rumble);
    t.open_share = clampd(s.get_float("shift_open_share", d.open_share), 0.1, 0.9, d.open_share);
    t.downshift_factor = clampd(s.get_float("downshift_time_factor", d.downshift_factor), 0.5, 3.0, d.downshift_factor);
    t.clutchless_factor = clampd(s.get_float("clutchless_shift_factor", d.clutchless_factor), 1.0, 4.0, d.clutchless_factor);
    t.blip_throttle = clampd(s.get_float("blip_throttle", d.blip_throttle), 0.0, 1.0, d.blip_throttle);
    t.overrev_margin_rpm = clampi(s.get_int("overrev_margin_rpm", d.overrev_margin_rpm), 0, 2000);
    t.limiter_fraction = clampd(s.get_float("limiter_fraction", d.limiter_fraction), 0.85, 1.0, d.limiter_fraction);
    t.limiter_band_rpm = clampi(s.get_int("limiter_band_rpm", d.limiter_band_rpm), 50, 1500);
    t.shift_light_fraction = clampd(s.get_float("shift_light_fraction", d.shift_light_fraction), 0.5, 1.0, d.shift_light_fraction);
    t.reverse_max_kmh = clampd(s.get_float("reverse_max_kmh", d.reverse_max_kmh), 1.0, 20.0, d.reverse_max_kmh);
    t.clutch_deadzone = clampd(s.get_float("clutch_deadzone", d.clutch_deadzone), 0.0, 0.3, d.clutch_deadzone);
    t.clutch_full = clampd(s.get_float("clutch_full", d.clutch_full), 0.5, 1.0, d.clutch_full);
    if (t.clutch_full <= t.clutch_deadzone + 0.05) t.clutch_full = t.clutch_deadzone + 0.05;
    t.clutch_release_ms = clampi(s.get_int("clutch_release_ms", d.clutch_release_ms), 0, 500);
    t.clutch_match_ms = clampi(s.get_int("clutch_match_ms", d.clutch_match_ms), 0, 1000);
    t.engage_timeout_ms = clampi(s.get_int("engage_timeout_ms", d.engage_timeout_ms), 200, 3000);
    t.shift_rumble_ms = clampi(s.get_int("shift_rumble_ms", d.shift_rumble_ms), 0, 1000);
    t.shift_rumble_strength = clampd(s.get_float("shift_rumble_strength", d.shift_rumble_strength), 0.0, 1.0, d.shift_rumble_strength);
    t.missed_rumble_ms = clampi(s.get_int("missed_rumble_ms", d.missed_rumble_ms), 0, 1000);
    t.missed_rumble_strength = clampd(s.get_float("missed_rumble_strength", d.missed_rumble_strength), 0.0, 1.0, d.missed_rumble_strength);
    return t;
}

// ---- input bindings (sdk/docs/input.md grammar)
// Each action's bindings are its keybind setting's text (g6::binding_text). The settings own them: the plugin rebinds
// the whole action at load and on every change event, so an ini line from an older default cannot shadow them. The
// one ini extra kept is a trigger term on the clutch (an analog clutch: "mt.clutch = KEY_0xA0, PAD_LB, PAD_LT").

inline std::string bind_text(Bind b) { return g6::binding_text(b); }

namespace detail {
inline std::string_view trim(std::string_view v) {
    while (!v.empty() && (v.front() == ' ' || v.front() == '	')) v.remove_prefix(1);
    while (!v.empty() && (v.back() == ' ' || v.back() == '	')) v.remove_suffix(1);
    return v;
}
inline bool is_trigger_term(std::string_view t) {
    // PAD_LT / PAD_RT (any pad), PADn_LT / PADn_RT, with or without a threshold; not part of a chord
    if (t.find('+') != std::string_view::npos) return false;
    const size_t us = t.find('_');
    if (us == std::string_view::npos || t.substr(0, 3) != "PAD") return false;
    const std::string_view rest = t.substr(us + 1);
    return rest.substr(0, 2) == "LT" || rest.substr(0, 2) == "RT";
}
}  // namespace detail

// The clutch's bindings: the setting's text plus the trigger terms already in force (the ini's analog clutch).
// `current` is the canonical text in force (action_bindings).
inline std::string clutch_text(Bind b, std::string_view current) {
    std::string out = bind_text(b);
    if (out == "none") out.clear();
    size_t pos = 0;
    while (pos <= current.size()) {
        size_t comma = current.find(',', pos);
        if (comma == std::string_view::npos) comma = current.size();
        const std::string_view term = detail::trim(current.substr(pos, comma - pos));
        if (!term.empty() && detail::is_trigger_term(term) && out.find(term) == std::string::npos) {
            if (!out.empty()) out += ", ";
            out.append(term);
        }
        pos = comma + 1;
    }
    return out.empty() ? "none" : out;
}

}  // namespace mt
