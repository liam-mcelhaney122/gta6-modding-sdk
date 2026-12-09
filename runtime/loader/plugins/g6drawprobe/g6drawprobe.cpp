// g6drawprobe.dll: live probe for the title's script draw list (route B of the SDK mod menu), GTA VI 1.0.2.1.
//
// Every script tick it queues a fixed test card with _DRAW_RECT and logs what it did, so one look at the screen
// answers: does the rect path draw at all, what is the coordinate system, what unit is the heading, and which
// SET_SCRIPT_GFX_DRAW_ORDER layers are visible. Nothing is drawn by the title unless it is queued again on the
// next tick, so stopping the plugin leaves nothing behind.
//
// This probe uses the raw natives on purpose (no SDK draw layer), so it isolates the game's rect path. The SDK's
// draw layer (gta6mod.h "Draw layer") builds on the same list. Static evidence (build 1.0.2.1, file VAs; nothing
// here has run in game yet):
//   _DRAW_RECT 0x2A73138A3AA3F3CC: handler 0x143c07a00 reads 10 slots as dwords -> 0x143c34cc0 -> 0x143c34710.
//     slot 0 indexes an 8-entry table at 0x14ab42e40 (-1 or >= 8 gives 0 = plain rect; other values set entry
//     flag 0x80 and an id at +0x3c whose meaning is unknown), slots 1-5 floats x, y, w, h, heading,
//     slots 6-9 ints r, g, b, a (clamped to 255).
//   x, y are the centre in normalized screen units: the entry stores x - w/2 .. x + w/2 (0x1429e2e70).
//   The list: 0x1492c76f0 + updateIdx(0x14a210d10) * 0x7d08, 400 entries of 0x50 bytes, count at +0x7d00,
//     shared by every script; a full list drops further draws silently (0x1429e31f0).
//   Frame init 0x1429e4600 sets the draw order to 4 and the render id (SET_TEXT_RENDER_ID) to 0.
//   SET_SCRIPT_GFX_DRAW_ORDER 0xCFCC78391C8B3814 takes 0..11 and maps it through the table at 0x146536c84.
//   Render thread: 0x1450a69b0 -> 0x1401e9ff0 draws the entries whose render id and order match the pass.
//
// Card (heading in the label is the value passed):
//   centre   red     0.20 x 0.10            the basic check
//   corners  green top-left, blue top-right, yellow bottom-left, white bottom-right, 0.04 x 0.04 at 0.05/0.95
//            -> tells whether (0,0) is the top-left and y grows downwards
//   rotated  magenta 0.16 x 0.02 at (0.5, 0.30), heading 0.785398 -> a 45-degree bar confirms radians (the renderer
//            0x1429e3220 feeds the heading straight to cosf/sinf)
//   alpha    cyan    0.20 x 0.05 at (0.5, 0.65), alpha 96      -> blending
//   layer    orange  0.30 x 0.03 at (0.5, 0.80), drawn with SET_SCRIPT_GFX_DRAW_ORDER(n) for the layer test
//
// Phases (game time): 0-20 s the card at the default order (no SET_SCRIPT_GFX_DRAW_ORDER call);
// then the orange bar cycles n = 0..11, 3 s each, logging "layer n" as it changes; then back to phase one.
#include "gta6mod/gta6mod.h"

#include <cstdarg>
#include <cstdint>
#include <cstdio>

namespace {

constexpr std::uint64_t kDrawRect = 0x2A73138A3AA3F3CCull;           // void _DRAW_RECT(int, float x5, int x4)
constexpr std::uint64_t kSetScriptGfxDrawOrder = 0xCFCC78391C8B3814ull;
constexpr std::int32_t kNoRectId = -1;                               // slot 0: plain rect (table lookup skipped)
constexpr std::uint32_t kDefaultPhaseMs = 20000;
constexpr std::uint32_t kLayerStepMs = 3000;
constexpr std::int32_t kLayers = 12;

const g6_host_api* g_api = nullptr;
g6_script_id g_script = 0;
std::uint64_t g_start_ms = 0;
std::uint64_t g_ticks = 0;
std::int32_t g_logged_layer = -2;
g6_status g_last_fail = G6_OK;
bool g_first_ok_logged = false;

void log(g6_log_level lvl, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_api) g_api->log(lvl, "drawprobe", buf);
}

const char* status_text(g6_status s) {
    switch (s) {
    case G6_OK: return "ok";
    case G6_E_NOT_ON_SCRIPT_THREAD: return "not on the script thread";
    case G6_E_ONLINE_SESSION: return "single-player guard closed";
    case G6_E_UNKNOWN_NATIVE: return "native not in this build";
    case G6_E_UNVERIFIED_NATIVE: return "native handler not verified";
    case G6_E_UNSUPPORTED_BUILD: return "unsupported game build";
    case G6_E_NOT_IMPLEMENTED: return "not implemented";
    default: return "error";
    }
}

