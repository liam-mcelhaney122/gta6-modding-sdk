// Unit tests of the tuning loader and the binding texts (src/mt_tuning.hpp), with a fake settings source.
#include "mt_check.hpp"
#include "mt_tuning.hpp"

#include <map>
#include <string>

using namespace mt;

namespace {

// Holds values by key as text; a getter of the wrong kind or a missing key gives the fallback (as g6::Settings).
class FakeSettings final : public SettingsSource {
public:
    std::map<std::string, std::string> v;
    std::map<std::string, Bind> binds;
    Bind get_keybind(const char* k, Bind f) const override {
        auto it = binds.find(k);
        return it == binds.end() ? f : it->second;
    }
    bool get_bool(const char* k, bool f) const override {
        auto it = v.find(k);
        return it == v.end() ? f : (it->second == "true" ? true : (it->second == "false" ? false : f));
    }
    std::int32_t get_int(const char* k, std::int32_t f) const override {
        auto it = v.find(k);
        return it == v.end() ? f : static_cast<std::int32_t>(std::stol(it->second));
    }
    double get_float(const char* k, double f) const override {
        auto it = v.find(k);
        return it == v.end() ? f : std::stod(it->second);
    }
    std::uint32_t get_key(const char* k, std::uint32_t f) const override {
        auto it = v.find(k);
        return it == v.end() ? f : static_cast<std::uint32_t>(std::stoul(it->second, nullptr, 0));
    }
    std::uint32_t get_color(const char* k, std::uint32_t f) const override { return get_key(k, f); }
    std::string get_text(const char* k, const char* f) const override {
        auto it = v.find(k);
        return it == v.end() ? f : it->second;
    }
};

void test_defaults() {
    const Tuning t = load_tuning(DefaultSettings{});
    const Tuning d;
    CHECK(t.mode == Mode::Manual && t.shift_time_ms == 180 && t.rev_match && !t.stall, "package defaults");
    CHECK(t.shift_up.vk == kVkE && t.shift_up.button == G6_PAD_B && t.shift_down.vk == kVkQ && t.shift_down.button == G6_PAD_X &&
              t.clutch.vk == kVkLShift && t.clutch.button == G6_PAD_LB,
          "keybind fallbacks E/B, Q/X, LSHIFT/LB (the package defaults)");
    CHECK(t.show_gauges && t.gauge_scale == 1.0 && t.needle_rgba == 0xFF6A00FFu, "gauge defaults");
    CHECK(t.limiter_fraction == d.limiter_fraction && t.unit == SpeedUnit::Kmh, "extra defaults");
}

void test_values_and_ranges() {
    FakeSettings s;
    s.v = { { "mode", "manual_clutch" }, { "shift_time_ms", "100" }, { "rev_match", "false" },
            { "speed_unit", "mph" }, { "needle_color", "0x00FF00FF" } };
    s.binds = { { "shift_up", Bind{ 0x32, G6_PAD_Y } } };
    Tuning t = load_tuning(s);
    CHECK(t.mode == Mode::ManualClutch && t.shift_time_ms == 100 && !t.rev_match, "values read");
    CHECK(t.shift_up.vk == 0x32 && t.shift_up.button == G6_PAD_Y && t.unit == SpeedUnit::Mph && t.needle_rgba == 0x00FF00FFu,
          "keybind, unit, colour");

    s.v = { { "mode", "sequential" }, { "shift_time_ms", "5" }, { "gauge_scale", "9" }, { "limiter_fraction", "nan" },
            { "blip_throttle", "-1" }, { "clutch_full", "0.5" }, { "clutch_deadzone", "0.3" } };
    s.binds = { { "shift_up", Bind{ 0x01, G6_PAD_B } } };
    t = load_tuning(s);
    CHECK(t.mode == Mode::Manual, "unknown mode -> default");
    CHECK(t.shift_time_ms == 50 && t.gauge_scale == 2.0 && t.blip_throttle == 0.0, "clamped to the range");
    CHECK(t.limiter_fraction == Tuning{}.limiter_fraction, "NaN -> default");
    CHECK(t.shift_up.vk == kVkE && t.shift_up.button == G6_PAD_B, "VK 0x01 (a mouse button) -> the default bind");
    CHECK(t.clutch_full > t.clutch_deadzone, "full stays above the dead zone (%.2f > %.2f)", t.clutch_full, t.clutch_deadzone);
    s.binds = { { "shift_down", Bind{ 0, G6_PAD_X } } };
    CHECK(load_tuning(s).shift_down.vk == 0, "no key (pad only) allowed");
}

void test_bindings() {
    // the binding text comes from the SDK (g6::binding_text); the clutch keeps an ini trigger term
    CHECK(bind_text(kShiftUpDefault) == "KEY_0x45, PAD_B", "shift up E / B: %s", bind_text(kShiftUpDefault).c_str());
    CHECK(bind_text(Bind{ 0, G6_PAD_X }) == "PAD_X", "button only");
    CHECK(clutch_text(kClutchDefault, "KEY_LSHIFT, PAD_LB") == "KEY_0xA0, PAD_LB", "clutch from the setting");
    CHECK(clutch_text(kClutchDefault, "KEY_LSHIFT, PAD_LB, PAD_LT>0.25") == "KEY_0xA0, PAD_LB, PAD_LT>0.25", "the ini's analog LT kept");
    CHECK(clutch_text(Bind{ 0x33, G6_PAD_A }, "KEY_3, PAD_A, PAD0_RT, PAD_LB+PAD_LT") == "KEY_0x33, PAD_A, PAD0_RT",
          "slot trigger kept, chords dropped: %s", clutch_text(Bind{ 0x33, G6_PAD_A }, "KEY_3, PAD_A, PAD0_RT, PAD_LB+PAD_LT").c_str());
    CHECK(clutch_text(Bind{ 0, 0 }, "") == "none", "nothing bound");
    CHECK(clutch_text(Bind{ 0, G6_KEYBIND_LT }, "PAD_LT") == "PAD_LT", "an LT setting is not doubled");
}

}  // namespace

void run_tuning_tests() {
    test_defaults();
    test_values_and_ranges();
    test_bindings();
}
