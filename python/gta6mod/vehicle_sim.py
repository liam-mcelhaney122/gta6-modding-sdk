"""The mock player vehicle behind the pure-Python mock's vehicle state and drivetrain (sdk/docs/vehicle.md, "Mock car").

Line-for-line twin of ``runtime/src/g6_vehicle_sim.h`` (the C mock DLL's model): same state, same order of operations,
all in double precision, so both mocks compute the same numbers (``tests/python/test_vehicle.py`` runs one scenario
through both and compares every tick). Change both together.

This is NOT GTA VI's drivetrain: a small model with the same interface rules (see the C header's comment). Every number
below is a property of the mock car, not a game value.
"""
from __future__ import annotations

from dataclasses import dataclass, field

# ---------------------------------------------------------------- the mock car (not game values)
GEARS = 7
REVERSE_INDEX = 0
FIRST_FORWARD = 1
MAX_GEARS = 16
FINAL_DRIVE = 3.70
WHEEL_RADIUS = 0.34
MASS = 1500.0
IDLE = 84.0
REDLINE = 680.0
LIMIT_FACTOR = 1.0
CUT_WINDOW = 0.02
TORQUE = 420.0
ENGINE_DRAG = 0.30
ENGINE_INERTIA = 0.25
SHIFT_DELAY = 0.25
CLUTCH_OPEN_RATE = 10.0
CLUTCH_CLOSE_RATE = 5.0
POST_SHIFT_S = 0.20
UPSHIFT_AT = 0.90
DOWNSHIFT_AT = 0.30
INSTANT_AT = 0.98
SLIP_RATE = 40.0
ROLL = 12.0
AIR = 0.40
BRAKE = 9000.0
BRAKE_ABOVE = 1.0
BITE_SPEED = 1.0
SUBSTEP_MS = 4
ENGAGE_NOW = 10000.0
RAD_TO_RPM = 9.549296586
CAR_TYPE = 0
AIRCRAFT_TYPE = 5
ID_BASE = 0x00007FF600000000

RATIOS = (-3.40, 3.20, 2.10, 1.55, 1.20, 0.97, 0.80)

# ---------------------------------------------------------------- target rules (drivetrain_logic.hpp)
T_GEAR, T_CLUTCH, T_THROTTLE, T_LIMITER, T_REVCLAMP, T_ENGINE, T_SHIFT = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40
T_ALL = 0x7F
T_KINDS = 7
LAPSE_DEFAULT, LAPSE_MIN, LAPSE_MAX = 250, 50, 2000

OK, E_INVALID_ARG, E_NOT_IMPLEMENTED = 0, 1, 8


def finite(v: float) -> bool:
    return v == v and v - v == 0.0


def clamp(v: float, lo: float, hi: float) -> float:
    return lo if v < lo else (hi if v > hi else v)


def layout_ok(count: int, rev: int, first: int, max_gears: int) -> bool:
    if count <= 0 or count > max_gears:
        return False
    if first < 0 or first >= count:
        return False
    if rev < -1 or rev >= count:
        return False
    return rev < first


def gear_to_index(count: int, rev: int, first: int, gear: int, max_gears: int = MAX_GEARS) -> int:
    if not layout_ok(count, rev, first, max_gears):
        return -1
    if gear == -1:
        return rev
    if 1 <= gear <= count - first:
        return first + gear - 1
    return -1


def index_to_gear(count: int, rev: int, first: int, index: int, max_gears: int = MAX_GEARS) -> int:
    if not layout_ok(count, rev, first, max_gears) or index < 0 or index >= count:
        return 0
    if index == rev:
        return -1
    if index >= first:
        return index - first + 1
    return 0


def compose_throttle(game: float, mode: int, value: float, lo: float, hi: float) -> float:
    if not finite(game) or not finite(value):
        return game
    if mode == 0:
        return clamp(value, -1.0, 1.0)
    if not finite(lo) or not finite(hi):
        return game
    lo = clamp(lo, -1.0, 1.0)
    hi = clamp(hi, -1.0, 1.0)
    if lo > hi:
        lo, hi = hi, lo
    return clamp(game * value, lo, hi)