// Logs a failure once per distinct status, so a refused native does not flood the log at the tick rate.
bool check(g6_status s, const char* what) {
    if (s == G6_OK) return true;
    if (s != g_last_fail) {
        log(G6_LOG_WARN, "%s refused: %s (%d); further failures with the same status are not logged", what, status_text(s),
            static_cast<int>(s));
        g_last_fail = s;
    }
    return false;
}

bool rect(float x, float y, float w, float h, float heading, int r, int g, int b, int a) {
    g6_native_call c{};
    c.size = sizeof c;
    const std::uint64_t args[10] = { g6_arg_int(kNoRectId), g6_arg_float(x), g6_arg_float(y), g6_arg_float(w),
                                     g6_arg_float(h), g6_arg_float(heading), g6_arg_int(r), g6_arg_int(g),
                                     g6_arg_int(b), g6_arg_int(a) };
    for (std::uint64_t v : args) c.args[c.argc++] = v;
    return check(g_api->native_invoke_hash(kDrawRect, &c), "_DRAW_RECT");
}

bool draw_order(std::int32_t n) {
    g6_native_call c{};
    c.size = sizeof c;
    c.args[c.argc++] = g6_arg_int(n);
    return check(g_api->native_invoke_hash(kSetScriptGfxDrawOrder, &c), "SET_SCRIPT_GFX_DRAW_ORDER");
}

void G6_CALL tick(void*) {
    const std::uint64_t now = g_api->game_time_ms ? g_api->game_time_ms() : 0;
    if (g_ticks++ == 0) g_start_ms = now;
    const std::uint64_t t = (now - g_start_ms) % (kDefaultPhaseMs + static_cast<std::uint64_t>(kLayerStepMs) * kLayers);
    const std::int32_t layer = t < kDefaultPhaseMs ? -1 : static_cast<std::int32_t>((t - kDefaultPhaseMs) / kLayerStepMs);

    bool ok = true;
    ok &= rect(0.50f, 0.50f, 0.20f, 0.10f, 0.0f, 255, 0, 0, 220);      // centre
    ok &= rect(0.05f, 0.05f, 0.04f, 0.04f, 0.0f, 0, 255, 0, 255);      // top-left
    ok &= rect(0.95f, 0.05f, 0.04f, 0.04f, 0.0f, 0, 64, 255, 255);     // top-right
    ok &= rect(0.05f, 0.95f, 0.04f, 0.04f, 0.0f, 255, 255, 0, 255);    // bottom-left
    ok &= rect(0.95f, 0.95f, 0.04f, 0.04f, 0.0f, 255, 255, 255, 255);  // bottom-right
    ok &= rect(0.50f, 0.30f, 0.16f, 0.02f, 0.785398f, 255, 0, 255, 255);   // rotated 45 degrees (radians)
    ok &= rect(0.50f, 0.65f, 0.20f, 0.05f, 0.0f, 0, 255, 255, 96);     // alpha
    if (layer >= 0) ok &= draw_order(layer);
    ok &= rect(0.50f, 0.80f, 0.30f, 0.03f, 0.0f, 255, 140, 0, 255);    // layer bar
    if (layer >= 0) ok &= draw_order(kLayers);                         // out of range: the handler ignores it (< 0xc test)

    if (layer != g_logged_layer) {
        if (layer < 0) log(G6_LOG_INFO, "phase: default draw order (orange bar not ordered), game time %llu ms",
                           static_cast<unsigned long long>(now));
        else log(G6_LOG_INFO, "layer %d: orange bar drawn after SET_SCRIPT_GFX_DRAW_ORDER(%d)", layer, layer);
        g_logged_layer = layer;
    }
    if (ok && !g_first_ok_logged) {
        log(G6_LOG_INFO, "first tick queued the card: 8 rects (tick %llu); look for the red centre box",
            static_cast<unsigned long long>(g_ticks));
        g_first_ok_logged = true;
    }
}

}  // namespace

extern "C" {

__declspec(dllexport) const g6_plugin_info* G6_CALL g6_plugin_query(void) {
    static const g6_plugin_info info = { sizeof(g6_plugin_info), "drawprobe", "0.1.0", G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR };
    return &info;
}

__declspec(dllexport) g6_status G6_CALL g6_plugin_load(const g6_host_api* api) {
    if (!api || api->version_major != G6_API_VERSION_MAJOR) return G6_E_UNSUPPORTED_BUILD;
    g_api = api;
    const g6_script_desc d{ sizeof(g6_script_desc), "drawprobe", tick, nullptr };
    const g6_status s = api->script_register(&d, &g_script);
    if (s != G6_OK) return s;
    log(G6_LOG_INFO, "loaded: queues the _DRAW_RECT test card every tick (sdk/runtime/loader/plugins/g6drawprobe)");
    return G6_OK;
}

__declspec(dllexport) void G6_CALL g6_plugin_unload(void) {
    if (g_api && g_script) g_api->script_unregister(g_script);
    g_script = 0;
    g_api = nullptr;
}

}  // extern "C"
