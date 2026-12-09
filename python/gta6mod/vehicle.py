"""Vehicle state and drivetrain (API 0.6; reference: sdk/docs/vehicle.md).

Two layers over the runtime's tables (``g6_vehicle_state_api``, ``g6_drivetrain_api`` in gta6mod.h):

* **Vehicle state** -- is the player in play, in which seat, in which vehicle (an opaque id to compare), an aircraft?
  Memory reads in the runtime, safe from any thread::

      from gta6mod import vehicle
      s = vehicle.state()                    # VehicleState(seat=Seat.DRIVER, vehicle_id=..., why=Why.OK, ...)
      if vehicle.seat() == vehicle.Seat.DRIVER: ...

* **Drivetrain** -- reads (gear, ratios, engine speed, clutch, throttle) and *targets* the runtime's physics hooks
  apply on every substep. A target lapses ``lapse_ms`` (default 250) after its last refresh, so a stopped mod hands
  the car back to the game. ``vehicle.drivetrain`` sends one-shot targets (refresh them yourself every tick);
  ``Hold`` (``player.drivetrain()``, ``Vehicle.drivetrain``, ``Mod.drivetrain()`` in ``gta6mod.game``) keeps them and
  refreshes them every tick until released::

      dt = vehicle.drivetrain
      r = dt.read()                          # Reading or None (on foot, passenger, aircraft, paused, unavailable)
      dt.set_gear(2); dt.set_clutch(0.0)     # one refresh each; repeat every tick

Rules worth knowing (the runtime's, and the mock's): only the vehicle the player *drives* (not an aircraft, in play)
has a drivetrain here; script handles are refused (no resolver yet); there is no neutral gear (neutral = clutch 0);
a pinned new gear engages only while the clutch engagement is exactly 0; the engine target applies only while the
clutch is open. The drivetrain ships disabled in the game (``[drivetrain] enable=0``) until its first live check:
``status().available`` is then False and ``status().reason`` says why. Nothing here has run in the game yet.
"""
from __future__ import annotations

import ctypes
import enum
import struct
from dataclasses import dataclass, fields, replace

from . import vehicle_sim as _sim

VEHICLE_ABI_MAJOR = 1
DRIVETRAIN_ABI_MAJOR = 1

REVERSE = -1
RAD_TO_RPM = 9.549296  # 60 / 2 pi

# target bits (G6_DT_*)
GEAR, CLUTCH, THROTTLE, LIMITER, REVERSE_CLAMP, ENGINE, SHIFT_TIME = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40
ALL = 0x7F
KINDS = {"gear": GEAR, "clutch": CLUTCH, "throttle": THROTTLE, "limiter": LIMITER, "reverse_clamp": REVERSE_CLAMP,
         "engine": ENGINE, "shift_time": SHIFT_TIME}

THROTTLE_ABSOLUTE, THROTTLE_SCALE = 0, 1
REVCLAMP_OFF, REVCLAMP_FORWARD_GEARS, REVCLAMP_ALL_GEARS = 0, 1, 2
ENGINE_ABSOLUTE, ENGINE_MATCH_GEAR = 0, 1

# g6_status values used here
OK, E_INVALID_ARG, E_NOT_IMPLEMENTED, E_INTERNAL = 0, 1, 8, 100


class Seat(enum.IntEnum):
    NONE = 0
    DRIVER = 1
    AIRCRAFT_PILOT = 2
    PASSENGER = 3


class Why(enum.IntEnum):
    OK = 0
    UNBOUND = 1
    FRONTEND = 2
    GAME_PAUSED = 3
    SECOND_PAUSE = 4
    PAUSE_TOKENS = 5
    MAP_OPEN = 6
    NO_PLAYER = 7
    BAD_PLAYER = 8
    ON_FOOT = 9
    BAD_ECS = 10
    BAD_VEHICLE = 11
    DRIVER_UNKNOWN = 12


class HookState(enum.IntEnum):
    OFF = 0
    PENDING = 1
    INSTALLING = 2
    LIVE = 3
    FAILED = 4
    REMOVED = 5


def _seat(v: int) -> Seat:
    try:
        return Seat(v)
    except ValueError:
        return Seat.NONE


def _why(v: int):
    try:
        return Why(v)
    except ValueError:
        return int(v)


