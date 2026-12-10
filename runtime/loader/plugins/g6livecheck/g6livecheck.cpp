// g6livecheck.dll: unattended live checks of the runtime in the game (gap.md G-003, G-010, G-021, G-095, G-122,
// G-125, G-131, G-133, G-134). One script; its tick runs the checks in order on the script fiber, with script_wait
// between steps, and logs one line per result:
//
//     LC <check> PASS|FAIL|INFO|SKIP <details>
//
// so one grep of gta6mod_runtime.log gives the run's answers. It needs no input: it waits until PLAYER_PED_ID gives a
// ped with plausible coordinates (the opening cutscene's world is enough), then runs. Nothing here writes game state
// except two opt-in steps of plugins\g6livecheck.ini (both 0 by default):
//   [livecheck] settings_change=1  sets one value of the settings demo package (as the Mods menu would) and saves it;
//   [livecheck] ui_launch=1        launches and closes the phone (needs [ui_apps] calls=1 in gta6mod_runtime.ini).
// Screenshots: when the host captures frames (LarpCity LARP_CAPTURE=<folder>), the plugin asks for one by creating a
// file named "now" there (the host's own on-demand capture), at each step that has something to look at, and every
// capture_every_s seconds up to capture_count times.
#include "gta6mod/gta6mod.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "../common/g6_module_path.hpp"

namespace {

// Natives (sdk/include/gta6mod/natives.h; signature in quotes).
constexpr std::uint64_t kPlayerPedId = 0x096275889B8E0EE0ull;        // PLAYER_PED_ID_0EE0 ">e"
constexpr std::uint64_t kGetEntityCoords = 0xA86D5F069399F44Dull;    // GET_ENTITY_COORDS_F44D "ebb>w"
constexpr std::uint64_t kGetEntityHeading = 0xC230DD956E2F5507ull;   // GET_ENTITY_HEADING_5507 "e>f"
constexpr std::uint64_t kGetEntityHealth = 0x82368787EA73C0F7ull;    // GET_ENTITY_HEALTH_C0F7 "e>i"
constexpr std::uint64_t kGetGameTimer = 0x4F67E8ECA7D3F667ull;       // GET_GAME_TIMER_F667 ">i"
constexpr std::uint64_t kGetFrameCount = 0x77DFA958FCF100C1ull;      // GET_FRAME_COUNT ">i"
constexpr std::uint64_t kGetEntityModel = 0xDA76A9F39210D365ull;     // GET_ENTITY_MODEL "e>m"
constexpr std::uint64_t kGetModelDimensions = 0xDCB8DDD5D054A7E7ull; // GET_MODEL_DIMENSIONS "mVV>n"
constexpr std::uint64_t kIsModelValid = 0x392C8D8E07B70EFCull;       // IS_MODEL_VALID "m>b"
constexpr std::uint64_t kIsModelInCdimage = 0xD6F3B6D7716CFF8Eull;   // IS_MODEL_IN_CDIMAGE "m>b"
constexpr std::uint64_t kIsModelAVehicle = 0x354F62672DE7DB0Aull;    // IS_MODEL_A_VEHICLE "m>b"
constexpr std::uint64_t kPlayersLastVehicle = 0x2F96E7720B0B19EAull; // GET_PLAYERS_LAST_VEHICLE ">e"
constexpr std::uint64_t kClosestNodeHeading = 0x23CFFD4CCB243354ull; // GET_CLOSEST_VEHICLE_NODE_WITH_HEADING "wVFiff>b"
constexpr std::uint64_t kIsPedInAnyVehicle = 0x997ABD671D25CA0Bull;  // IS_PED_IN_ANY_VEHICLE "ebqq>b"
constexpr std::uint64_t kIsEntityAVehicle = 0xC3D96AF45FCCEC4Cull;   // IS_ENTITY_A_VEHICLE "e>b"

constexpr float kMaxAbsCoord = 100000.0f;

struct Config {
    int settings_change = 0;
    int ui_launch = 0;
    int capture_every_s = 20;
    int capture_count = 10;
    int watch_s = 240;           // how long the periodic part logs after the checks
    int settle_s = 20;           // game seconds between the reads and the first picture
    char ui_entry[64] = {};      // [livecheck] ui_entry: flow entry name for the launch (joaat), "" = default (0)
};

const g6_host_api* g_api = nullptr;
g6_script_id g_script = 0;
Config g_cfg;
std::wstring g_capture_dir;      // LARP_CAPTURE, "" when the host does not capture
int g_captures = 0;

// periodic state (tick)
std::uint64_t g_ticks = 0;
DWORD g_last_os_thread = 0;
std::uint32_t g_os_thread_changes = 0;
std::uint64_t g_window_start_ms = 0;
std::uint64_t g_window_ticks = 0;
std::uint64_t g_first_ms = 0;
bool g_sequence_done = false;
bool g_in_sequence = false;

void logf(g6_log_level lvl, const char* fmt, ...) {
    char buf[900];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_api) g_api->log(lvl, "livecheck", buf);
}
void LC(const char* kind, const char* check, const char* fmt, ...) {
    char body[800];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);
    logf(G6_LOG_INFO, "LC %s %s %s", check, kind, body);
}

std::uint64_t now_ms() { return g_api->game_time_ms ? g_api->game_time_ms() : 0; }

