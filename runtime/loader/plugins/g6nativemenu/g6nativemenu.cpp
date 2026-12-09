// g6nativemenu.dll: example C++ plugin with a menu drawn BY THE GAME (gta6mod/menu.hpp over the draw layer).
// Press F4 (or RB + D-pad left) in game. Arrows / D-pad move, Enter / A chooses, Backspace / B goes back.
//
// Unlike g6trainer (an ImGui overlay window), everything here runs on the script tick: the menu reads the controls,
// you change your settings, and the same tick applies them with natives. No threads, no locks.
// Natives are addressed by hash through g6_host_api, as in g6trainer (sdk/include/gta6mod/natives.hpp has the names).
#include "gta6mod/gta6mod.h"
#include "gta6mod/menu.hpp"

#include <cstdint>

namespace {

// natives (build 1.0.2.1, [observed]; the same hashes g6trainer uses)
constexpr std::uint64_t kPlayerPedId = 0x096275889B8E0EE0ull;         // Ped PLAYER_PED_ID()
constexpr std::uint64_t kSetEntityInvincible = 0xA5C38736C426FCB8ull; // void SET_ENTITY_INVINCIBLE(Entity, BOOL)
constexpr std::uint64_t kGetEntityMaxHealth = 0x15D757606D170C3Cull;  // int GET_ENTITY_MAX_HEALTH(Entity, BOOL)
constexpr std::uint64_t kSetEntityHealth = 0xAC2767ED8BDFAB15ull;     // void SET_ENTITY_HEALTH(Entity, int, Entity, a5, a6)
constexpr std::uint64_t kClearWantedLevel = 0x4E4B996C928C7AA6ull;    // void CLEAR_PLAYER_WANTED_LEVEL(Ped)
constexpr std::uint64_t kSetTimeScale = 0x9682AF6050854856ull;        // void SET_TIME_SCALE(float)

const g6_host_api* g_api = nullptr;
g6_script_id g_script = 0;
g6::Menu g_menu;

// What the menu edits.
bool g_god = false, g_never_wanted = false;
float g_time_scale = 1.0f;
int g_hud_color = 0;

// What the game was last told, so we only call natives when something changed.
bool g_god_applied = false;
float g_scale_applied = 1.0f;

struct Call {
    g6_native_call c{};
    Call() { c.size = sizeof c; }
    Call& u(std::uint64_t v) { if (c.argc < G6_MAX_NATIVE_ARGS) c.args[c.argc++] = v; return *this; }
    Call& e(g6_entity v) { return u(v.lo).u(v.hi); }
    bool run(std::uint64_t hash) { return g_api->native_invoke_hash(hash, &c) == G6_OK; }
};

g6_entity player() {
    Call c;
    return c.run(kPlayerPedId) ? g6_entity{ c.c.ret[0], c.c.ret[1] } : g6_entity{};
}

void heal(g6_entity ped) {
    Call mh;
    if (!mh.e(ped).u(0).run(kGetEntityMaxHealth)) return;
    Call().e(ped).u(g6_arg_int(static_cast<std::int32_t>(mh.c.ret[0]))).e(g6_entity{}).u(0).u(0).run(kSetEntityHealth);
}

void G6_CALL tick(void*) {
    const g6_entity ped = player();

    // 1. the menu: one line per row, every tick
    if (g_menu.begin()) {
        g_menu.toggle("God mode", g_god, "You take no damage");
        if (g_menu.button("Heal", "Back to full health")) heal(ped);
        g_menu.toggle("Never wanted", g_never_wanted, "The police lose interest at once");
        g_menu.slider("Game speed", g_time_scale, 0.1f, 1.0f, 0.1f, "%.1fx", "Slow motion below 1.0");
        if (g_menu.submenu("Look", "Menu colours")) {
            if (g_menu.choice("Header colour", g_hud_color, { "Blue", "Green", "Red" })) {
                constexpr std::uint32_t colours[] = { 0x2F6FB0, 0x2E8B57, 0xB03030 };
                g_menu.style().accent = g6::draw::Color::hex(colours[g_hud_color]);
            }
            g_menu.end_submenu();
        }
        g_menu.end();
    }

    // 2. apply the settings
    if (g_god != g_god_applied) {
        Call().e(ped).u(g6_arg_bool(g_god)).run(kSetEntityInvincible);
        g_god_applied = g_god;
    }
    if (g_never_wanted) Call().e(ped).run(kClearWantedLevel);
    if (g_time_scale != g_scale_applied) {
        Call().u(g6_arg_float(g_time_scale)).run(kSetTimeScale);
        g_scale_applied = g_time_scale;
    }
}

}  // namespace

extern "C" {

__declspec(dllexport) const g6_plugin_info* G6_CALL g6_plugin_query(void) {
    static const g6_plugin_info info = { sizeof(g6_plugin_info), "nativemenu", "0.1.0", G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR };
    return &info;
}

__declspec(dllexport) g6_status G6_CALL g6_plugin_load(const g6_host_api* api) {
    if (!api || api->version_major != G6_API_VERSION_MAJOR) return G6_E_UNSUPPORTED_BUILD;
    g_api = api;
    g_menu.init(api, "Native Menu");   // registers the menu's controls (menu.native_menu.*)
    const g6_script_desc d{ sizeof(g6_script_desc), "nativemenu", tick, nullptr };
    return api->script_register(&d, &g_script);
}

// Put the game back the way it was while natives still work.
__declspec(dllexport) void G6_CALL g6_plugin_stop(void) {
    if (!g_api) return;
    const g6_entity ped = player();
    if (g_god_applied) Call().e(ped).u(g6_arg_bool(false)).run(kSetEntityInvincible);
    if (g_scale_applied != 1.0f) Call().u(g6_arg_float(1.0f)).run(kSetTimeScale);
    g_god_applied = false;
    g_scale_applied = 1.0f;
}

__declspec(dllexport) void G6_CALL g6_plugin_unload(void) {
    if (g_api && g_script) g_api->script_unregister(g_script);
    g_script = 0;
    g_menu.init(nullptr, {});   // releases the menu's controls
    g_api = nullptr;
}

}  // extern "C"
