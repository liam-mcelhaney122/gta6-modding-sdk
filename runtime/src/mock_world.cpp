// mock_world.cpp — fake natives, scenario events and the mock UI driver shared by g6_luau_runner and g6_python_test.
// Moved verbatim from luau/host/g6_luau_runner.cpp (2026-11-26); semantics: sdk/docs/script_layer.md "Mock world".
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1  // std::sscanf parses --waypoint specs (bounded %f / %llu conversions)
#endif
#include "mock_world.hpp"

#include "gta6mod/script_objects.h"
#include "g6_input_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace g6mock {
namespace {

struct Ent {
    uint64_t h;
    bool     vehicle;
    uint64_t model;  // model key: 64-bit (G-131), or the 32-bit value a GTA V seed native passed
    float    x, y, z, heading;
    int32_t  health, max_health;
    bool     invincible, can_ragdoll, frozen, visible;
    float    vx, vy, vz;
    uint64_t in_vehicle;  // peds: handle of the vehicle they are in, 0 = none
    bool     script_owned; // created by a script (mission entity): DELETE_* removes it
    bool     object;       // a prop or pickup (the mock registry's); neither a ped nor a vehicle
    bool     aircraft;     // a helicopter made by --vehicle pilot
};
struct Model { uint64_t key; uint64_t loaded_at; };  // keyed by the whole slot
struct Cell { long x, y; uint64_t loaded_at; };
struct Held { int32_t ctl; uint64_t until; };

constexpr uint64_t kModelLoadMs = 50;
constexpr uint64_t kCollisionLoadMs = 100;
constexpr float    kGroundZ = 12.f;
constexpr uint64_t kPlayer = 0x100;
constexpr double   kPi = 3.14159265358979323846;

const g6_host_api*   g_mock = nullptr;   // the mock DLL table (game clock)
std::vector<Ent>     g_ents;
std::vector<Model>   g_models;
std::vector<Cell>    g_cells;
std::vector<int32_t> g_just_pressed;     // pad 0 controls pressed this tick
std::vector<Held>    g_held;             // pad 0 controls held, until their release time
std::vector<int32_t> g_just_released;    // pad 0 controls released this tick
uint64_t             g_next_handle = kPlayer;
int                  g_world_errors = 0;
int32_t              g_wanted = 0, g_max_wanted = 5;
bool                 g_waypoint = false;
float                g_wp[3] = {};
int64_t              g_clock = 12 * 3600;  // seconds since midnight
bool                 g_clock_paused = false;
float                g_time_scale = 1.f;
std::string          g_objective;          // _UILOG cached objective text (at most 511 bytes)
bool                 g_objective_flag = false;     // +0x535: set by PRINT, cleared by CLEAR (and by the display time)
bool                 g_objective_timed = false;    // false: PRINT got a negative time (no timeout, a mock assumption)
uint64_t             g_objective_until = 0;        // game ms the display time runs out
std::map<std::pair<uint64_t, uint32_t>, std::pair<uint32_t, int32_t>> g_blackboard;  // (ped, var) -> (value, timer)
std::map<uint32_t, int32_t> g_decor_types;                       // DECOR_REGISTER: name -> type
std::map<std::pair<uint64_t, uint32_t>, uint32_t> g_decors;      // DECOR_SET_STRING: (entity, name) -> value
std::set<uint32_t>   g_relationship_groups;
std::string          g_draw_last_rect, g_draw_last_sprite;  // the last draw item of each kind logged
// busy spinner (G-087): slot 8 of the loading-indicator manager; the text the game copied (at most 127 bytes)
bool                 g_spinner_on = false;
std::string          g_spinner_text;
// DATABINDING under ScriptDatastoreRoot (G-121): id -> entry. kind 0 container, 1 int, 2 float, 3 bool. A second add
// of an existing (parent, key) returns its id: a MOCK ASSUMPTION (the game's behaviour is not read).
struct DsEntry { uint32_t parent, key; int kind; int32_t i; float f; };
std::map<uint32_t, DsEntry> g_ds;
uint32_t             g_ds_next = 1;
bool                 g_ds_open = true;
// host input (sdk/docs/input.md, "Offline"): held pad buttons / keys / trigger presses until their release time,
// axis ramps, the gate bits; pushed into gta6mod_mock.dll (g6_mock_input_*) whenever they change
struct HeldIn { g6ie_input in; uint64_t until; };
struct Ramp { g6ie_input in; float from, to; uint64_t start, dur; };
std::vector<HeldIn>  g_in_held;
std::vector<Ramp>    g_ramps;
float                g_axis[G6_INPUT_MAX_PADS][G6IE_AX_COUNT] = {};   // set by --axis (ramps end at their value)
uint32_t             g_gate = 0;
// the scenario's vehicles (--vehicle): the car and the helicopter it made, reused by later events
uint64_t             g_scn_car = 0, g_scn_heli = 0;

uint64_t world_now() { return g_mock->game_time_ms(); }
void world_log(const std::string& msg) { if (g_mock && g_mock->log) g_mock->log(G6_LOG_INFO, "mock", msg.c_str()); }

uint64_t spawn(bool vehicle, uint64_t model, float x, float y, float z, float heading) {
    const int32_t hp = vehicle ? 1000 : 200;
    g_ents.push_back({ g_next_handle, vehicle, model, x, y, z, heading, hp, hp, false, true, false, true, 0.f, 0.f, 0.f, 0, false, false, false });
    return g_next_handle++;
}
std::string hex(uint64_t v, int width = 0) {
    char b[32];
    std::snprintf(b, sizeof b, "0x%0*llx", width, (unsigned long long)v);
    return b;
}
std::string fmt(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}
// Entity = 2 slots (lo, hi), findings/phase5/23_handle_abi.md. Mock handles have hi == 0.
Ent* ent_at(const uint64_t* slots) {
    for (auto& e : g_ents) if (e.h == slots[0] && slots[1] == 0) return &e;
    return nullptr;
}
Ent* ent(const uint64_t* slots) { return ent_at(slots); }
Ent* by_handle(uint64_t h) {
    for (auto& e : g_ents) if (e.h == h) return &e;
    return nullptr;
}
Model* model(uint64_t key) {
    for (auto& m : g_models) if (m.key == key) return &m;
    return nullptr;
}
float  f(uint64_t slot) { return g6_ret_float(slot); }
int32_t i32(uint64_t slot) { return (int32_t)(uint32_t)slot; }
void   ret_vec(g6_native_call* c, float x, float y, float z) { g6_set_vec3_packed(c->ret, g6_vec3{ x, y, z }); }
int64_t norm_day(int64_t s) { return ((s % 86400) + 86400) % 86400; }
Cell*  cell(float x, float y) {
    const long cx = std::lround(x), cy = std::lround(y);
    for (auto& k : g_cells) if (k.x == cx && k.y == cy) return &k;
    return nullptr;
}
void   set_pos(Ent& e, float x, float y, float z) {
    e.x = x; e.y = y; e.z = z;
    if (e.vehicle)  // peds in a vehicle move with it
        for (auto& p : g_ents) if (p.in_vehicle == e.h) { p.x = x; p.y = y; p.z = z; }
}

// ---- system / player
void G6_CALL n_wait(g6_native_call*, void*) {}
void G6_CALL n_get_hash_key(g6_native_call* c, void*) {
    const char* s = (const char*)(uintptr_t)c->args[0];
    c->ret[0] = g6_joaat(s ? s : "");
}
void G6_CALL n_game_timer(g6_native_call* c, void*) { c->ret[0] = world_now() & 0xFFFFFFFFu; }
void G6_CALL n_player_ped(g6_native_call* c, void*) { c->ret[0] = kPlayer; c->ret[1] = 0; }
void G6_CALL n_player_id(g6_native_call* c, void*) { c->ret[0] = 0; }

// ---- entity
void G6_CALL n_exists(g6_native_call* c, void*) { c->ret[0] = ent(c->args) ? 1 : 0; }
void G6_CALL n_coords(g6_native_call* c, void*) {
    const Ent* e = ent(c->args);
    ret_vec(c, e ? e->x : 0.f, e ? e->y : 0.f, e ? e->z : 0.f);  // packed Vector3 return
}
// Vector3 params are one packed 16-byte vector in two slots ('w'), findings/phase5/23_handle_abi.md.
g6_vec3 vec_at(const uint64_t* slots) { return g6_slots_vec3_packed(slots); }
void G6_CALL n_set_coords(g6_native_call* c, void*) {  // 'ewbbbbf': entity 0-1, packed pos 2-3, BOOLs 4-7, float 8
    const g6_vec3 p = vec_at(c->args + 2);
    if (Ent* e = ent(c->args)) set_pos(*e, p.x, p.y, p.z);
}
void G6_CALL n_heading(g6_native_call* c, void*) { const Ent* e = ent(c->args); c->ret[0] = g6_arg_float(e ? e->heading : 0.f); }
void G6_CALL n_set_heading(g6_native_call* c, void*) { if (Ent* e = ent(c->args)) e->heading = f(c->args[2]); }
void G6_CALL n_health(g6_native_call* c, void*) { const Ent* e = ent(c->args); c->ret[0] = e ? (uint64_t)(int64_t)e->health : 0; }
void G6_CALL n_max_health(g6_native_call* c, void*) { const Ent* e = ent(c->args); c->ret[0] = e ? (uint64_t)(int64_t)e->max_health : 0; }
void G6_CALL n_set_health(g6_native_call* c, void*) {  // (e, int, e killer, q, q)
    if (Ent* e = ent(c->args)) e->health = std::clamp(i32(c->args[2]), 0, e->max_health);
}
void G6_CALL n_set_invincible(g6_native_call* c, void*) { if (Ent* e = ent(c->args)) e->invincible = (c->args[2] & 0xFF) != 0; }
void G6_CALL n_freeze(g6_native_call* c, void*) { if (Ent* e = ent(c->args)) e->frozen = (c->args[2] & 0xFF) != 0; }
void G6_CALL n_set_visible(g6_native_call* c, void*) { if (Ent* e = ent(c->args)) e->visible = (c->args[2] & 0xFF) != 0; }
void G6_CALL n_is_visible(g6_native_call* c, void*) { const Ent* e = ent(c->args); c->ret[0] = (e && e->visible) ? 1 : 0; }
void G6_CALL n_set_velocity(g6_native_call* c, void*) {
    const g6_vec3 v = vec_at(c->args + 2);
    if (Ent* e = ent(c->args)) { e->vx = v.x; e->vy = v.y; e->vz = v.z; }
}
void G6_CALL n_speed(g6_native_call* c, void*) {
    const Ent* e = ent(c->args);
    c->ret[0] = g6_arg_float(e ? std::sqrt(e->vx * e->vx + e->vy * e->vy + e->vz * e->vz) : 0.f);
}
void G6_CALL n_forward(g6_native_call* c, void*) {
    const Ent* e = ent(c->args);
    if (!e) { ret_vec(c, 0.f, 0.f, 0.f); return; }
    const double r = e->heading * kPi / 180.0;
    ret_vec(c, (float)-std::sin(r), (float)std::cos(r), 0.f);
}
void G6_CALL n_model_of(g6_native_call* c, void*) { const Ent* e = ent(c->args); c->ret[0] = e ? e->model : 0; }
void G6_CALL n_is_dead(g6_native_call* c, void*) { const Ent* e = ent(c->args); c->ret[0] = (e && e->health <= 0) ? 1 : 0; }
void G6_CALL n_offset(g6_native_call* c, void*) {  // pos + right*x + forward*y + up*z
    const Ent* e = ent(c->args);
    if (!e) { ret_vec(c, 0.f, 0.f, 0.f); return; }
    const double r = e->heading * kPi / 180.0;
    const g6_vec3 o = vec_at(c->args + 2);
    const double ox = o.x, oy = o.y, oz = o.z;
    const double rx = std::cos(r), ry = std::sin(r), fx = -std::sin(r), fy = std::cos(r);
    ret_vec(c, (float)(e->x + rx * ox + fx * oy), (float)(e->y + ry * ox + fy * oy), (float)(e->z + oz));
}

// ---- ped / vehicle
void G6_CALL n_set_can_ragdoll(g6_native_call* c, void*) { if (Ent* e = ent(c->args)) e->can_ragdoll = (c->args[2] & 0xFF) != 0; }
void G6_CALL n_in_any_vehicle(g6_native_call* c, void*) {
    const Ent* e = ent(c->args);
    c->ret[0] = (e && e->in_vehicle && by_handle(e->in_vehicle)) ? 1 : 0;
}
void G6_CALL n_vehicle_using(g6_native_call* c, void*) {
    const Ent* e = ent(c->args);
    c->ret[0] = (e && e->in_vehicle && by_handle(e->in_vehicle)) ? e->in_vehicle : 0;
    c->ret[1] = 0;
}
// The player's seat as the vehicle-state table reports it (g6_mock_vehicle_seat): -1 = driver, other seats passenger.
void seat_player(const Ent& v, int32_t seat) {
    const int32_t s = seat == -1 ? (v.aircraft ? G6_SEAT_AIRCRAFT_PILOT : G6_SEAT_DRIVER) : G6_SEAT_PASSENGER;
    g6_mock_vehicle_seat(s, v.h, v.aircraft ? 1 : 0);
}
void G6_CALL n_set_into_vehicle(g6_native_call* c, void*) {  // (e ped, e vehicle, int seat): -1 driver, else passenger
    Ent* p = ent(c->args);
    const Ent* v = ent_at(c->args + 2);
    if (!p || !v) return;
    p->in_vehicle = v->h;
    p->x = v->x; p->y = v->y; p->z = v->z;
    if (p->h == kPlayer) seat_player(*v, i32(c->args[4]));
}
// CREATE_VEHICLE is the GTA V seed hash with a 32-bit Hash slot (no 1.0.2.1 handler). Mock rule, as in the Python
// mock: it takes a model requested with exactly that value, else one requested with a 64-bit key (G-131) whose low
// 32 bits are it; the vehicle gets that model's full key.
void G6_CALL n_create_vehicle(g6_native_call* c, void*) {
    const uint32_t m32 = (uint32_t)c->args[0];
    const Model* md = model(m32);
    if (!md)
        for (const auto& q : g_models)
            if ((q.key >> 32) != 0 && (uint32_t)q.key == m32) { md = &q; break; }
    if (!md || world_now() < md->loaded_at) { c->ret[0] = 0; c->ret[1] = 0; return; }  // game returns 0 when the model is not loaded
    c->ret[0] = spawn(true, md->key, f(c->args[1]), f(c->args[2]), f(c->args[3]), f(c->args[4]));
    c->ret[1] = 0;
    g_ents.back().script_owned = true;
}
// In/out Entity* ('X'): the game reads the 16-byte handle at the pointer and writes 16 zero bytes back
// (findings/phase5/30_script_layer_evidence.md, G-084). Same semantics as the Python mock.
void G6_CALL n_delete_entity(g6_native_call* c, void*) {  // DELETE_ENTITY / _PED / _VEHICLE / _OBJECT
    auto* p = (g6_entity*)(uintptr_t)c->args[0];
    if (!p) return;
    const uint64_t slots[2] = { p->lo, p->hi };
    if (const Ent* e = ent_at(slots); e && e->script_owned) {
        const uint64_t h = e->h;
        g_ents.erase(g_ents.begin() + (e - g_ents.data()));
        for (auto& q : g_ents)
            if (q.in_vehicle == h) {
                q.in_vehicle = 0;
                if (q.h == kPlayer) g6_mock_vehicle_seat(G6_SEAT_NONE, 0, 0);
            }
    }
    p->lo = 0; p->hi = 0;
}
void G6_CALL n_no_longer_needed(g6_native_call* c, void*) {  // SET_*_AS_NO_LONGER_NEEDED
    auto* p = (g6_entity*)(uintptr_t)c->args[0];
    if (!p) return;
    const uint64_t slots[2] = { p->lo, p->hi };
    if (Ent* e = ent_at(slots); e && e->script_owned) { e->script_owned = false; p->lo = 0; p->hi = 0; }
}
void G6_CALL n_set_fixed(g6_native_call* c, void*) { if (Ent* e = ent(c->args)) e->health = e->max_health; }

// ---- streaming / world
// Models are keyed by the whole slot: a 64-bit model key from the observed natives ('m', G-131), or the 32-bit value
// the GTA V seed natives ('u') pass.
void G6_CALL n_request_model(g6_native_call* c, void*) {
    const uint64_t m = c->args[0];
    if (!model(m)) g_models.push_back({ m, world_now() + kModelLoadMs });
}
void G6_CALL n_model_loaded(g6_native_call* c, void*) {
    const Model* m = model(c->args[0]);
    c->ret[0] = (m && world_now() >= m->loaded_at) ? 1 : 0;
}
void G6_CALL n_release_model(g6_native_call*, void*) {}
void G6_CALL n_model_valid(g6_native_call* c, void*) { c->ret[0] = (c->args[0] != 0) ? 1 : 0; }
void G6_CALL n_request_collision(g6_native_call* c, void*) {
    const g6_vec3 p = vec_at(c->args);
    const float x = p.x, y = p.y;
    if (!cell(x, y)) g_cells.push_back({ std::lround(x), std::lround(y), world_now() + kCollisionLoadMs });
}
void G6_CALL n_ground_z(g6_native_call* c, void*) {  // 'wFV>b': packed coord 0-1, float* 2, Vector3* 3
    const g6_vec3 p = vec_at(c->args);
    const Cell* k = cell(p.x, p.y);
    const bool found = k && world_now() >= k->loaded_at && p.z > kGroundZ;
    auto* gz = (int64_t*)(uintptr_t)c->args[2];
    auto* nv = (g6_vec3_packed*)(uintptr_t)c->args[3];
    if (gz) *gz = (int64_t)g6_arg_float(found ? kGroundZ : 0.f);
    if (nv && ((uintptr_t)nv & 15u) != 0) {  // the game stores it with vmovaps, which would fault
        std::fprintf(stderr, "[ERROR] GET_GROUND_Z_AND_NORMAL: Vector3* out-param not 16-byte aligned\n");
        ++g_world_errors;
        nv = nullptr;
    }
    if (nv) { nv->x = 0.f; nv->y = 0.f; nv->z = found ? 1.f : 0.f; nv->w = 0.f; }
    c->ret[0] = found ? 1 : 0;
}
void G6_CALL n_waypoint_active(g6_native_call* c, void*) { c->ret[0] = g_waypoint ? 1 : 0; }
void G6_CALL n_waypoint_coords(g6_native_call* c, void*) {
    if (g_waypoint) ret_vec(c, g_wp[0], g_wp[1], g_wp[2]); else ret_vec(c, 0.f, 0.f, 0.f);
}
void G6_CALL n_set_time_scale(g6_native_call* c, void*) { g_time_scale = f(c->args[0]); }

// ---- clock
void G6_CALL n_clock_hours(g6_native_call* c, void*) { c->ret[0] = (uint64_t)(g_clock / 3600); }
void G6_CALL n_clock_minutes(g6_native_call* c, void*) { c->ret[0] = (uint64_t)(g_clock / 60 % 60); }
void G6_CALL n_clock_seconds(g6_native_call* c, void*) { c->ret[0] = (uint64_t)(g_clock % 60); }
void G6_CALL n_set_clock(g6_native_call* c, void*) {
    g_clock = norm_day((int64_t)i32(c->args[0]) * 3600 + (int64_t)i32(c->args[1]) * 60 + i32(c->args[2]));
}
void G6_CALL n_add_clock(g6_native_call* c, void*) {
    g_clock = norm_day(g_clock + (int64_t)i32(c->args[0]) * 3600 + (int64_t)i32(c->args[1]) * 60 + i32(c->args[2]));
}
void G6_CALL n_pause_clock(g6_native_call* c, void*) { g_clock_paused = (c->args[0] & 0xFF) != 0; }

// ---- pad
bool in_list(const std::vector<int32_t>& v, const g6_native_call* c) {
    return i32(c->args[0]) == 0 && std::find(v.begin(), v.end(), i32(c->args[1])) != v.end();
}
bool is_held(const g6_native_call* c) {
    if (i32(c->args[0]) != 0) return false;
    for (const Held& h : g_held) if (h.ctl == i32(c->args[1])) return true;
    return false;
}
void G6_CALL n_just_pressed(g6_native_call* c, void*) { c->ret[0] = in_list(g_just_pressed, c) ? 1 : 0; }
void G6_CALL n_pressed(g6_native_call* c, void*) { c->ret[0] = is_held(c) ? 1 : 0; }
void G6_CALL n_just_released(g6_native_call* c, void*) { c->ret[0] = in_list(g_just_released, c) ? 1 : 0; }
void G6_CALL n_released(g6_native_call* c, void*) { c->ret[0] = is_held(c) ? 0 : 1; }
void G6_CALL n_nop(g6_native_call*, void*) {}
// Test-only (not a game native): returns its first argument slot unchanged as the low qword of a 16-byte result, so
// a host test can read a slot's exact 64 bits (resolve it with a signature such as "q>e"). kTestEcho is ASCII
// "G6ECHO" followed by two zero bytes; no 1.0.2.1 native has this hash.
constexpr uint64_t kTestEcho = 0x47364543484F0000ull;
void G6_CALL n_test_echo(g6_native_call* c, void*) { c->ret[0] = c->argc > 0 ? c->args[0] : 0; c->ret[1] = 0; }

// ---- wanted level
// GET/CLEAR_PLAYER_WANTED_LEVEL take a ped ('e', 2 slots): the game resolves it with the ped resolver and a null or
// non-player ped reads 0 / clears nothing (re-db script-vm.param_types.json, G-090). Same as the Python mock.
bool is_player_ped(const uint64_t* slots) { return slots[0] == kPlayer && slots[1] == 0; }
void G6_CALL n_wanted(g6_native_call* c, void*) { c->ret[0] = is_player_ped(c->args) ? (uint64_t)(int64_t)g_wanted : 0; }
void G6_CALL n_clear_wanted(g6_native_call* c, void*) { if (is_player_ped(c->args)) g_wanted = 0; }
void G6_CALL n_max_wanted(g6_native_call* c, void*) { c->ret[0] = (uint64_t)(int64_t)g_max_wanted; }
void G6_CALL n_set_max_wanted(g6_native_call* c, void*) {
    g_max_wanted = i32(c->args[0]);
    g_wanted = std::min(g_wanted, g_max_wanted);
}
// SET_PLAYER_WANTED_LEVEL ('ei>n'): the player ped only; level <= 0 clears; the max is not applied (not established).
void G6_CALL n_set_wanted(g6_native_call* c, void*) { if (is_player_ped(c->args)) g_wanted = std::max(i32(c->args[2]), 0); }

// ---- hashed-name natives (Python mock: same semantics and log text)
// _SET_PED_BLACKBOARD_HASH ('euui>n'): stored per (ped, variable) for an existing ped, and logged.
void G6_CALL n_blackboard_hash(g6_native_call* c, void*) {
    const Ent* e = ent(c->args);
    if (!e || e->vehicle || e->object) return;  // peds only
    const uint32_t var = (uint32_t)c->args[2], val = (uint32_t)c->args[3];
    const int32_t timer = i32(c->args[4]);
    g_blackboard[{ e->h, var }] = { val, timer };
    world_log("blackboard hash on " + hex(e->h) + ": " + hex(var, 8) + " = " + hex(val, 8) + " (remove timer " + std::to_string(timer) + ")");
}
// DECOR_REGISTER ('ui>n') records the type; DECOR_SET_STRING ('euu>b') stores the value and returns true only for an
// existing entity and a decorator registered with type 4 (the handler's type check, findings 38 §2.2; that the
// registered type is the checked field is a mock assumption).
void G6_CALL n_decor_register(g6_native_call* c, void*) { g_decor_types[(uint32_t)c->args[0]] = i32(c->args[1]); }
void G6_CALL n_decor_set_string(g6_native_call* c, void*) {
    const Ent* e = ent(c->args);
    const uint32_t name = (uint32_t)c->args[2], val = (uint32_t)c->args[3];
    const auto t = g_decor_types.find(name);
    if (!e || t == g_decor_types.end() || t->second != 4) { c->ret[0] = 0; return; }
    g_decors[{ e->h, name }] = val;
    world_log("decor string on " + hex(e->h) + ": " + hex(name, 8) + " = " + hex(val, 8));
    c->ret[0] = 1;
}
// TASK_REACT ('eewuffi>n'): logged for an existing ped.
void G6_CALL n_task_react(g6_native_call* c, void*) {
    const Ent* e = ent(c->args);
    if (!e || e->vehicle || e->object) return;
    const g6_vec3 p = vec_at(c->args + 4);
    world_log("task react " + hex(e->h) + ": to " + hex(c->args[2]) + " at " + fmt("%.1f", p.x) + " " + fmt("%.1f", p.y) + " " +
              fmt("%.1f", p.z) + " reaction " + hex((uint32_t)c->args[6], 8) + " p6 " + fmt("%.2f", f(c->args[7])) + " p7 " +
              fmt("%.2f", f(c->args[8])) + " p8 " + std::to_string(i32(c->args[9])));
}
// ADD_RELATIONSHIP_GROUP ('uI>b'): name 0 -> false; otherwise the group hash written back is the name (a mock
// assumption) and the result is true. REMOVE_RELATIONSHIP_GROUP ('u>n') drops it. Both log.
void G6_CALL n_add_relationship_group(g6_native_call* c, void*) {
    const uint32_t name = (uint32_t)c->args[0];
    if (!name) { c->ret[0] = 0; return; }
    g_relationship_groups.insert(name);
    if (auto* out = (int64_t*)(uintptr_t)c->args[1]) *out = (int64_t)name;
    world_log("relationship group added " + hex(name, 8));
    c->ret[0] = 1;
}
void G6_CALL n_remove_relationship_group(g6_native_call* c, void*) {
    const uint32_t name = (uint32_t)c->args[0];
    if (g_relationship_groups.erase(name)) world_log("relationship group removed " + hex(name, 8));
}

// ---- _UILOG cached objective (G-087): 'T>n', 'q>n', '>n'. The text object is read the game's way
// (g6_script_text_read: +0x18, virtual +0x18); SET keeps at most 511 bytes, PRINT shows a non-empty text and logs
// "objective shown: TEXT (MS ms)", CLEAR empties it and logs "objective cleared" when there was one.
// PRINT sets the display flag and time (a negative time: no timeout, a mock assumption); the time runs out after
// that many game ms. SET while the objective is displayed re-shows it with 7500 ms (findings 35 §5).
// _UILOG_IS_CACHED_OBJECTIVE_DISPLAYED: flag set, time left and text not empty (findings 38 §3.1).
constexpr uint64_t kObjectiveReshowMs = 7500;
bool objective_displayed() {
    return !g_objective.empty() && g_objective_flag && (!g_objective_timed || world_now() < g_objective_until);
}
void G6_CALL n_objective_set(g6_native_call* c, void*) {
    const char* t = g6_script_text_read(reinterpret_cast<const void*>(static_cast<uintptr_t>(c->args[0])));
    const bool shown = objective_displayed();
    g_objective = t ? std::string(t, std::min<size_t>(std::strlen(t), 511)) : std::string();
    if (shown) { g_objective_timed = true; g_objective_until = world_now() + kObjectiveReshowMs; }
}
void G6_CALL n_objective_print(g6_native_call* c, void*) {
    if (g_objective.empty()) return;
    const int32_t ms = i32(c->args[0]);
    g_objective_flag = true;
    g_objective_timed = ms >= 0;
    g_objective_until = ms >= 0 ? world_now() + (uint64_t)ms : 0;
    world_log("objective shown: " + g_objective + " (" + std::to_string(ms) + " ms)");
}
void G6_CALL n_objective_displayed(g6_native_call* c, void*) { c->ret[0] = objective_displayed() ? 1 : 0; }
// _BUSYSPINNER_SET_TEXT ('S>n'): logs "busyspinner: TEXT" with the text read from the String the game's way.
// SET turns slot 8 on at once and copies at most 127 bytes, dropping a UTF-8 sequence cut at the end (0x144dac8f0 +
// 0x1454f9210, findings 43 §1).
void G6_CALL n_busyspinner_text(g6_native_call* c, void*) {
    const char* t = g6_script_string_text(reinterpret_cast<const void*>(static_cast<uintptr_t>(c->args[0])));
    std::string s = t ? std::string(t, std::min<size_t>(std::strlen(t), 127)) : std::string();
    if (!s.empty() && (unsigned char)s.back() >= 0x80) {          // the game's trim of a cut sequence
        size_t i = s.size();
        unsigned char lead = 0;
        while (i > 0) { lead = (unsigned char)s[--i]; if ((lead & 0xC0) == 0xC0 || i == 0) break; }
        const size_t n = s.size() - i;
        const bool whole = ((lead & 0xE0) == 0xC0 && n == 2) || ((lead & 0xF0) == 0xE0 && n == 3) || ((lead & 0xF8) == 0xF0 && n == 4);
        if (!whole) s.resize(i);
    }
    g_spinner_on = true;
    g_spinner_text = s;
    world_log("busyspinner: " + (t ? s : std::string("(null)")));
}
void G6_CALL n_objective_clear(g6_native_call*, void*) {
    if (!g_objective.empty()) world_log("objective cleared");
    g_objective.clear();
    g_objective_flag = false;
}
// BUSYSPINNER_OFF ('>n') / BUSYSPINNER_IS_ON ('>b'): slot 8 off / its bit (findings 43 §1).
void G6_CALL n_busyspinner_off(g6_native_call*, void*) {
    if (g_spinner_on) world_log("busyspinner off");
    g_spinner_on = false;
}
void G6_CALL n_busyspinner_is_on(g6_native_call* c, void*) { c->ret[0] = g_spinner_on ? 1 : 0; }

// ---- DATABINDING under ScriptDatastoreRoot (findings 37 §G-121, 43 §3): path 0 is the default parent; every other
// path object is refused (no script uint[] arrays here). Adds return 0 while the store is closed or the parent is not
// a container. Log lines are the Python mock's.
const char* const kDsKind[] = { "container", "int", "float", "bool" };
std::string ds_value(const DsEntry& e) {
    char b[64];
    if (e.kind == 1) std::snprintf(b, sizeof b, "%d", e.i);
    else if (e.kind == 2) std::snprintf(b, sizeof b, "%g", (double)e.f);
    else std::snprintf(b, sizeof b, "%s", e.i ? "true" : "false");
    return b;
}
uint32_t ds_add(uint32_t parent, uint32_t key, int kind, int32_t i, float fv) {
    if (!g_ds_open) return 0;
    if (parent) {
        auto it = g_ds.find(parent);
        if (it == g_ds.end() || it->second.kind != 0) {
            world_log("datastore: add under " + std::to_string(parent) + " refused (not a container)");
            return 0;
        }
    }
    for (const auto& [id, e] : g_ds) if (e.parent == parent && e.key == key) return id;  // mock assumption
    const uint32_t id = g_ds_next++;
    const DsEntry e{ parent, key, kind, i, fv };
    g_ds[id] = e;
    char k[16];
    std::snprintf(k, sizeof k, "0x%08X", key);
    world_log(std::string("datastore: add ") + kDsKind[kind] + " " + k + " under " +
              (parent ? std::to_string(parent) : std::string("root")) + " = id " + std::to_string(id) +
              (kind ? " (" + ds_value(e) + ")" : std::string()));
    return id;
}
void G6_CALL n_ds_add_from_path(g6_native_call* c, void*) {
    if (c->args[0]) { world_log("datastore: a path object is not modelled; use path 0"); c->ret[0] = 0; return; }
    c->ret[0] = ds_add(0, (uint32_t)c->args[1], 0, 0, 0.f);
}
void G6_CALL n_ds_add_container(g6_native_call* c, void*) { c->ret[0] = ds_add((uint32_t)c->args[0], (uint32_t)c->args[1], 0, 0, 0.f); }
void G6_CALL n_ds_add_int(g6_native_call* c, void*) { c->ret[0] = ds_add((uint32_t)c->args[0], (uint32_t)c->args[1], 1, i32(c->args[2]), 0.f); }
void G6_CALL n_ds_add_float(g6_native_call* c, void*) { c->ret[0] = ds_add((uint32_t)c->args[0], (uint32_t)c->args[1], 2, 0, f(c->args[2])); }
void G6_CALL n_ds_add_bool(g6_native_call* c, void*) { c->ret[0] = ds_add((uint32_t)c->args[0], (uint32_t)c->args[1], 3, (c->args[2] & 0xFF) ? 1 : 0, 0.f); }
void ds_write(g6_native_call* c, int kind) {
    const uint32_t id = (uint32_t)c->args[0];
    auto it = g_ds.find(id);
    if (it == g_ds.end() || it->second.kind != kind) {
        world_log(std::string("datastore: write ") + kDsKind[kind] + " to id " + std::to_string(id) + " ignored (no such " +
                  kDsKind[kind] + " entry)");
        return;
    }
    if (kind == 1) it->second.i = i32(c->args[1]);
    else if (kind == 2) it->second.f = f(c->args[1]);
    else it->second.i = (c->args[1] & 0xFF) ? 1 : 0;
    world_log("datastore: id " + std::to_string(id) + " = " + ds_value(it->second));
}
void G6_CALL n_ds_write_int(g6_native_call* c, void*) { ds_write(c, 1); }
void G6_CALL n_ds_write_float(g6_native_call* c, void*) { ds_write(c, 2); }
void G6_CALL n_ds_write_bool(g6_native_call* c, void*) { ds_write(c, 3); }
void ds_read(g6_native_call* c, int kind) {
    auto it = g_ds.find((uint32_t)c->args[0]);
    c->ret[0] = (it != g_ds.end() && it->second.kind == kind) ? (uint64_t)(uint32_t)it->second.i : 0;
}
void G6_CALL n_ds_read_int(g6_native_call* c, void*) { ds_read(c, 1); }
void G6_CALL n_ds_read_bool(g6_native_call* c, void*) { ds_read(c, 3); }
void G6_CALL n_ds_remove(g6_native_call* c, void*) {
    const uint32_t id = (uint32_t)c->args[0];
    if (!g_ds.count(id)) return;
    std::set<uint32_t> gone{ id };
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& [j, e] : g_ds)
            if (!gone.count(j) && gone.count(e.parent)) { gone.insert(j); changed = true; }
    }
    for (uint32_t j : gone) g_ds.erase(j);
    world_log("datastore: removed id " + std::to_string(id) + " (" + std::to_string(gone.size()) + " entries)");
}

