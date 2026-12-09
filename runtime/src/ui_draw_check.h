/* ui_draw_check.h: the input rules of the HUD drawing table (gta6mod.h "HUD drawing", sdk/docs/ui_draw.md), shared
 * by every implementation so they refuse exactly the same calls: g6ui.dll (runtime/loader/ui/g6ui.cpp), the C mock
 * (runtime/src/mock_backend.c) and the retained-program parser (runtime/src/ui_retained.cpp). The script layers
 * (gta6mod/ui_draw.py, the Luau host) check the same rules before they call, and raise.
 *
 * Every g6dc_check_* returns NULL when the call is acceptable, else a short reason for the log. C99 and C++. */
#ifndef G6_UI_DRAW_CHECK_H
#define G6_UI_DRAW_CHECK_H

#include "gta6mod/gta6mod.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

static inline int g6dc_finite(float v) { return isfinite(v) ? 1 : 0; }
static inline int g6dc_coord(float v) { return g6dc_finite(v) && fabsf(v) <= G6_UI_DRAW_MAX_COORD; }
static inline int g6dc_radius(float r) { return g6dc_finite(r) && r >= 0.f && r <= G6_UI_DRAW_MAX_COORD; }
static inline int g6dc_thickness(float t) { return g6dc_finite(t) && t > 0.f && t <= G6_UI_DRAW_MAX_THICKNESS; }
static inline int g6dc_angle(float a) { return g6dc_finite(a) && fabsf(a) <= G6_UI_DRAW_MAX_ANGLE; }
static inline int g6dc_segments(int32_t s) { return s == 0 || (s >= 3 && s <= G6_UI_DRAW_MAX_SEGMENTS); }
static inline int g6dc_text_size(float s) {
    return g6dc_finite(s) && (s == 0.f || (s >= 1.f && s <= G6_UI_DRAW_MAX_TEXT_SIZE));
}
static inline int g6dc_align(uint32_t a) { return (a & ~0xFu) == 0 && (a & 0x3u) != 0x3u && (a & 0xCu) != 0xCu; }

/* Byte length of `text` when it is at most G6_UI_DRAW_MAX_TEXT_BYTES long, else -1 (NULL: -1). */
static inline int32_t g6dc_text_len(const char* text) {
    int32_t n = 0;
    if (!text) return -1;
    while (text[n]) {
        if (++n > G6_UI_DRAW_MAX_TEXT_BYTES) return -1;
    }
    return n;
}

static inline const char* g6dc_check_layer(uint32_t layer) {
    return layer <= G6_UI_LAYER_FOREGROUND ? NULL : "unknown layer";
}
static inline const char* g6dc_check_rect4(float x0, float y0, float x1, float y1) {
    return g6dc_coord(x0) && g6dc_coord(y0) && g6dc_coord(x1) && g6dc_coord(y1) ? NULL : "coordinate not finite or out of range";
}
static inline const char* g6dc_check_line(float x0, float y0, float x1, float y1, float thickness) {
    if (g6dc_check_rect4(x0, y0, x1, y1)) return "coordinate not finite or out of range";
    return g6dc_thickness(thickness) ? NULL : "thickness not in (0, 256]";
}
static inline const char* g6dc_check_points(const g6_ui_vec2* p, int32_t count, int32_t min_count) {
    int32_t i;
    if (!p) return "points is NULL";
    if (count < min_count || count > G6_UI_DRAW_MAX_POINTS) return "point count out of range";
    for (i = 0; i < count; ++i)
        if (!g6dc_coord(p[i].x) || !g6dc_coord(p[i].y)) return "coordinate not finite or out of range";
    return NULL;
}
static inline const char* g6dc_check_polyline(const g6_ui_vec2* p, int32_t count, float thickness, uint32_t flags) {
    const char* why = g6dc_check_points(p, count, 2);
    if (why) return why;
    if (!g6dc_thickness(thickness)) return "thickness not in (0, 256]";
    return (flags & ~G6_UI_POLYLINE_CLOSED) ? "unknown polyline flag" : NULL;
}
static inline const char* g6dc_check_circle(float cx, float cy, float r, int32_t segments) {
    if (!g6dc_coord(cx) || !g6dc_coord(cy)) return "coordinate not finite or out of range";
    if (!g6dc_radius(r)) return "radius not finite or out of range";
    return g6dc_segments(segments) ? NULL : "segments not 0 or 3..512";
}
static inline const char* g6dc_check_arc(float cx, float cy, float r, float a0, float a1, int32_t segments) {
    const char* why = g6dc_check_circle(cx, cy, r, segments);
    if (why) return why;
    return g6dc_angle(a0) && g6dc_angle(a1) ? NULL : "angle not finite or out of range";
}
static inline const char* g6dc_check_ring(float cx, float cy, float r_inner, float r_outer, float a0, float a1,
                                          int32_t segments) {
    const char* why = g6dc_check_arc(cx, cy, r_outer, a0, a1, segments);
    if (why) return why;
    return g6dc_radius(r_inner) && r_inner < r_outer ? NULL : "inner radius not in [0, outer radius)";
}
static inline const char* g6dc_check_rect(float x0, float y0, float x1, float y1, float rounding) {
    if (g6dc_check_rect4(x0, y0, x1, y1)) return "coordinate not finite or out of range";
    return g6dc_radius(rounding) ? NULL : "rounding not finite or out of range";
}
static inline const char* g6dc_check_text(float x, float y, float size, uint32_t align, const char* text) {
    if (!g6dc_coord(x) || !g6dc_coord(y)) return "coordinate not finite or out of range";
    if (!g6dc_text_size(size)) return "text size not 0 or 1..512";
    if (!g6dc_align(align)) return "unknown align bits";
    return g6dc_text_len(text) >= 0 ? NULL : "text NULL or longer than 4096 bytes";
}

/* Arc span clamp: |a1 - a0| above 2*pi draws the full circle (same direction). */
static inline float g6dc_clamp_span(float a0, float a1) {
    const float two_pi = 6.28318530717958647692f;
    const float d = a1 - a0;
    if (d > two_pi) return a0 + two_pi;
    if (d < -two_pi) return a0 - two_pi;
    return a1;
}

/* The mock font (both mocks): monospaced, 13 px, 7 px advance (Dear ImGui's default font has these metrics for
   ASCII). Width and height of `text` as ImFont::CalcTextSizeA computes them. `size` 0 = 13. */
#define G6DC_MOCK_FONT_SIZE 13.0f
static inline void g6dc_mock_text_size(float size, const char* text, float* w, float* h) {
    const double sz = size == 0.f ? (double)G6DC_MOCK_FONT_SIZE : (double)size;
    double width = 0, line = 0, height = 0;
    const unsigned char* s = (const unsigned char*)text;
    for (; s && *s; ++s) {
        if ((*s & 0xC0u) == 0x80u) continue;   /* UTF-8 continuation byte: same code point */
        if (*s == '\n') { if (line > width) width = line; height += sz; line = 0; continue; }
        if (*s == '\r') continue;
        line += 7.0 * sz / 13.0;
    }
    if (line > width) width = line;
    if (line > 0 || height == 0) height += sz;
    *w = (float)width;
    *h = (float)height;
}

#endif
