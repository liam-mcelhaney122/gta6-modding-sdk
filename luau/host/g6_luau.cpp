// g6_luau.cpp — Luau host implementation (see g6_luau.h).
// Builds against Luau (https://github.com/luau-lang/luau) VM + Compiler, tag pinned by
// G6_LUAU_TAG in sdk/CMakeLists.txt. Build without cmake: sdk/luau/build.cmd.

#include "g6_luau.h"

#include "lua.h"
#include "lualib.h"
#include "luacode.h"

#include "../../runtime/src/ui_draw_check.h"

#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr const char* kHostKey = "g6.host";
constexpr int         kNativeRefTag = 1;  // userdata tag: native.call only accepts what native.resolve made

struct NativeRef {
    uint64_t         hash = 0;
    g6_native_handle handle = nullptr;
    bool             verified = false;
    bool             observed = false;  // re-db status "observed": callable under a mod's opt-in (native.allowObserved)
    char             sig[48] = {};
    char             name[64] = {};
};

struct Script {
    std::string name;
    int         thread_ref = 0;
    lua_State*  thread = nullptr;
    uint64_t    wake_at = 0;
    bool        started = false;
    bool        done = false;
    bool        cancelled = false;  // cancelled while running: finished by g6_luau_tick after it yields
};

struct UiFrame {
    g6_luau_host* host = nullptr;   // owner
    std::string name;
    int fn_ref = 0;
    int thread_ref = 0;
    lua_State* thread = nullptr;
    g6_ui_id id = 0;
    int errors = 0;
    bool removed = false;
};


} // namespace

struct g6_luau_host {
    const g6_host_api*  api = nullptr;
    lua_State*          L = nullptr;
    std::string         lib_dir, mods_dir;
    bool                allow_unverified = false;
    // Per-mod opt-in to named "observed" natives (native.allowObserved, sdk/docs/race.md "Status opt-in", G-085):
    // owner -> native hashes. It never changes allow_unverified and never admits an "unverified" (seed) native.
    std::map<std::string, std::set<uint64_t>> observed_grants;
    std::vector<Script> scripts;
    std::unordered_map<std::string, int> module_cache;  // name -> registry ref
    std::string         current_mod_dir;
    std::string         current_script;  // log source while a script thread runs
    std::vector<int>    stop_refs;       // script.onStop handlers (registry refs)
    bool                stopped = false; // the stop event was raised
    // UI (@gta6/ui): frame callbacks run on the host's render thread, so every VM entry takes `vm`.
    std::recursive_timed_mutex vm;
    const g6_ui_api*    ui = nullptr;    // g6_ui_get(api); NULL on a host older than API 0.3
    const g6_ui_draw_api* draw = nullptr; // g6_ui_draw_get(ui); NULL on a host older than UI ABI 1.1
    bool                draw_outside_logged = false;
    const g6_input_api* input = nullptr; // g6_input_get(api); NULL on a host older than API 0.5
    const g6_vehicle_state_api* vehicle = nullptr;  // g6_vehicle_state_get(api); NULL before API 0.6
    const g6_drivetrain_api*    drivetrain = nullptr;  // g6_drivetrain_get(api); NULL before API 0.6
    const g6_draw_api*  gdraw = nullptr;  // g6_draw_get(api); NULL on a host older than API 0.7
    const g6_inventory_api* inventory = nullptr;  // g6_inventory_get(api); NULL before API 0.9
    const g6_ui_apps_api* apps = nullptr; // g6_ui_apps_get(api); NULL on a host older than API 0.10
    g6_status           draw_last = G6_OK;  // status of the last @gta6/draw call (draw.status())
    std::vector<std::unique_ptr<UiFrame>> ui_frames;
    bool                ui_in_frame = false;
    bool                ui_unavailable_logged = false;
    uint64_t            ui_skipped = 0;  // frames whose Luau menus were skipped (VM busy)
    // ui.objective: game time at which g6_luau_tick calls _UILOG_CLEAR_CACHED_OBJECTIVE (0 = none pending)
    uint64_t            objective_clear_at = 0;
};

static g6_luau_host* host_of(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kHostKey);
    auto* h = static_cast<g6_luau_host*>(lua_tolightuserdata(L, -1));
    lua_pop(L, 1);
    return h;
}

static void host_log(g6_luau_host* h, g6_log_level lvl, const std::string& who, const std::string& msg) {
    if (h && h->api && h->api->log) h->api->log(lvl, who.c_str(), msg.c_str());
}

static bool read_file(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// Compile + load a chunk; leaves the function on the stack. Returns 0 on success.
static int load_chunk(lua_State* L, const std::string& source, const std::string& chunkname) {
    size_t bytecode_size = 0;
    char* bytecode = luau_compile(source.data(), source.size(), nullptr, &bytecode_size);
    int rc = luau_load(L, ("=" + chunkname).c_str(), bytecode, bytecode_size, 0);
    std::free(bytecode);
    return rc;
}

static uint32_t joaat(const char* s) { return g6_joaat(s); }

// ------------------------------------------------------------------ native lib
static int l_native_resolve(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const char* hex = luaL_checkstring(L, 1);
    const char* sig = luaL_checkstring(L, 2);
    const char* name = luaL_optstring(L, 3, "?");
    const char* status = luaL_optstring(L, 4, "unverified");

    auto* ref = static_cast<NativeRef*>(lua_newuserdatatagged(L, sizeof(NativeRef), kNativeRefTag));
    new (ref) NativeRef();
    ref->hash = std::strtoull(hex, nullptr, 16);
    ref->verified = std::strcmp(status, "verified") == 0;
    ref->observed = std::strcmp(status, "observed") == 0;
    std::snprintf(ref->sig, sizeof ref->sig, "%s", sig);
    std::snprintf(ref->name, sizeof ref->name, "%s", name);
    if (h->api->native_resolve(ref->hash, &ref->handle) != G6_OK) ref->handle = nullptr;  // error at call time
    return 1;
}

// GTA VI entity handles are 128-bit opaque keys; Luau numbers cannot hold them, so they
// travel as 16-byte buffers (lo, hi little-endian). Mods pass them back unchanged.
static void push_entity(lua_State* L, uint64_t lo, uint64_t hi) {
    void* b = lua_newbuffer(L, 16);
    std::memcpy(b, &lo, 8);
    std::memcpy(static_cast<char*>(b) + 8, &hi, 8);
}

// An entity argument: a 16-byte buffer exactly as a native returned it, or a number (lo only, hi = 0).
static void check_entity(lua_State* L, int arg, const char* name, uint64_t& lo, uint64_t& hi) {
    lo = hi = 0;
    if (lua_isbuffer(L, arg)) {
        size_t len = 0;
        const void* b = luaL_checkbuffer(L, arg, &len);
        if (len != 16) luaL_error(L, "%s: entity handle buffer must be 16 bytes", name);
        std::memcpy(&lo, b, 8);
        std::memcpy(&hi, static_cast<const char*>(b) + 8, 8);
    } else {
        lo = (uint64_t)luaL_checknumber(L, arg);
    }
}

// A 16-byte non-entity handle argument ('h', ScenarioPoint): only a 16-byte buffer as a native returned it. A
// number cannot carry the 64-bit key in its low half, so it is refused rather than truncated.
static void check_handle16(lua_State* L, int arg, const char* name, uint64_t& lo, uint64_t& hi) {
    size_t len = 0;
    if (!lua_isbuffer(L, arg)) luaL_error(L, "%s: expected a 16-byte handle buffer", name);
    const void* b = luaL_checkbuffer(L, arg, &len);
    if (len != 16) luaL_error(L, "%s: 16-byte handle buffer must be 16 bytes", name);
    std::memcpy(&lo, b, 8);
    std::memcpy(&hi, static_cast<const char*>(b) + 8, 8);
}

// A Luau number for a raw 64-bit slot ('q' and the generic u64 wrappers): an integer in [-2^63, 2^64), fraction
// truncated toward zero. A negative number travels as its 64-bit two's complement (-1 -> 0xFFFFFFFFFFFFFFFF): it is
// converted through int64_t first, because converting a negative double straight to uint64_t is undefined. Numbers
// above 2^53 are exact only where the double is (a Luau number has 53 significant bits). NaN, infinities and values
// outside the range are an error, not a silently wrapped slot.
static uint64_t check_u64(lua_State* L, int arg, const char* name) {
    const double d = luaL_checknumber(L, arg);
    if (!(d >= -9223372036854775808.0 && d < 18446744073709551616.0))  // false for NaN as well
        luaL_error(L, "%s: argument %d (%f) is outside the 64-bit range [-2^63, 2^64)", name, arg - 1, d);
    if (d < 0) return (uint64_t)(int64_t)d;  // -2^63 <= d < 0: exact in int64_t
    return (uint64_t)d;                      // 0 <= d < 2^64
}

// A 64-bit model key ('m', G-131: MurmurHash3_x64_128 h1 of the normalised name, gta6mod.h g6_model_key). A Luau
// number holds 53 bits, so a key travels as a string: "0x" and exactly 16 hex digits (either case) is the key itself;
// any other string is a model name, hashed here. A number is accepted only as an exact integer in [0, 2^53]. Keys
// come back as "0x" and 16 lower-case hex digits (push_model_key), so == compares two keys.
static bool parse_model_key_hex(const char* s, size_t len, uint64_t& out) {
    if (len != 18 || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) return false;
    uint64_t v = 0;
    for (size_t i = 2; i < len; ++i) {
        const char c = s[i];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return false;
        v = (v << 4) | (uint64_t)d;
    }
    out = v;
    return true;
}

static uint64_t check_model_key(lua_State* L, int arg, const char* name) {
    if (lua_type(L, arg) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, arg, &len);
        uint64_t key = 0;
        return parse_model_key_hex(s, len, key) ? key : g6_model_key_n(s, len);
    }
    if (lua_type(L, arg) == LUA_TNUMBER) {
        const double d = lua_tonumber(L, arg);
        if (d >= 0.0 && d <= 9007199254740992.0 && d == std::floor(d)) return (uint64_t)d;
        luaL_error(L, "%s: argument %d: a model key that is negative, above 2^53 or not an integer cannot travel as "
                      "a number; pass the name, or the key as \"0x\" and 16 hex digits", name, arg - 1);
    }
    luaL_error(L, "%s: argument %d: expected a model name or a model key string (\"0x\" and 16 hex digits)", name,
               arg - 1);
    return 0;
}

static void push_model_key(lua_State* L, uint64_t key) {
    char b[24];
    std::snprintf(b, sizeof b, "0x%016llx", (unsigned long long)key);
    lua_pushstring(L, b);
}

static bool observed_granted(const g6_luau_host* h, const NativeRef& ref) {
    if (!ref.observed) return false;
    for (const auto& [owner, hashes] : h->observed_grants)
        if (hashes.count(ref.hash)) return true;
    return false;
}

static int l_native_call(lua_State* L) {
    g6_luau_host* h = host_of(L);
    auto* ref = static_cast<NativeRef*>(lua_touserdatatagged(L, 1, kNativeRefTag));
    if (!ref) luaL_error(L, "native.call: expected a native handle from native.resolve");
    if (!ref->verified && !h->allow_unverified && !observed_granted(h, *ref))
        luaL_error(L, "%s: native not verified for this game build (enable allow_unverified to try, or opt the mod "
                      "in to this observed native with m.allowObserved)", ref->name);
    if (!ref->handle)
        luaL_error(L, "%s (0x%016llX): not present in this game build", ref->name, (unsigned long long)ref->hash);

    const char* sig = ref->sig;
    const char* gt = std::strchr(sig, '>');
    const bool raw = !gt;                      /* "" = generic u64 wrapper */
    if (raw) gt = sig;

    g6_native_call c{};
    c.size = sizeof c;
    int64_t       int_outs[8] = {};
    g6_vec3_packed vec_outs[4] = {};  // 16-byte aligned: the game stores Vector3* outs with vmovaps
    g6_entity     ent_outs[4] = {};
    char          out_codes[12] = {};
    void*         out_ptrs[12] = {};
    int n_out = 0, n_int = 0, n_vec = 0, n_ent = 0, arg = 2;

    if (raw) {
        for (int i = 2; i <= lua_gettop(L); ++i) {
            if (c.argc >= G6_MAX_NATIVE_ARGS) luaL_error(L, "%s: too many arguments", ref->name);
            c.args[c.argc++] = g6_arg_u64(check_u64(L, i, ref->name));
        }
    }
    for (const char* p = sig; p < gt; ++p) {
        if (c.argc + 3 > G6_MAX_NATIVE_ARGS) luaL_error(L, "%s: too many arguments", ref->name);
        switch (*p) {
        case 'i': c.args[c.argc++] = g6_arg_int((int64_t)luaL_checknumber(L, arg++)); break;
        case 'u':
            if (lua_type(L, arg) == LUA_TSTRING) c.args[c.argc++] = joaat(lua_tostring(L, arg++));
            else c.args[c.argc++] = g6_arg_u32((uint32_t)(int64_t)luaL_checknumber(L, arg++));
            break;
        case 'q': c.args[c.argc++] = lua_isnil(L, arg) ? (++arg, 0) : g6_arg_u64(check_u64(L, arg++, ref->name)); break;
        case 'm': c.args[c.argc++] = g6_arg_u64(check_model_key(L, arg++, ref->name)); break;
        case 'f': c.args[c.argc++] = g6_arg_float((float)luaL_checknumber(L, arg++)); break;
        case 'b': c.args[c.argc++] = g6_arg_bool(lua_toboolean(L, arg++)); break;
        case 's': c.args[c.argc++] = lua_isnil(L, arg) ? (++arg, 0) : g6_arg_ptr(luaL_checkstring(L, arg++)); break;
        case 'S': case 'T':  /* script String / text object (G-120): the runtime builds it from the text */
            if (*p == 'S') c.string_slots |= 1u << c.argc; else c.text_slots |= 1u << c.argc;
            c.args[c.argc++] = lua_isnil(L, arg) ? (++arg, 0) : g6_arg_ptr(luaL_checkstring(L, arg++));
            break;
        case 'w': {  /* packed 16-byte Vector3 {x,y,z,w}: two slots */
            const float* v = luaL_checkvector(L, arg++);
            const g6_vec3 packed{ v[0], v[1], v[2] };
            c.args[c.argc++] = g6_arg_vec3_lo(packed);
            c.args[c.argc++] = g6_arg_vec3_hi(packed);
            break;
        }
        case 'v': {  /* legacy three float slots */
            const float* v = luaL_checkvector(L, arg++);
            c.args[c.argc++] = g6_arg_float(v[0]);
            c.args[c.argc++] = g6_arg_float(v[1]);
            c.args[c.argc++] = g6_arg_float(v[2]);
            break;
        }
        case 'e': {  /* 16-byte entity handle: a 16-byte buffer (as returned), or a number (lo only) */
            uint64_t lo = 0, hi = 0;
            check_entity(L, arg++, ref->name, lo, hi);
            c.args[c.argc++] = lo;
            c.args[c.argc++] = hi;
            break;
        }
        case 'h': {  /* 16-byte non-entity handle (ScenarioPoint): a 16-byte buffer only */
            uint64_t lo = 0, hi = 0;
            check_handle16(L, arg++, ref->name, lo, hi);
            c.args[c.argc++] = lo;
            c.args[c.argc++] = hi;
            break;
        }
        case 'X': {  /* in/out Entity*: scratch filled from the argument, read back after the call */
            if (n_ent >= 4 || n_out >= 12) luaL_error(L, "%s: too many out-params", ref->name);
            check_entity(L, arg++, ref->name, ent_outs[n_ent].lo, ent_outs[n_ent].hi);
            out_codes[n_out] = 'X'; out_ptrs[n_out++] = &ent_outs[n_ent];
            c.args[c.argc++] = g6_arg_ptr(&ent_outs[n_ent++]);
            break;
        }
        case 'J': {  /* in/out int32 (int*, Blip*): scratch filled from the argument, read back after the call */
            if (n_int >= 8 || n_out >= 12) luaL_error(L, "%s: too many out-params", ref->name);
            int_outs[n_int] = (int64_t)(int32_t)(uint32_t)check_u64(L, arg++, ref->name);
            out_codes[n_out] = 'J'; out_ptrs[n_out++] = &int_outs[n_int];
            c.args[c.argc++] = g6_arg_ptr(&int_outs[n_int++]);
            break;
        }
        case 'I': case 'F': case 'B':
            if (n_int >= 8 || n_out >= 12) luaL_error(L, "%s: too many out-params", ref->name);
            out_codes[n_out] = *p; out_ptrs[n_out++] = &int_outs[n_int];
            c.args[c.argc++] = g6_arg_ptr(&int_outs[n_int++]);
            break;
        case 'V':
            if (n_vec >= 4 || n_out >= 12) luaL_error(L, "%s: too many out-params", ref->name);
            out_codes[n_out] = 'V'; out_ptrs[n_out++] = &vec_outs[n_vec];
            c.args[c.argc++] = g6_arg_ptr(&vec_outs[n_vec++]);
            break;
        case 'E':
            if (n_ent >= 4 || n_out >= 12) luaL_error(L, "%s: too many out-params", ref->name);
            out_codes[n_out] = 'E'; out_ptrs[n_out++] = &ent_outs[n_ent];
            c.args[c.argc++] = g6_arg_ptr(&ent_outs[n_ent++]);
            break;
        default: luaL_error(L, "%s: unknown signature code '%c'", ref->name, *p);
        }
    }

    g6_status s = h->api->native_invoke(ref->handle, &c);
    if (s != G6_OK) luaL_error(L, "%s: native call failed (status %d)", ref->name, (int)s);

    int nret = 0;
    if (raw) { lua_pushnumber(L, (double)c.ret[0]); return 1; }
    switch (gt[1]) {
    case 'n': break;
    case 'i': lua_pushnumber(L, (double)(int32_t)(uint32_t)c.ret[0]); nret = 1; break;
    case 'u': lua_pushnumber(L, (double)(uint32_t)c.ret[0]); nret = 1; break;
    case 'q': lua_pushnumber(L, (double)c.ret[0]); nret = 1; break;
    case 'm': push_model_key(L, c.ret[0]); nret = 1; break;
    case 'f': lua_pushnumber(L, g6_ret_float(c.ret[0])); nret = 1; break;
    case 'b': lua_pushboolean(L, (int)(c.ret[0] & 0xFF)); nret = 1; break;
    case 's': if (c.ret[0]) lua_pushstring(L, (const char*)(uintptr_t)c.ret[0]); else lua_pushnil(L); nret = 1; break;
    case 'v': lua_pushvector(L, g6_ret_float(c.ret[0]), g6_ret_float(c.ret[1]), g6_ret_float(c.ret[2])); nret = 1; break;
    case 'w': { g6_vec3 v = g6_ret_vec3_packed(c.ret); lua_pushvector(L, v.x, v.y, v.z); nret = 1; break; }
    case 'e': case 'h': push_entity(L, c.ret[0], c.ret[1]); nret = 1; break;  /* both: 16 bytes lo, hi */
    default: luaL_error(L, "%s: unknown return code", ref->name);
    }
    for (int i = 0; i < n_out; ++i) {
        switch (out_codes[i]) {
        case 'I': case 'J': lua_pushnumber(L, (double)(int32_t)*(int64_t*)out_ptrs[i]); break;
        case 'F': lua_pushnumber(L, g6_ret_float((uint64_t)*(int64_t*)out_ptrs[i])); break;
        case 'B': lua_pushboolean(L, (int)(*(int64_t*)out_ptrs[i] & 0xFF)); break;
        case 'V': { auto* v = (g6_vec3_packed*)out_ptrs[i]; lua_pushvector(L, v->x, v->y, v->z); break; }
        case 'E': case 'X': { auto* e = (g6_entity*)out_ptrs[i]; push_entity(L, e->lo, e->hi); break; }
        }
        ++nret;
    }
    return nret;
}