// ---- script entity registry (_GET_REGISTERED_*, 'u>e' / 'u>i' / 'u>h'). Mock ids only, and only for a lookup of
// the id's type (the game's typed builder returns a null handle otherwise); the ped lookup also takes a perschar id
// and returns its ped, as the game's does. Entities are created on first lookup (not script-owned): at the origin,
// heading 0, model g6_model_key(type tag), health as for spawn(). Same table as the Python mock (MOCK_REGISTRY).
struct RegEntry { uint32_t id; const char* tag; uint64_t value; bool vehicle, object; };
constexpr RegEntry kRegistry[] = {
    { 0xA001u, "ped", 0x2001, false, false },         { 0xA002u, "vehicle", 0x2002, true, false },
    { 0xA003u, "prop", 0x2003, false, true },         { 0xA004u, "pickup", 0x2004, false, true },
    { 0xA005u, "weaponpickup", 0x2005, false, true }, { 0xA006u, "train", 0x2006, true, false },
    { 0xA007u, "perschar", 0x2007, false, false },    { 0xA008u, "volume", 8, false, false },
    // race drivers and their cars (sdk/docs/race.md, "Mock world")
    { 0xA101u, "ped", 0x2101, false, false },         { 0xA102u, "ped", 0x2102, false, false },
    { 0xA103u, "ped", 0x2103, false, false },         { 0xA111u, "vehicle", 0x2111, true, false },
    { 0xA112u, "vehicle", 0x2112, true, false },      { 0xA113u, "vehicle", 0x2113, true, false },
};
constexpr uint64_t kPerscharLo = 0x9C00000000000000ull, kPerscharHi = 0x9C9Cull;
const RegEntry* reg_find(uint64_t slot, const char* tag1, const char* tag2 = nullptr) {
    const uint32_t id = (uint32_t)slot;
    for (const auto& r : kRegistry)
        if (r.id == id && (!std::strcmp(r.tag, tag1) || (tag2 && !std::strcmp(r.tag, tag2)))) return &r;
    return nullptr;
}
uint64_t reg_entity(const RegEntry& r) {
    if (!by_handle(r.value)) {
        const int32_t hp = r.vehicle ? 1000 : 200;
        g_ents.push_back({ r.value, r.vehicle, g6_model_key(r.tag), 0.f, 0.f, 0.f, 0.f, hp, hp, false, true, false, true, 0.f, 0.f, 0.f, 0, false, r.object, false });
    }
    return r.value;
}
void reg_lookup(g6_native_call* c, const char* tag1, const char* tag2 = nullptr) {
    const RegEntry* r = reg_find(c->args[0], tag1, tag2);
    c->ret[0] = r ? reg_entity(*r) : 0;
    c->ret[1] = 0;
}
void G6_CALL n_registered_ped(g6_native_call* c, void*) { reg_lookup(c, "ped", "perschar"); }
void G6_CALL n_registered_vehicle(g6_native_call* c, void*) { reg_lookup(c, "vehicle"); }
void G6_CALL n_registered_train(g6_native_call* c, void*) { reg_lookup(c, "train"); }
void G6_CALL n_registered_prop(g6_native_call* c, void*) { reg_lookup(c, "prop"); }
void G6_CALL n_registered_pickup(g6_native_call* c, void*) { reg_lookup(c, "pickup"); }
void G6_CALL n_registered_weapon_pickup(g6_native_call* c, void*) { reg_lookup(c, "weaponpickup"); }
void G6_CALL n_registered_perschar_ped(g6_native_call* c, void*) { reg_lookup(c, "perschar"); }
void G6_CALL n_registered_perschar(g6_native_call* c, void*) {
    const RegEntry* r = reg_find(c->args[0], "perschar");
    c->ret[0] = r ? (kPerscharLo | r->id) : 0;
    c->ret[1] = r ? kPerscharHi : 0;
}
void G6_CALL n_registered_volume(g6_native_call* c, void*) {
    const RegEntry* r = reg_find(c->args[0], "volume");
    c->ret[0] = r ? r->value : 0xFFFFFFFFull;  // -1: no volume
}

