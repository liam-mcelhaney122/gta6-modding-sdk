/*
 * gta6mod.h — stable C ABI of the GTA VI modding runtime.
 *
 * This header is the contract between three layers:
 *
 *   platform   : loader + hooks inside a host process (future: PC build, or a
 *                VIctory-style host). Implemented per platform. NOT in this repo yet.
 *   bindings   : per-game-build data generated from re-db (native hashes,
 *                handler RVAs, anchors). Swapped on every title update.
 *   public API : THIS FILE. Must stay binary-compatible across game builds,
 *                so plugins (C/C++, Luau, Python) keep working after updates.
 *
 * Rules
 *  - Plain C, no STL, no exceptions across the boundary.
 *  - Every struct that can grow starts with `uint32_t size` and callers set it.
 *  - The host exposes a function table (g6_host_api); plugins never link
 *    against runtime symbols directly, so a plugin built today loads on a newer
 *    runtime as long as G6_API_VERSION_MAJOR matches.
 *  - Natives are addressed by their 64-bit hash. The runtime resolves a hash to
 *    a handler through the GAME'S OWN resolver (see research/01: YimMenuV2 /
 *    RedHook2 approach) or through re-db handler RVAs. Plugins never see RVAs.
 *  - Single-player only. The runtime refuses to initialise in an online
 *    session (G6_E_ONLINE_SESSION).
 *
 * Status: scaffold. Only the offline "mock" backend (runtime/src/mock_backend.c)
 * implements this today. Native hashes in the generated bindings are
 * UNVERIFIED for GTA VI until re-db marks them verified.
 */
#ifndef GTA6MOD_H
#define GTA6MOD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G6_API_VERSION_MAJOR 0
#define G6_API_VERSION_MINOR 10 /* 0.2: optional g6_plugin_stop export; 0.3: g6_host_api.ui (UI layer);
                                   0.4: g6_native_call.string_slots / text_slots (script objects);
                                   0.5: g6_host_api.input (mod input: raw pads/keys, named actions, claims);
                                   0.6: g6_host_api.vehicle_state and .drivetrain (player vehicle state,
                                        drivetrain reads and targets);
                                   0.7: g6_host_api.draw (boxes, text and images drawn by the game);
                                   0.8: g6_host_api.settings (mod settings, sdk/docs/mod_package.md) and
                                        status codes 10-12;
                                   0.9: g6_host_api.inventory (read-only money and owned cars,
                                        sdk/docs/inventory.md);
                                   0.10: g6_host_api.ui_apps (the game's UI apps: phone open, screen, launch,
                                        close; sdk/docs/ui_apps.md) */

#if defined(_WIN32)
#  define G6_CALL __cdecl
#  if defined(G6_BUILDING_RUNTIME)
#    define G6_EXPORT __declspec(dllexport)
#  else
#    define G6_EXPORT __declspec(dllimport)
#  endif
#else
#  define G6_CALL
#  define G6_EXPORT __attribute__((visibility("default")))
#endif

/* ------------------------------------------------------------------------- */
/* Status codes                                                              */
/* ------------------------------------------------------------------------- */
typedef enum g6_status {
    G6_OK                    = 0,
    G6_E_INVALID_ARG         = 1,
    G6_E_UNKNOWN_NATIVE      = 2,  /* hash not present in this game build      */
    G6_E_UNVERIFIED_NATIVE   = 3,  /* hash known only as an unverified guess   */
    G6_E_TOO_MANY_ARGS       = 4,
    G6_E_NOT_ON_SCRIPT_THREAD= 5,  /* natives must run on the game script thread */
    G6_E_UNSUPPORTED_BUILD   = 6,  /* exe hash not in the address manifest     */
    G6_E_ONLINE_SESSION      = 7,  /* refused: online session detected         */
    G6_E_NOT_IMPLEMENTED     = 8,
    G6_E_NO_SUCH_ANCHOR      = 9,
    G6_E_NOT_FOUND           = 10, /* API 0.8: no such package, settings file or key */
    G6_E_BAD_DATA            = 11, /* API 0.8: a file failed its format check (the log says why) */
    G6_E_IO                  = 12, /* API 0.8: a file could not be read or written */
    G6_E_INTERNAL            = 100
} g6_status;

/* ------------------------------------------------------------------------- */
/* Native calls                                                              */
/* ------------------------------------------------------------------------- */
#define G6_MAX_NATIVE_ARGS 32
#define G6_MAX_NATIVE_RETS 4   /* entity and Vector3 returns use 2 slots (16 bytes) */

/*
 * One native invocation, in 8-byte slots (GTA VI ctx ABI; findings/phase5/23_handle_abi.md).
 * Encoding rules (see g6_arg_* helpers):
 *   int/BOOL/Hash/Player  : sign- or zero-extended into one slot
 *   float                 : IEEE-754 bits in the low 32 bits, upper 32 zero
 *   const char*           : pointer value (caller keeps the string alive)
 *   script String   ('S') : a const char* (UTF-8, NUL-terminated, or NULL) in the slot and the slot's bit
 *                           set in string_slots; the runtime passes the native a script String object
 *                           holding a copy of the text (gta6mod/script_objects.h, G-120)
 *   script text     ('T') : the same with text_slots: the native gets a script text object
 *   Entity/Ped/Vehicle/Object/Pickup/PersChar
 *                         : 16-byte opaque handle (g6_entity), TWO slots (lo, hi)
 *   ScenarioPoint  ('h')  : 16-byte opaque non-entity handle (g6_handle16), TWO
 *                           slots (lo, hi); returned in ret[0..1]
 *   Vector3 param  ('w')  : one packed 16-byte vector {x,y,z,w}, TWO slots:
 *                           x | y<<32 in the first, z in the low half of the
 *                           second (g6_arg_vec3_lo/hi, g6_arg_vec3_packed).
 *                           Measured per native: 254 float triples in 204
 *                           natives are read this way; TASK_GOTO_ENTITY_OFFSET
 *                           reads three float slots, so the signature, not a
 *                           global rule, decides ('v' = three float slots).
 *   Vector3 return        : one packed 16-byte vector {x,y,z,w} in ret[0..1]
 *   entity return         : 16-byte handle in ret[0..1]
 *   pointer out-params    : pointer value; Vector3* out-params point at a
 *                           16-byte-ALIGNED g6_vec3_packed (the game stores
 *                           it with vmovaps, which faults when misaligned),
 *                           entity out-params at a g6_entity
 * Evidence: findings/phase5/23_handle_abi.md (correction 2026-11-25).
 */
typedef struct g6_native_call {
    uint32_t size;                          /* = sizeof(g6_native_call) */
    uint32_t argc;
    uint64_t args[G6_MAX_NATIVE_ARGS];
    uint64_t ret[G6_MAX_NATIVE_RETS];
    /* API 0.4. Bit i set: args[i] holds a const char* (UTF-8, NUL-terminated) that the runtime replaces with a
     * script object for this call only, and restores afterwards; NULL stays a null object.
     *   string_slots: a script String ('S'); text_slots: a script text object ('T').
     * The runtime keeps one immutable object per distinct text for the session (as the game keeps a string
     * literal for its program's lifetime), so a native that stores the pointer keeps a valid object.
     * Callers built against API < 0.4 pass size == G6_NATIVE_CALL_V3_SIZE: both masks then count as 0. A runtime
     * that cannot build the objects for this game build returns G6_E_NO_SUCH_ANCHOR (the anchors behind them,
     * script.string.* and script.text.*, did not resolve or check out) without calling the native. */
    uint32_t string_slots;
    uint32_t text_slots;
} g6_native_call;
#define G6_NATIVE_CALL_V3_SIZE ((uint32_t)offsetof(g6_native_call, string_slots))

typedef struct g6_vec3 { float x, y, z; } g6_vec3;

#if defined(__cplusplus)
#  define G6_ALIGNAS(n) alignas(n)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#  define G6_ALIGNAS(n) _Alignas(n)
#elif defined(_MSC_VER)
#  define G6_ALIGNAS(n) __declspec(align(n))
#else
#  define G6_ALIGNAS(n) __attribute__((aligned(n)))
#endif
/* In-game Vec3V: what a Vector3* out-param receives (one 16-byte aligned store; w is unspecified). */
typedef struct g6_vec3_packed { G6_ALIGNAS(16) float x; float y, z, w; } g6_vec3_packed;
/* GTA VI script entity handle: a 128-bit opaque key (lo == 0 means "no entity").
   Pass back exactly what a native returned; do not construct or do arithmetic on it. */
typedef struct g6_entity { uint64_t lo, hi; } g6_entity;
/* GTA VI 16-byte opaque handle that is NOT an entity (signature code 'h'; today: ScenarioPoint, whose lo is the
   key of the game's scenario-point map). Same rules as g6_entity: pass back exactly what a native returned; the
   game may not read hi, but it is carried so the value round-trips unchanged (G-099,
   tools/phase5/natives_param_types.py). */
typedef struct g6_handle16 { uint64_t lo, hi; } g6_handle16;
/* GTA V scrVector layout (each component padded to 8 bytes). NOT the GTA VI layout: no GTA VI native
   was found to use it; Vector3* out-params take a g6_vec3_packed. Kept for source compatibility only. */
typedef struct g6_vec3_slots { float x; uint32_t _px; float y; uint32_t _py; float z; uint32_t _pz; } g6_vec3_slots;

/* Opaque resolved-native handle: resolve once, invoke many times. */
typedef struct g6_native_handle_s* g6_native_handle;

/* ------------------------------------------------------------------------- */
/* Scripts                                                                   */
/* ------------------------------------------------------------------------- */
typedef void (G6_CALL *g6_script_tick_fn)(void* user);

typedef struct g6_script_desc {
    uint32_t          size;                 /* = sizeof(g6_script_desc) */
    const char*       name;                 /* UTF-8, unique per plugin  */
    g6_script_tick_fn tick;                 /* called on the script thread every frame */
    void*             user;
} g6_script_desc;

typedef uint32_t g6_script_id;

/* ------------------------------------------------------------------------- */
/* Logging                                                                   */
/* ------------------------------------------------------------------------- */
typedef enum g6_log_level { G6_LOG_DEBUG = 0, G6_LOG_INFO = 1, G6_LOG_WARN = 2, G6_LOG_ERROR = 3 } g6_log_level;

/* ------------------------------------------------------------------------- */
/* Build information                                                         */
/* ------------------------------------------------------------------------- */
typedef struct g6_build_info {
    uint32_t    size;                       /* = sizeof(g6_build_info) */
    const char* game_version;               /* e.g. "1.0.2.1"          */
    const char* platform;                   /* "mock", "xbox-scarlett-host", "pc" */
    uint8_t     exe_sha256[32];
    uint32_t    natives_known;              /* hashes the bindings layer knows */
    uint32_t    natives_verified;           /* of those, verified for this build */
} g6_build_info;

/* ------------------------------------------------------------------------- */
/* UI layer (Dear ImGui overlay on the host's swap chain)                   */
/* ------------------------------------------------------------------------- */
/*
 * One C ABI for every language (C/C++ plugins, the Luau host, Python). Get the table with
 * g6_ui_get(host_api). Model:
 *   - A mod registers a frame callback (frame_register). The overlay calls it once per presented
 *     frame, on the host's RENDER thread, inside an ImGui frame, while the menu is shown
 *     (toggle key, default Insert) or always with G6_UI_FRAME_ALWAYS (HUD; no input then).
 *   - Widget functions are valid only inside a frame callback. Anywhere else they do nothing and
 *     return 0. They follow ImGui's rules: call end() after every begin(); tree_pop() only when
 *     tree_node() returned 1; end_tab_bar()/end_tab_item() only when their begin returned 1. An
 *     unbalanced callback is repaired by the overlay (ImGui error recovery) and logged.
 *   - Natives cannot be called from a frame callback (not the script thread: G6_E_NOT_ON_SCRIPT_THREAD).
 *     Keep state in variables the script tick reads, or hand work to the next tick.
 *   - A frame callback must not block on, or SendMessage to, the game window: the overlay holds its
 *     lock, and the window's message handler waits for it while the menu has input.
 * Off by default: the in-game runtime loads the overlay only with [ui] overlay=1 and [runtime]
 * mode=full; otherwise frame_register returns G6_E_NOT_IMPLEMENTED. Mods' callbacks are skipped
 * while the single-player guard is closed (like native calls).
 */
#define G6_UI_ABI_MAJOR 1
#define G6_UI_ABI_MINOR 1   /* 1.1: g6_ui_api.draw, the HUD drawing table (g6_ui_draw_get) */
/* The Dear ImGui release the overlay is built with (sdk/third_party/imgui/G6_VENDOR.txt). A plugin that
   draws with ImGui directly (gta6mod/ui_imgui.hpp) must be built with exactly this version. */
#define G6_UI_IMGUI_VERSION     "1.91.9b"
#define G6_UI_IMGUI_VERSION_NUM 19191

typedef uint32_t g6_ui_id;

typedef struct g6_ui_frame {
    uint32_t size;          /* = sizeof(g6_ui_frame) */
    uint32_t menu_open;     /* 1 while the menu is shown and has the mouse and keyboard */
    float    display_w;     /* back buffer size in pixels (ImGui's DisplaySize) */
    float    display_h;
    float    delta_s;       /* seconds since the previous overlay frame */
    uint32_t _pad;
    uint64_t frame;         /* overlay frame counter */
} g6_ui_frame;

typedef void (G6_CALL *g6_ui_frame_fn)(const g6_ui_frame* frame, void* user);

#define G6_UI_FRAME_ALWAYS 0x1u    /* also while the menu is hidden (HUD); the overlay gives it no input then */

typedef struct g6_ui_frame_desc {
    uint32_t       size;    /* = sizeof(g6_ui_frame_desc) */
    uint32_t       flags;   /* G6_UI_FRAME_* */
    const char*    name;    /* UTF-8, for the log; copied */
    g6_ui_frame_fn draw;
    void*          user;
} g6_ui_frame_desc;

