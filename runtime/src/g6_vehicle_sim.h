/* g6_vehicle_sim.h - the mock player vehicle behind gta6mod_mock.dll's g6_vehicle_state_api and g6_drivetrain_api
 * (sdk/docs/vehicle.md, "Mock car"). Header-only C11, also valid C++ (loader_selftest compares the target rules with
 * the runtime's drivetrain_logic.hpp). Its line-for-line twin is sdk/python/gta6mod/vehicle_sim.py; the two must stay
 * in step (sdk/tests/python/test_vehicle.py runs one scenario through both and compares every tick). All state is
 * double so the C and Python twins compute the same numbers; the API converts to float at the boundary.
 *
 * This is NOT GTA VI's drivetrain. It is a small model with the same interface rules, so a mod written against the
 * mock meets the same contract in the game:
 *   - gear numbers, gear limits and the clamp; the automatic decision runs only while no shift is in progress and is
 *     clamped to [min, max], so a gear target (min = max) stops automatic shifts;
 *   - a shift engages only while the clutch engagement is EXACTLY 0 in modes 1 and 3/4 (modes 0 and 2 do not wait),
 *     after the shift timer (tx+0x70 role) reaches the shift delay; the auto clutch opens for it and closes after;
 *   - an instant upshift near the rev limit that a gear target blocks (upshift_blocked counts the gated calls);
 *   - engine speed: free integration of a flat torque minus drag, clamped to [idle, rev limit] (the game cannot
 *     stall); the throttle is cut from (1 - window) x limit; the clutch couples the engine to the gearbox speed:
 *     fully (mode 0/4, or engagement 1), not at all (mode 3, engagement 0), or by a blend in between;
 *   - the engine uses |throttle|: a negative drive input near a standstill drives the car in whatever gear is
 *     selected, which is what the reverse clamp target is for;
 *   - targets: per-bit lapse, the clutch mode forced to 1 by a clutch target and the gear limits by a gear target,
 *     both restored by the next physics substep after the target lapsed or was cleared; the engine target applies
 *     only while the clutch is open (mode 3, or engagement <= 0.02).
 * Every number below is a property of this mock car, chosen to look plausible; none is a game value.
 */
#ifndef G6_VEHICLE_SIM_H
#define G6_VEHICLE_SIM_H

#include <stdint.h>
#include <string.h>

/* ---------------------------------------------------------------- the mock car (not game values) */
#define G6VS_GEARS             7
#define G6VS_REVERSE_INDEX     0
#define G6VS_FIRST_FORWARD     1
#define G6VS_MAX_GEARS         16       /* layout plausibility bound, as drivetrain_consts.hpp kMaxGears */
#define G6VS_FINAL_DRIVE       3.70
#define G6VS_WHEEL_RADIUS      0.34     /* m */
#define G6VS_MASS              1500.0   /* kg */
#define G6VS_IDLE              84.0     /* rad/s, about 800 rpm */
#define G6VS_REDLINE           680.0    /* rad/s, about 6500 rpm (the eng+0x70 role) */
#define G6VS_LIMIT_FACTOR      1.0      /* the eng+0xd0 role: rev limit = factor x redline */
#define G6VS_CUT_WINDOW        0.02     /* the ecfg+0x24 role: throttle cut from (1 - window) x limit */
#define G6VS_TORQUE            420.0    /* N m, flat */
#define G6VS_ENGINE_DRAG       0.30     /* N m per rad/s */
#define G6VS_ENGINE_INERTIA    0.25     /* kg m^2 */
#define G6VS_SHIFT_DELAY       0.25     /* s, the dcfg+0x80 role */
#define G6VS_CLUTCH_OPEN_RATE  10.0     /* per s */
#define G6VS_CLUTCH_CLOSE_RATE 5.0      /* per s */
#define G6VS_POST_SHIFT_S      0.20     /* the tx+0x64 role: throttle capped at max(0.2, engagement) after a shift */
#define G6VS_UPSHIFT_AT        0.90     /* automatic upshift at this fraction of the rev limit */
#define G6VS_DOWNSHIFT_AT      0.30
#define G6VS_INSTANT_AT        0.98     /* instant upshift (the 0x14519b080 role) */
#define G6VS_SLIP_RATE         40.0     /* per s: a partly engaged clutch pulls the engine at engagement x this */
#define G6VS_ROLL              12.0     /* N per m/s */
#define G6VS_AIR               0.40     /* N per (m/s)^2 */
#define G6VS_BRAKE             9000.0   /* N at full brake */
#define G6VS_BRAKE_ABOVE       1.0      /* m/s: a negative drive input brakes above this forward speed */
#define G6VS_BITE_SPEED        1.0      /* m/s: the auto clutch opens below this in first or reverse without throttle */
#define G6VS_SUBSTEP_MS        4u
#define G6VS_ENGAGE_NOW        10000.0  /* shift-time target: the value written to the shift timer to engage now */
#define G6VS_RAD_TO_RPM        9.549296586
#define G6VS_CAR_TYPE          0u       /* mock vehicle_type of the car */
#define G6VS_AIRCRAFT_TYPE     5u       /* mock vehicle_type of an aircraft (5 = helicopter, as findings 05) */
#define G6VS_ID_BASE           0x00007FF600000000ull   /* mock vehicle id = base + number * 0x1000 */

