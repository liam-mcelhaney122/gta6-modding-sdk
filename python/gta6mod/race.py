"""Race progress: pure functions and a tracker. No game calls (sdk/docs/race.md).

    from gta6mod.race import Route, RaceProgress

    route = Route(points, closed=True)                  # points from route.Recording.points(), or your own
    race = RaceProgress(route, ["player", "ai1", "ai2"], laps=3, checkpoint_every_m=200.0)
    race.start(now_ms, positions)                       # {racer: (x, y, z)}
    for ev in race.update(now_ms, positions):           # every tick (or every few)
        ...                                             # ev.kind: checkpoint, lap, finish, off_route, on_route
    race.standings()                                    # racer ids, first place first

Two functions port the game's own route arithmetic, read from the 1.0.2.1 handlers (static RE, findings/races/
00_race_scripting_re_report.md §5 and this module's notes), so a mod can compute what the natives would return
without a call per racer:

* ``closest_index`` = WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT's search (handler 0x144a978f0 -> 0x144a98200 ->
  0x1453532e0): squared 3D distance to each point of ``[start, stop)``, first minimum wins, -1 when the range is
  empty. ``stop`` is the point count when ``end == -1``, else ``start + max(1, end - start)`` (the span is taken
  from the unclamped start, then the start is clamped to 0), capped at the point count.
* ``distance_along`` = GET_WAYPOINT_DISTANCE_ALONG_ROUTE (handler 0x144a87a10 -> 0x144aa9dc0 -> 0x1455b0d40): the
  summed 3D length of the polyline from point 0 to point ``min(index, count - 1)``; 0 for a negative index or no
  points.

The tracker itself is SDK logic, not the game's (the game's race programs were not followed that far, findings/
races/02 §2): progress is the projection of each racer's position on the route's segments, searched only in a
window around the racer's last progress, so a route that passes near itself cannot make a racer jump ahead.

Units: game metres (whatever unit the points use), game milliseconds. Positions are ``(x, y, z)`` sequences or
objects with ``x``, ``y``, ``z``.
"""
from __future__ import annotations

import bisect
import math
from dataclasses import dataclass, field
from typing import Iterable, Mapping, Sequence

FLT_MAX = 3.4028234663852886e38
#: A closed route whose last point lies this close to its first drops the duplicate last point.
CLOSE_EPS_M = 0.01

Point = tuple[float, float, float]


def _xyz(p) -> Point:
    if hasattr(p, "x"):
        return (float(p.x), float(p.y), float(p.z))
    x, y, z = p
    return (float(x), float(y), float(z))


def _dist(a: Point, b: Point) -> float:
    dx, dy, dz = a[0] - b[0], a[1] - b[1], a[2] - b[2]
    return math.sqrt(dx * dx + dy * dy + dz * dz)  # the Luau twin (luau/lib/race.luau) computes it the same way


# -- the game's arithmetic ------------------------------------------------------------------------------------------
def closest_index(points: Sequence, pos, start: int = 0, end: int = -1) -> int:
    """Index of the point nearest ``pos`` in the game's search range, or -1 (see the module notes)."""
    n = len(points)
    start, end = int(start), int(end)
    span = -1 if end == -1 else max(1, end - start)
    first = max(start, 0)
    stop = n if span == -1 else min(n, first + span)
    q = _xyz(pos)
    best, best_d = -1, FLT_MAX
    for i in range(first, stop):
        p = _xyz(points[i])
        dx, dy, dz = p[0] - q[0], p[1] - q[1], p[2] - q[2]
        d = dx * dx + dy * dy + dz * dz
        if d < best_d:
            best, best_d = i, d
    return best


def distance_along(points: Sequence, index: int) -> float:
    """Route length from point 0 to point ``min(index, count - 1)``; 0 for ``index < 0`` or no points."""
    n = len(points)
    index = int(index)
    if n == 0 or index < 0:
        return 0.0
    last = min(index, n - 1)
    total = 0.0
    prev = _xyz(points[0])
    for i in range(1, last + 1):
        cur = _xyz(points[i])
        total += _dist(prev, cur)
        prev = cur
    return total


# -- route geometry -------------------------------------------------------------------------------------------------
@dataclass(frozen=True)
class Projection:
    along: float     # distance along the route (0 .. length) of the nearest route point
    offset: float    # distance from the position to that route point
    segment: int     # segment index (segment i runs from point i to point i + 1, the last of a loop back to 0)


