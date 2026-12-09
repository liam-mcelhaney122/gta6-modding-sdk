/* Offline test of the draw layer's shared logic (runtime/src/g6_draw_engine.h) and the GDI text rasteriser
 * (runtime/src/g6_text_raster.h), against a fake backend that records what the game would be asked to do.
 * Built as C11 and as C++20 (both headers are shared by C and C++ code). Exit code 0 = all checks passed. */
#include "g6_text_raster.h"

#include <stdio.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
#define APPROX(a, b) (fabsf((a) - (b)) < 1e-4f)

/* ---- fake backend */
typedef struct fake {
    int created, released, queued, layer_calls, fail_create;
    g6de_quad last;
    void* last_tex;
    uintptr_t next_tex;
    uint32_t last_w, last_h;
    uint8_t first_px[4];
} fake;

static int fk_create(void* u, uint32_t w, uint32_t h, const uint8_t* rgba, uint32_t pitch, void** tex) {
    fake* f = (fake*)u;
    (void)pitch;
    if (f->fail_create) return 0;
    f->created++;
    f->last_w = w;
    f->last_h = h;
    memcpy(f->first_px, rgba, 4);
    *tex = (void*)(f->next_tex += 0x100);
    return 1;
}
static void fk_release(void* u, void* tex) { (void)tex; ((fake*)u)->released++; }
static int fk_queue(void* u, void* tex, const g6de_quad* q) {
    fake* f = (fake*)u;
    f->queued++;
    f->last = *q;
    f->last_tex = tex;
    return 1;
}
static int fk_layer(void* u, int32_t layer) { (void)layer; ((fake*)u)->layer_calls++; return 1; }

static g6de_engine g_e;   /* large: not on the stack */

static void setup(fake* f, uint32_t max_items) {
    g6de_backend be;
    memset(f, 0, sizeof *f);
    memset(&be, 0, sizeof be);
    be.user = f;
    be.create = fk_create;
    be.release = fk_release;
    be.queue = fk_queue;
    be.set_layer = fk_layer;
    be.raster = g6tr_raster;
    be.raster_free = g6tr_free;
    g6de_init(&g_e, &be, max_items);
    g6de_frame_begin(&g_e, 1);
}

static void test_desc(void) {
    g6de_tex_desc d;
    g6de_desc_rgba8(&d, 300, 0x123);
    /* what 0x14501f4a0(desc, 0x1c, 300, 0x123, 1, 0, 0xff, 1, 1) writes */
    CHECK(d.b[0] == (300 & 0xff) && d.b[1] == (300 >> 8));
    CHECK(d.b[2] == 0x23 && d.b[3] == 0x01);
    CHECK(d.b[4] == 1 && d.b[5] == 0 && d.b[6] == 1 && d.b[7] == 0x1c && d.b[8] == 0xff && d.b[9] == 0);
    CHECK(d.b[0xa] == 1 && d.b[0xb] == 0 && d.b[0xc] == 0 && d.b[0xd] == 0);
}

static void test_place_and_rect(void) {
    fake f;
    setup(&f, 0);
    CHECK(g6de_rect(&g_e, 0, 0, 1920, 1080, 0xFF0000FF) == G6_OK);
    CHECK(APPROX(f.last.cx, 0.5f) && APPROX(f.last.cy, 0.5f) && APPROX(f.last.w, 1.0f) && APPROX(f.last.h, 1.0f));
    CHECK(f.last.color.r == 255 && f.last.color.g == 0 && f.last.color.b == 0 && f.last.color.a == 255);
    CHECK(f.last_tex == NULL);
    CHECK(g6de_rect(&g_e, 96, 54, 192, 108, 0x11223344) == G6_OK);
    CHECK(APPROX(f.last.cx, 0.1f) && APPROX(f.last.cy, 0.1f) && APPROX(f.last.w, 0.1f) && APPROX(f.last.h, 0.1f));
    CHECK(f.last.color.r == 0x11 && f.last.color.g == 0x22 && f.last.color.b == 0x33 && f.last.color.a == 0x44);
    {
        const int before = f.queued;
        CHECK(g6de_rect(&g_e, 10, 10, 10, 10, 0xFFFFFF00) == G6_OK);   /* alpha 0: nothing queued */
        CHECK(g6de_rect(&g_e, 5000, 10, 10, 10, 0xFFFFFFFF) == G6_OK);  /* off the canvas: nothing queued */
        CHECK(f.queued == before);
    }
    CHECK(g6de_rect(&g_e, 0, 0, -1, 10, 0xFFFFFFFF) == G6_E_INVALID_ARG);
    CHECK(g6de_rect(&g_e, NAN, 0, 1, 1, 0xFFFFFFFF) == G6_E_INVALID_ARG);
    {
        g6de_quad q;
        CHECK(g6de_place(0, 0, 100, 100, 90.0f, &q) == 1);
        CHECK(APPROX(q.heading_rad, 1.5707963f));
    }
}

