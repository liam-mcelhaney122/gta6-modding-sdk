"""The game's own UI apps (API 0.10; reference: sdk/docs/ui_apps.md).

GTA VI keeps its fwui apps (phone, shop menu, map, pause menu, ...) in one registry keyed by joaat(app id). The phone
is ONE app, ``cellphone``; its screens are flow states of that app. This module reads that registry and can launch
or close an app through the game's own functions::

    from gta6mod import ui
    if ui.app_is_active(ui.APP_CELLPHONE):           # the phone is open
        s = ui.app_state(ui.APP_CELLPHONE)           # the flow state on top of the phone's stack
        if s == ui.PHONE_STATE_CAMERA: ...

    ui.app_launch(ui.APP_CELLPHONE, joaat("to_app_contacts"))   # mode=full + [ui_apps] calls=1 in game

``gta6mod.phone`` turns the reads into "opened / closed / screen" events.

* Reads: any thread, no natives; the runtime re-implements the game's IsActive / IsRunning / GetState as guarded
  memory reads. ``info(app)`` gives every field and ``why`` (``Why``).
* Calls: only from a script tick (in game: the script thread), and in game only with ``[runtime] mode=full`` and
  ``[ui_apps] calls=1`` (``UiAppsError`` with status 8 otherwise; ``caps()`` says what is allowed now). ``close``
  sends the game's close message with flag 0 only: the flag's meaning is unknown, flag 1 is refused.
* State hashes: only ``PHONE_STATE_CAMERA`` is compared by the game's code. ``state_name(h)`` names other values
  from a list of the phone flow's state and link names; those are candidates, not confirmed screen ids.

Backends: ``PyUiApps`` (pure Python, ``MockBackend``: a fake registry the tests set with ``set_app``), ``CUiApps``
(the C table of ``gta6mod_mock.dll`` or the in-game runtime; ``_g6.ui_apps_api()`` in game). Nothing here draws over
the phone: mod phone apps are meant to live inside the game's phone app (sdk/docs/ui_apps.md, "Native phone pages").
"""
from __future__ import annotations

import ctypes
import enum
from dataclasses import dataclass

from .joaat import joaat

UI_APPS_ABI_MAJOR = 1

APP_CELLPHONE = 0xC44A10D7      # joaat("cellphone"): compared by the game's code (5 sites)
APP_SHOP_MENU = 0x4CE02008      # joaat("shop_menu"): compared by the game's code (2 sites)
PHONE_STATE_CAMERA = 0x4AA67983  # joaat("phone_app_camera"): the one phone state the game's code compares

CAP_READ, CAP_LAUNCH, CAP_CLOSE = 0x1, 0x2, 0x4

# g6_status values used here
OK, E_INVALID_ARG, E_NOT_ON_SCRIPT_THREAD, E_NOT_IMPLEMENTED, E_NOT_FOUND = 0, 1, 5, 8, 10
STATUS_TEXT = {0: "ok", 1: "invalid argument", 5: "not on script thread", 6: "unsupported game build",
               7: "online session (refused)", 8: "not available (gated: see sdk/docs/ui_apps.md)",
               10: "app not registered", 100: "internal error (the game's function faulted)"}

# Names for state_name(): the phone flow's state ids and link keys (findings/phone/01 §2, findings/phone/02 §3/§5).
# Hashing a name is exact; whether the game ever puts that hash on the phone app's state stack is NOT confirmed,
# except for phone_app_camera (compared by the game's code) and home_screen (0xEDD9ECCD: the state after a launch at
# the default entry, live run lc3 2026-12-09, findings/live/2026-12-09_larp_live_checks.md).
_STATE_NAME_LIST = (
    "phone_app_camera", "home_screen", "phone_launcher", "app_homescreen_view", "phone_host", "disable_back_on_exit",
    "contacts_main", "contacts_all", "contacts_dial", "contact_details",
    "text_messenger_chat_list", "text_messenger_chat", "text_messenger_media_modal",
    "app_calls", "load_into_phone_host", "exit_app", "code_generated_resource_loader",
    "to_app_contacts", "to_app_text_messenger", "to_app_news", "to_app_social_media", "to_app_payment",
    "to_app_fitness", "to_app_gallery", "to_app_payment_video", "to_app_property_management", "to_app_taxi",
    "to_app_settings", "to_app_dating", "to_app_calls", "to_app_camera", "to_app_weather", "to_app_crypto",
    "to_app_vehicle_management", "to_app_texture_display_only", "default",
)
STATE_NAMES: dict[int, str] = {joaat(n): n for n in _STATE_NAME_LIST}
APP_NAMES: dict[int, str] = {APP_CELLPHONE: "cellphone", APP_SHOP_MENU: "shop_menu"}


def state_name(h: int) -> str | None:
    """A name for a state hash from the candidate list (None when unknown). ``cellphone`` for the phone's own id
    (the state an app reports while its stack is empty)."""
    return STATE_NAMES.get(h) or APP_NAMES.get(h)


def hash_of(v: int | str) -> int:
    """An app id or state given as a number or as its name (``"cellphone"`` -> joaat)."""
    return joaat(v) if isinstance(v, str) else int(v) & 0xFFFFFFFF