class Route:
    """A polyline route. ``closed=True``: a loop, with a segment from the last point back to the first (a last
    point within ``CLOSE_EPS_M`` of the first is dropped, so a recording that returns to its start works)."""

    def __init__(self, points: Iterable, closed: bool = False):
        pts = [_xyz(p) for p in points]
        if closed and len(pts) > 2 and _dist(pts[0], pts[-1]) < CLOSE_EPS_M:
            pts.pop()
        if len(pts) < 2:
            raise ValueError("a route needs at least 2 points")
        self.points: list[Point] = pts
        self.closed = bool(closed)
        ends = list(range(1, len(pts))) + ([0] if self.closed else [])
        self._seg: list[tuple[Point, Point, float]] = []
        self.cum: list[float] = [0.0]  # cum[i] = distance along the route at the start of segment i
        for i, j in enumerate(ends):
            a, b = pts[i], pts[j]
            ln = _dist(a, b)
            self._seg.append((a, b, ln))
            self.cum.append(self.cum[-1] + ln)
        self.length = self.cum[-1]
        if self.length <= 0.0:
            raise ValueError("a route needs a non-zero length")

    @property
    def segment_count(self) -> int:
        return len(self._seg)

    def point_distance(self, index: int) -> float:
        """Distance along the route of point ``index`` (clamped to the point range)."""
        return self.cum[min(max(int(index), 0), len(self.points) - 1)]

    def point_at(self, along: float) -> Point:
        """The route position ``along`` metres from the start (wrapped for a loop, clamped otherwise)."""
        d = float(along)
        if self.closed:
            d %= self.length
        d = min(max(d, 0.0), self.length)
        i = min(max(bisect.bisect_right(self.cum, d) - 1, 0), len(self._seg) - 1)
        a, b, ln = self._seg[i]
        t = 0.0 if ln <= 0.0 else (d - self.cum[i]) / ln
        return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t)

    def _project_seg(self, i: int, q: Point, t_lo: float = 0.0, t_hi: float = 1.0) -> tuple[float, float]:
        a, b, ln = self._seg[i]
        if ln <= 0.0:
            return self.cum[i], _dist(a, q)
        dx, dy, dz = b[0] - a[0], b[1] - a[1], b[2] - a[2]
        t = ((q[0] - a[0]) * dx + (q[1] - a[1]) * dy + (q[2] - a[2]) * dz) / (ln * ln)
        t = min(max(t, t_lo), t_hi)
        p = (a[0] + dx * t, a[1] + dy * t, a[2] + dz * t)
        return self.cum[i] + ln * t, _dist(p, q)

    def project(self, pos) -> Projection:
        """Nearest point of the whole route (ties: the smaller distance along)."""
        q = _xyz(pos)
        best = None
        for i in range(len(self._seg)):
            along, off = self._project_seg(i, q)
            if best is None or off < best.offset:
                best = Projection(along, off, i)
        return best

    def project_window(self, pos, around: float, back: float, ahead: float) -> Projection | None:
        """Nearest route point whose distance along lies in ``[around - back, around + ahead]`` (taken around the
        loop for a closed route). ``along`` of the result is in ``0 .. length``. None when the window is empty."""
        q = _xyz(pos)
        lo, hi = float(around) - max(back, 0.0), float(around) + max(ahead, 0.0)
        shifts = (-1, 0, 1) if self.closed else (0,)
        if self.closed and hi - lo >= self.length:
            return self.project(q)
        best, best_raw = None, 0.0
        for k in shifts:
            a_lo, a_hi = max(lo - k * self.length, 0.0), min(hi - k * self.length, self.length)
            if a_lo > a_hi:
                continue
            i0 = max(bisect.bisect_right(self.cum, a_lo) - 1, 0)
            i1 = min(bisect.bisect_left(self.cum, a_hi), len(self._seg) - 1)
            for i in range(i0, i1 + 1):
                ln = self._seg[i][2]
                if ln <= 0.0:
                    t_lo, t_hi = 0.0, 0.0
                else:
                    t_lo = min(max((a_lo - self.cum[i]) / ln, 0.0), 1.0)
                    t_hi = min(max((a_hi - self.cum[i]) / ln, 0.0), 1.0)
                along, off = self._project_seg(i, q, t_lo, t_hi)
                if best is None or off < best.offset or (
                        off == best.offset and abs(along - around) < abs(best_raw - around)):
                    best, best_raw = Projection(along % self.length if self.closed else along, off, i), along
        return best