// native.allowObserved(owner, list): opt `owner` (a mod name) in to the natives in `list` (16-hex-digit hashes, as
// values of an array or a map) while their resolved status is "observed". Returns the owner's grant size. While a
// grant is active any script in this host reaches those natives (the host does not track which mod makes a call).
static int l_native_allow_observed(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const char* owner = luaL_checkstring(L, 1);
    if (!*owner) luaL_error(L, "native.allowObserved: an owner name is required");
    luaL_checktype(L, 2, LUA_TTABLE);
    std::set<uint64_t> add;
    lua_pushnil(L);
    while (lua_next(L, 2)) {
        size_t len = 0;
        const char* hex = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &len) : nullptr;
        bool ok = hex && len == 16;
        for (size_t i = 0; ok && i < len; ++i)
            ok = std::isxdigit(static_cast<unsigned char>(hex[i])) != 0;
        if (!ok) luaL_error(L, "native.allowObserved: expected 16-hex-digit native hashes");
        add.insert(std::strtoull(hex, nullptr, 16));
        lua_pop(L, 1);
    }
    auto& g = h->observed_grants[owner];
    g.insert(add.begin(), add.end());
    lua_pushnumber(L, static_cast<double>(g.size()));
    return 1;
}

static int l_native_revoke_observed(lua_State* L) {
    host_of(L)->observed_grants.erase(luaL_checkstring(L, 1));
    return 0;
}

// native.modelKey(name | key | small integer) -> the 64-bit model key as "0x" and 16 lower-case hex digits.
static int l_native_model_key(lua_State* L) {
    push_model_key(L, check_model_key(L, 1, "native.modelKey"));
    return 1;
}

static int l_native_joaat(lua_State* L) {
    lua_pushnumber(L, (double)joaat(luaL_checkstring(L, 1)));
    return 1;
}

// ------------------------------------------------------------------ script lib
static int l_script_wait(lua_State* L) {
    double ms = luaL_optnumber(L, 1, 0.0);
    lua_pushnumber(L, ms < 0 ? 0 : ms);
    return lua_yield(L, 1);
}

static int l_script_now(lua_State* L) {
    g6_luau_host* h = host_of(L);
    lua_pushnumber(L, (double)h->api->game_time_ms());
    return 1;
}

static int l_script_log(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const char* lvl = luaL_checkstring(L, 1);
    const char* msg = luaL_checkstring(L, 2);
    g6_log_level level = G6_LOG_INFO;
    if (!std::strcmp(lvl, "debug")) level = G6_LOG_DEBUG;
    else if (!std::strcmp(lvl, "warn")) level = G6_LOG_WARN;
    else if (!std::strcmp(lvl, "error")) level = G6_LOG_ERROR;
    // Optional third argument: the log source (e.g. a mod name); default is the running script's name.
    const char* source = luaL_optstring(L, 3, nullptr);
    if (source && *source) host_log(h, level, source, msg);
    else host_log(h, level, h->current_script.empty() ? std::string("luau") : h->current_script, msg);
    return 0;
}

static int l_script_cancel(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const char* name = luaL_checkstring(L, 1);
    for (auto& s : h->scripts) {
        if (s.done || s.name != name) continue;
        if (s.thread == L || h->current_script == s.name) {
            s.cancelled = true;  // its thread is executing: g6_luau_tick retires it when the resume returns
        } else {
            s.done = true;
            lua_unref(h->L, s.thread_ref);
            s.thread = nullptr;
        }
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

static int l_script_on_stop(lua_State* L) {
    g6_luau_host* h = host_of(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (h->stopped) luaL_error(L, "script.onStop: the stop event was already raised");
    lua_pushvalue(L, 1);
    h->stop_refs.push_back(lua_ref(L, -1));
    lua_pop(L, 1);
    return 0;
}

static int l_script_register(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const char* name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    for (auto& s : h->scripts)
        if (s.name == name && !s.done) luaL_error(L, "script '%s' already registered", name);

    lua_State* T = lua_newthread(L);
    int ref = lua_ref(L, -1);
    luaL_sandboxthread(T);
    lua_pushvalue(L, 2);
    lua_xmove(L, T, 1);
    lua_pop(L, 1);  // the thread (kept alive by ref)

    Script s;
    s.name = name;
    s.thread = T;
    s.thread_ref = ref;
    s.wake_at = h->api->game_time_ms();
    h->scripts.push_back(std::move(s));
    return 0;
}

// ------------------------------------------------------------------ ui lib (@gta6/ui)
// Frame callbacks (ui.onFrame) run where the host draws: in-game the overlay's render thread, offline inside
// g6_mock_ui_frame. The VM is shared with the script scheduler, so a callback first takes the VM lock; the
// render thread waits at most kUiLockWaitMs for it and skips the mod's menu for that frame otherwise. A
// callback runs with lua_pcall on its own thread: script.wait (a yield) is an error there, and natives
// return G6_E_NOT_ON_SCRIPT_THREAD in-game. ui.defer(fn) hands work to the next tick, where natives work.
constexpr auto kUiLockWaitMs = std::chrono::milliseconds(4);
constexpr int kUiMaxErrors = 10;           // a frame callback that fails this often in a row is removed


static const g6_ui_api* ui_of(lua_State* L, const char* fn) {
    g6_luau_host* h = host_of(L);
    if (!h->ui) luaL_error(L, "ui.%s: the host has no UI layer (runtime older than API 0.3)", fn);
    if (!h->ui_in_frame) luaL_error(L, "ui.%s: only inside a ui.onFrame callback", fn);
    return h->ui;
}

static void G6_CALL ui_frame_thunk(const g6_ui_frame* f, void* user) {
    auto* uf = static_cast<UiFrame*>(user);
    g6_luau_host* h = uf->host;
    std::unique_lock<std::recursive_timed_mutex> lk(h->vm, std::defer_lock);
    if (!lk.try_lock_for(kUiLockWaitMs)) { ++h->ui_skipped; return; }
    if (uf->removed || !uf->thread || h->stopped) return;
    lua_State* T = uf->thread;
    lua_settop(T, 0);
    lua_getref(T, uf->fn_ref);
    lua_createtable(T, 0, 5);
    lua_pushboolean(T, f->menu_open != 0); lua_setfield(T, -2, "menuOpen");
    lua_pushnumber(T, f->display_w); lua_setfield(T, -2, "width");
    lua_pushnumber(T, f->display_h); lua_setfield(T, -2, "height");
    lua_pushnumber(T, f->delta_s); lua_setfield(T, -2, "dt");
    lua_pushnumber(T, static_cast<double>(f->frame)); lua_setfield(T, -2, "frame");
    const std::string saved = h->current_script;
    h->current_script = uf->name;
    h->ui_in_frame = true;
    const int st = lua_pcall(T, 1, 0, 0);
    h->ui_in_frame = false;
    h->current_script = saved;
    if (st == LUA_OK) { uf->errors = 0; return; }
    const char* msg = lua_tostring(T, -1);
    host_log(h, G6_LOG_ERROR, uf->name, std::string("ui frame failed: ") + (msg ? msg : "error"));
    lua_settop(T, 0);
    if (++uf->errors >= kUiMaxErrors) {
        uf->removed = true;   // unregistered by the next tick (not from inside the host's frame)
        host_log(h, G6_LOG_ERROR, uf->name, "ui frame failed " + std::to_string(kUiMaxErrors) + " times in a row; removed");
    }
}

static void ui_release(g6_luau_host* h, UiFrame& uf, bool unregister) {
    if (unregister && uf.id && h->ui) h->ui->frame_unregister(uf.id);   // waits for a frame in progress
    uf.id = 0;
    uf.removed = true;
    if (uf.fn_ref) lua_unref(h->L, uf.fn_ref);
    if (uf.thread_ref) lua_unref(h->L, uf.thread_ref);
    uf.fn_ref = uf.thread_ref = 0;
    uf.thread = nullptr;
}

// Frames removed after errors are unregistered here, on the script thread (g6_luau_tick).
static void ui_sweep(g6_luau_host* h) {
    for (auto it = h->ui_frames.begin(); it != h->ui_frames.end();) {
        if ((*it)->removed) {
            ui_release(h, **it, true);
            it = h->ui_frames.erase(it);
        } else {
            ++it;
        }
    }
}

// ui.onFrame(name, fn [, opts]) -> boolean. opts.always: also while the menu is hidden (HUD).
static int l_ui_on_frame(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const char* name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    bool always = false;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "always");
        always = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    if (h->stopped) luaL_error(L, "ui.onFrame: the stop event was already raised");
    for (const auto& f : h->ui_frames)
        if (!f->removed && f->name == name) luaL_error(L, "ui.onFrame: a frame named '%s' is already registered", name);
    if (!h->ui) { lua_pushboolean(L, 0); return 1; }
    auto uf = std::make_unique<UiFrame>();
    uf->host = h;
    uf->name = name;
    lua_pushvalue(L, 2);
    uf->fn_ref = lua_ref(L, -1);
    lua_pop(L, 1);
    lua_State* T = lua_newthread(L);
    luaL_sandboxthread(T);
    uf->thread_ref = lua_ref(L, -1);
    uf->thread = T;
    lua_pop(L, 1);
    const g6_ui_frame_desc d{ sizeof(g6_ui_frame_desc), always ? G6_UI_FRAME_ALWAYS : 0u, uf->name.c_str(), ui_frame_thunk, uf.get() };
    const g6_status s = h->ui->frame_register(&d, &uf->id);
    if (s != G6_OK) {
        if (!h->ui_unavailable_logged) {
            h->ui_unavailable_logged = true;
            host_log(h, G6_LOG_INFO, name, s == G6_E_NOT_IMPLEMENTED ? "no in-game UI (overlay off: [ui] overlay=0)"
                                                                     : "ui frame not registered (status " + std::to_string(s) + ")");
        }
        ui_release(h, *uf, false);
        lua_pushboolean(L, 0);
        return 1;
    }
    h->ui_frames.push_back(std::move(uf));
    lua_pushboolean(L, 1);
    return 1;
}

// ui.remove(name) -> boolean
static int l_ui_remove(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const char* name = luaL_checkstring(L, 1);
    for (auto& f : h->ui_frames) {
        if (f->removed || f->name != name) continue;
        if (h->ui_in_frame) f->removed = true;   // inside a frame: unregistered by the next tick
        else ui_release(h, *f, true);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

static int l_ui_available(lua_State* L) {
    lua_pushboolean(L, host_of(L)->ui != nullptr);
    return 1;
}

// ui.defer(fn): run fn as a one-shot script on the next tick (natives work there; it may wait).
// ui.objective / ui.clearObjective: the game's objective line through the generated bindings (@gta6/natives, so the
// verification policy and the 'T' marshalling are the usual ones). Natives: call from a script, not a frame.
static int l_require(lua_State* L);

static void push_named_native(lua_State* L, const char* ns, const char* fn) {
    lua_pushcfunction(L, l_require, "require");
    lua_pushstring(L, "@gta6/natives");
    lua_call(L, 1, 1);
    lua_getfield(L, -1, ns);
    lua_getfield(L, -1, fn);
    lua_remove(L, -2);
    lua_remove(L, -2);
}
static void push_uilog(lua_State* L, const char* fn) { push_named_native(L, "UILOG", fn); }

static int l_ui_objective(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const char* text = luaL_checkstring(L, 1);
    const double ms = luaL_optnumber(L, 2, 7500.0);
    push_uilog(L, "_UILOG_SET_CACHED_OBJECTIVE");
    lua_pushstring(L, text);
    lua_call(L, 1, 0);
    push_uilog(L, "_UILOG_PRINT_CACHED_OBJECTIVE");
    // the 'q' slot is read as a 32-bit int by the handler: pass -1 as 0xFFFFFFFF (a negative double has no u64 value)
    lua_pushnumber(L, ms < 0 ? 4294967295.0 : ms);
    lua_call(L, 1, 0);
    h->objective_clear_at = ms < 0 ? 0 : h->api->game_time_ms() + static_cast<uint64_t>(ms);
    if (ms >= 0 && h->objective_clear_at == 0) h->objective_clear_at = 1;
    return 0;
}

static int l_ui_clear_objective(lua_State* L) {
    g6_luau_host* h = host_of(L);
    h->objective_clear_at = 0;
    push_uilog(L, "_UILOG_CLEAR_CACHED_OBJECTIVE");
    lua_call(L, 0, 0);
    return 0;
}

// ui.objectiveDisplayed(): _UILOG_IS_CACHED_OBJECTIVE_DISPLAYED (medium, findings/phase5/38 §3.1): the manager's display
// flag is set and its cached text is not empty; false once PRINT's display time has run out, or after CLEAR.
static int l_ui_objective_displayed(lua_State* L) {
    push_uilog(L, "_UILOG_IS_CACHED_OBJECTIVE_DISPLAYED");
    lua_call(L, 0, 1);
    return 1;
}

// ui.busySpinner(text) / ui.busySpinnerOff() / ui.busySpinnerIsOn(): the game's busy spinner (findings/phase5/43 §1):
// _BUSYSPINNER_SET_TEXT turns slot 8 of the loading-indicator manager on and copies at most 127 bytes of the String;
// BUSYSPINNER_OFF clears it; BUSYSPINNER_IS_ON reads its bit. Natives: call from a script, not a frame. Unverified live.
static int l_ui_busy_spinner(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    push_named_native(L, "HUD", "_BUSYSPINNER_SET_TEXT");
    lua_pushstring(L, text);
    lua_call(L, 1, 0);
    return 0;
}
static int l_ui_busy_spinner_off(lua_State* L) {
    push_named_native(L, "HUD", "BUSYSPINNER_OFF");
    lua_call(L, 0, 0);
    return 0;
}
static int l_ui_busy_spinner_is_on(lua_State* L) {
    push_named_native(L, "HUD", "BUSYSPINNER_IS_ON");
    lua_call(L, 0, 1);
    return 1;
}

static int l_ui_defer(lua_State* L) {
    g6_luau_host* h = host_of(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_State* T = lua_newthread(L);
    const int ref = lua_ref(L, -1);
    luaL_sandboxthread(T);
    lua_pushvalue(L, 1);
    lua_xmove(L, T, 1);
    lua_pop(L, 1);
    Script s;
    s.name = h->current_script.empty() ? "ui.defer" : h->current_script + ".defer";
    s.thread = T;
    s.thread_ref = ref;
    s.wake_at = 0;
    h->scripts.push_back(std::move(s));
    return 0;
}

static std::uint32_t window_flags(lua_State* L, int idx) {
    if (!lua_istable(L, idx)) return 0;
    static const struct { const char* key; std::uint32_t flag; } map[] = {
        { "noTitleBar", G6_UI_WINDOW_NO_TITLE_BAR }, { "noResize", G6_UI_WINDOW_NO_RESIZE }, { "noMove", G6_UI_WINDOW_NO_MOVE },
        { "noCollapse", G6_UI_WINDOW_NO_COLLAPSE }, { "autoResize", G6_UI_WINDOW_AUTO_RESIZE },
        { "noBackground", G6_UI_WINDOW_NO_BACKGROUND }, { "noInputs", G6_UI_WINDOW_NO_INPUTS },
    };
    std::uint32_t f = 0;
    for (const auto& m : map) {
        lua_getfield(L, idx, m.key);
        if (lua_toboolean(L, -1)) f |= m.flag;
        lua_pop(L, 1);
    }
    return f;
}

static bool opt_number(lua_State* L, int idx, const char* key, double& out) {
    if (!lua_istable(L, idx)) return false;
    lua_getfield(L, idx, key);
    const bool ok = lua_isnumber(L, -1) != 0;
    if (ok) out = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return ok;
}

// Applies opts.x/y (position) and opts.width/height (size), first use only.
static void window_placement(lua_State* L, const g6_ui_api* ui, int idx) {
    double x = 0, y = 0, w = 0, ht = 0;
    if (opt_number(L, idx, "x", x) && opt_number(L, idx, "y", y)) ui->set_next_window_pos(static_cast<float>(x), static_cast<float>(y), G6_UI_COND_FIRST_USE);
    if (opt_number(L, idx, "width", w) && opt_number(L, idx, "height", ht))
        ui->set_next_window_size(static_cast<float>(w), static_cast<float>(ht), G6_UI_COND_FIRST_USE);
}

static bool opt_flag(lua_State* L, int idx, const char* key) {
    if (!lua_istable(L, idx)) return false;
    lua_getfield(L, idx, key);
    const bool v = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return v;
}

// ui.beginWindow(title [, opts]) -> (drawn, open). Call ui.endWindow() whatever it returned.
static int l_ui_begin_window(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "beginWindow");
    const char* title = luaL_checkstring(L, 1);
    window_placement(L, ui, 2);
    std::int32_t open = 1;
    const bool closable = opt_flag(L, 2, "closable");
    const std::int32_t drawn = ui->begin(title, closable ? &open : nullptr, window_flags(L, 2));
    lua_pushboolean(L, drawn != 0);
    lua_pushboolean(L, open != 0);
    return 2;
}
static int l_ui_end_window(lua_State* L) { ui_of(L, "endWindow")->end(); return 0; }

// Calls the function at `fn` (no arguments) and then `end`, also when it errors (the error is rethrown).
static void scoped_call(lua_State* L, int fn, void (G6_CALL* end)(void)) {
    lua_pushvalue(L, fn);
    const int st = lua_pcall(L, 0, 0, 0);
    if (end) end();
    if (st != LUA_OK) lua_error(L);
}

// ui.window(title, fn [, opts]) -> (drawn, open): fn runs when the window's contents are visible.
static int l_ui_window(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "window");
    const char* title = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    window_placement(L, ui, 3);
    std::int32_t open = 1;
    const bool closable = opt_flag(L, 3, "closable");
    const std::int32_t drawn = ui->begin(title, closable ? &open : nullptr, window_flags(L, 3));
    if (drawn) scoped_call(L, 2, ui->end);
    else ui->end();
    lua_pushboolean(L, drawn != 0);
    lua_pushboolean(L, open != 0);
    return 2;
}

static int l_ui_set_next_window_pos(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "setNextWindowPos");
    ui->set_next_window_pos(static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)),
                            lua_toboolean(L, 3) ? G6_UI_COND_ALWAYS : G6_UI_COND_FIRST_USE);
    return 0;
}
static int l_ui_set_next_window_size(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "setNextWindowSize");
    ui->set_next_window_size(static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)),
                             lua_toboolean(L, 3) ? G6_UI_COND_ALWAYS : G6_UI_COND_FIRST_USE);
    return 0;
}

