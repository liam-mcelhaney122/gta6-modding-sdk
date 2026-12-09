"""Timing, logging and name hashing shared by the helper modules."""
from __future__ import annotations

from .. import runtime as _rt
from .. import script as _script
from ..joaat import joaat

wait = _script.wait


def now() -> int:
    """Game clock in milliseconds (drives waits)."""
    return _rt.current().now_ms()


def log(message: str, level: str = "INFO", source: str = "mod") -> None:
    _rt.current().log(level.upper(), source, str(message))


def hash_of(value) -> int:
    """A 32-bit ``Hash`` argument from a name or a number.

    A ``str`` is hashed like GET_HASH_KEY (``joaat``: ASCII lower-cased first); an ``int`` is taken as the hash
    itself (its low 32 bits). Helpers use this for the parameters re-db types ``Hash`` from handler or script
    evidence (findings/phase5/34, 36, 38): the game compares or stores a 32-bit key there. Whether a given key
    is the lower-cased joaat of a readable name is a property of that key, not of this function; pass the int
    when the key is case-sensitive or not a name.
    """
    if isinstance(value, str):
        return joaat(value)
    if isinstance(value, bool) or not isinstance(value, int):
        raise TypeError(f"expected a name (str) or a hash (int), got {type(value).__name__}")
    return value & 0xFFFFFFFF
