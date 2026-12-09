/*
 * g6_draw_engine.h — the draw layer's pure logic (gta6mod.h "Draw layer", sdk/docs/draw.md), shared by
 * gta6mod_mock.dll (runtime/src/mock_backend.c) and gta6mod_runtime.dll (runtime/loader/src/draw.cpp).
 *
 * The engine owns: the 1920x1080 canvas -> the game's normalized screen units, colour unpacking, the per-frame
 * item budget, the image table (handles with generations, owners, delayed release), the text-image cache, and
 * the 14-byte texture description the game's texture factory takes. It makes no OS calls and touches no game
 * memory: the caller supplies a g6de_backend that creates, queues and releases textures and rasterises text.
 *
 * Why releases wait: the game's draw list stores a bare texture pointer (no reference). The render thread draws
 * the list of the PREVIOUS update frame while the next one is filled, so a texture queued in frame N may still be
 * read during frame N+1. A texture is released only when it was not queued for G6DE_RELEASE_DELAY frames.
 *
 * Header-only, C11 and C++20: functions are `static inline`.
 */
#ifndef G6_DRAW_ENGINE_H
#define G6_DRAW_ENGINE_H

#include "gta6mod/gta6mod.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define G6DE_MAX_IMAGES        1024u   /* images alive at once, plugin images and cached text together */
#define G6DE_MAX_TEXT_CACHE    512u
#define G6DE_MAX_SIDE          4096u   /* image width / height limit */
#define G6DE_MAX_TEXT_BYTES    1024u   /* longest UTF-8 text drawn at once */
#define G6DE_RELEASE_DELAY     4u      /* frames a texture must go unused before it is released */
#define G6DE_TEXT_TTL          120u    /* frames a cached text image survives without being drawn (~2 s at 60) */
#define G6DE_GAME_LIST_SIZE    400u    /* the game's script draw list (0x1429e31f0: 400 entries of 0x50 bytes) */
#define G6DE_DEFAULT_ITEMS     200u
#define G6DE_DEFAULT_FONT      "Segoe UI"
#define G6DE_DEFAULT_HEIGHT    32.0f
#define G6DE_MIN_PX            6
#define G6DE_MAX_PX            512
#define G6DE_FORMAT_RGBA8      0x1cu   /* DXGI_FORMAT_R8G8B8A8_UNORM, as the engine's 1x1 texture (0x145c39630) */

/* ------------------------------------------------------------ texture description (0x14501f4a0's output)
 * +0 u16 width, +2 u16 height, +4 u16 depth/array (1), +6 u8 dimension (1 = 2D), +7 u8 format, +8 u8 (0xff),
 * +9 u8 (0), +0xa u8 mips (1), +0xb u8 / +0xc u8 format-class flags (0 for RGBA8), +0xd u8 0. */
typedef struct g6de_tex_desc { uint8_t b[16]; } g6de_tex_desc;

static inline void g6de_desc_rgba8(g6de_tex_desc* d, uint32_t w, uint32_t h) {
    memset(d->b, 0, sizeof d->b);
    d->b[0] = (uint8_t)(w & 0xFF); d->b[1] = (uint8_t)(w >> 8);
    d->b[2] = (uint8_t)(h & 0xFF); d->b[3] = (uint8_t)(h >> 8);
    d->b[4] = 1;                 /* +4 depth/array (the builder's 8th argument) */
    d->b[6] = 1;                 /* +6 dimension 2D (9th argument) */
    d->b[7] = G6DE_FORMAT_RGBA8; /* +7 format (2nd argument) */
    d->b[8] = 0xFF;              /* +8 (7th argument, 0xff in every engine call seen) */
    d->b[9] = 0;                 /* +9 (6th argument) */
    d->b[0xa] = 1;               /* +0xa mips (5th argument) */
    /* +0xb = ((format < 0x38 && bit set in 0x80010000100000) || format == 0x76) || (arg6 - 1) < 0xd -> 0 for
       RGBA8 with arg6 = 0; +0xc = format == 0x76 || format == 0x14 -> 0; +0xd = 0 */
}

