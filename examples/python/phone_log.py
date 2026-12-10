"""Phone log: what the game's phone does, from the SDK alone (no offsets, no hooks of its own, nothing drawn).

At start it logs whether the UI-app layer is there and what it may do; then it logs every phone event: opened (with
the screen it opened on), screen changes while open, closed (with the last screen). Screens are state hashes of the
phone app; known candidate names are printed instead of the hash (``ui_apps.state_name``), the camera is the one the
game's own code checks.

Offline run (the mock registry, sdk/docs/ui_apps.md "Offline"): open at 496, contacts at 1008, the camera at 1504,
closed at 2000:

    python -m gta6mod run sdk/examples/python/phone_log.py --ms 2500 --phone open@496 --phone contacts_main@1008 --phone phone_app_camera@1504 --phone close@2000

In the game (mode readonly or above): open and close the phone and read gta6mod_runtime.log. The read is the
game's own IsActive / GetState; which hash each phone screen reports is open (live check U-4 in the docs).
Twin of sdk/luau/examples/phone_log (same log lines).
"""
from gta6mod import phone, ui
from gta6mod.game import Mod

m = Mod("phonelog")


def label(h: int) -> str:
    return ui.app_state_name(h) or f"0x{h:08X}"


if not ui.apps_available():
    m.log("ui apps: not available (runtime older than API 0.10)")
else:
    i = ui.app_info(ui.APP_CELLPHONE)
    caps = ui.app_caps()
    m.log(f"ui apps: read {'yes' if caps & 1 else 'no'}, launch {'yes' if caps & 2 else 'no'}, "
          f"close {'yes' if caps & 4 else 'no'}; phone {'registered' if i.registered else 'not registered'} "
          f"(why {getattr(i.why, 'name', i.why).lower()})")


@phone.on_change
def changed(ev: phone.Event) -> None:
    if ev.kind == "opened":
        m.log(f"phone opened on {label(ev.screen)}")
    elif ev.kind == "screen":
        m.log(f"phone screen {label(ev.previous)} -> {label(ev.screen)}")
    else:
        m.log(f"phone closed (last screen {label(ev.screen)})")