static const double g6vs_ratios[G6VS_GEARS] = { -3.40, 3.20, 2.10, 1.55, 1.20, 0.97, 0.80 };

/* ---------------------------------------------------------------- target rules (drivetrain_logic.hpp, in C) */
#define G6VS_T_GEAR     0x01u
#define G6VS_T_CLUTCH   0x02u
#define G6VS_T_THROTTLE 0x04u
#define G6VS_T_LIMITER  0x08u
#define G6VS_T_REVCLAMP 0x10u
#define G6VS_T_ENGINE   0x20u
#define G6VS_T_SHIFT    0x40u
#define G6VS_T_ALL      0x7Fu
#define G6VS_T_KINDS    7
#define G6VS_LAPSE_DEFAULT 250u
#define G6VS_LAPSE_MIN     50u
#define G6VS_LAPSE_MAX     2000u

static inline int g6vs_finite(double v) { return v == v && v - v == 0.0; }
static inline double g6vs_clamp(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline double g6vs_abs(double v) { return v < 0.0 ? -v : v; }

static inline int g6vs_layout_ok(int32_t count, int32_t rev, int32_t first, int32_t max_gears) {
    if (count <= 0 || count > max_gears) return 0;
    if (first < 0 || first >= count) return 0;
    if (rev < -1 || rev >= count) return 0;
    return rev < first;
}
static inline int32_t g6vs_gear_to_index(int32_t count, int32_t rev, int32_t first, int32_t gear, int32_t max_gears) {
    if (!g6vs_layout_ok(count, rev, first, max_gears)) return -1;
    if (gear == -1) return rev;
    if (gear >= 1 && gear <= count - first) return first + gear - 1;
    return -1;
}
static inline int32_t g6vs_index_to_gear(int32_t count, int32_t rev, int32_t first, int32_t index, int32_t max_gears) {
    if (!g6vs_layout_ok(count, rev, first, max_gears) || index < 0 || index >= count) return 0;
    if (index == rev) return -1;
    if (index >= first) return index - first + 1;
    return 0;
}
/* mode 0 absolute (value replaces the game's throttle, clamped to [-1, 1]); 1 scale (game x value, clamped to
   [min, max], each within [-1, 1]). Non-finite inputs give the game's value. */
static inline double g6vs_compose_throttle(double game, uint32_t mode, double value, double lo, double hi) {
    double t;
    if (!g6vs_finite(game) || !g6vs_finite(value)) return game;
    if (mode == 0u) return g6vs_clamp(value, -1.0, 1.0);
    if (!g6vs_finite(lo) || !g6vs_finite(hi)) return game;
    lo = g6vs_clamp(lo, -1.0, 1.0);
    hi = g6vs_clamp(hi, -1.0, 1.0);
    if (lo > hi) { t = lo; lo = hi; hi = t; }
    return g6vs_clamp(game * value, lo, hi);
}
/* mode 1 forward gears: negative -> 0 unless in reverse; 2 all gears: negative -> 0; 0 off */
static inline double g6vs_reverse_clamp(double throttle, int32_t gear_index, int32_t reverse_index, uint32_t mode) {
    if (!(throttle < 0.0)) return throttle;
    if (mode == 2u) return 0.0;
    if (mode == 1u) return (reverse_index >= 0 && gear_index <= reverse_index) ? throttle : 0.0;
    return throttle;
}
/* returns 1 while the throttle is cut; cut at omega >= limit, held until omega <= limit - band */
static inline int g6vs_limiter_step(int* cut, double omega, double limit, double band) {
    if (!g6vs_finite(omega) || !g6vs_finite(limit) || limit <= 0.0) { *cut = 0; return 0; }
    if (!g6vs_finite(band) || band < 0.0) band = 0.0;
    if (*cut) { if (omega <= limit - band) *cut = 0; }
    else if (omega >= limit) *cut = 1;
    return *cut;
}
static inline int g6vs_clutch_is_open(int32_t mode, double engagement) {
    if (mode == 3) return 1;
    if (mode == 1 || mode == 2) return engagement <= 0.02;
    return 0;
}
/* NaN when the target is not finite; otherwise clamped to [idle, limit] (each bound only when positive) */
static inline double g6vs_clamp_engine(double target, double idle, double limit, int* ok) {
    *ok = g6vs_finite(target);
    if (!*ok) return 0.0;
    if (g6vs_finite(limit) && limit > 0.0 && target > limit) target = limit;
    if (g6vs_finite(idle) && idle > 0.0 && target < idle) target = idle;
    return target;
}
static inline double g6vs_shift_timer_value(double elapsed, double wanted) { return elapsed >= wanted ? G6VS_ENGAGE_NOW : 0.0; }
static inline uint32_t g6vs_lapse(uint32_t ms) {
    uint32_t l = ms ? ms : G6VS_LAPSE_DEFAULT;
    return l < G6VS_LAPSE_MIN ? G6VS_LAPSE_MIN : (l > G6VS_LAPSE_MAX ? G6VS_LAPSE_MAX : l);
}

/* ---------------------------------------------------------------- state */
typedef struct g6vs_targets {
    uint32_t set;                      /* bits set; each lapses at its own expiry */
    uint64_t expires[G6VS_T_KINDS];
    int32_t  gear_index;
    double   clutch;
    uint32_t throttle_mode;
    double   throttle_value, throttle_min, throttle_max;
    double   limiter, limiter_band;
    uint32_t reverse_clamp;
    uint32_t engine_mode;
    double   engine_rad_s;
    int32_t  engine_match_index;
    double   engine_offset;
    double   shift_time;
} g6vs_targets;

typedef struct g6vs_car {
    uint64_t id;                       /* 0 = no car yet */
    int32_t  c4, cc, min_gear, max_gear, clutch_mode;
    double   clutch_pos, clutch_engage, clutch_target;
    double   shift_timer, post_shift;
    double   omega, throttle_mag, speed;
    /* physics-side target state (drivetrain.cpp PhysState) */
    int      mode_saved, limits_saved;
    int32_t  saved_mode, saved_min, saved_max;
    int      shifting, bounce_cut;
    double   shift_elapsed;
    /* the car's target slot (the mock has one car, so one slot) */
    int      slot;
    g6vs_targets t;
} g6vs_car;

typedef struct g6vs_counters {
    uint64_t gear, clutch, throttle, engine, shift, blocked;
    uint64_t prestep, throttle_calls, clutch_calls, upshift_calls;
    uint32_t lost;
} g6vs_counters;

typedef struct g6vs_world {
    int32_t  seat;                     /* g6_vehicle_seat */
    int      aircraft;
    uint64_t vehicle;                  /* id of the vehicle the player is in, 0 = on foot */
    int      paused;
    double   pedal;                    /* the player's drive input -1..1 */
    int      dt_enabled;
    uint32_t hooks;                    /* 0 off, 3 live (installed on the first accepted target) */
    g6vs_car car;                      /* the last car (not aircraft) the player sat in; keeps being simulated */
    g6vs_counters n;
} g6vs_world;

static inline uint64_t g6vs_id(uint64_t number) { return G6VS_ID_BASE + number * 0x1000ull; }

static inline void g6vs_car_init(g6vs_car* c, uint64_t id) {
    memset(c, 0, sizeof *c);
    c->id = id;
    c->c4 = G6VS_FIRST_FORWARD;
    c->cc = G6VS_FIRST_FORWARD;
    c->min_gear = 0;
    c->max_gear = G6VS_GEARS - 1;
    c->clutch_mode = 1;
    c->clutch_pos = 1.0;
    c->clutch_engage = 1.0;
    c->clutch_target = 1.0;
    c->omega = G6VS_IDLE;
    c->t.gear_index = -1;
    c->t.engine_match_index = -1;
}

static inline void g6vs_reset(g6vs_world* w) {
    memset(w, 0, sizeof *w);
    w->dt_enabled = 1;
}

static inline uint32_t g6vs_live_bits(const g6vs_car* c, uint64_t now) {
    uint32_t out = 0;
    unsigned i;
    if (!c->slot) return 0;
    for (i = 0; i < G6VS_T_KINDS; ++i)
        if ((c->t.set & (1u << i)) && c->t.expires[i] > now) out |= 1u << i;
    return out;
}

/* ---------------------------------------------------------------- seats */
/* seat: g6_vehicle_seat (0 none, 1 driver, 2 aircraft pilot, 3 passenger). A car seat with a number not seen before
   replaces the simulated car with a new one at rest (originals the old car still had to restore are lost, as when
   the game deletes a vehicle). Returns 0 on a bad argument. */
static inline int g6vs_seat(g6vs_world* w, int32_t seat, uint64_t number, int aircraft) {
    if (seat < 0 || seat > 3) return 0;
    if (seat == 0) { w->seat = 0; w->vehicle = 0; w->aircraft = 0; return 1; }
    if (!number) return 0;
    if (seat == 2 && !aircraft) return 0;
    w->seat = seat;
    w->aircraft = aircraft ? 1 : 0;
    w->vehicle = g6vs_id(number);
    if (!aircraft && w->car.id != w->vehicle) {
        if (w->car.id && (w->car.mode_saved || w->car.limits_saved)) w->n.lost += 1;
        g6vs_car_init(&w->car, w->vehicle);
    }
    if (aircraft && seat == 1) w->seat = 2;   /* the driver seat of an aircraft is the pilot seat */
    return 1;
}

/* The car's own clutch mode (what the game would have in tx+0x50). While a clutch target holds the mode at 1, the
   new value becomes the original that is restored when the target lapses. */
static inline void g6vs_set_clutch_mode(g6vs_world* w, int32_t mode) {
    if (w->car.mode_saved) w->car.saved_mode = mode;
    else w->car.clutch_mode = mode;
}

/* ---------------------------------------------------------------- vehicle state answers */
/* why: 0 ok, 3 game paused, 9 on foot (G6_VWHY_*) */
static inline int32_t g6vs_why(const g6vs_world* w) {
    if (w->paused) return 3;
    if (!w->vehicle) return 9;
    return 0;
}
static inline int32_t g6vs_seat_now(const g6vs_world* w) { return w->paused ? 0 : w->seat; }

/* The vehicle the drivetrain may use: the player's car, driver seat, in play. 1 = ok. */
static inline int g6vs_driving(const g6vs_world* w) {
    return !w->paused && w->seat == 1 && !w->aircraft && w->vehicle != 0 && w->car.id == w->vehicle;
}

/* ---------------------------------------------------------------- physics (one substep) */
static inline void g6vs_apply_clutch_mode(g6vs_car* c, uint32_t live) {
    if (live & G6VS_T_CLUTCH) {
        if (!c->mode_saved) { c->saved_mode = c->clutch_mode; c->mode_saved = 1; }
        c->clutch_mode = 1;
    } else if (c->mode_saved) {
        c->clutch_mode = c->saved_mode;
        c->mode_saved = 0;
    }
}

static inline void g6vs_substep(g6vs_world* w, double dt, uint64_t now) {
    g6vs_car* c = &w->car;
    const double limit = G6VS_LIMIT_FACTOR * G6VS_REDLINE;
    uint32_t live;
    double drive, brake, thr, cap, thr_mag, torque, net, ratio, wheel, wg, e, force, rate, step, v0;
    int instant = 0, ok = 0;
    if (!c->id) return;
    live = g6vs_live_bits(c, now);
    if (c->slot) w->n.prestep += 1;

    /* runtime pre-step hook (before): gear pin, clutch mode, shift timer */
    if (live & G6VS_T_GEAR) {
        if (!c->limits_saved) { c->saved_max = c->max_gear; c->saved_min = c->min_gear; c->limits_saved = 1; }
        c->max_gear = c->t.gear_index;
        c->min_gear = c->t.gear_index;
        w->n.gear += 1;
    } else if (c->limits_saved) {
        c->max_gear = c->saved_max;
        c->min_gear = c->saved_min;
        c->limits_saved = 0;
    }
    g6vs_apply_clutch_mode(c, live);
    if ((live & G6VS_T_SHIFT) && c->c4 != c->cc) {
        if (!c->shifting) { c->shifting = 1; c->shift_elapsed = 0.0; }
        c->shift_elapsed += dt;
        c->shift_timer = g6vs_shift_timer_value(c->shift_elapsed, c->t.shift_time);
        w->n.shift += 1;
    } else if (c->c4 == c->cc || !(live & G6VS_T_SHIFT)) {
        c->shifting = 0;
    }

    /* game: throttle shaping (the drive task turns a negative input into a brake while rolling forward) */
    drive = w->paused ? 0.0 : (c->id == w->vehicle && w->seat == 1 ? w->pedal : 0.0);
    brake = 0.0;
    if (drive < 0.0 && c->speed > G6VS_BRAKE_ABOVE) { brake = -drive; drive = 0.0; }
    thr = drive;
    cap = 1.0;
    if (c->c4 != c->cc) cap = c->clutch_engage;
    if (c->post_shift > 0.0) {
        const double post_cap = c->clutch_engage > 0.2 ? c->clutch_engage : 0.2;
        if (post_cap < cap) cap = post_cap;
    }
    if (g6vs_abs(thr) > cap) thr = thr < 0.0 ? -cap : cap;
    if (c->post_shift > 0.0) { c->post_shift -= dt; if (c->post_shift < 0.0) c->post_shift = 0.0; }

    /* runtime throttle hook (after): compose, reverse clamp, limiter bounce */
    if (c->slot) w->n.throttle_calls += 1;
    if (live & (G6VS_T_THROTTLE | G6VS_T_REVCLAMP | G6VS_T_LIMITER)) {
        if (live & G6VS_T_THROTTLE)
            thr = g6vs_compose_throttle(thr, c->t.throttle_mode, c->t.throttle_value, c->t.throttle_min, c->t.throttle_max);
        if (live & G6VS_T_REVCLAMP) thr = g6vs_reverse_clamp(thr, c->c4, G6VS_REVERSE_INDEX, c->t.reverse_clamp);
        if ((live & G6VS_T_LIMITER) && g6vs_limiter_step(&c->bounce_cut, c->omega, c->t.limiter, c->t.limiter_band)) thr = 0.0;
        w->n.throttle += 1;
    }
    if (!(live & G6VS_T_LIMITER)) c->bounce_cut = 0;

    /* game: the auto clutch (opens for a shift, and in first or reverse near a standstill without throttle) */
    if (c->clutch_mode == 0) {
        c->clutch_pos = 1.0;
        c->clutch_engage = 1.0;
        c->clutch_target = 1.0;
    } else {
        c->clutch_target = 1.0;
        if (c->c4 != c->cc && c->clutch_mode != 2) c->clutch_target = 0.0;
        if ((c->c4 == G6VS_FIRST_FORWARD || c->c4 == G6VS_REVERSE_INDEX) && g6vs_abs(c->speed) < G6VS_BITE_SPEED && thr == 0.0)
            c->clutch_target = 0.0;
        rate = c->clutch_target < c->clutch_pos ? G6VS_CLUTCH_OPEN_RATE : G6VS_CLUTCH_CLOSE_RATE;
        step = rate * dt;
        if (c->clutch_pos < c->clutch_target) c->clutch_pos = c->clutch_pos + step > c->clutch_target ? c->clutch_target : c->clutch_pos + step;
        else c->clutch_pos = c->clutch_pos - step < c->clutch_target ? c->clutch_target : c->clutch_pos - step;
        c->clutch_engage = c->clutch_pos;
    }

    /* runtime clutch hook (entry of the stick/slip test) */
    if (c->slot) w->n.clutch_calls += 1;
    g6vs_apply_clutch_mode(c, live);
    if (live & G6VS_T_CLUTCH) {
        e = g6vs_finite(c->t.clutch) ? g6vs_clamp(c->t.clutch, 0.0, 1.0) : 1.0;
        c->clutch_pos = e;
        c->clutch_engage = e;
        c->clutch_target = e;
        w->n.clutch += 1;
    }

    /* game: engine torque with the limiter cut, free integration, clamp to [idle, limit] */
    thr_mag = g6vs_abs(thr);
    if (c->omega >= (1.0 - G6VS_CUT_WINDOW) * limit) thr_mag = 0.0;
    c->throttle_mag = thr_mag;
    torque = c->omega > limit ? 0.0 : G6VS_TORQUE * thr_mag;
    net = torque - G6VS_ENGINE_DRAG * c->omega;
    c->omega = g6vs_clamp(c->omega + dt * net / G6VS_ENGINE_INERTIA, G6VS_IDLE, limit);

    /* runtime pre-step hook (after): engine speed target while the clutch is open */
    if ((live & G6VS_T_ENGINE) && g6vs_clutch_is_open(c->clutch_mode, c->clutch_engage)) {
        double target = 0.0;
        if (c->t.engine_mode == 0u) target = c->t.engine_rad_s;
        else if (c->t.engine_match_index >= 0 && c->t.engine_match_index < G6VS_GEARS)
            target = g6vs_abs((c->speed / G6VS_WHEEL_RADIUS) * g6vs_ratios[c->t.engine_match_index] * G6VS_FINAL_DRIVE) + c->t.engine_offset;
        target = g6vs_clamp_engine(target, G6VS_IDLE, limit, &ok);
        if (ok) { c->omega = target; w->n.engine += 1; }
    }

    /* game: instant upshift near the limit, gated by a gear target (counted per gated call, as the runtime does) */
    if (c->c4 == c->cc) {
        if (c->slot) w->n.upshift_calls += 1;
        if (live & G6VS_T_GEAR) {
            w->n.blocked += 1;
        } else if (c->c4 >= G6VS_FIRST_FORWARD && c->c4 < G6VS_GEARS - 1 && c->omega >= G6VS_INSTANT_AT * limit) {
            c->c4 = c->c4 + 1;
            c->cc = c->c4;
            c->clutch_pos = 1.0;
            c->clutch_engage = 1.0;
            c->clutch_target = 1.0;
            instant = 1;
        }
    }

    /* game: gearbox. Decision only while no shift is in progress, then the clamp to [min, max], then the shift */
    if (!instant) {
        if (c->c4 == c->cc) {
            int32_t cand = c->c4;
            if (drive < 0.0 && c->speed < 0.5 && c->c4 != G6VS_REVERSE_INDEX) cand = G6VS_REVERSE_INDEX;
            else if (drive > 0.0 && c->c4 == G6VS_REVERSE_INDEX && c->speed > -0.5) cand = G6VS_FIRST_FORWARD;
            else if (c->c4 >= G6VS_FIRST_FORWARD) {
                if (c->omega >= G6VS_UPSHIFT_AT * limit && c->c4 < G6VS_GEARS - 1) cand = c->c4 + 1;
                else if (c->omega <= G6VS_DOWNSHIFT_AT * limit && c->c4 > G6VS_FIRST_FORWARD) cand = c->c4 - 1;
            }
            c->cc = cand;
        }
        if (c->cc < c->min_gear) c->cc = c->min_gear;
        if (c->cc > c->max_gear) c->cc = c->max_gear;
        if (c->c4 != c->cc) {
            if (c->clutch_engage == 0.0 || c->clutch_mode == 0 || c->clutch_mode == 2) {
                if (c->shift_timer >= G6VS_SHIFT_DELAY) {
                    c->post_shift = c->cc < c->c4 ? G6VS_POST_SHIFT_S * 0.5 : G6VS_POST_SHIFT_S;
                    c->c4 = c->cc;
                    c->shift_timer = 0.0;
                } else {
                    c->shift_timer += dt;
                }
            }
        }
    }

    /* game: clutch coupling and the car */
    ratio = g6vs_ratios[c->c4] * G6VS_FINAL_DRIVE;
    wheel = c->speed / G6VS_WHEEL_RADIUS;
    wg = wheel * ratio;
    e = (c->clutch_mode == 0 || c->clutch_mode == 4) ? 1.0 : (c->clutch_mode == 3 ? 0.0 : c->clutch_engage);
    if (e >= 1.0) c->omega = wg;
    else if (e > 0.0) c->omega = c->omega + (wg - c->omega) * (e * G6VS_SLIP_RATE * dt < 1.0 ? e * G6VS_SLIP_RATE * dt : 1.0);
    c->omega = g6vs_clamp(c->omega, G6VS_IDLE, limit);
    if (net < 0.0 && g6vs_abs(wg) < G6VS_IDLE) net = 0.0;   /* held at idle by the game, not dragging the car */
    force = e * net * ratio / G6VS_WHEEL_RADIUS;
    force -= G6VS_ROLL * c->speed + G6VS_AIR * c->speed * g6vs_abs(c->speed);
    v0 = c->speed;
    c->speed = c->speed + force / G6VS_MASS * dt;
    if (brake > 0.0) {
        const double dv = G6VS_BRAKE * brake / G6VS_MASS * dt;
        if (c->speed > dv) c->speed -= dv;
        else if (c->speed < -dv) c->speed += dv;
        else c->speed = 0.0;
    }
    if (v0 == 0.0 && g6vs_abs(c->speed) < 1e-9) c->speed = 0.0;
}

/* Free a slot whose targets all lapsed and whose originals were restored (drivetrain::tick's maintain). */
static inline void g6vs_maintain(g6vs_world* w, uint64_t now) {
    g6vs_car* c = &w->car;
    if (c->slot && g6vs_live_bits(c, now) == 0 && !c->mode_saved && !c->limits_saved) {
        c->slot = 0;
        memset(&c->t, 0, sizeof c->t);
        c->t.gear_index = -1;
        c->t.engine_match_index = -1;
    }
}

/* Advance the car by elapsed_ms from now_ms, in substeps of at most G6VS_SUBSTEP_MS. Stopped while paused. */
static inline void g6vs_step(g6vs_world* w, uint64_t now_ms, uint32_t elapsed_ms) {
    uint32_t n, k;
    double dt;
    if (!w->paused && w->car.id && elapsed_ms) {
        n = (elapsed_ms + G6VS_SUBSTEP_MS - 1u) / G6VS_SUBSTEP_MS;
        dt = ((double)elapsed_ms / 1000.0) / (double)n;
        for (k = 0; k < n; ++k) g6vs_substep(w, dt, now_ms + ((uint64_t)(k + 1u) * elapsed_ms) / n);
    }
    g6vs_maintain(w, now_ms + elapsed_ms);
}

/* ---------------------------------------------------------------- the drivetrain API rules (drivetrain.cpp) */
/* Status codes as g6_status: 0 ok, 1 invalid argument, 8 not implemented (unavailable). */
typedef struct g6vs_request {
    uint32_t set, clear, lapse_ms;
    int32_t  gear;
    double   clutch;
    uint32_t throttle_mode;
    double   throttle_value, throttle_min, throttle_max;
    uint32_t reverse_clamp;
    double   limiter, limiter_band;
    uint32_t engine_mode;
    double   engine_rad_s;
    int32_t  engine_match_gear;
    double   engine_offset;
    double   shift_time;
} g6vs_request;

static inline int g6vs_resolve(const g6vs_world* w, int32_t vehicle) {
    if (!w->dt_enabled) return 8;
    if (vehicle != 0) return 1;   /* handles: the runtime has no resolver yet */
    return g6vs_driving(w) ? 0 : 1;
}

static inline int g6vs_set_targets(g6vs_world* w, int32_t vehicle, const g6vs_request* q, uint64_t now) {
    g6vs_car* c = &w->car;
    g6vs_targets v;
    int st = 0;
    unsigned i;
    if ((q->set | q->clear) & ~G6VS_T_ALL) return 1;
    if (!w->dt_enabled) return 8;
    if (!q->set && !q->clear) return 0;
    st = g6vs_resolve(w, vehicle);
    if (st != 0) return q->set ? st : 0;   /* a clear-only request on a vehicle it cannot resolve does nothing */
    if (!q->set) {
        if (c->slot) c->t.set &= ~q->clear;
        return 0;
    }
    memset(&v, 0, sizeof v);
    v.gear_index = -1;
    v.engine_match_index = -1;
    if (q->set & G6VS_T_GEAR) {
        v.gear_index = g6vs_gear_to_index(G6VS_GEARS, G6VS_REVERSE_INDEX, G6VS_FIRST_FORWARD, q->gear, G6VS_MAX_GEARS);
        if (v.gear_index < 0) st = 1;
    }
    if (q->set & G6VS_T_CLUTCH) {
        if (!g6vs_finite(q->clutch)) st = 1;
        v.clutch = q->clutch < 0.0 ? 0.0 : (q->clutch > 1.0 ? 1.0 : q->clutch);
    }
    if (q->set & G6VS_T_THROTTLE) {
        if ((q->throttle_mode != 0u && q->throttle_mode != 1u) || !g6vs_finite(q->throttle_value) || !g6vs_finite(q->throttle_min) ||
            !g6vs_finite(q->throttle_max))
            st = 1;
        v.throttle_mode = q->throttle_mode;
        v.throttle_value = q->throttle_value;
        v.throttle_min = q->throttle_min;
        v.throttle_max = q->throttle_max;
    }
    if (q->set & G6VS_T_REVCLAMP) {
        if (q->reverse_clamp > 2u) st = 1;
        v.reverse_clamp = q->reverse_clamp;
    }
    if (q->set & G6VS_T_LIMITER) {
        if (!g6vs_finite(q->limiter) || q->limiter <= 0.0 || !g6vs_finite(q->limiter_band) || q->limiter_band < 0.0) st = 1;
        v.limiter = q->limiter;
        v.limiter_band = q->limiter_band;
    }
    if (q->set & G6VS_T_ENGINE) {
        v.engine_mode = q->engine_mode;
        if (q->engine_mode == 0u) {
            if (!g6vs_finite(q->engine_rad_s) || q->engine_rad_s <= 0.0) st = 1;
            v.engine_rad_s = q->engine_rad_s;
        } else if (q->engine_mode == 1u) {
            v.engine_match_index = g6vs_gear_to_index(G6VS_GEARS, G6VS_REVERSE_INDEX, G6VS_FIRST_FORWARD, q->engine_match_gear, G6VS_MAX_GEARS);
            if (v.engine_match_index < 0 || !g6vs_finite(q->engine_offset)) st = 1;
            v.engine_offset = q->engine_offset;
        } else {
            st = 1;
        }
    }
    if (q->set & G6VS_T_SHIFT) {
        if (!g6vs_finite(q->shift_time) || q->shift_time <= 0.0 || q->shift_time > 10.0) st = 1;
        v.shift_time = q->shift_time;
    }
    if (st != 0) return st;
    if (!c->slot) {
        c->slot = 1;
        memset(&c->t, 0, sizeof c->t);
        c->t.gear_index = -1;
        c->t.engine_match_index = -1;
    }
    c->t.set &= ~q->clear;
    for (i = 0; i < G6VS_T_KINDS; ++i) {
        const uint32_t b = 1u << i;
        if (!(q->set & b)) continue;
        c->t.set |= b;
        c->t.expires[i] = now + g6vs_lapse(q->lapse_ms);
        switch (b) {
        case G6VS_T_GEAR: c->t.gear_index = v.gear_index; break;
        case G6VS_T_CLUTCH: c->t.clutch = v.clutch; break;
        case G6VS_T_THROTTLE:
            c->t.throttle_mode = v.throttle_mode; c->t.throttle_value = v.throttle_value;
            c->t.throttle_min = v.throttle_min; c->t.throttle_max = v.throttle_max;
            break;
        case G6VS_T_LIMITER: c->t.limiter = v.limiter; c->t.limiter_band = v.limiter_band; break;
        case G6VS_T_REVCLAMP: c->t.reverse_clamp = v.reverse_clamp; break;
        case G6VS_T_ENGINE:
            c->t.engine_mode = v.engine_mode; c->t.engine_rad_s = v.engine_rad_s;
            c->t.engine_match_index = v.engine_match_index; c->t.engine_offset = v.engine_offset;
            break;
        default: c->t.shift_time = v.shift_time; break;
        }
    }
    w->hooks = 3u;   /* the mock "installs" at once */
    return 0;
}

static inline int g6vs_clear(g6vs_world* w, int32_t vehicle) {
    const int st = g6vs_resolve(w, vehicle);
    if (st != 0) return st;
    if (w->car.slot) w->car.t.set = 0;
    return 0;
}

#endif /* G6_VEHICLE_SIM_H */
