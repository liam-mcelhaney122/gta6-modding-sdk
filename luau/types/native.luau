--!strict
-- Type stub of the host module @gta6/native (sdk/luau/host/g6_luau.cpp, l_require). The host never
-- loads this file; sdk/luau/analyze.cmake gives it to luau-analyze in place of the C functions.
-- Keep it in step with l_native_resolve, l_native_call, l_native_allow_observed, l_native_revoke_observed and
-- l_native_joaat, l_native_model_key.

-- Opaque at runtime (tagged userdata holding hash, signature and the resolved handler).
export type NativeRef = { _g6NativeRef: never }

local native = {}

-- hashHex: 16 hex digits; sig: "<args>><ret>" codes ("" = raw u64 wrapper); status "verified" or not.
function native.resolve(hashHex: string, sig: string, name: string?, status: string?): NativeRef
	error("type stub")
end

-- Arguments and results follow the signature the ref was resolved with (see natives.luau).
function native.call(ref: NativeRef, ...: any): ...any
	error("type stub")
end

-- Opt `owner` (a mod name) in to the natives listed by hash (16 hex digits; array or map values) while their
-- status is "observed" (sdk/docs/race.md, "Status opt-in"). Returns the owner's grant size.
function native.allowObserved(owner: string, hashes: { [any]: string }): number
	error("type stub")
end

function native.revokeObserved(owner: string)
	error("type stub")
end

function native.joaat(s: string): number
	error("type stub")
end

-- The 64-bit GTA VI model key (G-131) of a name, or a key given as "0x" and 16 hex digits or an integer <= 2^53,
-- as "0x" and 16 lower-case hex digits.
function native.modelKey(nameOrKey: string | number): string
	error("type stub")
end

return native