@dataclass(frozen=True)
class VehicleState:
    bound: bool = False
    in_play: bool = False
    seat: Seat = Seat.NONE
    aircraft: bool = False
    cinematic: bool = False
    vehicle_type: int = 0xFFFFFFFF
    vehicle_id: int = 0          # opaque: compare it, never treat it as an address or an entity handle
    why: Why = Why.UNBOUND


@dataclass(frozen=True)
class Reading:
    """One drivetrain reading (g6_dt_reading). Engine speeds in rad/s; ``*_rpm`` properties convert."""
    valid: bool
    uncertain: int
    gear: int                    # -1 reverse, 1..N forward, 0 = not a numbered gear
    target_gear: int
    gear_index: int
    target_gear_index: int
    gear_count: int
    reverse_index: int
    first_forward_index: int
    min_gear_index: int
    max_gear_index: int
    forward_gears: int
    ratios: tuple
    final_drive: float
    overall_ratio: float
    engine_rad_s: float
    engine_rpm: float
    redline_rad_s: float
    idle_rad_s: float
    rev_limit_rad_s: float
    clutch_mode: int
    clutch_engagement: float
    clutch_position: float
    clutch_target: float
    throttle: float
    shift_timer_s: float
    continuous_ratio: bool
    shifting: bool
    engine_count: int
    live_targets: int

    @property
    def redline_rpm(self) -> float:
        return self.redline_rad_s * RAD_TO_RPM

    @property
    def idle_rpm(self) -> float:
        return self.idle_rad_s * RAD_TO_RPM

    @property
    def rev_limit_rpm(self) -> float:
        return self.rev_limit_rad_s * RAD_TO_RPM

    def gear_text(self, gear: int | None = None) -> str:
        g = self.gear if gear is None else gear
        return "R" if g == -1 else ("N" if g == 0 else str(g))


@dataclass(frozen=True)
class Status:
    available: bool
    hooks: HookState
    live_vehicles: int = 0
    lost_restores: int = 0
    faults: int = 0
    applied_gear: int = 0
    applied_clutch: int = 0
    applied_throttle: int = 0
    applied_engine: int = 0
    applied_shift: int = 0
    upshift_blocked: int = 0
    unmatched: int = 0
    owner_mismatch: int = 0
    prestep_calls: int = 0
    throttle_calls: int = 0
    clutch_calls: int = 0
    upshift_calls: int = 0
    reason: str = ""


@dataclass(frozen=True)
class Targets:
    """One set_targets request (g6_dt_targets). ``set`` refreshes those bits, ``clear`` drops them first."""
    set: int = 0
    clear: int = 0
    lapse_ms: int = 0
    gear: int = 0
    clutch: float = 1.0
    throttle_mode: int = THROTTLE_ABSOLUTE
    throttle_value: float = 0.0
    throttle_min: float = -1.0
    throttle_max: float = 1.0
    reverse_clamp: int = REVCLAMP_OFF
    limiter_rad_s: float = 0.0
    limiter_band_rad_s: float = 0.0
    engine_mode: int = ENGINE_ABSOLUTE
    engine_rad_s: float = 0.0
    engine_match_gear: int = 0
    engine_offset_rad_s: float = 0.0
    shift_time_s: float = 0.0


class VehicleError(RuntimeError):
    pass


def f32(v: float) -> float:
    """Round to a C float, as the C tables do with every float they receive."""
    try:
        return struct.unpack("<f", struct.pack("<f", v))[0]
    except OverflowError:
        return float("inf") if v > 0 else float("-inf")


# ---------------------------------------------------------------- ctypes mirrors of gta6mod.h
_st = ctypes.c_int


class G6VehicleState(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("bound", ctypes.c_uint8), ("in_play", ctypes.c_uint8),
                ("aircraft", ctypes.c_uint8), ("cinematic", ctypes.c_uint8), ("seat", ctypes.c_int32),
                ("why", ctypes.c_int32), ("vehicle_type", ctypes.c_uint32), ("vehicle", ctypes.c_uint64)]


class G6VehicleStateApi(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("abi_major", ctypes.c_uint16), ("abi_minor", ctypes.c_uint16),
                ("in_play", ctypes.CFUNCTYPE(ctypes.c_int32)),
                ("seat", ctypes.CFUNCTYPE(ctypes.c_int32)),
                ("player_vehicle", ctypes.CFUNCTYPE(ctypes.c_uint64)),
                ("vehicle_is_aircraft", ctypes.CFUNCTYPE(ctypes.c_int32, ctypes.c_uint64)),
                ("cinematic_camera_active", ctypes.CFUNCTYPE(ctypes.c_int32)),
                ("read", ctypes.CFUNCTYPE(_st, ctypes.POINTER(G6VehicleState)))]


