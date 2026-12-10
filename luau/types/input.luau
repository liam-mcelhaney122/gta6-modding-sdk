--!strict
-- Type stub of the host module @gta6/input (sdk/luau/host/g6_luau.cpp, kInputLib). The host never loads this
-- file; sdk/luau/analyze.cmake gives it to luau-analyze in place of the C functions. Contract: sdk/docs/input.md.

export type Pad = {
	connected: boolean,
	buttons: number,
	sequence: number,
	lt: number,
	rt: number,
	lx: number,
	ly: number,
	rx: number,
	ry: number,
}

export type Frame = { gate: number, pads: number, sources: number, frame: number, timeMs: number }

export type Inject = { buttons: number?, lt: number?, rt: number?, lx: number?, ly: number?, rx: number?, ry: number? }

local input = {}

-- False on a runtime older than API 0.5 (every other function then errors).
function input.available(): boolean
	error("type stub")
end

-- G6_INPUT_CAP_* bits: 1 page claims, 2 claim_actions disables, 4 injection.
function input.caps(): number
	error("type stub")
end

-- kind: "digital" | "analog". Errors on a bad name, kind or bindings text. Returns the action id.
function input.register(name: string, kind: string, bindings: string, label: string?): number
	error("type stub")
end

function input.find(name: string): number?
	error("type stub")
end

function input.unregister(id: number): boolean
	error("type stub")
end

-- pressed, justPressed, justReleased, value, heldMs, claimed
function input.state(id: number): (boolean, boolean, boolean, number, number, boolean)
	error("type stub")
end

function input.bindings(id: number): string?
	error("type stub")
end

-- nil = back to the defaults.
function input.rebind(id: number, text: string?): boolean
	error("type stub")
end

function input.save(): boolean
	error("type stub")
end

function input.load(): boolean
	error("type stub")
end

function input.claim(id: number, active: boolean): boolean
	error("type stub")
end

-- slot 0..3, or nil for every pad merged.
function input.pad(slot: number?): Pad
	error("type stub")
end

function input.key(vk: number): boolean
	error("type stub")
end

function input.frame(): Frame
	error("type stub")
end

-- nil state ends the injection of `source`. False when the host cannot inject.
function input.inject(source: string, state: Inject?): boolean
	error("type stub")
end

-- Input ABI 1.1 (sdk/docs/input.md, "Modal"): false on an older runtime (setModal then errors, modalHeld returns 0).
function input.hasModal(): boolean
	error("type stub")
end

-- owner: an action namespace ("modmenu" owns "modmenu.*"). While any owner holds the modal, every other owner's
-- actions read released and their claims and injections are suspended.
function input.setModal(owner: string, active: boolean): boolean
	error("type stub")
end

-- nil: how many owners hold the modal; otherwise 1 when that owner holds it, else 0.
function input.modalHeld(owner: string?): number
	error("type stub")
end

-- Input ABI 1.2 (sdk/docs/input.md, "Host keymap"): false on an older runtime (setHostKeymap then errors,
-- hostKeymapHeld returns 0).
function input.hasHostKeymap(): boolean
	error("type stub")
end

-- owner: a name ([a-z0-9_.-]{1,63}). While any owner holds it, the host (LarpCity, page extension 2) builds its keyboard
-- stand-in pad without keys; a mod that injects pad input from keys holds it. caps() bit 8 says it reaches the host.
function input.setHostKeymap(owner: string, active: boolean): boolean
	error("type stub")
end

-- nil: how many owners hold it; otherwise 1 when that owner holds it, else 0.
function input.hostKeymapHeld(owner: string?): number
	error("type stub")
end

return input