/* ------------------------------------------------------------ colours and geometry */
typedef struct g6de_rgba { uint8_t r, g, b, a; } g6de_rgba;

static inline g6de_rgba g6de_unpack(uint32_t c) {
    g6de_rgba o;
    o.r = (uint8_t)(c >> 24); o.g = (uint8_t)(c >> 16); o.b = (uint8_t)(c >> 8); o.a = (uint8_t)c;
    return o;
}

/* One draw-list entry in the game's units: centre and size in 0..1 of the screen, heading in radians. */
typedef struct g6de_quad {
    float cx, cy, w, h;
    float heading_rad;
    float u0, v0, u1, v1;
    g6de_rgba color;
} g6de_quad;

static inline int g6de_finite(float v) { return isfinite(v) ? 1 : 0; }

/* Canvas rectangle (top-left, size) -> quad. 0 when a value is not finite, a size is not positive, or the
   rectangle lies entirely off the canvas (it would draw nothing). */
static inline int g6de_place(float x, float y, float w, float h, float rot_deg, g6de_quad* q) {
    if (!g6de_finite(x) || !g6de_finite(y) || !g6de_finite(w) || !g6de_finite(h) || !g6de_finite(rot_deg)) return 0;
    if (!(w > 0.0f) || !(h > 0.0f)) return 0;
    if (w > 1.0e6f || h > 1.0e6f || fabsf(x) > 1.0e6f || fabsf(y) > 1.0e6f) return 0;
    if (rot_deg == 0.0f && (x + w <= 0.0f || y + h <= 0.0f || x >= G6_DRAW_CANVAS_W || y >= G6_DRAW_CANVAS_H)) return 0;
    q->cx = (x + w * 0.5f) / G6_DRAW_CANVAS_W;
    q->cy = (y + h * 0.5f) / G6_DRAW_CANVAS_H;
    q->w = w / G6_DRAW_CANVAS_W;
    q->h = h / G6_DRAW_CANVAS_H;
    q->heading_rad = rot_deg * 0.017453292519943295f;
    q->u0 = 0.0f; q->v0 = 0.0f; q->u1 = 1.0f; q->v1 = 1.0f;
    return 1;
}

/* ------------------------------------------------------------ backend */
typedef struct g6de_bitmap {
    uint32_t w, h;       /* pixels */
    uint8_t* rgba;       /* w*h*4 bytes, rows packed; owned by the backend (free with raster_free) */
} g6de_bitmap;

typedef struct g6de_font {
    char     family[64];
    int32_t  px;         /* line height in real pixels */
    int32_t  weight;     /* 100..900 */
    uint32_t flags;      /* G6_DRAW_TEXT_ITALIC / SHADOW / CENTER / RIGHT */
    int32_t  shadow_px;  /* shadow offset in real pixels */
} g6de_font;

typedef struct g6de_backend {
    void* user;
    /* 1 = *tex is a texture the game can draw; pixels are R,G,B,A bytes, `pitch` bytes per row. */
    int  (*create)(void* user, uint32_t w, uint32_t h, const uint8_t* rgba, uint32_t pitch, void** tex);
    void (*release)(void* user, void* tex);
    /* 1 = queued; tex NULL = a flat-colour rectangle. */
    int  (*queue)(void* user, void* tex, const g6de_quad* q);
    /* 1 = done; layer -1 restores nothing (the game resets the order every frame). */
    int  (*set_layer)(void* user, int32_t layer);
    /* Text -> bitmap in colour `color` (straight alpha). measure_only: only w and h are set (rgba NULL).
       1 = ok. */
    int  (*raster)(void* user, const char* utf8, const g6de_font* f, g6de_rgba color, int measure_only, g6de_bitmap* out);
    void (*raster_free)(void* user, g6de_bitmap* bm);
} g6de_backend;