_i32, _u32, _f = ctypes.c_int32, ctypes.c_uint32, ctypes.c_float


class G6DtReading(ctypes.Structure):
    _fields_ = [("size", _u32), ("valid", _u32), ("uncertain", _u32), ("gear", _i32), ("target_gear", _i32),
                ("gear_index", _i32), ("target_gear_index", _i32), ("gear_count", _i32), ("reverse_index", _i32),
                ("first_forward_index", _i32), ("min_gear_index", _i32), ("max_gear_index", _i32),
                ("forward_gears", _i32), ("ratio_count", _u32), ("ratios", _f * 16), ("final_drive", _f),
                ("overall_ratio", _f), ("engine_rad_s", _f), ("engine_rpm", _f), ("redline_rad_s", _f),
                ("idle_rad_s", _f), ("rev_limit_rad_s", _f), ("clutch_mode", _i32), ("clutch_engagement", _f),
                ("clutch_position", _f), ("clutch_target", _f), ("throttle", _f), ("shift_timer_s", _f),
                ("continuous_ratio", ctypes.c_uint8), ("shifting", ctypes.c_uint8), ("engine_count", ctypes.c_uint8),
                ("pad", ctypes.c_uint8), ("live_targets", _u32)]


class G6DtTargets(ctypes.Structure):
    _fields_ = [("size", _u32), ("set", _u32), ("clear", _u32), ("lapse_ms", _u32), ("gear", _i32), ("clutch", _f),
                ("throttle_mode", _u32), ("throttle_value", _f), ("throttle_min", _f), ("throttle_max", _f),
                ("reverse_clamp", _u32), ("limiter_rad_s", _f), ("limiter_band_rad_s", _f), ("engine_mode", _u32),
                ("engine_rad_s", _f), ("engine_match_gear", _i32), ("engine_offset_rad_s", _f), ("shift_time_s", _f)]


class G6DtStatus(ctypes.Structure):
    _fields_ = [("size", _u32), ("available", _u32), ("hooks", _u32), ("live_vehicles", _u32),
                ("lost_restores", _u32), ("faults", _u32)] + [
        (n, ctypes.c_uint64) for n in ("applied_gear", "applied_clutch", "applied_throttle", "applied_engine",
                                       "applied_shift", "upshift_blocked", "unmatched", "owner_mismatch",
                                       "prestep_calls", "throttle_calls", "clutch_calls", "upshift_calls")] + [
        ("reason", ctypes.c_char * 200)]


class G6DrivetrainApi(ctypes.Structure):
    _fields_ = [("size", _u32), ("abi_major", ctypes.c_uint16), ("abi_minor", ctypes.c_uint16),
                ("read", ctypes.CFUNCTYPE(_st, ctypes.c_int32, ctypes.POINTER(G6DtReading))),
                ("set_targets", ctypes.CFUNCTYPE(_st, ctypes.c_int32, ctypes.POINTER(G6DtTargets))),
                ("clear", ctypes.CFUNCTYPE(_st, ctypes.c_int32)),
                ("status", ctypes.CFUNCTYPE(_st, ctypes.POINTER(G6DtStatus)))]


def _reading_from(r) -> Reading:
    n = max(0, min(int(r.ratio_count), 16))
    return Reading(bool(r.valid), int(r.uncertain), r.gear, r.target_gear, r.gear_index, r.target_gear_index,
                   r.gear_count, r.reverse_index, r.first_forward_index, r.min_gear_index, r.max_gear_index,
                   r.forward_gears, tuple(r.ratios[:n]), r.final_drive, r.overall_ratio, r.engine_rad_s, r.engine_rpm,
                   r.redline_rad_s, r.idle_rad_s, r.rev_limit_rad_s, r.clutch_mode, r.clutch_engagement,
                   r.clutch_position, r.clutch_target, r.throttle, r.shift_timer_s, bool(r.continuous_ratio),
                   bool(r.shifting), r.engine_count, int(r.live_targets))