// ---- 2D draw builder (_DRAW_RECT 'ifffffiiii>n', _DRAW_SPRITE_WITH_UV 'qqfffffiiiiffff>n'): colours clamped to
// 0..255 as the builder does; one "draw rect ..." / "draw sprite ..." log line whenever the item differs from the
// last one of its kind logged (a mod draws every tick). Same text as the Python mock.
int32_t chan(uint64_t slot) { return std::clamp(i32(slot), 0, 255); }
void draw_line(std::string& last, const std::string& line) {
    if (last != line) { last = line; world_log(line); }
}
std::string rgba(const uint64_t* a) {
    return "rgba " + std::to_string(chan(a[0])) + " " + std::to_string(chan(a[1])) + " " + std::to_string(chan(a[2])) + " " +
           std::to_string(chan(a[3]));
}
std::string box(const uint64_t* a) {  // x y w h heading
    return fmt("%.3f", f(a[0])) + " " + fmt("%.3f", f(a[1])) + " " + fmt("%.3f", f(a[2])) + " " + fmt("%.3f", f(a[3])) +
           " heading " + fmt("%.1f", f(a[4]));
}
// SET_CONTROL_SHAKE (int control, int duration, int frequency), 'iii>n' (observed; the helper game.vibrate uses it)
void G6_CALL n_control_shake(g6_native_call* c, void*) {
    world_log("control shake " + std::to_string(i32(c->args[0])) + " " + std::to_string(i32(c->args[1])) + " ms frequency " +
              std::to_string(i32(c->args[2])));
}
void G6_CALL n_draw_rect(g6_native_call* c, void*) {
    draw_line(g_draw_last_rect, "draw rect " + box(c->args + 1) + " " + rgba(c->args + 6) + " p0 " + std::to_string(i32(c->args[0])));
}
void G6_CALL n_draw_sprite(g6_native_call* c, void*) {
    const uint64_t* a = c->args;
    draw_line(g_draw_last_sprite, "draw sprite " + hex(a[0]) + " " + hex(a[1]) + " " + box(a + 2) + " " + rgba(a + 7) + " uv " +
                                      fmt("%.3f", f(a[11])) + " " + fmt("%.3f", f(a[12])) + " " + fmt("%.3f", f(a[13])) + " " +
                                      fmt("%.3f", f(a[14])));
}