/* ------------------------------------------------------------ state */
#define G6DE_IMG_FREE     0u
#define G6DE_IMG_LIVE     1u   /* usable */
#define G6DE_IMG_DOOMED   2u   /* destroyed by its owner or evicted; released after the delay */

typedef struct g6de_slot {
    uint32_t state;
    uint16_t gen;          /* handle = (gen << 16) | (index + 1) */
    uint16_t is_text;
    void*    tex;
    void*    owner;
    uint32_t w, h;         /* pixels */
    uint64_t last_queued;  /* frame of the last queue, or UINT64_MAX = never */
    uint64_t doomed_at;
} g6de_slot;

typedef struct g6de_text_entry {
    uint64_t key;          /* 0 = empty */
    uint32_t image;        /* handle */
    uint32_t _pad;
    float    cw, ch;       /* size in canvas units */
    uint64_t last_used;
} g6de_text_entry;

typedef struct g6de_stats {
    uint64_t queued, dropped_budget, dropped_backend, created, released, create_failed, text_hits, text_misses;
    uint64_t leaked;       /* textures still possibly in use at shutdown, not released */
} g6de_stats;

typedef struct g6de_engine {
    g6de_backend be;
    uint32_t max_items;
    uint32_t used;         /* items this frame */
    uint64_t frame;
    uint32_t pixel_w, pixel_h;
    float    scale;        /* text image pixels per canvas unit: pixel_h / 1080, never under 1 (see g6de_set_screen) */
    int32_t  layer;        /* last layer set this frame (-1 = untouched) */
    g6de_slot images[G6DE_MAX_IMAGES];
    g6de_text_entry text[G6DE_MAX_TEXT_CACHE];
    g6de_stats stats;
} g6de_engine;

/* ------------------------------------------------------------ setup */
static inline void g6de_set_screen(g6de_engine* e, uint32_t pw, uint32_t ph) {
    if (pw < 320 || ph < 200 || pw > 16384 || ph > 16384) { pw = 1920; ph = 1080; }
    e->pixel_w = pw;
    e->pixel_h = ph;
    /* The size the game reports can be its render size under an upscaler (960x544 for a 1920x1080 picture, measured
       under LarpCity as Series S, 2026-12-08) while its 2D list is drawn at the output size: text made at that scale
       is soft. Text images are therefore never made smaller than canvas size. */
    e->scale = (float)ph / G6_DRAW_CANVAS_H;
    if (e->scale < 1.0f) e->scale = 1.0f;
}

static inline void g6de_init(g6de_engine* e, const g6de_backend* be, uint32_t max_items) {
    memset(e, 0, sizeof *e);
    if (be) e->be = *be;
    if (max_items == 0) max_items = G6DE_DEFAULT_ITEMS;
    if (max_items > G6DE_GAME_LIST_SIZE - 20u) max_items = G6DE_GAME_LIST_SIZE - 20u;   /* leave the game some room */
    e->max_items = max_items;
    e->layer = -1;
    for (uint32_t i = 0; i < G6DE_MAX_IMAGES; ++i) e->images[i].gen = 1;
    g6de_set_screen(e, 1920, 1080);
}

/* ------------------------------------------------------------ images */
static inline g6de_slot* g6de_lookup(g6de_engine* e, uint32_t handle) {
    const uint32_t idx = (handle & 0xFFFFu);
    if (idx == 0 || idx > G6DE_MAX_IMAGES) return NULL;
    g6de_slot* im = &e->images[idx - 1];
    if (im->state != G6DE_IMG_LIVE || im->gen != (uint16_t)(handle >> 16)) return NULL;
    return im;
}

static inline void g6de_doom(g6de_engine* e, g6de_slot* im) {
    if (im->state != G6DE_IMG_LIVE) return;
    im->state = G6DE_IMG_DOOMED;
    im->doomed_at = e->frame;
}