class CVehicle:
    """The C tables (host table of the C mock or of the in-game runtime, or the addresses _g6 hands out)."""

    available = True

    def __init__(self, state_api: G6VehicleStateApi | None, dt_api: G6DrivetrainApi | None, keep=None) -> None:
        self.vs, self.dt, self._keep = state_api, dt_api, keep

    @staticmethod
    def check(vs, dt) -> tuple:
        vs = vs if vs is not None and vs.abi_major == VEHICLE_ABI_MAJOR and vs.size >= ctypes.sizeof(G6VehicleStateApi) else None
        dt = dt if dt is not None and dt.abi_major == DRIVETRAIN_ABI_MAJOR and dt.size >= ctypes.sizeof(G6DrivetrainApi) else None
        return vs, dt

    @classmethod
    def from_addresses(cls, vs_addr: int, dt_addr: int) -> "CVehicle | None":
        vs = G6VehicleStateApi.from_address(vs_addr) if vs_addr else None
        dt = G6DrivetrainApi.from_address(dt_addr) if dt_addr else None
        vs, dt = cls.check(vs, dt)
        return cls(vs, dt) if vs is not None else None

    # vehicle state
    def state(self) -> VehicleState:
        s = G6VehicleState()
        s.size = ctypes.sizeof(G6VehicleState)
        if self.vs.read(ctypes.byref(s)) != OK:
            raise VehicleError("vehicle_state.read failed")
        return VehicleState(bool(s.bound), bool(s.in_play), _seat(s.seat), bool(s.aircraft), bool(s.cinematic),
                            int(s.vehicle_type), int(s.vehicle), _why(s.why))

    def in_play(self) -> bool:
        return bool(self.vs.in_play())

    def seat(self) -> Seat:
        return _seat(self.vs.seat())

    def player_vehicle(self) -> int:
        return int(self.vs.player_vehicle())

    def is_aircraft(self, vid: int) -> bool:
        return bool(self.vs.vehicle_is_aircraft(ctypes.c_uint64(int(vid) & 0xFFFFFFFFFFFFFFFF)))

    def cinematic(self) -> bool:
        return bool(self.vs.cinematic_camera_active())

    # drivetrain
    def dt_read(self, vehicle: int) -> tuple[int, Reading | None]:
        if self.dt is None:
            return E_NOT_IMPLEMENTED, None
        r = G6DtReading()
        r.size = ctypes.sizeof(G6DtReading)
        st = self.dt.read(int(vehicle), ctypes.byref(r))
        return st, (_reading_from(r) if st == OK else None)

    def dt_set(self, vehicle: int, t: Targets) -> int:
        if self.dt is None:
            return E_NOT_IMPLEMENTED
        c = G6DtTargets(ctypes.sizeof(G6DtTargets), t.set & 0xFFFFFFFF, t.clear & 0xFFFFFFFF, max(0, int(t.lapse_ms)),
                        int(t.gear), t.clutch, t.throttle_mode, t.throttle_value, t.throttle_min, t.throttle_max,
                        t.reverse_clamp, t.limiter_rad_s, t.limiter_band_rad_s, t.engine_mode, t.engine_rad_s,
                        int(t.engine_match_gear), t.engine_offset_rad_s, t.shift_time_s)
        return int(self.dt.set_targets(int(vehicle), ctypes.byref(c)))

    def dt_clear(self, vehicle: int) -> int:
        return E_NOT_IMPLEMENTED if self.dt is None else int(self.dt.clear(int(vehicle)))

    def dt_status(self) -> Status:
        if self.dt is None:
            return Status(False, HookState.OFF, reason="the runtime has no drivetrain table")
        s = G6DtStatus()
        s.size = ctypes.sizeof(G6DtStatus)
        if self.dt.status(ctypes.byref(s)) != OK:
            raise VehicleError("drivetrain.status failed")
        vals = {f.name: getattr(s, f.name) for f in fields(Status) if f.name not in ("available", "hooks", "reason")}
        try:
            hooks = HookState(s.hooks)
        except ValueError:
            hooks = HookState.OFF
        return Status(bool(s.available), hooks, reason=s.reason.decode("utf-8", "replace"), **vals)