// ui.text(...): the arguments through tostring, separated by spaces.
static int l_ui_text(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "text");
    std::string s;
    const int n = lua_gettop(L);
    for (int i = 1; i <= n; ++i) {
        size_t len = 0;
        const char* p = luaL_tolstring(L, i, &len);
        if (i > 1) s += ' ';
        s.append(p, len);
        lua_pop(L, 1);
    }
    ui->text(s.c_str());
    return 0;
}

// Reads {r, g, b [, a]} (0..1) at idx into rgba (a defaults to 1).
static void check_color(lua_State* L, int idx, const char* fn, float rgba[4]) {
    if (!lua_istable(L, idx)) luaL_error(L, "ui.%s: color must be a table {r, g, b [, a]}", fn);
    for (int i = 0; i < 4; ++i) {
        lua_rawgeti(L, idx, i + 1);
        if (lua_isnumber(L, -1)) rgba[i] = static_cast<float>(lua_tonumber(L, -1));
        else if (i < 3) luaL_error(L, "ui.%s: color component %d is not a number", fn, i + 1);
        else rgba[i] = 1.f;
        lua_pop(L, 1);
    }
}
static void push_color(lua_State* L, const float rgba[4]) {
    lua_createtable(L, 4, 0);
    for (int i = 0; i < 4; ++i) {
        lua_pushnumber(L, rgba[i]);
        lua_rawseti(L, -2, i + 1);
    }
}

static int l_ui_text_colored(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "textColored");
    float c[4];
    check_color(L, 1, "textColored", c);
    ui->text_colored(c[0], c[1], c[2], c[3], luaL_checkstring(L, 2));
    return 0;
}

static int l_ui_button(lua_State* L) {
    lua_pushboolean(L, ui_of(L, "button")->button(luaL_checkstring(L, 1)) != 0);
    return 1;
}

// ui.checkbox(label, value) -> (value, changed)
static int l_ui_checkbox(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "checkbox");
    std::int32_t v = lua_toboolean(L, 2) ? 1 : 0;
    const std::int32_t changed = ui->checkbox(luaL_checkstring(L, 1), &v);
    lua_pushboolean(L, v != 0);
    lua_pushboolean(L, changed != 0);
    return 2;
}

static std::int32_t check_i32(lua_State* L, int idx) {
    const double d = luaL_checknumber(L, idx);
    if (!(d >= -2147483648.0 && d <= 2147483647.0)) luaL_error(L, "argument #%d is outside the 32-bit integer range", idx);
    return static_cast<std::int32_t>(d);
}

// ui.sliderInt(label, value, min, max) -> (value, changed)
static int l_ui_slider_int(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "sliderInt");
    std::int32_t v = check_i32(L, 2);
    const std::int32_t changed = ui->slider_int(luaL_checkstring(L, 1), &v, check_i32(L, 3), check_i32(L, 4));
    lua_pushnumber(L, v);
    lua_pushboolean(L, changed != 0);
    return 2;
}

// ui.sliderFloat(label, value, min, max [, format]) -> (value, changed)
static int l_ui_slider_float(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "sliderFloat");
    float v = static_cast<float>(luaL_checknumber(L, 2));
    const std::int32_t changed = ui->slider_float(luaL_checkstring(L, 1), &v, static_cast<float>(luaL_checknumber(L, 3)),
                                                  static_cast<float>(luaL_checknumber(L, 4)), luaL_optstring(L, 5, nullptr));
    lua_pushnumber(L, v);
    lua_pushboolean(L, changed != 0);
    return 2;
}

// ui.inputText(label, text [, maxBytes = 256]) -> (text, changed)
static int l_ui_input_text(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "inputText");
    size_t len = 0;
    const char* text = luaL_checklstring(L, 2, &len);
    const double maxd = luaL_optnumber(L, 3, 256);
    if (!(maxd >= 1 && maxd <= 65536)) luaL_error(L, "ui.inputText: maxBytes must be 1..65536");
    std::string buf(static_cast<size_t>(maxd) + 1, '\0');
    std::memcpy(buf.data(), text, len < buf.size() - 1 ? len : buf.size() - 1);
    const std::int32_t changed = ui->input_text(luaL_checkstring(L, 1), buf.data(), buf.size());
    lua_pushstring(L, buf.c_str());
    lua_pushboolean(L, changed != 0);
    return 2;
}

// ui.combo(label, index (1-based), items) -> (index, changed)
static int l_ui_combo(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "combo");
    const char* label = luaL_checkstring(L, 1);
    std::int32_t cur = check_i32(L, 2) - 1;
    luaL_checktype(L, 3, LUA_TTABLE);
    const int n = lua_objlen(L, 3);
    if (n > 4096) luaL_error(L, "ui.combo: at most 4096 items");
    std::vector<std::string> items(static_cast<size_t>(n));
    std::vector<const char*> ptrs(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        lua_rawgeti(L, 3, i + 1);
        size_t len = 0;
        const char* s = luaL_tolstring(L, -1, &len);
        items[static_cast<size_t>(i)].assign(s, len);
        lua_pop(L, 2);
        ptrs[static_cast<size_t>(i)] = items[static_cast<size_t>(i)].c_str();
    }
    const std::int32_t changed = ui->combo(label, &cur, ptrs.data(), n);
    lua_pushnumber(L, cur + 1);
    lua_pushboolean(L, changed != 0);
    return 2;
}

static int l_ui_separator(lua_State* L) { ui_of(L, "separator")->separator(); return 0; }
static int l_ui_same_line(lua_State* L) { ui_of(L, "sameLine")->same_line(); return 0; }

static int l_ui_tree_node(lua_State* L) {
    lua_pushboolean(L, ui_of(L, "treeNode")->tree_node(luaL_checkstring(L, 1)) != 0);
    return 1;
}
static int l_ui_tree_pop(lua_State* L) { ui_of(L, "treePop")->tree_pop(); return 0; }
// ui.tree(label, fn) -> open
static int l_ui_tree(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "tree");
    const char* label = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const bool open = ui->tree_node(label) != 0;
    if (open) scoped_call(L, 2, ui->tree_pop);
    lua_pushboolean(L, open);
    return 1;
}

static int l_ui_begin_tab_bar(lua_State* L) {
    lua_pushboolean(L, ui_of(L, "beginTabBar")->begin_tab_bar(luaL_checkstring(L, 1)) != 0);
    return 1;
}
static int l_ui_end_tab_bar(lua_State* L) { ui_of(L, "endTabBar")->end_tab_bar(); return 0; }
static int l_ui_begin_tab_item(lua_State* L) {
    lua_pushboolean(L, ui_of(L, "beginTabItem")->begin_tab_item(luaL_checkstring(L, 1)) != 0);
    return 1;
}
static int l_ui_end_tab_item(lua_State* L) { ui_of(L, "endTabItem")->end_tab_item(); return 0; }
// ui.tabBar(id, fn) -> visible
static int l_ui_tab_bar(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "tabBar");
    const char* id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const bool open = ui->begin_tab_bar(id) != 0;
    if (open) scoped_call(L, 2, ui->end_tab_bar);
    lua_pushboolean(L, open);
    return 1;
}
// ui.tab(label, fn) -> selected
static int l_ui_tab(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "tab");
    const char* label = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const bool open = ui->begin_tab_item(label) != 0;
    if (open) scoped_call(L, 2, ui->end_tab_item);
    lua_pushboolean(L, open);
    return 1;
}

// ui.colorEdit(label, color [, opts]) -> (color, changed). opts.noAlpha hides the alpha channel.
static int l_ui_color_edit(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "colorEdit");
    float c[4];
    check_color(L, 2, "colorEdit", c);
    const std::int32_t changed = ui->color_edit(luaL_checkstring(L, 1), c, opt_flag(L, 3, "noAlpha") ? G6_UI_COLOR_NO_ALPHA : 0u);
    push_color(L, c);
    lua_pushboolean(L, changed != 0);
    return 2;
}

// ui.plotLines(label, values [, opts]): opts.overlay (text), opts.min/opts.max (scale), opts.width/opts.height.
static int l_ui_plot_lines(lua_State* L) {
    const g6_ui_api* ui = ui_of(L, "plotLines");
    const char* label = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    const int n = lua_objlen(L, 2);
    if (n > 65536) luaL_error(L, "ui.plotLines: at most 65536 values");
    std::vector<float> v(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        lua_rawgeti(L, 2, i + 1);
        v[static_cast<size_t>(i)] = static_cast<float>(lua_tonumber(L, -1));
        lua_pop(L, 1);
    }
    double lo = 0, hi = 0, w = 0, ht = 0;
    opt_number(L, 3, "min", lo);
    opt_number(L, 3, "max", hi);
    opt_number(L, 3, "width", w);
    opt_number(L, 3, "height", ht);
    std::string overlay;
    bool has_overlay = false;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "overlay");
        if (lua_isstring(L, -1)) { overlay = lua_tostring(L, -1); has_overlay = true; }
        lua_pop(L, 1);
    }
    ui->plot_lines(label, v.data(), n, has_overlay ? overlay.c_str() : nullptr, static_cast<float>(lo), static_cast<float>(hi),
                   static_cast<float>(w), static_cast<float>(ht));
    return 0;
}

// ------------------------------------------------------------------ ui.draw (@gta6/ui): HUD drawing
// The g6_ui_draw_api (gta6mod.h "HUD drawing", sdk/docs/ui_draw.md). Arguments are checked with the rules every
// implementation uses (runtime/src/ui_draw_check.h); a bad one raises. Outside a frame callback the calls do nothing
// and return false (logged once), as the C ABI's. textSize / viewport work anywhere.
static float lua_f32(double v) {
    if (v != v) return std::numeric_limits<float>::quiet_NaN();
    if (v > 3.4028234663852886e38) return std::numeric_limits<float>::infinity();
    if (v < -3.4028234663852886e38) return -std::numeric_limits<float>::infinity();
    return static_cast<float>(v);
}
static float d_num(lua_State* L, int idx) { return lua_f32(luaL_checknumber(L, idx)); }
static float d_opt(lua_State* L, int idx, const char* key, double def) {
    double v = def;
    opt_number(L, idx, key, v);
    return lua_f32(v);
}
static std::int32_t d_segments(lua_State* L, int idx, const char* fn) {
    double v = 0;
    opt_number(L, idx, "segments", v);
    if (v != static_cast<double>(static_cast<std::int32_t>(v)) || !g6dc_segments(static_cast<std::int32_t>(v)))
        luaL_error(L, "ui.draw.%s: segments %g is not 0 (automatic) or 3..512", fn, v);
    return static_cast<std::int32_t>(v);
}
static void d_check(lua_State* L, const char* fn, const char* why) {
    if (why) luaL_error(L, "ui.draw.%s: %s", fn, why);
}

// A color: a packed RGBA number (draw.rgba) or a table {r, g, b [, a]} of 0..1 floats.
static std::uint32_t d_color(lua_State* L, int idx, const char* fn) {
    if (lua_isnumber(L, idx)) {
        const double v = lua_tonumber(L, idx);
        if (!(v >= 0 && v <= 4294967295.0) || v != static_cast<double>(static_cast<std::uint32_t>(v)))
            luaL_error(L, "ui.draw.%s: a packed color is an integer 0..0xFFFFFFFF", fn);
        return static_cast<std::uint32_t>(v);
    }
    if (!lua_istable(L, idx)) luaL_error(L, "ui.draw.%s: color must be draw.rgba(...) or a table {r, g, b [, a]}", fn);
    std::uint32_t out = 0;
    for (int i = 0; i < 4; ++i) {
        lua_rawgeti(L, idx, i + 1);
        double v = 1.0;
        if (lua_isnumber(L, -1)) v = lua_tonumber(L, -1);
        else if (i < 3) luaL_error(L, "ui.draw.%s: color component %d is not a number", fn, i + 1);
        lua_pop(L, 1);
        if (!(v == v) || v - v != 0) luaL_error(L, "ui.draw.%s: color component %d is not finite", fn, i + 1);
        const double c = v < 0 ? 0 : v > 1 ? 1 : v;
        out |= static_cast<std::uint32_t>(c * 255.0 + 0.5) << (8 * i);
    }
    return out;
}

static std::vector<g6_ui_vec2> d_points(lua_State* L, int idx, const char* fn) {
    luaL_checktype(L, idx, LUA_TTABLE);
    const int n = lua_objlen(L, idx);
    if (n > G6_UI_DRAW_MAX_POINTS) luaL_error(L, "ui.draw.%s: more than %d points", fn, G6_UI_DRAW_MAX_POINTS);
    std::vector<g6_ui_vec2> p(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        lua_rawgeti(L, idx, i + 1);
        if (!lua_istable(L, -1)) luaL_error(L, "ui.draw.%s: point %d is not a table {x, y}", fn, i + 1);
        lua_rawgeti(L, -1, 1);
        lua_rawgeti(L, -2, 2);
        if (!lua_isnumber(L, -2) || !lua_isnumber(L, -1)) luaL_error(L, "ui.draw.%s: point %d is not {x, y}", fn, i + 1);
        p[static_cast<std::size_t>(i)].x = lua_f32(lua_tonumber(L, -2));
        p[static_cast<std::size_t>(i)].y = lua_f32(lua_tonumber(L, -1));
        lua_pop(L, 3);
    }
    return p;
}

// The drawing table for a call inside a frame callback, or nullptr (outside one: logged once; no table: none).
static const g6_ui_draw_api* d_live(lua_State* L, const char* fn) {
    g6_luau_host* h = host_of(L);
    if (!h->draw) return nullptr;
    if (!h->ui_in_frame) {
        if (!h->draw_outside_logged) {
            h->draw_outside_logged = true;
            host_log(h, G6_LOG_WARN, h->current_script.empty() ? "ui" : h->current_script,
                     std::string("ui.draw.") + fn + " called outside a ui.onFrame / ui.hud function: ignored (logged once)");
        }
        return nullptr;
    }
    return h->draw;
}
static int d_ret(lua_State* L, std::int32_t drawn) {
    lua_pushboolean(L, drawn != 0);
    return 1;
}

