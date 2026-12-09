"""Runtime facade: one active backend, verification policy, native dispatch.

    from gta6mod import runtime
    rt = runtime.use_mock()            # offline
    # rt = runtime.use_cabi("gta6mod_mock.dll")   # C ABI runtime
    # rt = runtime.use_embedded()      # inside g6_python.dll (the in-game host does this)
"""
from __future__ import annotations

from .backend import Backend, BuildInfo, NativeError, G6_E_UNVERIFIED_NATIVE
from .marshal import pack, unpack

__all__ = ["Runtime", "current", "use", "use_mock", "use_cabi", "use_embedded", "NativeError", "BuildInfo"]


class Runtime:
    def __init__(self, backend: Backend, allow_unverified: bool = False):
        self.backend = backend
        self.allow_unverified = allow_unverified or backend.accepts_unverified
        self.call_count = 0
        # Per-mod opt-in to named ``observed`` natives (sdk/docs/race.md, "Status opt-in", G-085): owner -> hashes.
        # It never changes ``allow_unverified`` and never admits an ``unverified`` (seed) native.
        self.observed_grants: dict[str, frozenset[int]] = {}

    def grant_observed(self, owner: str, hashes) -> frozenset[int]:
        """Let calls reach the listed natives while their status is ``observed``, until ``revoke_observed(owner)``.
        The grant is the owner's (a mod's) explicit decision; the global policy (``allow_unverified``) is
        unchanged. The runtime does not know which mod makes a call, so while the grant is active any caller in
        this runtime reaches those natives. Returns the owner's whole grant."""
        if not owner:
            raise ValueError("grant_observed: an owner name is required")
        add = frozenset(int(h) & 0xFFFFFFFFFFFFFFFF for h in hashes)
        self.observed_grants[owner] = self.observed_grants.get(owner, frozenset()) | add
        return self.observed_grants[owner]

    def revoke_observed(self, owner: str) -> None:
        self.observed_grants.pop(owner, None)

    def _admits(self, native_hash: int, status: str) -> bool:
        if status == "verified" or self.allow_unverified:
            return True
        return status == "observed" and any(native_hash in g for g in self.observed_grants.values())

    def call(self, native_hash: int, sig: str, name: str, status: str, args):
        if not self._admits(native_hash, status):
            raise NativeError(G6_E_UNVERIFIED_NATIVE, name,
                              "native hash not verified for this game build; "
                              "start the runtime with allow_unverified=True to try anyway, or opt the mod in "
                              "to this observed native (Mod.allow_observed)")
        packed = pack(sig, args)
        if packed.string_slots or packed.text_slots:  # script objects (G-120): only backends of API 0.4 take them
            ret = self.backend.invoke(native_hash, packed.slots, packed.string_slots, packed.text_slots)
        else:
            ret = self.backend.invoke(native_hash, packed.slots)
        self.call_count += 1
        return unpack(sig, ret, packed)

    def call_raw(self, native_hash: int, name: str, status: str, args):
        """Generic u64 path for untyped natives: raw slots in, first ret slot out."""
        if not self._admits(native_hash, status):
            raise NativeError(G6_E_UNVERIFIED_NATIVE, name,
                              "native hash not verified for this game build; "
                              "start the runtime with allow_unverified=True to try anyway")
        slots = [int(a) & 0xFFFFFFFFFFFFFFFF for a in args]
        if len(slots) > 32:
            raise NativeError(4, name, "too many arguments")
        ret = self.backend.invoke(native_hash, slots)
        self.call_count += 1
        return int(ret[0]) if ret else 0

    def build_info(self) -> BuildInfo:
        return self.backend.build_info()

    def now_ms(self) -> int:
        return self.backend.now_ms()

    def log(self, level: str, plugin: str, message: str) -> None:
        self.backend.log(level, plugin, message)


_current: Runtime | None = None


def use(backend: Backend, allow_unverified: bool = False) -> Runtime:
    global _current
    _current = Runtime(backend, allow_unverified)
    return _current


def use_mock(**kw) -> Runtime:
    from .mock import MockBackend
    return use(MockBackend(**kw))


def use_cabi(dll_path: str, allow_unverified: bool = False) -> Runtime:
    from .cabi import CAbiBackend
    return use(CAbiBackend(dll_path), allow_unverified)


def use_embedded(allow_unverified: bool = False, g6=None) -> Runtime:
    """Backend over the ``_g6`` module of the in-game Python host (g6_python.dll)."""
    from .embedded import EmbeddedBackend
    return use(EmbeddedBackend(g6), allow_unverified)


def current() -> Runtime:
    if _current is None:
        raise RuntimeError("no gta6mod runtime active: call gta6mod.runtime.use_mock() or use_cabi()")
    return _current