/* begin() window flags: stable values, translated to ImGui's by the implementation. */
#define G6_UI_WINDOW_NO_TITLE_BAR  0x01u
#define G6_UI_WINDOW_NO_RESIZE     0x02u
#define G6_UI_WINDOW_NO_MOVE       0x04u
#define G6_UI_WINDOW_NO_COLLAPSE   0x08u
#define G6_UI_WINDOW_AUTO_RESIZE   0x10u
#define G6_UI_WINDOW_NO_BACKGROUND 0x20u
#define G6_UI_WINDOW_NO_INPUTS     0x40u
/* color_edit flags */
#define G6_UI_COLOR_NO_ALPHA       0x01u
/* set_next_window_pos / set_next_window_size condition */
#define G6_UI_COND_ALWAYS          0u
#define G6_UI_COND_FIRST_USE       1u

/* For plugins that use ImGui directly: the overlay's context and allocator, plus what
   IMGUI_CHECKVERSION() compares. gta6mod/ui_imgui.hpp checks these before ImGui::SetCurrentContext. */
typedef struct g6_ui_imgui_info {
    uint32_t    size;              /* = sizeof(g6_ui_imgui_info), set by the caller */
    uint32_t    version_num;       /* IMGUI_VERSION_NUM of the overlay */
    const char* version;           /* IMGUI_VERSION of the overlay */
    uint32_t    sizeof_io, sizeof_style, sizeof_vec2, sizeof_vec4, sizeof_draw_vert, sizeof_draw_idx;
    void*       context;           /* ImGuiContext*; NULL while the overlay has no context */
    void*       (*alloc_fn)(size_t size, void* user);   /* ImGuiMemAllocFunc */
    void        (*free_fn)(void* ptr, void* user);      /* ImGuiMemFreeFunc */
    void*       alloc_user;
} g6_ui_imgui_info;

/* ---- HUD drawing (UI ABI 1.1) ------------------------------------------------------------------------- */
/*
 * Shapes and text drawn straight into the overlay's ImGui draw lists: gauges, meters, markers, HUD text.
 * Contract: sdk/docs/ui_draw.md. Get the table with g6_ui_draw_get(ui); NULL on a runtime with UI ABI 1.0
 * (the widgets of g6_ui_api still work there).
 *   - Coordinates: back-buffer pixels (g6_ui_frame.display_w x display_h), origin top-left, x right, y down.
 *   - Angles: radians. 0 points right (+x, 3 o'clock); a growing angle turns CLOCKWISE on screen (y is down),
 *     so pi/2 points down and -pi/2 up. An arc from a0 to a1 is drawn clockwise when a1 > a0.
 *   - Colors: packed RGBA bytes, G6_UI_RGBA(r, g, b, a): r in bits 0-7, g 8-15, b 16-23, a 24-31
 *     (ImGui's IM_COL32 order). Alpha 255 is opaque.
 *   - Layers: every frame callback starts on G6_UI_LAYER_BACKGROUND (under all ImGui windows, over the game);
 *     set_layer(G6_UI_LAYER_FOREGROUND) draws over the windows. The layer resets for each callback.
 *   - Draw calls are valid only inside a frame callback (render thread). Anywhere else they draw nothing,
 *     return 0 and the overlay logs it once. text_size and viewport work on any thread.
 *   - Draw calls return 1 when drawn, 0 when not: outside a frame, bad input, or over the budget. Bad input is
 *     a non-finite number, |coordinate| > G6_UI_DRAW_MAX_COORD, a radius, thickness, rounding, text size,
 *     segment count, point count or text length out of range, NULL pointers, or an unknown layer/align/flag
 *     bit. The overlay logs the first rejection of each frame callback.
 *   - Budget per plugin and frame: G6_UI_DRAW_MAX_VERTICES vertices and G6_UI_DRAW_MAX_CALLS draw calls; a call
 *     that starts under the budget completes, later calls of that frame draw nothing (logged once per plugin).
 *   - Clip rects: push_clip_rect intersects with the current clip of the current layer; pop the same number
 *     in the same callback (at most G6_UI_DRAW_MAX_CLIP_DEPTH deep). What a callback leaves pushed is popped
 *     by the overlay and logged.
 *   - Text uses the overlay's font (Dear ImGui's default bitmap font, 13 px): sizes other than its base size
 *     are scaled, so very large text looks soft.
 */
#define G6_UI_RGBA(r, g, b, a) ((uint32_t)(uint8_t)(r) | ((uint32_t)(uint8_t)(g) << 8) | \
                                ((uint32_t)(uint8_t)(b) << 16) | ((uint32_t)(uint8_t)(a) << 24))

#define G6_UI_LAYER_BACKGROUND 0u   /* under every ImGui window (the default of each callback) */
#define G6_UI_LAYER_FOREGROUND 1u   /* over every ImGui window */

/* text align: one horizontal value | one vertical value; (x, y) is the anchor point of the text block */
#define G6_UI_ALIGN_LEFT   0x0u
#define G6_UI_ALIGN_CENTER 0x1u
#define G6_UI_ALIGN_RIGHT  0x2u
#define G6_UI_ALIGN_TOP    0x0u
#define G6_UI_ALIGN_MIDDLE 0x4u
#define G6_UI_ALIGN_BOTTOM 0x8u

#define G6_UI_POLYLINE_CLOSED 0x1u  /* polyline: join the last point to the first */

#define G6_UI_DRAW_MAX_COORD      1.0e6f   /* |x|, |y|, radius, rounding */
#define G6_UI_DRAW_MAX_THICKNESS  256.0f   /* line thickness in pixels, > 0 */
#define G6_UI_DRAW_MAX_TEXT_SIZE  512.0f   /* text size in pixels (0 = the overlay's font size) */
#define G6_UI_DRAW_MAX_ANGLE      1.0e4f   /* |a0|, |a1| in radians; an arc spans at most 2*pi */
#define G6_UI_DRAW_MAX_POINTS     4096     /* polyline / convex polygon points */
#define G6_UI_DRAW_MAX_SEGMENTS   512      /* circle / arc / ring segments (0 = automatic) */
#define G6_UI_DRAW_MAX_TEXT_BYTES 4096     /* UTF-8 bytes of one text call */
#define G6_UI_DRAW_MAX_CLIP_DEPTH 32
#define G6_UI_DRAW_MAX_VERTICES   65536    /* per plugin per frame */
#define G6_UI_DRAW_MAX_CALLS      16384    /* per plugin per frame */

typedef struct g6_ui_vec2 {
    float x, y;
} g6_ui_vec2;

typedef struct g6_ui_viewport {
    uint32_t size;          /* = sizeof(g6_ui_viewport), set by the caller */
    float    display_w;     /* back buffer size in pixels (the drawing space) */
    float    display_h;
    float    dpi_scale;     /* the game window's DPI / 96 (1 at 100 %); 1 when unknown */
    float    font_size;     /* the overlay font's size in pixels (text size 0 draws at this size) */
    uint32_t _pad;
    uint64_t frame;         /* overlay frame these values belong to */
} g6_ui_viewport;

typedef struct g6_ui_draw_api {
    uint32_t size;          /* = sizeof(g6_ui_draw_api) of the runtime; later versions only append */
    uint16_t abi_major;     /* G6_UI_ABI_MAJOR */
    uint16_t abi_minor;     /* G6_UI_ABI_MINOR of the runtime (>= 1) */

    /* any thread. G6_OK; G6_E_NOT_IMPLEMENTED while no frame has been drawn yet (sizes are 0 then). */
    g6_status (G6_CALL *viewport)(g6_ui_viewport* out);
    /* any thread. Width and height of `text` drawn at `size_px` (0 = font size); several lines when it has '\n'.
       G6_OK; G6_E_NOT_IMPLEMENTED before the overlay built its font (first drawn frame; *w = *h = 0);
       G6_E_INVALID_ARG for bad input. */
    g6_status (G6_CALL *text_size)(float size_px, const char* text, float* out_w, float* out_h);

    /* frame callbacks only. All return 1 = drawn, 0 = not drawn (see above). */
    int32_t (G6_CALL *set_layer)(uint32_t layer);                 /* G6_UI_LAYER_*; 0 for an unknown layer */
    int32_t (G6_CALL *push_clip_rect)(float x0, float y0, float x1, float y1);
    int32_t (G6_CALL *pop_clip_rect)(void);                       /* 0 when nothing of this callback is pushed */
    int32_t (G6_CALL *line)(float x0, float y0, float x1, float y1, uint32_t rgba, float thickness);
    int32_t (G6_CALL *polyline)(const g6_ui_vec2* points, int32_t count, uint32_t rgba, float thickness,
                                uint32_t flags /* G6_UI_POLYLINE_CLOSED */);           /* count >= 2 */
    int32_t (G6_CALL *convex_poly_filled)(const g6_ui_vec2* points, int32_t count, uint32_t rgba);  /* count >= 3,
                                                                    convex (a concave outline fills wrongly) */
    int32_t (G6_CALL *circle)(float cx, float cy, float radius, uint32_t rgba, int32_t segments, float thickness);
    int32_t (G6_CALL *circle_filled)(float cx, float cy, float radius, uint32_t rgba, int32_t segments);
    /* the circle line from angle a0 to a1 (|a1 - a0| above 2*pi draws the full circle) */
    int32_t (G6_CALL *arc)(float cx, float cy, float radius, float a0, float a1, uint32_t rgba, int32_t segments,
                           float thickness);
    /* the filled ring sector between radius r_inner (>= 0; 0 = a pie slice) and r_outer (> r_inner), a0 to a1 */
    int32_t (G6_CALL *ring_filled)(float cx, float cy, float r_inner, float r_outer, float a0, float a1, uint32_t rgba,
                                   int32_t segments);
    int32_t (G6_CALL *rect)(float x0, float y0, float x1, float y1, uint32_t rgba, float rounding, float thickness);
    int32_t (G6_CALL *rect_filled)(float x0, float y0, float x1, float y1, uint32_t rgba, float rounding);
    /* UTF-8 `text` at anchor (x, y), `size_px` (0 = font size), align G6_UI_ALIGN_* (each line aligned on its own) */
    int32_t (G6_CALL *text)(float x, float y, float size_px, uint32_t rgba, uint32_t align, const char* text);
} g6_ui_draw_api;

typedef struct g6_ui_api {
    uint32_t size;                  /* = sizeof(g6_ui_api) */
    uint16_t abi_major;             /* G6_UI_ABI_MAJOR */
    uint16_t abi_minor;

    /* registration: any thread. unregister waits for a frame in progress (except from inside a callback). */
    g6_status (G6_CALL *frame_register)(const g6_ui_frame_desc* desc, g6_ui_id* out);
    g6_status (G6_CALL *frame_unregister)(g6_ui_id id);
    g6_status (G6_CALL *imgui_info)(g6_ui_imgui_info* out);

    /* widgets: only inside a frame callback. Strings are UTF-8; "label##id" works as in ImGui. */
    int32_t (G6_CALL *begin)(const char* title, int32_t* open /* may be NULL; set to 0 by the close button */,
                             uint32_t window_flags);              /* 1 = draw the contents; call end() always */
    void    (G6_CALL *end)(void);
    void    (G6_CALL *set_next_window_pos)(float x, float y, uint32_t cond);
    void    (G6_CALL *set_next_window_size)(float w, float h, uint32_t cond);
    void    (G6_CALL *text)(const char* text);
    void    (G6_CALL *text_colored)(float r, float g, float b, float a, const char* text);
    int32_t (G6_CALL *button)(const char* label);                 /* 1 = clicked this frame */
    int32_t (G6_CALL *checkbox)(const char* label, int32_t* value);   /* 1 = *value changed */
    int32_t (G6_CALL *slider_int)(const char* label, int32_t* value, int32_t min, int32_t max);
    int32_t (G6_CALL *slider_float)(const char* label, float* value, float min, float max,
                                    const char* format /* NULL = "%.3f" */);
    int32_t (G6_CALL *input_text)(const char* label, char* buf, size_t cap);  /* 1 = edited; buf stays NUL-terminated */
    int32_t (G6_CALL *combo)(const char* label, int32_t* current, const char* const* items, int32_t count);
    void    (G6_CALL *separator)(void);
    void    (G6_CALL *same_line)(void);
    int32_t (G6_CALL *tree_node)(const char* label);              /* 1 = open: call tree_pop() */
    void    (G6_CALL *tree_pop)(void);
    int32_t (G6_CALL *begin_tab_bar)(const char* id);             /* 1 = call end_tab_bar() */
    void    (G6_CALL *end_tab_bar)(void);
    int32_t (G6_CALL *begin_tab_item)(const char* label);         /* 1 = selected: call end_tab_item() */
    void    (G6_CALL *end_tab_item)(void);
    int32_t (G6_CALL *color_edit)(const char* label, float rgba[4], uint32_t flags);  /* 1 = changed */
    /* scale_min >= scale_max: automatic scale. width/height 0: automatic size. */
    void    (G6_CALL *plot_lines)(const char* label, const float* values, int32_t count, const char* overlay,
                                  float scale_min, float scale_max, float width, float height);

    /* UI ABI 1.1: the HUD drawing table, or NULL. Read it through g6_ui_draw_get, which checks `size` first,
       so a plugin built with this header keeps its widgets on a 1.0 runtime (it gets no drawing there). */
    const g6_ui_draw_api* (G6_CALL *draw)(void);
} g6_ui_api;

/* The size of a UI ABI 1.0 table: what g6_ui_get requires. Fields added later are checked where they are read. */
#define G6_UI_API_SIZE_1_0 offsetof(g6_ui_api, draw)
/* The size of a UI ABI 1.1 drawing table: what g6_ui_draw_get requires. */
#define G6_UI_DRAW_API_SIZE_1_1 (offsetof(g6_ui_draw_api, text) + sizeof(void*))

