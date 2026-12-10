/* inventory_check: the read-only inventory table of the C ABI (API 0.9) against gta6mod_mock.dll
 * (sdk/docs/inventory.md, "Mock").
 * - API compatibility: a 0.9 plugin on a 0.8 runtime (host table without the `inventory` member) gets NULL from
 *   g6_inventory_get;
 * - balances of the mock inventories, the game's total (special 0xD0 class included), unknown ids refused;
 * - owned cars with a short buffer, record_of through the vehicle decorator, can_store's answer and argument checks;
 * - the unavailable state with its reason.
 * Exit code 0 = all passed. */
#include "gta6mod/gta6mod.h"

#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

int main(void) {
    const g6_host_api* api = g6_get_host_api();
    const g6_inventory_api* t;
    g6_host_api old;
    g6_money mo;
    g6_owned_vehicle cars[1], rec;
    g6_inventory_status st;
    g6_entity player = { 0x100, 0 }, other = { 0x555, 0 }, car = { 0x200, 0 }, none = { 0, 0 };
    uint32_t id = 0, found = 0, vid = 0;
    int64_t v = -1;
    int32_t can = -1, why = -1;

    CHECK(api && api->version_major == 0 && api->version_minor >= 9);
    t = g6_inventory_get(api);
    CHECK(t != NULL);
    if (!t) return 1;

    /* a 0.8 runtime's table ends before `inventory` */
    memcpy(&old, api, sizeof old);
    old.size = (uint32_t)offsetof(g6_host_api, inventory);
    CHECK(g6_inventory_get(&old) == NULL);
    CHECK(g6_settings_get(&old) == g6_settings_get(api));

    g6_mock_inventory_reset();
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    CHECK(t->status(&st) == G6_OK && st.available == 1 && st.money_ok && st.garage_ok && st.natives_ok);

    CHECK(t->local_player(&id) == G6_OK && id == 0xC0000001u);
    CHECK(t->from_ped(&player, &id) == G6_OK && id == 0xC0000001u);
    CHECK(t->from_ped(&other, &id) == G6_E_NOT_FOUND && id == 0);
    CHECK(t->from_ped(NULL, &id) == G6_E_INVALID_ARG);
    CHECK(t->from_id(0xC0000002u) == G6_OK);
    CHECK(t->from_id(G6_INV_LOCAL_PLAYER) == G6_OK);
    CHECK(t->from_id(0xC0000007u) == G6_E_NOT_FOUND);

    CHECK(t->money_get(G6_INV_LOCAL_PLAYER, G6_SLOT_CASH, &v) == G6_OK && v == 1500);
    CHECK(t->money_get(0xC0000002u, G6_SLOT_CASH, &v) == G6_OK && v == 320);
    CHECK(t->money_get(0xC0000007u, G6_SLOT_CASH, &v) == G6_E_NOT_FOUND && v == 0);
    CHECK(t->money_get(0, G6_SLOT_CASH, NULL) == G6_E_INVALID_ARG);

    memset(&mo, 0, sizeof mo);
    mo.size = sizeof mo - 1;
    CHECK(t->money_read(0, &mo) == G6_E_INVALID_ARG);
    mo.size = sizeof mo;
    CHECK(t->money_read(0, &mo) == G6_OK && mo.inventory_id == 0xC0000001u && mo.special == 0 && mo.cash == 1500 &&
          mo.stash == 250 && mo.unnamed_545aa73a == 10000 && mo.total == 11750);
    CHECK(g6_mock_inventory_set_balance(0xC0000001u, G6_SLOT_UNNAMED_060676CB, 5) == G6_OK);
    CHECK(g6_mock_inventory_set_balance(0xC0000001u, G6_SLOT_UNNAMED_54A4FBDB, 77) == G6_OK);   /* not in the total */
    CHECK(t->money_read(0, &mo) == G6_OK && mo.unnamed_060676cb == 5 && mo.total == 11755);
    CHECK(t->money_get(0, G6_SLOT_UNNAMED_54A4FBDB, &v) == G6_OK && v == 77);
    CHECK(g6_mock_inventory_set_balance(0xD0000001u, G6_SLOT_CASH, 40) == G6_OK);
    CHECK(g6_mock_inventory_set_balance(0xD0000001u, G6_SLOT_STASH, 1000) == G6_OK);
    CHECK(t->money_read(0xD0000001u, &mo) == G6_OK && mo.special == 1 && mo.total == 40);

    CHECK(t->owned_vehicles(NULL, 0, &found) == G6_OK && found == 2);
    CHECK(t->owned_vehicles(NULL, 1, &found) == G6_E_INVALID_ARG);
    memset(cars, 0, sizeof cars);
    CHECK(t->owned_vehicles(cars, 1, &found) == G6_OK && found == 2 && cars[0].vehicle_id == 101 &&
          (cars[0].flags & G6_OWNED_COMPONENT));
    g6_mock_inventory_clear_cars();
    CHECK(g6_mock_inventory_add_car(7, 0x1001, 0x2002) == G6_OK);
    CHECK(t->owned_vehicles(cars, 1, &found) == G6_OK && found == 1 && cars[0].vehicle_id == 7 && cars[0].estate_id == 0x1001);

    CHECK(t->vehicle_id_of(&car, &vid) == G6_OK && vid == 0);
    CHECK(t->record_of(&car, &rec) == G6_E_NOT_FOUND);
    CHECK(g6_mock_inventory_decorate(car.lo, 7) == G6_OK);
    CHECK(t->vehicle_id_of(&car, &vid) == G6_OK && vid == 7);
    CHECK(t->record_of(&car, &rec) == G6_OK && rec.vehicle_id == 7 && rec.car_slot == 0x2002);
    CHECK(t->record_of(&none, &rec) == G6_E_NOT_FOUND);

    CHECK(t->can_store(&car, 0, 0, &can, &why) == G6_OK && can == 1 && why == G6_STORE_OK);
    g6_mock_inventory_store_answer(0, G6_STORE_STORAGE_FULL);
    CHECK(t->can_store(&car, 0x1001, 1, &can, &why) == G6_OK && can == 0 && why == G6_STORE_STORAGE_FULL);
    CHECK(t->can_store(&car, 0, 2, &can, &why) == G6_E_INVALID_ARG);
    CHECK(t->can_store(&none, 0, 0, &can, &why) == G6_E_INVALID_ARG);

    g6_mock_inventory_enable(0);
    CHECK(t->money_get(0, G6_SLOT_CASH, &v) == G6_E_NOT_IMPLEMENTED);
    CHECK(t->status(&st) == G6_OK && st.available == 0 && strstr(st.reason, "enable=0") != NULL);
    g6_mock_inventory_reset();
    CHECK(t->money_get(0, G6_SLOT_CASH, &v) == G6_OK && v == 1500);

    if (g_fail) { fprintf(stderr, "inventory_check: %d FAILED\n", g_fail); return 1; }
    printf("inventory_check: all passed\n");
    return 0;
}
