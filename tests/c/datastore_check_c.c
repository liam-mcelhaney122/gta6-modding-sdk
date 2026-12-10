/* The C half of datastore_check: gta6mod/datastore.h compiled as C11 and run against the mock world (the C++ half
 * installs it and checks the mock's store). Returns the number of failed checks. */
#include "gta6mod/datastore.h"

#include <stdio.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

int g6_ds_c_smoke(const g6_host_api* api, uint32_t* out_hud, uint32_t* out_speed) {
    int fails = 0;
    uint32_t hud = 0, speed = 0, lap = 0, shown = 0, best = 0, ms = 0, again = 0;
    CHECK(g6_ds_key("ScriptDatastoreRoot") == G6_DS_ROOT_KEY);
    CHECK(g6_ds_key("playerInfo") == 0x87697C48u);
    CHECK(g6_ds_key("wantedInfo") == 0xF790A7D4u);
    CHECK(g6_ds_key("wantedInfo") != g6_joaat("wantedInfo"));
    CHECK(g6_ds_container(api, 0, g6_ds_key("myModHud"), &hud) == G6_OK && hud != 0);
    CHECK(g6_ds_add_float(api, hud, g6_ds_key("speed"), 1.5f, &speed) == G6_OK && speed != 0);
    CHECK(g6_ds_add_int(api, hud, g6_ds_key("lap"), 3, &lap) == G6_OK && lap != 0);
    CHECK(g6_ds_add_bool(api, hud, g6_ds_key("visible"), 1, &shown) == G6_OK && shown != 0);
    CHECK(g6_ds_container(api, hud, g6_ds_key("best"), &best) == G6_OK && best != 0);
    CHECK(g6_ds_add_int(api, best, g6_ds_key("ms"), -1, &ms) == G6_OK && ms != 0);
    CHECK(g6_ds_write_float(api, speed, 42.5f) == G6_OK);
    CHECK(g6_ds_write_int(api, lap, 4) == G6_OK);
    CHECK(g6_ds_write_bool(api, shown, 0) == G6_OK);
    /* argument checks never reach the game */
    CHECK(g6_ds_add_int(api, 0, g6_ds_key("x"), 0, &again) == G6_E_INVALID_ARG && again == 0);
    CHECK(g6_ds_write_int(api, 0, 1) == G6_E_INVALID_ARG);
    CHECK(g6_ds_remove(api, 0) == G6_E_INVALID_ARG);
    CHECK(g6_ds_container(NULL, 0, 1, &again) == G6_E_INVALID_ARG);
    /* an add under a value (not a container) returns id 0 in the mock -> G6_E_NOT_FOUND, out id 0 */
    again = 77;
    CHECK(g6_ds_add_int(api, lap, g6_ds_key("x"), 0, &again) == G6_E_NOT_FOUND && again == 0);
    *out_hud = hud;
    *out_speed = speed;
    return fails;
}