def reverse_clamp(throttle: float, gear_index: int, reverse_index: int, mode: int) -> float:
    if not (throttle < 0.0):
        return throttle
    if mode == 2:
        return 0.0
    if mode == 1:
        return throttle if (reverse_index >= 0 and gear_index <= reverse_index) else 0.0
    return throttle


def clutch_is_open(mode: int, engagement: float) -> bool:
    if mode == 3:
        return True
    if mode in (1, 2):
        return engagement <= 0.02
    return False


def clamp_engine(target: float, idle: float, limit: float) -> float | None:
    if not finite(target):
        return None
    if finite(limit) and limit > 0.0 and target > limit:
        target = limit
    if finite(idle) and idle > 0.0 and target < idle:
        target = idle
    return target


def shift_timer_value(elapsed: float, wanted: float) -> float:
    return ENGAGE_NOW if elapsed >= wanted else 0.0


def lapse(ms: int) -> int:
    lv = ms if ms else LAPSE_DEFAULT
    return LAPSE_MIN if lv < LAPSE_MIN else (LAPSE_MAX if lv > LAPSE_MAX else lv)


# ---------------------------------------------------------------- state
@dataclass
class TargetValues:
    set: int = 0
    expires: list[int] = field(default_factory=lambda: [0] * T_KINDS)
    gear_index: int = -1
    clutch: float = 0.0
    throttle_mode: int = 0
    throttle_value: float = 0.0
    throttle_min: float = 0.0
    throttle_max: float = 0.0
    limiter: float = 0.0
    limiter_band: float = 0.0
    reverse_clamp: int = 0
    engine_mode: int = 0
    engine_rad_s: float = 0.0
    engine_match_index: int = -1
    engine_offset: float = 0.0
    shift_time: float = 0.0


@dataclass
class Car:
    id: int = 0
    c4: int = FIRST_FORWARD
    cc: int = FIRST_FORWARD
    min_gear: int = 0
    max_gear: int = GEARS - 1
    clutch_mode: int = 1
    clutch_pos: float = 1.0
    clutch_engage: float = 1.0
    clutch_target: float = 1.0
    shift_timer: float = 0.0
    post_shift: float = 0.0
    omega: float = IDLE
    throttle_mag: float = 0.0
    speed: float = 0.0
    mode_saved: bool = False
    limits_saved: bool = False
    saved_mode: int = 0
    saved_min: int = 0
    saved_max: int = 0
    shifting: bool = False
    bounce_cut: bool = False
    shift_elapsed: float = 0.0
    slot: bool = False
    t: TargetValues = field(default_factory=TargetValues)


@dataclass
class Counters:
    gear: int = 0
    clutch: int = 0
    throttle: int = 0
    engine: int = 0
    shift: int = 0
    blocked: int = 0
    prestep: int = 0
    throttle_calls: int = 0
    clutch_calls: int = 0
    upshift_calls: int = 0
    lost: int = 0


@dataclass
class Request:
    set: int = 0
    clear: int = 0
    lapse_ms: int = 0
    gear: int = 0
    clutch: float = 0.0
    throttle_mode: int = 0
    throttle_value: float = 0.0
    throttle_min: float = 0.0
    throttle_max: float = 0.0
    reverse_clamp: int = 0
    limiter: float = 0.0
    limiter_band: float = 0.0
    engine_mode: int = 0
    engine_rad_s: float = 0.0
    engine_match_gear: int = 0
    engine_offset: float = 0.0
    shift_time: float = 0.0


def vehicle_id(number: int) -> int:
    return ID_BASE + number * 0x1000


