// Draw layer of gta6mod_runtime.dll: the game backend of the shared engine (g6_draw_engine.h). sdk/docs/draw.md.
//
// What it calls in the title (findings/phase5/41_native_draw.md, anchors/parts/native-draw.json), always on the
// game script thread inside the runtime's tick window, each call under SEH:
//   gfx.texture.create   (0, &desc, 0, 2, &init, 8, 0, &zero16, nullptr, nullptr) - the arguments of the engine's own
//                        boot splash (0x142258cc0) and 1x1 texture (0x145c39630); init = {pixels, pitch, 0...}: the
//                        title tiles the pixels into GPU memory during the call, so our buffer is free afterwards.
//   gfx.texture.release  (tex) - the u16 reference count at +0x46; called only after G6DE_RELEASE_DELAY frames
//                        without a draw, because the draw list keeps a bare pointer.
//   script.draw.queue_sprite (tex or null, cx, cy, w, h, heading, r, g, b, a, 0, &uv0, &uv1) - one entry of the
//                        script draw list, under the native lock exactly like the sprite natives' handlers.
// A fault in any of them turns the layer off (every later call returns G6_E_NOT_IMPLEMENTED) and is logged once.
#include "draw.hpp"

#include "g6_draw_engine.h"
#include "g6_text_raster.h"
#include "log.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>

namespace g6rt::draw {
namespace {

using CreateFn = void* (*)(std::uint64_t name64, const void* desc, std::uint32_t a3, std::uint32_t a4, const void* init,
                           std::uint32_t flags, std::uint8_t a7, const void* zero16, const std::uint32_t* a9, void* reuse);
using ReleaseFn = int (*)(void* tex);
using QueueFn = void (*)(void* tex, float cx, float cy, float w, float h, float heading_rad, std::int32_t r, std::int32_t g,
                         std::int32_t b, std::int32_t a, std::int32_t id, const float* uv0, const float* uv1);
using LockFn = std::uint64_t (*)(void* lock);
using UnlockFn = void (*)(void* lock);

// Prologue bytes the calling conventions above were read from (build 1.0.2.1). derive() compares them.
constexpr std::uint8_t kCreateHead[] = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
                                         0x48, 0x83, 0xEC, 0x68, 0x49, 0x89, 0xCC };
constexpr std::uint8_t kReleaseHead[] = { 0x56, 0x48, 0x83, 0xEC, 0x20, 0x66, 0xB8, 0xFF, 0xFF, 0x66, 0xF0, 0x0F, 0xC1, 0x41, 0x46 };
constexpr std::uint8_t kQueueHead[] = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
                                        0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00 };
constexpr std::uint8_t kUnlockHead[] = { 0x48, 0x8B, 0x01, 0xFF, 0x49, 0x10, 0x75, 0x2A };
constexpr std::uint8_t kLockHead[] = { 0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28 };

constexpr std::size_t kInitSize = 0x30;    // the engine's init block is 0x25 bytes used (0x142258d17); zeroed rest

struct Game {
    CreateFn create = nullptr;
    ReleaseFn release = nullptr;
    QueueFn queue = nullptr;
    LockFn lock = nullptr;
    UnlockFn unlock = nullptr;
    void* lock_obj = nullptr;
    const std::int32_t* resolution = nullptr;
};

Game g_game;
bool g_derived = false;
Config g_cfg;
std::atomic<bool> g_active{ false };       // start() succeeded and no fault since
std::atomic<bool> g_faulted{ false };
std::mutex g_mu;                           // the engine (calls come from the script thread; unload may not)
g6de_engine* g_eng = nullptr;              // large: on the heap
std::uint64_t g_frame = 0;

void fault(const char* what, unsigned long code) noexcept {
    if (!g_faulted.exchange(true))
        G6LOG_E("draw: exception 0x%08lX in %s; the draw layer is off from now on (calls return G6_E_NOT_IMPLEMENTED)",
                code, what);
    g_active.store(false);
}