# -- the tracker ----------------------------------------------------------------------------------------------------
@dataclass(frozen=True)
class RaceEvent:
    """``kind``: ``checkpoint`` (``checkpoint`` index in ``RaceProgress.checkpoints``, ``lap`` = the lap it was
    passed in, 1-based), ``lap`` (``lap`` laps completed, ``lap_ms``), ``finish`` (``place`` 1-based, ``time_ms`` =
    when the line was crossed), ``off_route`` / ``on_route`` (``offset`` metres from the route). ``time_ms`` of a
    crossing is interpolated between the two updates around it, so racers crossing in the same update are ordered
    by when they crossed."""
    kind: str
    racer: object
    time_ms: float
    lap: int | None = None
    checkpoint: int | None = None
    place: int | None = None
    lap_ms: float | None = None
    offset: float | None = None


@dataclass
class RacerState:
    racer: object
    order: int                    # position in the racer list (the last tie-break)
    acquired: bool = False
    total: float = 0.0            # route metres since the start line (negative: behind it, on a loop grid)
    best: float = 0.0             # high-water mark of ``total``: events fire when it grows
    offset: float = 0.0
    off_route: bool = False
    laps: int = 0                 # completed laps
    next_checkpoint: int = 0      # index into RaceProgress.checkpoints within the current lap
    lap_start_ms: float = 0.0
    last_ms: float = 0.0
    finished: bool = False
    finish_ms: float | None = None
    place: int | None = None
    dnf: bool = False
    lap_times: list[float] = field(default_factory=list)