/* The drawing table of a UI table (from g6_ui_get), or NULL when the runtime predates UI ABI 1.1 or has none. */
static inline const g6_ui_draw_api* g6_ui_draw_get(const g6_ui_api* ui) {
    const g6_ui_draw_api* d;
    if (!ui || ui->size < offsetof(g6_ui_api, draw) + sizeof(ui->draw) || !ui->draw) return NULL;
    d = ui->draw();
    if (!d || d->abi_major != G6_UI_ABI_MAJOR || d->size < G6_UI_DRAW_API_SIZE_1_1) return NULL;
    return d;
}

/* ------------------------------------------------------------------------- */
/* Input layer (API 0.5): mod-defined inputs from the host's pads and keys   */
/* ------------------------------------------------------------------------- */
/*
 * Get the table with g6_input_get(host_api). Contract: sdk/docs/input.md. Model:
 *   - Once per script tick, before any plugin script runs, the runtime takes ONE snapshot of the host's
 *     pads (XInput slots 0-3, at most one XInput query per connected slot per tick) and of the keys that some
 *     binding or key_down query uses, and computes every action's state from it. Every query in that tick
 *     (every plugin, every language) sees the same frame.
 *   - A mod registers named actions ("mt.shift_up") with default bindings in text form
 *     ("PAD_RB, KEY_PGUP", "PAD_LB+PAD_A", "PAD_LT>0.30"); gta6mod_input.ini next to the runtime overrides
 *     them (rebinding without recompiling).
 *   - While the game window is not in the foreground, while the UI overlay's menu has input, and while the
 *     runtime stops, the input is gated: the raw state reads as released and every pressed action reports
 *     just_released once, then stays released.
 *   - claim_set: while a claim is active, the action's bound inputs should not reach the game; inject_set: a mod
 *     adds pad input the game sees. Both need the host's shared input page (LarpCity with LARP_TRAINER=1, layout
 *     in docs/larp_input_page_v2.md); caps() says what is available. The runtime is the page's only mod-side
 *     writer: it combines every mod's claims and injections once per tick, after the plugin scripts ran.
 * Queries are valid on the script thread (inside a tick); elsewhere they return G6_E_NOT_ON_SCRIPT_THREAD.
 * Default bindings chosen by a mod are that mod's choice, not game facts: the game's own default button for
 * each of its actions is unknown (gap G-096).
 */
#define G6_INPUT_ABI_MAJOR 1
#define G6_INPUT_ABI_MINOR 2   /* 1.1: modal_set / modal_held (input modal for menus); 1.2: host_keymap_set / _held */
#define G6_INPUT_MAX_PADS  4
#define G6_INPUT_MAX_MODALS 8   /* owners holding the input modal at once */
#define G6_INPUT_MAX_KEYMAP_HOLDS 8   /* ABI 1.2: owners holding the host keymap off at once */

/* Pad buttons (g6_pad_state.buttons): XInput's wButtons bit values. */
#define G6_PAD_UP     0x0001u
#define G6_PAD_DOWN   0x0002u
#define G6_PAD_LEFT   0x0004u
#define G6_PAD_RIGHT  0x0008u
#define G6_PAD_START  0x0010u   /* Menu */
#define G6_PAD_BACK   0x0020u   /* View */
#define G6_PAD_LS     0x0040u   /* left stick click */
#define G6_PAD_RS     0x0080u   /* right stick click */
#define G6_PAD_LB     0x0100u
#define G6_PAD_RB     0x0200u
#define G6_PAD_A      0x1000u
#define G6_PAD_B      0x2000u
#define G6_PAD_X      0x4000u
#define G6_PAD_Y      0x8000u

/* Pad slots for pad_state: 0..3 are XInput slots; G6_PAD_ANY merges every source (buttons OR-ed, each axis the
   value of largest magnitude), including the host page's merged pad, which also covers SDL and PlayStation HID
   pads that XInput does not see (docs/input.md). */
#define G6_PAD_ANY    0xFFFFFFFFu

typedef struct g6_pad_state {
    uint32_t size;          /* = sizeof(g6_pad_state), set by the caller */
    uint32_t connected;     /* 1 = a pad is in this slot */
    uint32_t buttons;       /* G6_PAD_* */
    uint32_t sequence;      /* changes when the reading changes (XInput dwPacketNumber; mock: a counter) */
    float    lt, rt;        /* triggers 0..1 */
    float    lx, ly, rx, ry;/* sticks -1..1, right and up positive, raw (no dead zone) */
} g6_pad_state;

#define G6_INPUT_DIGITAL 0u
#define G6_INPUT_ANALOG  1u

typedef uint32_t g6_input_action;   /* 0 = none */

typedef struct g6_input_action_desc {
    uint32_t    size;       /* = sizeof(g6_input_action_desc) */
    uint32_t    kind;       /* G6_INPUT_DIGITAL (value 0 or 1) or G6_INPUT_ANALOG (value 0..1) */
    const char* name;       /* [a-z0-9_.-]{1,63}, unique per process, e.g. "mt.shift_up"; copied */
    const char* bindings;   /* default bindings, docs/input.md grammar; "" = unbound; copied */
    const char* label;      /* for the ini comment; may be NULL; copied */
} g6_input_action_desc;

typedef struct g6_input_action_state {
    uint32_t size;          /* = sizeof(g6_input_action_state), set by the caller */
    uint32_t pressed;       /* 1 while held */
    uint32_t just_pressed;  /* 1 on the tick the press began */
    uint32_t just_released; /* 1 on the tick it ended (also when the input gate closed) */
    float    value;         /* digital: 0/1; analog: the bound axis 0..1 (1 for a bound button or key) */
    uint32_t claimed;       /* 1 while a claim on it is active */
    uint64_t held_ms;       /* pressed: game ms since the press began; just_released: length of that press */
    uint64_t frame;         /* input frame of the snapshot (one per script tick) */
} g6_input_action_state;

/* g6_input_frame.gate bits: why the input is gated (0 = live). */
#define G6_INPUT_GATE_UNFOCUSED 0x1u   /* the game window is not the foreground window */
#define G6_INPUT_GATE_MENU      0x2u   /* the UI overlay's menu is shown and has the input */
#define G6_INPUT_GATE_STOPPED   0x4u   /* the runtime is stopping */
#define G6_INPUT_GATE_MODAL     0x8u   /* ABI 1.1: some owner holds the input modal (modal_set); reported by frame_info
                                          only: actions of other owners read released, raw reads stay live */

typedef struct g6_input_frame {
    uint32_t size;          /* = sizeof(g6_input_frame), set by the caller */
    uint32_t gate;          /* G6_INPUT_GATE_* */
    uint32_t pads;          /* bit n = XInput slot n connected */
    uint32_t sources;       /* G6_INPUT_SOURCE_* in use */
    uint64_t frame;
    uint64_t time_ms;       /* game ms of the snapshot */
} g6_input_frame;

#define G6_INPUT_SOURCE_XINPUT   0x1u   /* XInput loaded */
#define G6_INPUT_SOURCE_KEYBOARD 0x2u
#define G6_INPUT_SOURCE_PAGE     0x4u   /* LarpCity's shared input page v2: its merged pad and its key set */
#define G6_INPUT_SOURCE_MOCK     0x8u

/* caps(): what claims and injection do on this runtime. 0 = claiming and injection unavailable. */
#define G6_INPUT_CAP_CLAIM_PAGE    0x1u  /* the host page holds claimed pad buttons, triggers and keys back from the game */
#define G6_INPUT_CAP_CLAIM_DISABLE 0x2u  /* [claim_actions] lists game actions to DISABLE_CONTROL_ACTION (empty by default) */
#define G6_INPUT_CAP_INJECT        0x4u  /* inject_set reaches the game (host page) */
#define G6_INPUT_CAP_HOST_KEYMAP   0x8u  /* ABI 1.2: host_keymap_set reaches the host (page extension 2): its own key-to-pad
                                           mapping steps aside while held */
#define G6_INPUT_CAP_KEY_TAPS      0x10u /* a key pressed and released between two snapshots reads down for one input frame
                                           (page extension 2 keys_pressed); without it such a tap is lost */

typedef struct g6_input_api {
    uint32_t size;          /* = sizeof(g6_input_api) */
    uint16_t abi_major;     /* G6_INPUT_ABI_MAJOR */
    uint16_t abi_minor;

    /* raw state of this tick's snapshot */
    g6_status (G6_CALL *frame_info)(g6_input_frame* out);
    g6_status (G6_CALL *pad_state)(uint32_t slot, g6_pad_state* out);   /* slot 0..3 or G6_PAD_ANY */
    int32_t   (G6_CALL *key_down)(uint32_t vk);   /* 1 = down; a key first asked about joins the snapshot from the next
                                                     tick on (this call reads it once directly) */

    /* actions: register/find/unregister/rebind on any thread; state on the script thread */
    g6_status (G6_CALL *action_register)(const g6_input_action_desc* desc, g6_input_action* out);
    g6_status (G6_CALL *action_find)(const char* name, g6_input_action* out);
    g6_status (G6_CALL *action_unregister)(g6_input_action a);
    g6_status (G6_CALL *action_state)(g6_input_action a, g6_input_action_state* out);
    /* the bindings in force, canonical text; G6_E_INVALID_ARG when cap is too small */
    g6_status (G6_CALL *action_bindings)(g6_input_action a, char* buf, size_t cap);
    /* NULL = back to the defaults. A text that does not parse changes nothing (G6_E_INVALID_ARG). Not saved
       until config_save. */
    g6_status (G6_CALL *action_rebind)(g6_input_action a, const char* bindings);

    /* gta6mod_input.ini next to the runtime (mock: the path given to g6_mock_input_config) */
    g6_status (G6_CALL *config_load)(void);
    g6_status (G6_CALL *config_save)(void);

    /* claims: active stays until changed or the action is unregistered (with its plugin). A claimed input that is
       still held when its claim ends stays held back until it is released, so the game never sees a fresh press. */
    g6_status (G6_CALL *claim_set)(g6_input_action a, int32_t active);
    uint32_t  (G6_CALL *caps)(void);   /* G6_INPUT_CAP_* */

    /* injection: `source` names the injector ([a-z0-9_.-]{1,63}, e.g. the mod's name); `state` (size, buttons
       G6_PAD_*, lt/rt 0..1, sticks -1..1; connected and sequence ignored; 0 = no value) lasts for this tick and the
       next, so a mod renews it every tick; NULL ends it now. Script thread. Every source is combined: buttons
       OR-ed, each axis the value of largest magnitude; the host merges that into pad slot 0 the way LarpCity
       merges its keyboard stand-in pad. G6_E_NOT_IMPLEMENTED without G6_INPUT_CAP_INJECT. */
    g6_status (G6_CALL *inject_set)(const char* source, const g6_pad_state* state);

    /* ABI 1.1: the input modal (sdk/docs/input.md, "Modal"). A menu that is not the UI overlay holds it while it is
       open. `owner` is an action namespace, [a-z0-9_.-]{1,63}: the actions named `owner` or `owner.<anything>` belong
       to it (Mod("modmenu") registers "modmenu.up", ...). While at least one owner holds the modal, from the next
       input frame on:
         - every action that belongs to no holder reads released (just_released once, then idle; a press still held
           when the modal ends needs a new press), as under the overlay gate;
         - those actions' claims are suspended (an input still down stays held back until it is let go) and
           injections whose `source` belongs to no holder are not sent;
         - the holders' own actions, claims and injections work as before; frame_info reports G6_INPUT_GATE_MODAL;
           raw reads (pad_state, key_down) are not gated (they have no owner).
       active 1 takes the modal for `owner` (again: no change), 0 gives it back (not held: no change). Any thread.
       A plugin's modals end when it unloads, and all of them at runtime stop. G6_E_INVALID_ARG for a bad owner;
       G6_E_INTERNAL when G6_INPUT_MAX_MODALS other owners hold it. Read the fields through g6_input_has_modal. */
    g6_status (G6_CALL *modal_set)(const char* owner, int32_t active);
    /* owner NULL: how many owners hold the modal (0 = none); otherwise 1 when that owner holds it, else 0 */
    int32_t   (G6_CALL *modal_held)(const char* owner);

    /* ABI 1.2: the host keymap (sdk/docs/input.md, "Host keymap"). A mod that turns keys into pad input itself (the
       keyboard mod) asks the host to stop doing the same: while at least one owner ([a-z0-9_.-]{1,63}) holds it, the
       runtime sets HOST_KEYMAP_OFF on the host page (docs/larp_input_page_v2.md, extension 2) under the claim
       heartbeat, and LarpCity builds its keyboard stand-in pad without keyboard keys (the mouse, its hotkeys, its
       overlay and the title's own keyboard device stay as they are). The hold is not an action claim: the input modal
       does not suspend it, and it stays while the overlay menu has the input (the title then gets no keyboard pad);
       it is not written while the window is unfocused or the runtime stops (the host maps keys again within 1 s of
       the last heartbeat). active 1 takes it for `owner` (again: no change), 0 gives it back. Any thread. A plugin's
       holds end when it unloads, all of them at runtime stop. G6_E_INVALID_ARG for a bad owner, G6_E_INTERNAL when
       G6_INPUT_MAX_KEYMAP_HOLDS other owners hold it. Works without the page too (nothing is written then): check
       caps() & G6_INPUT_CAP_HOST_KEYMAP before injecting keys, or the host maps them a second time. Read the fields
       through g6_input_has_host_keymap. */
    g6_status (G6_CALL *host_keymap_set)(const char* owner, int32_t active);
    /* owner NULL: how many owners hold it (0 = none); otherwise 1 when that owner holds it, else 0 */
    int32_t   (G6_CALL *host_keymap_held)(const char* owner);
} g6_input_api;