/* Release doomed images that went unqueued long enough. force: release every doomed image now (only when the
   game no longer draws anything of ours); images queued within the delay are then counted as leaked. */
static inline void g6de_collect(g6de_engine* e, int force) {
    for (uint32_t i = 0; i < G6DE_MAX_IMAGES; ++i) {
        g6de_slot* im = &e->images[i];
        if (im->state != G6DE_IMG_DOOMED) continue;
        const int recent = im->last_queued != UINT64_MAX && im->last_queued + G6DE_RELEASE_DELAY > e->frame;
        if (recent && !force) continue;
        if (recent && force) {
            e->stats.leaked++;
        } else if (im->tex && e->be.release) {
            e->be.release(e->be.user, im->tex);
            e->stats.released++;
        }
        im->tex = NULL;
        im->state = G6DE_IMG_FREE;
        im->owner = NULL;
        im->gen = (uint16_t)(im->gen + 1u);
        if (im->gen == 0) im->gen = 1;   /* a handle never has generation 0 */
    }
}

static inline g6_status g6de_image_create(g6de_engine* e, void* owner, uint32_t w, uint32_t h, const void* rgba,
                                          uint32_t stride, int is_text, uint32_t* out) {
    if (!out) return G6_E_INVALID_ARG;
    *out = 0;
    if (!rgba || w == 0 || h == 0 || w > G6DE_MAX_SIDE || h > G6DE_MAX_SIDE) return G6_E_INVALID_ARG;
    if (stride == 0) stride = w * 4u;
    if (stride < w * 4u) return G6_E_INVALID_ARG;
    if (!e->be.create) return G6_E_NOT_IMPLEMENTED;
    g6de_slot* slot = NULL;
    uint32_t idx = 0;
    for (uint32_t i = 0; i < G6DE_MAX_IMAGES; ++i) {
        if (e->images[i].state == G6DE_IMG_FREE) { slot = &e->images[i]; idx = i; break; }
    }
    if (!slot) {
        g6de_collect(e, 0);
        for (uint32_t i = 0; i < G6DE_MAX_IMAGES; ++i) {
            if (e->images[i].state == G6DE_IMG_FREE) { slot = &e->images[i]; idx = i; break; }
        }
        if (!slot) return G6_E_INTERNAL;
    }
    void* tex = NULL;
    if (!e->be.create(e->be.user, w, h, (const uint8_t*)rgba, stride, &tex) || !tex) {
        e->stats.create_failed++;
        return G6_E_INTERNAL;
    }
    slot->state = G6DE_IMG_LIVE;
    slot->is_text = (uint16_t)(is_text ? 1 : 0);
    slot->tex = tex;
    slot->owner = owner;
    slot->w = w;
    slot->h = h;
    slot->last_queued = UINT64_MAX;
    slot->doomed_at = 0;
    e->stats.created++;
    *out = ((uint32_t)slot->gen << 16) | (idx + 1u);
    return G6_OK;
}

static inline g6_status g6de_image_destroy(g6de_engine* e, uint32_t handle) {
    g6de_slot* im = g6de_lookup(e, handle);
    if (!im || im->is_text) return G6_E_INVALID_ARG;
    g6de_doom(e, im);
    return G6_OK;
}

/* Plugin unload: its images go (released after the delay). */
static inline void g6de_unregister_owner(g6de_engine* e, void* owner) {
    if (!owner) return;
    for (uint32_t i = 0; i < G6DE_MAX_IMAGES; ++i) {
        g6de_slot* im = &e->images[i];
        if (im->state == G6DE_IMG_LIVE && !im->is_text && im->owner == owner) g6de_doom(e, im);
    }
}

