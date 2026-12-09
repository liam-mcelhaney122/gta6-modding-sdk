"""GTA VI model keys (gap G-131, findings/phase5/42_spawning.md §7).

A model key is the first 64-bit word of MurmurHash3_x64_128 (seed 0) over the model name's bytes after the game's
normalisation (exe 0x144f66de0: ASCII A-Z lower-cased, backslash -> '/'). It is the archive ``name64``; model natives
whose handler compares the full qword take it (signature code ``m``). GTA V's 32-bit ``joaat`` is not a model key in
GTA VI; it stays in ``gta6mod.joaat`` for GET_HASH_KEY-style 32-bit hashes.

    >>> hex(model_key("enduro"))
    '0xc63881012176a9d4'
"""
from __future__ import annotations

MASK64 = (1 << 64) - 1
_C1, _C2 = 0x87C37B91114253D5, 0x4CF5AD432745937F


def _rotl(x: int, r: int) -> int:
    return ((x << r) | (x >> (64 - r))) & MASK64


def _fmix(k: int) -> int:
    k ^= k >> 33
    k = (k * 0xFF51AFD7ED558CCD) & MASK64
    k ^= k >> 33
    k = (k * 0xC4CEB9FE1A85EC53) & MASK64
    return k ^ (k >> 33)


def normalise(data: bytes) -> bytes:
    """The game's stem normalisation: A-Z -> a-z, backslash -> '/', every other byte unchanged."""
    return bytes((c | 0x20) if 0x41 <= c <= 0x5A else (0x2F if c == 0x5C else c) for c in data)


def model_key_raw(data: bytes) -> int:
    """MurmurHash3_x64_128 h1 (seed 0) of ``data`` after normalisation."""
    data = normalise(data)
    n = len(data)
    h1 = h2 = 0
    nb = n // 16
    for i in range(nb):
        k1 = int.from_bytes(data[16 * i:16 * i + 8], "little")
        k2 = int.from_bytes(data[16 * i + 8:16 * i + 16], "little")
        k1 = (_rotl((k1 * _C1) & MASK64, 31) * _C2) & MASK64
        h1 ^= k1
        h1 = (((_rotl(h1, 27) + h2) & MASK64) * 5 + 0x52DCE729) & MASK64
        k2 = (_rotl((k2 * _C2) & MASK64, 33) * _C1) & MASK64
        h2 ^= k2
        h2 = (((_rotl(h2, 31) + h1) & MASK64) * 5 + 0x38495AB5) & MASK64
    tail = data[16 * nb:]
    k1 = int.from_bytes(tail[:8], "little")
    k2 = int.from_bytes(tail[8:], "little")
    if len(tail) > 8:
        h2 ^= (_rotl((k2 * _C2) & MASK64, 33) * _C1) & MASK64
    if tail:
        h1 ^= (_rotl((k1 * _C1) & MASK64, 31) * _C2) & MASK64
    h1 ^= n
    h2 ^= n
    h1 = (h1 + h2) & MASK64
    h2 = (h2 + h1) & MASK64
    h1, h2 = _fmix(h1), _fmix(h2)
    return (h1 + h2) & MASK64


def model_key(name: str) -> int:
    """The 64-bit model key of a model name (UTF-8 bytes, normalised like the game)."""
    if not isinstance(name, str):
        raise TypeError(f"expected a model name (str), got {type(name).__name__}")
    return model_key_raw(name.encode("utf-8"))


def as_model_key(value) -> int:
    """A model key from a name (hashed with ``model_key``) or an int: a key in [0, 2^64), or a negative value in
    [-2^63, 0) taken as its two's complement. Anything else is an error, never silently cut to 32 or 64 bits."""
    if isinstance(value, str):
        return model_key(value)
    if isinstance(value, bool) or not isinstance(value, int):
        raise TypeError(f"expected a model name (str) or a 64-bit key (int), got {type(value).__name__}")
    if not -(1 << 63) <= value <= MASK64:
        raise ValueError(f"model key out of the 64-bit range: {value:#x}")
    return value & MASK64
