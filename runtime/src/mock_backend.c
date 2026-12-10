/*
 * gta6mod_mock — offline implementation of the gta6mod.h C ABI.
 *
 * Purpose: let the Python (ctypes) and Luau hosts, and C/C++ plugins, be built
 * and tested against the real ABI before any in-game runtime exists. Natives
 * are fake handlers registered through g6_mock_register_native(); the game
 * clock advances through g6_mock_step().
 *
 * The real runtime will replace exactly this file's responsibilities:
 *   native_resolve/invoke  -> game's own native resolver + script-thread call
 *   script_register/tick   -> hooked script-thread tick, fibers for wait()
 *   anchor_address         -> address manifest (exe SHA-256 -> RVAs) + pattern fallback
 *   vfs_add_overlay        -> fiDevice / file-layer hooks (mods/ overlay)
 *   ui                     -> g6ui.dll: Dear ImGui on the host's swap chain (here: a recorder, "Mock UI")
 *   input                  -> XInput, keys and LarpCity's shared page (here: scripted state and a page in memory)
 *   vehicle_state          -> guarded reads of the title's player/vehicle state (here: a scripted seat and pause)
 *   drivetrain             -> physics-substep hooks applying targets (here: the mock car, g6_vehicle_sim.h)
 *   inventory              -> the title's own balance and owned-car readers (here: a fake inventory, "mock inventory")
 *   ui_apps                -> guarded reads of the title's UI-app registry, its launch/close (here: a fake registry)
 */
#define G6_BUILDING_RUNTIME 1
#include "gta6mod/gta6mod.h"
#include "gta6mod/script_objects.h"

#include "g6_input_engine.h"
#include "g6_vehicle_sim.h"
#include "ui_draw_check.h"
#include "g6_text_raster.h"   /* the draw layer's engine (g6_draw_engine.h) and the GDI text rasteriser */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOCK_NATIVE_SLOTS 1024u   /* power of two */
#define MOCK_MAX_SCRIPTS  64u

typedef struct mock_native {
    uint64_t          hash;      /* 0 = empty slot */
    g6_mock_native_fn fn;
    void*             user;
} mock_native;

typedef struct mock_script {
    int               used;
    g6_script_desc    desc;
    char              name[64];
} mock_script;

static mock_native g_natives[MOCK_NATIVE_SLOTS];
static uint32_t    g_native_count;
static mock_script g_scripts[MOCK_MAX_SCRIPTS];
static uint32_t    g_clock_ms;
static int         g_in_tick;
static int         g_ui_in_frame;   /* inside g6_mock_ui_frame: natives are refused, as on the render thread */

static mock_native* find_slot(uint64_t hash, int for_insert) {
    uint32_t i = (uint32_t)(hash ^ (hash >> 32)) & (MOCK_NATIVE_SLOTS - 1u);
    for (uint32_t n = 0; n < MOCK_NATIVE_SLOTS; ++n, i = (i + 1u) & (MOCK_NATIVE_SLOTS - 1u)) {
        if (g_natives[i].hash == hash) return &g_natives[i];
        if (g_natives[i].hash == 0) return for_insert ? &g_natives[i] : NULL;
    }
    return NULL;
}

/* --------------------------------------------------------------- host API */
static g6_status G6_CALL host_get_build_info(g6_build_info* out) {
    if (!out || out->size < sizeof(g6_build_info)) return G6_E_INVALID_ARG;
    memset(out->exe_sha256, 0, sizeof out->exe_sha256);
    out->game_version     = "1.0.2.1";
    out->platform         = "mock";
    out->natives_known    = g_native_count;
    out->natives_verified = 0;
    return G6_OK;
}

static void G6_CALL host_log(g6_log_level level, const char* plugin, const char* message) {
    static const char* names[] = { "DEBUG", "INFO", "WARN", "ERROR" };
    fprintf(stderr, "[%s] %s: %s\n", (unsigned)level < 4u ? names[level] : "?", plugin ? plugin : "?", message ? message : "");
}

static g6_status G6_CALL host_native_resolve(uint64_t hash, g6_native_handle* out) {
    if (!out) return G6_E_INVALID_ARG;
    mock_native* n = find_slot(hash, 0);
    if (!n) { *out = NULL; return G6_E_UNKNOWN_NATIVE; }
    *out = (g6_native_handle)n;
    return G6_OK;
}

/* Script objects (g6_native_call.string_slots / text_slots, G-120): the same layouts as the runtime builds
   (gta6mod/script_objects.h) over two mock records, so a mock handler reads them as the game's handlers do.
   Each object lives until the call returns (the runtime keeps one per distinct text; the mock has no natives
   that keep the pointer). The two exported records are what a mock handler finds at +0x00 / +0x20. */
G6_EXPORT const uint64_t g6_mock_string_type_record[0x88 / 8] = { 0x5354524953545950ull };
G6_EXPORT const uint64_t g6_mock_string_elem_record[0x88 / 8] = { 0x4D454C4553545249ull };
static g6_script_text_vtable g_text_vtable;

static g6_status convert_objects(g6_native_call* call, void** temps) {
    if (call->size < sizeof(g6_native_call)) return G6_OK;  /* API 0.3 caller: no masks */
    uint32_t sm = call->string_slots, tm = call->text_slots;
    uint32_t valid = call->argc >= 32u ? 0xFFFFFFFFu : ((1u << call->argc) - 1u);
    if ((sm & tm) || ((sm | tm) & ~valid)) return G6_E_INVALID_ARG;
    if (!g_text_vtable.get) g6_script_text_vtable_init(&g_text_vtable);
    for (uint32_t i = 0; i < call->argc; ++i) {
        uint32_t bit = 1u << i;
        const char* s = (const char*)(uintptr_t)call->args[i];
        if (!((sm | tm) & bit) || !s) continue;
        size_t len = strlen(s);
        if (len > G6_SSTR_MAX_LENGTH) return G6_E_INVALID_ARG;
        size_t n = (sm & bit) ? g6_script_string_bytes(len) : g6_script_text_bytes(len);
        void* mem = calloc(1, n);
        if (!mem) return G6_E_INTERNAL;
        temps[i] = mem;
        if (sm & bit) g6_script_string_init(mem, s, len, g6_mock_string_type_record, g6_mock_string_elem_record);
        else g6_script_text_init(mem, s, len, &g_text_vtable);
        call->args[i] = (uint64_t)(uintptr_t)mem;
    }
    return G6_OK;
}

static g6_status G6_CALL host_native_invoke(g6_native_handle h, g6_native_call* call) {
    if (!h || !call || call->size < G6_NATIVE_CALL_V3_SIZE) return G6_E_INVALID_ARG;
    if (call->argc > G6_MAX_NATIVE_ARGS) return G6_E_TOO_MANY_ARGS;
    if (g_ui_in_frame) return G6_E_NOT_ON_SCRIPT_THREAD;  /* frame callbacks run on the render thread in-game */
    mock_native* n = (mock_native*)h;
    void* temps[G6_MAX_NATIVE_ARGS] = { 0 };
    uint64_t saved[G6_MAX_NATIVE_ARGS];
    memcpy(saved, call->args, sizeof saved);
    g6_status st = convert_objects(call, temps);
    if (st == G6_OK) {
        memset(call->ret, 0, sizeof call->ret);
        n->fn(call, n->user);
    }
    for (uint32_t i = 0; i < G6_MAX_NATIVE_ARGS; ++i) {
        if (temps[i]) { call->args[i] = saved[i]; free(temps[i]); }
    }
    return st;
}

static g6_status G6_CALL host_native_invoke_hash(uint64_t hash, g6_native_call* call) {
    g6_native_handle h;
    g6_status s = host_native_resolve(hash, &h);
    return s == G6_OK ? host_native_invoke(h, call) : s;
}

static g6_status G6_CALL host_script_register(const g6_script_desc* desc, g6_script_id* out) {
    if (!desc || desc->size < sizeof(g6_script_desc) || !desc->tick || !desc->name) return G6_E_INVALID_ARG;
    for (uint32_t i = 0; i < MOCK_MAX_SCRIPTS; ++i) {
        if (!g_scripts[i].used) {
            g_scripts[i].used = 1;
            g_scripts[i].desc = *desc;
            size_t k = 0;
            for (; k + 1 < sizeof g_scripts[i].name && desc->name[k]; ++k) g_scripts[i].name[k] = desc->name[k];
            g_scripts[i].name[k] = 0;
            g_scripts[i].desc.name = g_scripts[i].name;
            if (out) *out = i + 1u;
            return G6_OK;
        }
    }
    return G6_E_INTERNAL;
}

static g6_status G6_CALL host_script_unregister(g6_script_id id) {
    if (id == 0 || id > MOCK_MAX_SCRIPTS || !g_scripts[id - 1].used) return G6_E_INVALID_ARG;
    g_scripts[id - 1].used = 0;
    return G6_OK;
}

static g6_status G6_CALL host_script_wait(uint32_t ms) {
    (void)ms;
    /* The real runtime runs each script on its own fiber and switches back to
       the game here. The mock has no fibers: language hosts (Python/Luau)
       implement wait() with their own coroutines on top of tick(). */
    return G6_E_NOT_IMPLEMENTED;
}

static g6_status G6_CALL host_anchor_address(const char* name, uintptr_t* out) {
    (void)name;
    if (out) *out = 0;
    return G6_E_NO_SUCH_ANCHOR; /* no game image in the mock */
}

static g6_status G6_CALL host_vfs_add_overlay(const char* mods_root, int32_t priority) {
    (void)mods_root; (void)priority;
    return G6_E_NOT_IMPLEMENTED;
}

static uint64_t G6_CALL host_game_time_ms(void) { return g_clock_ms; }

/* ------------------------------------------------------------ mock UI
 * A recorder for the g6_ui_api: each widget appends one line to the frame's transcript and returns
 * what a user would have produced through queued interactions (g6_mock_ui_click / g6_mock_ui_set).
 * Tree nodes start closed and stay as the last click left them; the first tab of a bar is selected
 * until another tab is clicked; windows are always open (a click on a window title with an `open`
 * pointer closes it). Unbalanced begin/end, tree, tab bar or tab item calls are counted as errors. */
#define MOCK_UI_MAX_FRAMES   64u
#define MOCK_UI_MAX_ACTIONS  64u
#define MOCK_UI_MAX_STATE    64u
#define MOCK_UI_LABEL        128u
#define MOCK_UI_TRANSCRIPT   65536u

typedef struct mock_ui_entry {
    int              used;
    g6_ui_id         id;
    g6_ui_frame_desc desc;
    char             name[64];
} mock_ui_entry;

typedef struct mock_ui_action {
    int  set;                      /* 0 = click, 1 = set */
    char label[MOCK_UI_LABEL];
    char value[256];
} mock_ui_action;

typedef struct mock_ui_kv { int used; char key[MOCK_UI_LABEL]; char value[MOCK_UI_LABEL]; } mock_ui_kv;

static mock_ui_entry  g_ui[MOCK_UI_MAX_FRAMES];
static g6_ui_id       g_ui_next_id = 1;
static mock_ui_action g_ui_q[MOCK_UI_MAX_ACTIONS];
static uint32_t       g_ui_nq;
static char           g_ui_tr[MOCK_UI_TRANSCRIPT];
static size_t         g_ui_trlen;
static int            g_ui_menu_open = 1;
static int32_t        g_ui_errors;
static uint64_t       g_ui_frame_no;
static int            g_ui_depth;                     /* transcript indent */
static int            g_ui_windows, g_ui_trees, g_ui_bars, g_ui_tabs;
static mock_ui_kv     g_ui_open_trees[MOCK_UI_MAX_STATE];   /* key = label, value unused */
static mock_ui_kv     g_ui_selected[MOCK_UI_MAX_STATE];     /* key = tab bar id, value = selected tab label */
static char           g_ui_bar[MOCK_UI_LABEL];              /* innermost tab bar id */

