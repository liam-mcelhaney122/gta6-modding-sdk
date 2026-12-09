// Every build-dependent value the runtime uses that is NOT a pattern or a manifest RVA.
// All are offsets relative to an object/function, valid for 1.0.2.1 only.
// Provenance labels: [observed] = read from the 1.0.2.1 file bytes; [finding] = project report.
#pragma once
#include <cstdint>

namespace g6rt::build {

// scrExecContext::Run(ctx, entry*, u32 argc, u64* args, u64* ret, u32 retc)
// [observed] 0x143de1f10: rcx/rdx/r8d/r9 saved, 5th arg read at [rsp+0x90] and 6th at [rsp+0x98]
// after a 0x68-byte frame, i.e. entry rsp+0x28 / +0x30. No 7th argument is read.
inline constexpr unsigned kRunArgCount = 6;

// [observed] vtable 0x14654fd20 slot 17 (+0x88) == 0x143de1f10 in the file.
inline constexpr unsigned kExecVtableRunSlot = 17;

// TLS publish site inside Run [observed, 0x143de2035..0x143de204f]:
//   +0x125  mov rax, gs:[0x58]          (65 48 8B 04 25 58 00 00 00; the host rewrites it to call <thunk>; nop4)
//   +0x12e  mov r14, [rax]              (4C 8B 30)
//   +0x131  mov r12, [r14+0x1478]       (4D 8B A6 78 14 00 00)
//   +0x138  mov [r14+0x1478], rsi       (49 89 B6 78 14 00 00)
inline constexpr std::uint32_t kRunTlsSiteOff = 0x125;
inline constexpr std::uint8_t kRunTlsSiteGs[9] = { 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00 };
inline constexpr std::uint8_t kRunTlsSiteTail[17] = { 0x4C, 0x8B, 0x30, 0x4D, 0x8B, 0xA6, 0x78, 0x14, 0x00, 0x00,
                                                      0x49, 0x89, 0xB6, 0x78, 0x14, 0x00, 0x00 };

// [finding 13 §3 / types/parts/script-vm.json]
inline constexpr std::uint32_t kTlsActiveExecCtx = 0x1478;   // TLS block: active scrExecContext*
inline constexpr std::uint32_t kTlsBlockSize = 0x1480;       // [observed] .tls template size (manifest/REA)
inline constexpr std::uint32_t kCtxThread = 0x08;            // scrExecContext: scrThread*
inline constexpr std::uint32_t kThreadNameHash = 0x2b8;      // scrThread: script name hash (u32)
// scrThread state: ONE BYTE (G-093). Every access in the exe is byte-sized, e.g. reset 0x141c183e7
// `mov al, byte [rsi+0x344]` + 0x141c183ef `lock cmpxchg byte [rsi+0x344], cl`; update 0x143de1042 `mov al, byte
// [rsi+0x344]` and 0x143de109c / 0x143de11c4 `lock cmpxchg byte`. Bytes +0x345..+0x347 are not accessed by any of
// the six functions that CAS the state (unidentified). Values: binder.hpp.
inline constexpr std::uint32_t kThreadState = 0x344;         // scrThread: u8 state (2/3 = updated by the game)
inline constexpr std::uint32_t kThreadId = 0x348;            // scrThread: thread id

// Handler used to cross-check the native table against live code (manifest + anchor
// script.native.handler.set_entity_coords, finding 13 §4).
inline constexpr std::uint64_t kCheckNativeHash = 0x06843DA7060A026Bull;  // SET_ENTITY_COORDS

// Single-player guard: no build-dependent value. 1.0.2.1 has no session-state natives
// (findings/phase5/26); the guard is attestation + a TCP check of this process (guard.cpp).

// ---------------------------------------------------------------- game clock
// The runtime resolves the clock block from the manifest handler RVAs of these three natives by
// decoding their bodies (game_clock.cpp). Plugins use the patterns.hpp chain anchor world.game_timer
// (same GET_GAME_TIMER path; the self-test checks both agree). [observed 1.0.2.1]:
//   GET_GAME_TIMER  0x143e85810: ... js; call 0x1405f2ef0; cdqe; mov [ret],rax   core: 8B 05 rel32 (mov eax,[0x14abbef40]); C3
//   GET_FRAME_COUNT 0x143e85700: ... js; call 0x143eb1ef0                       core: 8B 05 rel32 (mov eax,[0x14abbef44]); C3
//   GET_FRAME_TIME  0x143e85740: ... js; call 0x140738420                       core: C5 FA 10 05 rel32 (vmovss xmm0,[0x14abbef4c]); C3
// The block is in .data (0xC0000040). Its only rip-relative writers are the init 0x142226130
// (zeroes +0, +8, writes +0xc/+0x10) and the updater 0x1422260b0..0x142226125, which adds the
// step in ms to +0 and a constant to +4 with one vpaddd, and keeps the previous +0 at +8.
// GET_GAME_TIMER sign-extends the u32 (cdqe), so +0 is a 32-bit millisecond counter that wraps.
inline constexpr std::uint64_t kNativeGetGameTimer = 0x4F67E8ECA7D3F667ull;
inline constexpr std::uint64_t kNativeGetFrameCount = 0x77DFA958FCF100C1ull;
inline constexpr std::uint64_t kNativeGetFrameTime = 0x5E72022914CE3C38ull;
inline constexpr std::uint32_t kClockFrameCountOff = 0x4;   // cross-check only
inline constexpr std::uint32_t kClockTimeStepOff = 0xc;     // cross-check only
inline constexpr std::uint32_t kClockBlockLen = 0x10;

// ---------------------------------------------------------------- file devices (mods/ overlay)
// fiDeviceRelative [observed 1.0.2.1]:
//   ctor 0x14165fa50: base ctor 0x14165fa80 (writes base vtable), then vtable = 0x1462fc810, [+8] = 0.
//     Located at run time as (site of the fs.device.relative.vtable anchor) - 0xd, after checking its bytes.
//   Init 0x1428cb210 (this, const char* root, bool readOnly (r8b), fiDevice* parent (r9)):
//     FullPath(root) into a 0x100 buffer; [+0x114] = readOnly; parent==null -> GetDevice(fullpath, readOnly);
//     [+8] = parent; safe-copy fullpath to [+0x10] (0x100 bytes); strips one trailing '/'.
//   MountAs 0x141fb2210 (this, const char* mountPoint) -> bool:
//     MountGlobal(mountPoint, this, [+0x114]); on success [+0x110] = strlen(mountPoint) - 1.
//   path translation 0x140643c10: if strlen(path) > [+0x110]: root + (path + [+0x110]), then parent->slot.
//   deleting dtor (vtable slot 0) 0x1457f6c00: operator delete(this, 0x118) -> sizeof == 0x118.
inline constexpr std::uint32_t kRelDevParent = 0x08;
inline constexpr std::uint32_t kRelDevRoot = 0x10;
inline constexpr std::uint32_t kRelDevRootCap = 0x100;
inline constexpr std::uint32_t kRelDevMountLen = 0x110;
inline constexpr std::uint32_t kRelDevReadOnly = 0x114;
inline constexpr std::uint32_t kRelDevSize = 0x118;         // also re-read from the dtor at run time
inline constexpr std::uint32_t kRelCtorSiteDelta = 0xd;     // vtable lea site - ctor start
inline constexpr std::uint8_t kRelCtorHead[9] = { 0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE, 0xE8 };
// fiDevice vtable slot used by the layered lookup (0x1428c8f8c call [rax+0x168]); -1 = absent.
inline constexpr std::uint32_t kDevVtGetAttributes = 0x168;

// Mount table [observed: MountGlobal 0x1412c5670, lookup 0x1428c8ec0, Unmount 0x1428cb450; live finding 30]:
//   anchor fs.mount.table (0x1478f5ec8) holds the entry array pointer; count at -4, capacity at -8.
//   entry (0x20 bytes): +0 char* prefix, +8 u16 readOnly flag, +0xa u16 prefix length,
//                       +0x10 i32 device capacity, +0x14 i32 device count, +0x18 fiDevice** devices.
//   lookup: longest prefix (strnicmp over +0xa chars); several devices -> walks devices[count-1 .. 0]
//   calling slot 0x168 until one returns != -1 (the last one is used regardless). All under the
//   fs.mount.lock critical section; MountGlobal takes the same lock and appends at devices[count].
//   Unmount(mountPoint) removes the whole entry and frees the device array, not the devices.
inline constexpr std::int32_t kMountCountOff = -4;
inline constexpr std::int32_t kMountCapOff = -8;
inline constexpr std::uint32_t kMountEntrySize = 0x20;
inline constexpr std::uint32_t kMountEntPrefix = 0x00;
inline constexpr std::uint32_t kMountEntFlag = 0x08;
inline constexpr std::uint32_t kMountEntDevCount = 0x14;
inline constexpr std::uint32_t kMountEntDevices = 0x18;
// MountGlobal refuses a mount point longer than this or one that does not end in '/' or '\'.
inline constexpr std::uint32_t kMountPointMax = 0xfd;

// ---------------------------------------------------------------- UI content overrides (G-119)
// findings/phase5/39_ui_content_override.md. [observed 1.0.2.1] unless marked.
// MetaDataStore (anchor streaming.metadata.store 0x14abcc4b8, vtable streaming.metadata.vtable 0x1461cf6b0).
//   vtable slot 2 (+0x10) FindSlot 0x142221190 (anchor streaming.metadata.find_slot), slot 3 (+0x18)
//   Load 0x142221460 (anchor streaming.metadata.load). The AnimSceneDictionaryStore vtable 0x14633c5e0
//   (store 0x148002b98) shares that Load function, so the detour compares the store pointer.
inline constexpr std::uint32_t kMetaVtFindSlot = 2;
inline constexpr std::uint32_t kMetaVtLoad = 3;
//   store fields: +0x08 u32 first streaming index of the module (0x1422214ba mov ecx,[rdi+8] -> 0x144d9edb0)
//                 +0x80 node array, +0x90 u32 bucket heads, +0x98 u32 bucket count (FindSlot 0x142221194..0x1422211b8)
inline constexpr std::uint32_t kStoreStreamBase = 0x08;
inline constexpr std::uint32_t kStoreMapNodes = 0x80;
inline constexpr std::uint32_t kStoreMapHeads = 0x90;
inline constexpr std::uint32_t kStoreMapBuckets = 0x98;
//   map node, 12 bytes: +0 u32 name32, +4 u32 slot (-1 = none), +8 u32 next (-1 = end). FindSlot returns
//   slot & 0x3fffff (0x1422211e7); 0x3fffff = not found. The streaming index is base + (index & 0x3fffff)
//   (0x144d9edb0), and the resource bit uses (streaming index & 0xfffffff) (0x144efc8e0).
inline constexpr std::uint32_t kMapNodeSize = 12;
inline constexpr std::uint32_t kMapNodeSlot = 4;
inline constexpr std::uint32_t kMapNodeNext = 8;
inline constexpr std::uint32_t kLocalIndexMask = 0x3fffff;
inline constexpr std::uint32_t kStrIndexMask = 0xfffffff;
inline constexpr std::uint32_t kMapNoNode = 0xffffffffu;
// Load(store, u32 index (edx), LoadInfo* info (r8)). info (0x145441bc0): +0 datResourceMap*, +8 u32 streaming
// index, +0x10 const char* name. map: +0 u8 chunk count, +8 base, chunks from +0x10, 0x18 bytes each, size (u64)
// at chunk +0x10. The caller copies 0x70 bytes of map (0x142593e22..0x142593e6e). Raw branch: data = map+8,
// size = sum of `count` chunk sizes (0x142221500..0x142221529), call parser.load_object_memory at Load+0xea.
inline constexpr std::uint32_t kLoadInfoSize = 0x18;
inline constexpr std::uint32_t kMapSize = 0x70;
inline constexpr std::uint32_t kMapBase = 0x08;
inline constexpr std::uint32_t kMapChunks = 0x10;
inline constexpr std::uint32_t kMapChunkSize = 0x18;
inline constexpr std::uint32_t kMapChunkLen = 0x10;
inline constexpr std::uint32_t kMapMaxChunks = (kMapSize - kMapChunks) / kMapChunkSize;   // 4
// Pinned instruction bytes of Load (offsets from its start); the runtime refuses the feature if any differs.
inline constexpr std::uint8_t kLoadHead[24] = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
                                                0x48, 0x81, 0xEC, 0x18, 0x01, 0x00, 0x00,   // pushes; sub rsp,0x118
                                                0x89, 0xD6, 0x4D, 0x89, 0xC6 };              // mov esi,edx; mov r14,r8
