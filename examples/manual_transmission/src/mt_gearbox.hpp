// Manual transmission: the shift state machine. Pure C++20: no SDK calls. The plugin (manual_transmission.cpp) turns
// the SDK's readings into World / Drivetrain / Controls once per script tick, calls Gearbox::step, and sends the
// returned Targets through g6_drivetrain_api.set_targets. Tests drive it with made-up readings.
//
// Units: engine speed rad/s (RPM = rad/s x kRadToRpm); clutch 0 open .. 1 closed (the drivetrain's unit); the clutch
// PEDAL 0 released .. 1 pressed (an input); speed m/s; time ms of game time (pauses with the game).
// Gear numbers as the drivetrain API: -1 reverse, 1..N forward, never 0 (neutral = clutch open).
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include "mt_tuning.hpp"

namespace mt {

inline constexpr double kRadToRpm = 9.549296585513720;
inline constexpr double kKmhPerMps = 3.6;
inline constexpr int kMaxForwardGears = 15;
inline constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

enum class Seat : std::uint8_t { None, Driver, Pilot, Passenger };

// What the plugin knows about the player this tick (vehicle-state API, a speed native, drivetrain status).
struct World {
    double now_ms = 0;            // game time
    Seat seat = Seat::None;
    bool in_play = false;
    bool aircraft = false;
    std::uint64_t vehicle = 0;    // opaque vehicle id, 0 = none
    bool dt_available = false;    // g6_dt_status.available
    double speed_mps = kNaN;      // GET_ENTITY_SPEED of the player's vehicle; NaN = unknown
    bool input_gated = false;     // a menu has the input (overlay menu or another owner's input modal), window in the
                                  // background, or the runtime stops (g6_input_frame.gate != 0)
};

// One drivetrain reading (g6_dt_reading), ratios already mapped to gear numbers.
struct Drivetrain {
    bool valid = false;
    int gear = 0, target_gear = 0;           // -1, 1..N; 0 = not a numbered gear
    int forward_gears = 0;
    bool has_reverse = false;
    std::array<double, kMaxForwardGears> forward_ratio{};   // |ratio| of gear 1..N at [0..N-1]
    double reverse_ratio = 0;                // |ratio| of reverse, 0 = none
    double final_drive = 0;                  // 0 or not finite = unknown (treated as 1: it cancels in every ratio of ratios)
    double engine_rad_s = 0, idle_rad_s = 0, redline_rad_s = 0, rev_limit_rad_s = 0;
    double clutch_engagement = 1;
    bool shifting = false;
    bool continuous_ratio = false;
    int engine_count = 1;