/* The size of an input ABI 1.0 table: what g6_input_get requires. */
#define G6_INPUT_API_SIZE_1_0 offsetof(g6_input_api, modal_set)
/* The size of an input ABI 1.1 table. */
#define G6_INPUT_API_SIZE_1_1 offsetof(g6_input_api, host_keymap_set)
/* 1 when the table has the modal calls (input ABI 1.1). */
static inline int g6_input_has_modal(const g6_input_api* in) {
    return in && in->size >= offsetof(g6_input_api, modal_held) + sizeof(void*) && in->modal_set && in->modal_held;
}
/* 1 when the table has the host keymap calls (input ABI 1.2). */
static inline int g6_input_has_host_keymap(const g6_input_api* in) {
    return in && in->size >= offsetof(g6_input_api, host_keymap_held) + sizeof(void*) && in->host_keymap_set &&
           in->host_keymap_held;
}

/* ------------------------------------------------------------------------- */
/* Vehicle state (API 0.6): is the player driving, which vehicle, in play    */
/* ------------------------------------------------------------------------- */
/*
 * Get the table with g6_vehicle_state_get(host_api). Reference: sdk/docs/vehicle.md (offsets and evidence:
 * findings/vehicle/05). Every function: any thread, no natives, no locks, no allocation, never faults (the runtime's
 * reads are SEH-guarded). The answers are a snapshot of memory the game thread is writing: one read() can straddle a
 * game frame, so expect a frame or two of PASSENGER / on foot while getting in or out. On a build the runtime does
 * not support (or before identity accepted the build) every call answers none / 0 / false and why = UNBOUND.
 */
#define G6_VEHICLE_ABI_MAJOR 1
#define G6_VEHICLE_ABI_MINOR 0

typedef enum g6_vehicle_seat {
    G6_SEAT_NONE = 0,            /* on foot, not in play, unknown, or the runtime does not support this build */
    G6_SEAT_DRIVER = 1,
    G6_SEAT_AIRCRAFT_PILOT = 2,  /* driver seat of a plane (vehicle type 1) or a helicopter (type 5) */
    G6_SEAT_PASSENGER = 3
} g6_vehicle_seat;

/* g6_vehicle_state.why: why the answer is what it is (stable numbers; sdk/docs/vehicle.md) */
#define G6_VWHY_OK             0
#define G6_VWHY_UNBOUND        1   /* readers not bound: unsupported build, or the runtime refused the image */
#define G6_VWHY_FRONTEND       2   /* front-end flag (its gate is off on 1.0.2.1) */
#define G6_VWHY_GAME_PAUSED    3
#define G6_VWHY_SECOND_PAUSE   4
#define G6_VWHY_PAUSE_TOKENS   5
#define G6_VWHY_MAP_OPEN       6   /* nothing reports the map yet */
#define G6_VWHY_NO_PLAYER      7   /* local player pointer 0 (front end, loading) */
#define G6_VWHY_BAD_PLAYER     8
#define G6_VWHY_ON_FOOT        9
#define G6_VWHY_BAD_ECS        10
#define G6_VWHY_BAD_VEHICLE    11
#define G6_VWHY_DRIVER_UNKNOWN 12  /* in a vehicle, but the seat could not be read: seat answers NONE */

typedef struct g6_vehicle_state {
    uint32_t size;               /* = sizeof(g6_vehicle_state), set by the caller */
    uint8_t  bound;              /* 1 = the runtime recognised the build and the readers are active */
    uint8_t  in_play;
    uint8_t  aircraft;
    uint8_t  cinematic;          /* a cinematic or non-gameplay camera is in charge */
    int32_t  seat;               /* g6_vehicle_seat */
    int32_t  why;                /* G6_VWHY_* */
    uint32_t vehicle_type;       /* model info vehicle type; 0xffffffff = not read */
    uint64_t vehicle;            /* opaque id of the vehicle the player is in (any seat, also while paused); 0 = none.
                                    Compare it from tick to tick; never dereference it. */
} g6_vehicle_state;

typedef struct g6_vehicle_state_api {
    uint32_t size;               /* = sizeof(g6_vehicle_state_api) */
    uint16_t abi_major;          /* G6_VEHICLE_ABI_MAJOR */
    uint16_t abi_minor;

    int32_t   (G6_CALL *in_play)(void);                     /* 1 = in play */
    int32_t   (G6_CALL *seat)(void);                        /* g6_vehicle_seat */
    uint64_t  (G6_CALL *player_vehicle)(void);              /* 0 = on foot or unknown; independent of pause */
    int32_t   (G6_CALL *vehicle_is_aircraft)(uint64_t vehicle);
    int32_t   (G6_CALL *cinematic_camera_active)(void);     /* 0 when not in play */
    /* everything above in one pass; G6_E_INVALID_ARG when out is NULL or out->size < sizeof(g6_vehicle_state) */
    g6_status (G6_CALL *read)(g6_vehicle_state* out);
} g6_vehicle_state_api;

/* ------------------------------------------------------------------------- */
/* Drivetrain (API 0.6): reads and per-vehicle targets                       */
/* ------------------------------------------------------------------------- */
/*
 * Get the table with g6_drivetrain_get(host_api). Reference: sdk/docs/vehicle.md and sdk/docs/drivetrain_abi.md.
 * A mod never runs on the physics thread: it READS the drivetrain and sets TARGETS from its script tick; the runtime's
 * own hooks apply them on every physics substep. Each target lapses on its own lapse_ms (default 250 ms) after its
 * last refresh, and the physics side then puts back what it changed (clutch mode, gear limits), so a dead mod hands
 * the car back to the game. Refresh every tick while a target should hold (the Python and Luau script layers do it).
 *   - vehicle: G6_DT_PLAYER_VEHICLE (0) = the vehicle the player drives. Other values are script handles; the 1.0.2.1
 *     runtime has no handle resolver yet and refuses them (G6_E_INVALID_ARG).
 *   - Reads and targets need the player in the DRIVER seat of a vehicle that is not an aircraft, in play.
 *   - The runtime ships with [drivetrain] enable=0 in gta6mod_runtime.ini until the first live check: then every
 *     call returns G6_E_NOT_IMPLEMENTED and status() says why (available = 0, reason).
 *   - Gear numbers: -1 reverse, 1..N forward, 0 never (neutral = clutch target 0 with the gear left in place). A new
 *     gear engages in a friction-clutch mode only while the engagement is EXACTLY 0 (or the game's auto clutch opens
 *     it): a mod that pins a new gear opens its clutch target fully for the shift, or drops the clutch target.
 *   - Units: engine speed rad/s (RPM = rad/s x 9.549296), clutch 0 open .. 1 closed, throttle -1..1, seconds.
 * Any thread as far as the runtime is concerned; the script thread is recommended. Nothing here was checked in the
 * game yet (sdk/docs/drivetrain_abi.md, "Live checks").
 */
#define G6_DRIVETRAIN_ABI_MAJOR 1
#define G6_DRIVETRAIN_ABI_MINOR 0
#define G6_DT_PLAYER_VEHICLE 0
#define G6_DT_MAX_RATIOS 16

/* target bits (g6_dt_targets.set / .clear, g6_dt_reading.live_targets) */
#define G6_DT_GEAR          0x01u  /* pin the gear; blocks the instant upshift */
#define G6_DT_CLUTCH        0x02u  /* clutch engagement 0..1; the vehicle's clutch mode is forced to 1 */
#define G6_DT_THROTTLE      0x04u  /* absolute, or scale + min/max */
#define G6_DT_LIMITER       0x08u  /* rev-limiter bounce: cut at the limit, release below limit - band */
#define G6_DT_REVERSE_CLAMP 0x10u  /* negative throttle -> 0 (forward gears, or all gears) */
#define G6_DT_ENGINE        0x20u  /* engine speed target, applied only while the clutch is open */
#define G6_DT_SHIFT_TIME    0x40u  /* shift duration in seconds */
#define G6_DT_ALL           0x7Fu

#define G6_DT_THROTTLE_ABSOLUTE      0u
#define G6_DT_THROTTLE_SCALE         1u
#define G6_DT_REVCLAMP_OFF           0u
#define G6_DT_REVCLAMP_FORWARD_GEARS 1u
#define G6_DT_REVCLAMP_ALL_GEARS     2u
#define G6_DT_ENGINE_ABSOLUTE        0u
#define G6_DT_ENGINE_MATCH_GEAR      1u

/* g6_dt_reading.uncertain: fields whose meaning is static inference only */
#define G6_DT_UNC_REDLINE     0x01u
#define G6_DT_UNC_IDLE        0x02u
#define G6_DT_UNC_FINAL_DRIVE 0x04u
#define G6_DT_UNC_CLUTCH_MODE 0x08u
#define G6_DT_UNC_CLUTCH_POS  0x10u
#define G6_DT_UNC_GEAR_MAP    0x20u
#define G6_DT_UNC_THROTTLE    0x40u

/* g6_dt_status.hooks */
#define G6_DT_HOOKS_OFF        0u  /* not installed (no target accepted yet) */
#define G6_DT_HOOKS_PENDING    1u
#define G6_DT_HOOKS_INSTALLING 2u
#define G6_DT_HOOKS_LIVE       3u
#define G6_DT_HOOKS_FAILED     4u
#define G6_DT_HOOKS_REMOVED    5u

typedef struct g6_dt_reading {
    uint32_t size;                     /* caller sets sizeof(g6_dt_reading) */
    uint32_t valid;                    /* 1 if every field was read and plausible */
    uint32_t uncertain;                /* G6_DT_UNC_* */
    int32_t  gear, target_gear;        /* -1 reverse, 1..N forward, 0 = not a numbered gear */
    int32_t  gear_index, target_gear_index, gear_count;
    int32_t  reverse_index, first_forward_index, min_gear_index, max_gear_index, forward_gears;
    uint32_t ratio_count;
    float    ratios[G6_DT_MAX_RATIOS]; /* by gear index; signed, negative = reverse */
    float    final_drive, overall_ratio;
    float    engine_rad_s, engine_rpm, redline_rad_s, idle_rad_s, rev_limit_rad_s;
    int32_t  clutch_mode;              /* 0 rigid, 1 friction, 2 friction (shifts without opening), 3 open, 4 synced */
    float    clutch_engagement, clutch_position, clutch_target;
    float    throttle;                 /* |throttle| the engine used last substep (0..1) */
    float    shift_timer_s;
    uint8_t  continuous_ratio, shifting, engine_count, pad;
    uint32_t live_targets;             /* G6_DT_* of this vehicle still live */
} g6_dt_reading;

typedef struct g6_dt_targets {
    uint32_t size;                     /* caller sets sizeof(g6_dt_targets) */
    uint32_t set;                      /* G6_DT_*: set or refresh */
    uint32_t clear;                    /* G6_DT_*: drop now (applied before `set`) */
    uint32_t lapse_ms;                 /* 0 = 250; clamped to 50..2000 */
    int32_t  gear;                     /* -1 reverse, 1..N; 0 is refused */
    float    clutch;                   /* 0 open .. 1 closed */
    uint32_t throttle_mode;            /* G6_DT_THROTTLE_* */
    float    throttle_value, throttle_min, throttle_max;
    uint32_t reverse_clamp;            /* G6_DT_REVCLAMP_* */
    float    limiter_rad_s, limiter_band_rad_s;
    uint32_t engine_mode;              /* G6_DT_ENGINE_* */
    float    engine_rad_s;             /* ABSOLUTE */
    int32_t  engine_match_gear;        /* MATCH_GEAR: gear number (-1, 1..N) */
    float    engine_offset_rad_s;      /* MATCH_GEAR: added to the matched speed */
    float    shift_time_s;             /* 0 < t <= 10 */
} g6_dt_targets;

typedef struct g6_dt_status {
    uint32_t size;                     /* caller sets sizeof(g6_dt_status) */
    uint32_t available;                /* 1 = reads and targets are accepted; 0: see reason */
    uint32_t hooks;                    /* G6_DT_HOOKS_* */
    uint32_t live_vehicles, lost_restores, faults;
    uint64_t applied_gear, applied_clutch, applied_throttle, applied_engine, applied_shift, upshift_blocked;
    uint64_t unmatched, owner_mismatch;
    uint64_t prestep_calls, throttle_calls, clutch_calls, upshift_calls;   /* physics calls while a target lived */
    char     reason[200];              /* available = 0: why; otherwise the hook error, if any */
} g6_dt_status;

typedef struct g6_drivetrain_api {
    uint32_t size;                     /* = sizeof(g6_drivetrain_api) */
    uint16_t abi_major, abi_minor;     /* G6_DRIVETRAIN_ABI_MAJOR / _MINOR */
    /* G6_OK; G6_E_INVALID_ARG (no such vehicle, not the driver, out of range, size too small, ...);
       G6_E_NOT_IMPLEMENTED (unavailable: status() says why); G6_E_INTERNAL (every target slot is live) */
    g6_status (G6_CALL *read)(int32_t vehicle, g6_dt_reading* out);
    g6_status (G6_CALL *set_targets)(int32_t vehicle, const g6_dt_targets* t);
    g6_status (G6_CALL *clear)(int32_t vehicle);
    g6_status (G6_CALL *status)(g6_dt_status* out);
} g6_drivetrain_api;

/* ------------------------------------------------------------------------- */
/* Draw layer (API 0.7): boxes, text and images drawn BY THE GAME            */
/* ------------------------------------------------------------------------- */
/*
 * Get the table with g6_draw_get(host_api). Contract and evidence: sdk/docs/draw.md,
 * findings/phase5/41_native_draw.md. C++: gta6mod/draw.hpp. Model:
 *   - Everything is drawn by the game's own script draw list (the list _DRAW_RECT and the sprite natives
 *     fill), so it is part of the game's picture: it shows in captures and needs no overlay.
 *   - Immediate mode: what you draw lasts ONE frame. Draw again on every script tick to keep it on screen.
 *   - Coordinates are on a fixed canvas of 1920 x 1080 units, (0,0) top-left, y down, whatever the game's
 *     resolution (screen() reports both). A rectangle is given by its top-left corner and its size.
 *   - Colours are 0xRRGGBBAA (0xFF0000FF = opaque red; alpha 0 = invisible). G6_RGBA builds one.
 *   - Text is turned into an image on the CPU (Windows GDI, any installed font) at the game's real pixel
 *     size, so it stays sharp. text() keeps those images in a cache: drawing the same text every tick costs
 *     no new image. Changing text makes a new image; unused ones are freed after about two seconds.
 *   - Images you make with image_create stay until image_destroy (or your plugin unloads).
 *   - The game's list holds 400 entries per frame, shared with the game's own scripts. Each rect, text or
 *     image is one entry. The runtime gives plugins at most [draw] max_items per frame (default 200);
 *     beyond that a call returns G6_E_INTERNAL and draws nothing (screen() reports what is left).
 *   - Calls are valid on the script thread (inside a tick); elsewhere G6_E_NOT_ON_SCRIPT_THREAD. Like
 *     natives they are refused while the single-player guard is closed (G6_E_ONLINE_SESSION).
 *   - Needs [runtime] mode=full and the build's draw anchors; caps() is 0 otherwise and every call returns
 *     G6_E_NOT_IMPLEMENTED.
 */
