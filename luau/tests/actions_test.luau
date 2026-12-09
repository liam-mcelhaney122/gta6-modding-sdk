--!strict
-- @gta6/actions: when action handlers fire, on fake action states (same cases as
-- sdk/tests/python/test_input.py TestTriggers).
-- Run: g6_luau_runner sdk\luau\lib sdk\luau\tests\actions_test.luau 3000 --press 51@480 --expect-clean --expect-log "PASS actions_test"

local script = require("@gta6/script")
local actions = require("@gta6/actions")

local FRAME = 16

-- downs: one boolean per tick (the action held on it). Returns "time:name" strings of what fired.
local function run(tr: actions.Triggers, downs: { boolean }): { string }
	local was, start = false, 0
	local out: { string } = {}
	for i, d in downs do
		local now = (i - 1) * FRAME
		local jp, jr = d and not was, (not d) and was
		if jp then
			start = now
		end
		local held = if d or jr then now - start else 0
		local function read(_id: number): (boolean, boolean, boolean, number)
			return d, jp, jr, held
		end
		for _, t in tr.poll(read, now) do
			table.insert(out, `{now}:{t.fn}`)
		end
		was = d
	end
	return out
end

local function seq(...: boolean): { boolean }
	return { ... }
end

local function rep(v: boolean, n: number): { boolean }
	local t = {}
	for _ = 1, n do
		table.insert(t, v)
	end
	return t
end

local function cat(...: { boolean }): { boolean }
	local out = {}
	for _, t in { ... } do
		for _, v in t do
			table.insert(out, v)
		end
	end
	return out
end

local failures = 0
local function eq(got: { string }, want: { string }, what: string)
	local a, b = table.concat(got, " "), table.concat(want, " ")
	if a ~= b then
		failures += 1
		script.log("error", `{what}: got [{a}], want [{b}]`)
	end
end

do -- press and release fire once each
	local tr = actions.new()
	tr.add("press", 1, "p")
	tr.add("release", 1, "r")
	eq(run(tr, seq(false, true, true, false, false)), { "16:p", "48:r" }, "press/release")
end
do -- a tap: release only after a press of at most maxMs
	local tr = actions.new()
	tr.add("release", 1, "tap", 32)
	eq(run(tr, cat(seq(false, true, true, false), seq(true, true, true, true, false))), { "48:tap" }, "tap")
end
do -- hold: once after ms; with repeatMs, again after each repeat
	local tr = actions.new()
	tr.add("hold", 1, "h", 48)
	tr.add("hold", 1, "r", 32, 32)
	eq(run(tr, cat(seq(false), rep(true, 8), seq(false))), { "48:r", "64:h", "80:r", "112:r" }, "hold")
end
do -- busy triggers do not fire
	local tr = actions.new()
	local t = tr.add("press", 1, "p")
	t.busy = true
	eq(run(tr, seq(false, true, false, true)), {}, "busy")
end
do -- bad arguments
	local tr = actions.new()
	if pcall(tr.add, "hold", 1, "x") or pcall(tr.add, "spin", 1, "x") or pcall(tr.add, "hold", 1, "x", 10, 0) then
		failures += 1
		script.log("error", "bad trigger arguments accepted")
	end
end

if failures == 0 then
	script.log("info", "PASS actions_test")
end