inline constexpr std::uint32_t kLoadSidxOff = 0x5a;          // mov ecx,[rdi+8]; call <streaming index>
inline constexpr std::uint8_t kLoadSidx[4] = { 0x8B, 0x4F, 0x08, 0xE8 };
inline constexpr std::uint32_t kLoadIsResOff = 0x62;         // mov ecx,[r12]; call streaming.info.is_resource
inline constexpr std::uint8_t kLoadIsRes[5] = { 0x41, 0x8B, 0x0C, 0x24, 0xE8 };
inline constexpr std::uint32_t kLoadBranchOff = 0x6b;        // test al,al; je Load+0xa0 (raw branch)
inline constexpr std::uint8_t kLoadBranch[4] = { 0x84, 0xC0, 0x74, 0x31 };
inline constexpr std::uint32_t kLoadRawOff = 0xa0;           // raw branch: map, count, sizes, data
inline constexpr std::uint8_t kLoadRaw[41] = { 0x49, 0x8B, 0x06, 0x0F, 0xB6, 0x08, 0x48, 0x85, 0xC9, 0x74, 0x1A, 0xC1, 0xE1, 0x03,
                                               0x31, 0xD2, 0x45, 0x31, 0xFF, 0x48, 0x8D, 0x0C, 0x49, 0x4C, 0x03, 0x7C, 0x10, 0x20,
                                               0x48, 0x83, 0xC2, 0x18, 0x48, 0x39, 0xD1, 0x75, 0xF2, 0x4C, 0x8B, 0x40, 0x08 };