static void ui_line(const char* fmt, ...) {
    if (g_ui_trlen + 1 >= sizeof g_ui_tr) return;
    for (int i = 0; i < g_ui_depth && g_ui_trlen + 3 < sizeof g_ui_tr; ++i) { g_ui_tr[g_ui_trlen++] = ' '; g_ui_tr[g_ui_trlen++] = ' '; }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(g_ui_tr + g_ui_trlen, sizeof g_ui_tr - g_ui_trlen, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    g_ui_trlen += (size_t)n < sizeof g_ui_tr - g_ui_trlen ? (size_t)n : sizeof g_ui_tr - g_ui_trlen - 1;
    if (g_ui_trlen + 1 < sizeof g_ui_tr) { g_ui_tr[g_ui_trlen++] = '\n'; g_ui_tr[g_ui_trlen] = 0; }
}

static void ui_copy(char* dst, size_t cap, const char* src) {
    size_t k = 0;
    if (!cap) return;
    for (; src && src[k] && k + 1 < cap; ++k) dst[k] = src[k];
    dst[k] = 0;
}

/* Removes and returns the first queued interaction for `label` (0 = none). */
static int ui_take(const char* label, mock_ui_action* out) {
    if (!label) return 0;
    for (uint32_t i = 0; i < g_ui_nq; ++i) {
        if (strcmp(g_ui_q[i].label, label) != 0) continue;
        *out = g_ui_q[i];
        memmove(&g_ui_q[i], &g_ui_q[i + 1], (g_ui_nq - i - 1) * sizeof g_ui_q[0]);
        --g_ui_nq;
        return 1;
    }
    return 0;
}

static mock_ui_kv* ui_kv(mock_ui_kv* tab, const char* key, int create) {
    for (uint32_t i = 0; i < MOCK_UI_MAX_STATE; ++i)
        if (tab[i].used && strcmp(tab[i].key, key) == 0) return &tab[i];
    if (!create) return NULL;
    for (uint32_t i = 0; i < MOCK_UI_MAX_STATE; ++i)
        if (!tab[i].used) { tab[i].used = 1; ui_copy(tab[i].key, sizeof tab[i].key, key); tab[i].value[0] = 0; return &tab[i]; }
    return NULL;
}

static const char* ui_s(const char* s) { return s ? s : "(null)"; }

static int32_t G6_CALL ui_begin(const char* title, int32_t* open, uint32_t flags) {
    (void)flags;
    if (!g_ui_in_frame) return 0;
    mock_ui_action a;
    if (open && ui_take(title, &a) && !a.set) *open = 0;
    ui_line("begin %s", ui_s(title));
    ++g_ui_windows;
    ++g_ui_depth;
    return 1;
}
static void G6_CALL ui_end(void) {
    if (!g_ui_in_frame) return;
    if (g_ui_windows <= 0) { ui_line("error: end without begin"); ++g_ui_errors; return; }
    --g_ui_windows;
    if (g_ui_depth > 0) --g_ui_depth;
    ui_line("end");
}
static void G6_CALL ui_next_pos(float x, float y, uint32_t cond) {
    if (g_ui_in_frame) ui_line("next_window_pos %.0f %.0f%s", (double)x, (double)y, cond == G6_UI_COND_FIRST_USE ? " (first use)" : "");
}
static void G6_CALL ui_next_size(float w, float h, uint32_t cond) {
    if (g_ui_in_frame) ui_line("next_window_size %.0f %.0f%s", (double)w, (double)h, cond == G6_UI_COND_FIRST_USE ? " (first use)" : "");
}
static void G6_CALL ui_text(const char* text) { if (g_ui_in_frame) ui_line("text %s", ui_s(text)); }
static void G6_CALL ui_text_colored(float r, float g, float b, float a, const char* text) {
    (void)r; (void)g; (void)b; (void)a;
    if (g_ui_in_frame) ui_line("text %s", ui_s(text));
}
static int32_t G6_CALL ui_button(const char* label) {
    if (!g_ui_in_frame) return 0;
    mock_ui_action a;
    const int clicked = ui_take(label, &a) && !a.set;
    ui_line("button %s%s", ui_s(label), clicked ? " (clicked)" : "");
    return clicked;
}
static int32_t G6_CALL ui_checkbox(const char* label, int32_t* value) {
    if (!g_ui_in_frame || !value) return 0;
    mock_ui_action a;
    int changed = 0;
    if (ui_take(label, &a)) {
        const int32_t v = a.set ? (atoi(a.value) != 0) : !*value;
        changed = v != *value;
        *value = v;
    }
    ui_line("checkbox %s = %d", ui_s(label), *value ? 1 : 0);
    return changed;
}
static int32_t G6_CALL ui_slider_int(const char* label, int32_t* value, int32_t min, int32_t max) {
    if (!g_ui_in_frame || !value) return 0;
    mock_ui_action a;
    int changed = 0;
    if (ui_take(label, &a) && a.set) {
        long v = strtol(a.value, NULL, 0);
        if (v < min) v = min;
        if (v > max) v = max;
        changed = (int32_t)v != *value;
        *value = (int32_t)v;
    }
    ui_line("slider_int %s = %d", ui_s(label), *value);
    return changed;
}
static int32_t G6_CALL ui_slider_float(const char* label, float* value, float min, float max, const char* format) {
    (void)format;
    if (!g_ui_in_frame || !value) return 0;
    mock_ui_action a;
    int changed = 0;
    if (ui_take(label, &a) && a.set) {
        float v = (float)strtod(a.value, NULL);
        if (v < min) v = min;
        if (v > max) v = max;
        changed = v != *value;
        *value = v;
    }
    ui_line("slider_float %s = %.3f", ui_s(label), (double)*value);
    return changed;
}
static int32_t G6_CALL ui_input_text(const char* label, char* buf, size_t cap) {
    if (!g_ui_in_frame || !buf || cap == 0) return 0;
    mock_ui_action a;
    int changed = 0;
    buf[cap - 1] = 0;
    if (ui_take(label, &a) && a.set) {
        changed = strncmp(buf, a.value, cap - 1) != 0;
        ui_copy(buf, cap, a.value);
    }
    ui_line("input_text %s = %s", ui_s(label), buf);
    return changed;
}
static int32_t G6_CALL ui_combo(const char* label, int32_t* current, const char* const* items, int32_t count) {
    if (!g_ui_in_frame || !current || (!items && count > 0) || count < 0) return 0;
    mock_ui_action a;
    int changed = 0;
    if (ui_take(label, &a) && a.set) {
        char* end = NULL;
        long v = strtol(a.value, &end, 0);
        if (!end || *end || end == a.value) {  /* not a number: an item's text */
            v = -1;
            for (int32_t i = 0; i < count; ++i) if (items[i] && strcmp(items[i], a.value) == 0) { v = i; break; }
        }
        if (v >= 0 && v < count) { changed = (int32_t)v != *current; *current = (int32_t)v; }
    }
    ui_line("combo %s = %d (%s)", ui_s(label), *current,
            *current >= 0 && *current < count && items[*current] ? items[*current] : "");
    return changed;
}
static void G6_CALL ui_separator(void) { if (g_ui_in_frame) ui_line("separator"); }
static void G6_CALL ui_same_line(void) { if (g_ui_in_frame) ui_line("same_line"); }
static int32_t G6_CALL ui_tree_node(const char* label) {
    if (!g_ui_in_frame || !label) return 0;
    mock_ui_action a;
    mock_ui_kv* kv = ui_kv(g_ui_open_trees, label, 0);
    if (ui_take(label, &a)) {
        const int want = a.set ? atoi(a.value) != 0 : kv == NULL;   /* click flips, set "1"/"0" */
        if (!want && kv) { kv->used = 0; kv = NULL; }
        else if (want && !kv) kv = ui_kv(g_ui_open_trees, label, 1);
    }
    const int open = kv != NULL;
    ui_line("tree_node %s%s", label, open ? " (open)" : "");
    if (open) { ++g_ui_trees; ++g_ui_depth; }
    return open;
}
static void G6_CALL ui_tree_pop(void) {
    if (!g_ui_in_frame) return;
    if (g_ui_trees <= 0) { ui_line("error: tree_pop without an open tree_node"); ++g_ui_errors; return; }
    --g_ui_trees;
    if (g_ui_depth > 0) --g_ui_depth;
    ui_line("tree_pop");
}
static int32_t G6_CALL ui_begin_tab_bar(const char* id) {
    if (!g_ui_in_frame || !id) return 0;
    ui_line("tab_bar %s", id);
    ui_copy(g_ui_bar, sizeof g_ui_bar, id);
    ++g_ui_bars;
    ++g_ui_depth;
    return 1;
}
static void G6_CALL ui_end_tab_bar(void) {
    if (!g_ui_in_frame) return;
    if (g_ui_bars <= 0) { ui_line("error: end_tab_bar without begin_tab_bar"); ++g_ui_errors; return; }
    --g_ui_bars;
    g_ui_bar[0] = 0;
    if (g_ui_depth > 0) --g_ui_depth;
    ui_line("end_tab_bar");
}
static int32_t G6_CALL ui_begin_tab_item(const char* label) {
    if (!g_ui_in_frame || !label) return 0;
    if (g_ui_bars <= 0) { ui_line("error: tab_item outside a tab bar"); ++g_ui_errors; return 0; }
    mock_ui_kv* sel = ui_kv(g_ui_selected, g_ui_bar, 1);
    mock_ui_action a;
    if (sel && ui_take(label, &a) && !a.set) ui_copy(sel->value, sizeof sel->value, label);
    if (sel && !sel->value[0]) ui_copy(sel->value, sizeof sel->value, label);   /* first tab of the bar */
    const int selected = sel && strcmp(sel->value, label) == 0;
    ui_line("tab_item %s%s", label, selected ? " (selected)" : "");
    if (selected) { ++g_ui_tabs; ++g_ui_depth; }
    return selected;
}
static void G6_CALL ui_end_tab_item(void) {
    if (!g_ui_in_frame) return;
    if (g_ui_tabs <= 0) { ui_line("error: end_tab_item without a selected tab_item"); ++g_ui_errors; return; }
    --g_ui_tabs;
    if (g_ui_depth > 0) --g_ui_depth;
    ui_line("end_tab_item");
}
static int32_t G6_CALL ui_color_edit(const char* label, float rgba[4], uint32_t flags) {
    if (!g_ui_in_frame || !rgba) return 0;
    mock_ui_action a;
    int changed = 0;
    if (ui_take(label, &a) && a.set) {
        float v[4] = { rgba[0], rgba[1], rgba[2], rgba[3] };
        char* p = a.value;
        for (int i = 0; i < 4 && *p; ++i) {
            v[i] = (float)strtod(p, &p);
            if (*p == ',') ++p;
        }
        if (flags & G6_UI_COLOR_NO_ALPHA) v[3] = rgba[3];
        changed = memcmp(v, rgba, sizeof v) != 0;
        memcpy(rgba, v, sizeof v);
    }
    ui_line("color_edit %s = %.3f %.3f %.3f %.3f", ui_s(label), (double)rgba[0], (double)rgba[1], (double)rgba[2], (double)rgba[3]);
    return changed;
}
static void G6_CALL ui_plot_lines(const char* label, const float* values, int32_t count, const char* overlay,
                                  float scale_min, float scale_max, float width, float height) {
    (void)scale_min; (void)scale_max; (void)width; (void)height;
    if (!g_ui_in_frame) return;
    ui_line("plot_lines %s (%d values%s%s)", ui_s(label), values ? count : 0, overlay ? ", " : "", overlay ? overlay : "");
}

static g6_status G6_CALL ui_frame_register(const g6_ui_frame_desc* desc, g6_ui_id* out) {
    if (!desc || desc->size < sizeof(g6_ui_frame_desc) || !desc->draw) return G6_E_INVALID_ARG;
    for (uint32_t i = 0; i < MOCK_UI_MAX_FRAMES; ++i) {
        if (g_ui[i].used) continue;
        g_ui[i].used = 1;
        g_ui[i].id = g_ui_next_id++;
        g_ui[i].desc = *desc;
        ui_copy(g_ui[i].name, sizeof g_ui[i].name, desc->name ? desc->name : "ui");
        g_ui[i].desc.name = g_ui[i].name;
        if (out) *out = g_ui[i].id;
        return G6_OK;
    }
    return G6_E_INTERNAL;
}
static g6_status G6_CALL ui_frame_unregister(g6_ui_id id) {
    for (uint32_t i = 0; i < MOCK_UI_MAX_FRAMES; ++i)
        if (g_ui[i].used && g_ui[i].id == id) { g_ui[i].used = 0; return G6_OK; }
    return G6_E_INVALID_ARG;
}
static g6_status G6_CALL ui_imgui_info(g6_ui_imgui_info* out) {
    if (!out || out->size < sizeof(g6_ui_imgui_info)) return G6_E_INVALID_ARG;
    return G6_E_NOT_IMPLEMENTED;  /* the mock has no ImGui */
}

/* ------------------------------------------------------------ mock HUD drawing (g6_ui_draw_api)
 * Each draw call appends one "draw ..." line to the transcript (formats: sdk/docs/ui_draw.md, "Mock transcript";
 * gta6mod/runtime/mock_ui.py writes the same lines). Input is checked by ui_draw_check.h as in g6ui.dll: a refused
 * call writes "draw <fn> rejected: <why>" and draws nothing. Outside a frame callback calls do nothing. The mock
 * has no budget. text_size uses the mock font (13 px, 7 px advance). */
static int      g_ui_clips;         /* clip rects the running callback pushed */

static void ui_col(char out[10], uint32_t c) {
    snprintf(out, 10, "#%02x%02x%02x%02x", (unsigned)(c & 0xFFu), (unsigned)((c >> 8) & 0xFFu), (unsigned)((c >> 16) & 0xFFu),
             (unsigned)(c >> 24));
}
static int32_t ui_refuse(const char* fn, const char* why) {
    ui_line("draw %s rejected: %s", fn, why);
    ++g_ui_errors;
    return 0;
}

static g6_status G6_CALL dr_viewport(g6_ui_viewport* out) {
    if (!out || out->size < sizeof(g6_ui_viewport)) return G6_E_INVALID_ARG;
    out->display_w = 1920.f;
    out->display_h = 1080.f;
    out->dpi_scale = 1.f;
    out->font_size = G6DC_MOCK_FONT_SIZE;
    out->_pad = 0;
    out->frame = g_ui_frame_no ? g_ui_frame_no - 1u : 0u;   /* the frame drawn last (or now) */
    return G6_OK;
}
static g6_status G6_CALL dr_text_size(float size, const char* text, float* w, float* h) {
    if (w) *w = 0.f;
    if (h) *h = 0.f;
    if (!w || !h || !g6dc_text_size(size) || g6dc_text_len(text) < 0) return G6_E_INVALID_ARG;
    g6dc_mock_text_size(size, text, w, h);
    return G6_OK;
}
static int32_t G6_CALL dr_set_layer(uint32_t layer) {
    const char* why;
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_layer(layer)) != NULL) return ui_refuse("set_layer", why);
    ui_line("draw layer %s", layer == G6_UI_LAYER_FOREGROUND ? "foreground" : "background");
    return 1;
}
static int32_t G6_CALL dr_push_clip(float x0, float y0, float x1, float y1) {
    const char* why;
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_rect4(x0, y0, x1, y1)) != NULL) return ui_refuse("push_clip_rect", why);
    if (g_ui_clips >= G6_UI_DRAW_MAX_CLIP_DEPTH) return ui_refuse("push_clip_rect", "clip rects nested deeper than 32");
    ++g_ui_clips;
    ui_line("draw clip %.1f,%.1f %.1f,%.1f", (double)x0, (double)y0, (double)x1, (double)y1);
    return 1;
}
static int32_t G6_CALL dr_pop_clip(void) {
    if (!g_ui_in_frame) return 0;
    if (g_ui_clips <= 0) return ui_refuse("pop_clip_rect", "no clip rect of this callback is pushed");
    --g_ui_clips;
    ui_line("draw unclip");
    return 1;
}
static int32_t G6_CALL dr_line(float x0, float y0, float x1, float y1, uint32_t rgba, float t) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_line(x0, y0, x1, y1, t)) != NULL) return ui_refuse("line", why);
    ui_col(c, rgba);
    ui_line("draw line %.1f,%.1f %.1f,%.1f %s w=%.1f", (double)x0, (double)y0, (double)x1, (double)y1, c, (double)t);
    return 1;
}
static int32_t G6_CALL dr_polyline(const g6_ui_vec2* p, int32_t n, uint32_t rgba, float t, uint32_t flags) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_polyline(p, n, t, flags)) != NULL) return ui_refuse("polyline", why);
    ui_col(c, rgba);
    ui_line("draw polyline %d points from %.1f,%.1f %s %s w=%.1f", n, (double)p[0].x, (double)p[0].y,
            (flags & G6_UI_POLYLINE_CLOSED) ? "closed" : "open", c, (double)t);
    return 1;
}
static int32_t G6_CALL dr_convex(const g6_ui_vec2* p, int32_t n, uint32_t rgba) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_points(p, n, 3)) != NULL) return ui_refuse("convex_poly_filled", why);
    ui_col(c, rgba);
    ui_line("draw convex_poly_filled %d points from %.1f,%.1f %s", n, (double)p[0].x, (double)p[0].y, c);
    return 1;
}
static int32_t G6_CALL dr_circle(float cx, float cy, float r, uint32_t rgba, int32_t seg, float t) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    why = g6dc_check_circle(cx, cy, r, seg);
    if (!why && !g6dc_thickness(t)) why = "thickness not in (0, 256]";
    if (why) return ui_refuse("circle", why);
    ui_col(c, rgba);
    ui_line("draw circle %.1f,%.1f r=%.1f %s seg=%d w=%.1f", (double)cx, (double)cy, (double)r, c, seg, (double)t);
    return 1;
}
static int32_t G6_CALL dr_circle_filled(float cx, float cy, float r, uint32_t rgba, int32_t seg) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_circle(cx, cy, r, seg)) != NULL) return ui_refuse("circle_filled", why);
    ui_col(c, rgba);
    ui_line("draw circle_filled %.1f,%.1f r=%.1f %s seg=%d", (double)cx, (double)cy, (double)r, c, seg);
    return 1;
}
static int32_t G6_CALL dr_arc(float cx, float cy, float r, float a0, float a1, uint32_t rgba, int32_t seg, float t) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    why = g6dc_check_arc(cx, cy, r, a0, a1, seg);
    if (!why && !g6dc_thickness(t)) why = "thickness not in (0, 256]";
    if (why) return ui_refuse("arc", why);
    ui_col(c, rgba);
    ui_line("draw arc %.1f,%.1f r=%.1f %.3f..%.3f %s seg=%d w=%.1f", (double)cx, (double)cy, (double)r, (double)a0, (double)a1, c,
            seg, (double)t);
    return 1;
}
static int32_t G6_CALL dr_ring(float cx, float cy, float ri, float ro, float a0, float a1, uint32_t rgba, int32_t seg) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_ring(cx, cy, ri, ro, a0, a1, seg)) != NULL) return ui_refuse("ring_filled", why);
    ui_col(c, rgba);
    ui_line("draw ring_filled %.1f,%.1f r=%.1f..%.1f %.3f..%.3f %s seg=%d", (double)cx, (double)cy, (double)ri, (double)ro,
            (double)a0, (double)a1, c, seg);
    return 1;
}
static int32_t G6_CALL dr_rect(float x0, float y0, float x1, float y1, uint32_t rgba, float rounding, float t) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    why = g6dc_check_rect(x0, y0, x1, y1, rounding);
    if (!why && !g6dc_thickness(t)) why = "thickness not in (0, 256]";
    if (why) return ui_refuse("rect", why);
    ui_col(c, rgba);
    ui_line("draw rect %.1f,%.1f %.1f,%.1f %s round=%.1f w=%.1f", (double)x0, (double)y0, (double)x1, (double)y1, c,
            (double)rounding, (double)t);
    return 1;
}
static int32_t G6_CALL dr_rect_filled(float x0, float y0, float x1, float y1, uint32_t rgba, float rounding) {
    const char* why;
    char c[10];
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_rect(x0, y0, x1, y1, rounding)) != NULL) return ui_refuse("rect_filled", why);
    ui_col(c, rgba);
    ui_line("draw rect_filled %.1f,%.1f %.1f,%.1f %s round=%.1f", (double)x0, (double)y0, (double)x1, (double)y1, c, (double)rounding);
    return 1;
}
static int32_t G6_CALL dr_text(float x, float y, float size, uint32_t rgba, uint32_t align, const char* text) {
    static const char* const h[] = { "left", "center", "right" };
    static const char* const v[] = { "top", "middle", "bottom" };
    const char* why;
    char c[10];
    char esc[2 * G6_UI_DRAW_MAX_TEXT_BYTES + 1];   /* "\n" (2 chars) for each line break: one transcript line per call */
    size_t n = 0;
    if (!g_ui_in_frame) return 0;
    if ((why = g6dc_check_text(x, y, size, align, text)) != NULL) return ui_refuse("text", why);
    for (const char* s = text; *s; ++s) {
        if (*s == '\n') { esc[n++] = '\\'; esc[n++] = 'n'; }
        else esc[n++] = *s;
    }
    esc[n] = 0;
    ui_col(c, rgba);
    ui_line("draw text %.1f,%.1f size=%.1f %s %s %s %s", (double)x, (double)y, (double)size, c, h[align & 3u], v[(align >> 2) & 3u], esc);
    return 1;
}