class PyVehicle:
    """The pure-Python mock: vehicle_sim.World behind the same methods (the C mock's rules, gta6mod_mock.dll).

    Scenario hooks (``scenario.py``): ``seat_event(seat, number, aircraft)``, ``pause(on)``, ``pedal(v)``,
    ``enable(on)``, ``clutch_mode(m)``; ``step(now, elapsed)`` runs from ``MockBackend.step``."""

    available = True

    def __init__(self, clock) -> None:
        self.w = _sim.World()
        self._clock = clock

    def reset(self) -> None:
        self.w.reset()

    # vehicle state
    def state(self) -> VehicleState:
        w = self.w
        vtype = (_sim.AIRCRAFT_TYPE if w.aircraft else _sim.CAR_TYPE) if w.vehicle else 0xFFFFFFFF
        return VehicleState(True, not w.paused, _seat(w.seat_now()), bool(w.vehicle and w.aircraft), False, vtype,
                            w.vehicle, _why(w.why()))

    def in_play(self) -> bool:
        return not self.w.paused

    def seat(self) -> Seat:
        return _seat(self.w.seat_now())

    def player_vehicle(self) -> int:
        return self.w.vehicle

    def is_aircraft(self, vid: int) -> bool:
        return bool(vid) and vid == self.w.vehicle and self.w.aircraft

    def cinematic(self) -> bool:
        return False

    # drivetrain
    def dt_read(self, vehicle: int) -> tuple[int, Reading | None]:
        st = self.w.resolve(int(vehicle))
        if st != OK:
            return st, None
        c, S = self.w.car, _sim
        g = lambda i: S.index_to_gear(S.GEARS, S.REVERSE_INDEX, S.FIRST_FORWARD, i)  # noqa: E731
        return OK, Reading(
            True, 0x7F, g(c.c4), g(c.cc), c.c4, c.cc, S.GEARS, S.REVERSE_INDEX, S.FIRST_FORWARD, c.min_gear, c.max_gear,
            S.GEARS - S.FIRST_FORWARD, tuple(f32(x) for x in S.RATIOS), f32(S.FINAL_DRIVE),
            f32(S.RATIOS[c.c4] * S.FINAL_DRIVE), f32(c.omega), f32(c.omega * S.RAD_TO_RPM), f32(S.REDLINE), f32(S.IDLE),
            f32(S.LIMIT_FACTOR * S.REDLINE), c.clutch_mode, f32(c.clutch_engage), f32(c.clutch_pos),
            f32(c.clutch_target), f32(c.throttle_mag), f32(c.shift_timer), False, c.c4 != c.cc, 1,
            self.w.live_bits(self._clock()))

    def dt_set(self, vehicle: int, t: Targets) -> int:
        u = lambda v: int(v) & 0xFFFFFFFF  # noqa: E731 - the C fields are uint32_t
        q = _sim.Request(u(t.set), u(t.clear), u(max(0, int(t.lapse_ms))), int(t.gear), f32(t.clutch), u(t.throttle_mode),
                         f32(t.throttle_value), f32(t.throttle_min), f32(t.throttle_max), u(t.reverse_clamp),
                         f32(t.limiter_rad_s), f32(t.limiter_band_rad_s), u(t.engine_mode), f32(t.engine_rad_s),
                         int(t.engine_match_gear), f32(t.engine_offset_rad_s), f32(t.shift_time_s))
        return self.w.set_targets(int(vehicle), q, self._clock())

    def dt_clear(self, vehicle: int) -> int:
        return self.w.clear(int(vehicle))

    def dt_status(self) -> Status:
        w, n = self.w, self.w.n
        return Status(w.dt_enabled, HookState(w.hooks if w.dt_enabled else 0), 1 if w.car.slot else 0, n.lost, 0,
                      n.gear, n.clutch, n.throttle, n.engine, n.shift, n.blocked, 0, 0, n.prestep, n.throttle_calls,
                      n.clutch_calls, n.upshift_calls,
                      "" if w.dt_enabled else
                      "disabled: [drivetrain] enable=0 in gta6mod_runtime.ini (mock: g6_mock_drivetrain_enable(0))")

    # scenario hooks
    def seat_event(self, seat: int, number: int, aircraft: bool) -> bool:
        return self.w.set_seat(int(seat), int(number), bool(aircraft))

    def pause(self, on: bool) -> None:
        self.w.paused = bool(on)

    def pedal(self, v: float) -> None:
        v = f32(v)
        self.w.pedal = 0.0 if v != v else (-1.0 if v < -1.0 else (1.0 if v > 1.0 else v))

    def enable(self, on: bool) -> None:
        self.w.dt_enabled = bool(on)

    def clutch_mode(self, mode: int) -> None:
        if 0 <= mode <= 4 and self.w.car.id:
            self.w.set_clutch_mode(int(mode))

    def speed(self) -> float:
        return self.w.car.speed

    def step(self, now_ms: int, elapsed_ms: int) -> None:
        self.w.step(int(now_ms), int(elapsed_ms))