/* ------------------------------------------------------------ frame */
/* Once per script tick, before any plugin draws. */
static inline void g6de_frame_begin(g6de_engine* e, uint64_t frame) {
    e->frame = frame;
    e->used = 0;
    e->layer = -1;
    for (uint32_t i = 0; i < G6DE_MAX_TEXT_CACHE; ++i) {
        g6de_text_entry* t = &e->text[i];
        if (t->key && t->last_used + G6DE_TEXT_TTL < frame) {
            g6de_slot* im = g6de_lookup(e, t->image);
            if (im) g6de_doom(e, im);
            memset(t, 0, sizeof *t);
        }
    }
    g6de_collect(e, 0);
}

static inline uint32_t g6de_items_left(const g6de_engine* e) { return e->used < e->max_items ? e->max_items - e->used : 0; }

static inline g6_status g6de_queue(g6de_engine* e, void* tex, const g6de_quad* q) {
    if (e->used >= e->max_items) { e->stats.dropped_budget++; return G6_E_INTERNAL; }
    if (!e->be.queue || !e->be.queue(e->be.user, tex, q)) { e->stats.dropped_backend++; return G6_E_INTERNAL; }
    e->used++;
    e->stats.queued++;
    return G6_OK;
}

/* ------------------------------------------------------------ drawing */
static inline g6_status g6de_rect(g6de_engine* e, float x, float y, float w, float h, uint32_t rgba) {
    g6de_quad q;
    if (!g6de_finite(x) || !g6de_finite(y) || !g6de_finite(w) || !g6de_finite(h)) return G6_E_INVALID_ARG;
    if ((rgba & 0xFFu) == 0) return G6_OK;            /* invisible */
    if (!g6de_place(x, y, w, h, 0.0f, &q)) return (w > 0.0f && h > 0.0f) ? G6_OK : G6_E_INVALID_ARG;
    q.color = g6de_unpack(rgba);
    return g6de_queue(e, NULL, &q);
}

static inline g6_status g6de_sprite(g6de_engine* e, uint32_t handle, const g6_draw_sprite* s) {
    g6de_slot* im = g6de_lookup(e, handle);
    g6de_quad q;
    if (!im || !s || s->size < sizeof(g6_draw_sprite)) return G6_E_INVALID_ARG;
    if (!g6de_finite(s->u0) || !g6de_finite(s->v0) || !g6de_finite(s->u1) || !g6de_finite(s->v1)) return G6_E_INVALID_ARG;
    if (!g6de_finite(s->x) || !g6de_finite(s->y) || !g6de_finite(s->w) || !g6de_finite(s->h) || !g6de_finite(s->rotation_deg))
        return G6_E_INVALID_ARG;
    if ((s->tint & 0xFFu) == 0) return G6_OK;
    if (!g6de_place(s->x, s->y, s->w, s->h, s->rotation_deg, &q)) return (s->w > 0.0f && s->h > 0.0f) ? G6_OK : G6_E_INVALID_ARG;
    q.u0 = s->u0; q.v0 = s->v0; q.u1 = s->u1; q.v1 = s->v1;
    q.color = g6de_unpack(s->tint);
    const g6_status st = g6de_queue(e, im->tex, &q);
    if (st == G6_OK) im->last_queued = e->frame;
    return st;
}

static inline g6_status g6de_image(g6de_engine* e, uint32_t handle, float x, float y, float w, float h, uint32_t tint) {
    g6_draw_sprite s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    s.x = x; s.y = y; s.w = w; s.h = h;
    s.u1 = 1.0f; s.v1 = 1.0f;
    s.tint = tint;
    return g6de_sprite(e, handle, &s);
}