void capture(const char* why) {
    if (g_capture_dir.empty() || g_captures >= 64) return;
    const std::wstring f = g_capture_dir + L"\\now";
    HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        logf(G6_LOG_WARN, "capture '%s': cannot create the 'now' file (%lu)", why, GetLastError());
        return;
    }
    CloseHandle(h);
    ++g_captures;
    LC("INFO", "capture", "#%d asked at game time %llu ms: %s", g_captures, static_cast<unsigned long long>(now_ms()), why);
}

const char* st(g6_status s) {
    switch (s) {
    case G6_OK: return "ok";
    case G6_E_INVALID_ARG: return "invalid arg";
    case G6_E_UNKNOWN_NATIVE: return "unknown native";
    case G6_E_UNVERIFIED_NATIVE: return "unverified native";
    case G6_E_NOT_ON_SCRIPT_THREAD: return "not on script thread";
    case G6_E_ONLINE_SESSION: return "guard closed";
    case G6_E_NOT_IMPLEMENTED: return "not implemented";
    case G6_E_NOT_FOUND: return "not found";
    case G6_E_BAD_DATA: return "bad data";
    case G6_E_IO: return "io";
    case G6_E_INTERNAL: return "internal (fault)";
    default: return "error";
    }
}

// --- native helpers ---------------------------------------------------------------------------------------------
g6_status call(std::uint64_t hash, g6_native_call& c) {
    c.size = sizeof c;
    return g_api->native_invoke_hash(hash, &c);
}
g6_vec3 unpack(std::uint64_t lo, std::uint64_t hi) {
    g6_vec3 v;
    const std::uint32_t x = static_cast<std::uint32_t>(lo), y = static_cast<std::uint32_t>(lo >> 32),
                        z = static_cast<std::uint32_t>(hi);
    std::memcpy(&v.x, &x, 4);
    std::memcpy(&v.y, &y, 4);
    std::memcpy(&v.z, &z, 4);
    return v;
}
bool plausible(const g6_vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) < kMaxAbsCoord &&
           std::fabs(v.y) < kMaxAbsCoord && std::fabs(v.z) < kMaxAbsCoord && !(v.x == 0 && v.y == 0 && v.z == 0);
}
g6_status player_ped(g6_entity& e) {
    g6_native_call c{};
    const g6_status s = call(kPlayerPedId, c);
    e = { c.ret[0], c.ret[1] };
    return s;
}
g6_status coords(const g6_entity& e, g6_vec3& v) {
    g6_native_call c{};
    c.args[c.argc++] = e.lo;
    c.args[c.argc++] = e.hi;
    c.args[c.argc++] = g6_arg_bool(1);  // alive
    c.args[c.argc++] = g6_arg_bool(0);  // realCoords
    const g6_status s = call(kGetEntityCoords, c);
    v = unpack(c.ret[0], c.ret[1]);
    return s;
}
std::int32_t int0(std::uint64_t hash, g6_status* s = nullptr) {
    g6_native_call c{};
    const g6_status r = call(hash, c);
    if (s) *s = r;
    return static_cast<std::int32_t>(c.ret[0]);
}
int model_bool(std::uint64_t hash, std::uint64_t key, g6_status* s) {
    g6_native_call c{};
    c.args[c.argc++] = g6_arg_u64(key);
    *s = call(hash, c);
    return static_cast<int>(c.ret[0] & 0xFF);
}
std::uint64_t entity_model(const g6_entity& e, g6_status* s) {
    g6_native_call c{};
    c.args[c.argc++] = e.lo;
    c.args[c.argc++] = e.hi;
    *s = call(kGetEntityModel, c);
    return c.ret[0];
}
int entity_bool(std::uint64_t hash, const g6_entity& e, g6_status* s) {
    g6_native_call c{};
    c.args[c.argc++] = e.lo;
    c.args[c.argc++] = e.hi;
    *s = call(hash, c);
    return static_cast<int>(c.ret[0] & 0xFF);
}

void wait_ms(std::uint32_t ms) { g_api->script_wait(ms); }

// --- checks -------------------------------------------------------------------------------------------------------
g6_entity g_ped{};
g6_vec3 g_ped_pos{};

// Waits until the player ped exists with plausible coordinates. Logs the first answers so a run that never gets there
// still says why.
void wait_for_player() {
    std::uint64_t start = now_ms();
    int logged = 0;
    for (;;) {
        g6_entity e{};
        const g6_status s = player_ped(e);
        g6_vec3 v{};
        const g6_status sc = (s == G6_OK && e.lo) ? coords(e, v) : s;
        if (s == G6_OK && e.lo && sc == G6_OK && plausible(v)) {
            g_ped = e;
            g_ped_pos = v;
            LC("INFO", "player", "ped ready after %llu ms of waiting: handle lo 0x%016llx hi 0x%016llx at (%.3f, %.3f, %.3f)",
               static_cast<unsigned long long>(now_ms() - start), static_cast<unsigned long long>(e.lo),
               static_cast<unsigned long long>(e.hi), v.x, v.y, v.z);
            return;
        }
        if (logged < 5) {
            ++logged;
            LC("INFO", "player", "not ready: PLAYER_PED_ID %s lo 0x%016llx hi 0x%016llx, coords %s (%.3f, %.3f, %.3f)", st(s),
               static_cast<unsigned long long>(e.lo), static_cast<unsigned long long>(e.hi), st(sc), v.x, v.y, v.z);
        }
        wait_ms(1000);
    }
}

