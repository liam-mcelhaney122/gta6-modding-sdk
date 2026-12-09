/* vehicle_check: the vehicle-state and drivetrain tables of the C ABI (API 0.6) against gta6mod_mock.dll
 * (sdk/docs/vehicle.md).
 * - API compatibility both ways: a 0.6 plugin on a 0.5 runtime gets NULL from g6_vehicle_state_get /
 *   g6_drivetrain_get (and still gets input and UI); a 0.5 plugin, built against the 0.5 layout written out below,
 *   still finds its input table in the 0.6 table;
 * - seats, pause and aircraft as the vehicle-state table reports them;
 * - the mock car's drivetrain behaving like the runtime's rules: driver only, handles refused, gear pin and its
 *   restore on lapse, a shift engages only with the clutch exactly 0, the instant-upshift gate, the reverse clamp,
 *   the engine target only while the clutch is open, the unavailable state with its reason.
 * Exit code 0 = all passed. */
#include "gta6mod/gta6mod.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

/* The g6_host_api of API 0.5 (gta6mod.h at 0.5), as a plugin built then sees it. */
typedef struct host_api_v05 {
    uint32_t size;
    uint16_t version_major, version_minor;
    g6_status (G6_CALL *get_build_info)(g6_build_info* out);
    void (G6_CALL *log)(g6_log_level level, const char* plugin, const char* message);
    g6_status (G6_CALL *native_resolve)(uint64_t hash, g6_native_handle* out);
    g6_status (G6_CALL *native_invoke)(g6_native_handle h, g6_native_call* call);
    g6_status (G6_CALL *native_invoke_hash)(uint64_t hash, g6_native_call* call);
    g6_status (G6_CALL *script_register)(const g6_script_desc* desc, g6_script_id* out);
    g6_status (G6_CALL *script_unregister)(g6_script_id id);
    g6_status (G6_CALL *script_wait)(uint32_t ms);
    g6_status (G6_CALL *anchor_address)(const char* name, uintptr_t* out);
    g6_status (G6_CALL *vfs_add_overlay)(const char* mods_root, int32_t priority);
    uint64_t (G6_CALL *game_time_ms)(void);
    const g6_ui_api* (G6_CALL *ui)(void);
    const g6_input_api* (G6_CALL *input)(void);
} host_api_v05;

/* g6_input_get as the 0.5 header compiled it */
static const g6_input_api* input_get_v05(const host_api_v05* api) {
    const g6_input_api* in;
    if (!api || api->size < offsetof(host_api_v05, input) + sizeof(api->input) || !api->input) return NULL;
    in = api->input();
    if (!in || in->abi_major != G6_INPUT_ABI_MAJOR || in->size < sizeof(g6_input_api)) return NULL;
    return in;
}

static const g6_drivetrain_api* G6_CALL bad_drivetrain(void) {
    static g6_drivetrain_api t;
    t.size = sizeof t;
    t.abi_major = G6_DRIVETRAIN_ABI_MAJOR + 1;
    return &t;
}

static const g6_drivetrain_api* g_dt;

static g6_dt_reading reading(g6_status* st) {
    g6_dt_reading r;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    *st = g_dt->read(G6_DT_PLAYER_VEHICLE, &r);
    return r;
}
static g6_dt_status status(void) {
    g6_dt_status s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    CHECK(g_dt->status(&s) == G6_OK);
    return s;
}
static g6_dt_targets targets(uint32_t set) {
    g6_dt_targets t;
    memset(&t, 0, sizeof t);
    t.size = sizeof t;
    t.set = set;
    t.throttle_min = -1.f;
    t.throttle_max = 1.f;
    return t;
}
static void ticks(int n) { while (n-- > 0) g6_mock_step(16); }
/* refresh `t` every tick for n ticks; returns the last status */
static g6_status hold(const g6_dt_targets* t, int n) {
    g6_status st = G6_OK;
    while (n-- > 0) {
        st = g_dt->set_targets(G6_DT_PLAYER_VEHICLE, t);
        g6_mock_step(16);
    }
    return st;
}