inline constexpr std::uint32_t kLoadParseOff = 0xdf;         // mov r9d,r15d; ...; call parser.load_object_memory
inline constexpr std::uint8_t kLoadParse[12] = { 0x45, 0x89, 0xF9, 0x48, 0x89, 0xDA, 0x48, 0x89, 0x44, 0x24, 0x20, 0xE8 };
// 0x144d9edb0, the streaming-index helper Load calls at +0x5d: r8d & 0x3fffff, -1 if 0x3fffff, plus ecx.
inline constexpr std::uint8_t kSidxBody[19] = { 0x41, 0x81, 0xE0, 0xFF, 0xFF, 0x3F, 0x00, 0x41, 0x81, 0xF8, 0xFF, 0xFF, 0x3F,
                                                0x00, 0x74, 0x0E, 0x41, 0x01, 0xC8 };
// streaming.info.is_resource 0x144efc8e0: and ecx,0xfffffff; ...; mov rax,[rip -> resource_bits] (rel32 at +0x11);
// mov edx,ecx; shr edx,5; mov eax,[rax+rdx*4]; bt eax,ecx; setb al; ret
inline constexpr std::uint8_t kIsResHead[17] = { 0x81, 0xE1, 0xFF, 0xFF, 0xFF, 0x0F, 0x81, 0xF9, 0xFF, 0xFF, 0xFF, 0x0F,
                                                 0x74, 0x16, 0x48, 0x8B, 0x05 };