class Why(enum.IntEnum):
    OK = 0
    UNBOUND = 1          # the runtime does not support this build, or a pinned function differs
    NO_REGISTRY = 2      # the UI manager does not exist yet
    NOT_REGISTERED = 3   # no app with that id
    BAD_REGISTRY = 4
    UNKNOWN_LAYOUT = 5   # not the inline-controller kind of app the SDK reads
    BAD_APP = 6


def _why(v: int):
    try:
        return Why(v)
    except ValueError:
        return int(v)


@dataclass(frozen=True)
class AppInfo:
    app: int
    bound: bool
    registered: bool
    active: bool        # the game's IsActive: for APP_CELLPHONE, the phone is open
    running: bool       # the game's IsRunning: active and not blocked
    state: int          # top of the app's flow-state stack; the app id when the stack is empty; 0 = unknown
    stack_depth: int
    flags: int
    blocker: int
    phase: int
    why: "Why | int"


class UiAppsError(RuntimeError):
    def __init__(self, status: int, what: str):
        super().__init__(f"{what}: {STATUS_TEXT.get(status, 'status')} (status {status})")
        self.status = status


# ---------------------------------------------------------------- C ABI (gta6mod.h g6_ui_app_info / g6_ui_apps_api)
class G6UiAppInfo(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("app", ctypes.c_uint32), ("bound", ctypes.c_uint8),
                ("registered", ctypes.c_uint8), ("active", ctypes.c_uint8), ("running", ctypes.c_uint8),
                ("state", ctypes.c_uint32), ("stack_depth", ctypes.c_uint32), ("flags", ctypes.c_uint32),
                ("blocker", ctypes.c_uint16), ("phase", ctypes.c_uint8), ("_pad", ctypes.c_uint8),
                ("why", ctypes.c_int32)]


_st = ctypes.c_int


class G6UiAppsApi(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("abi_major", ctypes.c_uint16), ("abi_minor", ctypes.c_uint16),
                ("caps", ctypes.CFUNCTYPE(ctypes.c_uint32)),
                ("is_active", ctypes.CFUNCTYPE(ctypes.c_int32, ctypes.c_uint32)),
                ("is_running", ctypes.CFUNCTYPE(ctypes.c_int32, ctypes.c_uint32)),
                ("state", ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.c_uint32)),
                ("read", ctypes.CFUNCTYPE(_st, ctypes.c_uint32, ctypes.POINTER(G6UiAppInfo))),
                ("list", ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint32)),
                ("launch", ctypes.CFUNCTYPE(_st, ctypes.c_uint32, ctypes.c_uint32, ctypes.POINTER(ctypes.c_int32))),
                ("close", ctypes.CFUNCTYPE(_st, ctypes.c_uint32, ctypes.c_int32))]


def _info_from(i: G6UiAppInfo) -> AppInfo:
    return AppInfo(int(i.app), bool(i.bound), bool(i.registered), bool(i.active), bool(i.running), int(i.state),
                   int(i.stack_depth), int(i.flags), int(i.blocker), int(i.phase), _why(i.why))


class CUiApps:
    """The C table (host table of the C mock or of the in-game runtime, or the address _g6 hands out)."""

    def __init__(self, table: G6UiAppsApi, keep=None) -> None:
        self.t, self._keep = table, keep

    @staticmethod
    def check(t) -> "G6UiAppsApi | None":
        return t if t is not None and t.abi_major == UI_APPS_ABI_MAJOR and t.size >= ctypes.sizeof(G6UiAppsApi) else None

    @classmethod
    def from_address(cls, addr: int) -> "CUiApps | None":
        t = cls.check(G6UiAppsApi.from_address(addr)) if addr else None
        return cls(t) if t is not None else None

    def caps(self) -> int:
        return int(self.t.caps())

    def read(self, app: int) -> AppInfo:
        i = G6UiAppInfo()
        i.size = ctypes.sizeof(i)
        st = self.t.read(app & 0xFFFFFFFF, ctypes.byref(i))
        if st != OK:
            raise UiAppsError(st, "ui_apps.read")
        return _info_from(i)

    def list(self) -> list[int]:
        n = int(self.t.list(None, 0))
        if n == 0:
            return []
        buf = (ctypes.c_uint32 * n)()
        total = int(self.t.list(buf, n))
        return [int(buf[k]) for k in range(min(total, n))]

    def launch(self, app: int, entry: int) -> tuple[int, int]:
        r = ctypes.c_int32(0)
        st = self.t.launch(app & 0xFFFFFFFF, entry & 0xFFFFFFFF, ctypes.byref(r))
        return int(st), int(r.value)

    def close(self, app: int, flag: int) -> int:
        return int(self.t.close(app & 0xFFFFFFFF, int(flag)))


