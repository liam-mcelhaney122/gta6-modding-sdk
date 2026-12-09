--!strict
-- @gta6/actions: when game.mod's action handlers fire (Luau twin of sdk/python/gta6mod/game/actions.py). Pure
-- logic: poll(read, now) reads each action through read(id) -> (pressed, justPressed, justReleased, heldMs) and
-- returns the triggers that fire this tick. The input runtime computes the action states once per tick
-- (sdk/docs/input.md), so every trigger of every mod sees the same frame.
--
--   press    fires on the tick the action is just pressed
--   release  fires on the tick it is just released; with maxMs only when that press lasted at most maxMs (a tap)
--   hold     fires once the action has been held ms, then repeatMs after each fire while still held (once without)
--   A trigger with busy = true does not fire (its handler still runs); a hold's count still advances.
--   A gated input (game window in the background, overlay menu open, runtime stopping) reads as a release.

export type Kind = "press" | "release" | "hold"
export type Reader = (id: number) -> (boolean, boolean, boolean, number)
export type Trigger = {
	kind: Kind,
	id: number,
	ms: number?,
	repeatMs: number?,
	fn: any,
	busy: boolean,
	nextAt: number?, -- hold: held time of the next fire for the current press
}
export type Triggers = {
	triggers: { Trigger },
	add: (kind: Kind, id: number, fn: any, ms: number?, repeatMs: number?) -> Trigger,
	poll: (read: Reader, now: number) -> { Trigger },
}

local actions = {}

function actions.new(): Triggers
	local self = { triggers = {} :: { Trigger } } :: Triggers

	function self.add(kind: Kind, id: number, fn: any, ms: number?, repeatMs: number?): Trigger
		if kind ~= "press" and kind ~= "release" and kind ~= "hold" then
			error("unknown trigger kind " .. tostring(kind), 2)
		end
		if kind == "hold" and (ms == nil or (ms :: number) < 0) then
			error("a hold trigger needs ms >= 0", 2)
		end
		if ms ~= nil and (ms :: number) < 0 then
			error("ms must be >= 0", 2)
		end
		if repeatMs ~= nil and (repeatMs :: number) <= 0 then
			error("repeatMs must be > 0", 2)
		end
		local t = { kind = kind, id = id, ms = ms, repeatMs = repeatMs, fn = fn, busy = false, nextAt = nil } :: Trigger
		table.insert(self.triggers, t)
		return t
	end

	function self.poll(read: Reader, _now: number): { Trigger }
		local cache: { [number]: { any } } = {}
		local fired: { Trigger } = {}
		for _, t in self.triggers do
			local s = cache[t.id]
			if s == nil then
				local p, jp, jr, held = read(t.id)
				s = { p, jp, jr, held }
				cache[t.id] = s
			end
			local pressed, justPressed, justReleased, held = s[1] :: boolean, s[2] :: boolean, s[3] :: boolean, s[4] :: number
			local fire = false
			if t.kind == "press" then
				fire = justPressed
			elseif t.kind == "release" then
				fire = justReleased and (t.ms == nil or held <= (t.ms :: number))
			else
				if not pressed then
					t.nextAt = nil
				else
					if justPressed or t.nextAt == nil then
						t.nextAt = t.ms
					end
					local at = t.nextAt
					if at ~= nil and held >= at then
						fire = true
						t.nextAt = if t.repeatMs then held + (t.repeatMs :: number) else math.huge
					end
				end
			end
			if fire and not t.busy then
				table.insert(fired, t)
			end
		end
		return fired
	end

	return self
end

return table.freeze(actions)
