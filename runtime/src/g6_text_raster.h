/*
 * g6_text_raster.h — text to RGBA pixels with Windows GDI, for the draw layer (g6_draw_engine.h's raster callback).
 * Shared by gta6mod_runtime.dll and gta6mod_mock.dll; links gdi32 and user32.
 *
 * GDI draws white antialiased text (grayscale antialiasing, no ClearType: the result is shown scaled and blended
 * by the game, where colour fringes would look wrong) onto black; the coverage becomes the alpha of pixels in the
 * requested colour (straight alpha). An optional shadow is the same text in black at 0.75 alpha, offset down-right.
 * Each line of multi-line text is aligned inside the block (left, centre or right).
 *
 * Header-only, C11 and C++20: functions are `static inline`.
 */
#ifndef G6_TEXT_RASTER_H
#define G6_TEXT_RASTER_H

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#if defined(_MSC_VER)
#  pragma comment(lib, "gdi32.lib")
#  pragma comment(lib, "user32.lib")
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "g6_draw_engine.h"

#define G6TR_MARGIN 1   /* pixels around the text so antialiased edges are not cut */

static inline wchar_t* g6tr_widen(const char* utf8) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    wchar_t* w;
    if (n <= 0) return NULL;
    w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, w, n) != n) { free(w); return NULL; }
    return w;
}

static inline void g6tr_free(void* user, g6de_bitmap* bm) {
    (void)user;
    if (bm && bm->rgba) { free(bm->rgba); bm->rgba = NULL; }
}

/* Copies the coverage (largest of B, G, R) of a top-down 32-bit DIB into cov. */
static inline void g6tr_coverage(const uint8_t* bits, uint32_t w, uint32_t h, uint8_t* cov) {
    uint32_t i;
    for (i = 0; i < w * h; ++i) {
        const uint8_t b = bits[i * 4 + 0], g = bits[i * 4 + 1], r = bits[i * 4 + 2];
        const uint8_t m = b > g ? b : g;
        cov[i] = m > r ? m : r;
    }
}

/* Draws `text` into the selected DIB at (x, y) inside a box of tw x th, returns its coverage in cov. */
static inline void g6tr_pass(HDC dc, void* bits, uint32_t w, uint32_t h, const wchar_t* text, UINT fmt, LONG x, LONG y,
                             LONG tw, LONG th, uint8_t* cov) {
    RECT r;
    r.left = x; r.top = y; r.right = x + tw; r.bottom = y + th;
    memset(bits, 0, (size_t)w * h * 4);
    DrawTextW(dc, text, -1, &r, fmt);
    GdiFlush();
    g6tr_coverage((const uint8_t*)bits, w, h, cov);
}

/* Straight-alpha "over": text (colour, alpha cov*A) over the shadow (black, alpha cov*0.75*A). */
static inline void g6tr_compose(const uint8_t* cov_main, const uint8_t* cov_shadow, uint32_t n, g6de_rgba c, uint8_t* out) {
    uint32_t i;
    const float a = (float)c.a / 255.0f;
    for (i = 0; i < n; ++i) {
        const float am = (float)cov_main[i] / 255.0f * a;
        const float as = cov_shadow ? (float)cov_shadow[i] / 255.0f * 0.75f * a : 0.0f;
        const float ao = am + as * (1.0f - am);
        uint8_t* p = out + (size_t)i * 4;
        if (ao <= 0.0f) { p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 0; continue; }
        {
            const float k = am / ao;   /* the shadow is black: only the text's share keeps the colour */
            p[0] = (uint8_t)((float)c.r * k + 0.5f);
            p[1] = (uint8_t)((float)c.g * k + 0.5f);
            p[2] = (uint8_t)((float)c.b * k + 0.5f);
            p[3] = (uint8_t)(ao * 255.0f + 0.5f);
        }
    }
}

