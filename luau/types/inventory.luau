--!strict
-- Type stub of the host module @gta6/inventory (sdk/luau/host/g6_luau.cpp, kInventoryLib / kMoneyLib / kGarageLib).
-- The host never loads this file; sdk/luau/analyze.cmake gives it to luau-analyze in place of the C functions.
-- Contract: sdk/docs/inventory.md. Read only; scripts only (an error inside a UI frame callback). Failures raise an
-- error; lookups that can miss return nil. Balances are exact up to 2^53.

export type Money = {
	inventoryId: number,
	special: boolean, -- id class 0xD0: the game's total is the cash slot only
	cash: number,
	stash: number,
	unnamed545aa73a: number,
	unnamed3cc9bcdc: number,
	unnamed060676cb: number,
	total: number, -- the game's own total
}

export type OwnedVehicle = {
	guid: buffer, -- 16 bytes, lo then hi
	itemId: number, -- 0 when not read (flags)
	slot: number,
	vehicleId: number, -- decorator 0x45eebd7d on the live car
	estateId: number, -- 0 = not in an estate
	carSlot: number,
	flags: number, -- OWNED_ITEM_ID | OWNED_COMPONENT
	stored: boolean, -- estateId ~= 0
}

export type Status = {
	available: boolean,
	moneyOk: boolean,
	garageOk: boolean,
	nativesOk: boolean,
	calls: number,
	faults: number,
	reason: string,
}

-- who: nil = the local player, a number = an inventory id, a 16-byte ped handle = that ped's inventory
export type Who = number | buffer | nil

local money = {}
function money.get(_who: Who?, _slot: number?): number
	error("type stub")
end
function money.read(_who: Who?): Money
	error("type stub")
end
function money.total(_who: Who?): number
	error("type stub")
end

local garage = {}
function garage.ownedVehicles(): { OwnedVehicle }
	error("type stub")
end
function garage.vehicleIdOf(_vehicle: buffer | number): number
	error("type stub")
end
function garage.recordOf(_vehicle: buffer | number): OwnedVehicle?
	error("type stub")
end
-- reason: "ok", "invalid_vehicle", "too_big", "storage_full", "safehouse_vehicle", "unnamed_6", ... or "reason_<n>"
function garage.canStore(_vehicle: buffer | number, _estate: number?, _flag: number?): (boolean, string)
	error("type stub")
end

local inventory = {
	money = money,
	garage = garage,
	LOCAL_PLAYER = 0,
	ITEM_CURRENCY_CASH = 0x7C407083,
	SLOT_CASH = 0x96F2DE61,
	SLOT_STASH = 0xA1768710,
	SLOT_UNNAMED_545AA73A = 0x545AA73A,
	SLOT_UNNAMED_060676CB = 0x060676CB,
	SLOT_UNNAMED_3CC9BCDC = 0x3CC9BCDC,
	SLOT_UNNAMED_54A4FBDB = 0x54A4FBDB,
	SLOT_CURRENCY = 0xCE548CF5,
	OWNED_ITEM_ID = 1,
	OWNED_COMPONENT = 2,
}

-- False on a runtime older than API 0.9, or when the table is off (status().reason says why).
function inventory.available(): boolean
	error("type stub")
end
function inventory.status(): Status
	error("type stub")
end
function inventory.localPlayer(): number
	error("type stub")
end
function inventory.fromPed(_ped: buffer | number): number?
	error("type stub")
end
function inventory.fromId(_id: number): number?
	error("type stub")
end

return inventory
