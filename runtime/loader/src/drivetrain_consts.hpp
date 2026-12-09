// Build-dependent values of the drivetrain module (manual transmission support), 1.0.2.1 only.
// Kept apart from build_consts.hpp so parallel branches do not collide; same conventions:
//   [observed] read in the 1.0.2.1 file bytes (disassembly), [finding] project report, [inferred] follows from the
//   code but the meaning is not proven live. Addresses are runtime VAs at the dump's base 0x140000000; RVA = VA - base.
// Evidence: findings/vehicle/02_drivetrain_runtime.md, 04_shift_feel.md (04 wins where they disagree), and the
// disassembly re-read for this module on 2026-12-08 (tools/lib/show.py; prologues, call sites and pins below).
// Nothing here was confirmed in a running game.
#pragma once
#include <cstddef>
#include <cstdint>

namespace g6rt::build::dt {

// ---------------------------------------------------------------- objects
// tx  = transmission = CVehicleComp_col10 + 0x10 (also [veh_data + 0x2a8] in the physics step) [finding 02]
// eng = engine 0     = *(CVehicleComp_col12 + 0xf0), count u32 at col12 + 0xec, stride 0x120
//       [observed 0x14506cd03..0x14506cd69: the RPM native's engine loop]; physics uses [veh_data + 0x2a0].
inline constexpr std::uint32_t kTxFromCol10 = 0x10;
inline constexpr std::uint32_t kCol12EngineCount = 0xec;   // u32
inline constexpr std::uint32_t kCol12Engines = 0xf0;       // engine array pointer
inline constexpr std::uint32_t kEngineStride = 0x120;

// Component accessor (same shape for every column) [observed 0x145056860 col 0x10, 0x1450572a0 col 0x12]:
//   id = CEntity+0x9c; (id & 0x3e0000) == 0x40000 else none; row = id & 0x1ffff;
//   slot = u16 index[row * rowStride + col]  (rowStride u32 at 0x14abbdfe4, index u16* at 0x14abbdff0); 0xffff = none
//   comp = [table + col*0x10] + slot * [table + col*0x10 + 8]  (table ptr at 0x14abbe000)
inline constexpr std::uint32_t kEntityId = 0x9c;
inline constexpr std::uint32_t kIdKindMask = 0x3e0000;
inline constexpr std::uint32_t kIdKindVehicleComp = 0x40000;
inline constexpr std::uint32_t kIdRowMask = 0x1ffff;
inline constexpr std::uint32_t kColTx = 0x10;
inline constexpr std::uint32_t kColEngine = 0x12;
inline constexpr std::uint16_t kNoSlot = 0xffff;
inline constexpr std::uint32_t kRvaRowStride = 0xabbdfe4;   // decoded from the accessor's rip operands, checked at start
inline constexpr std::uint32_t kRvaIndexTable = 0xabbdff0;
inline constexpr std::uint32_t kRvaColumnTable = 0xabbe000;

// Transmission fields [finding 02 table; 04 corrections]
inline constexpr std::uint32_t kTxOwner = 0x00;          // CEntity* [observed 0x1424e5ad0, 0x14519b154]
inline constexpr std::uint32_t kTxConfig = 0x08;         // dcfg*, null -> static default [observed]
inline constexpr std::uint32_t kTxRatios = 0x28;         // float*, signed, n entries [observed 0x14519a569..]
inline constexpr std::uint32_t kTxClutchMode = 0x50;     // i32 0..4 [observed reads; enum mapping inferred, 04 §4.2]
inline constexpr std::uint32_t kTxClutchPos = 0x54;      // float 0 open .. 1 closed [inferred]
inline constexpr std::uint32_t kTxClutchEngage = 0x58;   // float engagement [observed uses, 04 §4]
inline constexpr std::uint32_t kTxClutchTarget = 0x60;   // float [inferred]
inline constexpr std::uint32_t kTxSlipFlag = 0x6c;       // u8 written by 0x14519c6a0 [observed 0x14519c6e9]
inline constexpr std::uint32_t kTxShiftTimer = 0x70;     // float, += dt, engage when >= delay [observed 0x14519a832..0x14519ae63]
inline constexpr std::uint32_t kTxFinalDrive = 0x78;     // float [observed math 0x1424e5910; meaning inferred]
inline constexpr std::uint32_t kTxOverallRatio = 0x84;   // float = ratio[c4] * +0x78 [observed 0x14519a587, 0x144ec73f6]
inline constexpr std::uint32_t kTxGear = 0xc4;           // i32 current gear index [observed]
inline constexpr std::uint32_t kTxTargetGear = 0xcc;     // i32 next gear index [observed]
inline constexpr std::uint32_t kTxGearCount = 0xd4;      // i32 ratio-array length [observed]
inline constexpr std::uint32_t kTxMaxGear = 0xd8;        // i32 [observed clamp 0x14519a547]
inline constexpr std::uint32_t kTxMinGear = 0xdc;        // i32 [observed clamp 0x14519a547]
inline constexpr std::uint32_t kTxReverseIndex = 0xe4;   // i32, -1 = none [observed use]
inline constexpr std::uint32_t kTxFirstForward = 0xe8;   // i32 [observed use]
inline constexpr std::uint32_t kTxContinuous = 0xf5;     // u8 continuous-ratio mode [observed 0x1451998f0]

// Engine fields
inline constexpr std::uint32_t kEngThrottle = 0x30;      // float |throttle| [observed 0x14519bf20]
inline constexpr std::uint32_t kEngOmega = 0x34;         // float rad/s [observed; RPM native 0x142e237d0 multiplies by 60/2pi]
inline constexpr std::uint32_t kEngMaxOmega = 0x70;      // float rad/s "redline" [inferred: limit = +0xd0 * +0x70]
inline constexpr std::uint32_t kEngIdleOmega = 0x74;     // float rad/s [observed: omega clamped >= it while running]
inline constexpr std::uint32_t kEngLimitFactor = 0xd0;   // float [observed math 0x14519c830 / 0x145199370]

// Physics context passed to the pre-step: [ctx+0x10] = veh_data; [veh_data+0x2a8] = tx, [veh_data+0x2a0] = eng
// [observed 0x14519b494, 0x14519b4a3 (pinned below)]
inline constexpr std::uint32_t kCtxVehData = 0x10;
inline constexpr std::uint32_t kVehDataTx = 0x2a8;
inline constexpr std::uint32_t kVehDataEng = 0x2a0;

inline constexpr std::uint32_t kMaxGears = 16;   // plausibility bound for tx+0xd4 (no larger count seen; unverified)

// ---------------------------------------------------------------- hook sites
// Each is found by its signature over the executable sections (exactly one match), must sit at its RVA, and must
// start with the pinned prologue (copied byte-exact from the file). Prototypes are from register and stack use in
// the disassembly of the function AND its call site; Ghidra's signatures drop arguments (04 §9.11) and are not used.
struct Site {
    const char* name;
    std::uint32_t rva;
    const char* signature;
    std::uint8_t prologue_len;
    std::uint8_t prologue[24];
};

// 0x14519b420 drivetrain pre-step (throttle shaping, clutch, engine pre-integration). Called once per substep from
// 0x14026fa7a (physical path) and 0x145190ac6 (inactive/dummy path) [observed; only direct callers, no data refs].
//   void(ctx* rcx, float input xmm1, float brake xmm2, u32 flag r9d, u8 [rsp+0x28], float [rsp+0x30],
//        u8 [rsp+0x38], u8 [rsp+0x40], float dt [rsp+0x48])  -- entry-relative; read at [rsp+0x1b0..0x1d0] after
//   8 pushes + sub 0x148. rdx is never read. Return value unused by both callers. Single ret 0x14519bb99.
inline constexpr Site kPrestep = {
    "drivetrain.prestep", 0x519b420,
    "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC 48 01 00 00 C5 78 29 BC 24 30 01 00 00 C5 78 29 B4 24 20 01 00 00 "
    "C5 78 29 AC 24 10 01 00 00 C5 78 29 A4 24 00 01 00 00 C5 78 29 9C 24 F0 00 00 00 C5 78 29 94 24 E0 00 00 00 "
    "C5 78 29 8C 24 D0 00 00 00 C5 78 29 84 24 C0 00 00 00 C5 F8 29 BC 24 B0 00 00 00 C5 F8 29 B4 24 A0 00 00 00 "
    "48 8B 41 08 48 89 CE 48 8B 49 10 44 89 CF C5 78 28 F2",
    19, { 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x48, 0x01, 0x00, 0x00 } };

// 0x14519da80 throttle shaping. Only caller 0x14519b73e (in the pre-step). The pre-step reloads the throttle from the
// slot after the call (0x14519b74d vmovss xmm9,[r15]; pinned), so a post-hook that rewrites *rdx feeds the clutch,
// eng+0x30 and the engine torque of the same substep.
//   void(tx* rcx, float* throttle rdx, float brake xmm2, u8 flag r9b, float omega [rsp+0x28], float vehOmegaAtEngine
//        [rsp+0x30], u8 airborne [rsp+0x38], float omegaNorm [rsp+0x40], float dt [rsp+0x48]); single ret 0x14519dcad.
inline constexpr Site kThrottle = {
    "drivetrain.throttle", 0x519da80,
    "41 56 56 57 55 53 48 83 EC 50 C5 78 29 44 24 40 C5 F8 29 7C 24 30 C5 F8 29 74 24 20 8B 81 E4 00 00 00 "
    "44 89 CB C5 F8 28 F2 48 89 D6 48 89 CF 39 81 C4 00 00 00 0F 8E",
    16, { 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x50, 0xC5, 0x78, 0x29, 0x44, 0x24, 0x40 } };

// 0x14519c6a0 clutch stick/slip test. Only reached by the tail jump at 0x14519c615 that ends every path of the clutch
// function 0x14519c470 (pinned), before tx+0x6c is computed from tx+0x58 (04 §4.4).
//   void(tx* rcx, float xmm1 (passed on to 0x14519c700), float xmm2, float xmm3, float [rsp+0x28]); the caller of
//   0x14519c470 does not read rax/xmm0 afterwards (0x14519b798 mov rcx,rsi).
inline constexpr Site kClutch = {
    "drivetrain.clutch", 0x519c6a0,
    "56 48 83 EC 40 C5 F8 29 7C 24 30 C5 F8 29 74 24 20 8B 41 50 48 89 CE FF C8 83 F8 01 77 34",
    17, { 0x56, 0x48, 0x83, 0xEC, 0x40, 0xC5, 0xF8, 0x29, 0x7C, 0x24, 0x30, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20 } };

// 0x14519b080 instant upshift (04 §6: writes c4 = cc = next directly at 0x14519b3d6/0x14519b3dd, pinned). Only caller
// 0x145199df6 in the gearbox, which tests al and skips the clamp when it is 1.
//   bool(tx* rcx, float xmm1, float xmm2, float xmm3, float [rsp+0x28], u8 [rsp+0x30]) -> al.
// Returning 0 without calling it equals its own "gate closed" path (0x14519b0f4: xor eax,eax; no stores).
// The 13 wildcards after `8B 0D` cover a rip operand and the gs:[0x58] load the host rewrites (G-091).
inline constexpr Site kUpshift = {
    "drivetrain.instant_upshift", 0x519b080,
    "41 57 41 56 56 57 53 48 83 EC 50 C5 78 29 44 24 40 C5 F8 29 7C 24 30 C5 F8 29 74 24 20 48 89 CE 8B 0D "
    "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? C5 78 28 C3 C5 F8 28 FA C5 F8 28 F1 8B 05",
    17, { 0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x50, 0xC5, 0x78, 0x29, 0x44, 0x24, 0x40 } };

// Component accessors (read, never called): decoded for the three globals above.
inline constexpr Site kAccessorTx = {
    "vehicle.component.col10", 0x5056860,
    "89 C8 25 00 00 3E 00 3D 00 00 04 00 75 3A 81 E1 FF FF 01 00 0F AF 0D ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 83 C1 10 0F B7 04 48 "
    "48 3D FF FF 00 00 74 17 48 8B 0D ?? ?? ?? ?? 48 0F AF 81 08 01 00 00 48 03 81 00 01 00 00 C3",
    0, {} };
inline constexpr Site kAccessorEngine = {
    "vehicle.component.col12", 0x50572a0,
    "89 C8 25 00 00 3E 00 3D 00 00 04 00 75 3A 81 E1 FF FF 01 00 0F AF 0D ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 83 C1 12 0F B7 04 48 "
    "48 3D FF FF 00 00 74 17 48 8B 0D ?? ?? ?? ?? 48 0F AF 81 28 01 00 00 48 03 81 20 01 00 00 C3",
    0, {} };
inline constexpr std::uint32_t kAccRowStrideRip = 0x17;   // offset of the rel32 of `imul ecx,[rip+x]` (insn end +0x1b)
inline constexpr std::uint32_t kAccIndexRip = 0x1e;       // `mov rax,[rip+x]` rel32 (insn end +0x22)
inline constexpr std::uint32_t kAccTableRip = 0x34;       // `mov rcx,[rip+x]` rel32 (insn end +0x38)

// ---------------------------------------------------------------- pins (absolute RVAs, checked before any patch)
// A pin is a byte sequence the hooks' assumptions rest on. `rel_off` >= 0: a rel32 at that offset inside the pin must
// land on the named site (rel_to: 0 none, 1 prestep, 2 throttle, 3 clutch, 4 upshift, 5 the clutch function).
struct Pin {
    const char* what;
    std::uint32_t rva;
    std::uint8_t len;
    std::int8_t rel_off;
    std::uint8_t rel_to;
    std::uint8_t bytes[40];
};
inline constexpr std::uint8_t kToNone = 0, kToPrestep = 1, kToThrottle = 2, kToClutch = 3, kToUpshift = 4, kToClutchFn = 5;
inline constexpr std::uint32_t kRvaClutchFn = 0x519c470;   // 0x14519c470 (contains the tail jump; not hooked)

inline constexpr Pin kPins[] = {
    { "physics step calls the pre-step (0x14026fa7a)", 0x26fa7a, 5, 1, kToPrestep, { 0xE8, 0xA1, 0xB9, 0xF2, 0x04 } },
    { "inactive path calls the pre-step (0x145190ac6)", 0x5190ac6, 5, 1, kToPrestep, { 0xE8, 0x55, 0xA9, 0x00, 0x00 } },
    { "pre-step: tx = [veh+0x2a8], eng = [veh+0x2a0] (0x14519b4a3)", 0x519b4a3, 14, -1, kToNone,
      { 0x4C, 0x8B, 0xB1, 0xA8, 0x02, 0x00, 0x00, 0x48, 0x8B, 0x99, 0xA0, 0x02, 0x00, 0x00 } },
    { "pre-step: dt = 9th argument (0x14519b551)", 0x519b551, 9, -1, kToNone,
      { 0xC5, 0x7A, 0x10, 0xBC, 0x24, 0xD0, 0x01, 0x00, 0x00 } },
    { "pre-step: omega = eng+0x34 (0x14519b6b9)", 0x519b6b9, 5, -1, kToNone, { 0xC5, 0x7A, 0x10, 0x63, 0x34 } },
    { "pre-step: omega is the throttle call's 5th argument (0x14519b722)", 0x519b722, 6, -1, kToNone,
      { 0xC5, 0x7A, 0x11, 0x64, 0x24, 0x20 } },
    { "pre-step: call throttle, then reload the throttle slot [r15] (0x14519b73e)", 0x519b73e, 20, 1, kToThrottle,
      { 0xE8, 0x3D, 0x23, 0x00, 0x00, 0xC5, 0xFA, 0x10, 0x4B, 0x70, 0xC5, 0xFA, 0x10, 0x53, 0x74, 0xC4, 0x41, 0x7A, 0x10, 0x0F } },
    { "pre-step: call the clutch function (0x14519b793)", 0x519b793, 5, 1, kToClutchFn, { 0xE8, 0xD8, 0x0C, 0x00, 0x00 } },
    { "clutch function: tail jump to the stick/slip test (0x14519c609)", 0x519c609, 17, 13, kToClutch,
      { 0x48, 0x89, 0xF1, 0x48, 0x81, 0xC4, 0xE8, 0x00, 0x00, 0x00, 0x5B, 0x5E, 0xE9, 0x86, 0x00, 0x00, 0x00 } },
    { "gearbox: call instant upshift; test al,al; jne (0x145199df6)", 0x5199df6, 9, 1, kToUpshift,
      { 0xE8, 0x85, 0x12, 0x00, 0x00, 0x84, 0xC0, 0x0F, 0x85 } },
    { "gearbox: clamp cc into [tx+0xdc, tx+0xd8] (0x14519a547)", 0x519a547, 34, -1, kToNone,
      { 0x8B, 0x96, 0xD8, 0x00, 0x00, 0x00, 0x8B, 0x86, 0xDC, 0x00, 0x00, 0x00, 0xC5, 0xE8, 0x57, 0xD2, 0x39, 0xD1,
        0x0F, 0x4C, 0xD1, 0x39, 0xC1, 0x89, 0xF9, 0x0F, 0x4C, 0xD0, 0x89, 0x96, 0xCC, 0x00, 0x00, 0x00 } },
    { "gearbox: shift timer tx+0x70 read (0x14519a832)", 0x519a832, 5, -1, kToNone, { 0xC5, 0xFA, 0x10, 0x46, 0x70 } },
    { "gearbox: timer >= delay -> engage (0x14519a84c)", 0x519a84c, 12, -1, kToNone,
      { 0xC4, 0xC1, 0x78, 0x2E, 0x84, 0x96, 0x84, 0x00, 0x00, 0x00, 0x0F, 0x83 } },
    { "gearbox: engage c4 = cc (0x14519ae57)", 0x519ae57, 12, -1, kToNone,
      { 0xC5, 0xF8, 0x57, 0xC0, 0x89, 0xCF, 0x89, 0x8E, 0xC4, 0x00, 0x00, 0x00 } },
    { "instant upshift writes c4 and cc (0x14519b3d6)", 0x519b3d6, 14, -1, kToNone,
      { 0x44, 0x89, 0xB6, 0xC4, 0x00, 0x00, 0x00, 0x44, 0x89, 0xB6, 0xCC, 0x00, 0x00, 0x00 } },
};

// Value written to tx+0x70 to end a shift now: any value >= the configured delay engages on the gearbox's next pass
// (0x14519a84c jae -> 0x14519ae57), which then zeroes the timer (0x14519a860 with xmm0 = 0).
inline constexpr float kShiftEngageNow = 10000.0f;
inline constexpr float kRadPerSecToRpm = 9.549296586f;   // 60 / 2pi; the game's own factor at 0x14615d520 is 9.549296

} // namespace g6rt::build::dt