    // |overall ratio| (gearbox x final drive) of a gear number; 0 when the gear does not exist.
    double overall(int g) const {
        const double fd = std::isfinite(final_drive) && final_drive > 0 ? final_drive : 1.0;
        if (g == -1) return has_reverse ? reverse_ratio * fd : 0.0;
        if (g >= 1 && g <= forward_gears && g <= kMaxForwardGears) return forward_ratio[static_cast<size_t>(g - 1)] * fd;
        return 0.0;
    }
};

struct Controls {
    bool up = false;          // shift-up action pressed this tick (just_pressed)
    bool down = false;
    double pedal = 0;         // clutch action value 0 released .. 1 pressed (a button reads 0 or 1)
};

enum class ThrottleMode : std::uint8_t { None, Absolute, Scale };

// The drivetrain targets to hold this tick (G6_DT_*). A target absent here is cleared by the plugin.
struct Targets {
    bool gear = false;            int gear_value = 0;
    bool clutch = false;          double clutch_value = 1;
    ThrottleMode throttle = ThrottleMode::None;
    double throttle_value = 0, throttle_min = -1, throttle_max = 1;
    bool limiter = false;         double limiter_rad_s = 0, limiter_band_rad_s = 0;
    bool reverse_clamp = false;   // G6_DT_REVCLAMP_FORWARD_GEARS
    bool engine_match = false;    int engine_match_gear = 0;
    bool shift_time = false;      double shift_time_s = 0;
    bool any() const { return gear || clutch || throttle != ThrottleMode::None || limiter || reverse_clamp || engine_match || shift_time; }
};

// Why the mod does nothing this tick (holds nothing, claims nothing).
enum class Inactive : std::uint8_t {
    None, OnFoot, Paused, Passenger, Aircraft, ModeAuto, DrivetrainUnavailable, NoReading, ContinuousRatio, NoGearbox,
    InputGated
};
const char* inactive_text(Inactive why);

enum class Rumble : std::uint8_t { None, Shift, Missed };

enum class Missed : std::uint8_t { None, TopGear, NoLowerGear, TooFastForReverse, NoReverse, OverRev, NotEngaged };
const char* missed_text(Missed why);

struct Events {
    int shift_started = 0;        // +1 up, -1 down (this tick)
    int engaged_gear = 0;         // the gear that engaged this tick (0 none)
    Missed missed = Missed::None;
    Rumble rumble = Rumble::None;
    double predicted_rpm = kNaN;  // for a downshift: the engine speed after it (rev match), when known
};

// What the HUD shows.
struct Display {
    bool driving = false;         // driver seat, in play, not an aircraft
    bool have_reading = false;
    char gear[3] = { '-', 0, 0 }; // "R", "N", "1".."15", "-" (unknown)
    double rpm = 0;
    double redline_rpm = kNaN, rev_limit_rpm = kNaN;
    int forward_gears = 0;
    bool shift_light = false;
    double speed_mps = kNaN;
    double top_speed_mps = kNaN;  // estimated from the rev limit, the top gear and the learned wheel factor
};

struct Output {
    Inactive inactive = Inactive::OnFoot;
    bool claim = false;           // claim the three actions (keep them from the game)
    Targets t;
    Events ev;
    Display d;
};

enum class Phase : std::uint8_t { Hold, Engage, Close, PedalMatch };

// ---- pure helpers (unit-tested on their own)

// Engine speed after a shift with the clutch locked before it: engine x overall(new) / overall(old), in RPM.
// NaN when a ratio is unknown.
double rev_match_rpm(double engine_rad_s, double overall_new, double overall_old);

// Clutch target (0 open .. 1 closed) for a pedal position (0 released .. 1 pressed): the dead zone at the top of the
// travel reads released, `full` and beyond read EXACTLY 0 (a shift needs exactly 0), linear between.
double pedal_to_clutch(double pedal, double deadzone, double full);

class Gearbox {
public:
    Output step(const Tuning& tune, const World& w, const Drivetrain& r, const Controls& in);

    // for tests and the HUD
    int held_gear() const { return held_; }
    Phase phase() const { return phase_; }
    double wheel_factor() const { return k_; }    // gearbox-side wheel rad/s per m/s of vehicle speed (NaN unknown)
    int pending() const { return pending_; }

private:
    void reset_vehicle(std::uint64_t vehicle);
    // gearbox-side wheel speed (rad/s at the gearbox input divided by the overall ratio); NaN when unknown
    double wheel_rad_s(const Drivetrain& r, const World& w) const;
    bool slow_for_reverse(const Tuning& tune, const World& w, const Drivetrain& r) const;
    void request(int dir, const Tuning& tune, const World& w, const Drivetrain& r, const Controls& in, double pedal, Output& out);
    void hold_targets(const Tuning& tune, const Drivetrain& r, Output& out) const;

    std::uint64_t vehicle_ = 0;
    int held_ = 0;                 // the gear the mod holds; 0 = take the car's gear at the next active tick
    Phase phase_ = Phase::Hold;
    int from_ = 0, to_ = 0;
    double t0_ = 0, t_close_ = 0;  // shift start, clutch-close start
    double open_s_ = 0, close_s_ = 0;
    bool close_done_ = false;      // the clutch target 1 was sent: the next tick hands the clutch back
    bool pedal_shift_ = false;     // manual_clutch shift with the pedal not fully pressed: the pedal caps the close
    int pending_ = 0;              // one request (+1/-1) made during a shift, run when it ends
    double k_ = kNaN;              // learned wheel factor
    int k_samples_ = 0;
    double top_speed_ = kNaN;      // frozen once per vehicle
    double last_clutch_ = 1;       // last pedal clutch target (release-rate limit)
    double last_ms_ = kNaN;
};

}  // namespace mt