static int l_draw_available(lua_State* L) {
    lua_pushboolean(L, host_of(L)->draw != nullptr);
    return 1;
}
static int l_draw_rgba(lua_State* L) {
    std::uint32_t c = 0;
    for (int i = 0; i < 4; ++i) {
        const double v = i == 3 ? luaL_optnumber(L, 4, 255) : luaL_checknumber(L, i + 1);
        if (!(v >= 0 && v <= 255) || v != static_cast<double>(static_cast<int>(v))) luaL_error(L, "ui.draw.rgba: byte %g is not 0..255", v);
        c |= static_cast<std::uint32_t>(v) << (8 * i);
    }
    lua_pushnumber(L, static_cast<double>(c));
    return 1;
}
static int l_draw_viewport(lua_State* L) {
    const g6_ui_draw_api* d = host_of(L)->draw;
    g6_ui_viewport v{};
    v.size = sizeof v;
    if (!d || d->viewport(&v) != G6_OK) { lua_pushnil(L); return 1; }
    lua_createtable(L, 0, 5);
    lua_pushnumber(L, v.display_w); lua_setfield(L, -2, "width");
    lua_pushnumber(L, v.display_h); lua_setfield(L, -2, "height");
    lua_pushnumber(L, v.dpi_scale); lua_setfield(L, -2, "dpiScale");
    lua_pushnumber(L, v.font_size); lua_setfield(L, -2, "fontSize");
    lua_pushnumber(L, static_cast<double>(v.frame)); lua_setfield(L, -2, "frame");
    return 1;
}
// draw.textSize(text [, size]) -> (width, height); (0, 0) before the overlay drew a frame.
static int l_draw_text_size(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    const float size = lua_f32(luaL_optnumber(L, 2, 0));
    if (!g6dc_text_size(size)) luaL_error(L, "ui.draw.textSize: size is 0 (font size) or 1..512");
    if (g6dc_text_len(text) < 0) luaL_error(L, "ui.draw.textSize: text longer than 4096 bytes");
    const g6_ui_draw_api* d = host_of(L)->draw;
    float w = 0, h = 0;
    if (!d || d->text_size(size, text, &w, &h) != G6_OK) w = h = 0;
    lua_pushnumber(L, w);
    lua_pushnumber(L, h);
    return 2;
}
static int l_draw_set_layer(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    std::uint32_t layer;
    if (std::strcmp(name, "background") == 0) layer = G6_UI_LAYER_BACKGROUND;
    else if (std::strcmp(name, "foreground") == 0) layer = G6_UI_LAYER_FOREGROUND;
    else { luaL_error(L, "ui.draw.setLayer: layer is 'background' or 'foreground', not '%s'", name); return 0; }
    const g6_ui_draw_api* d = d_live(L, "setLayer");
    return d_ret(L, d ? d->set_layer(layer) : 0);
}
static int l_draw_push_clip(lua_State* L) {
    const float x0 = d_num(L, 1), y0 = d_num(L, 2), x1 = d_num(L, 3), y1 = d_num(L, 4);
    d_check(L, "pushClipRect", g6dc_check_rect4(x0, y0, x1, y1));
    const g6_ui_draw_api* d = d_live(L, "pushClipRect");
    return d_ret(L, d ? d->push_clip_rect(x0, y0, x1, y1) : 0);
}
static int l_draw_pop_clip(lua_State* L) {
    const g6_ui_draw_api* d = d_live(L, "popClipRect");
    return d_ret(L, d ? d->pop_clip_rect() : 0);
}
// draw.line(x0, y0, x1, y1, color [, thickness])
static int l_draw_line(lua_State* L) {
    const float x0 = d_num(L, 1), y0 = d_num(L, 2), x1 = d_num(L, 3), y1 = d_num(L, 4);
    const std::uint32_t c = d_color(L, 5, "line");
    const float t = lua_f32(luaL_optnumber(L, 6, 1));
    d_check(L, "line", g6dc_check_line(x0, y0, x1, y1, t));
    const g6_ui_draw_api* d = d_live(L, "line");
    return d_ret(L, d ? d->line(x0, y0, x1, y1, c, t) : 0);
}
// draw.polyline(points, color [, {thickness, closed}])
static int l_draw_polyline(lua_State* L) {
    const std::vector<g6_ui_vec2> p = d_points(L, 1, "polyline");
    const std::uint32_t c = d_color(L, 2, "polyline");
    const float t = d_opt(L, 3, "thickness", 1);
    const std::uint32_t flags = opt_flag(L, 3, "closed") ? G6_UI_POLYLINE_CLOSED : 0u;
    d_check(L, "polyline", g6dc_check_polyline(p.data(), static_cast<std::int32_t>(p.size()), t, flags));
    const g6_ui_draw_api* d = d_live(L, "polyline");
    return d_ret(L, d ? d->polyline(p.data(), static_cast<std::int32_t>(p.size()), c, t, flags) : 0);
}
// draw.convexPolyFilled(points, color)
static int l_draw_convex(lua_State* L) {
    const std::vector<g6_ui_vec2> p = d_points(L, 1, "convexPolyFilled");
    const std::uint32_t c = d_color(L, 2, "convexPolyFilled");
    d_check(L, "convexPolyFilled", g6dc_check_points(p.data(), static_cast<std::int32_t>(p.size()), 3));
    const g6_ui_draw_api* d = d_live(L, "convexPolyFilled");
    return d_ret(L, d ? d->convex_poly_filled(p.data(), static_cast<std::int32_t>(p.size()), c) : 0);
}
// draw.circle(cx, cy, r, color [, {thickness, segments}])
static int l_draw_circle(lua_State* L) {
    const float cx = d_num(L, 1), cy = d_num(L, 2), r = d_num(L, 3);
    const std::uint32_t c = d_color(L, 4, "circle");
    const float t = d_opt(L, 5, "thickness", 1);
    const std::int32_t seg = d_segments(L, 5, "circle");
    d_check(L, "circle", g6dc_check_circle(cx, cy, r, seg));
    d_check(L, "circle", g6dc_thickness(t) ? nullptr : "thickness not in (0, 256]");
    const g6_ui_draw_api* d = d_live(L, "circle");
    return d_ret(L, d ? d->circle(cx, cy, r, c, seg, t) : 0);
}
// draw.circleFilled(cx, cy, r, color [, {segments}])
static int l_draw_circle_filled(lua_State* L) {
    const float cx = d_num(L, 1), cy = d_num(L, 2), r = d_num(L, 3);
    const std::uint32_t c = d_color(L, 4, "circleFilled");
    const std::int32_t seg = d_segments(L, 5, "circleFilled");
    d_check(L, "circleFilled", g6dc_check_circle(cx, cy, r, seg));
    const g6_ui_draw_api* d = d_live(L, "circleFilled");
    return d_ret(L, d ? d->circle_filled(cx, cy, r, c, seg) : 0);
}
// draw.arc(cx, cy, r, a0, a1, color [, {thickness, segments}])
static int l_draw_arc(lua_State* L) {
    const float cx = d_num(L, 1), cy = d_num(L, 2), r = d_num(L, 3), a0 = d_num(L, 4), a1 = d_num(L, 5);
    const std::uint32_t c = d_color(L, 6, "arc");
    const float t = d_opt(L, 7, "thickness", 1);
    const std::int32_t seg = d_segments(L, 7, "arc");
    d_check(L, "arc", g6dc_check_arc(cx, cy, r, a0, a1, seg));
    d_check(L, "arc", g6dc_thickness(t) ? nullptr : "thickness not in (0, 256]");
    const g6_ui_draw_api* d = d_live(L, "arc");
    return d_ret(L, d ? d->arc(cx, cy, r, a0, a1, c, seg, t) : 0);
}
// draw.ringFilled(cx, cy, rInner, rOuter, a0, a1, color [, {segments}])
static int l_draw_ring(lua_State* L) {
    const float cx = d_num(L, 1), cy = d_num(L, 2), ri = d_num(L, 3), ro = d_num(L, 4), a0 = d_num(L, 5), a1 = d_num(L, 6);
    const std::uint32_t c = d_color(L, 7, "ringFilled");
    const std::int32_t seg = d_segments(L, 8, "ringFilled");
    d_check(L, "ringFilled", g6dc_check_ring(cx, cy, ri, ro, a0, a1, seg));
    const g6_ui_draw_api* d = d_live(L, "ringFilled");
    return d_ret(L, d ? d->ring_filled(cx, cy, ri, ro, a0, a1, c, seg) : 0);
}
// draw.rect(x0, y0, x1, y1, color [, {rounding, thickness}])
static int l_draw_rect(lua_State* L) {
    const float x0 = d_num(L, 1), y0 = d_num(L, 2), x1 = d_num(L, 3), y1 = d_num(L, 4);
    const std::uint32_t c = d_color(L, 5, "rect");
    const float rounding = d_opt(L, 6, "rounding", 0), t = d_opt(L, 6, "thickness", 1);
    d_check(L, "rect", g6dc_check_rect(x0, y0, x1, y1, rounding));
    d_check(L, "rect", g6dc_thickness(t) ? nullptr : "thickness not in (0, 256]");
    const g6_ui_draw_api* d = d_live(L, "rect");
    return d_ret(L, d ? d->rect(x0, y0, x1, y1, c, rounding, t) : 0);
}
// draw.rectFilled(x0, y0, x1, y1, color [, {rounding}])
static int l_draw_rect_filled(lua_State* L) {
    const float x0 = d_num(L, 1), y0 = d_num(L, 2), x1 = d_num(L, 3), y1 = d_num(L, 4);
    const std::uint32_t c = d_color(L, 5, "rectFilled");
    const float rounding = d_opt(L, 6, "rounding", 0);
    d_check(L, "rectFilled", g6dc_check_rect(x0, y0, x1, y1, rounding));
    const g6_ui_draw_api* d = d_live(L, "rectFilled");
    return d_ret(L, d ? d->rect_filled(x0, y0, x1, y1, c, rounding) : 0);
}
// draw.text(x, y, text [, {color, size, align = "left"|"center"|"right", valign = "top"|"middle"|"bottom"}])
static int l_draw_text(lua_State* L) {
    const float x = d_num(L, 1), y = d_num(L, 2);
    const char* text = luaL_checkstring(L, 3);
    std::uint32_t c = G6_UI_RGBA(255, 255, 255, 255);
    if (lua_istable(L, 4)) {
        lua_getfield(L, 4, "color");
        if (!lua_isnil(L, -1)) c = d_color(L, lua_gettop(L), "text");
        lua_pop(L, 1);
    }
    const float size = d_opt(L, 4, "size", 0);
    std::uint32_t align = 0;
    if (lua_istable(L, 4)) {
        static const char* const h[] = { "left", "center", "right" };
        static const char* const v[] = { "top", "middle", "bottom" };
        lua_getfield(L, 4, "align");
        if (!lua_isnil(L, -1)) {
            const char* a = luaL_checkstring(L, -1);
            int k = 0;
            while (k < 3 && std::strcmp(a, h[k]) != 0) ++k;
            if (k == 3) luaL_error(L, "ui.draw.text: align is left/center/right, not \"%s\"", a);
            align |= static_cast<std::uint32_t>(k);
        }
        lua_pop(L, 1);
        lua_getfield(L, 4, "valign");
        if (!lua_isnil(L, -1)) {
            const char* a = luaL_checkstring(L, -1);
            int k = 0;
            while (k < 3 && std::strcmp(a, v[k]) != 0) ++k;
            if (k == 3) luaL_error(L, "ui.draw.text: valign is top/middle/bottom, not \"%s\"", a);
            align |= static_cast<std::uint32_t>(k) << 2;
        }
        lua_pop(L, 1);
    }
    d_check(L, "text", g6dc_check_text(x, y, size, align, text));
    const g6_ui_draw_api* d = d_live(L, "text");
    return d_ret(L, d ? d->text(x, y, size, c, align, text) : 0);
}

static const luaL_Reg kUiDrawLib[] = {
    { "available", l_draw_available }, { "rgba", l_draw_rgba }, { "viewport", l_draw_viewport }, { "textSize", l_draw_text_size },
    { "setLayer", l_draw_set_layer }, { "pushClipRect", l_draw_push_clip }, { "popClipRect", l_draw_pop_clip },
    { "line", l_draw_line }, { "polyline", l_draw_polyline }, { "convexPolyFilled", l_draw_convex }, { "circle", l_draw_circle },
    { "circleFilled", l_draw_circle_filled }, { "arc", l_draw_arc }, { "ringFilled", l_draw_ring }, { "rect", l_draw_rect },
    { "rectFilled", l_draw_rect_filled }, { "text", l_draw_text },
    { nullptr, nullptr },
};

// ui.hud(name, fn) = ui.onFrame(name, fn, { always = true })
static int l_ui_hud(lua_State* L) {
    luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_settop(L, 2);
    lua_createtable(L, 0, 1);
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "always");
    return l_ui_on_frame(L);
}