// Scenario points ('h', 16-byte non-entity handles, G-099): a non-zero registry id gives lo = 0x5C<<56 | id,
// hi = 0x5C5C; id 0 gives 16 zero bytes. DOES_SCENARIO_POINT_EXIST needs both halves (round-trip check).
constexpr uint64_t kScenarioLo = 0x5C00000000000000ull, kScenarioHi = 0x5C5Cull;
void G6_CALL n_registered_scenario_point(g6_native_call* c, void*) {
    const uint32_t id = (uint32_t)c->args[0];
    c->ret[0] = id ? (kScenarioLo | id) : 0;
    c->ret[1] = id ? kScenarioHi : 0;
}
void G6_CALL n_scenario_point_exists(g6_native_call* c, void*) {
    const uint64_t lo = c->args[0], hi = c->args[1];
    c->ret[0] = ((uint32_t)lo != 0 && (lo >> 32) == (kScenarioLo >> 32) && hi == kScenarioHi) ? 1 : 0;
}

// ---- host input
uint32_t slot_of(const g6ie_input& in) { return in.slot == G6IE_SLOT_ANY ? 0u : in.slot; }
void push_input() {
    g6_pad_state pads[G6_INPUT_MAX_PADS];
    uint8_t keys[256] = {};
    for (uint32_t s = 0; s < G6_INPUT_MAX_PADS; ++s) {
        pads[s] = g6_pad_state{};
        pads[s].size = sizeof(g6_pad_state);
        float ax[G6IE_AX_COUNT];
        for (uint32_t k = 0; k < G6IE_AX_COUNT; ++k) ax[k] = g_axis[s][k];
        for (const HeldIn& h : g_in_held) {
            if (h.in.type == G6IE_IN_BUTTON && slot_of(h.in) == s) pads[s].buttons |= h.in.code;
            if (h.in.type == G6IE_IN_AXIS && slot_of(h.in) == s) ax[h.in.code] = 1.f;   // a pressed trigger: fully in
        }
        pads[s].lt = ax[G6IE_AX_LT];
        pads[s].rt = ax[G6IE_AX_RT];
        pads[s].ly = ax[G6IE_AX_LS_UP] - ax[G6IE_AX_LS_DOWN];
        pads[s].lx = ax[G6IE_AX_LS_RIGHT] - ax[G6IE_AX_LS_LEFT];
        pads[s].ry = ax[G6IE_AX_RS_UP] - ax[G6IE_AX_RS_DOWN];
        pads[s].rx = ax[G6IE_AX_RS_RIGHT] - ax[G6IE_AX_RS_LEFT];
    }
    for (const HeldIn& h : g_in_held) if (h.in.type == G6IE_IN_KEY && h.in.code < 256) keys[h.in.code] = 1;
    g6_mock_input_set_pad(0, &pads[0]);   // slot 0 always connected; others only once something used them
    for (uint32_t s = 1; s < G6_INPUT_MAX_PADS; ++s) {
        bool used = false;
        for (const HeldIn& h : g_in_held) used |= h.in.type != G6IE_IN_KEY && slot_of(h.in) == s;
        for (uint32_t k = 0; k < G6IE_AX_COUNT; ++k) used |= g_axis[s][k] != 0.f;
        g6_mock_input_set_pad(s, used ? &pads[s] : nullptr);
    }
    for (uint32_t vk = 0; vk < 256; ++vk) g6_mock_input_set_key(vk, keys[vk]);
    g6_mock_input_set_gate(g_gate);
}
void run_ramps(uint64_t now) {
    for (auto it = g_ramps.begin(); it != g_ramps.end();) {
        const double f = it->dur == 0 || now >= it->start + it->dur ? 1.0 : double(now - it->start) / double(it->dur);
        g_axis[slot_of(it->in)][it->in.code] = float(it->from + (it->to - it->from) * f);
        if (f >= 1.0) it = g_ramps.erase(it); else ++it;
    }
}
bool parse_token(const char* s, size_t n, g6ie_input& out) { return g6ie_parse_input(s, n, &out) != 0; }

// CTL of --press: an INPUT_* name (hashed like GET_HASH_KEY) or a u32 (decimal or 0x hex).
bool parse_control(const char* spec, int32_t& out) {
    const std::string v(spec, std::strcspn(spec, "@"));
    if (v.empty()) return false;
    if ((v[0] >= 'A' && v[0] <= 'Z') || (v[0] >= 'a' && v[0] <= 'z')) {
        out = (int32_t)g6_joaat(v.c_str());
        return true;
    }
    char* end = nullptr;
    const unsigned long long n = std::strtoull(v.c_str(), &end, 0);
    if (end == v.c_str() || *end != '\0' || n > 0xFFFFFFFFull) return false;
    out = (int32_t)(uint32_t)n;
    return true;
}

// "+HOLD" after "@MS" of --press: hold time in ms (absent: 0). False when present but not a number.
bool parse_hold(const char* spec, uint64_t& hold) {
    hold = 0;
    const char* a = std::strchr(spec, '@');
    const char* p = a ? std::strchr(a, '+') : nullptr;
    if (!p) return true;
    if (p[1] < '0' || p[1] > '9') return false;
    char* end = nullptr;
    hold = std::strtoull(p + 1, &end, 10);
    return *end == '\0';
}

// "N@MS" -> (N, MS); "X,Y,Z@MS" for waypoints.
bool parse_at(const char* spec, uint64_t& at) {
    const char* a = std::strchr(spec, '@');
    at = a ? std::strtoull(a + 1, nullptr, 10) : 0;
    return true;
}

// ---- race: waypoint recordings, AI drive tasks, blips (sdk/docs/race.md "Mock world"; the same rules and log lines
// as sdk/python/gta6mod/runtime/mock_race.py). Cars move along the recording (or straight to a coordinate) at a fixed
// speed every tick; task positions are kept in double precision and stored as floats in the entity.
constexpr uint64_t kRecordingLoadMs = 100;
constexpr double   kRecordingSpeed = 20.0;
struct Pt { double x, y, z; };
struct DriveTask {
    int      kind = 0;  // 1 follow, 2 goto, 3 wander
    uint64_t ped = 0;
    double   x = 0, y = 0, z = 0;
    double   speed = 0;
    uint32_t rec = 0;
    int32_t  target = 0, progress = -1;
    double   tx = 0, ty = 0, tz = 0, stop_range = 0;
    int32_t  style = 0;
};
struct MockBlip { uint32_t style, sprite; float x, y, z; std::set<uint32_t> mods; };
std::map<uint32_t, std::vector<Pt>> g_recordings;     // the mock's recordings, by hash
std::map<uint32_t, uint64_t> g_rec_loading;           // recording -> ms when loaded
std::map<uint64_t, DriveTask> g_tasks;                // vehicle -> task (ordered: moved in handle order)
std::map<uint64_t, double>   g_override, g_cruise;    // vehicle -> playback override / cruise speed
std::set<uint64_t>           g_paused;
std::map<uint64_t, int32_t>  g_styles;                // ped -> driving style
std::map<uint64_t, std::array<double, 3>> g_driver;   // ped -> racing modifier, ability, aggressiveness
std::map<int32_t, MockBlip>  g_blips;
int32_t                      g_next_blip = 1;
uint64_t                     g_drive_last = 0;

