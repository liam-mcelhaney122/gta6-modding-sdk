"""gta6mod — Python side of the GTA VI modding SDK (scaffold).

Two halves:

* Offline tooling (works today, needs only the user's own dump):
  ``gta6mod.formats`` (RPF9 / RDS5 headers), ``gta6mod.pe``, ``gta6mod.pattern``
  (IDA-style signatures), ``gta6mod.anchors`` (re-db anchors, verified against an
  exe), ``gta6mod.joaat`` (32-bit GET_HASH_KEY hashes), ``gta6mod.model_key`` (64-bit GTA VI
  model keys, G-131).

* Scripting API (same surface as the Luau API):
  ``gta6mod.runtime`` (backends: in-process mock today, C-ABI runtime later),
  ``gta6mod.natives`` (generated typed wrappers), ``gta6mod.script`` (script
  registration + cooperative ``wait``), and ``gta6mod.game``, the script layer
  most mods should use: clean native names, helpers and ``Mod``
  (sdk/docs/script_layer.md).

Nothing here writes, copies or redistributes game data.
"""

from .joaat import joaat
from .model_key import model_key

__all__ = ["joaat", "model_key", "__version__", "GAME_BUILD", "API_VERSION"]
__version__ = "0.1.0"
GAME_BUILD = "1.0.2.1"
API_VERSION = (0, 1)  # must track G6_API_VERSION_MAJOR/MINOR in gta6mod.h