// ------------------------------------------------------------------ the game's UI apps (@gta6/ui, API 0.10)
// The g6_ui_apps_api C ABI (sdk/docs/ui_apps.md; types: sdk/luau/types/ui.luau). An app or state is a number (the
// joaat hash) or a name (hashed here). Reads work in scripts and frame callbacks; appLaunch / appClose return ok, status
// and are refused inside a frame callback (as natives are). @gta6/phone turns the reads into events.
static uint32_t check_app(lua_State* L, int idx) {
    if (lua_type(L, idx) == LUA_TSTRING) return g6_joaat(lua_tostring(L, idx));
    const double v = luaL_checknumber(L, idx);
    if (!(v >= 0 && v <= 4294967295.0) || v != static_cast<double>(static_cast<uint32_t>(v)))
        luaL_argerror(L, idx, "an app id or state: a name or a 32-bit hash");
    return static_cast<uint32_t>(v);
}
static const char* uiapps_status_name(g6_status st) {
    switch (st) {
    case G6_OK: return "ok";
    case G6_E_INVALID_ARG: return "invalid argument";
    case G6_E_NOT_ON_SCRIPT_THREAD: return "not on the script thread";
    case G6_E_UNSUPPORTED_BUILD: return "unsupported game build";
    case G6_E_ONLINE_SESSION: return "online session (refused)";
    case G6_E_NOT_IMPLEMENTED: return "not available (gated, see sdk/docs/ui_apps.md)";
    case G6_E_NOT_FOUND: return "app not registered";
    case G6_E_INTERNAL: return "internal error";
    default: return "error";
    }
}
static const char* uiapps_why_name(int32_t w) {
    static const char* const names[] = { "ok", "unbound", "no_registry", "not_registered", "bad_registry", "unknown_layout",
                                         "bad_app" };
    return w >= 0 && w <= 6 ? names[w] : "unknown";
}
static const g6_ui_apps_api* apps_of(lua_State* L, const char* fn) {
    g6_luau_host* h = host_of(L);
    if (!h->apps) luaL_error(L, "ui.%s: the host has no UI-app layer (runtime older than API 0.10)", fn);
    return h->apps;
}
static int l_ui_apps_available(lua_State* L) {
    lua_pushboolean(L, host_of(L)->apps != nullptr);
    return 1;
}
static int l_ui_app_caps(lua_State* L) {
    const g6_luau_host* h = host_of(L);
    lua_pushnumber(L, h->apps ? h->apps->caps() : 0);
    return 1;
}
// appInfo(app) -> { app, bound, registered, active, running, state, stackDepth, flags, blocker, phase, why }
static int l_ui_app_info(lua_State* L) {
    const uint32_t app = check_app(L, 1);
    g6_ui_app_info i{};
    i.size = sizeof i;
    if (apps_of(L, "appInfo")->read(app, &i) != G6_OK) luaL_error(L, "ui.appInfo failed");
    lua_createtable(L, 0, 11);
    lua_pushnumber(L, i.app); lua_setfield(L, -2, "app");
    lua_pushboolean(L, i.bound != 0); lua_setfield(L, -2, "bound");
    lua_pushboolean(L, i.registered != 0); lua_setfield(L, -2, "registered");
    lua_pushboolean(L, i.active != 0); lua_setfield(L, -2, "active");
    lua_pushboolean(L, i.running != 0); lua_setfield(L, -2, "running");
    lua_pushnumber(L, i.state); lua_setfield(L, -2, "state");
    lua_pushnumber(L, i.stack_depth); lua_setfield(L, -2, "stackDepth");
    lua_pushnumber(L, i.flags); lua_setfield(L, -2, "flags");
    lua_pushnumber(L, i.blocker); lua_setfield(L, -2, "blocker");
    lua_pushnumber(L, i.phase); lua_setfield(L, -2, "phase");
    lua_pushstring(L, uiapps_why_name(i.why)); lua_setfield(L, -2, "why");
    return 1;
}
static int l_ui_app_is_active(lua_State* L) {
    const uint32_t app = check_app(L, 1);
    lua_pushboolean(L, apps_of(L, "appIsActive")->is_active(app) != 0);
    return 1;
}
static int l_ui_app_is_running(lua_State* L) {
    const uint32_t app = check_app(L, 1);
    lua_pushboolean(L, apps_of(L, "appIsRunning")->is_running(app) != 0);
    return 1;
}
static int l_ui_app_state(lua_State* L) {
    const uint32_t app = check_app(L, 1);
    lua_pushnumber(L, apps_of(L, "appState")->state(app));
    return 1;
}
static int l_ui_app_list(lua_State* L) {
    const g6_ui_apps_api* a = apps_of(L, "appList");
    const uint32_t n = a->list(nullptr, 0);
    std::vector<uint32_t> ids(n);
    const uint32_t total = n ? a->list(ids.data(), n) : 0;
    const uint32_t k = total < n ? total : n;
    lua_createtable(L, static_cast<int>(k), 0);
    for (uint32_t i = 0; i < k; ++i) {
        lua_pushnumber(L, ids[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}
// appLaunch(app, entry?) -> ok, status, result
static int l_ui_app_launch(lua_State* L) {
    const uint32_t app = check_app(L, 1);
    const uint32_t entry = lua_isnoneornil(L, 2) ? 0u : check_app(L, 2);
    const g6_ui_apps_api* a = apps_of(L, "appLaunch");
    int32_t r = 0;
    const g6_status st = host_of(L)->ui_in_frame ? G6_E_NOT_ON_SCRIPT_THREAD : a->launch(app, entry, &r);
    lua_pushboolean(L, st == G6_OK);
    lua_pushstring(L, uiapps_status_name(st));
    lua_pushnumber(L, r);
    return 3;
}
// appClose(app, flag?) -> ok, status
static int l_ui_app_close(lua_State* L) {
    const uint32_t app = check_app(L, 1);
    int32_t flag = 0;   // nil / false / 0 -> 0; true / any other number -> 1 (refused: meaning unknown)
    if (lua_type(L, 2) == LUA_TBOOLEAN) flag = lua_toboolean(L, 2) ? 1 : 0;
    else if (!lua_isnoneornil(L, 2)) flag = luaL_checknumber(L, 2) != 0 ? 1 : 0;
    const g6_ui_apps_api* a = apps_of(L, "appClose");
    const g6_status st = host_of(L)->ui_in_frame ? G6_E_NOT_ON_SCRIPT_THREAD : a->close(app, flag);
    lua_pushboolean(L, st == G6_OK);
    lua_pushstring(L, uiapps_status_name(st));
    return 2;
}

static const luaL_Reg kUiLib[] = {
    { "onFrame", l_ui_on_frame }, { "hud", l_ui_hud }, { "remove", l_ui_remove }, { "available", l_ui_available }, { "defer", l_ui_defer },
    { "window", l_ui_window }, { "beginWindow", l_ui_begin_window }, { "endWindow", l_ui_end_window },
    { "setNextWindowPos", l_ui_set_next_window_pos }, { "setNextWindowSize", l_ui_set_next_window_size },
    { "text", l_ui_text }, { "textColored", l_ui_text_colored }, { "button", l_ui_button }, { "checkbox", l_ui_checkbox },
    { "sliderInt", l_ui_slider_int }, { "sliderFloat", l_ui_slider_float }, { "inputText", l_ui_input_text },
    { "combo", l_ui_combo }, { "separator", l_ui_separator }, { "sameLine", l_ui_same_line },
    { "tree", l_ui_tree }, { "treeNode", l_ui_tree_node }, { "treePop", l_ui_tree_pop },
    { "tabBar", l_ui_tab_bar }, { "tab", l_ui_tab }, { "beginTabBar", l_ui_begin_tab_bar }, { "endTabBar", l_ui_end_tab_bar },
    { "beginTabItem", l_ui_begin_tab_item }, { "endTabItem", l_ui_end_tab_item },
    { "colorEdit", l_ui_color_edit }, { "plotLines", l_ui_plot_lines },
    { "objective", l_ui_objective }, { "clearObjective", l_ui_clear_objective },
    { "objectiveDisplayed", l_ui_objective_displayed },
    { "busySpinner", l_ui_busy_spinner }, { "busySpinnerOff", l_ui_busy_spinner_off },
    { "busySpinnerIsOn", l_ui_busy_spinner_is_on },
    { "appsAvailable", l_ui_apps_available }, { "appCaps", l_ui_app_caps }, { "appInfo", l_ui_app_info },
    { "appIsActive", l_ui_app_is_active }, { "appIsRunning", l_ui_app_is_running }, { "appState", l_ui_app_state },
    { "appList", l_ui_app_list }, { "appLaunch", l_ui_app_launch }, { "appClose", l_ui_app_close },
    { nullptr, nullptr },
};

// ------------------------------------------------------------------ input lib (@gta6/input)
// The g6_input_api C ABI (sdk/docs/input.md; types: sdk/luau/types/input.luau). Action ids are numbers; bindings are
// the text form ("PAD_RB, KEY_2"). The script layer (@gta6/game: m.action, m.onAction, m.claim, m.inject) sits on it.
static const char* g6_status_name(g6_status st) {
    switch (st) {
    case G6_OK: return "ok";
    case G6_E_INVALID_ARG: return "invalid argument";
    case G6_E_NOT_ON_SCRIPT_THREAD: return "not on the script thread";
    case G6_E_NOT_IMPLEMENTED: return "not available on this host";
    default: return "error";
    }
}
static const g6_input_api* input_of(lua_State* L, const char* fn) {
    g6_luau_host* h = host_of(L);
    if (!h->input) luaL_error(L, "input.%s: the host has no input layer (runtime older than API 0.5)", fn);
    if (h->ui_in_frame) luaL_error(L, "input.%s: not inside a ui frame callback (use it from a script)", fn);
    return h->input;
}
static g6_input_action check_action(lua_State* L, int idx) {
    const double v = luaL_checknumber(L, idx);
    if (!(v >= 1 && v <= 4294967295.0)) luaL_argerror(L, idx, "not an input action id");
    return static_cast<g6_input_action>(v);
}

static int l_input_available(lua_State* L) {
    lua_pushboolean(L, host_of(L)->input != nullptr);
    return 1;
}
static int l_input_caps(lua_State* L) {
    lua_pushnumber(L, input_of(L, "caps")->caps());
    return 1;
}
// register(name, kind "digital"|"analog", bindings, label?) -> id
static int l_input_register(lua_State* L) {
    const g6_input_api* in = input_of(L, "register");
    const char* name = luaL_checkstring(L, 1);
    const char* kind = luaL_checkstring(L, 2);
    const char* bindings = luaL_checkstring(L, 3);
    const char* label = luaL_optstring(L, 4, nullptr);
    g6_input_action_desc d{ sizeof(g6_input_action_desc), 0, name, bindings, label };
    if (!std::strcmp(kind, "analog")) d.kind = G6_INPUT_ANALOG;
    else if (std::strcmp(kind, "digital") != 0) luaL_argerror(L, 2, "\"digital\" or \"analog\"");
    g6_input_action id = 0;
    const g6_status st = in->action_register(&d, &id);
    if (st != G6_OK) luaL_error(L, "input.register('%s', '%s'): %s (see the log)", name, bindings, g6_status_name(st));
    lua_pushnumber(L, id);
    return 1;
}
static int l_input_find(lua_State* L) {
    g6_input_action id = 0;
    if (input_of(L, "find")->action_find(luaL_checkstring(L, 1), &id) == G6_OK) lua_pushnumber(L, id);
    else lua_pushnil(L);
    return 1;
}
static int l_input_unregister(lua_State* L) {
    lua_pushboolean(L, input_of(L, "unregister")->action_unregister(check_action(L, 1)) == G6_OK);
    return 1;
}
// state(id) -> pressed, justPressed, justReleased, value, heldMs, claimed
static int l_input_state(lua_State* L) {
    g6_input_action_state s{};
    s.size = sizeof s;
    const g6_status st = input_of(L, "state")->action_state(check_action(L, 1), &s);
    if (st != G6_OK) luaL_error(L, "input.state: %s", g6_status_name(st));
    lua_pushboolean(L, s.pressed != 0);
    lua_pushboolean(L, s.just_pressed != 0);
    lua_pushboolean(L, s.just_released != 0);
    lua_pushnumber(L, s.value);
    lua_pushnumber(L, static_cast<double>(s.held_ms));
    lua_pushboolean(L, s.claimed != 0);
    return 6;
}
static int l_input_bindings(lua_State* L) {
    char buf[512];
    if (input_of(L, "bindings")->action_bindings(check_action(L, 1), buf, sizeof buf) != G6_OK) lua_pushnil(L);
    else lua_pushstring(L, buf);
    return 1;
}
// rebind(id, text | nil) -> ok
static int l_input_rebind(lua_State* L) {
    const g6_input_action a = check_action(L, 1);
    const char* text = lua_isnoneornil(L, 2) ? nullptr : luaL_checkstring(L, 2);
    lua_pushboolean(L, input_of(L, "rebind")->action_rebind(a, text) == G6_OK);
    return 1;
}
static int l_input_save(lua_State* L) { lua_pushboolean(L, input_of(L, "save")->config_save() == G6_OK); return 1; }
static int l_input_load(lua_State* L) { lua_pushboolean(L, input_of(L, "load")->config_load() == G6_OK); return 1; }
static int l_input_claim(lua_State* L) {
    const g6_input_action a = check_action(L, 1);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    lua_pushboolean(L, input_of(L, "claim")->claim_set(a, lua_toboolean(L, 2)) == G6_OK);
    return 1;
}
static void push_pad(lua_State* L, const g6_pad_state& p) {
    lua_createtable(L, 0, 9);
    lua_pushboolean(L, p.connected != 0); lua_setfield(L, -2, "connected");
    lua_pushnumber(L, p.buttons); lua_setfield(L, -2, "buttons");
    lua_pushnumber(L, p.sequence); lua_setfield(L, -2, "sequence");
    lua_pushnumber(L, p.lt); lua_setfield(L, -2, "lt");
    lua_pushnumber(L, p.rt); lua_setfield(L, -2, "rt");
    lua_pushnumber(L, p.lx); lua_setfield(L, -2, "lx");
    lua_pushnumber(L, p.ly); lua_setfield(L, -2, "ly");
    lua_pushnumber(L, p.rx); lua_setfield(L, -2, "rx");
    lua_pushnumber(L, p.ry); lua_setfield(L, -2, "ry");
}
// pad(slot? 0..3, nil = every pad merged) -> table
static int l_input_pad(lua_State* L) {
    const uint32_t slot = lua_isnoneornil(L, 1) ? G6_PAD_ANY : static_cast<uint32_t>(luaL_checkinteger(L, 1));
    g6_pad_state p{};
    p.size = sizeof p;
    const g6_status st = input_of(L, "pad")->pad_state(slot, &p);
    if (st != G6_OK) luaL_error(L, "input.pad(%u): %s", slot, g6_status_name(st));
    push_pad(L, p);
    return 1;
}
static int l_input_key(lua_State* L) {
    const int vk = luaL_checkinteger(L, 1);
    if (vk < 0 || vk > 255) luaL_argerror(L, 1, "a virtual key 0..255");
    lua_pushboolean(L, input_of(L, "key")->key_down(static_cast<uint32_t>(vk)) != 0);
    return 1;
}
static int l_input_frame(lua_State* L) {
    g6_input_frame f{};
    f.size = sizeof f;
    const g6_status st = input_of(L, "frame")->frame_info(&f);
    if (st != G6_OK) luaL_error(L, "input.frame: %s", g6_status_name(st));
    lua_createtable(L, 0, 5);
    lua_pushnumber(L, f.gate); lua_setfield(L, -2, "gate");
    lua_pushnumber(L, f.pads); lua_setfield(L, -2, "pads");
    lua_pushnumber(L, f.sources); lua_setfield(L, -2, "sources");
    lua_pushnumber(L, static_cast<double>(f.frame)); lua_setfield(L, -2, "frame");
    lua_pushnumber(L, static_cast<double>(f.time_ms)); lua_setfield(L, -2, "timeMs");
    return 1;
}
static float opt_field(lua_State* L, int idx, const char* key) {
    lua_getfield(L, idx, key);
    const float v = lua_isnil(L, -1) ? 0.f : static_cast<float>(luaL_checknumber(L, -1));
    lua_pop(L, 1);
    return v;
}
// inject(source, { buttons = n, lt, rt, lx, ly, rx, ry } | nil) -> ok
static int l_input_inject(lua_State* L) {
    const g6_input_api* in = input_of(L, "inject");
    const char* source = luaL_checkstring(L, 1);
    if (lua_isnoneornil(L, 2)) { lua_pushboolean(L, in->inject_set(source, nullptr) == G6_OK); return 1; }
    luaL_checktype(L, 2, LUA_TTABLE);
    g6_pad_state p{};
    p.size = sizeof p;
    p.buttons = static_cast<uint32_t>(opt_field(L, 2, "buttons"));
    p.lt = opt_field(L, 2, "lt"); p.rt = opt_field(L, 2, "rt");
    p.lx = opt_field(L, 2, "lx"); p.ly = opt_field(L, 2, "ly");
    p.rx = opt_field(L, 2, "rx"); p.ry = opt_field(L, 2, "ry");
    lua_pushboolean(L, in->inject_set(source, &p) == G6_OK);
    return 1;
}

// input ABI 1.1: the input modal (sdk/docs/input.md, "Modal")
static int l_input_has_modal(lua_State* L) {
    const g6_input_api* in = input_of(L, "hasModal");
    lua_pushboolean(L, g6_input_has_modal(in));
    return 1;
}
// setModal(owner, active) -> ok
static int l_input_set_modal(lua_State* L) {
    const g6_input_api* in = input_of(L, "setModal");
    const char* owner = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    if (!g6_input_has_modal(in)) luaL_error(L, "input.setModal: the runtime predates input ABI 1.1");
    lua_pushboolean(L, in->modal_set(owner, lua_toboolean(L, 2)) == G6_OK);
    return 1;
}
// modalHeld(owner?) -> number of holders (nil owner) or 1/0
static int l_input_modal_held(lua_State* L) {
    const g6_input_api* in = input_of(L, "modalHeld");
    const char* owner = lua_isnoneornil(L, 1) ? nullptr : luaL_checkstring(L, 1);
    lua_pushnumber(L, g6_input_has_modal(in) ? in->modal_held(owner) : 0);
    return 1;
}

// input ABI 1.2: the host keymap (sdk/docs/input.md, "Host keymap")
static int l_input_has_host_keymap(lua_State* L) {
    const g6_input_api* in = input_of(L, "hasHostKeymap");
    lua_pushboolean(L, g6_input_has_host_keymap(in));
    return 1;
}
// setHostKeymap(owner, active) -> ok
static int l_input_set_host_keymap(lua_State* L) {
    const g6_input_api* in = input_of(L, "setHostKeymap");
    const char* owner = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    if (!g6_input_has_host_keymap(in)) luaL_error(L, "input.setHostKeymap: the runtime predates input ABI 1.2");
    lua_pushboolean(L, in->host_keymap_set(owner, lua_toboolean(L, 2)) == G6_OK);
    return 1;
}
// hostKeymapHeld(owner?) -> number of holders (nil owner) or 1/0
static int l_input_host_keymap_held(lua_State* L) {
    const g6_input_api* in = input_of(L, "hostKeymapHeld");
    const char* owner = lua_isnoneornil(L, 1) ? nullptr : luaL_checkstring(L, 1);
    lua_pushnumber(L, g6_input_has_host_keymap(in) ? in->host_keymap_held(owner) : 0);
    return 1;
}

static const luaL_Reg kInputLib[] = {
    {"available", l_input_available}, {"caps", l_input_caps}, {"register", l_input_register}, {"find", l_input_find},
    {"unregister", l_input_unregister}, {"state", l_input_state}, {"bindings", l_input_bindings},
    {"rebind", l_input_rebind}, {"save", l_input_save}, {"load", l_input_load}, {"claim", l_input_claim},
    {"pad", l_input_pad}, {"key", l_input_key}, {"frame", l_input_frame}, {"inject", l_input_inject},
    {"hasModal", l_input_has_modal}, {"setModal", l_input_set_modal}, {"modalHeld", l_input_modal_held},
    {"hasHostKeymap", l_input_has_host_keymap}, {"setHostKeymap", l_input_set_host_keymap},
    {"hostKeymapHeld", l_input_host_keymap_held},
    {nullptr, nullptr},
};

// ------------------------------------------------------------------ vehicle lib (@gta6/vehicle), API 0.6
// The g6_vehicle_state_api C ABI (sdk/docs/vehicle.md; types: sdk/luau/types/vehicle.luau). Memory reads in the
// runtime: allowed from scripts and from UI frame callbacks. Vehicle ids are numbers (opaque, compare only).
static const char* const kSeatNames[] = { "none", "driver", "aircraft_pilot", "passenger" };
static const char* const kWhyNames[] = { "ok", "unbound", "frontend", "game_paused", "second_pause", "pause_tokens", "map_open",
                                         "no_player", "bad_player", "on_foot", "bad_ecs", "bad_vehicle", "driver_unknown" };
static const char* seat_name(int32_t s) { return s >= 0 && s <= 3 ? kSeatNames[s] : "none"; }
static const char* why_name(int32_t w) { return w >= 0 && w <= 12 ? kWhyNames[w] : "unknown"; }

static const g6_vehicle_state_api* vehicle_of(lua_State* L, const char* fn) {
    g6_luau_host* h = host_of(L);
    if (!h->vehicle) luaL_error(L, "vehicle.%s: the host has no vehicle layer (runtime older than API 0.6)", fn);
    return h->vehicle;
}
static int l_vehicle_available(lua_State* L) {
    lua_pushboolean(L, host_of(L)->vehicle != nullptr);
    return 1;
}
static int l_vehicle_in_play(lua_State* L) {
    lua_pushboolean(L, vehicle_of(L, "inPlay")->in_play() != 0);
    return 1;
}
static int l_vehicle_seat(lua_State* L) {
    lua_pushstring(L, seat_name(vehicle_of(L, "seat")->seat()));
    return 1;
}
static int l_vehicle_player_vehicle(lua_State* L) {
    lua_pushnumber(L, static_cast<double>(vehicle_of(L, "playerVehicleId")->player_vehicle()));
    return 1;
}
static int l_vehicle_is_aircraft(lua_State* L) {
    const double id = luaL_checknumber(L, 1);
    const g6_vehicle_state_api* v = vehicle_of(L, "isAircraft");
    lua_pushboolean(L, id >= 0 && id < 18446744073709551616.0 && v->vehicle_is_aircraft(static_cast<uint64_t>(id)) != 0);
    return 1;
}
static int l_vehicle_cinematic(lua_State* L) {
    lua_pushboolean(L, vehicle_of(L, "cinematicCameraActive")->cinematic_camera_active() != 0);
    return 1;
}
// read() -> { bound, inPlay, seat, aircraft, cinematic, vehicleType, vehicleId, why }
static int l_vehicle_read(lua_State* L) {
    g6_vehicle_state s{};
    s.size = sizeof s;
    if (vehicle_of(L, "read")->read(&s) != G6_OK) luaL_error(L, "vehicle.read failed");
    lua_createtable(L, 0, 8);
    lua_pushboolean(L, s.bound != 0); lua_setfield(L, -2, "bound");
    lua_pushboolean(L, s.in_play != 0); lua_setfield(L, -2, "inPlay");
    lua_pushstring(L, seat_name(s.seat)); lua_setfield(L, -2, "seat");
    lua_pushboolean(L, s.aircraft != 0); lua_setfield(L, -2, "aircraft");
    lua_pushboolean(L, s.cinematic != 0); lua_setfield(L, -2, "cinematic");
    lua_pushnumber(L, s.vehicle_type); lua_setfield(L, -2, "vehicleType");
    lua_pushnumber(L, static_cast<double>(s.vehicle)); lua_setfield(L, -2, "vehicleId");
    lua_pushstring(L, why_name(s.why)); lua_setfield(L, -2, "why");
    return 1;
}
static const luaL_Reg kVehicleLib[] = {
    {"available", l_vehicle_available}, {"inPlay", l_vehicle_in_play}, {"seat", l_vehicle_seat},
    {"playerVehicleId", l_vehicle_player_vehicle}, {"isAircraft", l_vehicle_is_aircraft},
    {"cinematicCameraActive", l_vehicle_cinematic}, {"read", l_vehicle_read},
    {nullptr, nullptr},
};

// ------------------------------------------------------------------ inventory lib (@gta6/inventory), API 0.9
// The read-only g6_inventory_api C ABI (sdk/docs/inventory.md; types: sdk/luau/types/inventory.luau). The runtime runs
// game code for these, so they are for scripts only (an error inside a UI frame callback). Failures raise an error
// ("inventory.money.get: not found"); lookups that can miss return nil (fromPed, fromId, garage.recordOf). Balances are
// signed 64-bit in the game and Luau numbers: exact up to 2^53.
static const g6_inventory_api* inventory_of(lua_State* L, const char* fn) {
    g6_luau_host* h = host_of(L);
    if (!h->inventory) luaL_error(L, "inventory.%s: the host has no inventory table (runtime older than API 0.9)", fn);
    if (h->ui_in_frame) luaL_error(L, "inventory.%s: not inside a ui frame callback (use it from a script)", fn);
    return h->inventory;
}
static const char* inv_status_text(g6_status st) {
    switch (st) {
    case G6_OK: return "ok";
    case G6_E_INVALID_ARG: return "invalid argument";
    case G6_E_NOT_ON_SCRIPT_THREAD: return "not on the script thread";
    case G6_E_NOT_IMPLEMENTED: return "unavailable (see inventory.status().reason)";
    case G6_E_NOT_FOUND: return "not found";
    case G6_E_BAD_DATA: return "implausible data from the game";
    case G6_E_INTERNAL: return "the game faulted; the table is off for this session";
    default: return "error";
    }
}
static void inv_check(lua_State* L, const char* fn, g6_status st) {
    if (st != G6_OK) luaL_error(L, "inventory.%s: %s", fn, inv_status_text(st));
}
static uint32_t inv_u32(lua_State* L, int idx, const char* what) {
    const double v = luaL_checknumber(L, idx);
    if (!(v >= 0 && v <= 4294967295.0) || v != static_cast<double>(static_cast<uint32_t>(v))) luaL_argerror(L, idx, what);
    return static_cast<uint32_t>(v);
}
static uint32_t inv_opt_u32(lua_State* L, int idx, const char* what, uint32_t def) {
    return lua_isnoneornil(L, idx) ? def : inv_u32(L, idx, what);
}
// who: nil = the local player, a number = an inventory id, a 16-byte buffer = a ped (its inventory)
static uint32_t inv_who(lua_State* L, int idx, const char* fn, const g6_inventory_api* t) {
    if (lua_isnoneornil(L, idx)) return G6_INV_LOCAL_PLAYER;
    if (lua_isbuffer(L, idx)) {
        g6_entity e{};
        check_entity(L, idx, fn, e.lo, e.hi);
        uint32_t id = 0;
        inv_check(L, fn, t->from_ped(&e, &id));
        return id;
    }
    return inv_u32(L, idx, "an inventory id, a ped or nil");
}
static void inv_entity(lua_State* L, int idx, const char* fn, g6_entity& e) {
    e = g6_entity{};
    check_entity(L, idx, fn, e.lo, e.hi);
}
static void set_int(lua_State* L, const char* k, double v) {
    lua_pushnumber(L, v);
    lua_setfield(L, -2, k);
}
static void push_owned(lua_State* L, const g6_owned_vehicle& r) {
    lua_createtable(L, 0, 8);
    push_entity(L, r.guid_lo, r.guid_hi);   // the 128-bit GUID as 16 bytes (lo, hi)
    lua_setfield(L, -2, "guid");
    set_int(L, "itemId", r.item_id);
    set_int(L, "slot", r.slot);
    set_int(L, "vehicleId", r.vehicle_id);
    set_int(L, "estateId", r.estate_id);
    set_int(L, "carSlot", r.car_slot);
    set_int(L, "flags", r.flags);
    lua_pushboolean(L, r.estate_id != 0);
    lua_setfield(L, -2, "stored");
}
static const char* store_reason(int32_t r) {
    switch (r) {
    case G6_STORE_OK: return "ok";
    case G6_STORE_INVALID_VEHICLE: return "invalid_vehicle";
    case G6_STORE_HOT_VEHICLE: return "hot_vehicle";
    case G6_STORE_BLOCKED: return "blocked";
    case G6_STORE_STOLEN_VEHICLE: return "stolen_vehicle";
    case G6_STORE_UNNAMED_6: return "unnamed_6";
    case G6_STORE_TOO_BIG: return "too_big";
    case G6_STORE_STORAGE_FULL: return "storage_full";
    case G6_STORE_UNNAMED_11: return "unnamed_11";
    case G6_STORE_UNNAMED_12: return "unnamed_12";
    case G6_STORE_SAFEHOUSE_VEHICLE: return "safehouse_vehicle";
    default: return nullptr;
    }
}

static int l_inv_available(lua_State* L) {
    const g6_inventory_api* t = host_of(L)->inventory;
    g6_inventory_status s{};
    s.size = sizeof s;
    lua_pushboolean(L, t && t->status(&s) == G6_OK && s.available);
    return 1;
}
// status() -> { available, moneyOk, garageOk, nativesOk, calls, faults, reason }
static int l_inv_status(lua_State* L) {
    const g6_inventory_api* t = host_of(L)->inventory;
    g6_inventory_status s{};
    s.size = sizeof s;
    if (!t) std::snprintf(s.reason, sizeof s.reason, "the host has no inventory table (runtime older than API 0.9)");
    else if (t->status(&s) != G6_OK) std::snprintf(s.reason, sizeof s.reason, "status() failed");
    lua_createtable(L, 0, 7);
    lua_pushboolean(L, s.available != 0); lua_setfield(L, -2, "available");
    lua_pushboolean(L, s.money_ok != 0); lua_setfield(L, -2, "moneyOk");
    lua_pushboolean(L, s.garage_ok != 0); lua_setfield(L, -2, "garageOk");
    lua_pushboolean(L, s.natives_ok != 0); lua_setfield(L, -2, "nativesOk");
    set_int(L, "calls", static_cast<double>(s.calls));
    set_int(L, "faults", static_cast<double>(s.faults));
    s.reason[sizeof s.reason - 1] = 0;
    lua_pushstring(L, s.reason); lua_setfield(L, -2, "reason");
    return 1;
}
static int l_inv_local(lua_State* L) {
    uint32_t id = 0;
    inv_check(L, "localPlayer", inventory_of(L, "localPlayer")->local_player(&id));
    lua_pushnumber(L, id);
    return 1;
}
// fromPed(ped) -> inventory id, or nil when the ped has none
static int l_inv_from_ped(lua_State* L) {
    const g6_inventory_api* t = inventory_of(L, "fromPed");
    g6_entity e;
    inv_entity(L, 1, "inventory.fromPed", e);
    uint32_t id = 0;
    const g6_status st = t->from_ped(&e, &id);
    if (st == G6_E_NOT_FOUND) { lua_pushnil(L); return 1; }
    inv_check(L, "fromPed", st);
    lua_pushnumber(L, id);
    return 1;
}
// fromId(id) -> id when the game has that inventory, else nil
static int l_inv_from_id(lua_State* L) {
    const g6_inventory_api* t = inventory_of(L, "fromId");
    const uint32_t id = inv_u32(L, 1, "an inventory id");
    const g6_status st = t->from_id(id);
    if (st == G6_E_NOT_FOUND) { lua_pushnil(L); return 1; }
    inv_check(L, "fromId", st);
    lua_pushnumber(L, id);
    return 1;
}
// money.get(who?, slot?) -> number (slot defaults to SLOT_CASH)
static int l_money_get(lua_State* L) {
    const g6_inventory_api* t = inventory_of(L, "money.get");
    const uint32_t id = inv_who(L, 1, "inventory.money.get", t);
    const uint32_t slot = inv_opt_u32(L, 2, "a slot hash", G6_SLOT_CASH);
    int64_t v = 0;
    inv_check(L, "money.get", t->money_get(id, slot, &v));
    lua_pushnumber(L, static_cast<double>(v));
    return 1;
}
static g6_money money_read(lua_State* L, const char* fn) {
    const g6_inventory_api* t = inventory_of(L, fn);
    const uint32_t id = inv_who(L, 1, fn, t);
    g6_money m{};
    m.size = sizeof m;
    inv_check(L, fn, t->money_read(id, &m));
    return m;
}
// money.read(who?) -> { inventoryId, special, cash, stash, unnamed545aa73a, unnamed3cc9bcdc, unnamed060676cb, total }
static int l_money_read(lua_State* L) {
    const g6_money m = money_read(L, "money.read");
    lua_createtable(L, 0, 8);
    set_int(L, "inventoryId", m.inventory_id);
    lua_pushboolean(L, m.special != 0); lua_setfield(L, -2, "special");
    set_int(L, "cash", static_cast<double>(m.cash));
    set_int(L, "stash", static_cast<double>(m.stash));
    set_int(L, "unnamed545aa73a", static_cast<double>(m.unnamed_545aa73a));
    set_int(L, "unnamed3cc9bcdc", static_cast<double>(m.unnamed_3cc9bcdc));
    set_int(L, "unnamed060676cb", static_cast<double>(m.unnamed_060676cb));
    set_int(L, "total", static_cast<double>(m.total));
    return 1;
}
static int l_money_total(lua_State* L) {
    lua_pushnumber(L, static_cast<double>(money_read(L, "money.total").total));
    return 1;
}
// garage.ownedVehicles() -> { record, ... } in the game's order
static int l_garage_owned(lua_State* L) {
    const g6_inventory_api* t = inventory_of(L, "garage.ownedVehicles");
    uint32_t found = 0;
    inv_check(L, "garage.ownedVehicles", t->owned_vehicles(nullptr, 0, &found));
    std::vector<g6_owned_vehicle> recs(found + 8u);   // the list can grow between the two calls
    inv_check(L, "garage.ownedVehicles", t->owned_vehicles(recs.data(), static_cast<uint32_t>(recs.size()), &found));
    const uint32_t n = found < recs.size() ? found : static_cast<uint32_t>(recs.size());
    lua_createtable(L, static_cast<int>(n), 0);
    for (uint32_t i = 0; i < n; ++i) {
        push_owned(L, recs[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}
// garage.vehicleIdOf(vehicle) -> number (0 = no stored-car decorator)
static int l_garage_vehicle_id(lua_State* L) {
    const g6_inventory_api* t = inventory_of(L, "garage.vehicleIdOf");
    g6_entity e;
    inv_entity(L, 1, "inventory.garage.vehicleIdOf", e);
    uint32_t vid = 0;
    const g6_status st = t->vehicle_id_of(&e, &vid);
    if (st != G6_E_NOT_FOUND) inv_check(L, "garage.vehicleIdOf", st);
    lua_pushnumber(L, vid);
    return 1;
}
// garage.recordOf(vehicle) -> record, or nil when the car is not an owned one
static int l_garage_record_of(lua_State* L) {
    const g6_inventory_api* t = inventory_of(L, "garage.recordOf");
    g6_entity e;
    inv_entity(L, 1, "inventory.garage.recordOf", e);
    g6_owned_vehicle r{};
    const g6_status st = t->record_of(&e, &r);
    if (st == G6_E_NOT_FOUND) { lua_pushnil(L); return 1; }
    inv_check(L, "garage.recordOf", st);
    push_owned(L, r);
    return 1;
}
// garage.canStore(vehicle, estate?, flag?) -> can (boolean), reason ("ok", "too_big", "storage_full", "unnamed_12",
// or "reason_<n>" for a value the game's enum does not name)
static int l_garage_can_store(lua_State* L) {
    const g6_inventory_api* t = inventory_of(L, "garage.canStore");
    g6_entity e;
    inv_entity(L, 1, "inventory.garage.canStore", e);
    const uint32_t estate = inv_opt_u32(L, 2, "an estate key (0 = any owned estate)", 0);
    const uint32_t flag = inv_opt_u32(L, 3, "flag 0 or 1", 0);
    int32_t can = 0, why = 0;
    inv_check(L, "garage.canStore", t->can_store(&e, estate, flag, &can, &why));
    lua_pushboolean(L, can != 0);
    if (const char* name = store_reason(why)) lua_pushstring(L, name);
    else lua_pushfstring(L, "reason_%d", static_cast<int>(why));
    return 2;
}
static const luaL_Reg kInventoryLib[] = {
    {"available", l_inv_available}, {"status", l_inv_status}, {"localPlayer", l_inv_local},
    {"fromPed", l_inv_from_ped}, {"fromId", l_inv_from_id},
    {nullptr, nullptr},
};
static const luaL_Reg kMoneyLib[] = {
    {"get", l_money_get}, {"read", l_money_read}, {"total", l_money_total}, {nullptr, nullptr},
};
static const luaL_Reg kGarageLib[] = {
    {"ownedVehicles", l_garage_owned}, {"vehicleIdOf", l_garage_vehicle_id}, {"recordOf", l_garage_record_of},
    {"canStore", l_garage_can_store}, {nullptr, nullptr},
};

// ------------------------------------------------------------------ drivetrain lib (@gta6/drivetrain), API 0.6
// The g6_drivetrain_api C ABI (sdk/docs/vehicle.md, sdk/docs/drivetrain_abi.md; types: sdk/luau/types/drivetrain.luau).
// One-shot: every setter refreshes its target once (lapse 250 ms by default), so a mod repeats it every tick or uses
// the holds of @gta6/game (m.drivetrain(), game.player.drivetrain(), Vehicle:drivetrain()). Setters and send/clear return
// ok, status ("ok", "invalid argument", "not available on this host", ...). vehicle: 0 / nil = the player's vehicle.
static const g6_drivetrain_api* drivetrain_of(lua_State* L, const char* fn) {
    g6_luau_host* h = host_of(L);
    if (!h->drivetrain) luaL_error(L, "drivetrain.%s: the host has no drivetrain (runtime older than API 0.6)", fn);
    return h->drivetrain;
}
static int32_t opt_vehicle(lua_State* L, int idx) {
    if (lua_isnoneornil(L, idx)) return G6_DT_PLAYER_VEHICLE;
    const double v = luaL_checknumber(L, idx);
    if (!(v >= -2147483648.0 && v <= 2147483647.0)) luaL_argerror(L, idx, "a vehicle handle (0 = the player's vehicle)");
    return static_cast<int32_t>(v);
}
static uint32_t opt_lapse(lua_State* L, int idx) {
    if (lua_isnoneornil(L, idx)) return 0;
    const double v = luaL_checknumber(L, idx);
    if (!(v >= 0 && v <= 4294967295.0)) luaL_argerror(L, idx, "lapse in ms (0 = the default)");
    return static_cast<uint32_t>(v);
}
static g6_dt_targets dt_defaults() {
    g6_dt_targets t{};
    t.size = sizeof t;
    t.clutch = 1.f;
    t.throttle_min = -1.f;
    t.throttle_max = 1.f;
    return t;
}
static int dt_push_result(lua_State* L, g6_status st) {
    lua_pushboolean(L, st == G6_OK);
    lua_pushstring(L, g6_status_name(st));
    return 2;
}
static int dt_send(lua_State* L, const g6_dt_targets& t, int32_t vehicle, const char* fn) {
    return dt_push_result(L, drivetrain_of(L, fn)->set_targets(vehicle, &t));
}
static const char* hook_name(uint32_t h) {
    static const char* const names[] = { "off", "pending", "installing", "live", "failed", "removed" };
    return h <= 5 ? names[h] : "unknown";
}
static void set_num(lua_State* L, const char* k, double v) { lua_pushnumber(L, v); lua_setfield(L, -2, k); }

static int l_dt_available(lua_State* L) {
    g6_luau_host* h = host_of(L);
    bool ok = false;
    if (h->drivetrain) {
        g6_dt_status s{};
        s.size = sizeof s;
        ok = h->drivetrain->status(&s) == G6_OK && s.available != 0;
    }
    lua_pushboolean(L, ok);
    return 1;
}
// read(vehicle?) -> reading table or nil, status
static int l_dt_read(lua_State* L) {
    const int32_t vehicle = opt_vehicle(L, 1);
    g6_dt_reading r{};
    r.size = sizeof r;
    const g6_status st = drivetrain_of(L, "read")->read(vehicle, &r);
    if (st != G6_OK) {
        lua_pushnil(L);
        lua_pushstring(L, g6_status_name(st));
        return 2;
    }
    lua_createtable(L, 0, 32);
    lua_pushboolean(L, r.valid != 0); lua_setfield(L, -2, "valid");
    set_num(L, "uncertain", r.uncertain);
    set_num(L, "gear", r.gear);
    set_num(L, "targetGear", r.target_gear);
    set_num(L, "gearIndex", r.gear_index);
    set_num(L, "targetGearIndex", r.target_gear_index);
    set_num(L, "gearCount", r.gear_count);
    set_num(L, "reverseIndex", r.reverse_index);
    set_num(L, "firstForwardIndex", r.first_forward_index);
    set_num(L, "minGearIndex", r.min_gear_index);
    set_num(L, "maxGearIndex", r.max_gear_index);
    set_num(L, "forwardGears", r.forward_gears);
    const uint32_t n = r.ratio_count < G6_DT_MAX_RATIOS ? r.ratio_count : G6_DT_MAX_RATIOS;
    lua_createtable(L, static_cast<int>(n), 0);
    for (uint32_t i = 0; i < n; ++i) {
        lua_pushnumber(L, r.ratios[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    lua_setfield(L, -2, "ratios");
    set_num(L, "finalDrive", r.final_drive);
    set_num(L, "overallRatio", r.overall_ratio);
    set_num(L, "engineRadS", r.engine_rad_s);
    set_num(L, "engineRpm", r.engine_rpm);
    set_num(L, "redlineRadS", r.redline_rad_s);
    set_num(L, "idleRadS", r.idle_rad_s);
    set_num(L, "revLimitRadS", r.rev_limit_rad_s);
    set_num(L, "clutchMode", r.clutch_mode);
    set_num(L, "clutchEngagement", r.clutch_engagement);
    set_num(L, "clutchPosition", r.clutch_position);
    set_num(L, "clutchTarget", r.clutch_target);
    set_num(L, "throttle", r.throttle);
    set_num(L, "shiftTimerS", r.shift_timer_s);
    lua_pushboolean(L, r.continuous_ratio != 0); lua_setfield(L, -2, "continuousRatio");
    lua_pushboolean(L, r.shifting != 0); lua_setfield(L, -2, "shifting");
    set_num(L, "engineCount", r.engine_count);
    set_num(L, "liveTargets", r.live_targets);
    lua_pushstring(L, "ok");
    return 2;
}
static int l_dt_status(lua_State* L) {
    g6_dt_status s{};
    s.size = sizeof s;
    if (drivetrain_of(L, "status")->status(&s) != G6_OK) luaL_error(L, "drivetrain.status failed");
    lua_createtable(L, 0, 18);
    lua_pushboolean(L, s.available != 0); lua_setfield(L, -2, "available");
    lua_pushstring(L, hook_name(s.hooks)); lua_setfield(L, -2, "hooks");
    set_num(L, "liveVehicles", s.live_vehicles);
    set_num(L, "lostRestores", s.lost_restores);
    set_num(L, "faults", s.faults);
    set_num(L, "appliedGear", static_cast<double>(s.applied_gear));
    set_num(L, "appliedClutch", static_cast<double>(s.applied_clutch));
    set_num(L, "appliedThrottle", static_cast<double>(s.applied_throttle));
    set_num(L, "appliedEngine", static_cast<double>(s.applied_engine));
    set_num(L, "appliedShift", static_cast<double>(s.applied_shift));
    set_num(L, "upshiftBlocked", static_cast<double>(s.upshift_blocked));
    set_num(L, "unmatched", static_cast<double>(s.unmatched));
    set_num(L, "ownerMismatch", static_cast<double>(s.owner_mismatch));
    set_num(L, "prestepCalls", static_cast<double>(s.prestep_calls));
    set_num(L, "throttleCalls", static_cast<double>(s.throttle_calls));
    set_num(L, "clutchCalls", static_cast<double>(s.clutch_calls));
    set_num(L, "upshiftCalls", static_cast<double>(s.upshift_calls));
    s.reason[sizeof s.reason - 1] = 0;
    lua_pushstring(L, s.reason); lua_setfield(L, -2, "reason");
    return 1;
}
static float field_f(lua_State* L, int idx, const char* key, float dflt) {
    lua_getfield(L, idx, key);
    const float v = lua_isnil(L, -1) ? dflt : static_cast<float>(luaL_checknumber(L, -1));
    lua_pop(L, 1);
    return v;
}
static double field_d(lua_State* L, int idx, const char* key, double dflt) {
    lua_getfield(L, idx, key);
    const double v = lua_isnil(L, -1) ? dflt : luaL_checknumber(L, -1);
    lua_pop(L, 1);
    return v;
}
static uint32_t field_u(lua_State* L, int idx, const char* key) {
    const double v = field_d(L, idx, key, 0);
    if (!(v >= 0 && v <= 4294967295.0)) luaL_error(L, "drivetrain: '%s' must be 0..4294967295", key);
    return static_cast<uint32_t>(v);
}
static int32_t field_i(lua_State* L, int idx, const char* key) {
    const double v = field_d(L, idx, key, 0);
    if (!(v >= -2147483648.0 && v <= 2147483647.0)) luaL_error(L, "drivetrain: '%s' is out of range", key);
    return static_cast<int32_t>(v);
}
// send({ set, clear, lapseMs, gear, clutch, throttleMode, throttleValue, throttleMin, throttleMax, reverseClamp,
//        limiterRadS, limiterBandRadS, engineMode, engineRadS, engineMatchGear, engineOffsetRadS, shiftTimeS }, vehicle?)
static int l_dt_send(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    g6_dt_targets t = dt_defaults();
    t.set = field_u(L, 1, "set");
    t.clear = field_u(L, 1, "clear");
    t.lapse_ms = field_u(L, 1, "lapseMs");
    t.gear = field_i(L, 1, "gear");
    t.clutch = field_f(L, 1, "clutch", 1.f);
    t.throttle_mode = field_u(L, 1, "throttleMode");
    t.throttle_value = field_f(L, 1, "throttleValue", 0.f);
    t.throttle_min = field_f(L, 1, "throttleMin", -1.f);
    t.throttle_max = field_f(L, 1, "throttleMax", 1.f);
    t.reverse_clamp = field_u(L, 1, "reverseClamp");
    t.limiter_rad_s = field_f(L, 1, "limiterRadS", 0.f);
    t.limiter_band_rad_s = field_f(L, 1, "limiterBandRadS", 0.f);
    t.engine_mode = field_u(L, 1, "engineMode");
    t.engine_rad_s = field_f(L, 1, "engineRadS", 0.f);
    t.engine_match_gear = field_i(L, 1, "engineMatchGear");
    t.engine_offset_rad_s = field_f(L, 1, "engineOffsetRadS", 0.f);
    t.shift_time_s = field_f(L, 1, "shiftTimeS", 0.f);
    return dt_send(L, t, opt_vehicle(L, 2), "send");
}
static int l_dt_clear(lua_State* L) {
    return dt_push_result(L, drivetrain_of(L, "clear")->clear(opt_vehicle(L, 1)));
}
// setGear(gear, lapseMs?, vehicle?)
static int l_dt_set_gear(lua_State* L) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_GEAR;
    const double g = luaL_checknumber(L, 1);
    t.gear = g >= -16 && g <= 16 ? static_cast<int32_t>(g) : 0;
    t.lapse_ms = opt_lapse(L, 2);
    return dt_send(L, t, opt_vehicle(L, 3), "setGear");
}
static int l_dt_set_clutch(lua_State* L) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_CLUTCH;
    t.clutch = static_cast<float>(luaL_checknumber(L, 1));
    t.lapse_ms = opt_lapse(L, 2);
    return dt_send(L, t, opt_vehicle(L, 3), "setClutch");
}
static int l_dt_set_throttle(lua_State* L) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_THROTTLE;
    t.throttle_mode = G6_DT_THROTTLE_ABSOLUTE;
    t.throttle_value = static_cast<float>(luaL_checknumber(L, 1));
    t.lapse_ms = opt_lapse(L, 2);
    return dt_send(L, t, opt_vehicle(L, 3), "setThrottle");
}
// scaleThrottle(scale, lo?, hi?, lapseMs?, vehicle?)
static int l_dt_scale_throttle(lua_State* L) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_THROTTLE;
    t.throttle_mode = G6_DT_THROTTLE_SCALE;
    t.throttle_value = static_cast<float>(luaL_checknumber(L, 1));
    t.throttle_min = static_cast<float>(luaL_optnumber(L, 2, -1.0));
    t.throttle_max = static_cast<float>(luaL_optnumber(L, 3, 1.0));
    t.lapse_ms = opt_lapse(L, 4);
    return dt_send(L, t, opt_vehicle(L, 5), "scaleThrottle");
}
static int limiter(lua_State* L, double div, const char* fn) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_LIMITER;
    t.limiter_rad_s = static_cast<float>(luaL_checknumber(L, 1) / div);
    t.limiter_band_rad_s = static_cast<float>(luaL_optnumber(L, 2, 0.0) / div);
    t.lapse_ms = opt_lapse(L, 3);
    return dt_send(L, t, opt_vehicle(L, 4), fn);
}
static int l_dt_set_limiter(lua_State* L) { return limiter(L, 1.0, "setLimiter"); }
static int l_dt_set_limiter_rpm(lua_State* L) { return limiter(L, 9.549296, "setLimiterRpm"); }
// clampReverse(mode "forward" | "all" | "off", lapseMs?, vehicle?)
static int l_dt_clamp_reverse(lua_State* L) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_REVERSE_CLAMP;
    const char* m = luaL_optstring(L, 1, "forward");
    if (!std::strcmp(m, "forward")) t.reverse_clamp = G6_DT_REVCLAMP_FORWARD_GEARS;
    else if (!std::strcmp(m, "all")) t.reverse_clamp = G6_DT_REVCLAMP_ALL_GEARS;
    else if (!std::strcmp(m, "off")) t.reverse_clamp = G6_DT_REVCLAMP_OFF;
    else luaL_argerror(L, 1, "\"forward\", \"all\" or \"off\"");
    t.lapse_ms = opt_lapse(L, 2);
    return dt_send(L, t, opt_vehicle(L, 3), "clampReverse");
}
static int engine(lua_State* L, double div, const char* fn) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_ENGINE;
    t.engine_mode = G6_DT_ENGINE_ABSOLUTE;
    t.engine_rad_s = static_cast<float>(luaL_checknumber(L, 1) / div);
    t.lapse_ms = opt_lapse(L, 2);
    return dt_send(L, t, opt_vehicle(L, 3), fn);
}
static int l_dt_set_engine(lua_State* L) { return engine(L, 1.0, "setEngine"); }
static int l_dt_set_engine_rpm(lua_State* L) { return engine(L, 9.549296, "setEngineRpm"); }
// matchGear(gear, offsetRadS?, lapseMs?, vehicle?)
static int l_dt_match_gear(lua_State* L) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_ENGINE;
    t.engine_mode = G6_DT_ENGINE_MATCH_GEAR;
    const double g = luaL_checknumber(L, 1);
    t.engine_match_gear = g >= -16 && g <= 16 ? static_cast<int32_t>(g) : 0;
    t.engine_offset_rad_s = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    t.lapse_ms = opt_lapse(L, 3);
    return dt_send(L, t, opt_vehicle(L, 4), "matchGear");
}
static int l_dt_set_shift_time(lua_State* L) {
    g6_dt_targets t = dt_defaults();
    t.set = G6_DT_SHIFT_TIME;
    t.shift_time_s = static_cast<float>(luaL_checknumber(L, 1));
    t.lapse_ms = opt_lapse(L, 2);
    return dt_send(L, t, opt_vehicle(L, 3), "setShiftTime");
}
static uint32_t kind_bit(lua_State* L, const char* k) {
    static const struct { const char* name; uint32_t bit; } kinds[] = {
        { "gear", G6_DT_GEAR }, { "clutch", G6_DT_CLUTCH }, { "throttle", G6_DT_THROTTLE }, { "limiter", G6_DT_LIMITER },
        { "reverseClamp", G6_DT_REVERSE_CLAMP }, { "engine", G6_DT_ENGINE }, { "shiftTime", G6_DT_SHIFT_TIME },
    };
    for (const auto& x : kinds)
        if (!std::strcmp(x.name, k)) return x.bit;
    luaL_error(L, "drivetrain: unknown target '%s' (gear, clutch, throttle, limiter, reverseClamp, engine, shiftTime)", k);
    return 0;
}
// release({ "gear", "clutch" }?, vehicle?): drop those targets now; nil = every target
static int l_dt_release(lua_State* L) {
    const int32_t vehicle = opt_vehicle(L, 2);
    if (lua_isnoneornil(L, 1)) return dt_push_result(L, drivetrain_of(L, "release")->clear(vehicle));
    luaL_checktype(L, 1, LUA_TTABLE);
    g6_dt_targets t = dt_defaults();
    for (int i = 1;; ++i) {
        lua_rawgeti(L, 1, i);
        if (lua_isnil(L, -1)) { lua_pop(L, 1); break; }
        t.clear |= kind_bit(L, luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }
    return dt_send(L, t, vehicle, "release");
}
static int l_dt_bit(lua_State* L) {
    lua_pushnumber(L, kind_bit(L, luaL_checkstring(L, 1)));
    return 1;
}

static const luaL_Reg kDrivetrainLib[] = {
    {"available", l_dt_available}, {"read", l_dt_read}, {"status", l_dt_status}, {"send", l_dt_send},
    {"clear", l_dt_clear}, {"release", l_dt_release}, {"bit", l_dt_bit},
    {"setGear", l_dt_set_gear}, {"setClutch", l_dt_set_clutch}, {"setThrottle", l_dt_set_throttle},
    {"scaleThrottle", l_dt_scale_throttle}, {"setLimiter", l_dt_set_limiter}, {"setLimiterRpm", l_dt_set_limiter_rpm},
    {"clampReverse", l_dt_clamp_reverse}, {"setEngine", l_dt_set_engine}, {"setEngineRpm", l_dt_set_engine_rpm},
    {"matchGear", l_dt_match_gear}, {"setShiftTime", l_dt_set_shift_time},
    {nullptr, nullptr},
};
static void push_drivetrain_lib(lua_State* L) {
    lua_newtable(L);
    for (const luaL_Reg* f = kDrivetrainLib; f->name; ++f) {
        lua_pushcfunction(L, f->func, f->name);
        lua_setfield(L, -2, f->name);
    }
    set_num(L, "REVERSE", -1);
    set_num(L, "RAD_TO_RPM", 9.549296);
    lua_setreadonly(L, -1, true);
}

// ------------------------------------------------------------------ draw lib (@gta6/draw)
// The g6_draw_api C ABI (gta6mod.h "Draw layer", API 0.7; docs: sdk/docs/draw_python_luau.md; types:
// sdk/luau/types/draw.luau). Boxes, text and images drawn by the game on a 1920 x 1080 canvas, (0,0) top-left; what
// a script draws lasts one frame. Colours are numbers 0xRRGGBBAA (draw.rgba / draw.hex build them). Drawing calls
// return true when the game will draw it; draw.status() says why not. No draw layer (runtime older than API 0.7):
// every call returns false and does nothing, as the C++ helper (gta6mod/draw.hpp). The menu (@gta6/menu) sits on it.
static int draw_ok(lua_State* L, g6_luau_host* h, g6_status st) {
    h->draw_last = st;
    lua_pushboolean(L, st == G6_OK);
    return 1;
}
// The table, or nullptr with the status set: no draw layer, or a ui frame callback (drawing is for scripts).
static const g6_draw_api* draw_of(g6_luau_host* h) {
    if (!h->gdraw) { h->draw_last = G6_E_NOT_IMPLEMENTED; return nullptr; }
    if (h->ui_in_frame) { h->draw_last = G6_E_NOT_ON_SCRIPT_THREAD; return nullptr; }
    return h->gdraw;
}
static float check_float(lua_State* L, int idx) { return static_cast<float>(luaL_checknumber(L, idx)); }
static uint32_t check_color(lua_State* L, int idx) {
    const double v = luaL_checknumber(L, idx);
    if (!(v >= 0 && v <= 4294967295.0) || v != std::floor(v)) luaL_argerror(L, idx, "a colour 0xRRGGBBAA (draw.rgba builds one)");
    return static_cast<uint32_t>(v);
}
static uint32_t opt_color(lua_State* L, int idx, uint32_t def) { return lua_isnoneornil(L, idx) ? def : check_color(L, idx); }

// style table { size = 32, font = "Segoe UI", bold, italic, shadow, align = "left" | "center" | "right", weight } -> C
static g6_draw_text_style check_style(lua_State* L, int idx) {
    g6_draw_text_style s{};
    s.size = sizeof s;
    s.height = 32.0f;
    if (lua_isnoneornil(L, idx)) { s.weight = 400; return s; }
    luaL_checktype(L, idx, LUA_TTABLE);
    bool bold = false;
    lua_getfield(L, idx, "size");
    if (!lua_isnil(L, -1)) s.height = static_cast<float>(luaL_checknumber(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, idx, "font");
    if (!lua_isnil(L, -1)) {
        // A real string only: the table keeps it alive after the pop (a number would be converted on the stack only).
        if (lua_type(L, -1) != LUA_TSTRING) luaL_error(L, "draw: style.font is a font family name (a string)");
        s.font = lua_tostring(L, -1);
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "bold"); bold = lua_toboolean(L, -1) != 0; lua_pop(L, 1);
    lua_getfield(L, idx, "italic"); if (lua_toboolean(L, -1)) s.flags |= G6_DRAW_TEXT_ITALIC; lua_pop(L, 1);
    lua_getfield(L, idx, "shadow"); if (lua_toboolean(L, -1)) s.flags |= G6_DRAW_TEXT_SHADOW; lua_pop(L, 1);
    lua_getfield(L, idx, "align");
    if (!lua_isnil(L, -1)) {
        const char* a = luaL_checkstring(L, -1);
        if (!std::strcmp(a, "center")) s.flags |= G6_DRAW_TEXT_CENTER;
        else if (!std::strcmp(a, "right")) s.flags |= G6_DRAW_TEXT_RIGHT;
        else if (std::strcmp(a, "left") != 0) luaL_error(L, "draw: style.align is \"left\", \"center\" or \"right\", not \"%s\"", a);
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "weight");
    const double weight = lua_isnil(L, -1) ? 0.0 : luaL_checknumber(L, -1);
    lua_pop(L, 1);
    s.weight = weight > 0 ? static_cast<uint32_t>(weight) : (bold ? 700u : 400u);
    return s;
}

static int l_gdraw_available(lua_State* L) {
    const g6_draw_api* d = host_of(L)->gdraw;
    lua_pushboolean(L, d && d->caps() != 0);
    return 1;
}
static int l_gdraw_status(lua_State* L) {
    const g6_status st = host_of(L)->draw_last;
    switch (st) {
    case G6_OK: lua_pushstring(L, "ok"); break;
    case G6_E_INVALID_ARG: lua_pushstring(L, "invalid argument"); break;
    case G6_E_NOT_ON_SCRIPT_THREAD: lua_pushstring(L, "not on the script thread"); break;
    case G6_E_ONLINE_SESSION: lua_pushstring(L, "online session (refused)"); break;
    case G6_E_NOT_IMPLEMENTED: lua_pushstring(L, "not available on this host"); break;
    default: lua_pushstring(L, "internal error (the frame's draw budget is used up, or the game refused)"); break;
    }
    return 1;
}
static int l_gdraw_rect(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const float x = check_float(L, 1), y = check_float(L, 2), w = check_float(L, 3), hh = check_float(L, 4);
    const uint32_t c = check_color(L, 5);
    const g6_draw_api* d = draw_of(h);
    if (!d) return draw_ok(L, h, h->draw_last);
    return draw_ok(L, h, d->rect(x, y, w, hh, c));
}
// outline(x, y, w, h, thickness, color): four rects, as Draw::outline
static int l_gdraw_outline(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const float x = check_float(L, 1), y = check_float(L, 2), w = check_float(L, 3), hh = check_float(L, 4);
    const float t = check_float(L, 5);
    const uint32_t c = check_color(L, 6);
    const g6_draw_api* d = draw_of(h);
    if (!d) return draw_ok(L, h, h->draw_last);
    if (!(w > 0.0f) || !(hh > 0.0f) || !(t > 0.0f)) return draw_ok(L, h, G6_E_INVALID_ARG);
    if (t * 2.0f >= w || t * 2.0f >= hh) return draw_ok(L, h, d->rect(x, y, w, hh, c));   // half the box or more: filled
    const g6_status s1 = d->rect(x, y, w, t, c), s2 = d->rect(x, y + hh - t, w, t, c);
    const g6_status s3 = d->rect(x, y + t, t, hh - 2 * t, c), s4 = d->rect(x + w - t, y + t, t, hh - 2 * t, c);
    return draw_ok(L, h, s1 != G6_OK ? s1 : s2 != G6_OK ? s2 : s3 != G6_OK ? s3 : s4);
}
// text(text, x, y, color = white, style?)
static int l_gdraw_text(lua_State* L) {
    g6_luau_host* h = host_of(L);
    size_t n = 0;
    const char* s = luaL_checklstring(L, 1, &n);
    const float x = check_float(L, 2), y = check_float(L, 3);
    const uint32_t c = opt_color(L, 4, 0xFFFFFFFFu);
    const g6_draw_text_style st = check_style(L, 5);
    const g6_draw_api* d = draw_of(h);
    if (!d) return draw_ok(L, h, h->draw_last);
    if (std::strlen(s) != n) return draw_ok(L, h, G6_E_INVALID_ARG);   // an embedded NUL
    return draw_ok(L, h, d->text(s, x, y, c, &st));
}
// textSize(text, style?) -> (w, h); (0, 0) when it cannot be measured
static int l_gdraw_text_size(lua_State* L) {
    g6_luau_host* h = host_of(L);
    size_t n = 0;
    const char* s = luaL_checklstring(L, 1, &n);
    const g6_draw_text_style st = check_style(L, 2);
    float w = 0.f, hh = 0.f;
    if (!h->gdraw) h->draw_last = G6_E_NOT_IMPLEMENTED;
    else if (std::strlen(s) != n) h->draw_last = G6_E_INVALID_ARG;
    else h->draw_last = h->gdraw->text_size(s, &st, &w, &hh);
    lua_pushnumber(L, h->draw_last == G6_OK ? w : 0.0);
    lua_pushnumber(L, h->draw_last == G6_OK ? hh : 0.0);
    return 2;
}
// createImage(w, h, pixels: string | buffer, stride = w * 4) -> id | nil   (R, G, B, A bytes, rows top to bottom)
static int l_gdraw_create_image(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const double wd = luaL_checknumber(L, 1), hd = luaL_checknumber(L, 2);
    const void* px = nullptr;
    size_t len = 0;
    if (lua_isbuffer(L, 3)) px = lua_tobuffer(L, 3, &len);
    else px = luaL_checklstring(L, 3, &len);
    const double sd = luaL_optnumber(L, 4, 0.0);
    const g6_draw_api* d = draw_of(h);
    if (!d) { lua_pushnil(L); return 1; }
    if (!(wd >= 1 && wd <= 4096 && hd >= 1 && hd <= 4096 && sd >= 0 && sd <= 4096.0 * 4)) {
        h->draw_last = G6_E_INVALID_ARG;
        lua_pushnil(L);
        return 1;
    }
    const uint32_t w = static_cast<uint32_t>(wd), hh = static_cast<uint32_t>(hd), stride = static_cast<uint32_t>(sd);
    const size_t row = stride ? stride : static_cast<size_t>(w) * 4;
    if ((stride && stride < w * 4) || len < row * (hh - 1) + static_cast<size_t>(w) * 4) {   // never read past the pixels
        h->draw_last = G6_E_INVALID_ARG;
        lua_pushnil(L);
        return 1;
    }
    g6_draw_image id = 0;
    h->draw_last = d->image_create(w, hh, px, stride, &id);
    if (h->draw_last == G6_OK) lua_pushnumber(L, id);
    else lua_pushnil(L);
    return 1;
}
static g6_draw_image check_image(lua_State* L, int idx) {
    const double v = luaL_checknumber(L, idx);
    if (!(v >= 1 && v <= 4294967295.0)) luaL_argerror(L, idx, "not an image id (draw.createImage returns one)");
    return static_cast<g6_draw_image>(v);
}
// image(id, x, y, w, h, tint = white)
static int l_gdraw_image(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const g6_draw_image id = check_image(L, 1);
    const float x = check_float(L, 2), y = check_float(L, 3), w = check_float(L, 4), hh = check_float(L, 5);
    const uint32_t tint = opt_color(L, 6, 0xFFFFFFFFu);
    const g6_draw_api* d = draw_of(h);
    if (!d) return draw_ok(L, h, h->draw_last);
    return draw_ok(L, h, d->image(id, x, y, w, hh, tint));
}
static float opt_float_field(lua_State* L, int idx, const char* key, float def) {
    if (lua_isnoneornil(L, idx)) return def;
    lua_getfield(L, idx, key);
    const float v = lua_isnil(L, -1) ? def : static_cast<float>(luaL_checknumber(L, -1));
    lua_pop(L, 1);
    return v;
}
// imageEx(id, x, y, w, h, { rotation = 0, tint = white, u0 = 0, v0 = 0, u1 = 1, v1 = 1 }?)
static int l_gdraw_image_ex(lua_State* L) {
    g6_luau_host* h = host_of(L);
    g6_draw_sprite s{};
    s.size = sizeof s;
    const g6_draw_image id = check_image(L, 1);
    s.x = check_float(L, 2); s.y = check_float(L, 3); s.w = check_float(L, 4); s.h = check_float(L, 5);
    if (!lua_isnoneornil(L, 6)) luaL_checktype(L, 6, LUA_TTABLE);
    s.rotation_deg = opt_float_field(L, 6, "rotation", 0.f);
    s.u0 = opt_float_field(L, 6, "u0", 0.f); s.v0 = opt_float_field(L, 6, "v0", 0.f);
    s.u1 = opt_float_field(L, 6, "u1", 1.f); s.v1 = opt_float_field(L, 6, "v1", 1.f);
    s.tint = 0xFFFFFFFFu;
    if (!lua_isnoneornil(L, 6)) {
        lua_getfield(L, 6, "tint");
        if (!lua_isnil(L, -1)) s.tint = check_color(L, -1);
        lua_pop(L, 1);
    }
    const g6_draw_api* d = draw_of(h);
    if (!d) return draw_ok(L, h, h->draw_last);
    return draw_ok(L, h, d->image_ex(id, &s));
}
static int l_gdraw_destroy_image(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const g6_draw_image id = check_image(L, 1);
    if (!h->gdraw) return draw_ok(L, h, G6_E_NOT_IMPLEMENTED);
    return draw_ok(L, h, h->gdraw->image_destroy(id));
}
// layer(n): 0..11 (SET_SCRIPT_GFX_DRAW_ORDER values), -1 = the game's order
static int l_gdraw_layer(lua_State* L) {
    g6_luau_host* h = host_of(L);
    const int n = luaL_checkinteger(L, 1);
    const g6_draw_api* d = draw_of(h);
    if (!d) return draw_ok(L, h, h->draw_last);
    return draw_ok(L, h, d->set_layer(n));
}
// screen() -> { width, height, pixelWidth, pixelHeight, itemsLeft, frame }
static int l_gdraw_screen(lua_State* L) {
    g6_luau_host* h = host_of(L);
    g6_draw_screen s{};
    s.size = sizeof s;
    s.canvas_w = G6_DRAW_CANVAS_W;
    s.canvas_h = G6_DRAW_CANVAS_H;
    s.pixel_w = 1920;
    s.pixel_h = 1080;
    if (h->gdraw && h->gdraw->screen(&s) != G6_OK) { s.canvas_w = G6_DRAW_CANVAS_W; s.canvas_h = G6_DRAW_CANVAS_H; }
    lua_createtable(L, 0, 6);
    lua_pushnumber(L, s.canvas_w); lua_setfield(L, -2, "width");
    lua_pushnumber(L, s.canvas_h); lua_setfield(L, -2, "height");
    lua_pushnumber(L, s.pixel_w); lua_setfield(L, -2, "pixelWidth");
    lua_pushnumber(L, s.pixel_h); lua_setfield(L, -2, "pixelHeight");
    lua_pushnumber(L, s.items_left); lua_setfield(L, -2, "itemsLeft");
    lua_pushnumber(L, static_cast<double>(s.frame)); lua_setfield(L, -2, "frame");
    return 1;
}
static uint32_t check_channel(lua_State* L, int idx) {
    const double v = luaL_checknumber(L, idx);
    if (!(v >= 0 && v <= 255) || v != std::floor(v)) luaL_argerror(L, idx, "a channel 0..255");
    return static_cast<uint32_t>(v);
}
// rgba(r, g, b, a = 255) -> 0xRRGGBBAA
static int l_gdraw_rgba(lua_State* L) {
    const uint32_t a = lua_isnoneornil(L, 4) ? 255u : check_channel(L, 4);
    lua_pushnumber(L, G6_RGBA(check_channel(L, 1), check_channel(L, 2), check_channel(L, 3), a));
    return 1;
}
// hex(0xRRGGBB, alpha = 255) -> 0xRRGGBBAA
static int l_gdraw_hex(lua_State* L) {
    const double v = luaL_checknumber(L, 1);
    if (!(v >= 0 && v <= 16777215.0) || v != std::floor(v)) luaL_argerror(L, 1, "0xRRGGBB");
    const uint32_t a = lua_isnoneornil(L, 2) ? 255u : check_channel(L, 2);
    lua_pushnumber(L, (static_cast<uint32_t>(v) << 8) | a);
    return 1;
}
// withAlpha(color, alpha) -> the colour with that opacity
static int l_gdraw_with_alpha(lua_State* L) {
    const uint32_t c = check_color(L, 1);
    lua_pushnumber(L, (c & 0xFFFFFF00u) | check_channel(L, 2));
    return 1;
}

static const luaL_Reg kDrawLib[] = {
    {"available", l_gdraw_available}, {"status", l_gdraw_status}, {"rect", l_gdraw_rect}, {"outline", l_gdraw_outline},
    {"text", l_gdraw_text}, {"textSize", l_gdraw_text_size}, {"createImage", l_gdraw_create_image},
    {"image", l_gdraw_image}, {"imageEx", l_gdraw_image_ex}, {"destroyImage", l_gdraw_destroy_image},
    {"layer", l_gdraw_layer}, {"screen", l_gdraw_screen}, {"rgba", l_gdraw_rgba}, {"hex", l_gdraw_hex},
    {"withAlpha", l_gdraw_with_alpha},
    {nullptr, nullptr},
};
// Named colours, as gta6mod/draw.hpp.
static const struct { const char* name; uint32_t rgba; } kDrawColors[] = {
    {"white", G6_RGBA(255, 255, 255, 255)}, {"black", G6_RGBA(0, 0, 0, 255)}, {"red", G6_RGBA(224, 50, 50, 255)},
    {"green", G6_RGBA(80, 200, 90, 255)}, {"blue", G6_RGBA(70, 130, 230, 255)}, {"yellow", G6_RGBA(240, 200, 80, 255)},
    {"grey", G6_RGBA(150, 150, 150, 255)}, {"transparent", G6_RGBA(0, 0, 0, 0)},
};

// ------------------------------------------------------------------ require
static void push_lib(lua_State* L, const luaL_Reg* fns) {
    lua_newtable(L);
    for (; fns->name; ++fns) {
        lua_pushcfunction(L, fns->func, fns->name);
        lua_setfield(L, -2, fns->name);
    }
    lua_setreadonly(L, -1, true);
}

// "@gta6/<name>" with name in [a-z_]+ is a library module: <lib_dir>/<name>.luau (e.g. names, game).
static bool is_lib_module(const std::string& name) {
    if (name.rfind("@gta6/", 0) != 0 || name.size() == 6) return false;
    for (size_t i = 6; i < name.size(); ++i)
        if (!((name[i] >= 'a' && name[i] <= 'z') || name[i] == '_')) return false;
    return true;
}

static int l_require(lua_State* L) {
    g6_luau_host* h = host_of(L);
    std::string name = luaL_checkstring(L, 1);

    auto cached = h->module_cache.find(name);
    if (cached != h->module_cache.end()) { lua_getref(L, cached->second); return 1; }

    if (name == "@gta6/native") {
        static const luaL_Reg fns[] = {{"resolve", l_native_resolve}, {"call", l_native_call}, {"joaat", l_native_joaat},
                                       {"modelKey", l_native_model_key}, {"allowObserved", l_native_allow_observed},
                                       {"revokeObserved", l_native_revoke_observed}, {nullptr, nullptr}};
        push_lib(L, fns);
    } else if (name == "@gta6/ui") {
        push_lib(L, kUiLib);
        lua_setreadonly(L, -1, false);
        push_lib(L, kUiDrawLib);                 // ui.draw
        lua_setreadonly(L, -1, false);
        lua_pushnumber(L, static_cast<double>(G6_UI_RGBA(255, 255, 255, 255)));
        lua_setfield(L, -2, "WHITE");
        lua_pushnumber(L, static_cast<double>(G6_UI_RGBA(0, 0, 0, 255)));
        lua_setfield(L, -2, "BLACK");
        lua_setreadonly(L, -1, true);
        lua_setfield(L, -2, "draw");
        lua_setreadonly(L, -1, true);
    } else if (name == "@gta6/input") {
        push_lib(L, kInputLib);
    } else if (name == "@gta6/vehicle") {
        push_lib(L, kVehicleLib);
    } else if (name == "@gta6/drivetrain") {
        push_drivetrain_lib(L);
    } else if (name == "@gta6/inventory") {
        push_lib(L, kInventoryLib);
        lua_setreadonly(L, -1, false);
        push_lib(L, kMoneyLib);
        lua_setfield(L, -2, "money");
        push_lib(L, kGarageLib);
        lua_setfield(L, -2, "garage");
        static const struct { const char* name; double value; } kConsts[] = {
            {"LOCAL_PLAYER", G6_INV_LOCAL_PLAYER}, {"ITEM_CURRENCY_CASH", G6_ITEM_CURRENCY_CASH},
            {"SLOT_CASH", G6_SLOT_CASH}, {"SLOT_STASH", G6_SLOT_STASH},
            {"SLOT_UNNAMED_545AA73A", G6_SLOT_UNNAMED_545AA73A}, {"SLOT_UNNAMED_060676CB", G6_SLOT_UNNAMED_060676CB},
            {"SLOT_UNNAMED_3CC9BCDC", G6_SLOT_UNNAMED_3CC9BCDC}, {"SLOT_UNNAMED_54A4FBDB", G6_SLOT_UNNAMED_54A4FBDB},
            {"SLOT_CURRENCY", G6_SLOT_CURRENCY}, {"OWNED_ITEM_ID", G6_OWNED_ITEM_ID}, {"OWNED_COMPONENT", G6_OWNED_COMPONENT},
        };
        for (const auto& c : kConsts) {
            lua_pushnumber(L, c.value);
            lua_setfield(L, -2, c.name);
        }
        lua_setreadonly(L, -1, true);
    } else if (name == "@gta6/draw") {
        push_lib(L, kDrawLib);
        lua_setreadonly(L, -1, false);
        for (const auto& c : kDrawColors) {
            lua_pushnumber(L, c.rgba);
            lua_setfield(L, -2, c.name);
        }
        lua_setreadonly(L, -1, true);
    } else if (name == "@gta6/script") {
        static const luaL_Reg fns[] = {{"register", l_script_register}, {"wait", l_script_wait}, {"now", l_script_now}, {"log", l_script_log}, {"cancel", l_script_cancel}, {"onStop", l_script_on_stop}, {nullptr, nullptr}};
        push_lib(L, fns);
    } else {
        std::string path;
        if (name == "@gta6/natives") path = (fs::path(h->lib_dir) / "natives.luau").string();
        else if (is_lib_module(name)) path = (fs::path(h->lib_dir) / (name.substr(6) + ".luau")).string();
        else if (name.rfind("./", 0) == 0) path = (fs::path(h->current_mod_dir) / (name.substr(2) + ".luau")).string();
        else luaL_error(L, "require: unknown module '%s'", name.c_str());

        std::string src;
        if (!read_file(path, src)) luaL_error(L, "require: cannot read %s", path.c_str());
        if (load_chunk(L, src, name) != 0) lua_error(L);
        lua_call(L, 0, 1);
    }
    lua_pushvalue(L, -1);
    h->module_cache[name] = lua_ref(L, -1);
    lua_pop(L, 1);
    return 1;
}

// ------------------------------------------------------------------ public API
extern "C" g6_luau_host* g6_luau_create(const g6_host_api* api, const g6_luau_config* cfg) {
    if (!api || !cfg || cfg->size < sizeof(g6_luau_config)) return nullptr;
    auto* h = new g6_luau_host();
    h->api = api;
    h->lib_dir = cfg->lib_dir ? cfg->lib_dir : ".";
    h->mods_dir = cfg->mods_dir ? cfg->mods_dir : "mods";
    h->allow_unverified = cfg->allow_unverified != 0;
    h->ui = g6_ui_get(api);
    h->draw = g6_ui_draw_get(h->ui);
    h->input = g6_input_get(api);
    h->vehicle = g6_vehicle_state_get(api);
    h->drivetrain = g6_drivetrain_get(api);
    h->apps = g6_ui_apps_get(api);
    h->gdraw = g6_draw_get(api);
    h->inventory = g6_inventory_get(api);

    h->L = luaL_newstate();
    luaL_openlibs(h->L);
    lua_pushlightuserdata(h->L, h);
    lua_setfield(h->L, LUA_REGISTRYINDEX, kHostKey);
    lua_pushcfunction(h->L, l_require, "require");
    lua_setglobal(h->L, "require");
    luaL_sandbox(h->L);  // freeze globals/builtins; each script thread gets its own sandbox env
    return h;
}

extern "C" int g6_luau_stop(g6_luau_host* h) {
    if (!h || !h->L || h->stopped) return 0;
    std::lock_guard<std::recursive_timed_mutex> lk(h->vm);
    h->stopped = true;
    int failed = 0;
    for (int ref : h->stop_refs) {
        lua_State* T = lua_newthread(h->L);
        luaL_sandboxthread(T);
        lua_getref(h->L, ref);
        lua_xmove(h->L, T, 1);
        h->current_script = "stop";
        const int st = lua_resume(T, nullptr, 0);
        h->current_script.clear();
        if (st == LUA_YIELD) {
            ++failed;
            host_log(h, G6_LOG_ERROR, "stop", "stop handler waited; it is not resumed (stop handlers must not wait)");
        } else if (st != LUA_OK) {
            ++failed;
            host_log(h, G6_LOG_ERROR, "stop", std::string("stop handler failed: ") + (lua_tostring(T, -1) ? lua_tostring(T, -1) : "error"));
        }
        lua_pop(h->L, 1);  // the thread
        lua_unref(h->L, ref);
    }
    h->stop_refs.clear();
    for (auto& s : h->scripts) {  // whatever the handlers left running is cancelled
        if (s.done) continue;
        s.done = true;
        lua_unref(h->L, s.thread_ref);
        s.thread = nullptr;
    }
    return failed;
}

extern "C" void g6_luau_destroy(g6_luau_host* h) {
    if (!h) return;
    // Unregister the UI frames without holding the VM lock: frame_unregister waits for a frame in progress,
    // which may itself be waiting (briefly) for the lock.
    for (auto& f : h->ui_frames)
        if (f->id && h->ui) { h->ui->frame_unregister(f->id); f->id = 0; }
    {
        std::lock_guard<std::recursive_timed_mutex> lk(h->vm);
        for (auto& f : h->ui_frames) ui_release(h, *f, false);
        h->ui_frames.clear();
        g6_luau_stop(h);
        if (h->L) lua_close(h->L);
        h->L = nullptr;
    }
    delete h;
}

extern "C" int g6_luau_run_file(g6_luau_host* h, const char* path) {
    std::lock_guard<std::recursive_timed_mutex> lk(h->vm);
    std::string src;
    if (!read_file(path, src)) { host_log(h, G6_LOG_ERROR, "luau", std::string("cannot read ") + path); return 1; }
    h->current_mod_dir = fs::path(path).parent_path().string();
    lua_State* T = lua_newthread(h->L);
    luaL_sandboxthread(T);
    int rc = load_chunk(T, src, fs::path(path).filename().string());
    if (rc == 0) rc = lua_pcall(T, 0, 0, 0);
    if (rc != 0) host_log(h, G6_LOG_ERROR, path, lua_tostring(T, -1) ? lua_tostring(T, -1) : "error");
    lua_pop(h->L, 1);  // the thread
    return rc;
}

extern "C" int g6_luau_load_mods(g6_luau_host* h) {
    int loaded = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(h->mods_dir, ec)) {
        fs::path init = entry.path() / "init.luau";
        if (entry.is_directory() && fs::exists(init) && g6_luau_run_file(h, init.string().c_str()) == 0) ++loaded;
    }
    return loaded;
}

extern "C" void g6_luau_tick(g6_luau_host* h) {
    std::lock_guard<std::recursive_timed_mutex> lk(h->vm);
    ui_sweep(h);
    const uint64_t now = h->api->game_time_ms();
    if (h->objective_clear_at && now >= h->objective_clear_at && !h->stopped) {  // ui.objective's timed clear
        h->objective_clear_at = 0;
        lua_State* T = lua_newthread(h->L);
        luaL_sandboxthread(T);
        lua_pushcfunction(T, l_ui_clear_objective, "ui.clearObjective");
        if (lua_pcall(T, 0, 0, 0) != LUA_OK)
            host_log(h, G6_LOG_ERROR, "ui.objective", lua_tostring(T, -1) ? lua_tostring(T, -1) : "clear failed");
        lua_pop(h->L, 1);
    }
    for (size_t i = 0; i < h->scripts.size(); ++i) {  // index loop: scripts may register scripts
        if (h->scripts[i].done || now < h->scripts[i].wake_at) continue;
        lua_State* T = h->scripts[i].thread;
        h->current_script = h->scripts[i].name;
        int st = lua_resume(T, nullptr, 0);
        h->current_script.clear();
        Script& cur = h->scripts[i];  // re-fetch: a resumed script may register scripts (vector growth)
        cur.started = true;
        if (st == LUA_YIELD && !cur.cancelled) {
            double ms = lua_gettop(T) > 0 ? lua_tonumber(T, -1) : 0.0;
            lua_settop(T, 0);
            cur.wake_at = now + (uint64_t)ms;
        } else {
            if (st != LUA_OK && st != LUA_YIELD) {  // a yield here means it was cancelled while running
                std::string err = lua_tostring(T, -1) ? lua_tostring(T, -1) : "error";
                host_log(h, G6_LOG_ERROR, cur.name, err + "\n" + lua_debugtrace(T));
            }
            cur.done = true;
            lua_unref(h->L, cur.thread_ref);
            cur.thread = nullptr;
        }
    }
}

extern "C" int g6_luau_script_count(const g6_luau_host* h) {
    int n = 0;
    for (const auto& s : h->scripts) n += s.done ? 0 : 1;
    return n;
}
