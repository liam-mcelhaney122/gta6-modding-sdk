// Manual transmission: the shift state machine (mt_gearbox.hpp). No SDK calls.
//
// How a shift is built (Forza-style, all through drivetrain TARGETS that the runtime applies per physics substep):
//   Engage  gear target = new gear; clutch target = 0 (a new gear engages only at engagement exactly 0);
//           shift-time target = the open part of the shift; throttle: absolute 0 (torque cut) on an upshift, the blip
//           value on a downshift with rev_match; engine target MATCH_GEAR(new gear) on every upshift and on a
//           downshift with rev_match (it applies only while the clutch is open, so the revs meet the gearbox).
//           Ends when the reading shows the new gear (or, after engage_timeout_ms, as a missed shift: old gear back).
//   Close   clutch target ramps 0 -> 1 over the rest of the shift time while the throttle is scaled by the same ramp
//           (power comes back with the clutch). In manual_clutch the pedal caps the ramp.
//   Hold    gear target = the held gear (blocks the game's automatic and instant upshifts); limiter target (bounce)
//           in forward gears; reverse clamp (brake never drives a forward gear forward). In manual_clutch the pedal
//           drives the clutch target; with the pedal fully up the clutch is handed back to the game.
#include "mt_gearbox.hpp"

#include <algorithm>