inline constexpr std::uint32_t kIsResRipOff = 0x11;
inline constexpr std::uint8_t kIsResTail[15] = { 0x89, 0xCA, 0xC1, 0xEA, 0x05, 0x8B, 0x04, 0x90, 0x0F, 0xA3, 0xC8, 0x0F, 0x92,
                                                 0xC0, 0xC3 };
// FindSlot 0x142221190, the whole body (no relative operands): the map layout above.
inline constexpr std::uint8_t kFindSlotBody[0x6c] = {
    0x45, 0x8B, 0x48, 0x08, 0x4C, 0x8B, 0x81, 0x90, 0x00, 0x00, 0x00, 0x49, 0x89, 0xD2, 0x31, 0xD2, 0x44, 0x89, 0xC8, 0xF7,
    0xB1, 0x98, 0x00, 0x00, 0x00, 0x45, 0x8B, 0x04, 0x90, 0xB8, 0xFF, 0xFF, 0x3F, 0x00, 0x41, 0x83, 0xF8, 0xFF, 0x74, 0x3D,
    0x48, 0x8B, 0x91, 0x80, 0x00, 0x00, 0x00, 0x45, 0x89, 0xC0, 0x4F, 0x8D, 0x04, 0x40, 0x4E, 0x8D, 0x04, 0x82, 0x45, 0x39,
    0x08, 0x74, 0x0C, 0x45, 0x8B, 0x40, 0x08, 0x41, 0x83, 0xF8, 0xFF, 0x75, 0xE6, 0xEB, 0x1A, 0x41, 0x8B, 0x50, 0x04, 0x83,
    0xFA, 0xFF, 0x74, 0x11, 0x8B, 0x41, 0x0C, 0x81, 0xE2, 0xFF, 0xFF, 0x3F, 0x00, 0x83, 0xE0, 0x3F, 0xC1, 0xE0, 0x16, 0x09,
    0xD0, 0x41, 0x89, 0x02, 0x4C, 0x89, 0xD0, 0xC3 };