# ---------------------------------------------------------------- module-level API
def _layer(required: bool = True):
    from . import runtime as _rt
    v = getattr(_rt.current().backend, "vehicle", None)
    if v is None and required:
        raise VehicleError("this runtime has no vehicle layer (older than API 0.6)")
    return v


def available() -> bool:
    """True when the runtime has the vehicle-state table (API 0.6)."""
    return _layer(False) is not None


def state() -> VehicleState:
    """Everything in one pass (``VehicleState``)."""
    return _layer().state()


def in_play() -> bool:
    return _layer().in_play()


def seat() -> Seat:
    return _layer().seat()


def player_vehicle_id() -> int:
    """Opaque id of the vehicle the player is in (any seat, also while paused); 0 on foot. Compare it, nothing else:
    it is not an entity handle (``player.vehicle()`` gives the ``Vehicle``)."""
    return _layer().player_vehicle()


def is_aircraft(vehicle_id: int) -> bool:
    return _layer().is_aircraft(vehicle_id)


def cinematic_camera_active() -> bool:
    return _layer().cinematic()


class _Drivetrain:
    """``vehicle.drivetrain``: one-shot reads and targets (sdk/docs/drivetrain_abi.md section 7). Each setter refreshes
    its own target once; repeat it every tick while it should hold, or use a ``Hold``. Setters return True when the
    runtime accepted the target; ``last_status`` keeps the g6_status of the last call."""

    REVERSE = REVERSE
    RAD_TO_RPM = RAD_TO_RPM

    def __init__(self) -> None:
        self.last_status = OK

    def available(self) -> bool:
        v = _layer(False)
        return v is not None and v.dt_status().available

    def read(self, vehicle: int = 0) -> Reading | None:
        st, r = _layer().dt_read(vehicle)
        self.last_status = st
        return r

    def status(self) -> Status:
        return _layer().dt_status()

    def targets(self, vehicle: int = 0, **kw) -> bool:
        """Several targets in one set_targets: ``targets(set=GEAR | CLUTCH, gear=2, clutch=0.0, lapse_ms=300)``."""
        return self.send(Targets(**kw), vehicle)

    def send(self, t: Targets, vehicle: int = 0) -> bool:
        self.last_status = _layer().dt_set(vehicle, t)
        return self.last_status == OK

    def set_gear(self, gear: int, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.send(Targets(set=GEAR, gear=int(gear), lapse_ms=lapse_ms), vehicle)

    def set_clutch(self, engagement: float, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.send(Targets(set=CLUTCH, clutch=float(engagement), lapse_ms=lapse_ms), vehicle)

    def set_throttle(self, value: float, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.send(Targets(set=THROTTLE, throttle_mode=THROTTLE_ABSOLUTE, throttle_value=float(value),
                                 lapse_ms=lapse_ms), vehicle)

    def scale_throttle(self, scale: float, lo: float = -1.0, hi: float = 1.0, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.send(Targets(set=THROTTLE, throttle_mode=THROTTLE_SCALE, throttle_value=float(scale),
                                 throttle_min=float(lo), throttle_max=float(hi), lapse_ms=lapse_ms), vehicle)

    def set_limiter(self, limit_rad_s: float, band_rad_s: float = 0.0, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.send(Targets(set=LIMITER, limiter_rad_s=float(limit_rad_s), limiter_band_rad_s=float(band_rad_s),
                                 lapse_ms=lapse_ms), vehicle)

    def set_limiter_rpm(self, limit_rpm: float, band_rpm: float = 0.0, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.set_limiter(limit_rpm / RAD_TO_RPM, band_rpm / RAD_TO_RPM, lapse_ms, vehicle)

    def clamp_reverse(self, mode: str = "forward", lapse_ms: int = 0, vehicle: int = 0) -> bool:
        m = {"off": REVCLAMP_OFF, "forward": REVCLAMP_FORWARD_GEARS, "all": REVCLAMP_ALL_GEARS}[mode]
        return self.send(Targets(set=REVERSE_CLAMP, reverse_clamp=m, lapse_ms=lapse_ms), vehicle)

    def set_engine(self, rad_s: float, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.send(Targets(set=ENGINE, engine_mode=ENGINE_ABSOLUTE, engine_rad_s=float(rad_s), lapse_ms=lapse_ms),
                         vehicle)

    def set_engine_rpm(self, rpm: float, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.set_engine(rpm / RAD_TO_RPM, lapse_ms, vehicle)

    def match_gear(self, gear: int, offset_rad_s: float = 0.0, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.send(Targets(set=ENGINE, engine_mode=ENGINE_MATCH_GEAR, engine_match_gear=int(gear),
                                 engine_offset_rad_s=float(offset_rad_s), lapse_ms=lapse_ms), vehicle)

    def set_shift_time(self, seconds: float, lapse_ms: int = 0, vehicle: int = 0) -> bool:
        return self.send(Targets(set=SHIFT_TIME, shift_time_s=float(seconds), lapse_ms=lapse_ms), vehicle)

    def release(self, *kinds: str, vehicle: int = 0) -> bool:
        """Drop targets now: ``release("gear", "clutch")``; no names = every target (``clear``)."""
        if not kinds:
            return self.clear(vehicle)
        bits = 0
        for k in kinds:
            bits |= KINDS[k]
        return self.send(Targets(clear=bits), vehicle)

    def clear(self, vehicle: int = 0) -> bool:
        self.last_status = _layer().dt_clear(vehicle)
        return self.last_status == OK


drivetrain = _Drivetrain()


# ---------------------------------------------------------------- holding targets (the script layer)
_FIELDS = {
    GEAR: ("gear",),
    CLUTCH: ("clutch",),
    THROTTLE: ("throttle_mode", "throttle_value", "throttle_min", "throttle_max"),
    LIMITER: ("limiter_rad_s", "limiter_band_rad_s"),
    REVERSE_CLAMP: ("reverse_clamp",),
    ENGINE: ("engine_mode", "engine_rad_s", "engine_match_gear", "engine_offset_rad_s"),
    SHIFT_TIME: ("shift_time_s",),
}


class Hold:
    """Drivetrain targets the script layer holds for you: each setter takes effect now and is refreshed every tick
    (by the scheduler script ``gta6mod.drivetrain``) until ``release()``.

    It follows one vehicle: the vehicle the player drives when the first target was accepted. When the player is in
    another vehicle or on foot, every held target is dropped (``lost`` says why) instead of moving to the next car.
    While the player is only paused or briefly a passenger of the same car, the targets stay held and the refresh is
    refused (the runtime lets them lapse), then they apply again. ``Mod.drivetrain()`` holds are released by
    ``Mod.stop()``; every hold is released when the script host stops."""

    def __init__(self, registry: "_Holds", handle: int | None = None, lapse_ms: int = 0, owner=None) -> None:
        self._reg = registry
        self.handle = handle            # a Vehicle handle: hold only while the player drives that vehicle
        self.lapse_ms = int(lapse_ms)
        self.owner = owner
        self.bits = 0
        self.values = Targets()
        self.vehicle_id = 0             # the vehicle the held targets belong to (0 = not bound yet)
        self.last_status = OK
        self.lost = ""

    # -- reads
    def read(self) -> Reading | None:
        if not self._mine():
            return None
        st, r = _layer().dt_read(0)
        self.last_status = st
        return r

    def status(self) -> Status:
        return _layer().dt_status()

    @property
    def held(self) -> set[str]:
        return {k for k, b in KINDS.items() if self.bits & b}

    @property
    def active(self) -> bool:
        return self.bits != 0

    # -- setters (held)
    def _hold(self, bit: int, **values) -> bool:
        self.values = replace(self.values, **values)
        self.bits |= bit
        self.lost = ""
        self._reg.add(self)
        return self._push()

    def set_gear(self, gear: int) -> bool:
        return self._hold(GEAR, gear=int(gear))

    def set_clutch(self, engagement: float) -> bool:
        return self._hold(CLUTCH, clutch=float(engagement))

    def set_throttle(self, value: float) -> bool:
        return self._hold(THROTTLE, throttle_mode=THROTTLE_ABSOLUTE, throttle_value=float(value),
                          throttle_min=-1.0, throttle_max=1.0)

    def scale_throttle(self, scale: float, lo: float = -1.0, hi: float = 1.0) -> bool:
        return self._hold(THROTTLE, throttle_mode=THROTTLE_SCALE, throttle_value=float(scale), throttle_min=float(lo),
                          throttle_max=float(hi))

    def set_limiter(self, limit_rad_s: float, band_rad_s: float = 0.0) -> bool:
        return self._hold(LIMITER, limiter_rad_s=float(limit_rad_s), limiter_band_rad_s=float(band_rad_s))

    def set_limiter_rpm(self, limit_rpm: float, band_rpm: float = 0.0) -> bool:
        return self.set_limiter(limit_rpm / RAD_TO_RPM, band_rpm / RAD_TO_RPM)

    def clamp_reverse(self, mode: str = "forward") -> bool:
        m = {"off": REVCLAMP_OFF, "forward": REVCLAMP_FORWARD_GEARS, "all": REVCLAMP_ALL_GEARS}[mode]
        return self._hold(REVERSE_CLAMP, reverse_clamp=m)

    def set_engine(self, rad_s: float) -> bool:
        return self._hold(ENGINE, engine_mode=ENGINE_ABSOLUTE, engine_rad_s=float(rad_s))

    def set_engine_rpm(self, rpm: float) -> bool:
        return self.set_engine(rpm / RAD_TO_RPM)

    def match_gear(self, gear: int, offset_rad_s: float = 0.0) -> bool:
        return self._hold(ENGINE, engine_mode=ENGINE_MATCH_GEAR, engine_match_gear=int(gear),
                          engine_offset_rad_s=float(offset_rad_s))

    def set_shift_time(self, seconds: float) -> bool:
        return self._hold(SHIFT_TIME, shift_time_s=float(seconds))

    def release(self, *kinds: str) -> None:
        """Stop holding ``kinds`` (no names: everything) and drop them in the runtime now."""
        bits = ALL if not kinds else 0
        for k in kinds:
            bits |= KINDS[k]
        dropped = self.bits & bits
        self.bits &= ~bits
        if dropped and self.vehicle_id and self._mine():
            self.last_status = _layer().dt_set(0, Targets(clear=dropped))
        if not self.bits:
            self.vehicle_id = 0
            self._reg.discard(self)

    # -- refresh
    def _mine(self) -> bool:
        """The player drives the vehicle this hold is for (the native check of a handle runs on the script thread)."""
        if self.handle is None:
            return True
        from .game.world import player as _player
        v = _player.vehicle()
        return v is not None and v.handle == self.handle

    def _push(self) -> bool:
        if not self.bits:
            return True
        layer = _layer()
        vid = layer.player_vehicle()
        if self.vehicle_id and vid != self.vehicle_id:
            self._drop("the player left the vehicle" if not vid else "the player is in another vehicle")
            return False
        if not self._mine():
            self.last_status = E_INVALID_ARG
            return False
        self.last_status = layer.dt_set(0, replace(self.values, set=self.bits, clear=0, lapse_ms=self.lapse_ms))
        if self.last_status == OK and not self.vehicle_id:
            self.vehicle_id = vid
        return self.last_status == OK

    def _drop(self, why: str) -> None:
        self.bits = 0
        self.vehicle_id = 0
        self.lost = why
        self._reg.discard(self)


class _Holds:
    """The holds of one scheduler and its refresh script."""

    SCRIPT = "gta6mod.drivetrain"

    def __init__(self, sched) -> None:
        self.sched = sched
        self.live: list[Hold] = []
        self.by_key: dict = {}
        self.script = False
        sched.on_stop(self.release_all)

    def add(self, h: Hold) -> None:
        if h not in self.live:
            self.live.append(h)
        if not self.script and not self.sched.stopped:
            self.script = True
            self.sched.add(self.SCRIPT, self._refresh)

    def discard(self, h: Hold) -> None:
        if h in self.live:
            self.live.remove(h)

    def _refresh(self):
        from .script import wait
        while True:
            for h in list(self.live):
                h._push()
            yield wait(0)

    def release_all(self) -> None:
        for h in list(self.live):
            try:
                h.release()
            except Exception:  # noqa: BLE001 - the others must still be released
                pass
        self.live.clear()

    def get(self, key, make):
        h = self.by_key.get(key)
        if h is None:
            h = self.by_key[key] = make()
        return h


def holds(sched=None) -> _Holds:
    """The hold registry of ``sched`` (default: the current scheduler)."""
    from . import script as _script
    sched = sched or _script.scheduler()
    reg = getattr(sched, "_g6_drivetrain_holds", None)
    if reg is None:
        reg = _Holds(sched)
        sched._g6_drivetrain_holds = reg
    return reg
