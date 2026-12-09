/* Compile-only check of the generated C++ headers (offsets/classes/patterns/natives).
 * clang-cl /nologo /O2 /W4 /WX /std:c++17 /I..\include /c ..\tests\c\headers_check.cpp
 */
#include <cstddef>

#include "gta6mod/natives.hpp"
#include "gta6mod/offsets.hpp"
#include "gta6mod/patterns.hpp"

/* Vector3* out-params receive one vmovaps store: 16 bytes, 16-byte aligned. */
static_assert(sizeof(g6_vec3_packed) == 16 && alignof(g6_vec3_packed) == 16, "g6_vec3_packed layout");

/* UI layer (gta6mod.h, API 0.3), x64: the sizes sdk/python/gta6mod/runtime/cabi.py mirrors (sdk/tests/python/test_ui.py). */
#include "gta6mod/ui.hpp"
static_assert(sizeof(g6_ui_frame) == 32 && sizeof(g6_ui_frame_desc) == 32, "g6_ui_frame / g6_ui_frame_desc layout");
static_assert(sizeof(g6_host_api) == 8 + 19 * sizeof(void*),
              "g6_host_api: header + 19 entry points (0.3 ui, 0.5 input, 0.6 vehicle_state and drivetrain, 0.7 draw, 0.8 settings, "
              "0.9 inventory, 0.10 ui_apps)");
/* The 0.5 layout is a prefix of 0.6, and 0.6 of 0.7: an older plugin reads its tables at the same offsets
   (tests/c/vehicle_check.c runs both directions against the mock). */
static_assert(offsetof(g6_host_api, input) == 8 + 12 * sizeof(void*) && offsetof(g6_host_api, vehicle_state) == 8 + 13 * sizeof(void*) &&
              offsetof(g6_host_api, drivetrain) == 8 + 14 * sizeof(void*), "API 0.6 appends after input");
static_assert(offsetof(g6_host_api, draw) == 8 + 15 * sizeof(void*), "API 0.7 appends after drivetrain");
static_assert(offsetof(g6_host_api, settings) == 8 + 16 * sizeof(void*), "API 0.8 appends after draw");
static_assert(offsetof(g6_host_api, inventory) == 8 + 17 * sizeof(void*), "API 0.9 appends after settings");
/* Inventory (API 0.9): the sizes sdk/python/gta6mod/inventory.py mirrors (sdk/tests/python/test_inventory.py checks them). */
static_assert(sizeof(g6_money) == 64 && offsetof(g6_money, cash) == 16 && offsetof(g6_money, total) == 56, "g6_money layout");
static_assert(sizeof(g6_owned_vehicle) == 40 && offsetof(g6_owned_vehicle, item_id) == 16 && offsetof(g6_owned_vehicle, flags) == 36,
              "g6_owned_vehicle layout");
static_assert(sizeof(g6_inventory_status) == 240 && offsetof(g6_inventory_status, calls) == 24 &&
              offsetof(g6_inventory_status, reason) == 40, "g6_inventory_status layout");
static_assert(sizeof(g6_inventory_api) == 8 + 10 * sizeof(void*), "g6_inventory_api: header + 10 entry points");
static_assert(offsetof(g6_host_api, ui_apps) == 8 + 18 * sizeof(void*), "API 0.10 appends after inventory");
static_assert(sizeof(g6_ui_app_info) == 32 && offsetof(g6_ui_app_info, state) == 12 && offsetof(g6_ui_app_info, blocker) == 24 &&
              offsetof(g6_ui_app_info, why) == 28, "g6_ui_app_info layout (gta6mod/ui_apps.py G6UiAppInfo)");
static_assert(sizeof(g6_ui_apps_api) == 8 + 8 * sizeof(void*), "g6_ui_apps_api: header + 8 entry points");
static_assert(sizeof(g6_ui_api) == 8 + 26 * sizeof(void*), "g6_ui_api: header + 25 entry points (UI ABI 1.0) + draw (1.1)");
/* Draw layer (API 0.7): the sizes sdk/python/gta6mod/draw.py mirrors (sdk/tests/python/test_draw.py). */
static_assert(sizeof(g6_draw_text_style) == 32 && sizeof(g6_draw_screen) == 40 && sizeof(g6_draw_sprite) == 44,
              "draw structs layout");
static_assert(sizeof(g6_draw_api) == 8 + 10 * sizeof(void*), "g6_draw_api: header + 10 entry points");
/* Input layer (API 0.5): the sizes sdk/python/gta6mod/input.py mirrors (sdk/tests/python/test_input.py checks them
   against the mock's own sizeof at run time). */
static_assert(sizeof(g6_pad_state) == 40 && sizeof(g6_input_action_desc) == 32 && sizeof(g6_input_action_state) == 40 &&
              sizeof(g6_input_frame) == 32, "input structs layout");
static_assert(sizeof(g6_input_api) == 8 + 18 * sizeof(void*), "g6_input_api: header + 18 entry points (ABI 1.2)");
static_assert(G6_INPUT_API_SIZE_1_1 == 8 + 16 * sizeof(void*), "g6_input_api 1.1: header + 16 entry points");
static_assert(G6_INPUT_API_SIZE_1_0 == 8 + 14 * sizeof(void*), "g6_input_api 1.0: header + 14 entry points");
/* Vehicle state and drivetrain (API 0.6): the sizes sdk/python/gta6mod/vehicle.py mirrors (sdk/tests/python/test_vehicle.py
   checks them against the mock's own tables at run time). */
static_assert(sizeof(g6_vehicle_state) == 32 && offsetof(g6_vehicle_state, vehicle) == 24, "g6_vehicle_state layout");
static_assert(sizeof(g6_vehicle_state_api) == 8 + 6 * sizeof(void*), "g6_vehicle_state_api: header + 6 entry points");
static_assert(sizeof(g6_dt_reading) == 180 && offsetof(g6_dt_reading, ratios) == 56 && offsetof(g6_dt_reading, clutch_mode) == 148 &&
              offsetof(g6_dt_reading, live_targets) == 176, "g6_dt_reading layout");
static_assert(sizeof(g6_dt_targets) == 72 && offsetof(g6_dt_targets, shift_time_s) == 68, "g6_dt_targets layout");
static_assert(sizeof(g6_dt_status) == 320 && offsetof(g6_dt_status, applied_gear) == 24 && offsetof(g6_dt_status, reason) == 120,
              "g6_dt_status layout");
static_assert(sizeof(g6_drivetrain_api) == 8 + 4 * sizeof(void*), "g6_drivetrain_api: header + 4 entry points");
/* HUD drawing (UI ABI 1.1): the sizes cabi.py mirrors (test_ui.py checks them against the mock at run time). */
static_assert(G6_UI_API_SIZE_1_0 == 8 + 25 * sizeof(void*), "a UI ABI 1.0 table ends where draw starts");
static_assert(sizeof(g6_ui_draw_api) == 8 + 15 * sizeof(void*) && G6_UI_DRAW_API_SIZE_1_1 == sizeof(g6_ui_draw_api),
              "g6_ui_draw_api: header + 15 entry points");
static_assert(sizeof(g6_ui_viewport) == 32 && sizeof(g6_ui_vec2) == 8, "g6_ui_viewport / g6_ui_vec2 layout");

int main() {
    return static_cast<int>(g6::offsets::cObject::set_object_physics_params)
         + static_cast<int>(g6::offsets::scrNativeCallContext_GTA_VI::args)
         + static_cast<int>(g6::patterns::count);
}