// G-003, G-002 basics: the player handle, coordinates, heading, health, the clocks, three samples 1 s apart.
void check_basics() {
    g6_entity first{};
    bool stable = true;
    for (int i = 0; i < 3; ++i) {
        g6_entity e{};
        const g6_status s = player_ped(e);
        g6_vec3 v{};
        const g6_status sc = coords(e, v);
        g6_native_call ch{};
        ch.args[ch.argc++] = e.lo;
        ch.args[ch.argc++] = e.hi;
        const g6_status sh = call(kGetEntityHeading, ch);
        float heading;
        const std::uint32_t hb = static_cast<std::uint32_t>(ch.ret[0]);
        std::memcpy(&heading, &hb, 4);
        g6_native_call cl{};
        cl.args[cl.argc++] = e.lo;
        cl.args[cl.argc++] = e.hi;
        const g6_status sl = call(kGetEntityHealth, cl);
        g6_status st1, st2;
        const std::int32_t timer = int0(kGetGameTimer, &st1);
        const std::int32_t frames = int0(kGetFrameCount, &st2);
        LC("INFO", "natives", "sample %d: PLAYER_PED_ID %s lo 0x%016llx hi 0x%016llx; GET_ENTITY_COORDS %s (%.3f, %.3f, %.3f) "
           "; heading %s %.3f; health %s %d; GET_GAME_TIMER %s %d; GET_FRAME_COUNT %s %d; "
           "host game_time_ms %llu; os thread %lu", i, st(s), static_cast<unsigned long long>(e.lo),
           static_cast<unsigned long long>(e.hi), st(sc), v.x, v.y, v.z, st(sh), heading, st(sl),
           static_cast<std::int32_t>(cl.ret[0]), st(st1), timer, st(st2), frames,
           static_cast<unsigned long long>(now_ms()), GetCurrentThreadId());
        if (i == 0) first = e;
        else if (e.lo != first.lo || e.hi != first.hi) stable = false;
        wait_ms(1000);
    }
    if (first.lo && stable) LC("PASS", "G-003", "player handle stable over 3 samples 1 s apart: lo 0x%016llx hi 0x%016llx",
                               static_cast<unsigned long long>(first.lo), static_cast<unsigned long long>(first.hi));
    else LC("FAIL", "G-003", "player handle not stable or zero");
}

// G-010: script_wait resumes after the asked game time, on the same fiber.
void check_wait() {
    const std::uint32_t asks[] = { 0, 100, 1000, 3000 };
    int pass = 0;
    for (std::uint32_t ms : asks) {
        g6_status s1, s2, s3, s4;
        const std::int32_t t0 = int0(kGetGameTimer, &s1), f0 = int0(kGetFrameCount, &s2);
        const std::uint64_t h0 = now_ms();
        const DWORD th0 = GetCurrentThreadId();
        const void* fib0 = GetCurrentFiber();
        const LARGE_INTEGER q0 = [] { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q; }();
        const g6_status ws = g_api->script_wait(ms);
        const LARGE_INTEGER q1 = [] { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q; }();
        LARGE_INTEGER fq;
        QueryPerformanceFrequency(&fq);
        const std::int32_t t1 = int0(kGetGameTimer, &s3), f1 = int0(kGetFrameCount, &s4);
        const std::uint64_t h1 = now_ms();
        const double wall = static_cast<double>(q1.QuadPart - q0.QuadPart) * 1000.0 / static_cast<double>(fq.QuadPart);
        const std::int32_t dt = t1 - t0;
        const bool ok = ws == G6_OK && s1 == G6_OK && s3 == G6_OK && dt >= static_cast<std::int32_t>(ms) &&
                        dt < static_cast<std::int32_t>(ms) + 1000 && (ms == 0 || f1 > f0) && GetCurrentFiber() == fib0;
        pass += ok;
        LC(ok ? "PASS" : "FAIL", "G-010", "script_wait(%u) -> %s: GET_GAME_TIMER %d -> %d (+%d ms), frames %d -> %d (+%d), "
           "host clock +%llu ms, wall %.1f ms, os thread %lu -> %lu, same fiber %d", ms, st(ws), t0, t1, dt, f0, f1, f1 - f0,
           static_cast<unsigned long long>(h1 - h0), wall, th0, GetCurrentThreadId(), GetCurrentFiber() == fib0 ? 1 : 0);
    }
    LC(pass == 4 ? "PASS" : "FAIL", "G-010", "summary: %d of 4 waits resumed within [ms, ms+1000) of game time", pass);
}

struct Named { const char* name; };
const char* const kModelNames[] = { "enduro", "adder", "apc", "brigade", "rhino", "ridgway", "transgressor", "nimbe",
                                    "ragno", "zentorno", "player_zero" };