#define G6_DRAW_ABI_MAJOR 1
#define G6_DRAW_ABI_MINOR 0
#define G6_DRAW_CANVAS_W  1920.0f
#define G6_DRAW_CANVAS_H  1080.0f

/* 0xRRGGBBAA from 0..255 channels */
#define G6_RGBA(r, g, b, a) ((((uint32_t)(r) & 0xFFu) << 24) | (((uint32_t)(g) & 0xFFu) << 16) | \
                             (((uint32_t)(b) & 0xFFu) << 8) | ((uint32_t)(a) & 0xFFu))

typedef uint32_t g6_draw_image;   /* 0 = none */

/* g6_draw_text_style.flags */
#define G6_DRAW_TEXT_LEFT    0x0u   /* x is the left edge (default) */
#define G6_DRAW_TEXT_CENTER  0x1u   /* x is the centre */
#define G6_DRAW_TEXT_RIGHT   0x2u   /* x is the right edge */
#define G6_DRAW_TEXT_SHADOW  0x4u   /* a dark 2-unit drop shadow, baked into the image */
#define G6_DRAW_TEXT_ITALIC  0x8u

typedef struct g6_draw_text_style {
    uint32_t    size;     /* = sizeof(g6_draw_text_style) */
    const char* font;     /* installed font family, UTF-8; NULL or "" = "Segoe UI" */
    float       height;   /* line height in canvas units; <= 0 = 32 */
    uint32_t    weight;   /* 100..900 (400 normal, 700 bold); 0 = 400 */
    uint32_t    flags;    /* G6_DRAW_TEXT_* */
} g6_draw_text_style;     /* a NULL style = all defaults */

typedef struct g6_draw_screen {
    uint32_t size;        /* = sizeof(g6_draw_screen), set by the caller */
    float    canvas_w;    /* G6_DRAW_CANVAS_W */
    float    canvas_h;    /* G6_DRAW_CANVAS_H */
    uint32_t pixel_w;     /* the game's render size in pixels (1920 x 1080 when it cannot be read) */
    uint32_t pixel_h;
    uint32_t items_left;  /* entries this plugin set may still draw in this frame */
    uint32_t _pad;
    uint64_t frame;       /* draw frame counter (one per script tick) */
} g6_draw_screen;

/* Advanced image placement (image_ex). */
typedef struct g6_draw_sprite {
    uint32_t size;        /* = sizeof(g6_draw_sprite) */
    float    x, y, w, h;  /* top-left corner and size, canvas units */
    float    u0, v0, u1, v1;   /* part of the image to show, 0..1 (0,0,1,1 = all of it) */
    float    rotation_deg;     /* clockwise about the centre */
    uint32_t tint;        /* 0xRRGGBBAA multiplied with the image; 0xFFFFFFFF = as is */
} g6_draw_sprite;

#define G6_DRAW_CAP_RECT  0x1u   /* rect() draws */
#define G6_DRAW_CAP_IMAGE 0x2u   /* image_create / image / image_ex draw */
#define G6_DRAW_CAP_TEXT  0x4u   /* text() draws (needs images and the text rasteriser) */

typedef struct g6_draw_api {
    uint32_t size;        /* = sizeof(g6_draw_api) */
    uint16_t abi_major;   /* G6_DRAW_ABI_MAJOR */
    uint16_t abi_minor;

    uint32_t  (G6_CALL *caps)(void);                          /* G6_DRAW_CAP_*; 0 = drawing unavailable */
    g6_status (G6_CALL *screen)(g6_draw_screen* out);

    /* a filled rectangle */
    g6_status (G6_CALL *rect)(float x, float y, float w, float h, uint32_t rgba);
    /* UTF-8 text; '\n' starts a new line. x is set by the style's alignment, y is the top. */
    g6_status (G6_CALL *text)(const char* utf8, float x, float y, uint32_t rgba, const g6_draw_text_style* style);
    /* the size text() would cover, canvas units (any thread; no drawing) */
    g6_status (G6_CALL *text_size)(const char* utf8, const g6_draw_text_style* style, float* w, float* h);

    /* an image from 8-bit RGBA pixels (R, G, B, A bytes; straight alpha). stride = bytes per row (0 = w*4).
       The pixels are copied; w and h at most 4096. */
    g6_status (G6_CALL *image_create)(uint32_t w, uint32_t h, const void* rgba, uint32_t stride, g6_draw_image* out);
    g6_status (G6_CALL *image_destroy)(g6_draw_image image);   /* freed once the game no longer draws it */
    g6_status (G6_CALL *image)(g6_draw_image image, float x, float y, float w, float h, uint32_t tint);
    g6_status (G6_CALL *image_ex)(g6_draw_image image, const g6_draw_sprite* sprite);

    /* draw order for what this plugin draws next in this tick: 0..11 (the game's SET_SCRIPT_GFX_DRAW_ORDER
       values); -1 = leave the game's order (default). Which values put it above the HUD is not measured yet. */
    g6_status (G6_CALL *set_layer)(int32_t layer);
} g6_draw_api;

/* ------------------------------------------------------------------------- */
/* Settings (API 0.8; file formats in sdk/docs/mod_package.md section 4)      */
/* ------------------------------------------------------------------------- */
/*
 * A package's settings.json declares its settings; the player's changes live in settings.user.json beside it.
 * Get the table with g6_settings_get(host_api). Model:
 *   - open_self(any address in your DLL) finds your package from the DLL's path; language hosts and menus use
 *     open_dir. Opening the same folder twice gives the same handle, so a menu and the mod share one set of
 *     values. Handles and every string the table returns stay valid until the process exits.
 *   - get_* return the effective value: the player's value when it passed its check, else the default.
 *   - set_* check the value against settings.json (type, range, step, options, pattern) and refuse a bad one
 *     with G6_E_INVALID_ARG; they change memory only. save() writes settings.user.json (only values that differ
 *     from the default, through a temp file and a rename).
 *   - Change events: subscribe() callbacks run on the game script thread inside a script fiber (natives work),
 *     at the next tick after the change, once per changed key. "restart" settings raise no event; the new value
 *     is stored and returned by get_*, so read them once at load.
 *   - Every function may be called from any thread (one lock inside). Callbacks run outside that lock.
 *   - Keys are the settings.json "key" strings. A wrong type (get_int on a bool) is G6_E_INVALID_ARG; an
 *     unknown key is G6_E_NOT_FOUND.
 */
#define G6_SETTINGS_ABI_MAJOR 1
#define G6_SETTINGS_ABI_MINOR 1   /* 1: G6_SETTING_KEYBIND, get_keybind / set_keybind */

typedef enum g6_setting_type {
    G6_SETTING_BOOL   = 1,
    G6_SETTING_INT    = 2,
    G6_SETTING_FLOAT  = 3,
    G6_SETTING_ENUM   = 4,
    G6_SETTING_STRING = 5,
    G6_SETTING_KEY    = 6,   /* a Windows virtual-key code; 0 = NONE */
    G6_SETTING_COLOR  = 7,   /* 0xRRGGBBAA; AA = 0xFF when the setting has no alpha */
    G6_SETTING_KEYBIND = 8   /* one action's inputs: a keyboard key (virtual-key code, 0 = none) and an Xbox button
                                (one G6_PAD_* bit, G6_KEYBIND_LT / _RT for a trigger, 0 = none) */
} g6_setting_type;

/* g6_settings_api.get_keybind / set_keybind `button` values beyond the G6_PAD_* button bits: the triggers */
#define G6_KEYBIND_LT 0x10000u
#define G6_KEYBIND_RT 0x20000u

/* g6_setting_desc.flags */
#define G6_SETTING_RESTART     0x01u   /* "apply": "restart" */
#define G6_SETTING_ALLOW_NONE  0x02u   /* key: NONE allowed; keybind: both halves may be empty */
#define G6_SETTING_ALPHA       0x04u   /* color: #RRGGBBAA */
#define G6_SETTING_CHANGED     0x08u   /* the current value differs from the default */
/* g6_settings_info.flags */
#define G6_SETTINGS_DIRTY          0x01u   /* changes not saved yet */
#define G6_SETTINGS_USER_FILE_BAD  0x02u   /* settings.user.json was unreadable and renamed to .bad at open */
#define G6_SETTINGS_RESTART_NEEDED 0x04u   /* a "restart" setting changed since the game started */
#define G6_SETTINGS_HAS_MOD_JSON   0x08u   /* id/name/version come from mod.json (else from the folder name) */

typedef struct g6_settings_s* g6_settings;

typedef struct g6_settings_info {
    uint32_t    size;          /* = sizeof(g6_settings_info), set by the caller */
    uint32_t    count;         /* settings in settings.json (0 when the package has none) */
    uint32_t    group_count;
    uint32_t    flags;         /* G6_SETTINGS_* */
    const char* id;            /* mod.json id, else the folder name */
    const char* name;          /* mod.json name, else the id */
    const char* version;       /* mod.json version, else "" */
    const char* dir;           /* package folder, UTF-8 */
    uint64_t    revision;      /* +1 on every value change (also restart settings); for polling */
} g6_settings_info;

typedef struct g6_setting_desc {
    uint32_t    size;          /* = sizeof(g6_setting_desc), set by the caller */
    uint32_t    type;          /* g6_setting_type */
    uint32_t    flags;         /* G6_SETTING_* */
    uint32_t    option_count;  /* enum only */
    const char* key;
    const char* label;
    const char* description;   /* "" when none */
    const char* group;         /* group id, "" when none */
    const char* group_label;   /* "" when none */
    const char* unit;          /* "" when none */
    const char* visible_if;    /* the key this setting's visibility depends on, or NULL (use is_visible) */
    double      min, max;      /* int, float */
    double      step;          /* int: 1 or more; float: 0 = none (display only) */
    int32_t     decimals;      /* float: digits to show, -1 = not given */
    int32_t     max_length;    /* string: in code points */
} g6_setting_desc;

typedef void (G6_CALL *g6_settings_changed_fn)(g6_settings s, const char* key, void* user);

typedef struct g6_settings_api {
    uint32_t size;             /* = sizeof(g6_settings_api) */
    uint16_t abi_major;        /* G6_SETTINGS_ABI_MAJOR */
    uint16_t abi_minor;

    /* open. G6_E_NOT_FOUND: no package; G6_E_BAD_DATA: settings.json failed its check (log says why) */
    g6_status (G6_CALL *open_self)(const void* address_in_module, g6_settings* out);
    g6_status (G6_CALL *open_dir)(const char* package_dir_utf8, g6_settings* out);
    /* every package opened so far (the runtime opens packages\* and each plugin's package at start) */
    uint32_t  (G6_CALL *package_count)(void);
    g6_status (G6_CALL *package_at)(uint32_t index, g6_settings* out);

    /* describe (for menus) */
    g6_status (G6_CALL *info)(g6_settings s, g6_settings_info* out);
    g6_status (G6_CALL *describe)(g6_settings s, uint32_t index, g6_setting_desc* out);
    g6_status (G6_CALL *find)(g6_settings s, const char* key, uint32_t* index);
    g6_status (G6_CALL *option)(g6_settings s, uint32_t index, uint32_t option, const char** value, const char** label);
    g6_status (G6_CALL *group)(g6_settings s, uint32_t group_index, const char** id, const char** label);
    int32_t   (G6_CALL *is_visible)(g6_settings s, uint32_t index);   /* visible_if on the current values; 1/0 */

    /* typed read */
    g6_status (G6_CALL *get_bool)(g6_settings s, const char* key, int32_t* out);
    g6_status (G6_CALL *get_int)(g6_settings s, const char* key, int32_t* out);
    g6_status (G6_CALL *get_float)(g6_settings s, const char* key, double* out);
    g6_status (G6_CALL *get_key)(g6_settings s, const char* key, uint32_t* vk);
    g6_status (G6_CALL *get_color)(g6_settings s, const char* key, uint32_t* rgba);
    /* any type as text: "true"/"false", "42", "0.25", the enum value, the string, "LSHIFT"/"NONE", "#RRGGBB[AA]",
       a keybind as "<key>/<button>" ("E/B", "NONE/RB", "LSHIFT/NONE").
       cap too small: G6_E_INVALID_ARG with *len = the length needed (without the NUL). len may be NULL. */
    g6_status (G6_CALL *get_text)(g6_settings s, const char* key, char* buf, size_t cap, size_t* len);

    /* typed write (memory only; save() writes the file) */
    g6_status (G6_CALL *set_bool)(g6_settings s, const char* key, int32_t value);
    g6_status (G6_CALL *set_int)(g6_settings s, const char* key, int32_t value);
    g6_status (G6_CALL *set_float)(g6_settings s, const char* key, double value);
    g6_status (G6_CALL *set_key)(g6_settings s, const char* key, uint32_t vk);
    g6_status (G6_CALL *set_color)(g6_settings s, const char* key, uint32_t rgba);
    g6_status (G6_CALL *set_text)(g6_settings s, const char* key, const char* text);   /* the get_text forms */
    g6_status (G6_CALL *reset)(g6_settings s, const char* key /* NULL = every setting */);
    g6_status (G6_CALL *save)(g6_settings s);

    /* change events (see above). The runtime drops a plugin's subscriptions when it unloads the plugin. */
    g6_status (G6_CALL *subscribe)(g6_settings s, g6_settings_changed_fn fn, void* user, uint32_t* out_id);
    g6_status (G6_CALL *unsubscribe)(uint32_t id);

    /* settings ABI 1.1: keybind settings. vk: a virtual-key code, 0 = no key. button: one G6_PAD_* button bit,
       G6_KEYBIND_LT / G6_KEYBIND_RT, or 0 = no button. Either out pointer may be NULL. */
    g6_status (G6_CALL *get_keybind)(g6_settings s, const char* key, uint32_t* vk, uint32_t* button);
    g6_status (G6_CALL *set_keybind)(g6_settings s, const char* key, uint32_t vk, uint32_t button);
} g6_settings_api;

