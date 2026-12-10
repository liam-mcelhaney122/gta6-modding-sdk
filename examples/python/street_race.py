"""Street race: press E to start a two-lap race on a waypoint recording against three AI drivers.

Shows the race building blocks (sdk/docs/race.md): ``route.Recording`` (stream and read a recording),
``gta6mod.race`` (progress, checkpoints, laps, finish and standings: pure, no game calls), ``ai`` (racer setup,
follow-recording task, playback speed, clearing tasks), ``blip`` (one checkpoint blip per race, moved along and
removed at the end), ``ui.objective``
(countdown), and ``Mod.allow_observed`` (the mod opts in to exactly the ``observed`` natives it calls, so it runs on a
runtime without ``allow_unverified``).

**Mock-only values** (nothing here has run in game, gap G-132): the recording ``g6_mock_race_loop``, the driver and
car registry ids ``0xA101..0xA103`` / ``0xA111..0xA113`` and the blip style ``g6_mock_blip_style`` exist only in the
mock world. In game a mod has no ped-spawn path yet (findings/races/00 §8 item 5), no known recording that is a
race loop, and no known blip style; set ``ROUTE``, ``RACERS`` and ``BLIP_STYLE`` to real values first. Each race makes
its checkpoint blip and removes it (REMOVE_BLIP, in/out ``J``) when the race ends or the mod stops.

Offline run (mock world): E at 496; the countdown ends at 3600; the three AI cars (20, 22 and 25 m/s on a 300 m
loop) finish two laps; the player stands still and is marked DNF 3 s after the last AI driver finishes.

    python -m gta6mod run sdk/examples/python/street_race.py --ms 40000 --press INPUT_CONTEXT@496

Twin of sdk/luau/examples/street_race. Behaviour and log lines: sdk/docs/race.md.
"""
import math

from gta6mod import ui
from gta6mod.game import Control, Mod, ai, blip, hash_of, now, player, registry, route, wait
from gta6mod.race import RaceProgress, Route

# Config. GTA VI input action (sdk/docs/api/controls.md); Default pad buttons: sdk/docs/api/control_bindings.md (no keyboard defaults in this build).
KEY_START = Control.CONTEXT                      # D-pad right (PAD_LRIGHT) in all three layouts
ROUTE = hash_of("g6_mock_race_loop")             # mock-only recording (a closed 300 m loop)
RACERS = ((0xA101, 0xA111, 20.0), (0xA102, 0xA112, 22.0), (0xA103, 0xA113, 25.0))  # mock-only ids, m/s
BLIP_STYLE = hash_of("g6_mock_blip_style")       # mock-only: the game's blip styles were not read
LAPS = 2
CHECKPOINT_EVERY_M = 100.0
GRID_GAP_M = 8.0                                 # cars line up behind the start line, this far apart
COUNTDOWN = (3, 2, 1)
DNF_AFTER_MS = 3000                              # after the last AI driver finishes

# Every observed native this mod calls (its explicit opt-in; the global allow_unverified policy is unchanged).
NATIVES_USED = (
    route.NATIVES, ai.NATIVES, blip.NATIVES,
    "ENTITY.FREEZE_ENTITY_POSITION", "ENTITY.GET_ENTITY_COORDS_F44D", "ENTITY.SET_ENTITY_COORDS",
    "PAD.IS_CONTROL_JUST_PRESSED", "PED.SET_PED_INTO_VEHICLE", "PLAYER.PLAYER_PED_ID_0EE0",
    "UNKNOWN._GET_REGISTERED_PED", "UNKNOWN._GET_REGISTERED_VEHICLE",
    "UILOG._UILOG_SET_CACHED_OBJECTIVE", "UILOG._UILOG_PRINT_CACHED_OBJECTIVE", "UILOG._UILOG_CLEAR_CACHED_OBJECTIVE",
)

m = Mod("street_race")
m.allow_observed(*NATIVES_USED)
state = {"running": False, "blip": None, "cars": []}


def ms(t: float) -> int:
    return int(math.floor(t + 0.5))


def positions(cars) -> dict:
    out = {"you": player.ped().position}
    for name, _ped, veh, _speed in cars:
        out[name] = veh.position
    return out


