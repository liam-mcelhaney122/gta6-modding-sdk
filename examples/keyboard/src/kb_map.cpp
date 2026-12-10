// Keyboard mod: the key-to-pad mapping (kb_map.hpp). Each rule cites the LarpCity function it rebuilds.
#include "kb_map.hpp"

#include <algorithm>
#include <cmath>

namespace kb {

std::uint32_t family(std::uint32_t vk) {
    switch (vk) {
    case 0x10: case 0xA0: case 0xA1: return 0x10;   // Shift
    case 0x11: case 0xA2: case 0xA3: return 0x11;   // Ctrl
    case 0x12: case 0xA4: case 0xA5: return 0x12;   // Alt
    default: return vk;
    }
}

std::vector<std::uint32_t> keys_of(std::uint32_t vk) {
    switch (family(vk)) {
    case 0x10: return { 0xA0, 0xA1 };
    case 0x11: return { 0xA2, 0xA3 };
    case 0x12: return { 0xA4, 0xA5 };
    default: return vk ? std::vector<std::uint32_t>{ vk } : std::vector<std::uint32_t>{};
    }
}

bool held(const KeySet& down, std::uint32_t vk) {
    if (!vk) return false;
    const std::uint32_t f = family(vk);
    if (f != vk || f == 0x10 || f == 0x11 || f == 0x12) {
        // a modifier: either side, or the generic code if a source reports it
        for (std::uint32_t k : keys_of(f)) if (down.has(k)) return true;
        return down.has(f);
    }
    return down.has(vk);
}

bool held_any(const KeySet& down, const std::vector<std::uint32_t>& vks) {
    for (std::uint32_t vk : vks) if (held(down, vk)) return true;
    return false;
}

bool same_key(std::uint32_t a, std::uint32_t b) { return a && b && family(a) == family(b); }

bool contains(const std::vector<std::uint32_t>& vks, std::uint32_t vk) {
    for (std::uint32_t k : vks) if (same_key(k, vk)) return true;
    return false;
}

bool bound(const std::vector<std::uint32_t>& vks) {
    for (std::uint32_t k : vks) if (k) return true;
    return false;
}

bool Layout::flight_claims(std::uint32_t vk) const {
    for (const Keys* k : { &throttle_up, &throttle_down, &yaw_left, &yaw_right, &pitch_down, &pitch_up, &roll_left,
                           &roll_right, &fire, &gear })
        if (contains(*k, vk)) return true;
    return false;
}

bool Layout::any_flight() const {
    for (const Keys* k : { &throttle_up, &throttle_down, &yaw_left, &yaw_right, &pitch_down, &pitch_up, &roll_left,
                           &roll_right, &fire, &gear })
        if (bound(*k)) return true;
    return false;
}

std::vector<std::uint32_t> Layout::all_keys() const {
    std::vector<std::uint32_t> out;
    auto add = [&](std::uint32_t vk) {
        for (std::uint32_t k : keys_of(vk))
            if (std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
    };
    for (const Row& r : rows) if (r.output) add(r.vk);
    for (const Keys* k : { &focus, &move_up, &move_down, &move_left, &move_right, &walk, &look_up, &look_down,
                           &look_left, &look_right, &handbrake, &horn, &radio, &headlights, &lean_forward, &lean_back,
                           &throttle_up, &throttle_down, &yaw_left, &yaw_right, &pitch_down, &pitch_up, &roll_left,
                           &roll_right, &fire, &gear })
        for (std::uint32_t vk : *k) add(vk);
    std::sort(out.begin(), out.end());
    return out;
}

bool driving(const Layout&, const Options& o, const Context& c) {
    return o.keyboard_driving && !c.force_on_foot && c.seat == Seat::Driver;
}

bool flying(const Layout& l, const Options& o, const Context& c) {
    return o.flight_keys && !c.force_on_foot && c.seat == Seat::Pilot && l.any_flight();
}

void walk_stick(float& x, float& y, float scale) {
    const float len = std::hypot(x, y);
    if (len <= 0.001f) return;
    x = x / len * scale;
    y = y / len * scale;
}

void unit_circle(float& x, float& y) {
    const float len = std::hypot(x, y);
    if (len > 1.0f) { x /= len; y /= len; }
}

namespace {

bool is_trigger(std::uint32_t output) { return output == G6_KEYBIND_LT || output == G6_KEYBIND_RT; }

float on(bool b) { return b ? 1.0f : 0.0f; }

// LarpCity eval_buttons, keys only. `skip_flight`: the pilot seat's eval_flight_buttons (keys bound to flying press
// nothing else; no driving rules).
std::uint32_t eval_buttons(const Layout& l, const KeySet& down, bool drive, bool cinematic, bool skip_flight) {
    const bool handbrake_active = drive && !cinematic && bound(l.handbrake);
    std::uint32_t buttons = 0;
    for (const Row& r : l.rows) {
        if (!r.vk || !r.output || is_trigger(r.output)) continue;
        if (skip_flight && l.flight_claims(r.vk)) continue;
        // At the wheel Shift / Ctrl lean, the handbrake key is A, and horn / radio / headlights keys do only that.
        if (drive && (contains(l.lean_forward, r.vk) || contains(l.lean_back, r.vk))) continue;
        if (handbrake_active && contains(l.handbrake, r.vk)) continue;
        if (drive && (contains(l.horn, r.vk) || contains(l.radio, r.vk) || contains(l.headlights, r.vk))) continue;
        if (held(down, r.vk)) buttons |= r.output;
    }
    if (drive) {
        if (held_any(down, l.horn)) buttons |= G6_PAD_LS;
        if (held_any(down, l.radio)) buttons |= G6_PAD_LEFT;   // radio on foot, indicator / vehicle menu at the wheel
        if (held_any(down, l.headlights)) buttons |= G6_PAD_X;
    }
    if (handbrake_active && held_any(down, l.handbrake)) buttons |= G6_PAD_A;
    for (std::uint32_t vk : l.focus)
        if (!(skip_flight && l.flight_claims(vk)) && held(down, vk)) { buttons |= G6_PAD_LS | G6_PAD_RS; break; }
    return buttons;
}

// A trigger row's key (LarpCity trigger_for_seat): in the pilot's seat a key bound to flying does not press it.
float trigger(const Layout& l, const KeySet& down, std::uint32_t which, bool fly) {
    for (const Row& r : l.rows)
        if (r.output == which && r.vk && !(fly && l.flight_claims(r.vk)) && held(down, r.vk)) return 1.0f;
    return 0.0f;
}

}  // namespace

Pad map(const Layout& l, const Options& o, const KeySet& down, const Context& c) {
    const bool drive = driving(l, o, c);
    const bool fly = flying(l, o, c);
    const bool cinematic = drive && c.cinematic;
    Pad p;
    p.buttons = eval_buttons(l, down, drive, cinematic, fly);
    p.lt = trigger(l, down, G6_KEYBIND_LT, fly);
    p.rt = trigger(l, down, G6_KEYBIND_RT, fly);
    p.ly = on(held_any(down, l.move_up)) - on(held_any(down, l.move_down));
    p.lx = on(held_any(down, l.move_right)) - on(held_any(down, l.move_left));
    if (drive) {
        // apply_driving_overrides: W / S are the triggers (gas / brake), Shift / Ctrl lean on the left stick.
        p.lt = std::max(p.lt, on(held_any(down, l.move_down)));
        p.rt = std::max(p.rt, on(held_any(down, l.move_up)));
        p.ly = on(held_any(down, l.lean_forward)) - on(held_any(down, l.lean_back));
    } else if (fly) {
        // apply_flight_overrides: move keys that are not flight keys still move the left stick.
        auto free = [&](const Keys& k) {
            for (std::uint32_t vk : k) if (!l.flight_claims(vk) && held(down, vk)) return 1.0f;
            return 0.0f;
        };
        p.lx = std::clamp(on(held_any(down, l.roll_right)) - on(held_any(down, l.roll_left)) + free(l.move_right) -
                              free(l.move_left), -1.0f, 1.0f);
        p.ly = std::clamp(on(held_any(down, l.pitch_down)) - on(held_any(down, l.pitch_up)) + free(l.move_up) -
                              free(l.move_down), -1.0f, 1.0f);
        p.rt = std::max(p.rt, on(held_any(down, l.throttle_up)));
        p.lt = std::max(p.lt, on(held_any(down, l.throttle_down)));
        if (held_any(down, l.yaw_left)) p.buttons |= G6_PAD_X;    // the game's aircraft scheme (LarpCity: upstream
        if (held_any(down, l.yaw_right)) p.buttons |= G6_PAD_B;   // PRs #482 and #794): yaw X / B, fire RB,
        if (held_any(down, l.fire)) p.buttons |= G6_PAD_RB;       // landing gear L3
        if (held_any(down, l.gear)) p.buttons |= G6_PAD_LS;
    }
    // ijkl_right_stick: normalised so diagonal sweeps stay circular; flight keys do not spin the camera.
    auto look = [&](const Keys& k) {
        for (std::uint32_t vk : k) if (!(fly && l.flight_claims(vk)) && held(down, vk)) return 1.0f;
        return 0.0f;
    };
    p.rx = look(l.look_right) - look(l.look_left);
    p.ry = look(l.look_up) - look(l.look_down);
    unit_circle(p.rx, p.ry);
    if (!drive && !fly && held_any(down, l.walk)) {
        const double s = std::clamp(o.walk_scale, 0.1, 0.95);
        walk_stick(p.lx, p.ly, static_cast<float>(s));
    }
    return p;
}

float ramp(float value, float target, double dt_ms, double ramp_ms) {
    if (!(ramp_ms > 0) || !(dt_ms >= 0) || !std::isfinite(value)) return target;
    const float step = static_cast<float>(std::min(2.0, dt_ms / ramp_ms));
    const float d = target - value;
    if (std::fabs(d) <= step) return target;
    return value + (d > 0 ? step : -step);
}

std::uint32_t PressHold::step(std::uint32_t buttons) {
    const std::uint32_t rising = buttons & ~last_;
    last_ = buttons;
    std::uint32_t out = buttons;
    for (std::uint32_t i = 0; i < left_.size(); ++i) {
        const std::uint32_t bit = 1u << i;
        if (rising & bit) left_[i] = min_;
        if (left_[i] > 0) { out |= bit; --left_[i]; }
    }
    return out;
}

Pad PressHold::step(const Pad& p) {
    const std::uint32_t in = (p.buttons & 0xFFFFu) | (p.lt > 0.5f ? 1u << 16 : 0u) | (p.rt > 0.5f ? 1u << 17 : 0u);
    const std::uint32_t out = step(in);
    Pad q = p;
    q.buttons = out & 0xFFFFu;
    if ((out >> 16 & 1u) && q.lt < 1.0f) q.lt = 1.0f;
    if ((out >> 17 & 1u) && q.rt < 1.0f) q.rt = 1.0f;
    return q;
}

Pad Smoother::step(const Pad& target, bool drive, const Ramps& r, double dt_ms) {
    Pad out = target;
    if (drive) {
        out.lx = ramp(last_.lx, target.lx, dt_ms, r.steer_ms);
        out.lt = ramp(last_.lt, target.lt, dt_ms, r.pedal_ms);
        out.rt = ramp(last_.rt, target.rt, dt_ms, r.pedal_ms);
    }
    last_ = out;
    return out;
}

bool pad_pressed(std::uint32_t buttons, const float axes[6]) {
    if (buttons) return true;
    for (int i = 0; i < 6; ++i) if (std::fabs(axes[i]) > kPadActiveAxis) return true;
    return false;
}

}  // namespace kb