/* ------------------------------------------------------------ text */
/* The style with defaults applied, in real pixels. 0 = invalid style. */
static inline int g6de_font_of(const g6de_engine* e, const g6_draw_text_style* st, g6de_font* f, uint32_t* align) {
    memset(f, 0, sizeof *f);
    float height = G6DE_DEFAULT_HEIGHT;
    uint32_t weight = 400, flags = 0;
    const char* family = G6DE_DEFAULT_FONT;
    if (st) {
        if (st->size < sizeof(g6_draw_text_style)) return 0;
        if (!g6de_finite(st->height)) return 0;
        if (st->height > 0.0f) height = st->height;
        if (st->weight) weight = st->weight;
        flags = st->flags;
        if (st->font && st->font[0]) family = st->font;
    }
    if (weight < 100 || weight > 900) return 0;
    if (strlen(family) >= sizeof f->family) return 0;
    float px = height * e->scale;
    if (px < (float)G6DE_MIN_PX) px = (float)G6DE_MIN_PX;
    if (px > (float)G6DE_MAX_PX) return 0;
    memcpy(f->family, family, strlen(family) + 1);
    f->px = (int32_t)(px + 0.5f);
    f->weight = (int32_t)weight;
    /* alignment also lines up the lines of multi-line text inside the image */
    f->flags = flags & (G6_DRAW_TEXT_ITALIC | G6_DRAW_TEXT_SHADOW | G6_DRAW_TEXT_CENTER | G6_DRAW_TEXT_RIGHT);
    f->shadow_px = (flags & G6_DRAW_TEXT_SHADOW) ? (int32_t)(2.0f * e->scale + 0.5f) : 0;
    if (f->shadow_px < 1 && (flags & G6_DRAW_TEXT_SHADOW)) f->shadow_px = 1;
    *align = flags & (G6_DRAW_TEXT_CENTER | G6_DRAW_TEXT_RIGHT);
    return 1;
}

static inline int g6de_text_ok(const char* s) {
    if (!s) return 0;
    const size_t n = strlen(s);
    return n > 0 && n <= G6DE_MAX_TEXT_BYTES;
}

/* FNV-1a 64 over the text and everything that changes its pixels. */
static inline uint64_t g6de_text_key(const char* s, const g6de_font* f, uint32_t rgba) {
    uint64_t h = 0xcbf29ce484222325ull;
#define G6DE_MIX(p, n) do { const uint8_t* _p = (const uint8_t*)(p); for (size_t _i = 0; _i < (n); ++_i) { h ^= _p[_i]; h *= 0x100000001b3ull; } } while (0)
    G6DE_MIX(s, strlen(s));
    G6DE_MIX("\x1f", 1);
    G6DE_MIX(f->family, strlen(f->family));
    G6DE_MIX(&f->px, sizeof f->px);
    G6DE_MIX(&f->weight, sizeof f->weight);
    G6DE_MIX(&f->flags, sizeof f->flags);
    G6DE_MIX(&f->shadow_px, sizeof f->shadow_px);
    G6DE_MIX(&rgba, sizeof rgba);
#undef G6DE_MIX
    return h ? h : 1;
}

static inline g6_status g6de_text_size(g6de_engine* e, const char* utf8, const g6_draw_text_style* st, float* w, float* h) {
    g6de_font f;
    uint32_t align = 0;
    g6de_bitmap bm;
    if (w) *w = 0.0f;
    if (h) *h = 0.0f;
    if (!g6de_text_ok(utf8) || !g6de_font_of(e, st, &f, &align)) return G6_E_INVALID_ARG;
    if (!e->be.raster) return G6_E_NOT_IMPLEMENTED;
    memset(&bm, 0, sizeof bm);
    if (!e->be.raster(e->be.user, utf8, &f, g6de_unpack(0xFFFFFFFFu), 1, &bm)) return G6_E_INTERNAL;
    if (w) *w = (float)bm.w / e->scale;
    if (h) *h = (float)bm.h / e->scale;
    return G6_OK;
}

static inline g6de_text_entry* g6de_text_find(g6de_engine* e, uint64_t key) {
    for (uint32_t i = 0; i < G6DE_MAX_TEXT_CACHE; ++i)
        if (e->text[i].key == key) return &e->text[i];
    return NULL;
}

