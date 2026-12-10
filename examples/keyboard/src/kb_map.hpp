// Keyboard mod: the key-to-pad mapping, pure C++20 (no SDK calls). A rebuild of the keyboard half of LarpCity's
// `mnk_pad` (dexnom-larp merge/mod-claim 70df159, crates/larp-hle/src/modules/gameinput/mouse.rs: eval_buttons,
// apply_driving_overrides, eval_flight_buttons, apply_flight_overrides, ijkl_right_stick, walk_stick). The mouse
// half stays in LarpCity. docs/sdk_needs_keyboard_mod.md lists every rule and where it came from.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

#include "gta6mod/gta6mod.h"   // G6_PAD_*, G6_KEYBIND_LT / _RT (constants only)

namespace kb {

// A 256-bit set of Windows virtual keys.
struct KeySet {
    std::array<std::uint32_t, 8> w{};
    void set(std::uint32_t vk) { if (vk < 256) w[vk / 32] |= 1u << (vk % 32); }
    bool has(std::uint32_t vk) const { return vk < 256 && (w[vk / 32] >> (vk % 32) & 1u) != 0; }
    bool empty() const { for (std::uint32_t x : w) if (x) return false; return true; }
};

// Shift, Ctrl and Alt: either side counts, as LarpCity's generic Shift/Ctrl/Alt bindings do (`key_held`). The
// family of a key is the generic code for those, the key itself otherwise.
std::uint32_t family(std::uint32_t vk);
// The keys to read for `vk` (both sides of a modifier).
std::vector<std::uint32_t> keys_of(std::uint32_t vk);
// Whether `vk` (or, for a modifier, either side) is down.
bool held(const KeySet& down, std::uint32_t vk);
bool held_any(const KeySet& down, const std::vector<std::uint32_t>& vks);
bool same_key(std::uint32_t a, std::uint32_t b);
bool contains(const std::vector<std::uint32_t>& vks, std::uint32_t vk);
bool bound(const std::vector<std::uint32_t>& vks);   // any key that is not 0

// One row of the button table: a key presses one pad output (a G6_PAD_* button, or G6_KEYBIND_LT / _RT for a full
// trigger). vk 0 or output 0: the row does nothing.
struct Row {
    std::uint32_t vk = 0;
    std::uint32_t output = 0;
};

using Keys = std::vector<std::uint32_t>;   // a control's keys; 0 entries are ignored

struct Layout {
    std::vector<Row> rows;                                     // key -> button / trigger
    Keys focus;                                                // LS + RS together
    Keys move_up, move_down, move_left, move_right;            // left stick; W/S are gas/brake at the wheel
    Keys walk;                                                 // on foot: the left stick shortened to walk_scale
    Keys look_up, look_down, look_left, look_right;            // right stick, normalised to the unit circle
    Keys handbrake, horn, radio, headlights;                   // at the wheel: A, LS, D-pad Left, X
    Keys lean_forward, lean_back;                              // at the wheel: left stick up / down
    Keys throttle_up, throttle_down, yaw_left, yaw_right;      // pilot seat: RT, LT, X, B
    Keys pitch_down, pitch_up, roll_left, roll_right;          // pilot seat: left stick up, down, left, right
    Keys fire, gear;                                           // pilot seat: RB, LS
    // Every key a flight control uses (LarpCity FlightBinds::claims).
    bool flight_claims(std::uint32_t vk) const;
    bool any_flight() const;
    // Every key the layout reads (rows, controls), deduplicated, both sides of each modifier.
    std::vector<std::uint32_t> all_keys() const;
};

struct Options {
    bool keyboard_driving = true;   // Classic PC: on (LarpCity `keyboard_driving`)
    bool flight_keys = true;        // pilot-seat keys on when any is bound (LarpCity: any flight key bound)
    double walk_scale = 0.4;        // LarpCity DEFAULT_WALK_SCALE; clamped 0.1..0.95 as LarpCity clamps it
};

enum class Seat : std::uint8_t { None, Driver, Pilot };   // Driver: car, boat or bike; Pilot: plane or helicopter

struct Context {
    Seat seat = Seat::None;
    bool cinematic = false;       // a cinematic camera renders (only asked at the wheel)
    bool force_on_foot = false;   // the F5 toggle: the seat counts as none
};

// What the mod injects. Buttons are G6_PAD_* bits; triggers 0..1; sticks -1..1, up positive.
struct Pad {
    std::uint32_t buttons = 0;
    float lt = 0, rt = 0, lx = 0, ly = 0, rx = 0, ry = 0;
    bool any() const { return buttons || lt != 0 || rt != 0 || lx != 0 || ly != 0 || rx != 0 || ry != 0; }
    bool operator==(const Pad&) const = default;
};

// Whether the keyboard drives at the wheel / flies this tick.
bool driving(const Layout&, const Options&, const Context&);
bool flying(const Layout&, const Options&, const Context&);

// The pad the held keys make. Pure: the same inputs give the same pad.
Pad map(const Layout&, const Options&, const KeySet& down, const Context&);

// The left stick kept in direction and shortened to `scale` (LarpCity walk_stick).
void walk_stick(float& x, float& y, float scale);
// (x, y) inside the unit circle (LarpCity normalize_unit_circle).
void unit_circle(float& x, float& y);

// ---- timing on top of the pure map (state per tick, game time)

// Moves `value` toward `target` by at most dt / ramp_ms per call (a full swing takes ramp_ms); ramp_ms <= 0: target.
float ramp(float value, float target, double dt_ms, double ramp_ms);

// Holds every digital output that went down for at least `min_ticks` ticks, so a press of one script tick is not
// lost between LarpCity's 8 ms poll and the title's frame (the inject block is not latched like LarpCity's own taps).
class PressHold {
public:
    explicit PressHold(std::uint32_t min_ticks = 2) : min_(min_ticks) {}
    // bits 0..15: G6_PAD_*; bit 16: LT past 0.5; bit 17: RT past 0.5 (LarpCity's taps.rs counts triggers the same way)
    std::uint32_t step(std::uint32_t bits);   // returns the bits to send this tick
    Pad step(const Pad& p);                    // the same on a pad: a held-over trigger reads 1
    void reset() { last_ = 0; for (auto& t : left_) t = 0; }
private:
    std::uint32_t min_;
    std::uint32_t last_ = 0;
    std::array<std::uint32_t, 18> left_{};      // ticks still to hold, per bit
};

// The game's left-trigger / right-trigger / stick state per tick at the wheel, with the ramps applied.
struct Ramps {
    double steer_ms = 0;   // left stick x while driving
    double pedal_ms = 0;   // LT / RT while driving
};
class Smoother {
public:
    Pad step(const Pad& target, bool driving, const Ramps& r, double dt_ms);
    void reset() { last_ = Pad{}; }
private:
    Pad last_{};
};

// Pad priority (LarpCity `maps_keys` in `auto`): a host pad that pressed anything (a button, or an axis past 0.25)
// within the last 300 ms wins over the keyboard.
inline constexpr double kPadActiveAxis = 0.25;
inline constexpr double kPadPriorityMs = 300.0;
bool pad_pressed(std::uint32_t buttons, const float axes[6]);

}  // namespace kb