class RaceProgress:
    """Per-racer progress, ranking, laps, checkpoints and finish over a ``Route``.

    ``laps`` > 1 needs a closed route. ``checkpoints``: route point indices that are checkpoints (as the game's
    scripts use recording indices); ``checkpoint_every_m``: one every that many metres. Either way the lap line
    (the route's end, which is its start on a loop) is always the last checkpoint. ``off_route_m``: farther than
    this from the route (in the search window) the racer is off route and makes no progress. ``back_m`` /
    ``ahead_m``: the search window around the racer's last progress (a racer who leaves the route and rejoins it
    more than ``ahead_m`` further on stays off route until it comes back: shortcuts do not count).
    """

    def __init__(self, route: Route, racers: Sequence, laps: int = 1, checkpoints: Sequence[int] | None = None,
                 checkpoint_every_m: float | None = None, off_route_m: float = 25.0, back_m: float = 30.0,
                 ahead_m: float = 120.0):
        if laps < 1:
            raise ValueError("laps must be at least 1")
        if laps > 1 and not route.closed:
            raise ValueError("more than one lap needs a closed route")
        if len(set(racers)) != len(racers):
            raise ValueError("racer ids must be unique")
        self.route, self.laps = route, int(laps)
        self.off_route_m, self.back_m, self.ahead_m = float(off_route_m), float(back_m), float(ahead_m)
        L = route.length
        cps: set[float] = set()
        for i in checkpoints or ():
            d = route.point_distance(i)
            if 0.0 < d < L:
                cps.add(d)
        if checkpoint_every_m:
            if checkpoint_every_m <= 0:
                raise ValueError("checkpoint_every_m must be positive")
            k = 1
            while k * checkpoint_every_m < L - 1e-9:
                cps.add(k * checkpoint_every_m)
                k += 1
        #: Checkpoint distances along a lap, ascending; the last is the lap line (``route.length``).
        self.checkpoints: list[float] = sorted(cps) + [L]
        self.racers: dict = {r: RacerState(r, i) for i, r in enumerate(racers)}
        self.start_ms: float | None = None
        self._finished = 0

    # -- driving it ---------------------------------------------------------------
    def start(self, now_ms: float, positions: Mapping) -> None:
        """Start the clock and acquire every racer with a position (others are acquired at their first update)."""
        self.start_ms = float(now_ms)
        for st in self.racers.values():
            st.lap_start_ms = st.last_ms = float(now_ms)
            if st.racer in positions:
                self._acquire(st, positions[st.racer])

    def _acquire(self, st: RacerState, pos) -> None:
        pr = self.route.project(pos)
        along = pr.along
        if self.route.closed and along > self.route.length / 2:
            along -= self.route.length  # on the grid behind the line
        st.total = st.best = along
        st.offset = pr.offset
        st.acquired = True

    def update(self, now_ms: float, positions: Mapping) -> list[RaceEvent]:
        """Advance every racer that has a position in ``positions``; return this update's events in time order."""
        if self.start_ms is None:
            raise RuntimeError("call start() first")
        now = float(now_ms)
        events: list[tuple[float, int, int, RaceEvent]] = []
        finishes: list[tuple[float, int, RacerState, int]] = []
        seq = 0
        L = self.route.length
        for st in self.racers.values():
            if st.finished or st.dnf or st.racer not in positions:
                continue
            pos = positions[st.racer]
            if not st.acquired:
                self._acquire(st, pos)
                st.last_ms = now
                continue
            around = st.total % L if self.route.closed else st.total
            pr = self.route.project_window(pos, around, self.back_m, self.ahead_m)
            if pr is None or pr.offset > self.off_route_m:
                off = pr.offset if pr is not None else math.inf
                st.offset = off
                if not st.off_route:
                    st.off_route = True
                    events.append((now, st.order, seq, RaceEvent("off_route", st.racer, now, offset=off)))
                    seq += 1
                st.last_ms = now
                continue
            st.offset = pr.offset
            if st.off_route:
                st.off_route = False
                events.append((now, st.order, seq, RaceEvent("on_route", st.racer, now, offset=pr.offset)))
                seq += 1
            prev, t_prev = st.total, st.last_ms
            if self.route.closed:
                cand = math.floor(prev / L) * L + pr.along
                for alt in (cand - L, cand + L):
                    if abs(alt - prev) < abs(cand - prev):
                        cand = alt
            else:
                cand = pr.along
            st.total, st.last_ms = cand, now
            if cand <= st.best:
                continue
            done_at = None
            while not st.finished:
                thr = st.laps * L + self.checkpoints[st.next_checkpoint]
                if thr > cand:
                    break
                t = now if cand <= prev else t_prev + (thr - prev) / (cand - prev) * (now - t_prev)
                t = min(max(t, t_prev), now)
                cp = st.next_checkpoint
                events.append((t, st.order, seq, RaceEvent("checkpoint", st.racer, t, lap=st.laps + 1,
                                                            checkpoint=cp)))
                seq += 1
                if cp == len(self.checkpoints) - 1:
                    st.laps += 1
                    lap_ms = t - st.lap_start_ms
                    st.lap_times.append(lap_ms)
                    st.lap_start_ms = t
                    st.next_checkpoint = 0
                    events.append((t, st.order, seq, RaceEvent("lap", st.racer, t, lap=st.laps, lap_ms=lap_ms)))
                    seq += 1
                    if st.laps >= self.laps:
                        st.finished = True
                        st.finish_ms = t
                        done_at = seq
                        seq += 1
                else:
                    st.next_checkpoint += 1
            st.best = cand
            if done_at is not None:
                finishes.append((st.finish_ms, st.order, st, done_at))
        for t, order, st, s in sorted(finishes, key=lambda f: (f[0], f[1])):
            self._finished += 1
            st.place = self._finished
            events.append((t, order, s, RaceEvent("finish", st.racer, t, lap=st.laps, place=st.place)))
        events.sort(key=lambda e: (e[0], e[1], e[2]))
        return [e[3] for e in events]

    def dnf(self, racer) -> None:
        """Mark a racer as did-not-finish (it gets no place and no more events)."""
        st = self.racers[racer]
        if not st.finished:
            st.dnf = True

    # -- reading it ---------------------------------------------------------------
    @property
    def complete(self) -> bool:
        return all(st.finished or st.dnf for st in self.racers.values())

    def progress(self, racer) -> float:
        """Route metres since the start line (laps included)."""
        return self.racers[racer].total

    def standings(self) -> list:
        """Racer ids, first place first: finished racers by crossing time, then racers still running by progress
        (farther first), then DNFs. Equal values keep the racer list order."""
        sts = list(self.racers.values())
        fin = sorted((s for s in sts if s.finished), key=lambda s: (s.finish_ms, s.order))
        run = sorted((s for s in sts if not s.finished and not s.dnf),
                     key=lambda s: (-(s.total if s.acquired else -math.inf), s.order))
        out = sorted((s for s in sts if s.dnf and not s.finished), key=lambda s: s.order)
        return [s.racer for s in fin + run + out]

    def position(self, racer) -> int:
        """1-based place in ``standings()``."""
        return self.standings().index(racer) + 1

    def next_checkpoint_point(self, racer) -> Point | None:
        """Route position of the racer's next checkpoint (None once finished or DNF)."""
        st = self.racers[racer]
        if st.finished or st.dnf:
            return None
        return self.route.point_at(self.checkpoints[st.next_checkpoint])