namespace mt {

const char* inactive_text(Inactive why) {
    switch (why) {
    case Inactive::None: return "active";
    case Inactive::OnFoot: return "on foot";
    case Inactive::Paused: return "not in play (paused)";
    case Inactive::Passenger: return "passenger";
    case Inactive::Aircraft: return "aircraft";
    case Inactive::ModeAuto: return "automatic mode";
    case Inactive::DrivetrainUnavailable: return "drivetrain unavailable";
    case Inactive::NoReading: return "no drivetrain reading for this vehicle";
    case Inactive::ContinuousRatio: return "continuous-ratio vehicle";
    case Inactive::NoGearbox: return "no gearbox to shift (single speed or no engine: electric?)";
    case Inactive::InputGated: return "a menu has the input (or the game window is in the background)";
    }
    return "?";
}

const char* missed_text(Missed why) {
    switch (why) {
    case Missed::None: return "none";
    case Missed::TopGear: return "already in top gear";
    case Missed::NoLowerGear: return "no gear below reverse";
    case Missed::TooFastForReverse: return "too fast to change between reverse and first";
    case Missed::NoReverse: return "this vehicle has no reverse gear";
    case Missed::OverRev: return "the downshift would pass the rev limit";
    case Missed::NotEngaged: return "the gear did not engage in time";
    }
    return "?";
}

double rev_match_rpm(double engine_rad_s, double overall_new, double overall_old) {
    if (!std::isfinite(engine_rad_s) || !std::isfinite(overall_new) || !std::isfinite(overall_old) || overall_new <= 0 ||
        overall_old <= 0)
        return kNaN;
    return engine_rad_s * overall_new / overall_old * kRadToRpm;
}

double pedal_to_clutch(double pedal, double deadzone, double full) {
    if (!std::isfinite(pedal)) return 1.0;
    if (pedal >= full) return 0.0;
    if (pedal <= deadzone || full <= deadzone) return 1.0;
    return 1.0 - (pedal - deadzone) / (full - deadzone);
}

namespace {

bool gear_exists(const Drivetrain& r, int g) { return g == -1 ? r.has_reverse : (g >= 1 && g <= r.forward_gears); }

void gear_text(char out[3], int g) {
    if (g == -1) { out[0] = 'R'; out[1] = 0; }
    else if (g >= 1 && g <= 9) { out[0] = static_cast<char>('0' + g); out[1] = 0; }
    else if (g >= 10 && g <= 99) { out[0] = static_cast<char>('0' + g / 10); out[1] = static_cast<char>('0' + g % 10); }
    else { out[0] = '-'; out[1] = 0; }
    out[2] = 0;
}

double limit_rad_s(const Drivetrain& r) {
    if (std::isfinite(r.rev_limit_rad_s) && r.rev_limit_rad_s > 0) return r.rev_limit_rad_s;
    if (std::isfinite(r.redline_rad_s) && r.redline_rad_s > 0) return r.redline_rad_s;
    return kNaN;
}

}  // namespace

void Gearbox::reset_vehicle(std::uint64_t vehicle) {
    vehicle_ = vehicle;
    held_ = 0;
    phase_ = Phase::Hold;
    pending_ = 0;
    k_ = kNaN;
    k_samples_ = 0;
    top_speed_ = kNaN;
    last_clutch_ = 1;
}

double Gearbox::wheel_rad_s(const Drivetrain& r, const World& w) const {
    const double o = r.overall(r.gear);
    const bool above_idle = !(r.idle_rad_s > 0) || r.engine_rad_s > r.idle_rad_s * 1.05;   // at idle the clamp, not the wheels, sets it
    if (o > 0 && r.clutch_engagement >= 0.98 && !r.shifting && std::isfinite(r.engine_rad_s) && above_idle) return r.engine_rad_s / o;
    if (std::isfinite(k_) && std::isfinite(w.speed_mps)) return k_ * w.speed_mps;
    return kNaN;
}

bool Gearbox::slow_for_reverse(const Tuning& tune, const World& w, const Drivetrain& r) const {
    if (std::isfinite(w.speed_mps)) return std::fabs(w.speed_mps) * kKmhPerMps <= tune.reverse_max_kmh;
    // speed unknown: only with the engine near idle (uncalibrated fallback)
    return r.idle_rad_s > 0 && r.engine_rad_s <= r.idle_rad_s * 1.15;
}

void Gearbox::hold_targets(const Tuning& tune, const Drivetrain& r, Output& out) const {
    out.t.gear = true;
    out.t.gear_value = held_;
    out.t.reverse_clamp = true;
    const double lim = limit_rad_s(r);
    if (held_ >= 1 && std::isfinite(lim)) {
        out.t.limiter = true;
        out.t.limiter_rad_s = lim * tune.limiter_fraction;
        out.t.limiter_band_rad_s = tune.limiter_band_rpm / kRadToRpm;
    }
}

void Gearbox::request(int dir, const Tuning& tune, const World& w, const Drivetrain& r, const Controls&, double pedal, Output& out) {
    const int from = held_;
    int to = 0;
    Missed miss = Missed::None;
    if (dir > 0) {
        if (from == -1) {
            if (slow_for_reverse(tune, w, r)) to = 1;
            else miss = Missed::TooFastForReverse;
        } else if (from >= r.forward_gears) {
            miss = Missed::TopGear;
        } else {
            to = from + 1;
        }
    } else {
        if (from == -1) {
            miss = Missed::NoLowerGear;
        } else if (from == 1) {
            if (!r.has_reverse) miss = Missed::NoReverse;
            else if (!slow_for_reverse(tune, w, r)) miss = Missed::TooFastForReverse;
            else to = -1;
        } else {
            to = from - 1;
            const double wheel = wheel_rad_s(r, w);
            const double predicted = std::isfinite(wheel) ? wheel * r.overall(to) * kRadToRpm : kNaN;
            out.ev.predicted_rpm = predicted;
            const double lim = limit_rad_s(r) * kRadToRpm;
            if (std::isfinite(predicted) && std::isfinite(lim) && predicted > lim + tune.overrev_margin_rpm) {
                miss = Missed::OverRev;
                to = 0;
            }
        }
    }
    if (miss != Missed::None || !gear_exists(r, to)) {
        out.ev.missed = miss != Missed::None ? miss : Missed::NoLowerGear;
        out.ev.rumble = Rumble::Missed;
        return;
    }
    out.ev.shift_started = dir;
    from_ = from;
    to_ = to;
    t0_ = w.now_ms;
    if (tune.mode == Mode::ManualClutch && pedal >= tune.clutch_full) {
        // the player holds the clutch fully open: the gear engages at once, the player closes the clutch
        held_ = to;
        out.ev.engaged_gear = to;
        out.ev.rumble = Rumble::Shift;
        phase_ = (dir < 0 && to >= 1 && tune.rev_match && tune.clutch_match_ms > 0) ? Phase::PedalMatch : Phase::Hold;
        return;
    }
    double total_s = tune.shift_time_ms / 1000.0;
    if (dir < 0) total_s *= tune.downshift_factor;
    if (tune.mode == Mode::ManualClutch) total_s *= tune.clutchless_factor;
    open_s_ = total_s * tune.open_share;
    close_s_ = total_s - open_s_;
    pedal_shift_ = tune.mode == Mode::ManualClutch;
    phase_ = Phase::Engage;
}

Output Gearbox::step(const Tuning& tune, const World& w, const Drivetrain& r, const Controls& in) {
    Output out;
    const double now = w.now_ms;
    const double dt_ms = std::isfinite(last_ms_) ? std::max(0.0, now - last_ms_) : 0.0;
    last_ms_ = now;
    if (w.vehicle != vehicle_) reset_vehicle(w.vehicle);

    Display& d = out.d;
    d.driving = w.seat == Seat::Driver && w.in_play && !w.aircraft;
    d.speed_mps = w.speed_mps;
    const bool reading = d.driving && w.dt_available && r.valid;
    if (reading) {
        d.have_reading = true;
        d.rpm = std::isfinite(r.engine_rad_s) ? r.engine_rad_s * kRadToRpm : 0.0;
        if (r.redline_rad_s > 0) d.redline_rpm = r.redline_rad_s * kRadToRpm;
        if (r.rev_limit_rad_s > 0) d.rev_limit_rpm = r.rev_limit_rad_s * kRadToRpm;
        d.forward_gears = r.forward_gears;
        gear_text(d.gear, r.gear);
        const double lim = limit_rad_s(r);
        d.shift_light = std::isfinite(lim) && r.engine_rad_s >= lim * tune.shift_light_fraction;

        // learn the wheel factor while the clutch is locked and the car moves (it also gives the speedometer's scale)
        const double o = r.overall(r.gear);
        if (o > 0 && r.clutch_engagement >= 0.98 && !r.shifting && std::isfinite(w.speed_mps) && w.speed_mps > 2.0 &&
            (!(r.idle_rad_s > 0) || r.engine_rad_s > r.idle_rad_s * 1.05)) {
            const double kn = r.engine_rad_s / o / w.speed_mps;
            if (kn >= 0.5 && kn <= 20.0) {
                k_ = std::isfinite(k_) ? k_ + 0.2 * (kn - k_) : kn;
                ++k_samples_;
            }
        }
        if (!std::isfinite(top_speed_) && k_samples_ >= 20 && std::isfinite(lim) && r.overall(r.forward_gears) > 0)
            top_speed_ = lim / (r.overall(r.forward_gears) * k_);
    }
    d.top_speed_mps = top_speed_;

    Inactive why = Inactive::None;
    if (!w.in_play) why = Inactive::Paused;
    else if (w.seat == Seat::Pilot || w.aircraft) why = Inactive::Aircraft;
    else if (w.seat == Seat::Passenger) why = Inactive::Passenger;
    else if (w.seat != Seat::Driver) why = Inactive::OnFoot;
    else if (tune.mode == Mode::Automatic) why = Inactive::ModeAuto;
    else if (!w.dt_available) why = Inactive::DrivetrainUnavailable;
    else if (r.continuous_ratio) why = Inactive::ContinuousRatio;
    else if (!r.valid) why = Inactive::NoReading;
    else if (r.forward_gears < 2 || r.engine_count == 0 || r.overall(1) <= 0) why = Inactive::NoGearbox;
    // A menu open: hold nothing (no gear pin, no open clutch, no throttle cut), so the car is never left in a forced
    // state while the player cannot shift; the game drives it as an automatic until the menu closes, then the mod
    // takes the car's gear again.
    else if (w.input_gated) why = Inactive::InputGated;

    if (why != Inactive::None) {
        phase_ = Phase::Hold;
        pending_ = 0;
        last_clutch_ = 1;
        // paused or briefly a passenger of the same car: keep the held gear for when the player drives again
        if (why != Inactive::Paused && why != Inactive::Passenger) held_ = 0;
        out.inactive = why;
        return out;
    }
    out.inactive = Inactive::None;
    out.claim = true;

    if (!gear_exists(r, held_)) {
        held_ = gear_exists(r, r.target_gear) ? r.target_gear : (gear_exists(r, r.gear) ? r.gear : 1);
    }
    const bool clutch_mode = tune.mode == Mode::ManualClutch;
    const double pedal = clutch_mode && std::isfinite(in.pedal) ? std::clamp(in.pedal, 0.0, 1.0) : 0.0;

    // progress of a shift in flight (this tick's reading)
    switch (phase_) {
    case Phase::Engage:
        if (r.gear == to_ && !r.shifting) {
            held_ = to_;
            phase_ = Phase::Close;
            close_done_ = false;
            t_close_ = now;
            out.ev.engaged_gear = to_;
            out.ev.rumble = Rumble::Shift;
        } else if (now - t0_ > open_s_ * 1000.0 + tune.engage_timeout_ms) {
            held_ = from_;
            phase_ = Phase::Hold;
            pending_ = 0;
            out.ev.missed = Missed::NotEngaged;
            out.ev.rumble = Rumble::Missed;
        }
        break;
    case Phase::Close:
        if (close_done_) phase_ = Phase::Hold;
        break;
    case Phase::PedalMatch:
        if (now - t0_ >= tune.clutch_match_ms) phase_ = Phase::Hold;
        break;
    case Phase::Hold:
        break;
    }

    // requests: one is queued while a shift is in flight and runs when it ends
    int req = in.up && !in.down ? 1 : (in.down && !in.up ? -1 : 0);
    if (phase_ == Phase::Hold || phase_ == Phase::PedalMatch) {
        if (req == 0) req = pending_;
        pending_ = 0;
        if (req != 0 && out.ev.rumble != Rumble::Missed) request(req, tune, w, r, in, pedal, out);
    } else if (req != 0) {
        pending_ = req;
    }

    // targets of this tick
    Targets& t = out.t;
    switch (phase_) {
    case Phase::Engage: {
        const bool down = to_ < from_ ? (from_ != -1) : (to_ == -1);   // 1 -> R counts as down, R -> 1 as up
        t.gear = true;
        t.gear_value = to_;
        t.clutch = true;
        t.clutch_value = 0.0;
        t.shift_time = true;
        t.shift_time_s = std::max(0.001, open_s_);
        t.throttle = ThrottleMode::Absolute;
        t.throttle_value = down && tune.rev_match ? tune.blip_throttle : 0.0;
        t.engine_match = !down || tune.rev_match;
        t.engine_match_gear = to_;
        t.reverse_clamp = true;
        last_clutch_ = 0.0;
        break;
    }
    case Phase::Close: {
        const double x = close_s_ > 0 ? std::clamp((now - t_close_) / (close_s_ * 1000.0), 0.0, 1.0) : 1.0;
        double c = x;
        if (pedal_shift_ && clutch_mode) c = std::min(c, pedal_to_clutch(pedal, tune.clutch_deadzone, tune.clutch_full));
        t.gear = true;
        t.gear_value = to_;
        t.clutch = true;
        t.clutch_value = c;
        t.throttle = ThrottleMode::Scale;
        t.throttle_value = x;
        t.throttle_min = -1.0;
        t.throttle_max = 1.0;
        t.reverse_clamp = true;
        last_clutch_ = c;
        close_done_ = x >= 1.0;
        break;
    }
    case Phase::Hold:
    case Phase::PedalMatch:
        hold_targets(tune, r, out);
        if (phase_ == Phase::PedalMatch) {
            t.engine_match = true;
            t.engine_match_gear = held_;
        }
        if (clutch_mode) {
            double c = pedal_to_clutch(pedal, tune.clutch_deadzone, tune.clutch_full);
            if (c > last_clutch_ && tune.clutch_release_ms > 0) c = std::min(c, last_clutch_ + dt_ms / tune.clutch_release_ms);
            last_clutch_ = c;
            if (c < 1.0) {   // fully up: no target, the game's own clutch (no stall at a standstill)
                t.clutch = true;
                t.clutch_value = c;
            }
        } else {
            last_clutch_ = 1.0;
        }
        break;
    }

    // what the HUD shows: the car's gear; N while the player holds the clutch fully open between shifts
    if (clutch_mode && pedal >= tune.clutch_full && (phase_ == Phase::Hold || phase_ == Phase::PedalMatch)) {
        d.gear[0] = 'N';
        d.gear[1] = 0;
    }
    return out;
}

}  // namespace mt
