/*
 * gta6mod/datastore.h — mod values under the game's ScriptDatastoreRoot for UI rows to bind (G-121). Header-only C
 * (C11 / C++17) over the DATABINDING natives; the C twin of gta6mod.datastore (Python) and @gta6/datastore (Luau).
 *
 * Evidence (build 1.0.2.1, static): findings/phase5/37_script_strings.md §G-121, 43_ui_feedback_and_providers.md §3.
 *   - Keys are the case-sensitive joaat of one path segment: g6_ds_key("wantedInfo") == 0xF790A7D4. g6_joaat()
 *     lower-cases and is the wrong hash here.
 *   - A top-level container is _DATABINDING_ADD_DATA_CONTAINER_FROM_PATH_BY_HASH(path 0, key): path 0 is the store's
 *     default parent, as the game's scriptbase adds "wantedInfo". Nested: _DATABINDING_ADD_DATA_CONTAINER_BY_HASH.
 *   - Values: int, float, bool only (no text, list or string adder in this family).
 *   - Every add returns entry id 0 while the game's script datastore is not open ([0x149e24980] null; who opens it is
 *     not established): the functions below return G6_E_NOT_FOUND then.
 *   - A UI row binds PATH_ABSOLUTE "ScriptDatastoreRoot.<container>.<field>".
 * Not established (live checks in gap.md G-121): what a second add of an existing (parent, key) does (do not make
 * one: keep the id), whether removing a container removes its children, whether the UI sees a container added after
 * the screen bound its path. The natives are `observed`: the runtime refuses them without allow_unverified.
 * Call from a script tick (natives).
 *
 *   uint32_t hud, speed;
 *   if (g6_ds_container(api, 0, g6_ds_key("myModHud"), &hud) == G6_OK &&
 *       g6_ds_add_float(api, hud, g6_ds_key("speed"), 0.f, &speed) == G6_OK)
 *       g6_ds_write_float(api, speed, 42.5f);
 *   ...
 *   g6_ds_remove(api, hud);
 */
#ifndef GTA6MOD_DATASTORE_H
#define GTA6MOD_DATASTORE_H

#include "gta6mod/gta6mod.h"