// ---------------------------------------------------------------- vehicle state (vehicle_state.cpp)
// findings/vehicle/05_player_vehicle_state.md has the full verification table (LarpCity claim, decomp evidence,
// agreement with findings 20/24/vehicle-03). Every global below is an RVA in .data (0x67e2000..0xabce398);
// vehicle_state::bind() re-checks that against the manifest section pins. Values marked [unconfirmed] are
// declared for the record and NOT read: their gate constant is false.

// Pause / front end, read as bytes; any non-zero byte means "not in play".
// [observed] fwTimer update 0x1422264d0: SET_GAME_PAUSED (impl 0x143e96360) queues 0x14744627a / 0x14744627b
//   (0x142226a50 / 0x142226a60); the update applies them to 0x14abbe2e0 (1 paused, 0 running).
inline constexpr std::uint32_t kGamePausedRva = 0xabbe2e0;
// [observed] same update copies 0x147446279 into 0x14abbe2e1; 0x147446279 is set/cleared by 0x142226a70 / a80,
//   both called only from 0x140878890. Its role ("menu pause") is LarpCity's name [inferred, not confirmed].
inline constexpr std::uint32_t kSecondPauseRva = 0xabbe2e1;
// [observed] bitmask: 0x142226990 ORs, 0x1422269a0 clears; the update sets bit 1 / bit 2 while pause tokens of
//   kind 1 / 2 (0x1422269b0, eight callers) are live. Role "system pause" [inferred].
inline constexpr std::uint32_t kPauseTokenMaskRva = 0x7446278;
// LarpCity "UI_FRONTEND_ACTIVE" (u8). [observed] its only writer is 0x1401af4b0, which caches the bool returned by
//   vtable slot +0x28 of the object from 0x144dee960 ([0x1498c0f20] slot +0x58); no code reads the cache (callers
//   use the function's return). What the bool means is [unknown]; the cache is refreshed only when one of the ten
//   callers runs, so it can be stale. When it is true, 0x140878890 can set 0x147446279 -> 0x14abbe2e1 (read above).
//   Gated off: meaning unconfirmed.
inline constexpr std::uint32_t kFrontendActiveRva = 0x9848c01;
inline constexpr bool kFrontendGateOn = false;

// Local player ped. [observed] PLAYER_PED_ID 0x144504480 -> 0x145172940 reads the CPed* at 0x14ab56e38
// (findings/phase5/20, anchor player.ped.local).
inline constexpr std::uint32_t kLocalPlayerPedRva = 0xab56e38;

// CEntity fields. [observed] +0x30 kind byte: CPed ctor 0x141fae9d0 passes 3; 0x140a88ac0 / 0x140a88af0 accept a
// vehicle only if kind == 2 (findings/phase5/24). +0x9c u32 ECS id: archetype (id >> 17) & 0x1f, row id & 0x1ffff.
// +0x20 model info pointer (findings/phase5/20).
inline constexpr std::uint32_t kEntityKind = 0x30;
inline constexpr std::uint32_t kEntityModelInfo = 0x20;
inline constexpr std::uint32_t kEntityEcsId = 0x9c;
inline constexpr std::uint8_t kKindVehicle = 2;
inline constexpr std::uint8_t kKindPed = 3;
inline constexpr std::uint32_t kEcsRowMask = 0x1ffff;
inline constexpr std::uint32_t kEcsArchShift = 17;
inline constexpr std::uint32_t kEcsArchMask = 0x1f;