// G-131: 64-bit model keys reach the model natives.
void check_models() {
    for (const char* n : kModelNames) {
        const std::uint64_t k = g6_model_key(n);
        g6_status a, b, c;
        const int valid = model_bool(kIsModelValid, k, &a);
        const int cd = model_bool(kIsModelInCdimage, k, &b);
        const int veh = model_bool(kIsModelAVehicle, k, &c);
        // the low 32 bits alone (what a joaat-era caller would pass): must not be valid
        g6_status a32;
        const int valid32 = model_bool(kIsModelValid, k & 0xFFFFFFFFull, &a32);
        LC("INFO", "G-131", "model '%s' key 0x%016llX: IS_MODEL_VALID %s %d, IS_MODEL_IN_CDIMAGE %s %d, IS_MODEL_A_VEHICLE "
           "%s %d; low 32 bits only: IS_MODEL_VALID %s %d", n, static_cast<unsigned long long>(k), st(a), valid, st(b), cd,
           st(c), veh, st(a32), valid32);
        if (std::strcmp(n, "enduro") == 0)
            LC(valid == 1 && cd == 1 ? "PASS" : "FAIL", "G-131", "enduro (0x%016llX) valid %d in cdimage %d (expected 1 1)",
               static_cast<unsigned long long>(k), valid, cd);
        if (std::strcmp(n, "adder") == 0)
            LC(valid == 0 && cd == 0 ? "PASS" : "FAIL", "G-131", "adder (0x%016llX) valid %d in cdimage %d (expected 0 0)",
               static_cast<unsigned long long>(k), valid, cd);
    }
}

bool vec_plausible_small(const g6_vec3_packed& v, float lim) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) < lim && std::fabs(v.y) < lim &&
           std::fabs(v.z) < lim;
}

// G-021: Vector3* out-params receive one 16-byte {x,y,z,w}; the buffers are aligned and pre-filled with a pattern so
// a write of another shape shows in the raw words.
void dump_vec(const char* what, const g6_vec3_packed& v) {
    std::uint32_t w[4];
    std::memcpy(w, &v, 16);
    LC("INFO", "G-021", "%s: (%.4f, %.4f, %.4f, w %.4f) raw %08X %08X %08X %08X", what, v.x, v.y, v.z, v.w, w[0], w[1], w[2],
       w[3]);
}
struct alignas(16) Guarded {
    g6_vec3_packed v;
    std::uint32_t after[4];  // must stay at the pattern: a GTA V scrVector (24 bytes) would run into it
};
void fill(Guarded& g) { std::memset(&g, 0xCD, sizeof g); }
bool guard_ok(const Guarded& g) {
    for (std::uint32_t x : g.after)
        if (x != 0xCDCDCDCDu) return false;
    return true;
}

void check_vec3_out() {
    g6_status s;
    const std::uint64_t pm = entity_model(g_ped, &s);
    LC("INFO", "G-131", "GET_ENTITY_MODEL(player ped) %s -> 0x%016llX", st(s), static_cast<unsigned long long>(pm));
    Guarded mn, mx;
    fill(mn);
    fill(mx);
    g6_native_call c{};
    c.args[c.argc++] = g6_arg_u64(pm);
    c.args[c.argc++] = g6_arg_ptr(&mn.v);
    c.args[c.argc++] = g6_arg_ptr(&mx.v);
    const g6_status sd = call(kGetModelDimensions, c);
    dump_vec("GET_MODEL_DIMENSIONS(player model) min", mn.v);
    dump_vec("GET_MODEL_DIMENSIONS(player model) max", mx.v);
    const bool ok = sd == G6_OK && guard_ok(mn) && guard_ok(mx) && vec_plausible_small(mn.v, 5) && vec_plausible_small(mx.v, 5) &&
                    mn.v.x < mx.v.x && mn.v.y < mx.v.y && mn.v.z < mx.v.z && mx.v.z - mn.v.z > 1.0f && mx.v.z - mn.v.z < 3.0f;
    LC(ok ? "PASS" : "FAIL", "G-021", "GET_MODEL_DIMENSIONS %s: ped box %s (min < max on all axes, height 1-3 m, nothing written "
       "past 16 bytes: %d %d)", st(sd), ok ? "plausible" : "NOT plausible", guard_ok(mn) ? 1 : 0, guard_ok(mx) ? 1 : 0);

    // a second shape: the vehicle node out-param plus a float out-param
    Guarded node;
    fill(node);
    alignas(16) float heading[4] = { -1234.5f, -1234.5f, -1234.5f, -1234.5f };
    g6_native_call n{};
    n.args[n.argc++] = g6_arg_vec3_lo(g_ped_pos);
    n.args[n.argc++] = g6_arg_vec3_hi(g_ped_pos);
    n.args[n.argc++] = g6_arg_ptr(&node.v);
    n.args[n.argc++] = g6_arg_ptr(heading);
    n.args[n.argc++] = g6_arg_int(1);
    n.args[n.argc++] = g6_arg_float(3.0f);
    n.args[n.argc++] = g6_arg_float(0.0f);
    const g6_status sn = call(kClosestNodeHeading, n);
    dump_vec("GET_CLOSEST_VEHICLE_NODE_WITH_HEADING out position", node.v);
    const float dx = node.v.x - g_ped_pos.x, dy = node.v.y - g_ped_pos.y, dz = node.v.z - g_ped_pos.z;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    LC("INFO", "G-021", "GET_CLOSEST_VEHICLE_NODE_WITH_HEADING %s -> %d; node %.1f m from the player, heading %.3f (float "
       "after it %.1f), nothing past 16 bytes: %d", st(sn), static_cast<int>(n.ret[0] & 0xFF), dist, heading[0], heading[1],
       guard_ok(node) ? 1 : 0);
}