static const g6_ui_draw_api g_ui_draw_api = {
    sizeof(g6_ui_draw_api), G6_UI_ABI_MAJOR, G6_UI_ABI_MINOR,
    dr_viewport, dr_text_size, dr_set_layer, dr_push_clip, dr_pop_clip, dr_line, dr_polyline, dr_convex, dr_circle,
    dr_circle_filled, dr_arc, dr_ring, dr_rect, dr_rect_filled, dr_text,
};
static const g6_ui_draw_api* G6_CALL ui_draw(void) { return &g_ui_draw_api; }

static const g6_ui_api g_ui_api = {
    sizeof(g6_ui_api), G6_UI_ABI_MAJOR, G6_UI_ABI_MINOR,
    ui_frame_register, ui_frame_unregister, ui_imgui_info,
    ui_begin, ui_end, ui_next_pos, ui_next_size, ui_text, ui_text_colored, ui_button, ui_checkbox,
    ui_slider_int, ui_slider_float, ui_input_text, ui_combo, ui_separator, ui_same_line,
    ui_tree_node, ui_tree_pop, ui_begin_tab_bar, ui_end_tab_bar, ui_begin_tab_item, ui_end_tab_item,
    ui_color_edit, ui_plot_lines,
    ui_draw,
};

static const g6_ui_api* G6_CALL host_ui(void) { return &g_ui_api; }

/* ------------------------------------------------------------ mock input
 * The shared engine (g6_input_engine.h) over scripted host state. The snapshot of a tick is taken at the first
 * input query of the tick (the clock changed since the last one), or at the end of g6_mock_step when nothing asked,
 * so every frame has one; claims and injection are written to the simulated page after the tick's scripts ran. */
#define MOCK_DISABLE_CONTROL_ACTION 0xFE99B66D079CF6BCull   /* DISABLE_CONTROL_ACTION, 'iub>n' (observed) */

static g6ie_engine      g_in;
static g6ie_raw         g_in_raw;          /* scripted host state */
static uint32_t         g_in_gate;
static uint64_t         g_in_snap_ms = UINT64_MAX;
static int              g_in_ready;
static G6_ALIGNAS(4096) unsigned char g_page_mem[4096];
static int              g_page_present;
static g6ie_page_writer g_page_w;
static char             g_in_ini[1024];
static uint32_t         g_in_disables;
static uint32_t         g_in_seq;

static FILE* mock_fopen(const char* path, const char* mode) {
    FILE* f = NULL;
#if defined(_MSC_VER)
    if (fopen_s(&f, path, mode) != 0) f = NULL;
#else
    f = fopen(path, mode);
#endif
    return f;
}

static void input_ready(void) {
    if (g_in_ready) return;
    g_in_ready = 1;
    g6ie_init(&g_in);
    memset(&g_in_raw, 0, sizeof g_in_raw);
    for (uint32_t s = 0; s < G6_INPUT_MAX_PADS; ++s) g_in_raw.pads[s].size = sizeof(g6_pad_state);
    g_in_raw.pads[0].connected = 1;
    g_in_raw.page.size = sizeof(g6_pad_state);
}

static g6ie_vpage* mock_page(void) { return g_page_present ? (g6ie_vpage*)(void*)g_page_mem : NULL; }

static void input_snapshot(void) {
    g6ie_raw raw;
    input_ready();
    if (g_in_snap_ms == g_clock_ms) return;
    g_in_snap_ms = g_clock_ms;
    raw = g_in_raw;
    if (mock_page()) (void)g6ie_page_take_taps(mock_page(), raw.keys);   /* extension 2 taps, as the runtime */
    g6ie_update(&g_in, &raw, g_in_gate, g_clock_ms);
}

/* After the tick's scripts: claims and injection to the page, the claim fallback's disables. */
static void input_end_tick(void) {
    uint32_t acts[64];
    g6_pad_state inj;
    int active;
    input_snapshot();
    if (mock_page()) {
        g6ie_page_claims(&g_in);
        g6ie_page_write_claims(mock_page(), &g_in, &g_page_w);
        active = g6ie_inject_combined(&g_in, &inj);
        g6ie_page_write_inject(mock_page(), &inj, active, &g_page_w);
    } else {
        (void)g6ie_inject_combined(&g_in, &inj);   /* drops expired injectors */
    }
    {
        const uint32_t n = g_in_gate ? 0u : g6ie_claim_disables(&g_in, acts, 64);
        for (uint32_t i = 0; i < n; ++i) {
            g6_native_call c;
            memset(&c, 0, sizeof c);
            c.size = sizeof c;
            c.argc = 3;
            c.args[0] = 0;
            c.args[1] = acts[i];
            c.args[2] = 0;
            ++g_in_disables;
            if (find_slot(MOCK_DISABLE_CONTROL_ACTION, 0)) {
                const int f = g_ui_in_frame;
                g_ui_in_frame = 0;
                host_native_invoke_hash(MOCK_DISABLE_CONTROL_ACTION, &c);
                g_ui_in_frame = f;
            }
        }
    }
}

static g6_status input_query_ok(void) {
    if (g_ui_in_frame) return G6_E_NOT_ON_SCRIPT_THREAD;   /* as natives: the render thread in game */
    input_snapshot();
    return G6_OK;
}