int main(void) {
    const g6_host_api* api = g6_get_host_api();
    const g6_vehicle_state_api* vs;
    g6_host_api old;
    g6_vehicle_state s;
    g6_dt_reading r;
    g6_dt_status ds;
    g6_dt_targets t;
    g6_status st;
    uint64_t car;

    /* ---- API compatibility */
    CHECK(api && api->version_major == G6_API_VERSION_MAJOR && api->version_minor >= 6);
    vs = g6_vehicle_state_get(api);
    g_dt = g6_drivetrain_get(api);
    CHECK(vs != NULL && g_dt != NULL);
    old = *api;
    old.size = (uint32_t)offsetof(g6_host_api, vehicle_state);   /* what an API 0.5 runtime hands out */
    CHECK(g6_vehicle_state_get(&old) == NULL);
    CHECK(g6_drivetrain_get(&old) == NULL);
    CHECK(g6_input_get(&old) != NULL && g6_ui_get(&old) != NULL);
    old.size = (uint32_t)offsetof(g6_host_api, drivetrain);      /* a table that ends between the two */
    CHECK(g6_vehicle_state_get(&old) != NULL && g6_drivetrain_get(&old) == NULL);
    old = *api;
    old.drivetrain = bad_drivetrain;
    CHECK(g6_drivetrain_get(&old) == NULL && g6_vehicle_state_get(&old) != NULL);   /* another drivetrain ABI major */
    CHECK(g6_vehicle_state_get(NULL) == NULL && g6_drivetrain_get(NULL) == NULL);
    {   /* a 0.5 plugin on this 0.6 runtime */
        const host_api_v05* v05 = (const host_api_v05*)(const void*)api;
        CHECK(sizeof(host_api_v05) == offsetof(g6_host_api, vehicle_state));
        CHECK(v05->size >= sizeof(host_api_v05) && v05->version_major == G6_API_VERSION_MAJOR && v05->version_minor >= 5);
        CHECK(input_get_v05(v05) == g6_input_get(api) && input_get_v05(v05) != NULL);
        CHECK(v05->game_time_ms() == api->game_time_ms());
    }
    if (!vs || !g_dt) { fprintf(stderr, "no vehicle tables\n"); return 1; }
    CHECK(vs->abi_major == G6_VEHICLE_ABI_MAJOR && vs->size == sizeof(g6_vehicle_state_api));
    CHECK(g_dt->abi_major == G6_DRIVETRAIN_ABI_MAJOR && g_dt->size == sizeof(g6_drivetrain_api));

    g6_mock_vehicle_reset();

    /* ---- on foot */
    memset(&s, 0, sizeof s);
    s.size = sizeof s - 1;
    CHECK(vs->read(&s) == G6_E_INVALID_ARG);
    CHECK(vs->read(NULL) == G6_E_INVALID_ARG);
    s.size = sizeof s;
    CHECK(vs->read(&s) == G6_OK);
    CHECK(s.size == sizeof s && s.bound == 1 && s.in_play == 1 && s.seat == G6_SEAT_NONE && s.why == G6_VWHY_ON_FOOT);
    CHECK(s.vehicle == 0 && s.vehicle_type == 0xFFFFFFFFu && s.aircraft == 0);
    CHECK(vs->in_play() == 1 && vs->seat() == G6_SEAT_NONE && vs->player_vehicle() == 0);
    r = reading(&st);
    CHECK(st == G6_E_INVALID_ARG && r.valid == 0);
    t = targets(G6_DT_GEAR);
    t.gear = 2;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);
    ds = status();
    CHECK(ds.available == 1 && ds.hooks == G6_DT_HOOKS_OFF && ds.live_vehicles == 0 && ds.reason[0] == 0);

    /* ---- driver of a new car */
    CHECK(g6_mock_vehicle_seat(G6_SEAT_DRIVER, 0, 0) == G6_E_INVALID_ARG);   /* a vehicle needs a number */
    CHECK(g6_mock_vehicle_seat(G6_SEAT_DRIVER, 0x2001, 0) == G6_OK);
    CHECK(vs->read(&s) == G6_OK && s.seat == G6_SEAT_DRIVER && s.why == G6_VWHY_OK && s.vehicle != 0 && s.aircraft == 0);
    car = s.vehicle;
    CHECK(vs->player_vehicle() == car && vs->vehicle_is_aircraft(car) == 0 && vs->cinematic_camera_active() == 0);
    r = reading(&st);
    CHECK(st == G6_OK && r.valid == 1 && r.size == sizeof r);
    CHECK(r.gear == 1 && r.target_gear == 1 && r.gear_count == 7 && r.reverse_index == 0 && r.first_forward_index == 1);
    CHECK(r.forward_gears == 6 && r.ratio_count == 7 && r.ratios[0] < 0.f && r.min_gear_index == 0 && r.max_gear_index == 6);
    CHECK(r.engine_rad_s == r.idle_rad_s && fabsf(r.engine_rpm - r.engine_rad_s * 9.549296f) < 0.01f);
    CHECK(r.rev_limit_rad_s > r.idle_rad_s && r.clutch_mode == 1 && r.engine_count == 1 && r.live_targets == 0);
    CHECK(r.uncertain == 0x7Fu);
    CHECK(g_dt->read(5, &r) == G6_E_INVALID_ARG);   /* script handles: no resolver */
    r.size = 8;
    CHECK(g_dt->read(0, &r) == G6_E_INVALID_ARG);

    /* ---- driving: the automatic box upshifts */
    g6_mock_vehicle_pedal(1.f);
    ticks(250);
    r = reading(&st);
    CHECK(st == G6_OK && r.gear >= 2 && g6_mock_vehicle_speed() > 5.0);

    /* ---- gear pin: gear 2 held for 3 s, then the original limits come back after the lapse */
    t = targets(G6_DT_GEAR);
    t.gear = 2;
    CHECK(hold(&t, 188) == G6_OK);
    r = reading(&st);
    CHECK(r.gear == 2 && r.target_gear == 2 && r.min_gear_index == 2 && r.max_gear_index == 2 && (r.live_targets & G6_DT_GEAR));
    ds = status();
    CHECK(ds.hooks == G6_DT_HOOKS_LIVE && ds.live_vehicles == 1 && ds.applied_gear > 0 && ds.upshift_blocked > 0);
    CHECK(ds.prestep_calls > 0 && ds.throttle_calls > 0 && ds.clutch_calls > 0 && ds.upshift_calls > 0);
    ticks(17);   /* 272 ms without a refresh: past the 250 ms lapse */
    r = reading(&st);
    CHECK(r.live_targets == 0 && r.min_gear_index == 0 && r.max_gear_index == 6);
    CHECK(status().live_vehicles == 0);

    /* ---- a shift engages only while the clutch engagement is exactly 0 */
    t = targets(G6_DT_GEAR | G6_DT_CLUTCH);
    t.gear = 4;
    t.clutch = 0.01f;
    hold(&t, 63);
    r = reading(&st);
    CHECK(r.target_gear == 4 && r.gear != 4 && r.shifting == 1 && r.clutch_mode == 1 && r.clutch_engagement > 0.f);
    t.clutch = 0.f;
    hold(&t, 25);   /* 400 ms: past the 250 ms shift delay */
    r = reading(&st);
    CHECK(r.gear == 4 && r.shifting == 0 && r.clutch_engagement == 0.f && (r.live_targets & G6_DT_CLUTCH));
    /* the clutch mode is forced to 1 while a clutch target lives and restored after it lapsed */
    g6_mock_vehicle_clutch_mode(0);   /* a car whose own mode is 0 (rigid) */
    hold(&t, 5);
    r = reading(&st);
    CHECK(r.clutch_mode == 1);
    t = targets(G6_DT_GEAR);
    t.gear = 4;
    hold(&t, 20);   /* the clutch target lapses; the gear target is refreshed */
    r = reading(&st);
    CHECK(r.clutch_mode == 0 && r.gear == 4 && (r.live_targets & G6_DT_CLUTCH) == 0);
    g6_mock_vehicle_clutch_mode(1);
    CHECK(g_dt->clear(0) == G6_OK);
    ticks(2);
    r = reading(&st);
    CHECK(r.live_targets == 0 && r.max_gear_index == 6);

    /* ---- the engine target applies only while the clutch is open */
    t = targets(G6_DT_ENGINE);
    t.engine_mode = G6_DT_ENGINE_ABSOLUTE;
    t.engine_rad_s = 90.f;
    hold(&t, 5);
    r = reading(&st);
    CHECK(fabsf(r.engine_rad_s - 90.f) > 1.f);   /* clutch closed: the coupling holds the engine */
    t = targets(G6_DT_ENGINE | G6_DT_CLUTCH);
    t.engine_mode = G6_DT_ENGINE_ABSOLUTE;
    t.engine_rad_s = 90.f;
    t.clutch = 0.f;
    hold(&t, 5);
    r = reading(&st);
    CHECK(fabsf(r.engine_rad_s - 90.f) < 0.5f && status().applied_engine > 0);
    /* a throttle blip with the clutch open revs the engine on its own torque, up to the limiter cut */
    t = targets(G6_DT_THROTTLE | G6_DT_CLUTCH);
    t.clear = G6_DT_ENGINE;   /* dropped now, not after its lapse */
    t.throttle_mode = G6_DT_THROTTLE_ABSOLUTE;
    t.throttle_value = 1.f;
    t.clutch = 0.f;
    hold(&t, 40);
    r = reading(&st);
    CHECK(r.engine_rad_s > 0.9f * r.rev_limit_rad_s && r.engine_rad_s <= r.rev_limit_rad_s);
    CHECK(g_dt->clear(0) == G6_OK);
    g6_mock_vehicle_pedal(0.f);
    ticks(2);   /* the next substep restores the clutch mode */
    CHECK(status().live_vehicles == 0);

    /* ---- refusals */
    t = targets(0x80u);
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);   /* unknown bit */
    t = targets(G6_DT_GEAR);
    t.gear = 0;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);   /* no neutral gear */
    t.gear = 7;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);   /* six forward gears */
    t.size = 8;
    t.gear = 1;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);   /* size */
    t = targets(G6_DT_SHIFT_TIME);
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);   /* shift time 0 */
    t.shift_time_s = 10.5f;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);
    t = targets(G6_DT_LIMITER);
    t.limiter_rad_s = 600.f;
    t.limiter_band_rad_s = -1.f;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);
    t = targets(G6_DT_REVERSE_CLAMP);
    t.reverse_clamp = 3;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);
    t = targets(G6_DT_CLUTCH);
    t.clutch = NAN;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);
    t = targets(G6_DT_GEAR);
    t.gear = 1;
    CHECK(g_dt->set_targets(5, &t) == G6_E_INVALID_ARG);   /* a handle */
    t = targets(0);
    t.clear = G6_DT_ALL;
    CHECK(g_dt->set_targets(0, &t) == G6_OK);              /* clear only */
    ds.size = 4;
    CHECK(g_dt->status(&ds) == G6_E_INVALID_ARG);

    /* ---- the reverse clamp: a negative drive input near a standstill drives the car in the pinned forward gear */
    g6_mock_vehicle_seat(G6_SEAT_DRIVER, 0x2002, 0);   /* a new car at rest */
    CHECK(g6_mock_vehicle_speed() == 0.0);
    g6_mock_vehicle_pedal(-0.6f);
    t = targets(G6_DT_GEAR);
    t.gear = 1;
    hold(&t, 60);
    CHECK(g6_mock_vehicle_speed() > 0.5);   /* creeps forward: the engine uses |throttle| */
    g6_mock_vehicle_seat(G6_SEAT_DRIVER, 0x2003, 0);
    CHECK(status().lost_restores == 1);     /* the replaced car still had its gear limits to restore */
    t = targets(G6_DT_GEAR | G6_DT_REVERSE_CLAMP);
    t.gear = 1;
    t.reverse_clamp = G6_DT_REVCLAMP_FORWARD_GEARS;
    hold(&t, 60);
    CHECK(fabs(g6_mock_vehicle_speed()) < 0.01);
    t = targets(G6_DT_GEAR);
    t.gear = -1;                            /* reverse: the negative input drives it backwards */
    hold(&t, 60);
    CHECK(g6_mock_vehicle_speed() < -0.5);
    g6_mock_vehicle_pedal(0.f);
    CHECK(g_dt->clear(0) == G6_OK);
    ticks(2);

    /* ---- passenger, pause, aircraft: nothing for the drivetrain */
    CHECK(g6_mock_vehicle_seat(G6_SEAT_PASSENGER, 0x2003, 0) == G6_OK);
    CHECK(vs->read(&s) == G6_OK && s.seat == G6_SEAT_PASSENGER && s.vehicle != 0 && s.why == G6_VWHY_OK);
    r = reading(&st);
    CHECK(st == G6_E_INVALID_ARG);
    t = targets(G6_DT_GEAR);
    t.gear = 2;
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);
    CHECK(g6_mock_vehicle_seat(G6_SEAT_DRIVER, 0x2003, 0) == G6_OK);
    t.gear = 3;
    hold(&t, 10);
    g6_mock_vehicle_pause(1);
    CHECK(vs->read(&s) == G6_OK && s.in_play == 0 && s.seat == G6_SEAT_NONE && s.why == G6_VWHY_GAME_PAUSED && s.vehicle != 0);
    CHECK(vs->in_play() == 0 && vs->seat() == G6_SEAT_NONE && vs->player_vehicle() != 0);
    CHECK(g_dt->set_targets(0, &t) == G6_E_INVALID_ARG);
    {
        const double v0 = g6_mock_vehicle_speed();
        ticks(30);   /* 480 ms paused: the gear target lapses, the physics does not run */
        CHECK(g6_mock_vehicle_speed() == v0);
    }
    g6_mock_vehicle_pause(0);
    ticks(1);        /* the first substep after the pause restores the limits */
    r = reading(&st);
    CHECK(st == G6_OK && r.live_targets == 0 && r.min_gear_index == 0 && r.max_gear_index == 6);
    CHECK(g6_mock_vehicle_seat(G6_SEAT_AIRCRAFT_PILOT, 0x3001, 1) == G6_OK);
    CHECK(vs->read(&s) == G6_OK && s.seat == G6_SEAT_AIRCRAFT_PILOT && s.aircraft == 1 && s.vehicle_type == 5u);
    CHECK(vs->vehicle_is_aircraft(s.vehicle) == 1);
    r = reading(&st);
    CHECK(st == G6_E_INVALID_ARG);
    CHECK(g6_mock_vehicle_seat(G6_SEAT_NONE, 0, 0) == G6_OK);
    CHECK(vs->read(&s) == G6_OK && s.seat == G6_SEAT_NONE && s.vehicle == 0 && s.why == G6_VWHY_ON_FOOT);

    /* ---- unavailable ([drivetrain] enable=0) */
    g6_mock_vehicle_seat(G6_SEAT_DRIVER, 0x2003, 0);
    g6_mock_drivetrain_enable(0);
    r = reading(&st);
    CHECK(st == G6_E_NOT_IMPLEMENTED);
    t = targets(G6_DT_GEAR);
    t.gear = 1;
    CHECK(g_dt->set_targets(0, &t) == G6_E_NOT_IMPLEMENTED && g_dt->clear(0) == G6_E_NOT_IMPLEMENTED);
    ds = status();
    CHECK(ds.available == 0 && ds.hooks == G6_DT_HOOKS_OFF && strstr(ds.reason, "enable=0") != NULL);
    g6_mock_drivetrain_enable(1);
    CHECK(status().available == 1);
    g6_mock_vehicle_reset();

    if (g_fail) { fprintf(stderr, "vehicle_check: %d failure(s)\n", g_fail); return 1; }
    printf("vehicle_check: all passed\n");
    return 0;
}