void make_recordings() {
    g_recordings.clear();
    const double x0 = -1000.0, y0 = -1990.0, z = 15.0;
    std::vector<Pt> loop;
    for (int i = 0; i < 10; ++i) loop.push_back({ x0 + 10.0 * i, y0, z });
    for (int i = 0; i < 5; ++i) loop.push_back({ x0 + 100.0, y0 + 10.0 * i, z });
    for (int i = 0; i < 10; ++i) loop.push_back({ x0 + 100.0 - 10.0 * i, y0 + 50.0, z });
    for (int i = 0; i < 5; ++i) loop.push_back({ x0, y0 + 50.0 - 10.0 * i, z });
    loop.push_back({ x0, y0, z });
    g_recordings[g6_joaat("g6_mock_race_loop")] = loop;
    std::vector<Pt> sprint;
    for (int i = 0; i < 30; ++i) sprint.push_back({ -1000.0, -1990.0 + 10.0 * i, 15.0 });
    g_recordings[g6_joaat("g6_mock_race_sprint")] = sprint;
}
const std::vector<Pt>* rec_points(uint64_t slot) {
    const uint32_t h = (uint32_t)slot;
    auto l = g_rec_loading.find(h);
    if (l == g_rec_loading.end() || world_now() < l->second) return nullptr;
    auto r = g_recordings.find(h);
    return r == g_recordings.end() ? nullptr : &r->second;
}
// WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT's search (handler 0x1453532e0), as gta6mod.race.closest_index.
int32_t closest_index(const std::vector<Pt>& pts, double qx, double qy, double qz, int32_t start, int32_t end) {
    const int64_t n = (int64_t)pts.size();
    const int64_t span = end == -1 ? -1 : std::max<int64_t>(1, (int64_t)end - start);
    const int64_t first = std::max<int64_t>(start, 0);
    const int64_t stop = span == -1 ? n : std::min<int64_t>(n, first + span);
    int32_t best = -1;
    double best_d = 3.4028234663852886e38;
    for (int64_t i = first; i < stop; ++i) {
        const double dx = pts[i].x - qx, dy = pts[i].y - qy, dz = pts[i].z - qz;
        const double d = dx * dx + dy * dy + dz * dz;
        if (d < best_d) { best = (int32_t)i; best_d = d; }
    }
    return best;
}
double distance_along(const std::vector<Pt>& pts, int32_t index) {
    if (pts.empty() || index < 0) return 0.0;
    const size_t last = std::min<size_t>((size_t)index, pts.size() - 1);
    double total = 0.0;
    for (size_t i = 1; i <= last; ++i) {
        const double dx = pts[i - 1].x - pts[i].x, dy = pts[i - 1].y - pts[i].y, dz = pts[i - 1].z - pts[i].z;
        total += std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    return total;
}
std::string fmt1(double v) { return fmt("%.1f", v); }

void G6_CALL n_rec_request(g6_native_call* c, void*) {
    const uint32_t h = (uint32_t)c->args[0];
    if (g_recordings.count(h) && !g_rec_loading.count(h)) g_rec_loading[h] = world_now() + kRecordingLoadMs;
}
void G6_CALL n_rec_loaded(g6_native_call* c, void*) { c->ret[0] = rec_points(c->args[0]) ? 1 : 0; }
void G6_CALL n_rec_remove(g6_native_call* c, void*) { g_rec_loading.erase((uint32_t)c->args[0]); }
void G6_CALL n_rec_num_points(g6_native_call* c, void*) {  // 'uI>b': 0 first, the count when loaded
    auto* out = (int64_t*)(uintptr_t)c->args[1];
    if (out) *out = 0;
    if (const auto* p = rec_points(c->args[0])) {
        if (out) *out = (int64_t)p->size();
        c->ret[0] = 1;
    }
}
void G6_CALL n_rec_coord(g6_native_call* c, void*) {  // 'uiV>b': unsigned index compare
    const auto* p = rec_points(c->args[0]);
    const uint32_t i = (uint32_t)c->args[1];
    auto* out = (g6_vec3_packed*)(uintptr_t)c->args[2];
    if (out && ((uintptr_t)out & 15u) != 0) {
        std::fprintf(stderr, "[ERROR] WAYPOINT_RECORDING_GET_COORD: Vector3* out-param not 16-byte aligned\n");
        ++g_world_errors;
        return;
    }
    if (p && i < p->size()) {
        if (out) { out->x = (float)(*p)[i].x; out->y = (float)(*p)[i].y; out->z = (float)(*p)[i].z; out->w = 0.f; }
        c->ret[0] = 1;
    }
}
void G6_CALL n_rec_closest(g6_native_call* c, void*) {  // 'uwIqq>b': hash, coord 1-2, int* 3, start 4, end 5
    const auto* p = rec_points(c->args[0]);
    if (!p) return;
    const g6_vec3 q = vec_at(c->args + 1);
    const int32_t idx = closest_index(*p, q.x, q.y, q.z, i32(c->args[4]), i32(c->args[5]));
    if (auto* out = (int64_t*)(uintptr_t)c->args[3]) *out = (int64_t)(uint32_t)idx;
    c->ret[0] = idx >= 0 ? 1 : 0;
}
void G6_CALL n_rec_distance(g6_native_call* c, void*) {  // 'ui>f'
    const auto* p = rec_points(c->args[0]);
    c->ret[0] = g6_arg_float(p ? (float)distance_along(*p, i32(c->args[1])) : 0.f);
}
void G6_CALL n_rec_speed(g6_native_call* c, void*) {
    const auto* p = rec_points(c->args[0]);
    const int32_t i = i32(c->args[1]);
    c->ret[0] = g6_arg_float(p && i >= 0 && (size_t)i < p->size() ? (float)kRecordingSpeed : 0.f);
}

DriveTask new_task(const Ent& veh, int kind, uint64_t ped) {
    DriveTask t;
    t.kind = kind;
    t.ped = ped;
    t.x = veh.x; t.y = veh.y; t.z = veh.z;
    return t;
}
bool drives(const Ent* ped, const Ent* veh) { return ped && veh && !ped->vehicle && ped->in_vehicle == veh->h; }
void G6_CALL n_task_follow(g6_native_call* c, void*) {  // 24 slots: ped 0-1, vehicle 2-3, recording 4, style 5, start 6
    Ent* ped = ent(c->args);
    Ent* veh = ent(c->args + 2);
    const uint32_t rec = (uint32_t)c->args[4];
    const auto* p = rec_points(c->args[4]);
    if (!drives(ped, veh) || !p) {
        world_log("drive task refused " + hex(c->args[2]) + ": follow " + hex(rec, 8));
        return;
    }
    int32_t start = i32(c->args[6]);
    if (start == -1) start = closest_index(*p, veh->x, veh->y, veh->z, 0, -1);
    start = std::min(std::max(start, 0), (int32_t)p->size() - 1);
    DriveTask t = new_task(*veh, 1, ped->h);
    t.rec = rec; t.target = start; t.style = i32(c->args[5]);
    g_tasks[veh->h] = t;
    world_log("drive task follow " + hex(veh->h) + ": recording " + hex(rec, 8) + " from point " + std::to_string(start) +
              " style " + hex((uint32_t)t.style));
}
void G6_CALL n_task_goto(g6_native_call* c, void*) {  // 12 slots: ped, vehicle, coord 4-5, speed 6, flags 9, stop 10
    Ent* ped = ent(c->args);
    Ent* veh = ent(c->args + 2);
    if (!drives(ped, veh)) { world_log("drive task refused " + hex(c->args[2]) + ": goto"); return; }
    const g6_vec3 q = vec_at(c->args + 4);
    DriveTask t = new_task(*veh, 2, ped->h);
    t.tx = q.x; t.ty = q.y; t.tz = q.z;
    t.speed = f(c->args[6]); t.stop_range = f(c->args[10]); t.style = i32(c->args[9]);
    g_tasks[veh->h] = t;
    world_log("drive task goto " + hex(veh->h) + ": " + fmt1(q.x) + " " + fmt1(q.y) + " " + fmt1(q.z) + " speed " + fmt1(t.speed));
}
void G6_CALL n_task_wander(g6_native_call* c, void*) {  // ped, vehicle, speed 4, style 5, bool 6
    Ent* ped = ent(c->args);
    Ent* veh = ent(c->args + 2);
    if (!drives(ped, veh)) { world_log("drive task refused " + hex(c->args[2]) + ": wander"); return; }
    DriveTask t = new_task(*veh, 3, ped->h);
    t.speed = f(c->args[4]); t.style = i32(c->args[5]);
    g_tasks[veh->h] = t;
    world_log("drive task wander " + hex(veh->h) + ": speed " + fmt1(t.speed) + " style " + hex((uint32_t)t.style));
}
void G6_CALL n_cruise_speed(g6_native_call* c, void*) {  // reaches the task only when the ped drives a tasked vehicle
    const Ent* p = ent(c->args);
    if (p && p->in_vehicle && g_tasks.count(p->in_vehicle)) g_cruise[p->in_vehicle] = f(c->args[2]);
}
void G6_CALL n_driving_style(g6_native_call* c, void*) {
    const Ent* p = ent(c->args);
    if (p && !p->vehicle && !p->object) g_styles[p->h] = i32(c->args[2]);
}
template <int K> void G6_CALL n_driver_value(g6_native_call* c, void*) {
    const Ent* p = ent(c->args);
    if (p && !p->vehicle && !p->object) {
        auto it = g_driver.find(p->h);
        std::array<double, 3> v = it == g_driver.end() ? std::array<double, 3>{ 0.0, 0.0, 0.0 } : it->second;
        v[K] = f(c->args[2]);
        g_driver[p->h] = v;
    }
}
void G6_CALL n_override_speed(g6_native_call* c, void*) {
    const Ent* v = ent(c->args);
    if (v && v->vehicle) g_override[v->h] = f(c->args[2]);
}
void G6_CALL n_default_speed(g6_native_call* c, void*) {
    if (const Ent* v = ent(c->args)) g_override.erase(v->h);
}
void G6_CALL n_playback_pause(g6_native_call* c, void*) { if (const Ent* v = ent(c->args)) g_paused.insert(v->h); }
void G6_CALL n_playback_resume(g6_native_call* c, void*) { if (const Ent* v = ent(c->args)) g_paused.erase(v->h); }
void G6_CALL n_playback_progress(g6_native_call* c, void*) {
    const Ent* v = ent(c->args);
    auto it = v ? g_tasks.find(v->h) : g_tasks.end();
    c->ret[0] = (uint32_t)(it != g_tasks.end() && it->second.kind == 1 ? it->second.progress : -1);
}
void G6_CALL n_clear_vehicle_tasks(g6_native_call* c, void*) {
    Ent* v = ent(c->args);
    if (v && g_tasks.erase(v->h)) {
        v->vx = v->vy = v->vz = 0.f;
        world_log("drive tasks cleared " + hex(v->h));
    }
}

void G6_CALL n_blip_add(g6_native_call* c, void*) {  // 'uw>i'
    const int32_t id = g_next_blip++;
    const g6_vec3 p = vec_at(c->args + 1);
    g_blips[id] = MockBlip{ (uint32_t)c->args[0], 0, p.x, p.y, p.z, {} };
    world_log("blip " + std::to_string(id) + " added: style " + hex((uint32_t)c->args[0], 8) + " at " + fmt1(p.x) + " " +
              fmt1(p.y) + " " + fmt1(p.z));
    c->ret[0] = (uint32_t)id;
}
MockBlip* blip_of(uint64_t slot) {
    auto it = g_blips.find(i32(slot));
    return it == g_blips.end() ? nullptr : &it->second;
}
void G6_CALL n_blip_exists(g6_native_call* c, void*) { c->ret[0] = blip_of(c->args[0]) ? 1 : 0; }
void G6_CALL n_blip_coords(g6_native_call* c, void*) {
    const MockBlip* b = blip_of(c->args[0]);
    if (b) ret_vec(c, b->x, b->y, b->z); else ret_vec(c, 0.f, 0.f, 0.f);
}
void G6_CALL n_blip_set_coords(g6_native_call* c, void*) {
    if (MockBlip* b = blip_of(c->args[0])) { const g6_vec3 p = vec_at(c->args + 1); b->x = p.x; b->y = p.y; b->z = p.z; }
}
void G6_CALL n_blip_sprite(g6_native_call* c, void*) {
    if (MockBlip* b = blip_of(c->args[0])) b->sprite = (uint32_t)c->args[1];
}
void G6_CALL n_blip_modifier(g6_native_call* c, void*) {
    if (MockBlip* b = blip_of(c->args[0])) { b->mods.insert((uint32_t)c->args[1]); c->ret[0] = 1; }
}
// REMOVE_BLIP ('J>n'): the id through a pointer, read and written 32 bits wide like the game (0x145e53335 /
// 0x145e53355); 0 is written back only when a blip was removed.
void G6_CALL n_blip_remove(g6_native_call* c, void*) {
    int32_t* p = reinterpret_cast<int32_t*>(static_cast<uintptr_t>(c->args[0]));
    if (!p) return;
    const int32_t id = *p;
    if (g_blips.erase(id)) {
        world_log("blip " + std::to_string(id) + " removed");
        *p = 0;
    }
}

void reset_race() {
    make_recordings();
    g_rec_loading.clear(); g_tasks.clear(); g_override.clear(); g_cruise.clear(); g_paused.clear();
    g_styles.clear(); g_driver.clear(); g_blips.clear();
    g_next_blip = 1;
    g_drive_last = 0;
}

// Move every vehicle with a drive task by the time since the last call (mock_race.step in Python).
void drive_step() {
    const uint64_t now = world_now();
    const double dt = (double)(now - g_drive_last) / 1000.0;
    g_drive_last = now;
    for (auto it = g_tasks.begin(); it != g_tasks.end();) {
        DriveTask& t = it->second;
        Ent* veh = by_handle(it->first);
        if (!veh) { it = g_tasks.erase(it); continue; }
        if ((float)t.x != veh->x || (float)t.y != veh->y || (float)t.z != veh->z) {  // moved by SET_ENTITY_COORDS
            t.x = veh->x; t.y = veh->y; t.z = veh->z;
        }
        if (t.kind == 3 || veh->frozen || g_paused.count(it->first)) {
            veh->vx = veh->vy = veh->vz = 0.f;
            ++it;
            continue;
        }
        double dx = 0, dy = 0, dz = 0, speed = 0;
        bool done = false;
        if (t.kind == 1) {
            const std::vector<Pt>& pts = g_recordings[t.rec];
            auto o = g_override.find(it->first);
            auto cr = g_cruise.find(it->first);
            speed = o != g_override.end() ? o->second : cr != g_cruise.end() ? cr->second : kRecordingSpeed;
            double budget = speed * dt;
            while (budget > 0.0 && (size_t)t.target < pts.size()) {
                const Pt& p = pts[t.target];
                const double ex = p.x - t.x, ey = p.y - t.y, ez = p.z - t.z;
                const double d = std::sqrt(ex * ex + ey * ey + ez * ez);
                if (d <= budget) {
                    t.x = p.x; t.y = p.y; t.z = p.z;
                    budget -= d;
                    t.progress = t.target;
                    ++t.target;
                    if (d > 0.0) { dx = ex / d; dy = ey / d; dz = ez / d; }
                } else {
                    const double k = budget / d;
                    t.x = t.x + ex * k; t.y = t.y + ey * k; t.z = t.z + ez * k;
                    dx = ex / d; dy = ey / d; dz = ez / d;
                    budget = 0.0;
                }
            }
            done = (size_t)t.target >= pts.size();
        } else {
            const double ex = t.tx - t.x, ey = t.ty - t.y, ez = t.tz - t.z;
            const double d = std::sqrt(ex * ex + ey * ey + ez * ez);
            speed = t.speed;
            const double step_m = speed * dt;
            if (d > 0.0) {
                dx = ex / d; dy = ey / d; dz = ez / d;
                const double k = std::min(step_m, d) / d;
                t.x = t.x + ex * k; t.y = t.y + ey * k; t.z = t.z + ez * k;
            }
            const double rx = t.tx - t.x, ry = t.ty - t.y, rz = t.tz - t.z;
            done = std::sqrt(rx * rx + ry * ry + rz * rz) <= t.stop_range;
        }
        set_pos(*veh, (float)t.x, (float)t.y, (float)t.z);
        if (dx != 0.0 || dy != 0.0) {
            double hd = std::fmod((180.0 / kPi) * std::atan2(-dx, dy), 360.0);
            if (hd < 0) hd += 360.0;
            veh->heading = (float)(hd + 0.0);
        }
        if (done) {
            veh->vx = veh->vy = veh->vz = 0.f;
            world_log("drive task done " + hex(it->first));
            it = g_tasks.erase(it);
        } else {
            veh->vx = (float)(dx * speed); veh->vy = (float)(dy * speed); veh->vz = (float)(dz * speed);
            ++it;
        }
    }
}

} // namespace