static g6_status G6_CALL in_frame_info(g6_input_frame* out) {
    g6_status st;
    if (!out || out->size < sizeof(g6_input_frame)) return G6_E_INVALID_ARG;
    if ((st = input_query_ok()) != G6_OK) return st;
    out->gate = g_in.gate | (g6ie_modal_count(&g_in) ? G6_INPUT_GATE_MODAL : 0u);
    out->pads = 0;
    for (uint32_t s = 0; s < G6_INPUT_MAX_PADS; ++s) if (g_in.raw.pads[s].connected) out->pads |= 1u << s;
    out->sources = G6_INPUT_SOURCE_MOCK | G6_INPUT_SOURCE_KEYBOARD | (mock_page() ? G6_INPUT_SOURCE_PAGE : 0u);
    out->frame = g_in.frame;
    out->time_ms = g_in.time_ms;
    return G6_OK;
}
static g6_status G6_CALL in_pad_state(uint32_t slot, g6_pad_state* out) {
    g6_status st = input_query_ok();
    return st != G6_OK ? st : g6ie_pad_state(&g_in, slot, out);
}
static int32_t G6_CALL in_key_down(uint32_t vk) {
    if (input_query_ok() != G6_OK || vk > 255) return 0;
    return g_in.raw.keys[vk] ? 1 : 0;
}
static g6_status G6_CALL in_action_register(const g6_input_action_desc* d, g6_input_action* out) {
    char err[160];
    g6_status st;
    input_ready();
    st = g6ie_register(&g_in, d, NULL, out, err, sizeof err);
    if (st != G6_OK) host_log(G6_LOG_ERROR, "input", err);
    return st;
}
static g6_status G6_CALL in_action_find(const char* name, g6_input_action* out) { input_ready(); return g6ie_find(&g_in, name, out); }
static g6_status G6_CALL in_action_unregister(g6_input_action a) { input_ready(); return g6ie_unregister(&g_in, a); }
static g6_status G6_CALL in_action_state(g6_input_action a, g6_input_action_state* out) {
    g6_status st = input_query_ok();
    return st != G6_OK ? st : g6ie_state(&g_in, a, out);
}
static g6_status G6_CALL in_action_bindings(g6_input_action a, char* buf, size_t cap) { input_ready(); return g6ie_bindings_text(&g_in, a, buf, cap); }
static g6_status G6_CALL in_action_rebind(g6_input_action a, const char* text) {
    char err[160];
    g6_status st;
    input_ready();
    st = g6ie_rebind(&g_in, a, text, err, sizeof err);
    if (st != G6_OK && err[0]) host_log(G6_LOG_WARN, "input", err);
    return st;
}
static g6_status G6_CALL in_config_load(void) {
    FILE* f;
    char* text;
    long n;
    char err[200];
    uint32_t bad;
    input_ready();
    if (!g_in_ini[0]) return G6_E_NOT_IMPLEMENTED;
    f = mock_fopen(g_in_ini, "rb");
    if (!f) return G6_E_INVALID_ARG;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || n > (1L << 20)) { fclose(f); return G6_E_INVALID_ARG; }
    text = (char*)calloc(1, (size_t)n + 1);
    if (!text) { fclose(f); return G6_E_INTERNAL; }
    n = (long)fread(text, 1, (size_t)n, f);
    fclose(f);
    text[n] = 0;
    bad = g6ie_ini_parse(&g_in, text, err, sizeof err);
    free(text);
    if (bad) {
        char msg[300];
        snprintf(msg, sizeof msg, "%s: %u bad line(s) skipped; first: %s", g_in_ini, bad, err);
        host_log(G6_LOG_WARN, "input", msg);
    }
    return G6_OK;
}
static g6_status G6_CALL in_config_save(void) {
    static char buf[1 << 17];
    FILE* f;
    size_t n;
    input_ready();
    if (!g_in_ini[0]) return G6_E_NOT_IMPLEMENTED;
    n = g6ie_ini_write(&g_in, buf, sizeof buf);
    if (!n) return G6_E_INTERNAL;
    f = mock_fopen(g_in_ini, "wb");
    if (!f) return G6_E_INVALID_ARG;
    if (fwrite(buf, 1, n, f) != n) { fclose(f); return G6_E_INTERNAL; }
    fclose(f);
    g_in.unsaved = 0;
    return G6_OK;
}
static g6_status G6_CALL in_claim_set(g6_input_action a, int32_t active) { input_ready(); return g6ie_claim_set(&g_in, a, active); }
static uint32_t G6_CALL in_caps(void) {
    input_ready();
    return (mock_page() ? (G6_INPUT_CAP_CLAIM_PAGE | G6_INPUT_CAP_INJECT) : 0u) |
           (mock_page() && g6ie_page_ext(mock_page()) >= 2 ? (G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_KEY_TAPS) : 0u) |
           (g_in.ncm ? G6_INPUT_CAP_CLAIM_DISABLE : 0u);
}
static g6_status G6_CALL in_inject_set(const char* source, const g6_pad_state* st) {
    g6_status q = input_query_ok();
    if (q != G6_OK) return q;
    if (!mock_page()) return G6_E_NOT_IMPLEMENTED;
    return g6ie_inject_set(&g_in, source, st, g_in.frame);
}

static g6_status G6_CALL in_modal_set(const char* owner, int32_t active) {
    input_ready();
    return g6ie_modal_set(&g_in, owner, active, NULL);
}
static int32_t G6_CALL in_modal_held(const char* owner) { input_ready(); return g6ie_modal_held(&g_in, owner); }
static g6_status G6_CALL in_keymap_set(const char* owner, int32_t active) {
    input_ready();
    return g6ie_keymap_set(&g_in, owner, active, NULL);
}
static int32_t G6_CALL in_keymap_held(const char* owner) { input_ready(); return g6ie_keymap_held(&g_in, owner); }

static const g6_input_api g_input_api = {
    sizeof(g6_input_api), G6_INPUT_ABI_MAJOR, G6_INPUT_ABI_MINOR,
    in_frame_info, in_pad_state, in_key_down,
    in_action_register, in_action_find, in_action_unregister, in_action_state, in_action_bindings, in_action_rebind,
    in_config_load, in_config_save,
    in_claim_set, in_caps, in_inject_set,
    in_modal_set, in_modal_held,
    in_keymap_set, in_keymap_held,
};
static const g6_input_api* G6_CALL host_input(void) { input_ready(); return &g_input_api; }

G6_EXPORT g6_status G6_CALL g6_mock_input_set_pad(uint32_t slot, const g6_pad_state* st) {
    input_ready();
    if (slot >= G6_INPUT_MAX_PADS || (st && st->size < sizeof(g6_pad_state))) return G6_E_INVALID_ARG;
    if (!st) { memset(&g_in_raw.pads[slot], 0, sizeof(g6_pad_state)); g_in_raw.pads[slot].size = sizeof(g6_pad_state); return G6_OK; }
    g_in_raw.pads[slot] = *st;
    g_in_raw.pads[slot].size = sizeof(g6_pad_state);
    g_in_raw.pads[slot].connected = 1;
    g_in_raw.pads[slot].sequence = ++g_in_seq;
    return G6_OK;
}
G6_EXPORT g6_status G6_CALL g6_mock_input_set_key(uint32_t vk, int32_t down) {
    input_ready();
    if (vk > 255) return G6_E_INVALID_ARG;
    g_in_raw.keys[vk] = down ? 1 : 0;
    return G6_OK;
}
G6_EXPORT void G6_CALL g6_mock_input_set_gate(uint32_t gate) { input_ready(); g_in_gate = gate; }
G6_EXPORT g6_status G6_CALL g6_mock_input_config(const char* path) {
    input_ready();
    g_in_ini[0] = 0;
    if (!path) return G6_OK;
    if (strlen(path) >= sizeof g_in_ini) return G6_E_INVALID_ARG;
    memcpy(g_in_ini, path, strlen(path) + 1);
    {
        FILE* f = mock_fopen(g_in_ini, "rb");
        if (!f) return G6_OK;
        fclose(f);
    }
    return in_config_load();
}
G6_EXPORT void G6_CALL g6_mock_input_page(int32_t present) {
    g6ie_vpage* p = (g6ie_vpage*)(void*)g_page_mem;
    input_ready();
    if (present && !g_page_present) {
        memset(g_page_mem, 0, sizeof g_page_mem);
        p->version = 1;
        p->ext_version = 1;
        p->ext_magic = G6IE_PAGE_EXT_MAGIC;
        p->magic = G6IE_PAGE_MAGIC;
        memset(&g_page_w, 0, sizeof g_page_w);
    }
    g_page_present = present != 0;
}
G6_EXPORT void* G6_CALL g6_mock_input_page_ptr(void) { return g_page_present ? (void*)g_page_mem : NULL; }
/* The simulated page's extension version (1 by default; 2 adds HOST_KEYMAP_OFF and keys_pressed). */
G6_EXPORT void G6_CALL g6_mock_input_page_version(uint32_t ext_version) {
    g6ie_vpage* p = (g6ie_vpage*)(void*)g_page_mem;
    input_ready();
    if (g_page_present) p->ext_version = ext_version;
}
/* Simulates LarpCity's 8 ms poll seeing `vk` go down (extension 2 keys_pressed): the next snapshot reads it down for
   one frame even if the scripted key is up by then. */
G6_EXPORT void G6_CALL g6_mock_input_page_tap(uint32_t vk) {
    g6ie_vpage* p = (g6ie_vpage*)(void*)g_page_mem;
    input_ready();
    if (g_page_present && vk < 256) p->keys_pressed[vk / 32] |= 1u << (vk % 32);
}
G6_EXPORT uint32_t G6_CALL g6_mock_input_disables(void) { return g_in_disables; }
G6_EXPORT void G6_CALL g6_mock_input_reset(void) {
    g_in_ready = 0;
    input_ready();
    g_in_gate = 0;
    g_in_snap_ms = UINT64_MAX;
    g_page_present = 0;
    memset(&g_page_w, 0, sizeof g_page_w);
    g_in_ini[0] = 0;
    g_in_disables = 0;
}

/* ------------------------------------------------------------------ vehicle state and drivetrain (API 0.6)
 * The player's vehicle and the mock car (g6_vehicle_sim.h; sdk/docs/vehicle.md "Mock car"). The car is simulated in
 * g6_mock_step after the tick's scripts; targets lapse on the mock game clock. */
static g6vs_world g_vs;
static int        g_vs_ready;

static void vs_ready(void) {
    if (!g_vs_ready) { g6vs_reset(&g_vs); g_vs_ready = 1; }
}
static int32_t G6_CALL vs_in_play(void) { vs_ready(); return g_vs.paused ? 0 : 1; }
static int32_t G6_CALL vs_seat(void) { vs_ready(); return g6vs_seat_now(&g_vs); }
static uint64_t G6_CALL vs_player_vehicle(void) { vs_ready(); return g_vs.vehicle; }
static int32_t G6_CALL vs_is_aircraft(uint64_t v) { vs_ready(); return v != 0 && v == g_vs.vehicle && g_vs.aircraft; }
static int32_t G6_CALL vs_cinematic(void) { return 0; }
static g6_status G6_CALL vs_read(g6_vehicle_state* out) {
    uint32_t size;
    vs_ready();
    if (!out || out->size < sizeof(g6_vehicle_state)) return G6_E_INVALID_ARG;
    size = out->size;
    memset(out, 0, sizeof(g6_vehicle_state));
    out->size = size;
    out->bound = 1;
    out->in_play = g_vs.paused ? 0 : 1;
    out->aircraft = (uint8_t)(g_vs.vehicle && g_vs.aircraft);
    out->cinematic = 0;
    out->seat = g6vs_seat_now(&g_vs);
    out->why = g6vs_why(&g_vs);
    out->vehicle_type = g_vs.vehicle ? (g_vs.aircraft ? G6VS_AIRCRAFT_TYPE : G6VS_CAR_TYPE) : 0xFFFFFFFFu;
    out->vehicle = g_vs.vehicle;
    return G6_OK;
}
static const g6_vehicle_state_api g_vehicle_api = {
    sizeof(g6_vehicle_state_api), G6_VEHICLE_ABI_MAJOR, G6_VEHICLE_ABI_MINOR,
    vs_in_play, vs_seat, vs_player_vehicle, vs_is_aircraft, vs_cinematic, vs_read,
};
static const g6_vehicle_state_api* G6_CALL host_vehicle_state(void) { vs_ready(); return &g_vehicle_api; }