#ifdef __cplusplus
extern "C" {
#endif

#define G6_DS_ROOT_KEY 0x89143C81u /* case-sensitive joaat("ScriptDatastoreRoot"), the immediate in 0x145bd0230 */

/* Native hashes (the DATABINDING family; handlers in natives.index.json). */
#define G6_DS_N_ADD_CONTAINER_FROM_PATH 0xD7DB94AB78E8EBE4ull /* 'su>i' */
#define G6_DS_N_ADD_CONTAINER           0x98BB14345BB68257ull /* 'iu>i' */
#define G6_DS_N_ADD_INT                 0x267F9527F4350ADEull /* 'iui>i' */
#define G6_DS_N_ADD_FLOAT               0xEEE019373C7A9589ull /* 'iuf>i' */
#define G6_DS_N_ADD_BOOL                0xBC95D3AE2ECA70D6ull /* 'iub>i' */
#define G6_DS_N_WRITE_INT               0x335C3F6B3766B8D9ull /* 'ii>n' */
#define G6_DS_N_WRITE_FLOAT             0xDF504BECEB15DA93ull /* 'if>n' */
#define G6_DS_N_WRITE_BOOL              0xAB888B4B91046770ull /* 'ib>n' */
#define G6_DS_N_REMOVE                  0x0AE9938D0541F2DAull /* 'u>n' */

/* Case-sensitive joaat of one path segment (UTF-8 bytes as given). */
static inline uint32_t g6_ds_key(const char* segment) {
    uint32_t h = 0;
    if (!segment) return 0;
    for (; *segment; ++segment) {
        h += (unsigned char)*segment; h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

static inline g6_status g6_ds_impl_call(const g6_host_api* api, uint64_t hash, g6_native_call* c) {
    if (!api || !api->native_invoke_hash) return G6_E_INVALID_ARG;
    c->size = sizeof *c;
    return api->native_invoke_hash(hash, c);
}

static inline g6_status g6_ds_impl_add(const g6_host_api* api, uint64_t hash, g6_native_call* c, uint32_t* out_id) {
    g6_status st;
    if (out_id) *out_id = 0;
    st = g6_ds_impl_call(api, hash, c);
    if (st != G6_OK) return st;
    if ((uint32_t)c->ret[0] == 0) return G6_E_NOT_FOUND; /* the store is not open, or the add was refused */
    if (out_id) *out_id = (uint32_t)c->ret[0];
    return G6_OK;
}

/* A container: under ScriptDatastoreRoot when parent is 0 (path 0), else under the container `parent`. */
static inline g6_status g6_ds_container(const g6_host_api* api, uint32_t parent, uint32_t key, uint32_t* out_id) {
    g6_native_call c = {0, 0, {0}, {0}, 0, 0};
    if (parent == 0) {
        c.args[c.argc++] = 0; /* path object: null = the default parent */
        c.args[c.argc++] = g6_arg_u32(key);
        return g6_ds_impl_add(api, G6_DS_N_ADD_CONTAINER_FROM_PATH, &c, out_id);
    }
    c.args[c.argc++] = g6_arg_u32(parent);
    c.args[c.argc++] = g6_arg_u32(key);
    return g6_ds_impl_add(api, G6_DS_N_ADD_CONTAINER, &c, out_id);
}

static inline g6_status g6_ds_add_int(const g6_host_api* api, uint32_t parent, uint32_t key, int32_t value, uint32_t* out_id) {
    g6_native_call c = {0, 0, {0}, {0}, 0, 0};
    if (!parent) return G6_E_INVALID_ARG;
    c.args[c.argc++] = g6_arg_u32(parent);
    c.args[c.argc++] = g6_arg_u32(key);
    c.args[c.argc++] = g6_arg_int(value);
    return g6_ds_impl_add(api, G6_DS_N_ADD_INT, &c, out_id);
}

static inline g6_status g6_ds_add_float(const g6_host_api* api, uint32_t parent, uint32_t key, float value, uint32_t* out_id) {
    g6_native_call c = {0, 0, {0}, {0}, 0, 0};
    if (!parent) return G6_E_INVALID_ARG;
    c.args[c.argc++] = g6_arg_u32(parent);
    c.args[c.argc++] = g6_arg_u32(key);
    c.args[c.argc++] = g6_arg_float(value);
    return g6_ds_impl_add(api, G6_DS_N_ADD_FLOAT, &c, out_id);
}

static inline g6_status g6_ds_add_bool(const g6_host_api* api, uint32_t parent, uint32_t key, int value, uint32_t* out_id) {
    g6_native_call c = {0, 0, {0}, {0}, 0, 0};
    if (!parent) return G6_E_INVALID_ARG;
    c.args[c.argc++] = g6_arg_u32(parent);
    c.args[c.argc++] = g6_arg_u32(key);
    c.args[c.argc++] = g6_arg_bool(value != 0);
    return g6_ds_impl_add(api, G6_DS_N_ADD_BOOL, &c, out_id);
}

static inline g6_status g6_ds_write_int(const g6_host_api* api, uint32_t id, int32_t value) {
    g6_native_call c = {0, 0, {0}, {0}, 0, 0};
    if (!id) return G6_E_INVALID_ARG;
    c.args[c.argc++] = g6_arg_u32(id);
    c.args[c.argc++] = g6_arg_int(value);
    return g6_ds_impl_call(api, G6_DS_N_WRITE_INT, &c);
}

static inline g6_status g6_ds_write_float(const g6_host_api* api, uint32_t id, float value) {
    g6_native_call c = {0, 0, {0}, {0}, 0, 0};
    if (!id) return G6_E_INVALID_ARG;
    c.args[c.argc++] = g6_arg_u32(id);
    c.args[c.argc++] = g6_arg_float(value);
    return g6_ds_impl_call(api, G6_DS_N_WRITE_FLOAT, &c);
}

static inline g6_status g6_ds_write_bool(const g6_host_api* api, uint32_t id, int value) {
    g6_native_call c = {0, 0, {0}, {0}, 0, 0};
    if (!id) return G6_E_INVALID_ARG;
    c.args[c.argc++] = g6_arg_u32(id);
    c.args[c.argc++] = g6_arg_bool(value != 0);
    return g6_ds_impl_call(api, G6_DS_N_WRITE_BOOL, &c);
}

/* _DATABINDING_REMOVE_DATA_ENTRY(id). Remove what the mod added before it unloads. */
static inline g6_status g6_ds_remove(const g6_host_api* api, uint32_t id) {
    g6_native_call c = {0, 0, {0}, {0}, 0, 0};
    if (!id) return G6_E_INVALID_ARG;
    c.args[c.argc++] = g6_arg_u32(id);
    return g6_ds_impl_call(api, G6_DS_N_REMOVE, &c);
}

#ifdef __cplusplus
}
#endif

#endif /* GTA6MOD_DATASTORE_H */