void fire(const Event& ev) {
    switch (ev.kind) {
    case Ev::Input: {
        g6ie_input in{};
        in.type = (uint8_t)ev.in_type; in.slot = (uint8_t)ev.in_slot; in.code = (uint16_t)ev.in_code;
        const uint64_t until = world_now() + ev.hold;
        auto it = std::find_if(g_in_held.begin(), g_in_held.end(), [&](const HeldIn& h) { return g6ie_input_eq(&h.in, &in); });
        if (it != g_in_held.end()) it->until = until; else g_in_held.push_back({ in, until });
        push_input();
        break;
    }
    case Ev::Axis: {
        g6ie_input in{};
        in.type = (uint8_t)ev.in_type; in.slot = (uint8_t)ev.in_slot; in.code = (uint16_t)ev.in_code;
        g_ramps.erase(std::remove_if(g_ramps.begin(), g_ramps.end(), [&](const Ramp& r) { return g6ie_input_eq(&r.in, &in); }), g_ramps.end());
        g_ramps.push_back({ in, ev.from, ev.to, world_now(), ev.hold });
        run_ramps(world_now());
        push_input();
        break;
    }
    case Ev::Focus: g_gate = ev.n ? (g_gate & ~G6_INPUT_GATE_UNFOCUSED) : (g_gate | G6_INPUT_GATE_UNFOCUSED); push_input(); break;
    case Ev::Menu: g_gate = ev.n ? (g_gate | G6_INPUT_GATE_MENU) : (g_gate & ~G6_INPUT_GATE_MENU); push_input(); break;
    case Ev::Page: g6_mock_input_page(ev.n ? 1 : 0); if (ev.n == 2) g6_mock_input_page_version(2); break;
    case Ev::Press: {
        g_just_pressed.push_back(ev.n);
        const uint64_t until = world_now() + ev.hold;
        auto it = std::find_if(g_held.begin(), g_held.end(), [&](const Held& h) { return h.ctl == ev.n; });
        if (it != g_held.end()) it->until = until; else g_held.push_back({ ev.n, until });
        break;
    }
    case Ev::Damage: {
        Ent* p = by_handle(kPlayer);
        if (!p) break;
        // ev.n is validated as 0..INT32_MAX at parse time; subtract in 64 bits so the clamp sees the true value.
        auto hurt = [&](Ent* e) { e->health = (int32_t)std::max<int64_t>(0, (int64_t)e->health - ev.n); };
        if (!p->invincible) hurt(p);
        if (p->in_vehicle)
            if (Ent* v = by_handle(p->in_vehicle); v && !v->invincible) hurt(v);
        break;
    }
    case Ev::Wanted: g_wanted = ev.n; break;
    case Ev::Waypoint: g_waypoint = true; g_wp[0] = ev.x; g_wp[1] = ev.y; g_wp[2] = ev.z; break;
    case Ev::Vehicle: {
        Ent* p = by_handle(kPlayer);
        if (!p) break;
        if (ev.n == G6_SEAT_NONE) {
            p->in_vehicle = 0;
            g6_mock_vehicle_seat(G6_SEAT_NONE, 0, 0);
            break;
        }
        const bool heli = ev.n == G6_SEAT_AIRCRAFT_PILOT;
        uint64_t& h = heli ? g_scn_heli : g_scn_car;
        if (!h || !by_handle(h)) {   // a vehicle at the player, not script-owned (the world's own)
            h = spawn(true, g6_model_key(heli ? "buzzard" : "adder"), p->x, p->y, p->z, p->heading);
            g_ents.back().aircraft = heli;
            p = by_handle(kPlayer);   // spawn() may have moved every entity (vector growth)
        }
        const Ent* v = by_handle(h);
        p->in_vehicle = v->h;
        p->x = v->x; p->y = v->y; p->z = v->z;
        seat_player(*v, ev.n == G6_SEAT_PASSENGER ? 0 : -1);
        break;
    }
    case Ev::Pause: g6_mock_vehicle_pause(ev.n); break;
    case Ev::Pedal: g6_mock_vehicle_pedal(ev.x); break;
    case Ev::Phone:
        if (ev.n == 0) g6_mock_ui_app_set(G6_APP_CELLPHONE, 0, 0, 0);
        else g6_mock_ui_app_set(G6_APP_CELLPHONE, 1, 1, ev.n == 2 ? ev.in_code : 0u);
        break;
    }
}