// Ped static store, column 0x47 (CPedComp_col47, size 0xb30 by tools/phase5/types_ecs_columns.py).
// [observed] accessor 0x144dd7540(id): requires (id & 0x3e0000) == 0x60000; slot = u16 at
//   [0x14abbeed8] + ((id & 0x1ffff) * stride(0x14abbeecc) + 0x47) * 2, 0xffff = none;
//   comp = slot * [[0x14abbeee8] + 0x478] + [[0x14abbeee8] + 0x470].
// [observed] 0x144dd7510 (IS_PED_IN_ANY_VEHICLE core 0x140b43640): byte [comp+0x10] & 0x20 ? [comp+0x898] : 0.
inline constexpr std::uint32_t kPedStoreStrideRva = 0xabbeecc;   // row stride (u32 operand of the multiply)
inline constexpr std::uint32_t kPedStoreMapRva = 0xabbeed8;      // u16* slot map
inline constexpr std::uint32_t kPedStoreColumnsRva = 0xabbeee8;  // {u8* base; u64 stride}[] column table
inline constexpr std::uint32_t kPedArchMaskedValue = 0x60000;    // (id & 0x3e0000): archetype 3
inline constexpr std::uint32_t kPedArchMask = 0x3e0000;
inline constexpr std::uint32_t kPedColVehicle = 0x47;
inline constexpr std::uint32_t kColVehFlags = 0x10;              // u8; bit 0x20 = in a vehicle
inline constexpr std::uint8_t kColVehInVehicleBit = 0x20;
inline constexpr std::uint32_t kColVehVehicle = 0x898;           // CEntity* of the vehicle
inline constexpr std::uint32_t kColVehMinSize = kColVehVehicle + 8;

// Generic archetype table, records of 0x238 bytes, 32 archetypes.
// [observed] 0x144eb3780 (anchor ecs.comp.seats_sel77) and 0x144f666d0: record = 0x14abbf3b0 + arch * 0x238;
//   +0x14 i32 row stride (0 = archetype unused), +0x20 u16* slot map, +0x30 {base; stride}[] columns,
//   +0x77 u8 column of the seat component (0xff = none).
inline constexpr std::uint32_t kArchTableRva = 0xabbf3b0;
inline constexpr std::uint32_t kArchRecordSize = 0x238;
inline constexpr std::uint32_t kArchCount = 32;
inline constexpr std::uint32_t kArchStride = 0x14;
inline constexpr std::uint32_t kArchMap = 0x20;
inline constexpr std::uint32_t kArchColumns = 0x30;
inline constexpr std::uint32_t kArchSeatSelector = 0x77;
inline constexpr std::uint32_t kColumnEntrySize = 0x10;          // {u8* base; u64 elem size}

// Seat component (CEcsComp_sel77, size 0xf88, findings/phase5/24 round 4).
// [observed] GET_DRIVER_OF_VEHICLE 0x144a82e70 -> 0x14213cc40 -> 0x144eb3750: seats = sel77(veh id) + 0x40;
//   0x144eb37f0(seats): u8 [seats] < 0x10 is the driver seat index; u32 ped ref at seats + 0x44 + index * 4;
//   0x1ffff = empty.
inline constexpr std::uint32_t kSeatBlock = 0x40;
inline constexpr std::uint32_t kSeatRefs = 0x44;
inline constexpr std::uint32_t kSeatCount = 0x10;
inline constexpr std::uint32_t kSeatEmptyRef = 0x1ffff;
inline constexpr std::uint32_t kSeatMinSize = kSeatBlock + kSeatRefs + kSeatCount * 4;