// G-131 / G-003: a second entity (vehicle) for the model key and the handle halves.
g6_entity g_vehicle{};
void check_vehicle() {
    g6_native_call c{};
    const g6_status s = call(kPlayersLastVehicle, c);
    const g6_entity last{ c.ret[0], c.ret[1] };
    LC("INFO", "vehicle", "GET_PLAYERS_LAST_VEHICLE %s lo 0x%016llx hi 0x%016llx", st(s), static_cast<unsigned long long>(last.lo),
       static_cast<unsigned long long>(last.hi));
    // GET_CLOSEST_VEHICLE is not called: it faulted inside the game in live runs lc1 (flags 70, radius 300) and lc2
    // (g6probe: flags 0, radius 50), and the game's scripts stopped after the fault (gap.md G-185).
    for (const g6_entity* e : { &last }) {
        if (!e->lo) continue;
        g6_status a, b, cc;
        const int isveh = entity_bool(kIsEntityAVehicle, *e, &a);
        const std::uint64_t key = entity_model(*e, &b);
        g6_vec3 p{};
        cc = coords(*e, p);
        g6_status m1, m2;
        const int valid = model_bool(kIsModelValid, key, &m1);
        const int isvm = model_bool(kIsModelAVehicle, key, &m2);
        const char* name = nullptr;
        for (const char* n : kModelNames)
            if (g6_model_key(n) == key) name = n;
        LC("INFO", "G-131", "entity lo 0x%016llx hi 0x%016llx: IS_ENTITY_A_VEHICLE %s %d, GET_ENTITY_MODEL %s 0x%016llX (%s), "
           "IS_MODEL_VALID(that key) %d, IS_MODEL_A_VEHICLE %d, at (%.2f, %.2f, %.2f) %s", static_cast<unsigned long long>(e->lo),
           static_cast<unsigned long long>(e->hi), st(a), isveh, st(b), static_cast<unsigned long long>(key),
           name ? name : "not in the plugin's name list", valid, isvm, p.x, p.y, p.z, st(cc));
        if (!g_vehicle.lo && isveh) g_vehicle = *e;
    }
    g6_status si;
    const int in = [&] {
        g6_native_call q{};
        q.args[q.argc++] = g_ped.lo;
        q.args[q.argc++] = g_ped.hi;
        q.args[q.argc++] = g6_arg_bool(0);
        q.args[q.argc++] = 0;
        q.args[q.argc++] = 0;
        si = call(kIsPedInAnyVehicle, q);
        return static_cast<int>(q.ret[0] & 0xFF);
    }();
    LC("INFO", "vehicle", "IS_PED_IN_ANY_VEHICLE(player) %s %d", st(si), in);
}

// G-133: the read-only inventory table.
void log_money(const g6_inventory_api* inv, std::uint32_t id, const char* tag) {
    g6_money m{};
    m.size = sizeof m;
    const g6_status s = inv->money_read(id, &m);
    LC("INFO", "G-133", "%s money_read(0x%08X) %s: inventory 0x%08X special %d cash %lld stash %lld 545AA73A %lld 3CC9BCDC %lld "
       "060676CB %lld total %lld", tag, id, st(s), m.inventory_id, m.special, static_cast<long long>(m.cash),
       static_cast<long long>(m.stash), static_cast<long long>(m.unnamed_545aa73a), static_cast<long long>(m.unnamed_3cc9bcdc),
       static_cast<long long>(m.unnamed_060676cb), static_cast<long long>(m.total));
}
void inv_status(const g6_inventory_api* inv, const char* tag) {
    g6_inventory_status is{};
    is.size = sizeof is;
    const g6_status s = inv->status(&is);
    LC("INFO", "G-133", "%s status %s: available %u money_ok %u garage_ok %u natives_ok %u calls %llu faults %llu reason '%s'", tag,
       st(s), is.available, is.money_ok, is.garage_ok, is.natives_ok, static_cast<unsigned long long>(is.calls),
       static_cast<unsigned long long>(is.faults), is.reason);
}
void check_inventory() {
    const g6_inventory_api* inv = g6_inventory_get(g_api);
    if (!inv) {
        LC("FAIL", "G-133", "no inventory table (runtime older than API 0.9?)");
        return;
    }
    inv_status(inv, "start");
    std::uint32_t local = 0, fromped = 0;
    const g6_status a = inv->local_player(&local);
    const g6_status b = inv->from_ped(&g_ped, &fromped);
    const g6_status c = inv->from_id(local);
    const g6_status d = inv->from_id(G6_INV_LOCAL_PLAYER);
    LC(a == G6_OK && b == G6_OK && local == fromped && c == G6_OK ? "PASS" : "FAIL", "G-133",
       "check 3: local_player %s 0x%08X, from_ped(player) %s 0x%08X, from_id(local) %s, from_id(0) %s", st(a), local, st(b),
       fromped, st(c), st(d));
    for (std::uint32_t id = 0xC0000001u; id <= 0xC0000008u; ++id) {
        const g6_status e = inv->from_id(id);
        if (e == G6_OK) log_money(inv, id, "per-character");
        else LC("INFO", "G-133", "check 4: from_id(0x%08X) %s", id, st(e));
    }
    log_money(inv, G6_INV_LOCAL_PLAYER, "local");
    std::int64_t cash = 0;
    const g6_status mg = inv->money_get(G6_INV_LOCAL_PLAYER, G6_SLOT_CASH, &cash);
    LC("INFO", "G-133", "money_get(local, CASH) %s %lld", st(mg), static_cast<long long>(cash));
    g6_owned_vehicle cars[32];
    std::memset(cars, 0, sizeof cars);
    std::uint32_t found = 0;
    const g6_status ov = inv->owned_vehicles(cars, 32, &found);
    LC("INFO", "G-133", "check 5: owned_vehicles %s found %u", st(ov), found);
    for (std::uint32_t i = 0; i < found && i < 32; ++i)
        LC("INFO", "G-133", "  car %u: guid %016llx:%016llx item 0x%08X slot 0x%08X vehicle_id %u estate 0x%X car_slot 0x%X flags 0x%X", i,
           static_cast<unsigned long long>(cars[i].guid_hi), static_cast<unsigned long long>(cars[i].guid_lo), cars[i].item_id,
           cars[i].slot, cars[i].vehicle_id, cars[i].estate_id, cars[i].car_slot, cars[i].flags);
    if (g_vehicle.lo) {
        std::uint32_t vid = 0;
        const g6_status vi = inv->vehicle_id_of(&g_vehicle, &vid);
        g6_owned_vehicle rec{};
        const g6_status rs = inv->record_of(&g_vehicle, &rec);
        std::int32_t can = -1, reason = -1;
        const g6_status cs = inv->can_store(&g_vehicle, 0, 0, &can, &reason);
        LC("INFO", "G-133", "vehicle lo 0x%016llx: vehicle_id_of %s %u, record_of %s (vehicle_id %u), can_store %s can %d reason %d",
           static_cast<unsigned long long>(g_vehicle.lo), st(vi), vid, st(rs), rec.vehicle_id, st(cs), can, reason);
    }
    inv_status(inv, "after reads");
}

