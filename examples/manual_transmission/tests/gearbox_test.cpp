// Unit tests of the shift state machine (src/mt_gearbox.cpp) with hand-made readings: no SDK, no mock DLL.
// The car numbers are the mock car's (sdk/docs/vehicle.md, "Mock car"), not game values.
#include "mt_check.hpp"
#include "mt_gearbox.hpp"

#include <cmath>
#include <cstring>

using namespace mt;

namespace {

constexpr double kIdle = 84.0, kLimit = 680.0, kFinal = 3.70, kWheelR = 0.34;
constexpr double kFwd[] = { 3.20, 2.10, 1.55, 1.20, 0.97, 0.80 };
constexpr double kRev = 3.40;

Drivetrain car(int gear) {
    Drivetrain r;
    r.valid = true;
    r.gear = r.target_gear = gear;
    r.forward_gears = 6;
    r.has_reverse = true;
    for (int i = 0; i < 6; ++i) r.forward_ratio[static_cast<size_t>(i)] = kFwd[i];
    r.reverse_ratio = kRev;
    r.final_drive = kFinal;
    r.engine_rad_s = kIdle;
    r.idle_rad_s = kIdle;
    r.redline_rad_s = kLimit;
    r.rev_limit_rad_s = kLimit;
    r.clutch_engagement = 1.0;
    return r;
}

// engine speed of a locked clutch at a vehicle speed
double locked_engine(const Drivetrain& r, double speed_mps) { return speed_mps / kWheelR * r.overall(r.gear); }

struct Rig {
    Tuning tune;
    World w;
    Drivetrain r = car(2);
    Controls in;
    Gearbox g;
    Output o;
    Rig() {
        w.seat = Seat::Driver;
        w.in_play = true;
        w.vehicle = 0x1000;
        w.dt_available = true;
        w.speed_mps = 10.0;
        r.engine_rad_s = locked_engine(r, w.speed_mps);
    }
    const Output& tick(double ms = 16.0) {
        w.now_ms += ms;
        o = g.step(tune, w, r, in);
        in.up = in.down = false;
        return o;
    }
    const Output& up() { in.up = true; return tick(); }
    const Output& down() { in.down = true; return tick(); }
    // the car engages a pinned gear (what the runtime/game does once the clutch is at exactly 0)
    void engage(int gear) {
        r.gear = r.target_gear = gear;
        r.shifting = false;
    }
};

void test_helpers() {
    const double rpm = rev_match_rpm(500.0, 2.10 * kFinal, 1.55 * kFinal);
    CHECK(mt_test::approx(rpm, 500.0 * 2.10 / 1.55 * kRadToRpm, 1e-6) && mt_test::approx(rpm, 6468.9, 0.05), "rev match rpm %.2f", rpm);
    CHECK(std::isnan(rev_match_rpm(500.0, 0.0, 1.0)) && std::isnan(rev_match_rpm(NAN, 1.0, 1.0)), "rev match: unknown ratio -> NaN");

    CHECK(pedal_to_clutch(0.0, 0.05, 0.9) == 1.0 && pedal_to_clutch(0.05, 0.05, 0.9) == 1.0, "pedal up / dead zone = closed");
    CHECK(pedal_to_clutch(0.9, 0.05, 0.9) == 0.0 && pedal_to_clutch(1.0, 0.05, 0.9) == 0.0, "pedal past 'full' = exactly 0");
    CHECK(mt_test::approx(pedal_to_clutch(0.475, 0.05, 0.9), 0.5, 1e-12), "pedal half way = 0.5");
    CHECK(pedal_to_clutch(NAN, 0.05, 0.9) == 1.0, "pedal NaN = closed");

    Drivetrain r = car(1);
    CHECK(mt_test::approx(r.overall(2), 2.10 * kFinal, 1e-12) && mt_test::approx(r.overall(-1), kRev * kFinal, 1e-12), "overall ratios");
    CHECK(r.overall(0) == 0.0 && r.overall(7) == 0.0, "no gear 0 or 7");
    r.final_drive = 0;
    CHECK(mt_test::approx(r.overall(2), 2.10, 1e-12), "unknown final drive counts as 1");
}

void test_exclusions() {
    struct Case { const char* name; Inactive want; void (*set)(Rig&); };
    const Case cases[] = {
        { "on foot", Inactive::OnFoot, [](Rig& k) { k.w.seat = Seat::None; k.w.vehicle = 0; } },
        { "passenger", Inactive::Passenger, [](Rig& k) { k.w.seat = Seat::Passenger; } },
        { "pilot", Inactive::Aircraft, [](Rig& k) { k.w.seat = Seat::Pilot; k.w.aircraft = true; } },
        { "aircraft flag", Inactive::Aircraft, [](Rig& k) { k.w.aircraft = true; } },
        { "paused", Inactive::Paused, [](Rig& k) { k.w.in_play = false; } },
        { "automatic mode", Inactive::ModeAuto, [](Rig& k) { k.tune.mode = Mode::Automatic; } },
        { "drivetrain unavailable", Inactive::DrivetrainUnavailable, [](Rig& k) { k.w.dt_available = false; } },
        { "no reading", Inactive::NoReading, [](Rig& k) { k.r.valid = false; } },
        { "continuous ratio", Inactive::ContinuousRatio, [](Rig& k) { k.r.continuous_ratio = true; } },
        { "single speed", Inactive::NoGearbox, [](Rig& k) { k.r.forward_gears = 1; } },
        { "no engine", Inactive::NoGearbox, [](Rig& k) { k.r.engine_count = 0; } },
        { "menu open", Inactive::InputGated, [](Rig& k) { k.w.input_gated = true; } },
    };
    for (const Case& c : cases) {
        Rig k;
        c.set(k);
        k.in.up = true;
        k.in.pedal = 1.0;
        const Output& o = k.tick();
        CHECK(o.inactive == c.want, "%s: inactive %s", c.name, inactive_text(o.inactive));
        CHECK(!o.claim && !o.t.any(), "%s: holds and claims nothing", c.name);
        CHECK(o.ev.shift_started == 0 && o.ev.rumble == Rumble::None, "%s: no shift, no rumble", c.name);
    }
    // the HUD still shows the game's gear and rpm in automatic mode
    Rig k;
    k.tune.mode = Mode::Automatic;
    const Output& o = k.tick();
    CHECK(o.d.driving && o.d.have_reading && std::strcmp(o.d.gear, "2") == 0, "automatic: HUD has the game's gear (%s)", o.d.gear);
    // in a vehicle as a pilot the HUD is hidden
    k.w.seat = Seat::Pilot;
    k.w.aircraft = true;
    CHECK(!k.tick().d.driving, "pilot: no HUD");
}

void test_hold_and_limiter() {
    Rig k;
    const Output& o = k.tick();
    CHECK(o.inactive == Inactive::None && o.claim, "driving: active and claiming");
    CHECK(o.t.gear && o.t.gear_value == 2, "the car's gear is pinned (%d)", o.t.gear_value);
    CHECK(o.t.reverse_clamp, "reverse clamp held in a forward gear");
    CHECK(!o.t.clutch && o.t.throttle == ThrottleMode::None && !o.t.engine_match && !o.t.shift_time, "manual: game clutch and throttle");
    CHECK(o.t.limiter && mt_test::approx(o.t.limiter_rad_s, kLimit * 0.97, 1e-9) && mt_test::approx(o.t.limiter_band_rad_s, 300.0 / kRadToRpm, 1e-9),
          "limiter bounce at 97 %% of the limit, band 300 rpm (%.2f, %.2f)", o.t.limiter_rad_s, o.t.limiter_band_rad_s);
    // at the rev limit in a held gear: still the held gear and the limiter, no upshift
    k.r.engine_rad_s = kLimit;
    for (int i = 0; i < 30; ++i) k.tick();
    CHECK(k.o.t.gear_value == 2 && k.o.t.limiter && k.o.ev.shift_started == 0, "at the limiter: gear 2 held, bounce target, no upshift");
    CHECK(k.o.d.shift_light, "shift light on at the limiter");
    k.r.engine_rad_s = kLimit * 0.5;
    CHECK(!k.tick().d.shift_light, "shift light off at half revs");
    // a car that enters mid-shift is pinned to its target gear
    Rig m;
    m.r.target_gear = 3;
    m.r.shifting = true;
    CHECK(m.tick().t.gear_value == 3, "entering mid-shift pins the target gear");
}

void test_upshift_timing(int shift_ms) {
    Rig k;
    k.tune.shift_time_ms = shift_ms;
    k.tick();
    const double t0 = k.w.now_ms + 16.0;
    const Output& a = k.up();
    CHECK(a.ev.shift_started == 1 && k.g.phase() == Phase::Engage, "%d ms: upshift starts", shift_ms);
    CHECK(a.t.gear && a.t.gear_value == 3 && a.t.clutch && a.t.clutch_value == 0.0, "%d ms: gear 3 pinned, clutch exactly 0", shift_ms);
    CHECK(a.t.throttle == ThrottleMode::Absolute && a.t.throttle_value == 0.0, "%d ms: torque cut", shift_ms);
    CHECK(a.t.engine_match && a.t.engine_match_gear == 3, "%d ms: engine matched to gear 3 while open", shift_ms);
    const double open = shift_ms * 0.4 / 1000.0;
    CHECK(a.t.shift_time && mt_test::approx(a.t.shift_time_s, open, 1e-9), "%d ms: shift time %.3f s", shift_ms, a.t.shift_time_s);
    CHECK(!a.t.limiter, "%d ms: no limiter during the shift", shift_ms);
    // the car engages the gear after the open time
    double engaged_at = 0;
    while (k.w.now_ms - t0 < 2000) {
        if (k.w.now_ms - t0 >= shift_ms * 0.4) k.engage(3);
        k.tick(4);
        if (k.o.ev.engaged_gear == 3) { engaged_at = k.w.now_ms; break; }
    }
    CHECK(engaged_at > 0 && k.o.ev.rumble == Rumble::Shift, "%d ms: engaged with a rumble", shift_ms);
    CHECK(k.g.phase() == Phase::Close && k.o.t.clutch && k.o.t.clutch_value == 0.0, "%d ms: clutch starts closing from 0", shift_ms);
    // half way through the close: clutch and power at one half
    const double close_ms = shift_ms * 0.6;
    k.tick(close_ms / 2);
    CHECK(mt_test::approx(k.o.t.clutch_value, 0.5, 1e-6) && k.o.t.throttle == ThrottleMode::Scale && mt_test::approx(k.o.t.throttle_value, 0.5, 1e-6),
          "%d ms: half closed (clutch %.3f, throttle scale %.3f)", shift_ms, k.o.t.clutch_value, k.o.t.throttle_value);
    k.tick(close_ms / 2 + 0.5);
    CHECK(k.g.phase() == Phase::Close && k.o.t.clutch_value == 1.0 && k.o.t.throttle_value == 1.0, "%d ms: clutch fully closed at the end", shift_ms);
    const double total = k.w.now_ms - t0;
    k.tick();
    CHECK(k.g.phase() == Phase::Hold && k.g.held_gear() == 3 && !k.o.t.clutch && k.o.t.throttle == ThrottleMode::None,
          "%d ms: done, gear 3 held, clutch and throttle back to the game", shift_ms);
    CHECK(total >= shift_ms && total <= shift_ms + 20, "%d ms preset: shift took %.0f ms", shift_ms, total);
}

void test_downshift() {
    // rev match on: blip and engine target, longer shift
    Rig k;
    k.r = car(3);
    k.r.engine_rad_s = 400.0;
    k.tick();
    const Output& a = k.down();
    CHECK(a.ev.shift_started == -1 && a.t.gear_value == 2, "downshift 3 -> 2 starts");
    CHECK(mt_test::approx(a.ev.predicted_rpm, rev_match_rpm(400.0, 2.10 * kFinal, 1.55 * kFinal), 1e-6),
          "rev-match rpm from the readings: %.1f", a.ev.predicted_rpm);
    CHECK(a.t.throttle == ThrottleMode::Absolute && mt_test::approx(a.t.throttle_value, 0.70, 1e-12), "throttle blip 0.70");
    CHECK(a.t.engine_match && a.t.engine_match_gear == 2, "engine matched to gear 2");
    CHECK(mt_test::approx(a.t.shift_time_s, 0.180 * 1.2 * 0.4, 1e-9), "downshift open time %.4f", a.t.shift_time_s);
    // rev match off: no blip, no engine target
    Rig m;
    m.tune.rev_match = false;
    m.r = car(3);
    m.r.engine_rad_s = 400.0;
    m.tick();
    const Output& b = m.down();
    CHECK(b.ev.shift_started == -1 && b.t.throttle_value == 0.0 && !b.t.engine_match, "rev match off: cut only");
    // the upshift is always matched (a perfect clutch)
    m.tick();
    m.engage(2);
    for (int i = 0; i < 40; ++i) m.tick();
    CHECK(m.up().t.engine_match, "upshift matched even with rev_match off");
}

void test_missed_shifts() {
    // over-rev: 600 rad/s in 3rd -> 812.9 rad/s = 7763 rpm > 6494 + 300
    Rig k;
    k.r = car(3);
    k.r.engine_rad_s = 600.0;
    k.tick();
    const Output& a = k.down();
    CHECK(a.ev.missed == Missed::OverRev && a.ev.rumble == Rumble::Missed && a.ev.shift_started == 0, "over-rev downshift refused (%s)", missed_text(a.ev.missed));
    CHECK(a.t.gear_value == 3 && k.g.phase() == Phase::Hold, "stays in gear 3");
    CHECK(a.ev.predicted_rpm > 7700 && a.ev.predicted_rpm < 7800, "predicted %.0f rpm", a.ev.predicted_rpm);
    // just inside the margin: 520 rad/s -> 6728 rpm <= 6794
    Rig m;
    m.r = car(3);
    m.r.engine_rad_s = 520.0;
    m.tick();
    CHECK(m.down().ev.shift_started == -1, "downshift inside the margin allowed");
    // top gear
    Rig t;
    t.r = car(6);
    t.tick();
    CHECK(t.up().ev.missed == Missed::TopGear, "no gear above 6th");
    // a gear that never engages: missed, the old gear is held again
    Rig n;
    n.tick();
    n.up();
    for (int i = 0; i < 60; ++i) n.tick();
    CHECK(n.g.held_gear() == 2 && n.g.phase() == Phase::Hold && n.o.t.gear_value == 2, "not engaged: back to 2 (%d)", n.g.held_gear());
    bool saw = false;
    Rig q;
    q.tick();
    q.up();
    for (int i = 0; i < 60 && !saw; ++i) saw = q.tick().ev.missed == Missed::NotEngaged && q.o.ev.rumble == Rumble::Missed;
    CHECK(saw, "not engaged: reported as a missed shift with a rumble");
}

void test_reverse() {
    Rig k;
    k.r = car(1);
    k.w.speed_mps = 0.5;
    k.r.engine_rad_s = kIdle;
    k.tick();
    const Output& a = k.down();
    CHECK(a.ev.shift_started == -1 && a.t.gear_value == -1, "1 -> R near a standstill");
    k.engage(-1);
    for (int i = 0; i < 30; ++i) k.tick();
    CHECK(k.g.held_gear() == -1 && k.o.t.gear_value == -1 && k.o.t.reverse_clamp && !k.o.t.limiter, "R held, reverse clamp, no limiter");
    CHECK(std::strcmp(k.o.d.gear, "R") == 0, "HUD shows R");
    CHECK(k.down().ev.missed == Missed::NoLowerGear, "nothing below R");
    const Output& b = k.up();
    CHECK(b.ev.shift_started == 1 && b.t.gear_value == 1, "R -> 1 near a standstill");
    // too fast
    Rig f;
    f.r = car(1);
    f.w.speed_mps = 8.0;
    f.r.engine_rad_s = locked_engine(f.r, 8.0);
    f.tick();
    CHECK(f.down().ev.missed == Missed::TooFastForReverse, "1 -> R refused at 29 km/h");
    // no reverse gear
    Rig n;
    n.r = car(1);
    n.r.has_reverse = false;
    n.w.speed_mps = 0;
    n.tick();
    CHECK(n.down().ev.missed == Missed::NoReverse, "no reverse gear");
    // speed unknown: only at idle
    Rig u;
    u.r = car(1);
    u.w.speed_mps = NAN;
    u.r.engine_rad_s = kIdle;
    u.tick();
    CHECK(u.down().ev.shift_started == -1, "speed unknown, engine at idle: R allowed");
    Rig v;
    v.r = car(1);
    v.w.speed_mps = NAN;
    v.r.engine_rad_s = 300;
    v.tick();
    CHECK(v.down().ev.missed == Missed::TooFastForReverse, "speed unknown, engine at 300 rad/s: refused");
}

void test_clutch_mode() {
    // pedal fully pressed: N on the HUD, clutch exactly 0, no throttle target (neutral revving is free)
    Rig k;
    k.tune.mode = Mode::ManualClutch;
    k.in.pedal = 1.0;
    k.tick();
    CHECK(k.o.t.clutch && k.o.t.clutch_value == 0.0 && k.o.t.throttle == ThrottleMode::None, "pedal in: clutch 0, throttle free");
    CHECK(k.o.t.limiter, "pedal in: the limiter still bounces");
    CHECK(std::strcmp(k.o.d.gear, "N") == 0, "pedal in: HUD shows N");
    // shift with the pedal in: at once, no shift-time target, no torque cut
    const Output& a = k.up();
    CHECK(a.ev.shift_started == 1 && k.g.held_gear() == 3 && k.g.phase() == Phase::Hold && a.t.gear_value == 3 && !a.t.shift_time &&
              a.t.throttle == ThrottleMode::None && a.ev.rumble == Rumble::Shift,
          "pedal shift is immediate");
    // a pedal downshift with rev_match: engine matched for clutch_match_ms
    const Output& b = k.down();
    CHECK(b.ev.shift_started == -1 && k.g.phase() == Phase::PedalMatch && b.t.engine_match && b.t.engine_match_gear == 2, "pedal downshift matched");
    k.tick(160);
    CHECK(k.g.phase() == Phase::Hold && !k.o.t.engine_match, "match window over after 150 ms");
    // clutch kick / launch: release a digital pedal: the clutch closes no faster than clutch_release_ms
    k.in.pedal = 0.0;
    k.tick(16);
    CHECK(k.o.t.clutch && mt_test::approx(k.o.t.clutch_value, 16.0 / 60.0, 1e-9), "release ramp after 16 ms: %.3f", k.o.t.clutch_value);
    CHECK(std::strcmp(k.o.d.gear, "2") == 0, "pedal out: HUD shows the gear");
    k.tick(16);
    k.tick(16);
    k.tick(16);
    CHECK(!k.o.t.clutch, "after 64 ms the clutch is back to the game");
    // analog pedal half way: half engagement
    k.in.pedal = 0.475;
    k.tick();
    CHECK(k.o.t.clutch && mt_test::approx(k.o.t.clutch_value, 0.5, 1e-9), "analog half pedal = 0.5");
    // shift without the pedal: the automatic sequence, clutchless_factor times longer
    Rig m;
    m.tune.mode = Mode::ManualClutch;
    m.tick();
    const Output& c = m.up();
    CHECK(c.ev.shift_started == 1 && m.g.phase() == Phase::Engage && mt_test::approx(c.t.shift_time_s, 0.180 * 2.0 * 0.4, 1e-9),
          "clutchless shift in clutch mode: open %.3f s", c.t.shift_time_s);
    m.engage(3);
    m.tick();
    // the player presses the pedal half way during the close: the pedal caps the clutch
    m.in.pedal = 0.475;
    m.tick(200);
    CHECK(m.g.phase() == Phase::Close && mt_test::approx(m.o.t.clutch_value, 0.5, 1e-9), "pedal caps the closing clutch (%.3f)", m.o.t.clutch_value);
}

void test_queue_and_lifecycle() {
    // a second upshift during a shift runs when the first ends
    Rig k;
    k.tick();
    k.up();
    k.in.up = true;
    k.tick();
    CHECK(k.g.pending() == 1, "second request queued");
    k.engage(3);
    for (int i = 0; i < 20 && k.o.ev.shift_started == 0; ++i) k.tick();
    CHECK(k.o.ev.shift_started == 1 && k.o.t.gear_value == 4, "queued upshift to 4 runs after the first");
    // a new vehicle starts from its own gear
    Rig v;
    v.tick();
    v.up();
    v.w.vehicle = 0x2000;
    v.r = car(1);
    v.tick();
    CHECK(v.g.held_gear() == 1 && v.g.phase() == Phase::Hold && v.o.t.gear_value == 1, "new vehicle: its own gear, no shift");
    // paused keeps the held gear; on foot forgets it
    Rig p;
    p.tick();
    p.up();
    p.engage(3);
    for (int i = 0; i < 20; ++i) p.tick();
    p.w.in_play = false;
    CHECK(!p.tick().t.any(), "paused: nothing held");
    p.w.in_play = true;
    p.r = car(2);   // the reading may lag; the held gear wins
    CHECK(p.tick().t.gear_value == 3, "after the pause: gear 3 again (%d)", p.o.t.gear_value);
    p.w.seat = Seat::None;
    p.tick();
    p.w.seat = Seat::Driver;
    CHECK(p.tick().t.gear_value == 2, "on foot and back: the car's gear");
    // switching to automatic drops every target at once
    Rig a;
    a.tick();
    a.up();
    a.tune.mode = Mode::Automatic;
    CHECK(!a.tick().t.any() && !a.o.claim && a.g.phase() == Phase::Hold, "automatic: everything released mid-shift");
}

void test_wheel_factor() {
    Rig k;
    k.r = car(4);
    for (int i = 0; i < 40; ++i) {
        k.w.speed_mps = 20.0 + i * 0.25;
        k.r.engine_rad_s = locked_engine(k.r, k.w.speed_mps);
        k.tick();
    }
    CHECK(mt_test::approx(k.g.wheel_factor(), 1.0 / kWheelR, 1e-6), "wheel factor %.4f", k.g.wheel_factor());
    const double top = kLimit / (0.80 * kFinal / kWheelR);
    CHECK(mt_test::approx(k.o.d.top_speed_mps, top, 1e-3), "top speed estimate %.2f m/s (%.2f)", k.o.d.top_speed_mps, top);
    // clutch slipping: the prediction uses the learned factor and the speed, not the engine
    k.r.clutch_engagement = 0.3;
    k.r.engine_rad_s = 650;
    k.w.speed_mps = 20.0;
    const Output& a = k.down();
    const double want = 20.0 / kWheelR * 1.55 * kFinal * kRadToRpm;
    CHECK(mt_test::approx(a.ev.predicted_rpm, want, 0.5), "slipping clutch: predicted %.1f rpm (%.1f)", a.ev.predicted_rpm, want);
}

}  // namespace

void run_gearbox_tests() {
    test_helpers();
    test_exclusions();
    test_hold_and_limiter();
    test_upshift_timing(180);
    test_upshift_timing(100);   // race
    test_upshift_timing(250);   // street
    test_downshift();
    test_missed_shifts();
    test_reverse();
    test_clutch_mode();
    test_queue_and_lifecycle();
    test_wheel_factor();
}