class World:
    """g6vs_world plus the functions over it."""

    def __init__(self) -> None:
        self.reset()

    def reset(self) -> None:
        self.seat = 0
        self.aircraft = False
        self.vehicle = 0
        self.paused = False
        self.pedal = 0.0
        self.dt_enabled = True
        self.hooks = 0
        self.car = Car(id=0)
        self.n = Counters()

    # -------------------------------------------------------------- seats
    def set_seat(self, seat: int, number: int, aircraft: bool) -> bool:
        if seat < 0 or seat > 3:
            return False
        if seat == 0:
            self.seat, self.vehicle, self.aircraft = 0, 0, False
            return True
        if not number:
            return False
        if seat == 2 and not aircraft:
            return False
        self.seat = seat
        self.aircraft = bool(aircraft)
        self.vehicle = vehicle_id(number)
        if not aircraft and self.car.id != self.vehicle:
            if self.car.id and (self.car.mode_saved or self.car.limits_saved):
                self.n.lost += 1
            self.car = Car(id=self.vehicle)
        if aircraft and seat == 1:
            self.seat = 2
        return True

    def set_clutch_mode(self, mode: int) -> None:
        if self.car.mode_saved:
            self.car.saved_mode = mode
        else:
            self.car.clutch_mode = mode

    def why(self) -> int:
        if self.paused:
            return 3
        if not self.vehicle:
            return 9
        return 0

    def seat_now(self) -> int:
        return 0 if self.paused else self.seat

    def driving(self) -> bool:
        return (not self.paused and self.seat == 1 and not self.aircraft and self.vehicle != 0
                and self.car.id == self.vehicle)

    # -------------------------------------------------------------- physics
    def live_bits(self, now: int) -> int:
        c = self.car
        if not c.slot:
            return 0
        out = 0
        for i in range(T_KINDS):
            if (c.t.set & (1 << i)) and c.t.expires[i] > now:
                out |= 1 << i
        return out

    def _apply_clutch_mode(self, live: int) -> None:
        c = self.car
        if live & T_CLUTCH:
            if not c.mode_saved:
                c.saved_mode = c.clutch_mode
                c.mode_saved = True
            c.clutch_mode = 1
        elif c.mode_saved:
            c.clutch_mode = c.saved_mode
            c.mode_saved = False

    def substep(self, dt: float, now: int) -> None:  # noqa: C901 - one physics substep, kept in the C order
        c = self.car
        n = self.n
        limit = LIMIT_FACTOR * REDLINE
        instant = False
        if not c.id:
            return
        live = self.live_bits(now)
        if c.slot:
            n.prestep += 1

        # runtime pre-step hook (before): gear pin, clutch mode, shift timer
        if live & T_GEAR:
            if not c.limits_saved:
                c.saved_max = c.max_gear
                c.saved_min = c.min_gear
                c.limits_saved = True
            c.max_gear = c.t.gear_index
            c.min_gear = c.t.gear_index
            n.gear += 1
        elif c.limits_saved:
            c.max_gear = c.saved_max
            c.min_gear = c.saved_min
            c.limits_saved = False
        self._apply_clutch_mode(live)
        if (live & T_SHIFT) and c.c4 != c.cc:
            if not c.shifting:
                c.shifting = True
                c.shift_elapsed = 0.0
            c.shift_elapsed += dt
            c.shift_timer = shift_timer_value(c.shift_elapsed, c.t.shift_time)
            n.shift += 1
        elif c.c4 == c.cc or not (live & T_SHIFT):
            c.shifting = False

        # game: throttle shaping
        drive = 0.0 if self.paused else (self.pedal if (c.id == self.vehicle and self.seat == 1) else 0.0)
        brake = 0.0
        if drive < 0.0 and c.speed > BRAKE_ABOVE:
            brake = -drive
            drive = 0.0
        thr = drive
        cap = 1.0
        if c.c4 != c.cc:
            cap = c.clutch_engage
        if c.post_shift > 0.0:
            post_cap = c.clutch_engage if c.clutch_engage > 0.2 else 0.2
            if post_cap < cap:
                cap = post_cap
        if abs(thr) > cap:
            thr = -cap if thr < 0.0 else cap
        if c.post_shift > 0.0:
            c.post_shift -= dt
            if c.post_shift < 0.0:
                c.post_shift = 0.0

        # runtime throttle hook (after)
        if c.slot:
            n.throttle_calls += 1
        if live & (T_THROTTLE | T_REVCLAMP | T_LIMITER):
            if live & T_THROTTLE:
                thr = compose_throttle(thr, c.t.throttle_mode, c.t.throttle_value, c.t.throttle_min, c.t.throttle_max)
            if live & T_REVCLAMP:
                thr = reverse_clamp(thr, c.c4, REVERSE_INDEX, c.t.reverse_clamp)
            if live & T_LIMITER:
                if self._limiter_step(c.omega, c.t.limiter, c.t.limiter_band):
                    thr = 0.0
            n.throttle += 1
        if not (live & T_LIMITER):
            c.bounce_cut = False

        # game: the auto clutch
        if c.clutch_mode == 0:
            c.clutch_pos = 1.0
            c.clutch_engage = 1.0
            c.clutch_target = 1.0
        else:
            c.clutch_target = 1.0
            if c.c4 != c.cc and c.clutch_mode != 2:
                c.clutch_target = 0.0
            if (c.c4 == FIRST_FORWARD or c.c4 == REVERSE_INDEX) and abs(c.speed) < BITE_SPEED and thr == 0.0:
                c.clutch_target = 0.0
            rate = CLUTCH_OPEN_RATE if c.clutch_target < c.clutch_pos else CLUTCH_CLOSE_RATE
            step = rate * dt
            if c.clutch_pos < c.clutch_target:
                c.clutch_pos = c.clutch_target if c.clutch_pos + step > c.clutch_target else c.clutch_pos + step
            else:
                c.clutch_pos = c.clutch_target if c.clutch_pos - step < c.clutch_target else c.clutch_pos - step
            c.clutch_engage = c.clutch_pos

        # runtime clutch hook
        if c.slot:
            n.clutch_calls += 1
        self._apply_clutch_mode(live)
        if live & T_CLUTCH:
            e = clamp(c.t.clutch, 0.0, 1.0) if finite(c.t.clutch) else 1.0
            c.clutch_pos = e
            c.clutch_engage = e
            c.clutch_target = e
            n.clutch += 1

        # game: engine torque with the limiter cut, free integration, clamp
        thr_mag = abs(thr)
        if c.omega >= (1.0 - CUT_WINDOW) * limit:
            thr_mag = 0.0
        c.throttle_mag = thr_mag
        torque = 0.0 if c.omega > limit else TORQUE * thr_mag
        net = torque - ENGINE_DRAG * c.omega
        c.omega = clamp(c.omega + dt * net / ENGINE_INERTIA, IDLE, limit)

        # runtime pre-step hook (after): engine target while the clutch is open
        if (live & T_ENGINE) and clutch_is_open(c.clutch_mode, c.clutch_engage):
            target = 0.0
            if c.t.engine_mode == 0:
                target = c.t.engine_rad_s
            elif 0 <= c.t.engine_match_index < GEARS:
                target = abs((c.speed / WHEEL_RADIUS) * RATIOS[c.t.engine_match_index] * FINAL_DRIVE) + c.t.engine_offset
            r = clamp_engine(target, IDLE, limit)
            if r is not None:
                c.omega = r
                n.engine += 1

        # game: instant upshift, gated by a gear target
        if c.c4 == c.cc:
            if c.slot:
                n.upshift_calls += 1
            if live & T_GEAR:
                n.blocked += 1
            elif FIRST_FORWARD <= c.c4 < GEARS - 1 and c.omega >= INSTANT_AT * limit:
                c.c4 = c.c4 + 1
                c.cc = c.c4
                c.clutch_pos = 1.0
                c.clutch_engage = 1.0
                c.clutch_target = 1.0
                instant = True

        # game: gearbox
        if not instant:
            if c.c4 == c.cc:
                cand = c.c4
                if drive < 0.0 and c.speed < 0.5 and c.c4 != REVERSE_INDEX:
                    cand = REVERSE_INDEX
                elif drive > 0.0 and c.c4 == REVERSE_INDEX and c.speed > -0.5:
                    cand = FIRST_FORWARD
                elif c.c4 >= FIRST_FORWARD:
                    if c.omega >= UPSHIFT_AT * limit and c.c4 < GEARS - 1:
                        cand = c.c4 + 1
                    elif c.omega <= DOWNSHIFT_AT * limit and c.c4 > FIRST_FORWARD:
                        cand = c.c4 - 1
                c.cc = cand
            if c.cc < c.min_gear:
                c.cc = c.min_gear
            if c.cc > c.max_gear:
                c.cc = c.max_gear
            if c.c4 != c.cc:
                if c.clutch_engage == 0.0 or c.clutch_mode == 0 or c.clutch_mode == 2:
                    if c.shift_timer >= SHIFT_DELAY:
                        c.post_shift = POST_SHIFT_S * 0.5 if c.cc < c.c4 else POST_SHIFT_S
                        c.c4 = c.cc
                        c.shift_timer = 0.0
                    else:
                        c.shift_timer += dt

        # game: clutch coupling and the car
        ratio = RATIOS[c.c4] * FINAL_DRIVE
        wheel = c.speed / WHEEL_RADIUS
        wg = wheel * ratio
        e = 1.0 if (c.clutch_mode == 0 or c.clutch_mode == 4) else (0.0 if c.clutch_mode == 3 else c.clutch_engage)
        if e >= 1.0:
            c.omega = wg
        elif e > 0.0:
            k = e * SLIP_RATE * dt
            c.omega = c.omega + (wg - c.omega) * (k if k < 1.0 else 1.0)
        c.omega = clamp(c.omega, IDLE, limit)
        if net < 0.0 and abs(wg) < IDLE:
            net = 0.0
        force = e * net * ratio / WHEEL_RADIUS
        force -= ROLL * c.speed + AIR * c.speed * abs(c.speed)
        v0 = c.speed
        c.speed = c.speed + force / MASS * dt
        if brake > 0.0:
            dv = BRAKE * brake / MASS * dt
            if c.speed > dv:
                c.speed -= dv
            elif c.speed < -dv:
                c.speed += dv
            else:
                c.speed = 0.0
        if v0 == 0.0 and abs(c.speed) < 1e-9:
            c.speed = 0.0

    def _limiter_step(self, omega: float, limit: float, band: float) -> bool:
        c = self.car
        if not finite(omega) or not finite(limit) or limit <= 0.0:
            c.bounce_cut = False
            return False
        if not finite(band) or band < 0.0:
            band = 0.0
        if c.bounce_cut:
            if omega <= limit - band:
                c.bounce_cut = False
        elif omega >= limit:
            c.bounce_cut = True
        return c.bounce_cut

    def maintain(self, now: int) -> None:
        c = self.car
        if c.slot and self.live_bits(now) == 0 and not c.mode_saved and not c.limits_saved:
            c.slot = False
            c.t = TargetValues()

    def step(self, now_ms: int, elapsed_ms: int) -> None:
        if not self.paused and self.car.id and elapsed_ms:
            n = (elapsed_ms + SUBSTEP_MS - 1) // SUBSTEP_MS
            dt = (elapsed_ms / 1000.0) / n
            for k in range(n):
                self.substep(dt, now_ms + ((k + 1) * elapsed_ms) // n)
        self.maintain(now_ms + elapsed_ms)

    # -------------------------------------------------------------- the drivetrain API rules
    def resolve(self, vehicle: int) -> int:
        if not self.dt_enabled:
            return E_NOT_IMPLEMENTED
        if vehicle != 0:
            return E_INVALID_ARG
        return OK if self.driving() else E_INVALID_ARG

    def set_targets(self, vehicle: int, q: Request, now: int) -> int:  # noqa: C901 - mirrors g6vs_set_targets
        c = self.car
        if (q.set | q.clear) & ~T_ALL:
            return E_INVALID_ARG
        if not self.dt_enabled:
            return E_NOT_IMPLEMENTED
        if not q.set and not q.clear:
            return OK
        st = self.resolve(vehicle)
        if st != OK:
            return st if q.set else OK
        if not q.set:
            if c.slot:
                c.t.set &= ~q.clear
            return OK
        v = TargetValues()
        if q.set & T_GEAR:
            v.gear_index = gear_to_index(GEARS, REVERSE_INDEX, FIRST_FORWARD, q.gear)
            if v.gear_index < 0:
                st = E_INVALID_ARG
        if q.set & T_CLUTCH:
            if not finite(q.clutch):
                st = E_INVALID_ARG
            v.clutch = 0.0 if q.clutch < 0.0 else (1.0 if q.clutch > 1.0 else q.clutch)
        if q.set & T_THROTTLE:
            if (q.throttle_mode not in (0, 1) or not finite(q.throttle_value) or not finite(q.throttle_min)
                    or not finite(q.throttle_max)):
                st = E_INVALID_ARG
            v.throttle_mode = q.throttle_mode
            v.throttle_value = q.throttle_value
            v.throttle_min = q.throttle_min
            v.throttle_max = q.throttle_max
        if q.set & T_REVCLAMP:
            if q.reverse_clamp > 2 or q.reverse_clamp < 0:
                st = E_INVALID_ARG
            v.reverse_clamp = q.reverse_clamp
        if q.set & T_LIMITER:
            if not finite(q.limiter) or q.limiter <= 0.0 or not finite(q.limiter_band) or q.limiter_band < 0.0:
                st = E_INVALID_ARG
            v.limiter = q.limiter
            v.limiter_band = q.limiter_band
        if q.set & T_ENGINE:
            v.engine_mode = q.engine_mode
            if q.engine_mode == 0:
                if not finite(q.engine_rad_s) or q.engine_rad_s <= 0.0:
                    st = E_INVALID_ARG
                v.engine_rad_s = q.engine_rad_s
            elif q.engine_mode == 1:
                v.engine_match_index = gear_to_index(GEARS, REVERSE_INDEX, FIRST_FORWARD, q.engine_match_gear)
                if v.engine_match_index < 0 or not finite(q.engine_offset):
                    st = E_INVALID_ARG
                v.engine_offset = q.engine_offset
            else:
                st = E_INVALID_ARG
        if q.set & T_SHIFT:
            if not finite(q.shift_time) or q.shift_time <= 0.0 or q.shift_time > 10.0:
                st = E_INVALID_ARG
            v.shift_time = q.shift_time
        if st != OK:
            return st
        if not c.slot:
            c.slot = True
            c.t = TargetValues()
        c.t.set &= ~q.clear
        for i in range(T_KINDS):
            b = 1 << i
            if not (q.set & b):
                continue
            c.t.set |= b
            c.t.expires[i] = now + lapse(q.lapse_ms)
            if b == T_GEAR:
                c.t.gear_index = v.gear_index
            elif b == T_CLUTCH:
                c.t.clutch = v.clutch
            elif b == T_THROTTLE:
                c.t.throttle_mode, c.t.throttle_value = v.throttle_mode, v.throttle_value
                c.t.throttle_min, c.t.throttle_max = v.throttle_min, v.throttle_max
            elif b == T_LIMITER:
                c.t.limiter, c.t.limiter_band = v.limiter, v.limiter_band
            elif b == T_REVCLAMP:
                c.t.reverse_clamp = v.reverse_clamp
            elif b == T_ENGINE:
                c.t.engine_mode, c.t.engine_rad_s = v.engine_mode, v.engine_rad_s
                c.t.engine_match_index, c.t.engine_offset = v.engine_match_index, v.engine_offset
            else:
                c.t.shift_time = v.shift_time
        self.hooks = 3
        return OK

    def clear(self, vehicle: int) -> int:
        st = self.resolve(vehicle)
        if st != OK:
            return st
        if self.car.slot:
            self.car.t.set = 0
        return OK