// G-134: the UI app reads (A-1, A-2 state), and with ui_launch=1, A-4 and A-6.
const char* why_text(int w) {
    switch (w) {
    case G6_UIWHY_OK: return "ok";
    case G6_UIWHY_UNBOUND: return "unbound";
    case G6_UIWHY_NO_REGISTRY: return "no registry";
    case G6_UIWHY_NOT_REGISTERED: return "not registered";
    case G6_UIWHY_BAD_REGISTRY: return "bad registry";
    case G6_UIWHY_UNKNOWN_LAYOUT: return "unknown layout";
    case G6_UIWHY_BAD_APP: return "bad app";
    default: return "?";
    }
}
void log_app(const g6_ui_apps_api* ua, std::uint32_t app, const char* tag) {
    g6_ui_app_info i{};
    i.size = sizeof i;
    const g6_status s = ua->read(app, &i);
    LC("INFO", "G-134", "%s read(0x%08X) %s: bound %u registered %u active %u running %u state 0x%08X depth %u flags 0x%X blocker 0x%X "
       "phase %u why %s", tag, app, st(s), i.bound, i.registered, i.active, i.running, i.state, i.stack_depth, i.flags, i.blocker,
       i.phase, why_text(i.why));
}
void check_ui_apps() {
    const g6_ui_apps_api* ua = g6_ui_apps_get(g_api);
    if (!ua) {
        LC("FAIL", "G-134", "no ui_apps table (runtime older than API 0.10?)");
        return;
    }
    const std::uint32_t caps = ua->caps();
    std::uint32_t ids[128] = {};
    const std::uint32_t total = ua->list(ids, 128);
    std::string s;
    char b[16];
    bool cell = false;
    for (std::uint32_t i = 0; i < total && i < 128; ++i) {
        std::snprintf(b, sizeof b, "%08X ", ids[i]);
        s += b;
        cell |= ids[i] == G6_APP_CELLPHONE;
    }
    LC(total == 29 && cell ? "PASS" : "FAIL", "G-134", "A-1: caps 0x%X, %u registered app id(s) (expected 29 incl. C44A10D7): %s",
       caps, total, s.c_str());
    log_app(ua, G6_APP_CELLPHONE, "A-2 (no input)");
    log_app(ua, G6_APP_SHOP_MENU, "shop menu");
}

void check_ui_launch() {
    const g6_ui_apps_api* ua = g6_ui_apps_get(g_api);
    if (!ua) return;
    if (!g_cfg.ui_launch) {
        LC("SKIP", "G-134", "A-4..A-6: ui_launch=0 in g6livecheck.ini");
        return;
    }
    log_app(ua, G6_APP_CELLPHONE, "A-4 before");
    std::int32_t r = -99;
    const std::uint32_t entry = g_cfg.ui_entry[0] ? g6_joaat(g_cfg.ui_entry) : 0u;
    const g6_status s = ua->launch(G6_APP_CELLPHONE, entry, &r);
    LC("INFO", "G-134", "%s: launch(cellphone, %s = 0x%08X) %s result %d", entry ? "A-5" : "A-4",
       g_cfg.ui_entry[0] ? g_cfg.ui_entry : "0", entry, st(s), r);
    for (int i = 0; i < 6; ++i) {
        wait_ms(500);
        log_app(ua, G6_APP_CELLPHONE, "A-4 after launch");
        if (i == 2) capture("phone launched (A-4)");
    }
    const g6_status c = ua->close(G6_APP_CELLPHONE, 0);
    LC("INFO", "G-134", "A-6: close(cellphone, 0) %s", st(c));
    for (int i = 0; i < 4; ++i) {
        wait_ms(500);
        log_app(ua, G6_APP_CELLPHONE, "A-6 after close");
    }
    capture("phone closed (A-6)");
}