bool install(const g6_host_api* mock) {
    g_mock = mock;
    g_ents.clear();
    g_models.clear();
    g_cells.clear();
    g_just_pressed.clear();
    g_held.clear();
    g_just_released.clear();
    g_next_handle = kPlayer;
    g_world_errors = 0;
    g_wanted = 0; g_max_wanted = 5;
    g_waypoint = false;
    g_wp[0] = g_wp[1] = g_wp[2] = 0.f;
    g_clock = 12 * 3600;
    g_clock_paused = false;
    g_time_scale = 1.f;
    g_objective.clear();
    g_objective_flag = false; g_objective_timed = false; g_objective_until = 0;
    g_spinner_on = false; g_spinner_text.clear();
    g_ds.clear(); g_ds_next = 1; g_ds_open = true;
    g_blackboard.clear(); g_decor_types.clear(); g_decors.clear(); g_relationship_groups.clear();
    g_draw_last_rect.clear(); g_draw_last_sprite.clear();
    g_in_held.clear(); g_ramps.clear(); g_gate = 0;
    for (auto& p : g_axis) for (float& v : p) v = 0.f;
    g6_mock_input_reset();
    g6_mock_vehicle_reset();
    g_scn_car = g_scn_heli = 0;
    reset_race();
    spawn(false, g6_model_key("player_zero"), -1000.f, -2000.f, 15.f, 0.f);  // player ped, handle 0x100
    const struct { uint64_t hash; g6_mock_native_fn fn; } fakes[] = {
        // seed (GTA V) hashes, kept for the raw-native examples and tests
        { 0x4EDE34FBADD967A6ull, n_wait },           { 0xD24D37CC275948CCull, n_get_hash_key },
        { 0x9CD27B0045628463ull, n_game_timer },     { 0xD80958FC74E988A6ull, n_player_ped },
        { 0x4F8644AF03D0E0D6ull, n_player_id },      { 0x7239B21A38F536BAull, n_exists },
        { 0x3FEF770D40960D5Aull, n_coords },         { 0x06843DA7060A026Bull, n_set_coords },
        { 0xE83D4F9BA2A38914ull, n_heading },        { 0xEEF059FAD016D209ull, n_health },
        { 0x963D27A58DF860ACull, n_request_model },  { 0x98A4EB5D89A0C952ull, n_model_loaded },
        { 0xE532F5D78798DAABull, n_release_model },  { 0xAF35D0D2583051B0ull, n_create_vehicle },
        { 0x580417101DDB492Full, n_just_pressed },
        // observed GTA VI hashes used by the script layer (sdk/docs/script_layer.md)
        { 0x096275889B8E0EE0ull, n_player_ped },     { 0xD42BD6EB2E0F1677ull, n_exists },
        { 0x47E385B0D957C8D4ull, n_player_id },  // GET_PLAYER_INDEX (observed; the handler returns 0)
        { 0xA86D5F069399F44Dull, n_coords },         { 0xC230DD956E2F5507ull, n_heading },
        { 0xCF2B9C0645C4651Bull, n_set_heading },    { 0x82368787EA73C0F7ull, n_health },
        { 0x15D757606D170C3Cull, n_max_health },     { 0xAC2767ED8BDFAB15ull, n_set_health },
        { 0xA5C38736C426FCB8ull, n_set_invincible }, { 0x7D9EFB7AD6B19754ull, n_freeze },
        { 0x1794B4FCC84D812Full, n_set_visible },    { 0xFFC96ECB7FA404CAull, n_is_visible },
        { 0x1C99BB7B6E96D16Full, n_set_velocity },   { 0xFB6BA510A533DF81ull, n_speed },
        { 0x2412D9C05BB09B97ull, n_forward },        { 0xDA76A9F39210D365ull, n_model_of },
        { 0x7D5B1F88E7504BBAull, n_is_dead },        { 0x1899F328B0E12848ull, n_offset },
        { 0xB128377056A54E2Aull, n_set_can_ragdoll }, { 0x997ABD671D25CA0Bull, n_in_any_vehicle },
        { 0x6094AD011A2EA87Dull, n_vehicle_using },  { 0xF75B0D629E1C063Dull, n_set_into_vehicle },
        { 0x79811282A9D1AE56ull, n_set_fixed },      { 0xFA28FE3A6246FC30ull, n_request_model },
        { 0x1283B8B89DD5D1B6ull, n_model_loaded },   { 0x4AD96EF928BD4F9Aull, n_release_model },
        { 0x392C8D8E07B70EFCull, n_model_valid },    { 0x0A3720F162A033C9ull, n_request_collision },
        { 0x202B1BBFC6AB5EE4ull, n_waypoint_active }, { 0x29B30D07C3F7873Bull, n_waypoint_coords },
        { 0x2A29CA9A6319E6ABull, n_ground_z },       { 0x9682AF6050854856ull, n_set_time_scale },
        { 0x4F67E8ECA7D3F667ull, n_game_timer },     { 0xC82CF208C2B19199ull, n_clock_hours },
        { 0x4E162231B823DBBFull, n_clock_minutes },  { 0xB6101ABE62B5F080ull, n_clock_seconds },
        { 0x3A52C59FFB2DEED8ull, n_set_clock },      { 0xAB7C251C7701D336ull, n_add_clock },
        { 0x4D1A590C92BF377Eull, n_pause_clock },    { 0xF3A21BCD95725A4Aull, n_pressed },
        { 0x50F940259D3841E6ull, n_just_released },  { 0x648EE3E7F38877DDull, n_released },
        { 0xFE99B66D079CF6BCull, n_nop },            { kTestEcho, n_test_echo },
        { 0xABC532F9098BFD9Dull, n_wanted },         { 0x4E4B996C928C7AA6ull, n_clear_wanted },
        { 0xD04CFAD1E2B7984Aull, n_max_wanted },     { 0x28A4BD2CEE236E19ull, n_set_max_wanted },
        // scenario points ('h', G-099): _GET_REGISTERED_SCENARIO_POINT, DOES_SCENARIO_POINT_EXIST
        { 0xE3A0EFAFF3DFE27Bull, n_registered_scenario_point }, { 0x841475AC96E794D1ull, n_scenario_point_exists },
        // in/out Entity* natives (G-084)
        { 0x4CD38C78BD19A497ull, n_delete_entity },  { 0xCC0EF140F99365C5ull, n_delete_entity },
        { 0xE20A909D8C4A70F8ull, n_delete_entity },  { 0x931914268722C263ull, n_delete_entity },
        { 0x4971D2F8162B9674ull, n_no_longer_needed }, { 0x2595DD4236549CE3ull, n_no_longer_needed },
        { 0x629BFA74418D6239ull, n_no_longer_needed }, { 0x3AE22DEB5BA5A3E6ull, n_no_longer_needed },
        // _UILOG cached objective (G-087): SET ('T'), PRINT, CLEAR
        { 0x0CB5D1E14473D8A5ull, n_objective_set }, { 0xE9990552DEC71600ull, n_objective_print },
        { 0xDFF0D417277B41F8ull, n_objective_clear }, { 0x7F78CD75CC4539E4ull, n_busyspinner_text },
        { 0xB6969AE552C6E537ull, n_objective_displayed },
        // busy spinner (G-087) and DATABINDING under ScriptDatastoreRoot (G-121)
        { 0x58F441B90EA84D06ull, n_busyspinner_off },  { 0x823BF7B1DF613A21ull, n_busyspinner_is_on },
        { 0xD7DB94AB78E8EBE4ull, n_ds_add_from_path }, { 0x98BB14345BB68257ull, n_ds_add_container },
        { 0x267F9527F4350ADEull, n_ds_add_int },       { 0xEEE019373C7A9589ull, n_ds_add_float },
        { 0xBC95D3AE2ECA70D6ull, n_ds_add_bool },      { 0x335C3F6B3766B8D9ull, n_ds_write_int },
        { 0xDF504BECEB15DA93ull, n_ds_write_float },   { 0xAB888B4B91046770ull, n_ds_write_bool },
        { 0x570784D782597512ull, n_ds_read_int },      { 0x5EEFBD4B6D7CD6EBull, n_ds_read_bool },
        { 0x0AE9938D0541F2DAull, n_ds_remove },
        // script entity registry (findings 32): _GET_REGISTERED_PED / VEHICLE / TRAIN / PROP / PICKUP / WEAPON_PICKUP /
        // PERSCHAR_PED / PERSCHAR / VOLUME
        { 0x4CF27CB4CA538E0Dull, n_registered_ped },  { 0x756CD37D14B03371ull, n_registered_vehicle },
        { 0x58B552E6A5652281ull, n_registered_train }, { 0x1660AC5AAF47CE2Eull, n_registered_prop },
        { 0x29454F052443C9EBull, n_registered_pickup }, { 0xD4DC75D4B87334BAull, n_registered_weapon_pickup },
        { 0x5E355622C5AF21D1ull, n_registered_perschar_ped }, { 0xBD3BAFF6D642EFC4ull, n_registered_perschar },
        { 0xD9711FCEA997E8F7ull, n_registered_volume },
        // 2D draw builder (findings 34): _DRAW_RECT, _DRAW_SPRITE_WITH_UV
        { 0x2A73138A3AA3F3CCull, n_draw_rect },      { 0x5D318F9A72B2464Full, n_draw_sprite },
        { 0x48B3886C1358D0D5ull, n_control_shake },
        // SET_PLAYER_WANTED_LEVEL, _SET_PED_BLACKBOARD_HASH, DECOR_REGISTER, DECOR_SET_STRING, TASK_REACT,
        // ADD_RELATIONSHIP_GROUP, REMOVE_RELATIONSHIP_GROUP
        { 0xC827D3A0773681A1ull, n_set_wanted },     { 0xA762C9D6CF165E0Dull, n_blackboard_hash },
        { 0x0B253D644E3C36B3ull, n_decor_register }, { 0x0671C1A3FF7AFDFCull, n_decor_set_string },
        { 0xC4C32C31920E1B70ull, n_task_react },     { 0x387E306529592436ull, n_add_relationship_group },
        { 0xB6BA2444AB393DA2ull, n_remove_relationship_group },
        // race (sdk/docs/race.md): waypoint recordings, drive tasks, driver setup, blips
        { 0x9EEFB62EB27B5792ull, n_rec_request },    { 0xCB4E8BE8A0063C5Dull, n_rec_loaded },
        { 0xFF1B8B4AA1C25DC8ull, n_rec_remove },     { 0x5343532C01A07234ull, n_rec_num_points },
        { 0x2FB897405C90B361ull, n_rec_coord },      { 0xB629A298081F876Full, n_rec_closest },
        { 0xA5B769058763E497ull, n_rec_distance },   { 0x005622AEBC33ACA9ull, n_rec_speed },
        { 0x3123FAA6DB1CF7EDull, n_task_follow },    { 0xE2A2AA2F659D77A7ull, n_task_goto },
        { 0x480142959D337D00ull, n_task_wander },    { 0x5C9B84BD7D31D908ull, n_cruise_speed },
        { 0xDACE1BE37D88AF67ull, n_driving_style },  { 0xDED5AF5A0EA4B297ull, n_driver_value<0> },
        { 0xB195FFA8042FC5C3ull, n_driver_value<1> }, { 0xA731F608CA104E3Cull, n_driver_value<2> },
        { 0x121F0593E0A431D7ull, n_override_speed }, { 0x5CEB25A7D2848963ull, n_default_speed },
        { 0x8A4E6AC373666BC5ull, n_playback_pause }, { 0xDC04FCAA7839D492ull, n_playback_resume },
        { 0x9824CFF8FC66E159ull, n_playback_progress }, { 0x141BC64C8D7C5529ull, n_clear_vehicle_tasks },
        { 0x554D9D53F696D002ull, n_blip_add },       { 0xCD82FA174080B3B1ull, n_blip_exists },
        { 0x201C319797BDA603ull, n_blip_coords },    { 0x4FF674F5E23D49CEull, n_blip_set_coords },
        { 0x74F74D3207ED525Cull, n_blip_sprite },    { 0x662D364ABF16DE2Full, n_blip_modifier },
        { 0xF2C3C9DA47AAA54Aull, n_blip_remove },
    };
    for (const auto& fk : fakes)
        if (g6_mock_register_native(fk.hash, fk.fn, nullptr) != G6_OK) return false;
    return true;
}