static g6_status G6_CALL dt_read(int32_t vehicle, g6_dt_reading* out) {
    const g6vs_car* c = &g_vs.car;
    uint32_t size, i;
    int st;
    vs_ready();
    if (!out || out->size < sizeof(g6_dt_reading)) return G6_E_INVALID_ARG;
    size = out->size;
    memset(out, 0, sizeof(g6_dt_reading));
    out->size = size;
    st = g6vs_resolve(&g_vs, vehicle);
    if (st != 0) return (g6_status)st;
    out->valid = 1;
    out->uncertain = G6_DT_UNC_REDLINE | G6_DT_UNC_IDLE | G6_DT_UNC_FINAL_DRIVE | G6_DT_UNC_CLUTCH_MODE | G6_DT_UNC_CLUTCH_POS |
                     G6_DT_UNC_GEAR_MAP | G6_DT_UNC_THROTTLE;
    out->gear_index = c->c4;
    out->target_gear_index = c->cc;
    out->gear_count = G6VS_GEARS;
    out->reverse_index = G6VS_REVERSE_INDEX;
    out->first_forward_index = G6VS_FIRST_FORWARD;
    out->min_gear_index = c->min_gear;
    out->max_gear_index = c->max_gear;
    out->forward_gears = G6VS_GEARS - G6VS_FIRST_FORWARD;
    out->gear = g6vs_index_to_gear(G6VS_GEARS, G6VS_REVERSE_INDEX, G6VS_FIRST_FORWARD, c->c4, G6VS_MAX_GEARS);
    out->target_gear = g6vs_index_to_gear(G6VS_GEARS, G6VS_REVERSE_INDEX, G6VS_FIRST_FORWARD, c->cc, G6VS_MAX_GEARS);
    out->ratio_count = G6VS_GEARS;
    for (i = 0; i < G6VS_GEARS; ++i) out->ratios[i] = (float)g6vs_ratios[i];
    out->final_drive = (float)G6VS_FINAL_DRIVE;
    out->overall_ratio = (float)(g6vs_ratios[c->c4] * G6VS_FINAL_DRIVE);
    out->engine_rad_s = (float)c->omega;
    out->engine_rpm = (float)(c->omega * G6VS_RAD_TO_RPM);
    out->redline_rad_s = (float)G6VS_REDLINE;
    out->idle_rad_s = (float)G6VS_IDLE;
    out->rev_limit_rad_s = (float)(G6VS_LIMIT_FACTOR * G6VS_REDLINE);
    out->clutch_mode = c->clutch_mode;
    out->clutch_engagement = (float)c->clutch_engage;
    out->clutch_position = (float)c->clutch_pos;
    out->clutch_target = (float)c->clutch_target;
    out->throttle = (float)c->throttle_mag;
    out->shift_timer_s = (float)c->shift_timer;
    out->continuous_ratio = 0;
    out->shifting = (uint8_t)(c->c4 != c->cc);
    out->engine_count = 1;
    out->live_targets = g6vs_live_bits(c, g_clock_ms);
    return G6_OK;
}
static g6_status G6_CALL dt_set_targets(int32_t vehicle, const g6_dt_targets* t) {
    g6vs_request q;
    vs_ready();
    if (!t || t->size < sizeof(g6_dt_targets)) return G6_E_INVALID_ARG;
    memset(&q, 0, sizeof q);
    q.set = t->set; q.clear = t->clear; q.lapse_ms = t->lapse_ms;
    q.gear = t->gear;
    q.clutch = t->clutch;
    q.throttle_mode = t->throttle_mode;
    q.throttle_value = t->throttle_value; q.throttle_min = t->throttle_min; q.throttle_max = t->throttle_max;
    q.reverse_clamp = t->reverse_clamp;
    q.limiter = t->limiter_rad_s; q.limiter_band = t->limiter_band_rad_s;
    q.engine_mode = t->engine_mode;
    q.engine_rad_s = t->engine_rad_s;
    q.engine_match_gear = t->engine_match_gear;
    q.engine_offset = t->engine_offset_rad_s;
    q.shift_time = t->shift_time_s;
    return (g6_status)g6vs_set_targets(&g_vs, vehicle, &q, g_clock_ms);
}
static g6_status G6_CALL dt_clear(int32_t vehicle) { vs_ready(); return (g6_status)g6vs_clear(&g_vs, vehicle); }
static g6_status G6_CALL dt_status(g6_dt_status* out) {
    uint32_t size;
    vs_ready();
    if (!out || out->size < sizeof(g6_dt_status)) return G6_E_INVALID_ARG;
    size = out->size;
    memset(out, 0, sizeof(g6_dt_status));
    out->size = size;
    out->available = g_vs.dt_enabled ? 1u : 0u;
    out->hooks = g_vs.dt_enabled ? g_vs.hooks : G6_DT_HOOKS_OFF;
    out->live_vehicles = g_vs.car.slot ? 1u : 0u;
    out->lost_restores = g_vs.n.lost;
    out->applied_gear = g_vs.n.gear;
    out->applied_clutch = g_vs.n.clutch;
    out->applied_throttle = g_vs.n.throttle;
    out->applied_engine = g_vs.n.engine;
    out->applied_shift = g_vs.n.shift;
    out->upshift_blocked = g_vs.n.blocked;
    out->prestep_calls = g_vs.n.prestep;
    out->throttle_calls = g_vs.n.throttle_calls;
    out->clutch_calls = g_vs.n.clutch_calls;
    out->upshift_calls = g_vs.n.upshift_calls;
    if (!g_vs.dt_enabled)
        snprintf(out->reason, sizeof out->reason, "%s",
                 "disabled: [drivetrain] enable=0 in gta6mod_runtime.ini (mock: g6_mock_drivetrain_enable(0))");
    return G6_OK;
}
static const g6_drivetrain_api g_drivetrain_api = {
    sizeof(g6_drivetrain_api), G6_DRIVETRAIN_ABI_MAJOR, G6_DRIVETRAIN_ABI_MINOR,
    dt_read, dt_set_targets, dt_clear, dt_status,
};
static const g6_drivetrain_api* G6_CALL host_drivetrain(void) { vs_ready(); return &g_drivetrain_api; }

G6_EXPORT g6_status G6_CALL g6_mock_vehicle_seat(int32_t seat, uint64_t vehicle, int32_t aircraft) {
    vs_ready();
    return g6vs_seat(&g_vs, seat, vehicle, aircraft != 0) ? G6_OK : G6_E_INVALID_ARG;
}
G6_EXPORT void G6_CALL g6_mock_vehicle_pause(int32_t paused) { vs_ready(); g_vs.paused = paused != 0; }
G6_EXPORT void G6_CALL g6_mock_vehicle_pedal(float drive) {
    vs_ready();
    g_vs.pedal = drive != drive ? 0.0 : (drive < -1.f ? -1.0 : (drive > 1.f ? 1.0 : (double)drive));
}
G6_EXPORT void G6_CALL g6_mock_drivetrain_enable(int32_t on) { vs_ready(); g_vs.dt_enabled = on != 0; }
G6_EXPORT void G6_CALL g6_mock_vehicle_clutch_mode(int32_t mode) {
    vs_ready();
    if (mode >= 0 && mode <= 4 && g_vs.car.id) g6vs_set_clutch_mode(&g_vs, mode);
}
G6_EXPORT double G6_CALL g6_mock_vehicle_speed(void) { vs_ready(); return g_vs.car.speed; }
G6_EXPORT void G6_CALL g6_mock_vehicle_reset(void) { g6vs_reset(&g_vs); g_vs_ready = 1; }

/* ------------------------------------------------------------ mock draw
 * The shared engine (g6_draw_engine.h) with real text rasterisation (GDI) over a recording backend: every entry the
 * game would get becomes one transcript line, in canvas units:
 *   rect X Y W H #RRGGBBAA
 *   text "Hello" X Y W H            (a cached text image; its colour is in the pixels)
 *   image N X Y W H #RRGGBBAA [uv U0 V0 U1 V1] [rot DEG]
 * The transcript is cleared when a step (frame) begins. Textures are ids; image pixels are kept for checks. */
#define MOCK_DRAW_TR      65536u
#define MOCK_DRAW_TEXTS   1024u

typedef struct mock_tex {
    uint32_t used, w, h;
    char     text[96];        /* the text an image was made from, "" for plugin images */
    uint8_t* px;              /* a copy of the pixels (R, G, B, A rows), for g6_mock_draw_save_bmp */
} mock_tex;

#define MOCK_DRAW_ITEMS 512u
typedef struct mock_item { uint32_t tex; g6de_quad q; } mock_item;   /* tex 0 = a flat rectangle */
static mock_item g_draw_items[MOCK_DRAW_ITEMS];                      /* this frame's entries, in order */
static uint32_t  g_draw_nitems;

static g6de_engine g_draw;
static int         g_draw_ready;
static char        g_draw_tr[MOCK_DRAW_TR];
static size_t      g_draw_trlen;
static uint64_t    g_draw_frame;
static mock_tex    g_draw_tex[MOCK_DRAW_TEXTS];
static char        g_draw_pending_text[96];   /* set by raster, taken by the next create */
static uint32_t    g_draw_live;               /* textures created and not released */