/* g6de_backend.raster signature. Returns 1 on success. */
static inline int g6tr_raster(void* user, const char* utf8, const g6de_font* f, g6de_rgba color, int measure_only,
                              g6de_bitmap* out) {
    int ok = 0;
    wchar_t* text = NULL;
    wchar_t* family = NULL;
    HDC dc = NULL;
    HFONT font = NULL;
    HGDIOBJ old_font = NULL, old_bmp = NULL;
    HBITMAP dib = NULL;
    uint8_t* cov_main = NULL;
    uint8_t* cov_shadow = NULL;
    void* bits = NULL;
    BITMAPINFO bi;
    RECT rc;
    UINT align = DT_LEFT, fmt = 0;
    LONG tw = 0, th = 0;
    int shadow = 0;
    uint32_t w = 0, h = 0;
    (void)user;
    if (!utf8 || !f || !out) return 0;
    memset(out, 0, sizeof *out);
    text = g6tr_widen(utf8);
    family = g6tr_widen(f->family);
    if (!text || !family) goto done;
    dc = CreateCompatibleDC(NULL);
    if (!dc) goto done;
    font = CreateFontW(f->px, 0, 0, 0, f->weight, (f->flags & G6_DRAW_TEXT_ITALIC) ? TRUE : FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, family);
    if (!font) goto done;
    old_font = SelectObject(dc, font);

    if (f->flags & G6_DRAW_TEXT_CENTER) align = DT_CENTER;
    else if (f->flags & G6_DRAW_TEXT_RIGHT) align = DT_RIGHT;
    fmt = DT_NOPREFIX | DT_TOP | DT_EXPANDTABS | DT_NOCLIP | align;
    rc.left = rc.top = rc.right = rc.bottom = 0;
    if (!DrawTextW(dc, text, -1, &rc, DT_CALCRECT | DT_NOPREFIX | DT_TOP | DT_EXPANDTABS | DT_LEFT)) goto done;
    shadow = f->shadow_px > 0 ? f->shadow_px : 0;
    tw = rc.right > 0 ? rc.right : 1;
    th = rc.bottom > 0 ? rc.bottom : f->px;
    w = (uint32_t)(tw + 2 * G6TR_MARGIN + shadow);
    h = (uint32_t)(th + 2 * G6TR_MARGIN + shadow);
    if (w > G6DE_MAX_SIDE || h > G6DE_MAX_SIDE) goto done;
    out->w = w;
    out->h = h;
    if (measure_only) { ok = 1; goto done; }

    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = (LONG)w;
    bi.bmiHeader.biHeight = -(LONG)h;   /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!dib || !bits) goto done;
    old_bmp = SelectObject(dc, dib);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    cov_main = (uint8_t*)malloc((size_t)w * h);
    if (!cov_main) goto done;
    if (shadow) { cov_shadow = (uint8_t*)malloc((size_t)w * h); if (!cov_shadow) goto done; }
    g6tr_pass(dc, bits, w, h, text, fmt, G6TR_MARGIN, G6TR_MARGIN, tw, th, cov_main);
    if (shadow) g6tr_pass(dc, bits, w, h, text, fmt, G6TR_MARGIN + shadow, G6TR_MARGIN + shadow, tw, th, cov_shadow);
    out->rgba = (uint8_t*)malloc((size_t)w * h * 4);
    if (!out->rgba) goto done;
    g6tr_compose(cov_main, cov_shadow, w * h, color, out->rgba);
    ok = 1;

done:
    if (!ok) { g6tr_free(NULL, out); out->w = out->h = 0; }
    free(cov_main);
    free(cov_shadow);
    if (dc && old_bmp) SelectObject(dc, old_bmp);
    if (dib) DeleteObject(dib);
    if (dc && old_font) SelectObject(dc, old_font);
    if (font) DeleteObject(font);
    if (dc) DeleteDC(dc);
    free(text);
    free(family);
    return ok;
}

#endif /* G6_TEXT_RASTER_H */
