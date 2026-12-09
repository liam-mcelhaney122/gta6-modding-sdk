"""gta6mod.game: the script layer (clean names + helpers). Design: sdk/docs/script_layer.md.

    from gta6mod.game import Mod, player, world, clock, controls, models, Vehicle, Control, wait

Layers:
  ``names``     GENERATED clean aliases of the raw natives (``names.entity.get_coords``)
  helpers       ``player``, ``world``, ``clock``, ``controls``, ``models``, ``Entity`` / ``Ped`` / ``Vehicle``,
                ``registry`` (script entity registry), ``draw`` (2D rectangles and sprites), ``decor``, ``hash_of``
                ``route`` (waypoint recordings), ``ai`` (drive tasks), ``blip`` (map blips): sdk/docs/race.md
  ``Mod``       loops, timers, hotkeys (press, release, hold, chords), blocked actions and toggles

Helpers call natives through ``names`` only, so status checks and marshalling are the raw wrappers' own.
"""
from ..controls import Control, ControlGroup
from ..joaat import joaat
from ..types import Vector3
from . import ai, blip, names, route
from .core import hash_of, log, now, wait
from .draw import draw
from .entities import SEAT_DRIVER, Entity, Ped, Vehicle, decor, models
from ..input import Key, Pad, PadBit, chord, threshold
from .mod import Action, Mod, Toggle
from .registry import registry
from .world import clock, controls, player, vibrate, world
from ..vehicle import Seat

__all__ = [
    "names", "route", "ai", "blip", "joaat", "hash_of", "Vector3", "log", "now", "wait",
    "Entity", "Ped", "Vehicle", "SEAT_DRIVER", "models", "decor", "registry", "draw",
    "Mod", "Toggle", "Control", "ControlGroup", "clock", "controls", "player", "world",
    "Action", "Pad", "Key", "PadBit", "chord", "threshold",
    "vibrate", "Seat",
]