static void draw_line(const char* fmt, ...) {
    va_list ap;
    int n;
    if (g_draw_trlen + 2 >= sizeof g_draw_tr) return;
    va_start(ap, fmt);
    n = vsnprintf(g_draw_tr + g_draw_trlen, sizeof g_draw_tr - g_draw_trlen - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    g_draw_trlen += (size_t)n < sizeof g_draw_tr - g_draw_trlen - 1 ? (size_t)n : sizeof g_draw_tr - g_draw_trlen - 2;
    g_draw_tr[g_draw_trlen++] = '\n';
    g_draw_tr[g_draw_trlen] = 0;
}

static int mdraw_create(void* u, uint32_t w, uint32_t h, const uint8_t* rgba, uint32_t pitch, void** tex) {
    (void)u;
    for (uint32_t i = 0; i < MOCK_DRAW_TEXTS; ++i) {
        if (g_draw_tex[i].used) continue;
        g_draw_tex[i].px = (uint8_t*)malloc((size_t)w * h * 4);
        if (!g_draw_tex[i].px) return 0;
        for (uint32_t y = 0; y < h; ++y) memcpy(g_draw_tex[i].px + (size_t)y * w * 4, rgba + (size_t)y * pitch, (size_t)w * 4);
        g_draw_tex[i].used = 1;
        g_draw_tex[i].w = w;
        g_draw_tex[i].h = h;
        ui_copy(g_draw_tex[i].text, sizeof g_draw_tex[i].text, g_draw_pending_text);
        g_draw_pending_text[0] = 0;
        *tex = (void*)(uintptr_t)(i + 1);
        ++g_draw_live;
        return 1;
    }
    return 0;
}
static void mdraw_release(void* u, void* tex) {
    const uintptr_t i = (uintptr_t)tex;
    (void)u;
    if (i >= 1 && i <= MOCK_DRAW_TEXTS && g_draw_tex[i - 1].used) {
        g_draw_tex[i - 1].used = 0;
        free(g_draw_tex[i - 1].px);
        g_draw_tex[i - 1].px = NULL;
        --g_draw_live;
    }
}
static int mdraw_queue(void* u, void* tex, const g6de_quad* q) {
    const double w = (double)q->w * 1920.0, h = (double)q->h * 1080.0;
    const double x = (double)q->cx * 1920.0 - w * 0.5, y = (double)q->cy * 1080.0 - h * 0.5;
    const uintptr_t i = (uintptr_t)tex;
    (void)u;
    if (g_draw_nitems < MOCK_DRAW_ITEMS) { g_draw_items[g_draw_nitems].tex = (uint32_t)i; g_draw_items[g_draw_nitems].q = *q; ++g_draw_nitems; }
    if (!tex) {
        draw_line("rect %.1f %.1f %.1f %.1f #%02X%02X%02X%02X", x, y, w, h, q->color.r, q->color.g, q->color.b, q->color.a);
    } else if (i <= MOCK_DRAW_TEXTS && g_draw_tex[i - 1].text[0]) {
        draw_line("text \"%s\" %.1f %.1f %.1f %.1f", g_draw_tex[i - 1].text, x, y, w, h);
    } else {
        char extra[96] = "";
        if (q->u0 != 0.0f || q->v0 != 0.0f || q->u1 != 1.0f || q->v1 != 1.0f)
            snprintf(extra, sizeof extra, " uv %.3f %.3f %.3f %.3f", (double)q->u0, (double)q->v0, (double)q->u1, (double)q->v1);
        if (q->heading_rad != 0.0f) {
            const size_t k = strlen(extra);
            snprintf(extra + k, sizeof extra - k, " rot %.1f", (double)q->heading_rad * 57.29577951308232);
        }
        draw_line("image %u %.1f %.1f %.1f %.1f #%02X%02X%02X%02X%s", (unsigned)i, x, y, w, h, q->color.r, q->color.g,
                  q->color.b, q->color.a, extra);
    }
    return 1;
}
static int mdraw_layer(void* u, int32_t layer) { (void)u; draw_line("layer %d", layer); return 1; }
static int mdraw_raster(void* u, const char* utf8, const g6de_font* f, g6de_rgba c, int measure_only, g6de_bitmap* out) {
    if (!measure_only) ui_copy(g_draw_pending_text, sizeof g_draw_pending_text, utf8);
    return g6tr_raster(u, utf8, f, c, measure_only, out);
}

static void draw_ready(void) {
    g6de_backend be;
    if (g_draw_ready) return;
    g_draw_ready = 1;
    memset(&be, 0, sizeof be);
    be.create = mdraw_create;
    be.release = mdraw_release;
    be.queue = mdraw_queue;
    be.set_layer = mdraw_layer;
    be.raster = mdraw_raster;
    be.raster_free = g6tr_free;
    g6de_init(&g_draw, &be, 0);
    g6de_frame_begin(&g_draw, ++g_draw_frame);
}

/* A new draw frame: at the start of every g6_mock_step. */
static void draw_frame_begin(void) {
    draw_ready();
    g_draw_nitems = 0;
    g_draw_trlen = 0;
    g_draw_tr[0] = 0;
    g6de_frame_begin(&g_draw, ++g_draw_frame);
}

static g6_status draw_gate(void) {
    draw_ready();
    return g_ui_in_frame ? G6_E_NOT_ON_SCRIPT_THREAD : G6_OK;   /* as natives: not from a UI frame callback */
}

static uint32_t G6_CALL d_caps(void) { return G6_DRAW_CAP_RECT | G6_DRAW_CAP_IMAGE | G6_DRAW_CAP_TEXT; }
static g6_status G6_CALL d_screen(g6_draw_screen* out) {
    uint32_t sz;
    if (!out || out->size < sizeof(g6_draw_screen)) return G6_E_INVALID_ARG;
    draw_ready();
    sz = out->size;
    memset(out, 0, sizeof *out);
    out->size = sz;
    out->canvas_w = G6_DRAW_CANVAS_W;
    out->canvas_h = G6_DRAW_CANVAS_H;
    out->pixel_w = g_draw.pixel_w;
    out->pixel_h = g_draw.pixel_h;
    out->items_left = g6de_items_left(&g_draw);
    out->frame = g_draw_frame;
    return G6_OK;
}
static g6_status G6_CALL d_rect(float x, float y, float w, float h, uint32_t rgba) {
    const g6_status s = draw_gate();
    return s != G6_OK ? s : g6de_rect(&g_draw, x, y, w, h, rgba);
}
static g6_status G6_CALL d_text(const char* utf8, float x, float y, uint32_t rgba, const g6_draw_text_style* style) {
    const g6_status s = draw_gate();
    return s != G6_OK ? s : g6de_text(&g_draw, utf8, x, y, rgba, style);
}
static g6_status G6_CALL d_text_size(const char* utf8, const g6_draw_text_style* style, float* w, float* h) {
    draw_ready();
    return g6de_text_size(&g_draw, utf8, style, w, h);
}
static g6_status G6_CALL d_image_create(uint32_t w, uint32_t h, const void* rgba, uint32_t stride, g6_draw_image* out) {
    const g6_status s = draw_gate();
    if (out) *out = 0;
    return s != G6_OK ? s : g6de_image_create(&g_draw, NULL, w, h, rgba, stride, 0, out);
}
static g6_status G6_CALL d_image_destroy(g6_draw_image image) { draw_ready(); return g6de_image_destroy(&g_draw, image); }
static g6_status G6_CALL d_image(g6_draw_image image, float x, float y, float w, float h, uint32_t tint) {
    const g6_status s = draw_gate();
    return s != G6_OK ? s : g6de_image(&g_draw, image, x, y, w, h, tint);
}
static g6_status G6_CALL d_image_ex(g6_draw_image image, const g6_draw_sprite* sprite) {
    const g6_status s = draw_gate();
    return s != G6_OK ? s : g6de_sprite(&g_draw, image, sprite);
}
static g6_status G6_CALL d_set_layer(int32_t layer) {
    const g6_status s = draw_gate();
    if (s != G6_OK) return s;
    if (layer < -1 || layer > 11) return G6_E_INVALID_ARG;
    if (layer >= 0) mdraw_layer(NULL, layer);
    return G6_OK;
}

static const g6_draw_api g_draw_api = {
    sizeof(g6_draw_api), G6_DRAW_ABI_MAJOR, G6_DRAW_ABI_MINOR,
    d_caps, d_screen, d_rect, d_text, d_text_size,
    d_image_create, d_image_destroy, d_image, d_image_ex,
    d_set_layer,
};
static const g6_draw_api* G6_CALL host_draw(void) { draw_ready(); return &g_draw_api; }

G6_EXPORT const char* G6_CALL g6_mock_draw_transcript(void) { return g_draw_tr; }
G6_EXPORT void G6_CALL g6_mock_draw_screen(uint32_t pixel_w, uint32_t pixel_h) { draw_ready(); g6de_set_screen(&g_draw, pixel_w, pixel_h); }
G6_EXPORT uint32_t G6_CALL g6_mock_draw_live_images(void) { return g_draw_live; }
/* A picture of what the draw layer would show for the last frame: the entries composited in order onto a
   1920 x 1080 canvas filled with `background` (0xRRGGBBAA; alpha ignored), straight-alpha blending, images sampled
   nearest; rotation is ignored. Written as a 32-bit top-down BMP. Pass a non-NULL `under` (1920*1080*4 bytes,
   R, G, B, A) to composite over a picture instead (e.g. a game screenshot). */
G6_EXPORT g6_status G6_CALL g6_mock_draw_save_bmp(const char* path, uint32_t background, const uint8_t* under) {
    enum { W = 1920, H = 1080 };
    uint8_t* img;
    FILE* f;
    uint32_t i;
    if (!path) return G6_E_INVALID_ARG;
    img = (uint8_t*)malloc((size_t)W * H * 4);
    if (!img) return G6_E_INTERNAL;
    for (i = 0; i < (uint32_t)(W * H); ++i) {
        if (under) { memcpy(img + i * 4, under + i * 4, 4); continue; }
        img[i * 4 + 0] = (uint8_t)(background >> 24); img[i * 4 + 1] = (uint8_t)(background >> 16);
        img[i * 4 + 2] = (uint8_t)(background >> 8); img[i * 4 + 3] = 255;
    }
    for (i = 0; i < g_draw_nitems; ++i) {
        const mock_item* it = &g_draw_items[i];
        const g6de_quad* q = &it->q;
        const mock_tex* t = (it->tex >= 1 && it->tex <= MOCK_DRAW_TEXTS && g_draw_tex[it->tex - 1].used) ? &g_draw_tex[it->tex - 1] : NULL;
        const double fx0 = ((double)q->cx - (double)q->w * 0.5) * W, fy0 = ((double)q->cy - (double)q->h * 0.5) * H;
        const double fw = (double)q->w * W, fh = (double)q->h * H;
        int x0 = (int)(fx0 + 0.5), y0 = (int)(fy0 + 0.5), x1 = (int)(fx0 + fw + 0.5), y1 = (int)(fy0 + fh + 0.5), x, y;
        if (it->tex && !t) continue;
        if (x1 <= x0 && fw > 0) x1 = x0 + 1;
        if (y1 <= y0 && fh > 0) y1 = y0 + 1;
        for (y = y0 < 0 ? 0 : y0; y < y1 && y < H; ++y) {
            for (x = x0 < 0 ? 0 : x0; x < x1 && x < W; ++x) {
                double r = q->color.r, g = q->color.g, b = q->color.b, a = q->color.a / 255.0;
                uint8_t* d = img + ((size_t)y * W + x) * 4;
                if (t) {
                    const double u = q->u0 + (q->u1 - q->u0) * ((x + 0.5 - fx0) / fw);
                    const double v = q->v0 + (q->v1 - q->v0) * ((y + 0.5 - fy0) / fh);
                    int tx = (int)(u * t->w), ty = (int)(v * t->h);
                    const uint8_t* s;
                    if (tx < 0) tx = 0;
                    if (ty < 0) ty = 0;
                    if (tx >= (int)t->w) tx = (int)t->w - 1;
                    if (ty >= (int)t->h) ty = (int)t->h - 1;
                    s = t->px + ((size_t)ty * t->w + tx) * 4;
                    r = s[0] * r / 255.0; g = s[1] * g / 255.0; b = s[2] * b / 255.0; a = s[3] / 255.0 * a;
                }
                d[0] = (uint8_t)(r * a + d[0] * (1.0 - a) + 0.5);
                d[1] = (uint8_t)(g * a + d[1] * (1.0 - a) + 0.5);
                d[2] = (uint8_t)(b * a + d[2] * (1.0 - a) + 0.5);
            }
        }
    }
    f = mock_fopen(path, "wb");
    if (!f) { free(img); return G6_E_INTERNAL; }
    {
        uint8_t hdr[54];
        const uint32_t data = (uint32_t)W * H * 4, file = 54 + data;
        memset(hdr, 0, sizeof hdr);
        hdr[0] = 'B'; hdr[1] = 'M';
        memcpy(hdr + 2, &file, 4);
        hdr[10] = 54;
        hdr[14] = 40;
        { const int32_t w = W, h = -H; memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4); }
        hdr[26] = 1; hdr[28] = 32;
        memcpy(hdr + 34, &data, 4);
        fwrite(hdr, 1, sizeof hdr, f);
        for (i = 0; i < (uint32_t)(W * H); ++i) {   /* BMP rows are B, G, R, X */
            const uint8_t px[4] = { img[i * 4 + 2], img[i * 4 + 1], img[i * 4 + 0], 255 };
            fwrite(px, 1, 4, f);
        }
    }
    fclose(f);
    free(img);
    return G6_OK;
}

G6_EXPORT void G6_CALL g6_mock_draw_reset(void) {
    draw_ready();
    g6de_shutdown(&g_draw);
    memset(g_draw_tex, 0, sizeof g_draw_tex);
    g_draw_live = 0;
    g_draw_ready = 0;
    g_draw_trlen = 0;
    g_draw_tr[0] = 0;
    draw_ready();
}

/* ------------------------------------------------------------------ UI apps (API 0.10)
 * A fake app registry (sdk/docs/ui_apps.md, "Offline"): sorted ids like the game's, each with the answers the real
 * readers compute (active, running, state, stack depth). The Python twin is gta6mod/ui_apps.py PyUiApps; keep both
 * rule for rule. */
#define MOCK_UI_APPS_MAX 64u
typedef struct mock_ui_app {
    uint32_t app;
    int      active, running;
    uint32_t state;   /* 0 = empty stack (reads answer the app id) */
} mock_ui_app;
static mock_ui_app g_apps[MOCK_UI_APPS_MAX];
static uint32_t    g_apps_n;
static int         g_apps_ready;
static int         g_apps_calls = 1;

static mock_ui_app* app_find(uint32_t app) {
    for (uint32_t i = 0; i < g_apps_n; ++i)
        if (g_apps[i].app == app) return &g_apps[i];
    return NULL;
}
static mock_ui_app* app_insert(uint32_t app) {   /* keeps the array sorted, as the game's registry */
    mock_ui_app* a = app_find(app);
    if (a) return a;
    if (g_apps_n >= MOCK_UI_APPS_MAX) return NULL;
    uint32_t at = 0;
    while (at < g_apps_n && g_apps[at].app < app) ++at;
    memmove(&g_apps[at + 1], &g_apps[at], (g_apps_n - at) * sizeof g_apps[0]);
    memset(&g_apps[at], 0, sizeof g_apps[0]);
    g_apps[at].app = app;
    ++g_apps_n;
    return &g_apps[at];
}
static void apps_ready(void) {
    if (g_apps_ready) return;
    g_apps_ready = 1;
    g_apps_n = 0;
    app_insert(G6_APP_CELLPHONE);
    app_insert(G6_APP_SHOP_MENU);
}
static uint32_t G6_CALL ua_caps(void) {
    return G6_UIAPPS_CAP_READ | (g_apps_calls ? G6_UIAPPS_CAP_LAUNCH | G6_UIAPPS_CAP_CLOSE : 0u);
}
static g6_status G6_CALL ua_read(uint32_t app, g6_ui_app_info* out) {
    uint32_t size;
    const mock_ui_app* a;
    apps_ready();
    if (!out || out->size < sizeof(g6_ui_app_info)) return G6_E_INVALID_ARG;
    size = out->size;
    memset(out, 0, sizeof(g6_ui_app_info));
    out->size = size;
    out->app = app;
    out->bound = 1;
    a = app_find(app);
    if (!a) { out->why = G6_UIWHY_NOT_REGISTERED; return G6_OK; }
    out->registered = 1;
    out->active = (uint8_t)(a->active != 0);
    out->running = (uint8_t)(a->active && a->running);
    out->phase = (uint8_t)(a->active ? 2 : 0);
    out->blocker = (uint16_t)(a->active && !a->running ? 1 : 0);
    out->stack_depth = a->state ? 1u : 0u;
    out->state = a->state ? a->state : app;
    out->why = G6_UIWHY_OK;
    return G6_OK;
}
static int32_t G6_CALL ua_is_active(uint32_t app) {
    g6_ui_app_info i;
    i.size = sizeof i;
    ua_read(app, &i);
    return i.active;
}
static int32_t G6_CALL ua_is_running(uint32_t app) {
    g6_ui_app_info i;
    i.size = sizeof i;
    ua_read(app, &i);
    return i.running;
}
static uint32_t G6_CALL ua_state(uint32_t app) {
    g6_ui_app_info i;
    i.size = sizeof i;
    ua_read(app, &i);
    return i.state;
}
static uint32_t G6_CALL ua_list(uint32_t* out, uint32_t cap) {
    apps_ready();
    for (uint32_t i = 0; i < g_apps_n && i < cap && out; ++i) out[i] = g_apps[i].app;
    return g_apps_n;
}
/* The mock's rule for natives: refused inside a UI frame (the render thread in game). Ticks are not checked, because
   the Luau runner and the Python ctypes backend tick their scripts outside g6_mock_step. */