/* ------------------------------------------------------------------------- */
/* Inventory, money and owned cars (API 0.9): READ ONLY                      */
/* ------------------------------------------------------------------------- */
/*
 * Get the table with g6_inventory_get(host_api). Reference: sdk/docs/inventory.md; evidence:
 * findings/economy/00_player_balance_re_report.md and findings/garage/00_car_inventory_re_report.md.
 * Model:
 *   - Money is not one integer. A balance is the quantity of the item CURRENCY_CASH in one inventory SLOT (cash on
 *     the character, stash, two account parts, ...); quantities are signed 64-bit. Every protagonist has an
 *     inventory, named by a 32-bit inventory id (top byte = class; 0xB0, 0xC0, 0xD0 seen).
 *   - The runtime answers by calling the title's own read functions (GetItemCountInSlot, the balance total, the
 *     owned-vehicle iterator) and three natives (_INVENTORY_GET_INVENTORY_ID_FROM_PED, DECOR_GET_INT and the unnamed
 *     "can store vehicle" FA8911FD693DB08B). Nothing here writes: there is no add/take/grant (the transaction layout
 *     is not known yet).
 *   - THREAD: every call except status() must run on the game script thread inside a script tick (like a native):
 *     otherwise G6_E_NOT_ON_SCRIPT_THREAD. status() runs on any thread.
 *   - The runtime pins the code of every function it calls (bytes compared at start-up). If any differs, or
 *     [inventory] enable=0, the table answers G6_E_NOT_IMPLEMENTED and status() says why.
 *   - Not checked in the game yet (sdk/docs/inventory.md, "Live checks"): slot names, that a balance read here is the
 *     HUD number, and which inventory id belongs to which character are static readings only.
 */
#define G6_INVENTORY_ABI_MAJOR 1
#define G6_INVENTORY_ABI_MINOR 0

/* Inventory id 0 = the local player ped's inventory, found as the title's own local getters do (ped+0x9c -> ped
   component -> inventory). Real ids are never 0. */
#define G6_INV_LOCAL_PLAYER 0u

#define G6_ITEM_CURRENCY_CASH 0x7C407083u   /* joaat("currency_cash") */

/* Currency slots (each holds CURRENCY_CASH). CASH and STASH are named after the telemetry fields CashBal and
   StashBal they feed; the game's own names of these hashes are unknown. UNNAMED_* are hashes whose meaning is not
   known; they are listed because the game's balance total reads them. */
#define G6_SLOT_CASH             0x96F2DE61u  /* CashBal; the only slot counted for a special (0xD0) inventory */
#define G6_SLOT_STASH            0xA1768710u  /* StashBal */
#define G6_SLOT_UNNAMED_545AA73A 0x545AA73Au  /* a parent slot; with 060676CB the telemetry AccBal */
#define G6_SLOT_UNNAMED_060676CB 0x060676CBu
#define G6_SLOT_UNNAMED_3CC9BCDC 0x3CC9BCDCu
#define G6_SLOT_UNNAMED_54A4FBDB 0x54A4FBDBu  /* not in the total (read beside 545AA73A by one metric) */
#define G6_SLOT_CURRENCY         0xCE548CF5u  /* joaat("slotid_currency"); not in the total */

typedef struct g6_money {
    uint32_t size;                 /* caller sets sizeof(g6_money) */
    uint32_t inventory_id;         /* the inventory read (the resolved id for G6_INV_LOCAL_PLAYER) */
    uint8_t  special;              /* 1 = id class 0xD0: the game's total is the CASH slot only */
    uint8_t  pad[7];
    int64_t  cash;                 /* slot G6_SLOT_CASH */
    int64_t  stash;                /* slot G6_SLOT_STASH */
    int64_t  unnamed_545aa73a;
    int64_t  unnamed_3cc9bcdc;
    int64_t  unnamed_060676cb;
    int64_t  total;                /* the title's total (+0xb7caa0): special ? cash : the five slots above, summed
                                      with 64-bit wrap-around as the game adds them */
} g6_money;

/* One owned car: an inventory item under the local player's vehicle storage (slotid_vehicle_storage 0x54952067,
   child 0x6b5ed08c) whose extra data is the 0x40-byte "vehicle" component. Fields the reports do not establish
   (plate, colours, mods, model) are not here. */
typedef struct g6_owned_vehicle {
    uint64_t guid_lo, guid_hi;     /* item GUID (item +0x20 / +0x28; derived from the native E063E08E's output) */
    uint32_t item_id;              /* item definition hash ([item+0x38]+0x28); 0 when flags lacks G6_OWNED_ITEM_ID */
    uint32_t slot;                 /* the item's slot hash (item +0x40) */
    /* the next three are 0 when flags lacks G6_OWNED_COMPONENT */
    uint32_t vehicle_id;           /* component +0x14; equals decorator 0x45eebd7d on the live car */
    uint32_t estate_id;            /* component +0x28; 0 = not stored in an estate */
    uint32_t car_slot;             /* component +0x0c; car-slot component id where it is parked, 0 = none */
    uint32_t flags;                /* G6_OWNED_* */
} g6_owned_vehicle;

#define G6_OWNED_ITEM_ID   0x01u   /* item_id was read (the item is of the vehicle item class, vtable 0x6396980) */
#define G6_OWNED_COMPONENT 0x02u   /* vehicle_id, estate_id, car_slot were read (component vtable 0x655d0b0) */

/* g6_inventory_api.can_store fail reasons (enum 0x146d30e08). Named only where the enum gives the name; 3, 4, 5 are
   in the enum but no write of them was found; 6, 11, 12 are written but their names are unknown. */
#define G6_STORE_OK                0
#define G6_STORE_INVALID_VEHICLE   1
#define G6_STORE_HOT_VEHICLE       3
#define G6_STORE_BLOCKED           4
#define G6_STORE_STOLEN_VEHICLE    5
#define G6_STORE_UNNAMED_6         6   /* vehicle attribute 0x8c570222 == 0xbcd8a25f */
#define G6_STORE_TOO_BIG           8
#define G6_STORE_STORAGE_FULL      9
#define G6_STORE_UNNAMED_11        11  /* attribute 0x8c570222 is 0x6cfddd3e or 0x2147f71c */
#define G6_STORE_UNNAMED_12        12  /* +0x24e35b0(vehicle ecs id) is true */
#define G6_STORE_SAFEHOUSE_VEHICLE 14  /* the car has the decorator "safehousevehicle" */

typedef struct g6_inventory_status {
    uint32_t size;                 /* caller sets sizeof(g6_inventory_status) */
    uint32_t available;            /* 1 = the calls are accepted (script thread rules still apply) */
    uint32_t money_ok;             /* the money functions' code matched the pins */
    uint32_t garage_ok;            /* the owned-vehicle functions' code and vtables matched */
    uint32_t natives_ok;           /* the three natives are in the table and verified */
    uint32_t pad;
    uint64_t calls, faults;        /* game calls made / caught exceptions (a fault disables the table) */
    char     reason[200];          /* available = 0: why */
} g6_inventory_status;

typedef struct g6_inventory_api {
    uint32_t size;                 /* = sizeof(g6_inventory_api) */
    uint16_t abi_major, abi_minor; /* G6_INVENTORY_ABI_MAJOR / _MINOR */

    /* any thread; G6_E_INVALID_ARG when out is NULL or out->size < sizeof(g6_inventory_status) */
    g6_status (G6_CALL *status)(g6_inventory_status* out);

    /* Script thread only (G6_E_NOT_ON_SCRIPT_THREAD otherwise). Common results: G6_E_NOT_IMPLEMENTED (unavailable,
       status() says why), G6_E_INVALID_ARG (NULL out), G6_E_NOT_FOUND (no player / no such inventory / not owned),
       G6_E_INTERNAL (the game faulted; the table turns itself off). */

    /* the local player's inventory id */
    g6_status (G6_CALL *local_player)(uint32_t* out_id);
    /* _INVENTORY_GET_INVENTORY_ID_FROM_PED(ped); G6_E_NOT_FOUND when the game answers -1 */
    g6_status (G6_CALL *from_ped)(const g6_entity* ped, uint32_t* out_id);
    /* G6_OK when `id` names an inventory the game's id lookup (+0x1b16390) returns as itself; G6_INV_LOCAL_PLAYER
       is accepted when the local player has one */
    g6_status (G6_CALL *from_id)(uint32_t id);

    /* quantity of CURRENCY_CASH in `slot` of inventory `id` (GetItemCountInSlot); 0 when the slot holds none or the
       title does not know the slot hash */
    g6_status (G6_CALL *money_get)(uint32_t id, uint32_t slot, int64_t* out);
    /* every balance slot and the game's total; G6_E_INVALID_ARG when out->size < sizeof(g6_money) */
    g6_status (G6_CALL *money_read)(uint32_t id, g6_money* out);

    /* The local player's owned cars, in the game's order. Writes min(cap, found) records; *found = the number the
       game listed (can be > cap). out may be NULL when cap is 0. *found = 0 also when the local character row or
       the vehicle storage container is missing (the game's iterator does not tell those apart). G6_E_BAD_DATA when
       the list is implausibly long (more than 1024). */
    g6_status (G6_CALL *owned_vehicles)(g6_owned_vehicle* out, uint32_t cap, uint32_t* found);
    /* decorator 0x45eebd7d of `vehicle` (DECOR_GET_INT); 0 = no stored-car id on it */
    g6_status (G6_CALL *vehicle_id_of)(const g6_entity* vehicle, uint32_t* out_vehicle_id);
    /* the owned record whose vehicle_id equals the car's decorator; G6_E_NOT_FOUND when none */
    g6_status (G6_CALL *record_of)(const g6_entity* vehicle, g6_owned_vehicle* out);
    /* FA8911FD693DB08B(estate (0 = every owned estate), vehicle, flag, &reason). `flag` (0 or 1) goes to the free
       car-slot finder +0x2b21da0; its meaning is unknown, 0 is the safe value. *can = 1/0, *reason = G6_STORE_* */
    g6_status (G6_CALL *can_store)(const g6_entity* vehicle, uint32_t estate, uint32_t flag, int32_t* can, int32_t* reason);
} g6_inventory_api;
/* UI apps (API 0.10): the game's own UI apps (phone, shop menu, ...)        */
/* ------------------------------------------------------------------------- */
/*
 * Get the table with g6_ui_apps_get(host_api). Reference: sdk/docs/ui_apps.md; evidence:
 * findings/phone/20_ui_app_layer_evidence.md. The game keeps its fwui apps (29 in data/ui/loose/app_data) in one
 * registry keyed by joaat(app id). The phone is ONE app, "cellphone"; its screens are flow states of that app.
 *  - Reads (is_active, is_running, state, read, list): any thread, no natives, no locks, never fault. They
 *    re-implement the game's own IsActive / IsRunning / GetState as guarded memory reads, so they agree with what the
 *    game's code asks; the answer can be one frame stale. Unsupported build: every read answers 0 and why = UNBOUND.
 *  - Calls (launch, close): only from a plugin tick on the game script thread (G6_E_NOT_ON_SCRIPT_THREAD
 *    elsewhere), only with [runtime] mode=full and [ui_apps] calls=1 in gta6mod_runtime.ini (G6_E_NOT_IMPLEMENTED
 *    otherwise: the default until the live checks in sdk/docs/ui_apps.md pass). They call the game's own functions
 *    as its script builtins do. G6_E_NOT_FOUND: the app is not registered (nothing was sent).
 * Nothing here draws over the phone: mod phone apps are meant to live in the game's phone app (sdk/docs/ui_apps.md,
 * "Native phone pages").
 */
#define G6_UI_APPS_ABI_MAJOR 1
#define G6_UI_APPS_ABI_MINOR 0

/* App ids (joaat of the app_data key). CELLPHONE and SHOP_MENU are compared by the game's own code. */
#define G6_APP_CELLPHONE         0xC44A10D7u  /* "cellphone": the phone */
#define G6_APP_SHOP_MENU         0x4CE02008u  /* "shop_menu" */
/* Phone state hashes. Only PHONE_APP_CAMERA is compared by the game's code (with the cellphone app's state); other
   phone screens are flow state ids whose values are unconfirmed (sdk/docs/ui_apps.md, "State hashes"). */
#define G6_PHONE_STATE_CAMERA    0x4AA67983u  /* "phone_app_camera" */

/* g6_ui_app_info.why (stable numbers) */
#define G6_UIWHY_OK              0
#define G6_UIWHY_UNBOUND         1   /* the runtime does not support this build, or a pinned function differs */
#define G6_UIWHY_NO_REGISTRY     2   /* the UI manager does not exist yet (early start) */
#define G6_UIWHY_NOT_REGISTERED  3   /* no app with that id (the game answers inactive, state 0, too) */
#define G6_UIWHY_BAD_REGISTRY    4   /* the registry failed a plausibility check or a read */
#define G6_UIWHY_UNKNOWN_LAYOUT  5   /* the app is not of the inline-controller kind the SDK can read */
#define G6_UIWHY_BAD_APP         6   /* the app's controller or state stack could not be read */

