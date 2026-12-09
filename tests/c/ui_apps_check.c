/* ui_apps_check: the UI-app table of the C ABI (API 0.10) against gta6mod_mock.dll (sdk/docs/ui_apps.md).
 * - API compatibility: a 0.10 plugin on an older runtime gets NULL from g6_ui_apps_get, and a table with another ABI
 *   major is refused;
 * - the mock registry's reads (sorted list, active / running / state / stack depth, not registered);
 * - launch / close from a plugin tick; close flag 1 gated; an unknown app not found; [ui_apps] calls=0
 *   (g6_mock_ui_apps_calls(0)) refuses both with G6_E_NOT_IMPLEMENTED.
 * Exit code 0 = all passed. */
#include "gta6mod/gta6mod.h"

#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static const g6_ui_apps_api* g_ua;
static struct {
    int ran;
    g6_status launch, launch_unknown, close_flag1, close, calls_off;
    int32_t result;
    uint32_t state_after_launch;
    int32_t active_after_close;
} g_tick;

static void G6_CALL tick(void* user) {
    (void)user;
    if (g_tick.ran++) return;
    g_tick.launch = g_ua->launch(G6_APP_CELLPHONE, g6_joaat("to_app_contacts"), &g_tick.result);
    g_tick.state_after_launch = g_ua->state(G6_APP_CELLPHONE);
    g_tick.launch_unknown = g_ua->launch(0x12345678u, 0, NULL);
    g_tick.close_flag1 = g_ua->close(G6_APP_CELLPHONE, 1);
    g_tick.close = g_ua->close(G6_APP_CELLPHONE, 0);
    g_tick.active_after_close = g_ua->is_active(G6_APP_CELLPHONE);
    g6_mock_ui_apps_calls(0);
    g_tick.calls_off = g_ua->launch(G6_APP_CELLPHONE, 0, NULL);
    g6_mock_ui_apps_calls(1);
}

static const g6_ui_apps_api* G6_CALL other_major(void) {
    static g6_ui_apps_api t;
    t.size = sizeof t;
    t.abi_major = G6_UI_APPS_ABI_MAJOR + 1;
    return &t;
}

int main(void) {
    const g6_host_api* api = g6_get_host_api();
    g6_host_api old;
    g6_ui_app_info i;
    uint32_t ids[8];
    g6_script_desc d;
    g6_script_id sid = 0;

    CHECK(api != NULL && api->version_minor >= 10);
    g_ua = g6_ui_apps_get(api);
    CHECK(g_ua != NULL);
    if (!g_ua) return 1;
    CHECK(g_ua->abi_major == G6_UI_APPS_ABI_MAJOR && g_ua->size == sizeof(g6_ui_apps_api));
    old = *api;
    old.size = (uint32_t)offsetof(g6_host_api, ui_apps);
    CHECK(g6_ui_apps_get(&old) == NULL && g6_draw_get(&old) != NULL);
    old = *api;
    old.ui_apps = other_major;
    CHECK(g6_ui_apps_get(&old) == NULL);

    g6_mock_ui_apps_reset();
    CHECK(g_ua->caps() == (G6_UIAPPS_CAP_READ | G6_UIAPPS_CAP_LAUNCH | G6_UIAPPS_CAP_CLOSE));
    CHECK(g_ua->list(ids, 8) == 2 && ids[0] == G6_APP_SHOP_MENU && ids[1] == G6_APP_CELLPHONE);
    CHECK(g_ua->list(NULL, 0) == 2 && g_ua->list(ids, 1) == 2);
    memset(&i, 0, sizeof i);
    i.size = sizeof i;
    CHECK(g_ua->read(G6_APP_CELLPHONE, &i) == G6_OK && i.registered == 1 && i.active == 0 && i.state == G6_APP_CELLPHONE &&
          i.stack_depth == 0 && i.why == G6_UIWHY_OK && i.size == sizeof i);
    i.size = 4;
    CHECK(g_ua->read(G6_APP_CELLPHONE, &i) == G6_E_INVALID_ARG && g_ua->read(G6_APP_CELLPHONE, NULL) == G6_E_INVALID_ARG);
    CHECK(g6_mock_ui_app_set(G6_APP_CELLPHONE, 1, 0, G6_PHONE_STATE_CAMERA) == G6_OK);
    i.size = sizeof i;
    CHECK(g_ua->read(G6_APP_CELLPHONE, &i) == G6_OK && i.active == 1 && i.running == 0 && i.blocker == 1 && i.phase == 2 &&
          i.state == G6_PHONE_STATE_CAMERA && i.stack_depth == 1);
    CHECK(g_ua->is_active(G6_APP_CELLPHONE) == 1 && g_ua->is_running(G6_APP_CELLPHONE) == 0 &&
          g_ua->state(G6_APP_CELLPHONE) == G6_PHONE_STATE_CAMERA);
    CHECK(g6_mock_ui_app_set(0x00000005u, 1, 1, 0) == G6_OK && g_ua->list(ids, 8) == 3 && ids[0] == 5u);
    CHECK(g6_mock_ui_app_remove(0x00000005u) == G6_OK && g6_mock_ui_app_remove(0x00000005u) == G6_E_NOT_FOUND);
    CHECK(g6_mock_ui_app_set(0, 1, 1, 0) == G6_E_INVALID_ARG);
    i.size = sizeof i;
    CHECK(g_ua->read(0x12345678u, &i) == G6_OK && i.registered == 0 && i.why == G6_UIWHY_NOT_REGISTERED && i.state == 0);

    /* calls from a plugin tick (the mock checks only for a UI frame; the runtime checks the script thread) */
    g6_mock_ui_apps_reset();
    memset(&d, 0, sizeof d);
    d.size = sizeof d;
    d.name = "ui_apps_check";
    d.tick = tick;
    CHECK(api->script_register(&d, &sid) == G6_OK);
    CHECK(g6_mock_step(16) == G6_OK);
    CHECK(g_tick.ran == 1);
    CHECK(g_tick.launch == G6_OK && g_tick.result == 0 && g_tick.state_after_launch == g6_joaat("to_app_contacts"));
    CHECK(g_tick.launch_unknown == G6_E_NOT_FOUND);
    CHECK(g_tick.close_flag1 == G6_E_NOT_IMPLEMENTED);
    CHECK(g_tick.close == G6_OK && g_tick.active_after_close == 0);
    CHECK(g_tick.calls_off == G6_E_NOT_IMPLEMENTED);
    CHECK(api->script_unregister(sid) == G6_OK);
    g6_mock_ui_apps_calls(0);
    CHECK(g_ua->caps() == G6_UIAPPS_CAP_READ);
    g6_mock_ui_apps_reset();

    printf("ui_apps_check: %s\n", g_fail ? "FAILED" : "passed");
    return g_fail ? 1 : 0;
}