// ---- title calls, each in its own SEH frame (no C++ objects with destructors here)
void* seh_create(std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba, std::uint32_t pitch) noexcept {
    alignas(16) g6de_tex_desc desc;
    alignas(16) std::uint8_t init[kInitSize];
    alignas(16) std::uint8_t zero16[16];
    g6de_desc_rgba8(&desc, w, h);
    std::memset(init, 0, sizeof init);
    std::memset(zero16, 0, sizeof zero16);
    const std::uint64_t px = reinterpret_cast<std::uintptr_t>(rgba), pt = pitch;
    std::memcpy(init + 0, &px, 8);
    std::memcpy(init + 8, &pt, 8);
    __try {
        return g_game.create(0, desc.b, 0, 2, init, 8, 0, zero16, nullptr, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault("gfx.texture.create", GetExceptionCode());
        return nullptr;
    }
}

void seh_release(void* tex) noexcept {
    __try {
        g_game.release(tex);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault("gfx.texture.release", GetExceptionCode());
    }
}

bool seh_unlock() noexcept {
    __try {
        g_game.unlock(g_game.lock_obj);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault("script.native.unlock_fn", GetExceptionCode());
        return false;
    }
}

bool seh_queue_locked(void* tex, const g6de_quad* q) noexcept {
    const float uv0[2] = { q->u0, q->v0 }, uv1[2] = { q->u1, q->v1 };
    __try {
        g_game.queue(tex, q->cx, q->cy, q->w, q->h, q->heading_rad, q->color.r, q->color.g, q->color.b, q->color.a, 0, uv0, uv1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault("script.draw.queue_sprite", GetExceptionCode());
        return false;
    }
}

// Under the native lock like the sprite natives' handlers; the lock is released even when the worker faults, so a
// fault can never leave every native waiting on it.
bool seh_queue(void* tex, const g6de_quad* q) noexcept {
    __try {
        g_game.lock(g_game.lock_obj);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault("script.native.lock_fn", GetExceptionCode());
        return false;
    }
    const bool ok = seh_queue_locked(tex, q);
    return seh_unlock() && ok;
}

bool seh_resolution(std::uint32_t* w, std::uint32_t* h) noexcept {
    if (!g_game.resolution) return false;
    __try {
        *w = static_cast<std::uint32_t>(g_game.resolution[0]);
        *h = static_cast<std::uint32_t>(g_game.resolution[1]);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- engine backend
int be_create(void*, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba, std::uint32_t pitch, void** tex) {
    if (!g_active.load()) return 0;
    // The title reads rows of exactly w*4 bytes from `pitch` apart; give it a packed copy when the caller's rows are
    // padded, so the pitch we pass is always the one the engine's own calls pass (width * 4).
    const std::uint8_t* src = rgba;
    std::uint8_t* packed = nullptr;
    if (pitch != w * 4u) {
        packed = new (std::nothrow) std::uint8_t[static_cast<std::size_t>(w) * h * 4u];
        if (!packed) return 0;
        for (std::uint32_t y = 0; y < h; ++y) std::memcpy(packed + static_cast<std::size_t>(y) * w * 4u, rgba + static_cast<std::size_t>(y) * pitch, w * 4u);
        src = packed;
    }
    *tex = seh_create(w, h, src, w * 4u);
    delete[] packed;
    return *tex != nullptr;
}
void be_release(void*, void* tex) {
    if (!g_faulted.load()) seh_release(tex);   // after a fault nothing of the title is called again
}
int be_queue(void*, void* tex, const g6de_quad* q) { return g_active.load() && seh_queue(tex, q) ? 1 : 0; }
int be_set_layer(void*, std::int32_t layer) { return g_cfg.set_draw_order && g_cfg.set_draw_order(layer) ? 1 : 0; }

// ---- gates
g6_status gate(bool need_script_thread) noexcept {
    if (!g_active.load()) return G6_E_NOT_IMPLEMENTED;
    if (need_script_thread && !(g_cfg.on_script_thread && g_cfg.on_script_thread())) return G6_E_NOT_ON_SCRIPT_THREAD;
    if (g_cfg.guard_open && !g_cfg.guard_open()) return G6_E_ONLINE_SESSION;
    return G6_OK;
}

void* owner() noexcept { return g_cfg.owner ? g_cfg.owner() : nullptr; }

// ---- the C table
std::uint32_t G6_CALL d_caps(void) {
    return g_active.load() ? (G6_DRAW_CAP_RECT | G6_DRAW_CAP_IMAGE | G6_DRAW_CAP_TEXT) : 0u;
}

g6_status G6_CALL d_screen(g6_draw_screen* out) {
    if (!out || out->size < sizeof(g6_draw_screen)) return G6_E_INVALID_ARG;
    const std::uint32_t sz = out->size;
    std::memset(out, 0, sizeof *out);
    out->size = sz;
    out->canvas_w = G6_DRAW_CANVAS_W;
    out->canvas_h = G6_DRAW_CANVAS_H;
    if (!g_eng) { out->pixel_w = 1920; out->pixel_h = 1080; return gate(false); }
    std::lock_guard<std::mutex> lk(g_mu);
    out->pixel_w = g_eng->pixel_w;
    out->pixel_h = g_eng->pixel_h;
    out->items_left = g6de_items_left(g_eng);
    out->frame = g_frame;
    return gate(false);
}

g6_status G6_CALL d_rect(float x, float y, float w, float h, std::uint32_t rgba) {
    if (const g6_status s = gate(true); s != G6_OK) return s;
    std::lock_guard<std::mutex> lk(g_mu);
    return g6de_rect(g_eng, x, y, w, h, rgba);
}

g6_status G6_CALL d_text(const char* utf8, float x, float y, std::uint32_t rgba, const g6_draw_text_style* style) {
    if (const g6_status s = gate(true); s != G6_OK) return s;
    std::lock_guard<std::mutex> lk(g_mu);
    return g6de_text(g_eng, utf8, x, y, rgba, style);
}

g6_status G6_CALL d_text_size(const char* utf8, const g6_draw_text_style* style, float* w, float* h) {
    if (!g_eng) return G6_E_NOT_IMPLEMENTED;
    std::lock_guard<std::mutex> lk(g_mu);
    return g6de_text_size(g_eng, utf8, style, w, h);   // measuring touches no game state: any thread
}

g6_status G6_CALL d_image_create(std::uint32_t w, std::uint32_t h, const void* rgba, std::uint32_t stride, g6_draw_image* out) {
    if (out) *out = 0;
    if (const g6_status s = gate(true); s != G6_OK) return s;
    void* o = owner();
    std::lock_guard<std::mutex> lk(g_mu);
    return g6de_image_create(g_eng, o, w, h, rgba, stride, 0, out);
}

g6_status G6_CALL d_image_destroy(g6_draw_image image) {
    if (!g_eng) return G6_E_NOT_IMPLEMENTED;
    std::lock_guard<std::mutex> lk(g_mu);   // any thread: the release itself waits for a tick
    return g6de_image_destroy(g_eng, image);
}

g6_status G6_CALL d_image(g6_draw_image image, float x, float y, float w, float h, std::uint32_t tint) {
    if (const g6_status s = gate(true); s != G6_OK) return s;
    std::lock_guard<std::mutex> lk(g_mu);
    return g6de_image(g_eng, image, x, y, w, h, tint);
}

g6_status G6_CALL d_image_ex(g6_draw_image image, const g6_draw_sprite* sprite) {
    if (const g6_status s = gate(true); s != G6_OK) return s;
    std::lock_guard<std::mutex> lk(g_mu);
    return g6de_sprite(g_eng, image, sprite);
}

g6_status G6_CALL d_set_layer(std::int32_t layer) {
    if (layer < -1 || layer > 11) return G6_E_INVALID_ARG;
    if (const g6_status s = gate(true); s != G6_OK) return s;
    if (layer == -1) return G6_OK;   // the game resets the order every frame; nothing to restore within a tick
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_eng->be.set_layer || !g_eng->be.set_layer(g_eng->be.user, layer)) return G6_E_NOT_IMPLEMENTED;
    g_eng->layer = layer;
    return G6_OK;
}

const g6_draw_api g_table = {
    sizeof(g6_draw_api), G6_DRAW_ABI_MAJOR, G6_DRAW_ABI_MINOR,
    d_caps, d_screen, d_rect, d_text, d_text_size,
    d_image_create, d_image_destroy, d_image, d_image_ex,
    d_set_layer,
};

bool in_text(const std::uint8_t* p, std::size_t n, const std::uint8_t* lo, const std::uint8_t* hi) noexcept {
    return p && lo && hi && p >= lo && p + n <= hi;
}

}  // namespace

bool derive(const Anchors& a, const std::uint8_t* lo, const std::uint8_t* hi, char* why, std::size_t cap) noexcept {
    auto say = [&](const char* m) { if (why && cap) std::snprintf(why, cap, "%s", m); return false; };
    g_derived = false;
    if (!a.texture_create || !a.texture_release || !a.queue_sprite || !a.native_lock || !a.lock_fn || !a.unlock_fn)
        return say("an anchor is missing (gfx.texture.create/.release, script.draw.queue_sprite, script.native.lock/_fn/unlock_fn)");
    struct Pin { const std::uint8_t* at; const std::uint8_t* bytes; std::size_t n; const char* name; };
    const Pin pins[] = {
        { a.texture_create, kCreateHead, sizeof kCreateHead, "gfx.texture.create prologue" },
        { a.texture_release, kReleaseHead, sizeof kReleaseHead, "gfx.texture.release prologue (lock xadd [rcx+0x46])" },
        { a.queue_sprite, kQueueHead, sizeof kQueueHead, "script.draw.queue_sprite prologue" },
        { a.unlock_fn, kUnlockHead, sizeof kUnlockHead, "script.native.unlock_fn prologue" },
        { a.lock_fn, kLockHead, sizeof kLockHead, "script.native.lock_fn prologue" },
    };
    for (const Pin& p : pins) {
        if (!in_text(p.at, p.n, lo, hi)) { char m[160]; std::snprintf(m, sizeof m, "%s is outside the image's code", p.name); return say(m); }
        if (std::memcmp(p.at, p.bytes, p.n) != 0) { char m[160]; std::snprintf(m, sizeof m, "%s differs from build 1.0.2.1", p.name); return say(m); }
    }
    g_game.create = reinterpret_cast<CreateFn>(const_cast<std::uint8_t*>(a.texture_create));
    g_game.release = reinterpret_cast<ReleaseFn>(const_cast<std::uint8_t*>(a.texture_release));
    g_game.queue = reinterpret_cast<QueueFn>(const_cast<std::uint8_t*>(a.queue_sprite));
    g_game.lock = reinterpret_cast<LockFn>(const_cast<std::uint8_t*>(a.lock_fn));
    g_game.unlock = reinterpret_cast<UnlockFn>(const_cast<std::uint8_t*>(a.unlock_fn));
    g_game.lock_obj = const_cast<std::uint8_t*>(a.native_lock);
    g_game.resolution = reinterpret_cast<const std::int32_t*>(a.screen_resolution);
    g_derived = true;
    if (why && cap)
        std::snprintf(why, cap, "texture create/release, the sprite worker and the native lock pinned%s",
                      a.screen_resolution ? "; screen size from gfx.screen.resolution" : "; no screen size anchor (1920x1080 assumed)");
    return true;
}

void start(const Config& cfg) noexcept {
    g_cfg = cfg;
    if (!cfg.enabled) { G6LOG_I("draw: [draw] enabled=0: the draw layer is off (calls return G6_E_NOT_IMPLEMENTED)"); return; }
    if (!g_derived) { G6LOG_W("draw: engine not established; the draw layer is off"); return; }
    g_eng = new (std::nothrow) g6de_engine;
    if (!g_eng) { G6LOG_E("draw: out of memory; the draw layer is off"); return; }
    g6de_backend be{};
    be.create = be_create;
    be.release = be_release;
    be.queue = be_queue;
    be.set_layer = be_set_layer;
    be.raster = g6tr_raster;
    be.raster_free = g6tr_free;
    g6de_init(g_eng, &be, cfg.max_items);
    g_active.store(true);
    G6LOG_I("draw: active; %u of the game's %u draw-list entries per frame for plugins ([draw] max_items)",
            g_eng->max_items, G6DE_GAME_LIST_SIZE);
}

const g6_draw_api* api() noexcept { return &g_table; }

void tick_begin() noexcept {
    if (!g_eng) return;
    std::uint32_t w = 0, h = 0;
    const bool have = g_active.load() && seh_resolution(&w, &h);
    std::lock_guard<std::mutex> lk(g_mu);
    if (have && (w != g_eng->pixel_w || h != g_eng->pixel_h)) {
        g6de_set_screen(g_eng, w, h);
        // Text images are made at pixel_h / 1080 of their canvas size: a low value here means soft text.
        G6LOG_I("draw: screen size %ux%u read from the game (used: %ux%u, text made at %.3f of canvas size)", w, h,
                g_eng->pixel_w, g_eng->pixel_h, static_cast<double>(g_eng->scale));
    }
    g6de_frame_begin(g_eng, ++g_frame);
}

void unregister_owner(void* o) noexcept {
    if (!g_eng) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g6de_unregister_owner(g_eng, o);
}

void stop() noexcept {
    const bool was = g_active.exchange(false);
    if (!g_eng) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g6de_shutdown(g_eng);
    if (was || g_eng->stats.queued)
        G6LOG_I("draw: stopped; %llu entries queued, %llu images made, %llu released, %llu kept (drawn in the last %u "
                "frames: the render thread may still read them), %llu over the item budget",
                static_cast<unsigned long long>(g_eng->stats.queued), static_cast<unsigned long long>(g_eng->stats.created),
                static_cast<unsigned long long>(g_eng->stats.released), static_cast<unsigned long long>(g_eng->stats.leaked),
                G6DE_RELEASE_DELAY, static_cast<unsigned long long>(g_eng->stats.dropped_budget));
}

// The offline self-test: the engine over a recording backend (no title calls), text through GDI.
int self_test(char* report, std::size_t cap) noexcept {
    struct Rec { int created = 0, released = 0, queued = 0; g6de_quad last{}; };
    static Rec rec;
    rec = Rec{};
    g6de_backend be{};
    be.user = &rec;
    be.create = [](void* u, std::uint32_t, std::uint32_t, const std::uint8_t*, std::uint32_t, void** t) -> int {
        auto* r = static_cast<Rec*>(u);
        *t = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x1000 + ++r->created));
        return 1;
    };
    be.release = [](void* u, void*) { ++static_cast<Rec*>(u)->released; };
    be.queue = [](void* u, void*, const g6de_quad* q) -> int { auto* r = static_cast<Rec*>(u); ++r->queued; r->last = *q; return 1; };
    be.raster = g6tr_raster;
    be.raster_free = g6tr_free;
    auto* e = new (std::nothrow) g6de_engine;
    if (!e) return 0;
    g6de_init(e, &be, 0);
    g6de_frame_begin(e, 1);
    int ok = 1;
    ok &= g6de_rect(e, 960, 540, 192, 108, 0xFF0000FFu) == G6_OK && rec.queued == 1;
    ok &= rec.last.cx > 0.549f && rec.last.cx < 0.551f && rec.last.w > 0.099f && rec.last.w < 0.101f;
    ok &= g6de_text(e, "gta6mod", 100, 100, 0xFFFFFFFFu, nullptr) == G6_OK && rec.created == 1;
    ok &= g6de_text(e, "gta6mod", 100, 140, 0xFFFFFFFFu, nullptr) == G6_OK && rec.created == 1;   // cached
    for (std::uint64_t f = 2; f < 2 + G6DE_TEXT_TTL + G6DE_RELEASE_DELAY + 2; ++f) g6de_frame_begin(e, f);
    ok &= rec.released == 1;
    if (report && cap)
        std::snprintf(report, cap, "draw engine: %d queued, %d created, %d released (%s)", rec.queued, rec.created, rec.released,
                      ok ? "ok" : "FAILED");
    delete e;
    return ok;
}

} // namespace g6rt::draw