/* g6_ui_apps_api.caps() bits */
#define G6_UIAPPS_CAP_READ       0x1u   /* the reads are bound to this build */
#define G6_UIAPPS_CAP_LAUNCH     0x2u   /* launch is allowed now (bound, mode=full, [ui_apps] calls=1) */
#define G6_UIAPPS_CAP_CLOSE      0x4u   /* close is allowed now (flag 0 only) */

typedef struct g6_ui_app_info {
    uint32_t size;          /* = sizeof(g6_ui_app_info), set by the caller */
    uint32_t app;           /* the id asked for */
    uint8_t  bound;         /* 1 = the readers are bound to this build */
    uint8_t  registered;    /* the id is in the registry */
    uint8_t  active;        /* the game's IsActive: the phone is open when this is 1 for G6_APP_CELLPHONE */
    uint8_t  running;       /* the game's IsRunning: active and not blocked (two app flag bits; meaning unknown) */
    uint32_t state;         /* the game's GetState: the state on top of the app's flow stack; the app id itself when
                               the stack is empty; 0 = not registered or unreadable */
    uint32_t stack_depth;   /* entries on the app's state stack */
    uint32_t flags;         /* raw app flags (controller +0x1c) */
    uint16_t blocker;       /* raw controller +0x20 (non-zero = not running) */
    uint8_t  phase;         /* raw controller +0x22 (2 = active) */
    uint8_t  _pad;
    int32_t  why;           /* G6_UIWHY_* */
} g6_ui_app_info;

typedef struct g6_ui_apps_api {
    uint32_t size;          /* = sizeof(g6_ui_apps_api) */
    uint16_t abi_major;     /* G6_UI_APPS_ABI_MAJOR */
    uint16_t abi_minor;

    uint32_t  (G6_CALL *caps)(void);                         /* G6_UIAPPS_CAP_* now */
    int32_t   (G6_CALL *is_active)(uint32_t app);            /* 1 / 0 */
    int32_t   (G6_CALL *is_running)(uint32_t app);           /* 1 / 0 */
    uint32_t  (G6_CALL *state)(uint32_t app);                /* as info.state */
    /* everything above in one pass; G6_E_INVALID_ARG when out is NULL or out->size < sizeof(g6_ui_app_info) */
    g6_status (G6_CALL *read)(uint32_t app, g6_ui_app_info* out);
    /* registered app ids, ascending: writes min(total, cap) ids into out (may be NULL with cap 0); returns the total,
       0 when there is no registry yet or it is unreadable */
    uint32_t  (G6_CALL *list)(uint32_t* out, uint32_t cap);
    /* Launch the app at a flow entry point (0 = the app's default entry; for the phone e.g. joaat("to_app_contacts")).
       *result (may be NULL) receives the game's return: 0 = launched, 3 = not found, 1 = queued because the script
       thread is not the UI thread that owns the registry (or the app's own answer 1); others: the app's answer. */
    g6_status (G6_CALL *launch)(uint32_t app, uint32_t entry_point, int32_t* result);
    /* Close the app. flag: the game's own close message carries a bool whose meaning is unknown; only 0 is sent
       (the form 3 of the game's 4 native call sites use); 1 answers G6_E_NOT_IMPLEMENTED. */
    g6_status (G6_CALL *close)(uint32_t app, int32_t flag);
} g6_ui_apps_api;

/* ------------------------------------------------------------------------- */
/* Host API function table (what plugins receive)                            */
/* ------------------------------------------------------------------------- */
typedef struct g6_host_api {
    uint32_t size;                          /* = sizeof(g6_host_api) */
    uint16_t version_major;
    uint16_t version_minor;

    g6_status (G6_CALL *get_build_info)(g6_build_info* out);
    void      (G6_CALL *log)(g6_log_level level, const char* plugin, const char* message);

    /* natives */
    g6_status (G6_CALL *native_resolve)(uint64_t hash, g6_native_handle* out);
    g6_status (G6_CALL *native_invoke)(g6_native_handle h, g6_native_call* call);
    g6_status (G6_CALL *native_invoke_hash)(uint64_t hash, g6_native_call* call);

    /* scripts: tick runs on the game's script thread; wait() yields the
       calling script fiber for at least `ms` game milliseconds. */
    g6_status (G6_CALL *script_register)(const g6_script_desc* desc, g6_script_id* out);
    g6_status (G6_CALL *script_unregister)(g6_script_id id);
    g6_status (G6_CALL *script_wait)(uint32_t ms);

    /* named engine anchors from re-db (e.g. "rage::sysMemAllocator::Allocate").
       Returns the live address in the host process. For advanced plugins only;
       anything reachable through natives should use natives. */
    g6_status (G6_CALL *anchor_address)(const char* name, uintptr_t* out);

    /* virtual file system overlay: files under mods_root shadow game files
       (OpenIV / RageOpenV "mods" folder model). */
    g6_status (G6_CALL *vfs_add_overlay)(const char* mods_root, int32_t priority);

    /* monotonic game time in ms (pauses with the game); drives script waits in
       language hosts that schedule their own coroutines (Luau, Python). */
    uint64_t  (G6_CALL *game_time_ms)(void);

    /* API 0.3: the UI layer (never NULL in a 0.3 runtime; read it through g6_ui_get, which checks
       `size` first, so a plugin also loads on a 0.2 runtime). */
    const g6_ui_api* (G6_CALL *ui)(void);

    /* API 0.5: the input layer (never NULL in a 0.5 runtime; read it through g6_input_get). */
    const g6_input_api* (G6_CALL *input)(void);

    /* API 0.6: the vehicle-state readers and the drivetrain (never NULL in a 0.6 runtime; read them through
       g6_vehicle_state_get / g6_drivetrain_get, which check `size` first, so a plugin also loads on a 0.5 runtime). */
    const g6_vehicle_state_api* (G6_CALL *vehicle_state)(void);
    const g6_drivetrain_api*    (G6_CALL *drivetrain)(void);

    /* API 0.7: the draw layer (never NULL in a 0.7 runtime; read it through g6_draw_get). */
    const g6_draw_api* (G6_CALL *draw)(void);

    /* API 0.8: mod settings (read it through g6_settings_get). NULL when the backend has none. */
    const g6_settings_api* (G6_CALL *settings)(void);

    /* API 0.9: read-only inventory, money and owned cars (read it through g6_inventory_get). */
    const g6_inventory_api* (G6_CALL *inventory)(void);

    /* API 0.10: the game's UI apps (read it through g6_ui_apps_get). Never NULL in a 0.10 runtime. */
    const g6_ui_apps_api* (G6_CALL *ui_apps)(void);
} g6_host_api;

/* The inventory table, or NULL when the runtime predates API 0.9 or its ABI major differs. A table that exists can
   still be unavailable (status() says why). */
static inline const g6_inventory_api* g6_inventory_get(const g6_host_api* api) {
    const g6_inventory_api* t;
    if (!api || api->size < offsetof(g6_host_api, inventory) + sizeof(api->inventory) || !api->inventory) return NULL;
    t = api->inventory();
    if (!t || t->abi_major != G6_INVENTORY_ABI_MAJOR || t->size < sizeof(g6_inventory_api)) return NULL;
    return t;
}

/* The UI-app table, or NULL when the runtime predates API 0.10 or its ABI major differs. */
static inline const g6_ui_apps_api* g6_ui_apps_get(const g6_host_api* api) {
    const g6_ui_apps_api* u;
    if (!api || api->size < offsetof(g6_host_api, ui_apps) + sizeof(api->ui_apps) || !api->ui_apps) return NULL;
    u = api->ui_apps();
    if (!u || u->abi_major != G6_UI_APPS_ABI_MAJOR || u->size < sizeof(g6_ui_apps_api)) return NULL;
    return u;
}

/* The vehicle-state table, or NULL when the runtime predates API 0.6 or its ABI major differs. */
static inline const g6_vehicle_state_api* g6_vehicle_state_get(const g6_host_api* api) {
    const g6_vehicle_state_api* v;
    if (!api || api->size < offsetof(g6_host_api, vehicle_state) + sizeof(api->vehicle_state) || !api->vehicle_state)
        return NULL;
    v = api->vehicle_state();
    if (!v || v->abi_major != G6_VEHICLE_ABI_MAJOR || v->size < sizeof(g6_vehicle_state_api)) return NULL;
    return v;
}

/* The drivetrain table, or NULL when the runtime predates API 0.6 or its ABI major differs. A table that exists can
   still be unavailable ([drivetrain] enable=0, unsupported build): status() says so. */
static inline const g6_drivetrain_api* g6_drivetrain_get(const g6_host_api* api) {
    const g6_drivetrain_api* d;
    if (!api || api->size < offsetof(g6_host_api, drivetrain) + sizeof(api->drivetrain) || !api->drivetrain) return NULL;
    d = api->drivetrain();
    if (!d || d->abi_major != G6_DRIVETRAIN_ABI_MAJOR || d->size < sizeof(g6_drivetrain_api)) return NULL;
    return d;
}

/* The draw table, or NULL when the runtime predates API 0.7 or its draw ABI major differs. */
static inline const g6_draw_api* g6_draw_get(const g6_host_api* api) {
    const g6_draw_api* d;
    if (!api || api->size < offsetof(g6_host_api, draw) + sizeof(api->draw) || !api->draw) return NULL;
    d = api->draw();
    if (!d || d->abi_major != G6_DRAW_ABI_MAJOR || d->size < sizeof(g6_draw_api)) return NULL;
    return d;
}

/* The input table, or NULL when the runtime predates API 0.5 or its input ABI major differs. */
static inline const g6_input_api* g6_input_get(const g6_host_api* api) {
    const g6_input_api* in;
    if (!api || api->size < offsetof(g6_host_api, input) + sizeof(api->input) || !api->input) return NULL;
    in = api->input();
    if (!in || in->abi_major != G6_INPUT_ABI_MAJOR || in->size < G6_INPUT_API_SIZE_1_0) return NULL;
    return in;
}

/* The settings table, or NULL when the runtime predates API 0.8, has no settings, or its ABI major differs. */
static inline const g6_settings_api* g6_settings_get(const g6_host_api* api) {
    const g6_settings_api* s;
    if (!api || api->size < offsetof(g6_host_api, settings) + sizeof(api->settings) || !api->settings) return NULL;
    s = api->settings();
    if (!s || s->abi_major != G6_SETTINGS_ABI_MAJOR || s->size < sizeof(g6_settings_api)) return NULL;
    return s;
}

/* The UI table, or NULL when the runtime predates API 0.3 or its UI ABI major differs. */
static inline const g6_ui_api* g6_ui_get(const g6_host_api* api) {
    const g6_ui_api* ui;
    if (!api || api->size < offsetof(g6_host_api, ui) + sizeof(api->ui) || !api->ui) return NULL;
    ui = api->ui();
    if (!ui || ui->abi_major != G6_UI_ABI_MAJOR || ui->size < G6_UI_API_SIZE_1_0) return NULL;
    return ui;
}

/* ------------------------------------------------------------------------- */
/* Plugin entry points (a plugin DLL exports these)                          */
/* ------------------------------------------------------------------------- */
typedef struct g6_plugin_info {
    uint32_t    size;
    const char* name;
    const char* version;
    uint16_t    api_major;                  /* must equal G6_API_VERSION_MAJOR */
    uint16_t    api_minor;
} g6_plugin_info;

typedef const g6_plugin_info* (G6_CALL *g6_plugin_query_fn)(void);           /* "g6_plugin_query" */
typedef g6_status            (G6_CALL *g6_plugin_load_fn)(const g6_host_api*); /* "g6_plugin_load"  */
typedef void                 (G6_CALL *g6_plugin_unload_fn)(void);            /* "g6_plugin_unload"*/
/* Optional (API 0.2): the stop event. The runtime calls it once per loaded plugin before g6_plugin_unload,
   from a script fiber on the game script thread while ticks still run, so natives work there; the plugin
   switches its features off (toggles, spawned entities) without waiting (script_wait is not allowed to
   delay shutdown). When no script tick arrives in time (game paused or exiting), the runtime calls it from
   the shutdown thread instead, where natives return G6_E_NOT_ON_SCRIPT_THREAD. Plugins without the
   export are unloaded as before. */
typedef void                 (G6_CALL *g6_plugin_stop_fn)(void);              /* "g6_plugin_stop"  */

/* ------------------------------------------------------------------------- */
/* Runtime exports (the runtime DLL itself; used by embedded language hosts) */
/* ------------------------------------------------------------------------- */
G6_EXPORT const g6_host_api* G6_CALL g6_get_host_api(void);
G6_EXPORT const char*        G6_CALL g6_status_str(g6_status s);

/* Mock backend only: register a fake native implementation for offline tests. */
typedef void (G6_CALL *g6_mock_native_fn)(g6_native_call* call, void* user);
G6_EXPORT g6_status G6_CALL g6_mock_register_native(uint64_t hash, g6_mock_native_fn fn, void* user);
/* Mock backend only: advance the fake game clock and run every script tick once. */
G6_EXPORT g6_status G6_CALL g6_mock_step(uint32_t elapsed_ms);
/* Mock backend only: the UI layer records instead of drawing (sdk/docs/script_layer.md, "Mock UI").
   g6_mock_ui_frame runs every registered frame callback once (menu open unless set otherwise) and
   returns the number of callbacks run; g6_mock_ui_transcript is that frame's calls, one per line
   ("begin Trainer", "checkbox God mode = 1", ...). click/set queue one interaction for the next widget
   with exactly that label: click = button returns 1, checkbox flips, tree node/tab opens; set = the value
   ("1"/"0", a number, text, a combo index or "r,g,b,a"). Unbalanced begin/end in a callback counts in
   g6_mock_ui_errors and is logged at ERROR. */