bool parse_event(const char* kind, const char* spec, Event& out, std::string& err) {
    out = Event{ 0, Ev::Press, 0, 0.f, 0.f, 0.f, 0 };
    if (!kind || !spec) { err = "missing value"; return false; }
    parse_at(spec, out.at);
    if (!std::strcmp(kind, "press") && (!std::strncmp(spec, "PAD", 3) || !std::strncmp(spec, "KEY_", 4))) {
        g6ie_input in{};
        uint64_t hold = 0;
        if (!parse_token(spec, std::strcspn(spec, "@"), in) || !std::strchr(spec, '@') || !parse_hold(spec, hold)) {
            err = std::string("bad --press ") + spec + " (want PAD_RB@MS[+HOLD], PAD_LT@MS or KEY_PGUP@MS[+HOLD])";
            return false;
        }
        out.kind = Ev::Input;
        out.hold = hold;
        out.in_type = in.type; out.in_slot = in.slot; out.in_code = in.code;
        return true;
    }
    if (!std::strcmp(kind, "axis")) {
        const char* eq = std::strchr(spec, '=');
        const char* at = std::strchr(spec, '@');
        g6ie_input in{};
        uint64_t ramp = 0;
        float from = 0.f, to = 0.f;
        bool ok = eq && at && eq < at && parse_token(spec, size_t(eq - spec), in) && in.type == G6IE_IN_AXIS && parse_hold(spec, ramp);
        if (ok) {
            const std::string v(eq + 1, at);
            char* end = nullptr;
            from = std::strtof(v.c_str(), &end);
            if (end && *end == ':') to = std::strtof(end + 1, &end); else to = from;
            ok = end && *end == '\0' && end != v.c_str() && std::isfinite(from) && std::isfinite(to);
            if (ok && to == from) from = to;
        }
        if (!ok) { err = std::string("bad --axis ") + spec + " (want PAD_LT=V@MS or PAD_LT=FROM:TO@MS+RAMP)"; return false; }
        out.kind = Ev::Axis;
        out.hold = ramp;
        out.from = from; out.to = to;
        out.in_type = in.type; out.in_slot = in.slot; out.in_code = in.code;
        return true;
    }
    if (!std::strcmp(kind, "focus") || !std::strcmp(kind, "input-menu") || !std::strcmp(kind, "larp-page")) {
        const bool page2 = kind[0] == 'l' && spec[0] == '2';   /* --larp-page 2@MS: the page with extension 2 */
        if ((spec[0] != '0' && spec[0] != '1' && !page2) || spec[1] != '@') { err = std::string("bad --") + kind + " " + spec + " (want 0@MS or 1@MS)"; return false; }
        out.kind = kind[0] == 'f' ? Ev::Focus : kind[0] == 'i' ? Ev::Menu : Ev::Page;
        out.n = spec[0] - '0';
        return true;
    }
    if (!std::strcmp(kind, "vehicle")) {
        const char* at = std::strchr(spec, '@');
        const std::string v = at ? std::string(spec, at) : std::string();
        out.kind = Ev::Vehicle;
        if (v == "driver") out.n = G6_SEAT_DRIVER;
        else if (v == "passenger") out.n = G6_SEAT_PASSENGER;
        else if (v == "pilot") out.n = G6_SEAT_AIRCRAFT_PILOT;
        else if (v == "exit") out.n = G6_SEAT_NONE;
        else { err = std::string("bad --vehicle ") + spec + " (want driver|passenger|pilot|exit@MS)"; return false; }
        return true;
    }
    if (!std::strcmp(kind, "phone")) {
        const char* at = std::strrchr(spec, '@');
        const std::string v = at ? std::string(spec, at) : std::string();
        out.kind = Ev::Phone;
        if (!at || v.empty()) { err = std::string("bad --phone ") + spec + " (want open|close|SCREEN@MS)"; return false; }
        if (v == "close") out.n = 0;
        else if (v == "open") out.n = 1;
        else {
            out.n = 2;
            if (v.size() > 2 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
                char* end = nullptr;
                const unsigned long long h = std::strtoull(v.c_str() + 2, &end, 16);
                if (*end || h == 0 || h > 0xFFFFFFFFull) { err = std::string("bad --phone hash ") + spec; return false; }
                out.in_code = static_cast<std::uint32_t>(h);
            } else {
                out.in_code = g6_joaat(v.c_str());
            }
        }
        return true;
    }
    if (!std::strcmp(kind, "pause")) {
        if ((spec[0] != '0' && spec[0] != '1') || spec[1] != '@') { err = std::string("bad --pause ") + spec + " (want 0@MS or 1@MS)"; return false; }
        out.kind = Ev::Pause;
        out.n = spec[0] - '0';
        return true;
    }
    if (!std::strcmp(kind, "pedal")) {
        char* end = nullptr;
        const float v = std::strtof(spec, &end);
        if (end == spec || *end != '@' || !std::isfinite(v) || v < -1.f || v > 1.f) {
            err = std::string("bad --pedal ") + spec + " (want V@MS with -1 <= V <= 1)";
            return false;
        }
        out.kind = Ev::Pedal;
        out.x = v;
        return true;
    }
    if (!std::strcmp(kind, "press")) {
        int32_t ctl = 0;
        uint64_t hold = 0;
        if (!parse_control(spec, ctl) || !parse_hold(spec, hold)) {
            err = std::string("bad --press ") + spec + " (want INPUT_NAME@MS[+HOLD] or N@MS[+HOLD])";
            return false;
        }
        out.kind = Ev::Press;
        out.n = ctl;
        out.hold = hold;
        return true;
    }
    if (!std::strcmp(kind, "damage") || !std::strcmp(kind, "wanted")) {
        char* end = nullptr;
        const long long n = std::strtoll(spec, &end, 10);
        if (end == spec || (*end != '@' && *end != '\0') || n < 0 || n > INT32_MAX) {
            err = std::string("bad --") + kind + " " + spec + " (want N@MS with 0 <= N <= 2147483647)";
            return false;
        }
        out.kind = kind[0] == 'd' ? Ev::Damage : Ev::Wanted;
        out.n = (int32_t)n;
        return true;
    }
    if (!std::strcmp(kind, "waypoint")) {
        float x = 0.f, y = 0.f, z = 0.f;
        unsigned long long at = 0;
        if (std::sscanf(spec, "%f,%f,%f@%llu", &x, &y, &z, &at) != 4) {
            err = std::string("bad --waypoint ") + spec + " (want X,Y,Z@MS)";
            return false;
        }
        out.kind = Ev::Waypoint;
        out.at = (uint64_t)at;
        out.x = x; out.y = y; out.z = z;
        return true;
    }
    err = std::string("unknown event kind ") + kind;
    return false;
}

void end_tick() {
    drive_step();  // AI cars on their drive tasks (after g6_mock_step moved the clock)
    g_just_pressed.clear();
    g_just_released.clear();
    for (auto it = g_held.begin(); it != g_held.end();) {
        if (it->until <= world_now()) { g_just_released.push_back(it->ctl); it = g_held.erase(it); }
        else ++it;
    }
    const std::size_t held = g_in_held.size(), ramps = g_ramps.size();
    g_in_held.erase(std::remove_if(g_in_held.begin(), g_in_held.end(), [](const HeldIn& h) { return h.until <= world_now(); }),
                    g_in_held.end());
    run_ramps(world_now());
    if (held || ramps) push_input();
}

uint64_t now_ms() { return world_now(); }
int world_errors() { return g_world_errors; }
std::size_t entity_count() { return g_ents.size(); }

Player player() {
    Player out{};
    const Ent* p = by_handle(kPlayer);
    if (!p) return out;
    out.exists = true;
    out.health = p->health;
    out.max_health = p->max_health;
    out.invincible = p->invincible;
    out.can_ragdoll = p->can_ragdoll;
    out.x = p->x; out.y = p->y; out.z = p->z;
    if (const Ent* v = p->in_vehicle ? by_handle(p->in_vehicle) : nullptr) {
        out.vehicle = v->h;
        out.vehicle_health = v->health;
    }
    return out;
}
int32_t wanted_level() { return g_wanted; }
int32_t max_wanted_level() { return g_max_wanted; }
float time_scale() { return g_time_scale; }
void set_datastore_open(bool open) { g_ds_open = open; }
int64_t clock_seconds() { return g_clock; }
bool clock_paused() { return g_clock_paused; }

void print_summary(std::FILE* out) {
    if (const Ent* p = by_handle(kPlayer))
        std::fprintf(out, "world: player health %d/%d invincible %d ragdoll %d at %.1f %.1f %.1f; wanted %d/%d; "
                          "clock %02lld:%02lld:%02lld%s; time scale %.2f\n",
                     p->health, p->max_health, p->invincible ? 1 : 0, p->can_ragdoll ? 1 : 0, p->x, p->y, p->z,
                     g_wanted, g_max_wanted, (long long)(g_clock / 3600), (long long)(g_clock / 60 % 60),
                     (long long)(g_clock % 60), g_clock_paused ? " (paused)" : "", g_time_scale);
}

} // namespace g6mock

// ---------------------------------------------------------------- mock UI driver
namespace g6mock {

bool parse_ui_event(const char* kind, const char* spec, UiEvent& out, std::string& err) {
    out = UiEvent{ 0, UiEv::Click, {}, {} };
    if (!kind || !spec) { err = "missing value"; return false; }
    const std::string s = spec;
    const std::size_t at_pos = s.rfind('@');
    if (at_pos == std::string::npos || at_pos == 0 || at_pos + 1 >= s.size()) {
        err = std::string("bad --") + kind + " " + s + " (want ...@MS)";
        return false;
    }
    char* end = nullptr;
    out.at = std::strtoull(s.c_str() + at_pos + 1, &end, 10);
    if (!end || *end != '\0') { err = std::string("bad --") + kind + " " + s + " (MS is not a number)"; return false; }
    out.label = s.substr(0, at_pos);
    if (!std::strcmp(kind, "ui-click")) {
        out.kind = UiEv::Click;
        return true;
    }
    if (!std::strcmp(kind, "ui-set")) {
        const std::size_t eq = out.label.find('=');
        if (eq == std::string::npos || eq == 0) { err = "bad --ui-set " + s + " (want LABEL=VALUE@MS)"; return false; }
        out.kind = UiEv::Set;
        out.value = out.label.substr(eq + 1);
        out.label.resize(eq);
        return true;
    }
    if (!std::strcmp(kind, "ui-menu")) {
        if (out.label != "0" && out.label != "1") { err = "bad --ui-menu " + s + " (want 0@MS or 1@MS)"; return false; }
        out.kind = UiEv::Menu;
        return true;
    }
    err = std::string("unknown UI event kind ") + kind;
    return false;
}

void fire_ui(const UiEvent& ev) {
    switch (ev.kind) {
    case UiEv::Click: g6_mock_ui_click(ev.label.c_str()); break;
    case UiEv::Set: g6_mock_ui_set(ev.label.c_str(), ev.value.c_str()); break;
    case UiEv::Menu: g6_mock_ui_set_menu_open(ev.label == "1" ? 1 : 0); break;
    }
}

void UiLog::add(std::uint64_t ms, const std::string& transcript) {
    ++frames_;
    last_ = transcript;
    if (!runs_.empty() && !runs_.back().closed && runs_.back().transcript == transcript) runs_.back().last = ms;
    else runs_.push_back({ ms, ms, transcript, false });
}

bool UiLog::contains(const std::string& text) const {
    for (const Run& r : runs_)
        if (r.transcript.find(text) != std::string::npos) return true;
    return false;
}

std::string UiLog::text() const {
    std::string out;
    for (const Run& r : runs_) {
        out += "@ " + std::to_string(r.first);
        if (r.last != r.first) out += "-" + std::to_string(r.last);
        out += " ms\n" + r.transcript;
    }
    return out;
}

int draw_ui_frame(std::uint64_t ms, UiLog& log) {
    const int ran = g6_mock_ui_frame();
    if (ran > 0) log.add(ms, g6_mock_ui_transcript());
    else log.gap();
    return ran;
}

std::string ui_problems(bool check_registered) {
    std::string out;
    char line[200];
    if (const int n = g6_mock_ui_errors()) {
        std::snprintf(line, sizeof line, "%d unbalanced UI call(s)\n", n);
        out += line;
    }
    if (const int n = g6_mock_ui_pending()) {
        std::snprintf(line, sizeof line, "%d UI interaction(s) never reached a widget (label typo, or the widget was not drawn)\n", n);
        out += line;
    }
    if (check_registered) {
        if (const int n = g6_mock_ui_registered()) {
            std::snprintf(line, sizeof line, "%d UI frame(s) left registered after unload\n", n);
            out += line;
        }
    }
    return out;
}

std::string read_ui_log(const std::string& path, bool& ok) {
    ok = false;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    std::string text;
    char buf[4096];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    while (!text.empty() && text[0] == '#') {
        const std::size_t nl = text.find('\n');
        text.erase(0, nl == std::string::npos ? text.size() : nl + 1);
    }
    ok = true;
    return text;
}

std::string compare_ui_log(const std::string& got, const std::string& path) {
    bool ok = false;
    const std::string want = read_ui_log(path, ok);
    if (!ok) return "cannot read " + path;
    if (want == got) return {};
    std::size_t a = 0, b = 0, line = 1;
    while (a < got.size() && b < want.size()) {
        const std::size_t ea = got.find('\n', a), eb = want.find('\n', b);
        const std::string la = got.substr(a, ea == std::string::npos ? std::string::npos : ea - a);
        const std::string lb = want.substr(b, eb == std::string::npos ? std::string::npos : eb - b);
        if (la != lb) return "line " + std::to_string(line) + ": got \"" + la + "\", " + path + " has \"" + lb + "\"";
        if (ea == std::string::npos || eb == std::string::npos) break;
        a = ea + 1;
        b = eb + 1;
        ++line;
    }
    return got.size() < want.size() ? "got " + std::to_string(line) + " line(s); " + path + " has more"
                                     : "got more lines than " + path + " (" + std::to_string(line) + ")";
}

} // namespace g6mock