static inline g6de_text_entry* g6de_text_slot(g6de_engine* e) {
    g6de_text_entry* oldest = NULL;
    for (uint32_t i = 0; i < G6DE_MAX_TEXT_CACHE; ++i) {
        g6de_text_entry* t = &e->text[i];
        if (!t->key) return t;
        if (t->last_used + 1 < e->frame && (!oldest || t->last_used < oldest->last_used)) oldest = t;
    }
    if (oldest) {   /* evict the least recently drawn entry (not drawn in this or the previous frame) */
        g6de_slot* im = g6de_lookup(e, oldest->image);
        if (im) g6de_doom(e, im);
        memset(oldest, 0, sizeof *oldest);
    }
    return oldest;
}

static inline g6_status g6de_text(g6de_engine* e, const char* utf8, float x, float y, uint32_t rgba, const g6_draw_text_style* st) {
    g6de_font f;
    uint32_t align = 0;
    if (!g6de_text_ok(utf8) || !g6de_finite(x) || !g6de_finite(y)) return G6_E_INVALID_ARG;
    if (!g6de_font_of(e, st, &f, &align)) return G6_E_INVALID_ARG;
    if ((rgba & 0xFFu) == 0) return G6_OK;
    if (!e->be.raster) return G6_E_NOT_IMPLEMENTED;
    if (g6de_items_left(e) == 0) { e->stats.dropped_budget++; return G6_E_INTERNAL; }
    const uint64_t key = g6de_text_key(utf8, &f, rgba);
    g6de_text_entry* t = g6de_text_find(e, key);
    if (t && !g6de_lookup(e, t->image)) { memset(t, 0, sizeof *t); t = NULL; }
    if (t) {
        e->stats.text_hits++;
    } else {
        g6de_bitmap bm;
        uint32_t img = 0;
        memset(&bm, 0, sizeof bm);
        e->stats.text_misses++;
        if (!e->be.raster(e->be.user, utf8, &f, g6de_unpack(rgba), 0, &bm) || !bm.rgba) return G6_E_INTERNAL;
        const g6_status cs = g6de_image_create(e, NULL, bm.w, bm.h, bm.rgba, bm.w * 4u, 1, &img);
        const float cw = (float)bm.w / e->scale, ch = (float)bm.h / e->scale;
        if (e->be.raster_free) e->be.raster_free(e->be.user, &bm);
        if (cs != G6_OK) return cs;
        t = g6de_text_slot(e);
        if (!t) {   /* every entry was drawn this frame: draw once, uncached */
            g6de_slot* im = g6de_lookup(e, img);
            const g6_status st2 = g6de_image(e, img, align == G6_DRAW_TEXT_CENTER ? x - cw * 0.5f : align == G6_DRAW_TEXT_RIGHT ? x - cw : x,
                                             y, cw, ch, 0xFFFFFFFFu);
            if (im) g6de_doom(e, im);
            return st2;
        }
        t->key = key;
        t->image = img;
        t->cw = cw;
        t->ch = ch;
    }
    t->last_used = e->frame;
    float left = x;
    if (align == G6_DRAW_TEXT_CENTER) left = x - t->cw * 0.5f;
    else if (align == G6_DRAW_TEXT_RIGHT) left = x - t->cw;
    return g6de_image(e, t->image, left, y, t->cw, t->ch, 0xFFFFFFFFu);
}

/* Teardown, when nothing of ours will be queued again: every image is released, except those queued within the
   delay (the render thread may still read them; counted in stats.leaked and kept). */
static inline void g6de_shutdown(g6de_engine* e) {
    for (uint32_t i = 0; i < G6DE_MAX_IMAGES; ++i) g6de_doom(e, &e->images[i]);
    memset(e->text, 0, sizeof e->text);
    g6de_collect(e, 1);
}

#endif /* G6_DRAW_ENGINE_H */