// G-125: the settings API in the game: packages, a read, and (settings_change=1) a set + save reaching the settings
// demo's subscribe callback (its own log line "setting 'lines' changed").
std::uint32_t g_my_events = 0;
void G6_CALL on_changed(g6_settings, const char* key, void*) {
    ++g_my_events;
    LC("INFO", "G-125", "livecheck subscriber: '%s' changed (event %u) on os thread %lu, fiber %p", key ? key : "?", g_my_events,
       GetCurrentThreadId(), GetCurrentFiber());
}
void check_settings() {
    const g6_settings_api* sa = g6_settings_get(g_api);
    if (!sa) {
        LC("FAIL", "G-125", "no settings table");
        return;
    }
    const std::uint32_t n = sa->package_count();
    g6_settings demo = nullptr;
    for (std::uint32_t i = 0; i < n; ++i) {
        g6_settings p = nullptr;
        if (sa->package_at(i, &p) != G6_OK) continue;
        g6_settings_info in{};
        in.size = sizeof in;
        sa->info(p, &in);
        LC("INFO", "G-125", "package %u: id '%s' name '%s' version '%s' %u setting(s) flags 0x%X dir '%s'", i, in.id, in.name,
           in.version, in.count, in.flags, in.dir);
        if (in.id && std::strcmp(in.id, "g6settingsdemo") == 0) demo = p;
    }
    if (!demo) {
        LC("FAIL", "G-125", "settings demo package not opened (%u package(s))", n);
        return;
    }
    std::int32_t lines = -1;
    const g6_status g = sa->get_int(demo, "lines", &lines);
    char pos[64] = {};
    const g6_status gp = sa->get_text(demo, "position", pos, sizeof pos, nullptr);
    LC(g == G6_OK ? "PASS" : "FAIL", "G-125", "read: lines %s %d, position %s '%s'", st(g), lines, st(gp), pos);
    std::uint32_t sub = 0;
    const g6_status ss = sa->subscribe(demo, on_changed, nullptr, &sub);
    LC("INFO", "G-125", "subscribe %s id %u", st(ss), sub);
    if (!g_cfg.settings_change) {
        LC("SKIP", "G-125", "set/save: settings_change=0 in g6livecheck.ini");
        return;
    }
    capture("settings demo panel before the change");
    wait_ms(500);
    const std::int32_t want = lines >= 6 ? 1 : lines + 1;
    const g6_status s1 = sa->set_int(demo, "lines", want);
    const g6_status s2 = sa->set_text(demo, "position", std::strcmp(pos, "top_left") == 0 ? "bottom_left" : "top_left");
    LC("INFO", "G-125", "set_int(lines, %d) %s, set_text(position) %s, my events so far %u", want, st(s1), st(s2), g_my_events);
    wait_ms(1000);
    const g6_status sv = sa->save(demo);
    g6_settings_info in{};
    in.size = sizeof in;
    sa->info(demo, &in);
    std::string path = std::string(in.dir ? in.dir : "") + "\\settings.user.json";
    char body[600] = {};
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") == 0 && f) {
        const std::size_t got = std::fread(body, 1, sizeof body - 1, f);
        body[got] = 0;
        std::fclose(f);
        for (char& ch : body)
            if (ch == '\r' || ch == '\n') ch = ' ';
    }
    LC(sv == G6_OK && g_my_events >= 1 && std::strstr(body, "\"lines\"") ? "PASS" : "FAIL", "G-125",
       "save %s, events seen by this subscriber %u, flags after save 0x%X, file '%s': %s", st(sv), g_my_events, in.flags,
       path.c_str(), body);
    capture("settings demo panel after the change");
}

void run_sequence() {
    LC("INFO", "start", "first tick: os thread %lu, fiber %p, game time %llu ms; config settings_change %d ui_launch %d", GetCurrentThreadId(),
       GetCurrentFiber(), static_cast<unsigned long long>(now_ms()), g_cfg.settings_change, g_cfg.ui_launch);
    wait_for_player();
    check_basics();
    check_wait();
    check_models();
    check_vec3_out();
    check_inventory();
    check_ui_apps();
    // the ped exists while the loading screen still shows (live run 1): give the world time to draw before pictures
    wait_ms(static_cast<std::uint32_t>(g_cfg.settle_s) * 1000u);
    capture("world (draw probe card, settings demo panel)");
    wait_ms(2000);
    check_settings();
    check_vehicle();
    check_ui_launch();
    const g6_inventory_api* inv = g6_inventory_get(g_api);
    if (inv) inv_status(inv, "end of sequence");
    LC("INFO", "done", "sequence finished at game time %llu ms; periodic lines follow for %d s", static_cast<unsigned long long>(now_ms()),
       g_cfg.watch_s);
}