class PyUiApps:
    """The pure-Python mock: a fake registry with the C mock's rules (runtime/src/mock_backend.c "UI apps").

    It starts with APP_CELLPHONE and APP_SHOP_MENU registered and inactive. Test controls: ``set_app(app, active,
    running=None, state=0)`` (running defaults to active; state 0 = the app id, an empty stack), ``remove_app``,
    ``set_calls(on)``, ``reset()``. ``launch``/``close`` log ``ui_apps: launch 0x... entry 0x...`` /
    ``ui_apps: close 0x...`` at INFO from ``mock-ui-apps`` and are refused inside a UI frame (as natives are)."""

    def __init__(self, log=None, in_frame=None) -> None:
        self._log = log or (lambda level, src, msg: None)
        self._in_frame = in_frame or (lambda: False)
        self.reset()

    def reset(self) -> None:
        self.apps: dict[int, dict] = {}
        self.calls = True
        for a in (APP_CELLPHONE, APP_SHOP_MENU):
            self.apps[a] = {"active": False, "running": False, "state": 0}

    # test controls
    def set_app(self, app: int | str, active: bool, running: bool | None = None, state: int | str = 0) -> None:
        app = hash_of(app)
        if app == 0:
            raise ValueError("app id 0")
        state = hash_of(state)
        run = active if running is None else running
        self.apps[app] = {"active": bool(active), "running": bool(active and run), "state": 0 if state == app else state}

    def remove_app(self, app: int | str) -> bool:
        return self.apps.pop(hash_of(app), None) is not None

    def set_calls(self, on: bool) -> None:
        self.calls = bool(on)

    # the table
    def caps(self) -> int:
        return CAP_READ | ((CAP_LAUNCH | CAP_CLOSE) if self.calls else 0)

    def read(self, app: int) -> AppInfo:
        app &= 0xFFFFFFFF
        a = self.apps.get(app)
        if a is None:
            return AppInfo(app, True, False, False, False, 0, 0, 0, 0, 0, Why.NOT_REGISTERED)
        active, running = a["active"], a["active"] and a["running"]
        return AppInfo(app, True, True, active, running, a["state"] or app, 1 if a["state"] else 0, 0,
                       1 if active and not running else 0, 2 if active else 0, Why.OK)

    def list(self) -> list[int]:
        return sorted(self.apps)

    def _gate(self) -> int:
        if self._in_frame():
            return E_NOT_ON_SCRIPT_THREAD
        return OK if self.calls else E_NOT_IMPLEMENTED

    def launch(self, app: int, entry: int) -> tuple[int, int]:
        st = self._gate()
        if st != OK:
            return st, 0
        a = self.apps.get(app & 0xFFFFFFFF)
        if a is None:
            return E_NOT_FOUND, 0
        a.update(active=True, running=True, state=entry & 0xFFFFFFFF)
        self._log("INFO", "mock-ui-apps", f"ui_apps: launch 0x{app & 0xFFFFFFFF:08X} entry 0x{entry & 0xFFFFFFFF:08X}")
        return OK, 0

    def close(self, app: int, flag: int) -> int:
        st = self._gate()
        if st != OK:
            return st
        if flag:
            return E_NOT_IMPLEMENTED
        a = self.apps.get(app & 0xFFFFFFFF)
        if a is None:
            return E_NOT_FOUND
        a.update(active=False, running=False, state=0)
        self._log("INFO", "mock-ui-apps", f"ui_apps: close 0x{app & 0xFFFFFFFF:08X}")
        return OK


# ---------------------------------------------------------------- module-level API
def _layer(required: bool = True):
    from . import runtime as _rt
    u = getattr(_rt.current().backend, "ui_apps", None)
    if u is None and required:
        raise UiAppsError(E_NOT_IMPLEMENTED, "ui_apps: this runtime has no UI-app layer (older than API 0.10)")
    return u


def available() -> bool:
    """True when the runtime has the UI-app table (API 0.10)."""
    return _layer(False) is not None


def caps() -> int:
    """``CAP_READ | CAP_LAUNCH | CAP_CLOSE`` bits: what is allowed now (0 without the table)."""
    u = _layer(False)
    return u.caps() if u is not None else 0


def info(app: int | str) -> AppInfo:
    return _layer().read(hash_of(app))


def is_active(app: int | str) -> bool:
    return info(app).active


def is_running(app: int | str) -> bool:
    return info(app).running


def state(app: int | str) -> int:
    return info(app).state


def apps() -> list[int]:
    """Registered app ids, ascending ([] before the UI manager exists)."""
    return _layer().list()


def launch(app: int | str, entry: int | str = 0) -> int:
    """Launch ``app`` at flow entry point ``entry`` (0 = its default; a name is hashed). Returns the game's answer
    (0 launched, 3 not found, 1 queued from a thread that does not own the registry). Raises ``UiAppsError`` when
    the runtime refused (status 8: gated, 10: not registered, 5: not on the script thread)."""
    st, r = _layer().launch(hash_of(app), hash_of(entry))
    if st != OK:
        raise UiAppsError(st, "ui_apps.launch")
    return r


def close(app: int | str, flag: int = 0) -> None:
    """Close ``app`` (the game's close message, flag 0). Raises ``UiAppsError`` when refused."""
    st = _layer().close(hash_of(app), int(flag))
    if st != OK:
        raise UiAppsError(st, "ui_apps.close")