static void test_budget(void) {
    fake f;
    uint32_t i;
    setup(&f, 5);
    for (i = 0; i < 5; ++i) CHECK(g6de_rect(&g_e, 0, 0, 10, 10, 0xFFFFFFFF) == G6_OK);
    CHECK(g6de_items_left(&g_e) == 0);
    CHECK(g6de_rect(&g_e, 0, 0, 10, 10, 0xFFFFFFFF) == G6_E_INTERNAL);
    CHECK(g_e.stats.dropped_budget == 1);
    g6de_frame_begin(&g_e, 2);
    CHECK(g6de_items_left(&g_e) == 5);
    setup(&f, 100000);
    CHECK(g_e.max_items == G6DE_GAME_LIST_SIZE - 20u);   /* never the whole game list */
}

static void test_images(void) {
    fake f;
    uint8_t px[16 * 8 * 4];
    uint32_t img = 0, img2 = 0;
    setup(&f, 0);
    memset(px, 0x7f, sizeof px);
    CHECK(g6de_image_create(&g_e, (void*)1, 16, 8, px, 0, 0, &img) == G6_OK && img != 0);
    CHECK(f.created == 1 && f.last_w == 16 && f.last_h == 8);
    CHECK(g6de_image_create(&g_e, (void*)1, 0, 8, px, 0, 0, &img2) == G6_E_INVALID_ARG);
    CHECK(g6de_image_create(&g_e, (void*)1, 5000, 8, px, 0, 0, &img2) == G6_E_INVALID_ARG);
    CHECK(g6de_image_create(&g_e, (void*)1, 16, 8, px, 10, 0, &img2) == G6_E_INVALID_ARG);   /* stride < w*4 */
    CHECK(g6de_image(&g_e, img, 0, 0, 100, 50, 0xFFFFFFFF) == G6_OK);
    CHECK(f.last_tex != NULL && APPROX(f.last.u1, 1.0f) && APPROX(f.last.v1, 1.0f));

    /* destroyed while drawn this frame: kept for the delay, then released once */
    CHECK(g6de_image_destroy(&g_e, img) == G6_OK);
    CHECK(g6de_image(&g_e, img, 0, 0, 10, 10, 0xFFFFFFFF) == G6_E_INVALID_ARG);   /* the handle is dead at once */
    CHECK(g6de_image_destroy(&g_e, img) == G6_E_INVALID_ARG);
    g6de_frame_begin(&g_e, 2);
    g6de_frame_begin(&g_e, 3);
    g6de_frame_begin(&g_e, 4);
    CHECK(f.released == 0);
    g6de_frame_begin(&g_e, 1 + G6DE_RELEASE_DELAY);
    CHECK(f.released == 1);
    g6de_frame_begin(&g_e, 10);
    CHECK(f.released == 1);

    /* a reused slot has a new generation: the old handle stays dead */
    CHECK(g6de_image_create(&g_e, (void*)1, 16, 8, px, 0, 0, &img2) == G6_OK);
    CHECK((img2 & 0xFFFFu) == (img & 0xFFFFu) && img2 != img);
    CHECK(g6de_image(&g_e, img, 0, 0, 10, 10, 0xFFFFFFFF) == G6_E_INVALID_ARG);

    /* plugin unload takes its images */
    g6de_unregister_owner(&g_e, (void*)1);
    CHECK(g6de_image(&g_e, img2, 0, 0, 10, 10, 0xFFFFFFFF) == G6_E_INVALID_ARG);
    g6de_frame_begin(&g_e, 30);
    CHECK(f.released == 2);

    /* shutdown: an image drawn in the last frames is not released (counted as leaked) */
    CHECK(g6de_image_create(&g_e, (void*)2, 16, 8, px, 0, 0, &img) == G6_OK);
    CHECK(g6de_image(&g_e, img, 0, 0, 10, 10, 0xFFFFFFFF) == G6_OK);
    g6de_shutdown(&g_e);
    CHECK(f.released == 2 && g_e.stats.leaked == 1);

    /* backend failure */
    setup(&f, 0);
    f.fail_create = 1;
    CHECK(g6de_image_create(&g_e, NULL, 16, 8, px, 0, 0, &img) == G6_E_INTERNAL && img == 0);
}

