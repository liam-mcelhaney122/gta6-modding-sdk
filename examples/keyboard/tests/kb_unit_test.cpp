// kb_unit_test.exe: the pure parts of the keyboard mod (kb_map, kb_config). The cases port LarpCity's own unit tests
// of the keyboard path (dexnom-larp merge/mod-claim 70df159, gameinput/mouse.rs tests: classic_preset_keys_emit_the_
// games_default_pad_actions, horn_and_radio_keys_act_only_in_a_vehicle, driving_space_maps_to_a_handbrake_without_on_
// foot_binding, driving_preserves_gas_brake_and_motorcycle_lean, driving_handbrake_sends_a_normally_and_yields_to_x_in_
// cinematic_mode, walk_stick_keeps_direction_and_shortens, classic_preset_flies_with_letter_keys_and_the_numpad), keys
// only: the mouse halves of those tests stay LarpCity's.
#include "kb_check.hpp"

#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <string>

#include "kb_config.hpp"
#include "kb_map.hpp"

using namespace kb;

namespace {

KeySet keys(std::initializer_list<std::uint32_t> vks) {
    KeySet s;
    for (std::uint32_t v : vks) s.set(v);
    return s;
}

const Config& classic() {
    static const Config c = load_config(DefaultSettings{});
    return c;
}

Context on_foot() { return Context{}; }
Context at_wheel(bool cinematic = false) { Context c; c.seat = Seat::Driver; c.cinematic = cinematic; return c; }
Context piloting() { Context c; c.seat = Seat::Pilot; return c; }

std::uint32_t press(std::initializer_list<std::uint32_t> vks, Context ctx = Context{}) {
    return map(classic().layout, classic().opt, keys(vks), ctx).buttons;
}

bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

class FakeSettings final : public SettingsSource {
public:
    std::map<std::string, double> num;
    std::map<std::string, Bind> binds;
    bool get_bool(const char* k, bool f) const override { auto it = num.find(k); return it == num.end() ? f : it->second != 0; }
    std::int32_t get_int(const char* k, std::int32_t f) const override { auto it = num.find(k); return it == num.end() ? f : static_cast<std::int32_t>(it->second); }
    double get_float(const char* k, double f) const override { auto it = num.find(k); return it == num.end() ? f : it->second; }
    std::uint32_t get_key(const char* k, std::uint32_t f) const override { auto it = num.find(k); return it == num.end() ? f : static_cast<std::uint32_t>(it->second); }
    Bind get_keybind(const char* k, Bind f) const override { auto it = binds.find(k); return it == binds.end() ? f : it->second; }
};

void classic_buttons() {
    // Shift runs (L3), it does not jump (A); either side.
    CHECK(press({ vk::LShift }) == G6_PAD_LS && press({ 0xA1 }) == G6_PAD_LS, "Shift -> LS");
    CHECK(press({ vk::Space }) == G6_PAD_A, "Space -> A (jump)");
    CHECK(press({ vk::LCtrl }) == G6_PAD_B && press({ 0xA3 }) == G6_PAD_B, "Ctrl -> B (crouch)");
    CHECK(press({ 'F' }) == G6_PAD_Y && press({ 'E' }) == G6_PAD_Y, "F / E -> Y");
    CHECK(press({ 'R' }) == 0, "R presses nothing (LarpCity's puzzle drag key, a mouse control)");
    CHECK(press({ 'Q' }) == G6_PAD_RB, "Q -> RB (cover)");
    CHECK(press({ 'C' }) == G6_PAD_RS, "C -> RS");
    CHECK(press({ vk::Tab }) == G6_PAD_LB, "Tab -> LB");
    CHECK(press({ vk::CapsLock }) == (G6_PAD_LS | G6_PAD_RS), "CapsLock -> LS + RS (focus)");
    CHECK(press({ 'B' }) == G6_PAD_X, "B -> X (melee)");
    CHECK(press({ vk::Esc }) == G6_PAD_START && press({ 'P' }) == G6_PAD_START, "Esc / P -> Menu");
    CHECK(press({ 'V' }) == G6_PAD_BACK && press({ 'M' }) == G6_PAD_BACK, "V / M -> View");
    CHECK(press({ vk::Enter }) == G6_PAD_A && press({ vk::Backspace }) == G6_PAD_B, "Enter A, Backspace B");
    CHECK(press({ vk::Up }) == G6_PAD_UP && press({ 'T' }) == G6_PAD_UP && press({ vk::Down }) == G6_PAD_DOWN &&
              press({ vk::Left }) == G6_PAD_LEFT && press({ vk::Right }) == G6_PAD_RIGHT, "arrows and T -> D-pad");
    CHECK(press({ '1' }) == G6_PAD_UP && press({ '2' }) == G6_PAD_DOWN && press({ '3' }) == G6_PAD_LEFT && press({ '4' }) == G6_PAD_RIGHT,
          "1-4 -> D-pad (LarpCity's fixed digits)");
    CHECK(press({ 'G' }) == 0 && press({ 'H' }) == 0, "on foot G walks (no button), H nothing");
    const Pad p = map(classic().layout, classic().opt, keys({ 'Z', 'X' }), on_foot());
    CHECK(p.lt == 1.0f && p.rt == 1.0f && p.buttons == 0, "Z / X -> LT / RT");
}

void classic_vehicle() {
    CHECK(press({ vk::Space }, at_wheel()) == G6_PAD_A, "wheel: Space is the handbrake (A)");
    CHECK(press({ 'G' }, at_wheel()) == G6_PAD_LS, "wheel: G horn (LS)");
    CHECK(press({ 'Q' }, at_wheel()) == G6_PAD_LEFT, "wheel: Q radio / vehicle menu (D-pad Left), not RB");
    CHECK(press({ 'H' }, at_wheel()) == G6_PAD_X, "wheel: H headlights (X)");
    CHECK(press({ vk::LShift }, at_wheel()) == 0 && press({ vk::LCtrl }, at_wheel()) == 0, "wheel: Shift / Ctrl lean, press nothing");
    // gas, brake and lean (driving_preserves_gas_brake_and_motorcycle_lean)
    Pad p = map(classic().layout, classic().opt, keys({ 'W', vk::LShift }), at_wheel());
    CHECK(p.rt == 1.0f && p.lt == 0.0f && p.ly == 1.0f, "wheel: W gas, Shift leans forward (rt %f lt %f ly %f)", p.rt, p.lt, p.ly);
    p = map(classic().layout, classic().opt, keys({ 'S', 0xA3 }), at_wheel());
    CHECK(p.lt == 1.0f && p.ly == -1.0f, "wheel: S brake, Ctrl leans back");
    p = map(classic().layout, classic().opt, keys({ 'A' }), at_wheel());
    CHECK(p.lx == -1.0f && p.ly == 0.0f, "wheel: A steers left");
    // passenger and keyboard driving off: on-foot rules
    Context pass; pass.seat = Seat::None;
    CHECK(press({ 'Q' }, pass) == G6_PAD_RB, "passenger: Q is cover again");
    Options off = classic().opt;
    off.keyboard_driving = false;
    p = map(classic().layout, off, keys({ 'W' }), at_wheel());
    CHECK(p.ly == 1.0f && p.rt == 0.0f, "keyboard driving off: W is the stick");
    Context forced = at_wheel();
    forced.force_on_foot = true;
    CHECK(press({ 'Q' }, forced) == G6_PAD_RB, "F5 toggle: on-foot keys at the wheel");
}

void handbrake_rules() {
    // A Modern-like table: Space jumps with X on foot (driving_handbrake_sends_a_normally_and_yields_to_x_in_cinematic_mode)
    Layout l = classic().layout;
    for (Row& r : l.rows) if (r.vk == vk::Space) r.output = G6_PAD_X;
    l.rows.push_back(Row{ 'G', G6_PAD_X });
    l.horn.clear();
    const Options& o = classic().opt;
    CHECK(map(l, o, keys({ vk::Space }), on_foot()).buttons == G6_PAD_X, "on foot: Space stays X");
    CHECK(map(l, o, keys({ vk::Space }), at_wheel()).buttons == G6_PAD_A, "driving: Space becomes A and suppresses X");
    CHECK(map(l, o, keys({ vk::Space, 'G' }), at_wheel()).buttons == (G6_PAD_A | G6_PAD_X), "driving: another X key keeps X");
    CHECK(map(l, o, keys({ vk::Space }), at_wheel(true)).buttons == G6_PAD_X, "cinematic: Space yields back to X (auto drive)");
    Layout nh = l;
    nh.handbrake.clear();
    CHECK(map(nh, o, keys({ vk::Space }), at_wheel()).buttons == G6_PAD_X, "no handbrake key: Space keeps its button");
    // cinematic: the triggers keep their on-foot keys and add W / S
    const Pad p = map(classic().layout, o, keys({ 'W', 'Z' }), at_wheel(true));
    CHECK(p.rt == 1.0f && p.lt == 1.0f, "cinematic: W is RT, Z still LT");
}

void flight() {
    const Layout& l = classic().layout;
    CHECK(l.any_flight() && l.flight_claims('W') && l.flight_claims(vk::num(0)) && !l.flight_claims('Q'), "classic flight keys");
    Pad p = map(l, classic().opt, keys({ 'W' }), piloting());
    CHECK(p.rt == 1.0f && p.ly == 0.0f, "pilot: W is throttle (RT), not the stick (ly %f)", p.ly);
    p = map(l, classic().opt, keys({ 'S', vk::Add }), piloting());
    CHECK(p.lt == 1.0f && p.rt == 1.0f, "pilot: S descends (LT), Num+ climbs (RT)");
    CHECK(map(l, classic().opt, keys({ 'A' }), piloting()).buttons == G6_PAD_X, "pilot: A yaws left (X)");
    CHECK(map(l, classic().opt, keys({ vk::num(9) }), piloting()).buttons == G6_PAD_B, "pilot: Num9 yaws right (B)");
    CHECK(map(l, classic().opt, keys({ vk::Space }), piloting()).buttons == G6_PAD_RB, "pilot: Space fires (RB), not A");
    CHECK(map(l, classic().opt, keys({ 'G' }), piloting()).buttons == G6_PAD_LS, "pilot: G landing gear (LS)");
    p = map(l, classic().opt, keys({ 'I', 'J' }), piloting());
    CHECK(p.ly == 1.0f && p.lx == -1.0f && p.rx == 0.0f && p.ry == 0.0f, "pilot: I / J pitch and roll, the camera stays");
    CHECK(map(l, classic().opt, keys({ 'Q' }), piloting()).buttons == G6_PAD_RB, "pilot: Q (no flight key) is still cover");
    Options nf = classic().opt;
    nf.flight_keys = false;
    p = map(l, nf, keys({ 'W' }), piloting());
    CHECK(p.ly == 1.0f && p.rt == 0.0f, "flight keys off: on-foot rules in the pilot seat");
    // a free move key still moves the stick: unbind W from throttle
    Layout l2 = l;
    l2.throttle_up = { vk::Add };
    p = map(l2, classic().opt, keys({ 'W', vk::num(5) }), piloting());
    CHECK(p.ly == 0.0f, "pilot: free W up + Num5 nose up cancel (ly %f)", p.ly);
    // trigger rows bound to a flight key do not press in the pilot seat
    Layout l3 = l;
    l3.rows.push_back(Row{ vk::num(8), G6_KEYBIND_LT });
    CHECK(map(l3, classic().opt, keys({ vk::num(8) }), piloting()).lt == 0.0f, "pilot: an LT row on a flight key is off");
    CHECK(map(l3, classic().opt, keys({ vk::num(8) }), on_foot()).lt == 1.0f, "on foot: that LT row works");
}

void sticks() {
    Pad p = map(classic().layout, classic().opt, keys({ 'W', 'D' }), on_foot());
    CHECK(p.lx == 1.0f && p.ly == 1.0f, "move keys: no normalisation (LarpCity): (1, 1)");
    p = map(classic().layout, classic().opt, keys({ 'W', 'S' }), on_foot());
    CHECK(p.ly == 0.0f, "W + S cancel");
    p = map(classic().layout, classic().opt, keys({ 'I', 'L' }), on_foot());
    CHECK(near(std::hypot(p.rx, p.ry), 1.0f) && p.rx > 0 && p.ry > 0, "I + L: right stick on the unit circle");
    p = map(classic().layout, classic().opt, keys({ 'W', 'D', 'G' }), on_foot());
    CHECK(near(std::hypot(p.lx, p.ly), 0.4f) && near(p.lx, p.ly), "walk: direction kept, length 0.4");
    CHECK(map(classic().layout, classic().opt, keys({ 'G' }), on_foot()).ly == 0.0f, "walk alone: no stick");
    p = map(classic().layout, classic().opt, keys({ 'W', 'G' }), at_wheel());
    CHECK(p.ly == 0.0f && p.rt == 1.0f && p.buttons == G6_PAD_LS, "at the wheel G is the horn, not walk");
    float x = 1, y = 1;
    walk_stick(x, y, 0.4f);
    CHECK(near(std::hypot(x, y), 0.4f), "walk_stick");
    x = 0.0005f; y = 0;
    walk_stick(x, y, 0.4f);
    CHECK(x == 0.0005f, "walk_stick leaves a centred stick");
}

void config() {
    const Config& c = classic();
    CHECK(c.enabled && c.pad_priority && c.opt.keyboard_driving && c.opt.flight_keys && near(static_cast<float>(c.opt.walk_scale), 0.4f),
          "general defaults");
    CHECK(c.force_on_foot_vk == vk::F5 && c.ramps.steer_ms == 0 && c.ramps.pedal_ms == 0, "toggle and ramps defaults");
    CHECK(c.layout.rows.size() == 26, "26 bound rows (3 spare rows empty): %zu", c.layout.rows.size());
    CHECK(c.layout.throttle_up.size() == 2 && c.layout.throttle_up[1] == vk::Add && c.layout.gear.size() == 1, "two keys per flight control");
    FakeSettings f;
    f.binds["btn_jump"] = Bind{ 'J', G6_PAD_Y };
    f.binds["btn_extra_1"] = Bind{ 'U', G6_PAD_RB };
    f.binds["btn_extra_2"] = Bind{ 'O', 0 };              // no output: ignored
    f.binds["btn_cover"] = Bind{ 0, G6_PAD_RB };          // key cleared: row off
    f.num["move_forward"] = 0;                            // NONE
    f.num["walk_scale"] = 5;                              // clamped
    f.num["flight_fire_2"] = vk::Space;                   // same as the first: once
    f.num["steer_ramp_ms"] = 99999;
    const Config g = load_config(f);
    CHECK(map(g.layout, g.opt, keys({ 'J' }), on_foot()).buttons == G6_PAD_Y, "rebound row");
    CHECK(map(g.layout, g.opt, keys({ vk::Space }), on_foot()).buttons == 0, "old key of a rebound row does nothing");
    CHECK(map(g.layout, g.opt, keys({ 'U' }), on_foot()).buttons == G6_PAD_RB, "a spare row");
    CHECK(map(g.layout, g.opt, keys({ 'Q' }), on_foot()).buttons == 0, "a cleared row");
    CHECK(g.layout.move_up.empty() && map(g.layout, g.opt, keys({ 'W' }), on_foot()).ly == 0.0f, "a cleared key");
    CHECK(near(static_cast<float>(g.opt.walk_scale), 0.95f) && g.ramps.steer_ms == 1000, "clamps");
    CHECK(g.layout.fire.size() == 1, "duplicate second key dropped");
    const std::string ks = settings_keys_text();
    CHECK(ks.find("btn_extra_3") != std::string::npos && ks.find("flight_fire_2") != std::string::npos &&
              ks.find("flight_gear_2") == std::string::npos, "settings key list");
    const auto all = c.layout.all_keys();
    CHECK(std::find(all.begin(), all.end(), 0xA1u) != all.end() && std::find(all.begin(), all.end(), 0xA3u) != all.end(),
          "both sides of the modifiers are read");
}

void timing() {
    CHECK(ramp(0, 1, 50, 100) == 0.5f && ramp(0.5f, 1, 100, 100) == 1.0f && ramp(1, -1, 100, 100) == 0.0f, "ramp steps");
    CHECK(ramp(0.3f, 1, 16, 0) == 1.0f, "ramp 0 = instant");
    PressHold h(2);
    CHECK(h.step(G6_PAD_A) == G6_PAD_A && h.step(0) == G6_PAD_A && h.step(0) == 0, "a one-tick tap is held two ticks");
    CHECK(h.step(G6_PAD_B) == G6_PAD_B && h.step(G6_PAD_B) == G6_PAD_B && h.step(0) == 0, "a long press ends at once");
    Pad t;
    t.lt = 1.0f;
    Pad q = h.step(t);
    q = h.step(Pad{});
    CHECK(q.lt == 1.0f, "a tapped trigger is held over");
    CHECK(h.step(Pad{}).lt == 0.0f, "and then let go");
    Smoother s;
    Ramps r;
    r.steer_ms = 100;
    Pad target;
    target.lx = 1.0f;
    target.ly = 1.0f;
    q = s.step(target, true, r, 50);
    CHECK(near(q.lx, 0.5f) && q.ly == 1.0f, "steering ramps at the wheel, the rest does not");
    q = s.step(target, false, r, 16);
    CHECK(q.lx == 1.0f, "no ramp on foot");
    // the plugin's order: hold the target, then ramp (a ramped trigger is never snapped to 1 by the hold)
    {
        PressHold h2(2);
        Smoother s2;
        Ramps pr;
        pr.pedal_ms = 100;
        Pad gas;
        gas.rt = 1.0f;
        float last = 0.f;
        bool monotone = true;
        for (int i = 0; i < 8; ++i) {
            const Pad o = s2.step(h2.step(gas), true, pr, 16);
            monotone = monotone && o.rt >= last && o.rt <= 1.0f;
            if (i == 3) CHECK(o.rt < 0.7f, "pedal ramp: %f after 64 ms of 100", o.rt);
            last = o.rt;
        }
        CHECK(monotone && last == 1.0f, "pedal ramp rises smoothly to 1");
    }
    const float idle[6] = { 0, 0, 0.2f, -0.2f, 0, 0 };
    const float moved[6] = { 0, 0, 0.3f, 0, 0, 0 };
    CHECK(!pad_pressed(0, idle) && pad_pressed(0, moved) && pad_pressed(G6_PAD_A, idle), "pad activity at 0.25");
}

}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    classic_buttons();
    classic_vehicle();
    handbrake_rules();
    flight();
    sticks();
    config();
    timing();
    std::printf("kb_unit_test: %d passed, %d failed\n", kb_test::g_pass, kb_test::g_fail);
    return kb_test::g_fail ? 1 : 0;
}