static g6_status ua_call_gate(void) {
    if (g_ui_in_frame) return G6_E_NOT_ON_SCRIPT_THREAD;
    if (!g_apps_calls) return G6_E_NOT_IMPLEMENTED;
    return G6_OK;
}
static g6_status G6_CALL ua_launch(uint32_t app, uint32_t entry_point, int32_t* result) {
    char msg[96];
    mock_ui_app* a;
    g6_status st;
    apps_ready();
    if (result) *result = 0;
    st = ua_call_gate();
    if (st != G6_OK) return st;
    a = app_find(app);
    if (!a) return G6_E_NOT_FOUND;
    a->active = 1;
    a->running = 1;
    a->state = entry_point;
    snprintf(msg, sizeof msg, "ui_apps: launch 0x%08X entry 0x%08X", app, entry_point);
    host_log(G6_LOG_INFO, "mock-ui-apps", msg);
    return G6_OK;
}
static g6_status G6_CALL ua_close(uint32_t app, int32_t flag) {
    char msg[64];
    mock_ui_app* a;
    g6_status st;
    apps_ready();
    st = ua_call_gate();
    if (st != G6_OK) return st;
    if (flag != 0) return G6_E_NOT_IMPLEMENTED;   /* the runtime's gate: the flag's meaning is unknown */
    a = app_find(app);
    if (!a) return G6_E_NOT_FOUND;
    a->active = 0;
    a->running = 0;
    a->state = 0;
    snprintf(msg, sizeof msg, "ui_apps: close 0x%08X", app);
    host_log(G6_LOG_INFO, "mock-ui-apps", msg);
    return G6_OK;
}
static const g6_ui_apps_api g_ui_apps_api = {
    sizeof(g6_ui_apps_api), G6_UI_APPS_ABI_MAJOR, G6_UI_APPS_ABI_MINOR,
    ua_caps, ua_is_active, ua_is_running, ua_state, ua_read, ua_list, ua_launch, ua_close,
};
static const g6_ui_apps_api* G6_CALL host_ui_apps(void) { apps_ready(); return &g_ui_apps_api; }

G6_EXPORT g6_status G6_CALL g6_mock_ui_app_set(uint32_t app, int32_t active, int32_t running, uint32_t state) {
    mock_ui_app* a;
    apps_ready();
    if (app == 0) return G6_E_INVALID_ARG;
    a = app_insert(app);
    if (!a) return G6_E_INVALID_ARG;
    a->active = active != 0;
    a->running = active != 0 && running != 0;
    a->state = state == app ? 0u : state;
    return G6_OK;
}
G6_EXPORT g6_status G6_CALL g6_mock_ui_app_remove(uint32_t app) {
    mock_ui_app* a;
    apps_ready();
    a = app_find(app);
    if (!a) return G6_E_NOT_FOUND;
    memmove(a, a + 1, (size_t)(&g_apps[g_apps_n] - (a + 1)) * sizeof g_apps[0]);
    --g_apps_n;
    return G6_OK;
}
G6_EXPORT void G6_CALL g6_mock_ui_apps_calls(int32_t on) { apps_ready(); g_apps_calls = on != 0; }
G6_EXPORT void G6_CALL g6_mock_ui_apps_reset(void) {
    g_apps_ready = 0;
    g_apps_calls = 1;
    apps_ready();
}

/* API 0.8 settings. The implementation is C++ (runtime/src/settings_core.cpp): a mock built with G6_MOCK_SETTINGS
   links it through runtime/src/mock_settings.cpp and serves real settings.json files; change events run at the
   start of g6_mock_step. Built without it (this file alone, as plain C), g6_settings_get() is NULL and plugins
   must treat settings as optional. */
#if defined(G6_MOCK_SETTINGS)
const g6_settings_api* g6_mock_settings_table(void);
unsigned g6_mock_settings_dispatch(void);
void g6_mock_settings_log(int level, const char* message) {
    host_log(level <= 0 ? G6_LOG_DEBUG : level == 1 ? G6_LOG_INFO : level == 2 ? G6_LOG_WARN : G6_LOG_ERROR, "settings",
             message ? message : "");
}
static const g6_settings_api* G6_CALL host_settings(void) { return g6_mock_settings_table(); }
#else
static const g6_settings_api* G6_CALL host_settings(void) { return NULL; }
#endif

/* ------------------------------------------------------------ mock inventory (API 0.9, sdk/docs/inventory.md "Mock")
 * A fake player inventory with balances and a few owned cars, so money and garage code runs offline. Rules:
 *   - inventories: 0xC0000001 (the local player: G6_INV_LOCAL_PLAYER resolves to it) and 0xC0000002 (another
 *     character); any other id is G6_E_NOT_FOUND, as the runtime refuses the game lookup's fallback.
 *   - starting balances (local): cash 1500, stash 250, 545AA73A 10000, the rest 0 -> total 11750; 0xC0000002: cash 320.
 *     A 0xD0 id added with g6_mock_inventory_set_balance is "special" (total = cash), as in the game.
 *   - from_ped: the mock world's player ped (handle lo 0x100) -> 0xC0000001; other non-zero handles -> NOT_FOUND.
 *   - owned cars (local): vehicle ids 101 (not in an estate) and 102 (estate 0x1001, car slot 0x2001); item ids and
 *     GUIDs are MOCK values (0x4D4F434B "MOCK" + n), never game data. vehicle_id_of answers the decorator set with
 *     g6_mock_inventory_decorate (0 otherwise).
 *   - can_store: G6_E_INVALID_ARG for handle 0; otherwise the answer set with g6_mock_inventory_store_answer
 *     (default: can = 1, reason 0).
 *   - thread: refused inside a UI frame (G6_E_NOT_ON_SCRIPT_THREAD), like a native. The game runtime is stricter: script
 *     tick only.
 *   - g6_mock_inventory_enable(0): every call but status() answers G6_E_NOT_IMPLEMENTED (status says why). */
#define MOCK_INV_MAX 8
#define MOCK_INV_CARS 16
#define MOCK_INV_DECOR 16
#define MOCK_INV_LOCAL 0xC0000001u
#define MOCK_INV_PLAYER_PED 0x100u
typedef struct { uint32_t id; int64_t cash, stash, s545aa73a, s3cc9bcdc, s060676cb, other; uint32_t other_slot; } mock_inv;
typedef struct { uint64_t lo; uint32_t vehicle_id; } mock_decor;
static mock_inv g_inv[MOCK_INV_MAX];
static g6_owned_vehicle g_inv_cars[MOCK_INV_CARS];
static uint32_t g_inv_ncars;
static mock_decor g_inv_decor[MOCK_INV_DECOR];
static int g_inv_ready, g_inv_enabled = 1, g_inv_can = 1, g_inv_reason;
static uint64_t g_inv_calls;

static void inv_add_car(uint32_t n, uint32_t vehicle_id, uint32_t estate, uint32_t car_slot) {
    g6_owned_vehicle* c;
    if (g_inv_ncars >= MOCK_INV_CARS) return;
    c = &g_inv_cars[g_inv_ncars++];
    memset(c, 0, sizeof *c);
    c->guid_lo = 0x4D4F434B00000000ull | n;
    c->guid_hi = 0x4755494400000000ull | n;   /* "GUID" */
    c->item_id = 0x4D4F434Bu + n;
    c->slot = 0x6b5ed08cu;                     /* the container the iterator walks (garage report 2.4) */
    c->vehicle_id = vehicle_id;
    c->estate_id = estate;
    c->car_slot = car_slot;
    c->flags = G6_OWNED_ITEM_ID | G6_OWNED_COMPONENT;
}

G6_EXPORT void G6_CALL g6_mock_inventory_reset(void) {
    memset(g_inv, 0, sizeof g_inv);
    memset(g_inv_decor, 0, sizeof g_inv_decor);
    g_inv_ncars = 0;
    g_inv[0].id = MOCK_INV_LOCAL;
    g_inv[0].cash = 1500;
    g_inv[0].stash = 250;
    g_inv[0].s545aa73a = 10000;
    g_inv[1].id = 0xC0000002u;
    g_inv[1].cash = 320;
    inv_add_car(1, 101, 0, 0);
    inv_add_car(2, 102, 0x1001, 0x2001);
    g_inv_enabled = 1;
    g_inv_can = 1;
    g_inv_reason = 0;
    g_inv_calls = 0;
    g_inv_ready = 1;
}
static void inv_ready(void) { if (!g_inv_ready) g6_mock_inventory_reset(); }

static mock_inv* inv_find(uint32_t id, int create) {
    uint32_t i;
    if (id == G6_INV_LOCAL_PLAYER) id = MOCK_INV_LOCAL;
    for (i = 0; i < MOCK_INV_MAX; ++i)
        if (g_inv[i].id == id) return &g_inv[i];
    if (!create || id == 0) return NULL;
    for (i = 0; i < MOCK_INV_MAX; ++i)
        if (g_inv[i].id == 0) { memset(&g_inv[i], 0, sizeof g_inv[i]); g_inv[i].id = id; return &g_inv[i]; }
    return NULL;
}
static int64_t* inv_slot(mock_inv* v, uint32_t slot) {
    switch (slot) {
    case G6_SLOT_CASH: return &v->cash;
    case G6_SLOT_STASH: return &v->stash;
    case G6_SLOT_UNNAMED_545AA73A: return &v->s545aa73a;
    case G6_SLOT_UNNAMED_3CC9BCDC: return &v->s3cc9bcdc;
    case G6_SLOT_UNNAMED_060676CB: return &v->s060676cb;
    default: return NULL;
    }
}
static int64_t inv_count(mock_inv* v, uint32_t slot) {
    const int64_t* p = inv_slot(v, slot);
    return p ? *p : (v->other_slot == slot ? v->other : 0);
}
static int64_t inv_total(const mock_inv* v) {   /* the game's adds wrap at 64 bits (+0xb7caa0) */
    if ((v->id >> 24) == 0xD0u) return v->cash;
    return (int64_t)((uint64_t)v->stash + (uint64_t)v->cash + (uint64_t)v->s545aa73a + (uint64_t)v->s3cc9bcdc +
                     (uint64_t)v->s060676cb);
}

static g6_status inv_gate(void) {
    inv_ready();
    if (g_ui_in_frame) return G6_E_NOT_ON_SCRIPT_THREAD;
    if (!g_inv_enabled) return G6_E_NOT_IMPLEMENTED;
    ++g_inv_calls;
    return G6_OK;
}