static void test_text(void) {
    fake f;
    float w = 0, h = 0, w2 = 0, h2 = 0;
    g6_draw_text_style st;
    setup(&f, 0);
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    st.height = 40.0f;

    CHECK(g6de_text_size(&g_e, "Hello", &st, &w, &h) == G6_OK);
    CHECK(w > 40.0f && w < 200.0f && h >= 40.0f && h < 60.0f);
    CHECK(f.created == 0);   /* measuring makes no image */
    CHECK(g6de_text_size(&g_e, "Hello, world", &st, &w2, &h2) == G6_OK && w2 > w && APPROX(h2, h));

    CHECK(g6de_text(&g_e, "Hello", 100, 200, 0x00FF00FF, &st) == G6_OK);
    CHECK(f.created == 1 && f.queued == 1);
    CHECK(f.first_px[1] == 255 || f.first_px[3] == 0);   /* green text, transparent where there is none */
    CHECK(APPROX(f.last.w * 1920.0f, w) && APPROX(f.last.h * 1080.0f, h));
    CHECK(APPROX(f.last.cx * 1920.0f - f.last.w * 960.0f, 100.0f));

    /* same text again: from the cache */
    CHECK(g6de_text(&g_e, "Hello", 100, 260, 0x00FF00FF, &st) == G6_OK);
    CHECK(f.created == 1 && g_e.stats.text_hits == 1);
    /* other colour: another image */
    CHECK(g6de_text(&g_e, "Hello", 100, 260, 0xFF0000FF, &st) == G6_OK);
    CHECK(f.created == 2);

    /* alignment */
    st.flags = G6_DRAW_TEXT_RIGHT;
    CHECK(g6de_text(&g_e, "Hello", 500, 0, 0xFFFFFFFF, &st) == G6_OK);
    CHECK(APPROX(f.last.cx * 1920.0f + f.last.w * 960.0f, 500.0f));
    st.flags = G6_DRAW_TEXT_CENTER;
    CHECK(g6de_text(&g_e, "Hello", 500, 0, 0xFFFFFFFF, &st) == G6_OK);
    CHECK(APPROX(f.last.cx * 1920.0f, 500.0f));

    /* unused text images expire after the TTL and are released after the delay */
    {
        const int created = f.created;
        g6de_frame_begin(&g_e, 2 + G6DE_TEXT_TTL);
        g6de_frame_begin(&g_e, 3 + G6DE_TEXT_TTL + G6DE_RELEASE_DELAY);
        CHECK(f.released == created);
    }

    /* bad input */
    CHECK(g6de_text(&g_e, "", 0, 0, 0xFFFFFFFF, NULL) == G6_E_INVALID_ARG);
    CHECK(g6de_text(&g_e, NULL, 0, 0, 0xFFFFFFFF, NULL) == G6_E_INVALID_ARG);
    st.weight = 1000;
    CHECK(g6de_text(&g_e, "x", 0, 0, 0xFFFFFFFF, &st) == G6_E_INVALID_ARG);
    st.weight = 0;
    st.size = 4;
    CHECK(g6de_text(&g_e, "x", 0, 0, 0xFFFFFFFF, &st) == G6_E_INVALID_ARG);
    CHECK(g6de_text(&g_e, "\xff\xfe bad utf8", 0, 0, 0xFFFFFFFF, NULL) == G6_E_INTERNAL);

    /* a 4K screen draws the same canvas size with twice the pixels */
    setup(&f, 0);
    st.size = sizeof st;
    st.flags = 0;
    g6de_set_screen(&g_e, 3840, 2160);
    CHECK(g6de_text(&g_e, "Hello", 0, 0, 0xFFFFFFFF, &st) == G6_OK);
    CHECK(f.last_h >= 2 * 40 - 2 && APPROX(f.last.h * 1080.0f, (float)f.last_h / 2.0f));
    g6de_set_screen(&g_e, 1, 1);   /* implausible: back to 1080p */
    CHECK(g_e.pixel_h == 1080);
}

static void test_shadow_pixels(void) {
    g6de_font f;
    g6de_bitmap bm, bs;
    memset(&f, 0, sizeof f);
    memcpy(f.family, "Segoe UI", 9);
    f.px = 40;
    f.weight = 700;
    CHECK(g6tr_raster(NULL, "I", &f, g6de_unpack(0xFFFFFFFFu), 0, &bm) == 1 && bm.rgba);
    f.flags = G6_DRAW_TEXT_SHADOW;
    f.shadow_px = 2;
    CHECK(g6tr_raster(NULL, "I", &f, g6de_unpack(0xFFFFFFFFu), 0, &bs) == 1 && bs.rgba);
    CHECK(bs.w == bm.w + 2 && bs.h == bm.h + 2);
    {   /* some opaque white pixel and some dark shadow pixel exist */
        uint32_t i, white = 0, dark = 0;
        for (i = 0; i < bs.w * bs.h; ++i) {
            const uint8_t* p = bs.rgba + i * 4;
            if (p[3] > 200 && p[0] > 200) ++white;
            if (p[3] > 100 && p[0] < 50) ++dark;
        }
        CHECK(white > 10 && dark > 5);
    }
    g6tr_free(NULL, &bm);
    g6tr_free(NULL, &bs);
}

int main(void) {
    test_desc();
    test_place_and_rect();
    test_budget();
    test_images();
    test_text();
    test_shadow_pixels();
    if (g_fail) { printf("draw_engine_test: %d check(s) failed\n", g_fail); return 1; }
    printf("draw_engine_test: all checks passed\n");
    return 0;
}