G6_EXPORT int32_t     G6_CALL g6_mock_ui_frame(void);
G6_EXPORT const char* G6_CALL g6_mock_ui_transcript(void);
G6_EXPORT g6_status   G6_CALL g6_mock_ui_click(const char* label);
G6_EXPORT g6_status   G6_CALL g6_mock_ui_set(const char* label, const char* value);
G6_EXPORT void        G6_CALL g6_mock_ui_set_menu_open(int32_t open);
G6_EXPORT int32_t     G6_CALL g6_mock_ui_pending(void);   /* queued interactions not consumed yet */
G6_EXPORT int32_t     G6_CALL g6_mock_ui_errors(void);
G6_EXPORT int32_t     G6_CALL g6_mock_ui_registered(void);
/* Mock backend only: the input layer (sdk/docs/input.md, "Offline"). The snapshot of a tick is taken at the first
   input query of that tick (or in g6_mock_step when nothing asked), from what these set. Pad slot 0 starts connected
   and idle, slots 1-3 empty; no key down; gate 0; no page; no ini file. */
G6_EXPORT g6_status   G6_CALL g6_mock_input_set_pad(uint32_t slot, const g6_pad_state* state);  /* NULL = unplugged */
G6_EXPORT g6_status   G6_CALL g6_mock_input_set_key(uint32_t vk, int32_t down);
G6_EXPORT void        G6_CALL g6_mock_input_set_gate(uint32_t gate);       /* G6_INPUT_GATE_* */
G6_EXPORT g6_status   G6_CALL g6_mock_input_config(const char* ini_path);  /* NULL = none; read now when the file exists */
/* Simulates LarpCity's shared page (docs/larp_input_page_v2.md) in mock memory: present = magic, version 1,
   ext_magic, ext_version 1. The runtime side (claims, injection) then writes it; read it back with page_ptr. */
G6_EXPORT void        G6_CALL g6_mock_input_page(int32_t present);
G6_EXPORT void*       G6_CALL g6_mock_input_page_ptr(void);               /* NULL while absent */
/* Extension 2 of the simulated page (input ABI 1.2): set its ext_version (1 at present); tap marks `vk` in keys_pressed
   (0x100) as LarpCity's 8 ms poll does, so the next snapshot reads it down for one frame. Nothing while absent. */
G6_EXPORT void        G6_CALL g6_mock_input_page_version(uint32_t ext_version);
G6_EXPORT void        G6_CALL g6_mock_input_page_tap(uint32_t vk);
G6_EXPORT uint32_t    G6_CALL g6_mock_input_disables(void);                /* claim DISABLE_CONTROL_ACTION calls so far */
G6_EXPORT void        G6_CALL g6_mock_input_reset(void);                   /* everything back to the start state */
/* Mock backend only: the player's vehicle and the mock car's drivetrain (sdk/docs/vehicle.md, "Mock car"; the model is
   runtime/src/g6_vehicle_sim.h, not GTA VI's). The player starts on foot, in play. vehicle_seat: seat is a
   g6_vehicle_seat; vehicle a nonzero number naming the vehicle (the mock worlds pass its entity handle): a number not
   seen before is a new car at rest, the same number is the same car again; aircraft 1 for a plane or helicopter.
   G6_SEAT_NONE puts the player on foot (vehicle ignored); the car keeps being simulated. pause: the game's pause flag
   (out of play, physics stopped, the clock and target lapses go on). pedal: the player's drive input -1..1 (negative
   brakes while rolling forward, and is a negative drive input near a standstill, as the game's drive task does).
   drivetrain_enable 0: the drivetrain is unavailable, as with [drivetrain] enable=0 (the default is available). The
   car is simulated in g6_mock_step after the tick's scripts, in substeps of at most 4 ms. */
G6_EXPORT g6_status   G6_CALL g6_mock_vehicle_seat(int32_t seat, uint64_t vehicle, int32_t aircraft);
G6_EXPORT void        G6_CALL g6_mock_vehicle_pause(int32_t paused);
G6_EXPORT void        G6_CALL g6_mock_vehicle_pedal(float drive);
G6_EXPORT void        G6_CALL g6_mock_drivetrain_enable(int32_t on);
G6_EXPORT void        G6_CALL g6_mock_vehicle_clutch_mode(int32_t mode);   /* the car's own clutch mode 0..4 (default 1) */
G6_EXPORT double      G6_CALL g6_mock_vehicle_speed(void);                 /* m/s of the car the player is in (or was) */
G6_EXPORT void        G6_CALL g6_mock_vehicle_reset(void);                 /* on foot, no car, available, no pause */
/* Mock draw (sdk/docs/draw.md, "Offline"): the real draw engine and GDI text, recording instead of drawing. Every
   g6_mock_step starts a draw frame; the transcript is what was drawn since, one entry per line in canvas units:
   "rect X Y W H #RRGGBBAA", "text \"...\" X Y W H", "image N X Y W H #RRGGBBAA [uv ...] [rot DEG]", "layer N". */
G6_EXPORT const char* G6_CALL g6_mock_draw_transcript(void);
G6_EXPORT void        G6_CALL g6_mock_draw_screen(uint32_t pixel_w, uint32_t pixel_h);   /* the game's pixel size */
G6_EXPORT uint32_t    G6_CALL g6_mock_draw_live_images(void);   /* textures made and not yet released */
G6_EXPORT void        G6_CALL g6_mock_draw_reset(void);
/* A picture of the last frame's drawing (1920 x 1080, 32-bit BMP) over `background` (0xRRGGBBAA) or, when `under` is
   not NULL, over that picture (1920*1080 RGBA bytes). Rotation is not drawn. For previewing a UI offline. */
G6_EXPORT g6_status   G6_CALL g6_mock_draw_save_bmp(const char* path, uint32_t background, const uint8_t* under);
/* Mock inventory (sdk/docs/inventory.md, "Mock"): inventories 0xC0000001 (local player) and 0xC0000002, the
   balances, two owned cars (vehicle ids 101, 102; item ids and GUIDs are mock values), decorators on vehicle handles,
   the can_store answer. reset puts all of it back. set_balance creates an inventory id it does not know. */
G6_EXPORT void        G6_CALL g6_mock_inventory_reset(void);
G6_EXPORT g6_status   G6_CALL g6_mock_inventory_set_balance(uint32_t id, uint32_t slot, int64_t value);
G6_EXPORT void        G6_CALL g6_mock_inventory_clear_cars(void);
G6_EXPORT g6_status   G6_CALL g6_mock_inventory_add_car(uint32_t vehicle_id, uint32_t estate, uint32_t car_slot);
G6_EXPORT g6_status   G6_CALL g6_mock_inventory_decorate(uint64_t vehicle_lo, uint32_t vehicle_id);   /* 0 removes */
G6_EXPORT void        G6_CALL g6_mock_inventory_store_answer(int32_t can, int32_t reason);
G6_EXPORT void        G6_CALL g6_mock_inventory_enable(int32_t on);
/* Mock UI apps (sdk/docs/ui_apps.md, "Offline"): a fake app registry. It starts with G6_APP_CELLPHONE and
   G6_APP_SHOP_MENU registered, inactive, state = the app id (empty stack). app_set registers an app when new and sets
   it: active, running (only while active) and state (0 = the app id, an empty stack; any other value = one entry).
   launch / close change the same record (launch: active, running, state = entry point or the app id; close:
   inactive; refused inside a UI frame callback with G6_E_NOT_ON_SCRIPT_THREAD, as the mock refuses natives) and log "ui_apps: launch <app> entry <entry>" / "ui_apps: close <app>" at INFO, source
   "mock-ui-apps". calls 0 refuses launch / close with G6_E_NOT_IMPLEMENTED as [ui_apps] calls=0 does in game (the
   mock default is 1). */
G6_EXPORT g6_status   G6_CALL g6_mock_ui_app_set(uint32_t app, int32_t active, int32_t running, uint32_t state);
G6_EXPORT g6_status   G6_CALL g6_mock_ui_app_remove(uint32_t app);
G6_EXPORT void        G6_CALL g6_mock_ui_apps_calls(int32_t on);
G6_EXPORT void        G6_CALL g6_mock_ui_apps_reset(void);

/* ------------------------------------------------------------------------- */
/* Header-only helpers                                                       */
/* ------------------------------------------------------------------------- */
static inline uint64_t g6_arg_int(int64_t v)   { return (uint64_t)v; }
static inline uint64_t g6_arg_u64(uint64_t v)  { return v; }
static inline uint64_t g6_arg_u32(uint32_t v)  { return (uint64_t)v; }
static inline uint64_t g6_arg_bool(int v)      { return v ? 1u : 0u; }
static inline uint64_t g6_arg_float(float f)   { union { float f; uint32_t u; } c; c.f = f; return (uint64_t)c.u; }
static inline uint64_t g6_arg_ptr(const void* p){ return (uint64_t)(uintptr_t)p; }
static inline float    g6_ret_float(uint64_t s){ union { float f; uint32_t u; } c; c.u = (uint32_t)s; return c.f; }
/* Packed 16-byte Vector3 return {x,y,z,w}: x,y in ret[0], z in the low half of ret[1]. */
static inline g6_vec3  g6_ret_vec3_packed(const uint64_t* r) {
    g6_vec3 v; v.x = g6_ret_float(r[0]); v.y = g6_ret_float(r[0] >> 32); v.z = g6_ret_float(r[1]); return v;
}
static inline void     g6_set_vec3_packed(uint64_t* r, g6_vec3 v) {
    r[0] = g6_arg_float(v.x) | (g6_arg_float(v.y) << 32); r[1] = g6_arg_float(v.z);
}
/* Packed Vector3 *argument* ('w'): the same 16 bytes as a return, in two consecutive arg slots. */
static inline uint64_t g6_arg_vec3_lo(g6_vec3 v) { return g6_arg_float(v.x) | (g6_arg_float(v.y) << 32); }
static inline uint64_t g6_arg_vec3_hi(g6_vec3 v) { return g6_arg_float(v.z); }
static inline void     g6_arg_vec3_packed(uint64_t* slots, g6_vec3 v) { slots[0] = g6_arg_vec3_lo(v); slots[1] = g6_arg_vec3_hi(v); }
/* Read a packed Vector3 argument back (mock handlers): slots[0..1] as written by g6_arg_vec3_packed. */
static inline g6_vec3  g6_slots_vec3_packed(const uint64_t* slots) { return g6_ret_vec3_packed(slots); }
static inline g6_vec3  g6_vec3_from_packed(const g6_vec3_packed* p) { g6_vec3 v; v.x = p->x; v.y = p->y; v.z = p->z; return v; }
static inline int      g6_entity_valid(g6_entity e) { return e.lo != 0; }
static inline g6_entity g6_entity_make(uint64_t lo, uint64_t hi) { g6_entity e; e.lo = lo; e.hi = hi; return e; }
/* The scenario-point producers store 16 zero bytes when there is no point (G-099, sdk/docs/native-signatures.md). */
static inline int      g6_handle16_valid(g6_handle16 h) { return (h.lo | h.hi) != 0; }

/* Jenkins one-at-a-time hash as used by RAGE (GET_HASH_KEY): ASCII-lowercased. */
static inline uint32_t g6_joaat(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        h += c; h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

/* GTA VI model key of a model name (gap G-131, findings/phase5/42_spawning.md §7): the first 64-bit word of
 * MurmurHash3_x64_128 (seed 0) over the name's bytes after the game's normalisation (exe 0x144f66de0: A-Z
 * lower-cased, backslash -> '/'). This is the archive name64; e.g. "enduro" -> 0xC63881012176A9D4. Model natives whose
 * handler compares the full qword take it as a uint64_t (signature code 'm'); 32-bit joaat (g6_joaat) is not a model
 * key in GTA VI. */
static inline uint64_t g6_model_key_rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t g6_model_key_fmix(uint64_t k) {
    k ^= k >> 33; k *= 0xFF51AFD7ED558CCDull; k ^= k >> 33; k *= 0xC4CEB9FE1A85EC53ull; k ^= k >> 33;
    return k;
}
static inline unsigned char g6_model_key_norm(unsigned char c) {
    return (unsigned char)((c >= 'A' && c <= 'Z') ? (c | 0x20) : (c == '\\' ? '/' : c));
}
static inline uint64_t g6_model_key_n(const char* s, size_t n) {
    const uint64_t c1 = 0x87C37B91114253D5ull, c2 = 0x4CF5AD432745937Full;
    const unsigned char* p = (const unsigned char*)s;
    uint64_t h1 = 0, h2 = 0, k1, k2;
    size_t i, j;
    for (i = 0; i + 16 <= n; i += 16) {
        k1 = 0; k2 = 0;
        for (j = 0; j < 8; ++j) {
            k1 |= (uint64_t)g6_model_key_norm(p[i + j]) << (8 * j);
            k2 |= (uint64_t)g6_model_key_norm(p[i + 8 + j]) << (8 * j);
        }
        k1 *= c1; k1 = g6_model_key_rotl(k1, 31); k1 *= c2; h1 ^= k1;
        h1 = g6_model_key_rotl(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52DCE729;
        k2 *= c2; k2 = g6_model_key_rotl(k2, 33); k2 *= c1; h2 ^= k2;
        h2 = g6_model_key_rotl(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495AB5;
    }
    k1 = 0; k2 = 0;
    for (j = 0; i + j < n; ++j) {
        const uint64_t b = g6_model_key_norm(p[i + j]);
        if (j < 8) k1 |= b << (8 * j); else k2 |= b << (8 * (j - 8));
    }
    if (n - i > 8) { k2 *= c2; k2 = g6_model_key_rotl(k2, 33); k2 *= c1; h2 ^= k2; }
    if (n - i > 0) { k1 *= c1; k1 = g6_model_key_rotl(k1, 31); k1 *= c2; h1 ^= k1; }
    h1 ^= (uint64_t)n; h2 ^= (uint64_t)n;
    h1 += h2; h2 += h1;
    h1 = g6_model_key_fmix(h1); h2 = g6_model_key_fmix(h2);
    return h1 + h2;
}
static inline uint64_t g6_model_key(const char* s) {
    size_t n = 0;
    while (s[n]) ++n;
    return g6_model_key_n(s, n);
}

#ifdef __cplusplus
}
#endif
#endif /* GTA6MOD_H */
