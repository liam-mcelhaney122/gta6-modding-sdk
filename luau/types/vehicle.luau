--!strict
-- Type stub of the host module @gta6/vehicle (sdk/luau/host/g6_luau.cpp, kVehicleLib). The host never loads this
-- file; sdk/luau/analyze.cmake gives it to luau-analyze in place of the C functions. Contract: sdk/docs/vehicle.md.

-- seat: "none" | "driver" | "aircraft_pilot" | "passenger"; why: "ok", "unbound", "game_paused", "on_foot", ...
export type State = {
	bound: boolean,
	inPlay: boolean,
	seat: string,
	aircraft: boolean,
	cinematic: boolean,
	vehicleType: number,
	vehicleId: number,
	why: string,
}

local vehicle = {}

-- False on a runtime older than API 0.6 (every other function then errors).
function vehicle.available(): boolean
	error("type stub")
end

function vehicle.inPlay(): boolean
	error("type stub")
end

function vehicle.seat(): string
	error("type stub")
end

-- Opaque id of the vehicle the player is in (any seat, also while paused); 0 on foot. Compare it, nothing else.
function vehicle.playerVehicleId(): number
	error("type stub")
end

function vehicle.isAircraft(_id: number): boolean
	error("type stub")
end

function vehicle.cinematicCameraActive(): boolean
	error("type stub")
end

function vehicle.read(): State
	error("type stub")
end

return vehicle