// The periodic part: tick rate and OS thread of the bound script (G-095, G-122), the phone state (A-2/A-3 if the game
// opens it by itself), money every 10 s (G-133 check 8), captures.
std::uint32_t g_last_phone = 0xFFFFFFFFu;
std::uint64_t g_next_money = 0, g_next_capture = 0;
void periodic(std::uint64_t t) {
    if (g_first_ms && t - g_first_ms > static_cast<std::uint64_t>(g_cfg.watch_s) * 1000ull + 600000ull) return;
    if (const g6_ui_apps_api* ua = g6_ui_apps_get(g_api)) {
        g6_ui_app_info i{};
        i.size = sizeof i;
        ua->read(G6_APP_CELLPHONE, &i);
        const std::uint32_t key = (static_cast<std::uint32_t>(i.active) << 31) ^ i.state;
        if (key != g_last_phone) {
            g_last_phone = key;
            LC("INFO", "G-134", "phone now: active %u running %u state 0x%08X depth %u why %s (game time %llu)", i.active, i.running,
               i.state, i.stack_depth, why_text(i.why), static_cast<unsigned long long>(t));
        }
    }
    if (!g_sequence_done) return;
    if (t >= g_next_money) {
        g_next_money = t + 10000;
        if (const g6_inventory_api* inv = g6_inventory_get(g_api)) {
            g6_money m{};
            m.size = sizeof m;
            const g6_status s = inv->money_read(G6_INV_LOCAL_PLAYER, &m);
            g6_inventory_status is{};
            is.size = sizeof is;
            inv->status(&is);
            LC("INFO", "G-133", "check 8: money_read %s cash %lld total %lld; calls %llu faults %llu", st(s), static_cast<long long>(m.cash),
               static_cast<long long>(m.total), static_cast<unsigned long long>(is.calls), static_cast<unsigned long long>(is.faults));
        }
    }
    if (g_cfg.capture_every_s > 0 && t >= g_next_capture) {
        g_next_capture = t + static_cast<std::uint64_t>(g_cfg.capture_every_s) * 1000ull;
        static int n = 0;
        if (n++ < g_cfg.capture_count) capture("periodic");
    }
}

void G6_CALL tick(void*) {
    const std::uint64_t t = now_ms();
    const DWORD th = GetCurrentThreadId();
    if (g_ticks == 0) {
        g_first_ms = t;
        g_window_start_ms = t;
    } else if (th != g_last_os_thread) {
        ++g_os_thread_changes;
    }
    g_last_os_thread = th;
    ++g_ticks;
    ++g_window_ticks;
    if (t - g_window_start_ms >= 10000) {
        const double secs = static_cast<double>(t - g_window_start_ms) / 1000.0;
        LC("INFO", "G-095", "ticks: %llu in %.1f s of game time (%.1f/s), total %llu, os thread %lu, os thread changes so far %u",
           static_cast<unsigned long long>(g_window_ticks), secs, static_cast<double>(g_window_ticks) / secs,
           static_cast<unsigned long long>(g_ticks), th, g_os_thread_changes);
        g_window_start_ms = t;
        g_window_ticks = 0;
    }
    periodic(t);
    if (!g_sequence_done && !g_in_sequence) {
        g_in_sequence = true;
        run_sequence();
        g_sequence_done = true;
        g_next_money = now_ms() + 10000;
    }
}

void read_config() {
    const std::wstring ini = g6path::module_dir(reinterpret_cast<const void*>(&read_config)) + L"g6livecheck.ini";
    g_cfg.settings_change = static_cast<int>(GetPrivateProfileIntW(L"livecheck", L"settings_change", 0, ini.c_str()));
    g_cfg.ui_launch = static_cast<int>(GetPrivateProfileIntW(L"livecheck", L"ui_launch", 0, ini.c_str()));
    g_cfg.capture_every_s = static_cast<int>(GetPrivateProfileIntW(L"livecheck", L"capture_every_s", 20, ini.c_str()));
    g_cfg.capture_count = static_cast<int>(GetPrivateProfileIntW(L"livecheck", L"capture_count", 10, ini.c_str()));
    g_cfg.watch_s = static_cast<int>(GetPrivateProfileIntW(L"livecheck", L"watch_s", 240, ini.c_str()));
    g_cfg.settle_s = static_cast<int>(GetPrivateProfileIntW(L"livecheck", L"settle_s", 20, ini.c_str()));
    wchar_t entry[64] = {};
    GetPrivateProfileStringW(L"livecheck", L"ui_entry", L"", entry, 64, ini.c_str());
    for (int i = 0; i < 63 && entry[i]; ++i) g_cfg.ui_entry[i] = static_cast<char>(entry[i] < 128 ? entry[i] : '?');
    wchar_t cap[1024] = {};
    const DWORD n = GetEnvironmentVariableW(L"LARP_CAPTURE", cap, 1024);
    if (n > 0 && n < 1024) g_capture_dir = cap;
}

}  // namespace

extern "C" {

__declspec(dllexport) const g6_plugin_info* G6_CALL g6_plugin_query(void) {
    static const g6_plugin_info info = { sizeof(g6_plugin_info), "livecheck", "0.1.0", G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR };
    return &info;
}

__declspec(dllexport) g6_status G6_CALL g6_plugin_load(const g6_host_api* api) {
    if (!api || api->version_major != G6_API_VERSION_MAJOR) return G6_E_UNSUPPORTED_BUILD;
    g_api = api;
    read_config();
    const g6_script_desc d{ sizeof(g6_script_desc), "livecheck", tick, nullptr };
    const g6_status s = api->script_register(&d, &g_script);
    if (s != G6_OK) return s;
    logf(G6_LOG_INFO, "loaded: host API %u.%u; capture folder %s; settings_change %d ui_launch %d", api->version_major,
         api->version_minor, g_capture_dir.empty() ? "none" : "set", g_cfg.settings_change, g_cfg.ui_launch);
    return G6_OK;
}

__declspec(dllexport) void G6_CALL g6_plugin_unload(void) {
    if (g_api && g_script) g_api->script_unregister(g_script);
    g_script = 0;
    g_api = nullptr;
}

}  // extern "C"