// Ped pool (pointer at 0x14abb6918). [observed] 0x144eb37f0 / 0x144db6390: pool +0 storage, +8 i32 item size,
//   +0x28 u32* flags, +0x30 u32 occupied mask; a ref resolves if (flags[row] & 0x7fe0000) == (ref & 0xfffe0000)
//   and (~flags[row] & mask) == 0; item = storage + row * size (findings/phase5/20: items are 0x100-byte CPeds).
inline constexpr std::uint32_t kPedPoolRva = 0xabb6918;
inline constexpr std::uint32_t kPoolStorage = 0x00;
inline constexpr std::uint32_t kPoolItemSize = 0x08;
inline constexpr std::uint32_t kPoolFlags = 0x28;
inline constexpr std::uint32_t kPoolOccupiedMask = 0x30;
inline constexpr std::uint32_t kPoolFlagGenMask = 0x7fe0000;
inline constexpr std::uint32_t kPoolRefGenMask = 0xfffe0000;

// Model info. [observed] IS_MODEL_A_VEHICLE impl 0x145e523c0: (u8 [mi+0x99] & 7) == 5.
// [observed] IS_THIS_MODEL_A_BOAT impl 0x14213bdf0: u32 [mi+0x1dc] - 9 < 3; IS_THIS_MODEL_A_TRAIN 0x14213bc50:
//   ([mi+0x1dc] & ~1) == 12. The same numbers index the per-type control tables through CEntity+0xfa
//   (0x140bed810: 1 -> INPUT_VEH_PLANE_THROTTLE_UP, 5 -> INPUT_VEH_FLY_THROTTLE_UP; findings/vehicle/03), so
//   1 = plane and 5 = helicopter [observed via the controls]; 0x1408ad090 also special-cases exactly 1 and 5.
// LarpCity uses mask 0x62 (1, 5, 6 "blimp"). The game does test (0x62 >> type) & 1 with type < 7 on model info
//   (0x141ae5250, 0x1419c6e80: physics paths), so {1,5,6} is a real game group, but 0x140bed810 gives type 6 the
//   generic INPUT_VEH_ACCELERATE, not flight throttle. For "which controls apply" 6 is NOT counted (mask 0x22);
//   State::vehicle_type carries the raw value for callers that want the game's 0x62 group.
inline constexpr std::uint32_t kModelKindByte = 0x99;
inline constexpr std::uint8_t kModelKindMask = 0x07;
inline constexpr std::uint8_t kModelKindVehicle = 5;
inline constexpr std::uint32_t kModelVehicleType = 0x1dc;
inline constexpr std::uint32_t kVehicleTypePlane = 1;
inline constexpr std::uint32_t kVehicleTypeHeli = 5;
inline constexpr std::uint32_t kAircraftTypeMask = (1u << kVehicleTypePlane) | (1u << kVehicleTypeHeli);   // 0x22
inline constexpr std::uint32_t kGameFlyingTypeMask = 0x62;   // the game's own group, for reference only
inline constexpr std::uint32_t kModelInfoMinSize = kModelVehicleType + 4;

// Camera directors: each global holds a director pointer, registered by 0x145715680 through 0x140d9c240(slot,
// 0x140d9c4b0(name, class)). [observed] class hashes: 0x1499fece8 0x3e9ed27f = joaat("camGameplayDirector"),
// 0x1498c1470 0xd9b9a56e = joaat("camCinematicDirector").
// [observed] IS_GAMEPLAY_CAM_RENDERING impl 0x14208dbe0 = (0x144e6be10: [0x1498c14e8] == [0x1499fece8]), so
//   0x1498c14e8 is the dominant rendered director.
// [observed] director +0x25e u8 paused and +0x258 i32 render state, 3 = not rendering (0x1401a1f00,
//   0x142009670 test "+0x25e == 0 && +0x258 != 3" on the script and anim-scene directors).
inline constexpr std::uint32_t kCamGameplayDirectorRva = 0x99fece8;
inline constexpr std::uint32_t kCamCinematicDirectorRva = 0x98c1470;
inline constexpr std::uint32_t kCamDominantDirectorRva = 0x98c14e8;
inline constexpr std::uint32_t kCamDirRenderState = 0x258;
inline constexpr std::uint32_t kCamDirPaused = 0x25e;
inline constexpr std::uint32_t kCamDirMinSize = kCamDirPaused + 1;
inline constexpr std::int32_t kCamRenderStateOff = 3;

} // namespace g6rt::build
