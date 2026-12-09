"""Drivetrain probe: what a manual-transmission mod does with the SDK alone (no offsets, no hooks of its own).

While the player drives (driver seat, not an aircraft, in play) it reads the drivetrain every tick and logs it every
500 ms; 1 s after the player started driving it holds gear 2 for 3 s (with a short rumble), then opens the clutch,
revs the engine for 500 ms, and closes the clutch over 300 ms. On foot, as a passenger, in an aircraft or paused it
does nothing and holds nothing. Its targets are held by ``m.drivetrain()`` (refreshed every tick by the script layer)
and released when it leaves the car or stops.

Offline run (the mock car, sdk/docs/vehicle.md "Mock car"): on foot, a passenger at 496, the driver at 1008 with the
drive input at 0.5, out of the car at 6496:

    python -m gta6mod run sdk/examples/python/drivetrain_probe.py --ms 7000 --vehicle passenger@496 --vehicle driver@1008 --pedal 0.5@1008 --vehicle exit@6496

In the game the drivetrain is off until its first live check ([drivetrain] enable=0): the probe then logs
"drivetrain unavailable: ..." and waits. Twin of sdk/luau/examples/drivetrain_probe (same log lines).
"""
from gta6mod import vehicle
from gta6mod.game import Mod, Seat, now, player, vibrate

m = Mod("dtprobe")
dt = m.drivetrain()
st = {"phase": "wait", "waiting": "", "t0": 0, "at": 0, "next_log": 0, "unavailable": False}


def rpm(r) -> str:
    return f"{r.engine_rpm:.0f} rpm"


def report(r, t: int) -> None:
    m.log(f"+{t - st['t0']} ms: gear {r.gear_text()} -> {r.gear_text(r.target_gear)}, {rpm(r)}, clutch "
          f"{r.clutch_engagement:.2f} (mode {r.clutch_mode}), throttle {r.throttle:.2f}, shift timer {r.shift_timer_s:.2f}")


@m.loop
def probe():
    s = player.vehicle_state()
    t = now()
    if s.seat != Seat.DRIVER:
        what = "not in play" if not s.in_play else ("on foot" if s.seat == Seat.NONE else s.seat.name.lower().replace("_", " "))
        if what != st["waiting"]:
            st["waiting"] = what
            m.log(f"waiting: {what}")
        if dt.active:
            dt.release()
            m.log("targets released")
        if st["phase"] != "done":
            st["phase"] = "wait"
        return
    st["waiting"] = ""
    r = dt.read()
    if r is None:
        if not st["unavailable"]:
            st["unavailable"] = True
            m.log(f"drivetrain unavailable: {dt.status().reason or 'no reading'}")
        return
    phase = st["phase"]
    if phase == "wait":
        st.update(phase="drive", t0=t, at=t + 1000, next_log=t + 500)
        m.log(f"driving: gear {r.gear_text()}, {rpm(r)} (idle {r.idle_rpm:.0f}, limit {r.rev_limit_rpm:.0f}), "
              f"{r.forward_gears} forward gears")
        return
    if t >= st["next_log"] and phase != "done":
        st["next_log"] += 500
        report(r, t)
    if phase == "drive" and t >= st["at"]:
        dt.set_gear(2)
        vibrate(120, 0.5)
        m.log("holding gear 2 for 3000 ms")
        st.update(phase="hold", at=t + 3000)
    elif phase == "hold" and t >= st["at"]:
        dt.release("gear")
        m.log(f"gear 2 released: in gear {r.gear_text()}, {dt.status().upshift_blocked} instant-upshift calls blocked")
        dt.set_clutch(0.0)
        m.log("clutch open")
        st.update(phase="open", at=t + 200)
    elif phase == "open" and t >= st["at"]:
        dt.set_throttle(1.0)
        m.log(f"revving from {rpm(r)}")
        st.update(phase="rev", at=t + 500)
    elif phase == "rev" and t >= st["at"]:
        dt.release("throttle")
        m.log(f"revved to {rpm(r)}")
        st.update(phase="close", at=t)
    elif phase == "close":
        e = min(1.0, (t - st["at"]) / 300)
        dt.set_clutch(e)
        if e >= 1.0:
            dt.release("clutch")
            m.log(f"clutch closed: gear {r.gear_text()}, {rpm(r)}")
            m.log("probe done")
            st["phase"] = "done"