static g6_status G6_CALL inv_status(g6_inventory_status* out) {
    uint32_t size;
    inv_ready();
    if (!out || out->size < sizeof(g6_inventory_status)) return G6_E_INVALID_ARG;
    size = out->size;
    memset(out, 0, sizeof *out);
    out->size = size;
    out->available = g_inv_enabled ? 1u : 0u;
    out->money_ok = out->garage_ok = out->natives_ok = 1;
    out->calls = g_inv_calls;
    snprintf(out->reason, sizeof out->reason, "%s",
             g_inv_enabled ? "available (mock inventory)" : "disabled: [inventory] enable=0 (mock: g6_mock_inventory_enable(0))");
    return G6_OK;
}
static g6_status G6_CALL inv_local_player(uint32_t* out_id) {
    g6_status s = inv_gate();
    if (s != G6_OK) return s;
    if (!out_id) return G6_E_INVALID_ARG;
    *out_id = MOCK_INV_LOCAL;
    return G6_OK;
}
static g6_status G6_CALL inv_from_ped(const g6_entity* ped, uint32_t* out_id) {
    g6_status s = inv_gate();
    if (s != G6_OK) return s;
    if (!ped || !out_id) return G6_E_INVALID_ARG;
    *out_id = 0;
    if (ped->lo != MOCK_INV_PLAYER_PED) return G6_E_NOT_FOUND;
    *out_id = MOCK_INV_LOCAL;
    return G6_OK;
}
static g6_status G6_CALL inv_from_id(uint32_t id) {
    g6_status s = inv_gate();
    if (s != G6_OK) return s;
    return inv_find(id, 0) ? G6_OK : G6_E_NOT_FOUND;
}
static g6_status G6_CALL inv_money_get(uint32_t id, uint32_t slot, int64_t* out) {
    mock_inv* v;
    g6_status s = inv_gate();
    if (s != G6_OK) return s;
    if (!out) return G6_E_INVALID_ARG;
    *out = 0;
    if (!(v = inv_find(id, 0))) return G6_E_NOT_FOUND;
    *out = inv_count(v, slot);
    return G6_OK;
}
static g6_status G6_CALL inv_money_read(uint32_t id, g6_money* out) {
    mock_inv* v;
    uint32_t size;
    g6_status s = inv_gate();
    if (s != G6_OK) return s;
    if (!out || out->size < sizeof(g6_money)) return G6_E_INVALID_ARG;
    size = out->size;
    memset(out, 0, sizeof *out);
    out->size = size;
    if (!(v = inv_find(id, 0))) return G6_E_NOT_FOUND;
    out->inventory_id = v->id;
    out->special = (v->id >> 24) == 0xD0u ? 1 : 0;
    out->cash = v->cash;
    out->stash = v->stash;
    out->unnamed_545aa73a = v->s545aa73a;
    out->unnamed_3cc9bcdc = v->s3cc9bcdc;
    out->unnamed_060676cb = v->s060676cb;
    out->total = inv_total(v);
    return G6_OK;
}
static g6_status G6_CALL inv_owned(g6_owned_vehicle* out, uint32_t cap, uint32_t* found) {
    uint32_t i;
    g6_status s = inv_gate();
    if (s != G6_OK) return s;
    if (!found || (cap && !out)) return G6_E_INVALID_ARG;
    for (i = 0; i < g_inv_ncars && i < cap; ++i) out[i] = g_inv_cars[i];
    *found = g_inv_ncars;
    return G6_OK;
}
static uint32_t inv_decor_of(uint64_t lo) {
    uint32_t i;
    for (i = 0; i < MOCK_INV_DECOR; ++i)
        if (g_inv_decor[i].lo == lo && lo) return g_inv_decor[i].vehicle_id;
    return 0;
}
static g6_status G6_CALL inv_vehicle_id_of(const g6_entity* vehicle, uint32_t* out) {
    g6_status s = inv_gate();
    if (s != G6_OK) return s;
    if (!vehicle || !out) return G6_E_INVALID_ARG;
    *out = 0;
    if (!vehicle->lo) return G6_E_NOT_FOUND;
    *out = inv_decor_of(vehicle->lo);
    return G6_OK;
}
static g6_status G6_CALL inv_record_of(const g6_entity* vehicle, g6_owned_vehicle* out) {
    uint32_t i, vid;
    g6_status s = inv_gate();
    if (s != G6_OK) return s;
    if (!vehicle || !out) return G6_E_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (!vehicle->lo) return G6_E_NOT_FOUND;
    vid = inv_decor_of(vehicle->lo);
    if (!vid) return G6_E_NOT_FOUND;
    for (i = 0; i < g_inv_ncars; ++i)
        if (g_inv_cars[i].vehicle_id == vid) { *out = g_inv_cars[i]; return G6_OK; }
    return G6_E_NOT_FOUND;
}
static g6_status G6_CALL inv_can_store(const g6_entity* vehicle, uint32_t estate, uint32_t flag, int32_t* can, int32_t* reason) {
    g6_status s = inv_gate();
    (void)estate;
    if (s != G6_OK) return s;
    if (!vehicle || !can || !reason || flag > 1 || !vehicle->lo) return G6_E_INVALID_ARG;
    *can = g_inv_can;
    *reason = g_inv_reason;
    return G6_OK;
}
static const g6_inventory_api g_inventory_api = {
    sizeof(g6_inventory_api), G6_INVENTORY_ABI_MAJOR, G6_INVENTORY_ABI_MINOR,
    inv_status, inv_local_player, inv_from_ped, inv_from_id, inv_money_get, inv_money_read,
    inv_owned, inv_vehicle_id_of, inv_record_of, inv_can_store,
};
static const g6_inventory_api* G6_CALL host_inventory(void) { inv_ready(); return &g_inventory_api; }

/* Scenario controls. set_balance creates the inventory when missing; a slot outside the five balance slots is kept
   as one extra slot per inventory (money_get answers it, the total ignores it). */
G6_EXPORT g6_status G6_CALL g6_mock_inventory_set_balance(uint32_t id, uint32_t slot, int64_t value) {
    mock_inv* v;
    int64_t* p;
    inv_ready();
    if (!(v = inv_find(id, 1))) return G6_E_INVALID_ARG;
    if ((p = inv_slot(v, slot)) != NULL) *p = value;
    else { v->other_slot = slot; v->other = value; }
    return G6_OK;
}
G6_EXPORT void G6_CALL g6_mock_inventory_clear_cars(void) { inv_ready(); g_inv_ncars = 0; }
G6_EXPORT g6_status G6_CALL g6_mock_inventory_add_car(uint32_t vehicle_id, uint32_t estate, uint32_t car_slot) {
    inv_ready();
    if (g_inv_ncars >= MOCK_INV_CARS || vehicle_id == 0) return G6_E_INVALID_ARG;
    inv_add_car(g_inv_ncars + 1, vehicle_id, estate, car_slot);
    return G6_OK;
}
G6_EXPORT g6_status G6_CALL g6_mock_inventory_decorate(uint64_t vehicle_lo, uint32_t vehicle_id) {
    uint32_t i;
    inv_ready();
    if (!vehicle_lo) return G6_E_INVALID_ARG;
    for (i = 0; i < MOCK_INV_DECOR; ++i)
        if (g_inv_decor[i].lo == vehicle_lo) { g_inv_decor[i].vehicle_id = vehicle_id; return G6_OK; }
    for (i = 0; i < MOCK_INV_DECOR; ++i)
        if (!g_inv_decor[i].lo) { g_inv_decor[i].lo = vehicle_lo; g_inv_decor[i].vehicle_id = vehicle_id; return G6_OK; }
    return G6_E_INTERNAL;
}
G6_EXPORT void G6_CALL g6_mock_inventory_store_answer(int32_t can, int32_t reason) {
    inv_ready();
    g_inv_can = can != 0;
    g_inv_reason = reason;
}
G6_EXPORT void G6_CALL g6_mock_inventory_enable(int32_t on) { inv_ready(); g_inv_enabled = on != 0; }

static const g6_host_api g_api = {
    sizeof(g6_host_api), G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR,
    host_get_build_info, host_log,
    host_native_resolve, host_native_invoke, host_native_invoke_hash,
    host_script_register, host_script_unregister, host_script_wait,
    host_anchor_address, host_vfs_add_overlay,
    host_game_time_ms,
    host_ui,
    host_input,
    host_vehicle_state,
    host_drivetrain,
    host_draw,
    host_settings,
    host_inventory,
    host_ui_apps,
};

G6_EXPORT int32_t G6_CALL g6_mock_ui_frame(void) {
    if (g_ui_in_frame || g_in_tick) return -1;
    g_ui_trlen = 0;
    g_ui_tr[0] = 0;
    int32_t ran = 0;
    g6_ui_frame fr;
    memset(&fr, 0, sizeof fr);
    fr.size = sizeof fr;
    fr.menu_open = g_ui_menu_open ? 1u : 0u;
    fr.display_w = 1920.f;
    fr.display_h = 1080.f;
    fr.delta_s = 1.f / 60.f;
    fr.frame = g_ui_frame_no++;
    g_ui_in_frame = 1;
    for (uint32_t i = 0; i < MOCK_UI_MAX_FRAMES; ++i) {
        if (!g_ui[i].used || (!g_ui_menu_open && !(g_ui[i].desc.flags & G6_UI_FRAME_ALWAYS))) continue;
        const g6_ui_frame_desc d = g_ui[i].desc;   /* the callback may unregister itself */
        g_ui_depth = g_ui_windows = g_ui_trees = g_ui_bars = g_ui_tabs = 0;
        g_ui_clips = 0;
        ui_line("frame %s", d.name);
        ++g_ui_depth;
        d.draw(&fr, d.user);
        ++ran;
        if (g_ui_clips) {
            char msg[160];
            snprintf(msg, sizeof msg, "ui frame '%s' left %d clip rect(s) pushed", d.name, g_ui_clips);
            g_ui_depth = 1;
            ui_line("error: %s", msg);
            ++g_ui_errors;
            host_log(G6_LOG_ERROR, "mock-ui", msg);
            g_ui_clips = 0;
        }
        if (g_ui_windows || g_ui_trees || g_ui_bars || g_ui_tabs) {
            char msg[200];
            snprintf(msg, sizeof msg, "ui frame '%s' left %d window(s), %d tree node(s), %d tab bar(s), %d tab item(s) open",
                     d.name, g_ui_windows, g_ui_trees, g_ui_bars, g_ui_tabs);
            g_ui_depth = 1;
            ui_line("error: %s", msg);
            ++g_ui_errors;
            host_log(G6_LOG_ERROR, "mock-ui", msg);
        }
    }
    g_ui_depth = 0;
    g_ui_in_frame = 0;
    return ran;
}

G6_EXPORT const char* G6_CALL g6_mock_ui_transcript(void) { return g_ui_tr; }

static g6_status ui_queue(int set, const char* label, const char* value) {
    if (!label || !*label || strlen(label) >= MOCK_UI_LABEL || (value && strlen(value) >= 256)) return G6_E_INVALID_ARG;
    if (g_ui_nq >= MOCK_UI_MAX_ACTIONS) return G6_E_INTERNAL;
    mock_ui_action* a = &g_ui_q[g_ui_nq++];
    a->set = set;
    ui_copy(a->label, sizeof a->label, label);
    ui_copy(a->value, sizeof a->value, value ? value : "");
    return G6_OK;
}
G6_EXPORT g6_status G6_CALL g6_mock_ui_click(const char* label) { return ui_queue(0, label, NULL); }
G6_EXPORT g6_status G6_CALL g6_mock_ui_set(const char* label, const char* value) {
    return value ? ui_queue(1, label, value) : G6_E_INVALID_ARG;
}
G6_EXPORT void G6_CALL g6_mock_ui_set_menu_open(int32_t open) { g_ui_menu_open = open != 0; }
G6_EXPORT int32_t G6_CALL g6_mock_ui_pending(void) { return (int32_t)g_ui_nq; }
G6_EXPORT int32_t G6_CALL g6_mock_ui_errors(void) { return g_ui_errors; }
G6_EXPORT int32_t G6_CALL g6_mock_ui_registered(void) {
    int32_t n = 0;
    for (uint32_t i = 0; i < MOCK_UI_MAX_FRAMES; ++i) n += g_ui[i].used ? 1 : 0;
    return n;
}

/* ---------------------------------------------------------- DLL exports */
G6_EXPORT const g6_host_api* G6_CALL g6_get_host_api(void) { return &g_api; }

G6_EXPORT const char* G6_CALL g6_status_str(g6_status s) {
    switch (s) {
    case G6_OK: return "ok";
    case G6_E_INVALID_ARG: return "invalid argument";
    case G6_E_UNKNOWN_NATIVE: return "unknown native";
    case G6_E_UNVERIFIED_NATIVE: return "unverified native";
    case G6_E_TOO_MANY_ARGS: return "too many arguments";
    case G6_E_NOT_ON_SCRIPT_THREAD: return "not on script thread";
    case G6_E_UNSUPPORTED_BUILD: return "unsupported game build";
    case G6_E_ONLINE_SESSION: return "online session (refused)";
    case G6_E_NOT_IMPLEMENTED: return "not implemented";
    case G6_E_NO_SUCH_ANCHOR: return "no such anchor";
    case G6_E_NOT_FOUND: return "not found";
    case G6_E_BAD_DATA: return "bad data";
    case G6_E_IO: return "file read or write failed";
    default: return "internal error";
    }
}

G6_EXPORT g6_status G6_CALL g6_mock_register_native(uint64_t hash, g6_mock_native_fn fn, void* user) {
    if (hash == 0 || !fn) return G6_E_INVALID_ARG;
    mock_native* n = find_slot(hash, 1);
    if (!n) return G6_E_INTERNAL;
    if (n->hash == 0) { n->hash = hash; ++g_native_count; }
    n->fn = fn;
    n->user = user;
    return G6_OK;
}

G6_EXPORT g6_status G6_CALL g6_mock_step(uint32_t elapsed_ms) {
    if (g_in_tick) return G6_E_INVALID_ARG;
    g_in_tick = 1;
    draw_frame_begin();   /* a new draw frame: transcript cleared, budget reset, unused images released */
#if defined(G6_MOCK_SETTINGS)
    g6_mock_settings_dispatch();   /* settings change events, before the tick's scripts */
#endif
    for (uint32_t i = 0; i < MOCK_MAX_SCRIPTS; ++i)
        if (g_scripts[i].used) g_scripts[i].desc.tick(g_scripts[i].desc.user);
    input_end_tick();
    vs_ready();
    g6vs_step(&g_vs, g_clock_ms, elapsed_ms);   /* the mock car's physics after the tick's scripts */
    g_clock_ms += elapsed_ms;
    g_in_tick = 0;
    return G6_OK;
}

/* Built-in fake GET_GAME_TIMER so the DLL is useful with zero setup. */
static void G6_CALL mock_get_game_timer(g6_native_call* c, void* user) { (void)user; c->ret[0] = g_clock_ms; }

#if defined(_WIN32)
#include <windows.h>
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) g6_mock_register_native(0x9CD27B0045628463ull, mock_get_game_timer, NULL);
    return TRUE;
}
#endif