def stop_cars(cars) -> None:
    for _name, _ped, veh, _speed in cars:
        ai.clear_vehicle_tasks(veh)
        veh.freeze(False)


def remove_blip() -> None:
    b, state["blip"] = state["blip"], None
    if b:
        b.remove()


@m.on_key(KEY_START)
def start_race():
    if state["running"]:
        m.log("a race is already running")
        return
    state["running"] = True
    rec = route.Recording(ROUTE)
    try:
        if not (yield from rec.load(3000)):
            m.warn(f"route 0x{rec.hash:08x} did not load")
            return
        track = Route(rec.points(), closed=True)
        m.log(f"route {rec.point_count()} points, {track.length:.0f} m")

        cars = []
        for k, (ped_id, veh_id, speed) in enumerate(RACERS):
            ped, veh = registry.ped(ped_id), registry.vehicle(veh_id)
            if ped is None or veh is None:
                m.warn(f"racer 0x{ped_id:x} / 0x{veh_id:x} not found")
                continue
            veh.position = track.point_at(track.length - GRID_GAP_M * (k + 1))
            ped.put_into(veh)
            veh.freeze(True)
            ai.racer_setup(ped)
            cars.append((f"ai{k + 1}", ped, veh, speed))
        state["cars"] = cars

        race = RaceProgress(track, ["you"] + [c[0] for c in cars], laps=LAPS, checkpoint_every_m=CHECKPOINT_EVERY_M)
        first = track.point_at(race.checkpoints[0])
        state["blip"] = blip.Blip.for_coords(BLIP_STYLE, first)  # None when the game made none

        for s in COUNTDOWN:
            ui.objective(str(s), 900)
            m.log(f"countdown {s}")
            yield wait(1000)
        ui.objective("GO", 1000)
        for name, ped, veh, speed in cars:
            veh.freeze(False)
            ai.follow_recording(ped, veh, ROUTE, start_index=0)
            ai.override_playback_speed(veh, speed)
        race.start(now(), positions(cars))
        m.log("go")

        by_name = {c[0]: c for c in cars}
        last_ai_finish = None
        while not race.complete:
            yield wait(0)
            for ev in race.update(now(), positions(cars)):
                t = ms(ev.time_ms - race.start_ms)
                if ev.kind == "checkpoint":
                    m.log(f"{ev.racer} checkpoint {ev.checkpoint + 1} lap {ev.lap} at {t} ms")
                elif ev.kind == "lap":
                    m.log(f"{ev.racer} lap {ev.lap} in {ms(ev.lap_ms)} ms")
                    car = by_name.get(ev.racer)
                    if car is not None and ev.lap < LAPS:  # the recording ends at the line: drive it again
                        ai.follow_recording(car[1], car[2], ROUTE, start_index=0)
                        ai.override_playback_speed(car[2], car[3])
                elif ev.kind == "finish":
                    m.log(f"{ev.racer} finished {ev.place} at {t} ms")
                    car = by_name.get(ev.racer)
                    if car is not None:
                        ai.clear_vehicle_tasks(car[2])
                        last_ai_finish = now()
                else:
                    m.log(f"{ev.racer} {ev.kind.replace('_', ' ')} ({ev.offset:.1f} m)")
            nxt = race.next_checkpoint_point("you")
            if state["blip"] and nxt is not None:
                state["blip"].position = nxt
            ai_done = all(race.racers[c[0]].finished or race.racers[c[0]].dnf for c in cars)
            if ai_done and last_ai_finish is not None and now() - last_ai_finish >= DNF_AFTER_MS:
                for name, st in race.racers.items():
                    if not st.finished and not st.dnf:
                        race.dnf(name)
                        m.log(f"{name} did not finish")
        m.log("standings: " + ", ".join(race.standings()))
        ui.objective(f"Position {race.position('you')} / {len(race.racers)}", 3000)
    finally:
        stop_cars(state["cars"])
        state["cars"] = []
        remove_blip()
        rec.remove()
        state["running"] = False


@m.on_stop
def cleanup():
    stop_cars(state["cars"])
    remove_blip()
