// mt_mock_test.exe <gta6mod_mock.dll> <manual_transmission.dll> [--expect-ui-log FILE | --write-ui-log FILE]
// The plugin in the mock world: the mock car (sdk/docs/vehicle.md, "Mock car"; NOT GTA VI's drivetrain), scripted pad
// presses through g6_mock_input_set_pad, the speed and rumble natives faked here, ticks of 16 ms from g6_mock_step,
// HUD frames from g6_mock_ui_frame. A probe script registered after the plugin records the drivetrain reading and the
// action claims each tick, as another mod would see them.
//
// Shows: no targets on foot, as a passenger, as a pilot, while paused or with the drivetrain off (and the reason on the
// HUD); the gear held under the limiter (bounce, no upshift); upshift and downshift timing; a rev-matched downshift; a
// missed downshift (over-rev) with the strong rumble; reverse from 1st at a standstill and the reverse clamp; release
// on exit and at stop. The HUD transcript at three moments is compared with sdk/tests/ui/manual_transmission_hud.ui.txt.
#include "gta6mod/gta6mod.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "mt_check.hpp"

namespace {

template <class F> F get(HMODULE m, const char* n) { return reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, n))); }

using StepFn = g6_status(G6_CALL*)(std::uint32_t);
using FrameFn = std::int32_t(G6_CALL*)(void);
using TrFn = const char*(G6_CALL*)(void);
using SetPadFn = g6_status(G6_CALL*)(std::uint32_t, const g6_pad_state*);
using SeatFn = g6_status(G6_CALL*)(std::int32_t, std::uint64_t, std::int32_t);
using IntFn = void(G6_CALL*)(std::int32_t);
using PedalFn = void(G6_CALL*)(float);
using SpeedFn = double(G6_CALL*)(void);
using RegFn = g6_status(G6_CALL*)(std::uint64_t, g6_mock_native_fn, void*);
using CountFn = std::int32_t(G6_CALL*)(void);

StepFn mock_step;
FrameFn ui_frame;
TrFn ui_transcript;
SetPadFn set_pad;
SeatFn set_seat;
IntFn set_pause, dt_enable;
PedalFn set_pedal;
SpeedFn car_speed;
const g6_host_api* api;
const g6_drivetrain_api* dt;
const g6_input_api* in;

constexpr double kLimit = 680.0;   // the mock car's rev limit, rad/s
constexpr double kRadToRpm = 9.549296585513720;

// fake natives
constexpr std::uint64_t kPed = 0x100, kCarHandle = 0x7700;
bool g_in_car = false;
struct Shake { std::uint64_t ms; std::int32_t dur, freq; };
std::vector<Shake> g_shakes;
std::uint64_t g_now = 0;
void G6_CALL n_ped(g6_native_call* c, void*) { c->ret[0] = kPed; c->ret[1] = 0; }
void G6_CALL n_vehicle(g6_native_call* c, void*) { c->ret[0] = g_in_car && c->args[0] == kPed ? kCarHandle : 0; c->ret[1] = 0; }
void G6_CALL n_speed(g6_native_call* c, void*) {
    const float s = c->args[0] == kCarHandle ? static_cast<float>(std::fabs(car_speed())) : 0.0f;
    c->ret[0] = g6_arg_float(s);
}
void G6_CALL n_shake(g6_native_call* c, void*) {
    g_shakes.push_back({ g_now, static_cast<std::int32_t>(c->args[1]), static_cast<std::int32_t>(c->args[2]) });
}

// the probe: what another mod sees each tick
struct Sample {
    std::uint64_t ms;
    bool read_ok;
    g6_dt_reading r;
    bool claimed;
};
std::vector<Sample> g_samples;
g6_input_action g_probe_up = 0;
void G6_CALL probe(void*) {
    Sample s{};
    s.ms = api->game_time_ms();
    s.r.size = sizeof s.r;
    s.read_ok = dt->read(G6_DT_PLAYER_VEHICLE, &s.r) == G6_OK;
    if (!g_probe_up) in->action_find("mt.shift_up", &g_probe_up);
    g6_input_action_state a{};
    a.size = sizeof a;
    s.claimed = g_probe_up && in->action_state(g_probe_up, &a) == G6_OK && a.claimed;
    g_samples.push_back(s);
}

const Sample& last() { return g_samples.back(); }

g6_pad_state pad(std::uint32_t buttons) {
    g6_pad_state p{};
    p.size = sizeof p;
    p.connected = 1;
    p.buttons = buttons;
    return p;
}

std::string g_ui_log;
std::string g_pkg_dir;
void capture_ui(const char* what) {
    ui_frame();
    char head[96];
    std::snprintf(head, sizeof head, "@ %llu ms (%s)\n", static_cast<unsigned long long>(g_now), what);
    g_ui_log += head;
    g_ui_log += ui_transcript();
    if (!g_ui_log.empty() && g_ui_log.back() != '\n') g_ui_log += '\n';
}

void run(int ticks) {
    for (int i = 0; i < ticks; ++i) {
        mock_step(16);
        g_now += 16;
    }
}
// press a pad button for one tick of 48 ms (three ticks), then release
void tap(std::uint32_t button) {
    g6_pad_state p = pad(button);
    set_pad(0, &p);
    run(3);
    p = pad(0);
    set_pad(0, &p);
}
std::uint64_t applied(std::uint64_t g6_dt_status::*field) {
    g6_dt_status st{};
    st.size = sizeof st;
    dt->status(&st);
    return st.*field;
}
bool shook(std::uint64_t since, std::int32_t dur, std::int32_t freq) {
    for (const Shake& s : g_shakes)
        if (s.ms >= since && s.dur == dur && s.freq == freq) return true;
    return false;
}
// first sample at or after `since` where pred holds; returns its ms or 0
template <class P> std::uint64_t first(std::uint64_t since, P pred) {
    for (const Sample& s : g_samples)
        if (s.ms >= since && s.read_ok && pred(s.r)) return s.ms;
    return 0;
}

std::string read_file(const char* path) {
    std::string out;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return out;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    out.erase(std::remove(out.begin(), out.end(), '\r'), out.end());
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 3) {
        std::printf("usage: mt_mock_test <gta6mod_mock.dll> <manual_transmission.dll> [--expect-ui-log F | --write-ui-log F]\n");
        return 2;
    }
    const char* expect_log = nullptr;
    const char* write_log = nullptr;
    for (int i = 3; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--expect-ui-log") == 0) expect_log = argv[i + 1];
        else if (std::strcmp(argv[i], "--write-ui-log") == 0) write_log = argv[i + 1];
    }
    {
        std::string dll = argv[2];   // <package>/bin/manual_transmission.dll
        size_t cut = dll.find_last_of("\\/");
        if (cut != std::string::npos && cut > 0) cut = dll.find_last_of("\\/", cut - 1);
        g_pkg_dir = cut == std::string::npos ? std::string(".") : dll.substr(0, cut);
    }
    HMODULE mock = LoadLibraryA(argv[1]);
    HMODULE plug = LoadLibraryA(argv[2]);
    if (!mock || !plug) { std::printf("cannot load %s / %s\n", argv[1], argv[2]); return 2; }
    auto host = get<const g6_host_api*(G6_CALL*)(void)>(mock, "g6_get_host_api");
    auto reg = get<RegFn>(mock, "g6_mock_register_native");
    mock_step = get<StepFn>(mock, "g6_mock_step");
    ui_frame = get<FrameFn>(mock, "g6_mock_ui_frame");
    ui_transcript = get<TrFn>(mock, "g6_mock_ui_transcript");
    set_pad = get<SetPadFn>(mock, "g6_mock_input_set_pad");
    set_seat = get<SeatFn>(mock, "g6_mock_vehicle_seat");
    set_pause = get<IntFn>(mock, "g6_mock_vehicle_pause");
    dt_enable = get<IntFn>(mock, "g6_mock_drivetrain_enable");
    set_pedal = get<PedalFn>(mock, "g6_mock_vehicle_pedal");
    car_speed = get<SpeedFn>(mock, "g6_mock_vehicle_speed");
    auto ui_errors = get<CountFn>(mock, "g6_mock_ui_errors");
    auto ui_registered = get<CountFn>(mock, "g6_mock_ui_registered");
    auto query = get<g6_plugin_query_fn>(plug, "g6_plugin_query");
    auto load = get<g6_plugin_load_fn>(plug, "g6_plugin_load");
    auto stop = get<g6_plugin_stop_fn>(plug, "g6_plugin_stop");
    auto unload = get<g6_plugin_unload_fn>(plug, "g6_plugin_unload");
    if (!host || !reg || !mock_step || !ui_frame || !ui_transcript || !set_pad || !set_seat || !set_pause || !dt_enable || !set_pedal ||
        !car_speed || !ui_errors || !ui_registered || !query || !load || !stop || !unload) {
        std::printf("missing exports\n");
        return 2;
    }
    reg(0x096275889B8E0EE0ull, n_ped, nullptr);     // PLAYER_PED_ID_0EE0
    reg(0x6094AD011A2EA87Dull, n_vehicle, nullptr); // GET_VEHICLE_PED_IS_USING
    reg(0xFB6BA510A533DF81ull, n_speed, nullptr);   // GET_ENTITY_SPEED
    reg(0x48B3886C1358D0D5ull, n_shake, nullptr);   // SET_CONTROL_SHAKE

    api = host();
    dt = g6_drivetrain_get(api);
    in = g6_input_get(api);
    CHECK(dt && in && g6_vehicle_state_get(api) && g6_ui_get(api), "mock tables");
    const g6_plugin_info* info = query();
    CHECK(info && std::strcmp(info->name, "manual_transmission") == 0 && info->api_major == G6_API_VERSION_MAJOR, "plugin info");
    CHECK(load(api) == G6_OK, "plugin loads");
    CHECK(ui_registered() == 1, "HUD registered");
    g6_script_desc pd{};
    pd.size = sizeof pd;
    pd.name = "probe";
    pd.tick = probe;
    g6_script_id probe_id = 0;
    CHECK(api->script_register(&pd, &probe_id) == G6_OK, "probe registered");

    // ---- on foot: nothing held, nothing claimed, no HUD
    run(30);
    CHECK(!last().read_ok && !last().claimed && applied(&g6_dt_status::applied_gear) == 0, "on foot: no targets, no claims");
    capture_ui("on foot");
    CHECK(std::strstr(ui_transcript(), "draw ") == nullptr, "on foot: HUD draws nothing");

    // ---- passenger, then pilot: nothing
    g_in_car = true;
    set_seat(G6_SEAT_PASSENGER, 1, 0);
    run(20);
    CHECK(!last().claimed && applied(&g6_dt_status::applied_gear) == 0, "passenger: no targets, no claims");
    set_seat(G6_SEAT_AIRCRAFT_PILOT, 9, 1);
    run(20);
    CHECK(!last().claimed && applied(&g6_dt_status::applied_gear) == 0, "pilot: no targets, no claims");

    // ---- drive the car, full throttle in 1st: gear held, limiter bounce, no upshift
    set_seat(G6_SEAT_DRIVER, 1, 0);
    set_pedal(1.0f);
    run(2);
    CHECK(last().read_ok && last().claimed && (last().r.live_targets & G6_DT_GEAR), "driving: gear pinned and buttons claimed");
    const std::uint64_t t_drive = g_now;
    run(300);   // 4.8 s: the mock car reaches the limiter in 1st after about 3 s
    double lo = 1e9, hi = 0;
    bool stayed = true;
    for (const Sample& s : g_samples)
        if (s.ms >= t_drive + 3600 && s.read_ok) {
            lo = std::min(lo, static_cast<double>(s.r.engine_rad_s));
            hi = std::max(hi, static_cast<double>(s.r.engine_rad_s));
            stayed = stayed && s.r.gear == 1;
        }
    if (GetEnvironmentVariableA("MT_TRACE", nullptr, 0) > 0)
        for (const Sample& s : g_samples)
            if (s.ms >= t_drive && s.read_ok)
                std::printf("%llu gear %d eng %.1f clutch %.2f thr %.2f live 0x%x\n", static_cast<unsigned long long>(s.ms), s.r.gear,
                            static_cast<double>(s.r.engine_rad_s), static_cast<double>(s.r.clutch_engagement),
                            static_cast<double>(s.r.throttle), s.r.live_targets);
    CHECK(stayed, "1st held under the limiter (no automatic or instant upshift)");
    CHECK(hi <= kLimit * 0.97 + 8.0 && hi >= kLimit * 0.97 - 1.0 && hi - lo >= 15.0, "limiter bounce: %.0f..%.0f rpm (limit %.0f)", lo * kRadToRpm,
          hi * kRadToRpm, kLimit * kRadToRpm);
    CHECK(applied(&g6_dt_status::upshift_blocked) > 0, "instant upshift blocked (%llu)", static_cast<unsigned long long>(applied(&g6_dt_status::upshift_blocked)));
    CHECK(last().r.live_targets & G6_DT_LIMITER, "limiter target live");
    capture_ui("1st at the limiter");

    // ---- upshift 1 -> 2: timing, then the rumble
    std::uint64_t t_up = g_now;
    tap(G6_PAD_B);
    run(30);
    const std::uint64_t engaged = first(t_up, [](const g6_dt_reading& r) { return r.gear == 2; });
    const std::uint64_t closed = first(engaged, [](const g6_dt_reading& r) { return r.gear == 2 && r.clutch_engagement >= 0.999f && !(r.live_targets & G6_DT_CLUTCH); });
    std::printf("upshift 1->2: engaged after %llu ms, clutch closed after %llu ms\n", static_cast<unsigned long long>(engaged - t_up),
                static_cast<unsigned long long>(closed - t_up));
    CHECK(engaged && engaged - t_up <= 120, "upshift engaged within 120 ms (%llu)", static_cast<unsigned long long>(engaged - t_up));
    CHECK(closed && closed - t_up >= 100 && closed - t_up <= 280, "upshift done in 100..280 ms (%llu)", static_cast<unsigned long long>(closed - t_up));
    CHECK(shook(t_up, 60, 89), "shift rumble 60 ms at 0.35");
    {
        // the open clutch let the engine target bring the revs down to 2nd's gearbox speed before the engage
        double at = 0;
        for (const Sample& s : g_samples) if (s.ms == engaged) at = s.r.engine_rad_s;
        const double want = kLimit * 0.97 * 2.10 / 3.20;   // from about the limiter in 1st (the car slows a little meanwhile)
        CHECK(std::fabs(at - want) / want < 0.10, "upshift: %.0f rpm at the engage, about %.0f expected", at * kRadToRpm, want * kRadToRpm);
    }

    // ---- 2 -> 3, then lift and downshift 3 -> 2 with a rev match
    run(60);
    tap(G6_PAD_B);
    run(40);
    CHECK(last().r.gear == 3, "3rd engaged (%d)", last().r.gear);
    set_pedal(0.0f);
    run(120);   // coast: engine braking brings the revs well under the limit
    const std::uint64_t t_down = g_now;
    const double before = last().r.engine_rad_s;
    tap(G6_PAD_X);
    run(30);
    const std::uint64_t d_eng = first(t_down, [](const g6_dt_reading& r) { return r.gear == 2; });
    const std::uint64_t d_done = first(d_eng, [](const g6_dt_reading& r) { return r.gear == 2 && r.clutch_engagement >= 0.999f && !(r.live_targets & G6_DT_CLUTCH); });
    std::printf("downshift 3->2: engaged after %llu ms, done after %llu ms\n", static_cast<unsigned long long>(d_eng - t_down),
                static_cast<unsigned long long>(d_done - t_down));
    CHECK(d_eng && d_done && d_done - t_down >= 150 && d_done - t_down <= 320, "downshift done in 150..320 ms (shift time x 1.2)");
    double at_engage = 0;
    for (const Sample& s : g_samples) if (s.ms == d_eng) at_engage = s.r.engine_rad_s;
    const double want = before * 2.10 / 1.55;
    CHECK(std::fabs(at_engage - want) / want < 0.08, "rev-matched: %.0f rpm at the engage, %.0f expected", at_engage * kRadToRpm, want * kRadToRpm);
    bool blipped = false;
    for (const Sample& s : g_samples) blipped = blipped || (s.ms > t_down && s.ms < d_eng && (s.r.live_targets & G6_DT_ENGINE));
    CHECK(blipped, "engine target live while the clutch was open");

    // ---- missed downshift: 2nd at the limiter, down to 1st would over-rev
    set_pedal(1.0f);
    run(120);
    const std::uint64_t t_miss = g_now;
    tap(G6_PAD_X);
    run(20);
    CHECK(last().r.gear == 2 && last().r.target_gear == 2, "missed downshift: still in 2nd");
    CHECK(shook(t_miss, 220, 255), "missed-shift rumble 220 ms at full strength");

    // ---- stop, then 2 -> 1 -> R at a standstill
    set_pedal(-1.0f);   // brakes while rolling forward
    run(250);
    CHECK(car_speed() < 1.0, "below 1 m/s, where the mock's brake turns into a negative drive input (%.2f m/s)", car_speed());
    set_pedal(0.0f);
    tap(G6_PAD_X);
    run(40);
    CHECK(last().r.gear == 1, "back in 1st (%d)", last().r.gear);
    // reverse clamp: a negative drive input in 1st (the game's brake near a standstill) does not drive the car forward
    const double rolling = car_speed();
    set_pedal(-1.0f);
    run(60);
    CHECK(car_speed() <= rolling + 0.01, "reverse clamp: brake in 1st does not push the car forward (%.3f -> %.3f m/s)", rolling, car_speed());
    set_pedal(0.0f);
    tap(G6_PAD_X);
    run(40);
    CHECK(last().r.gear == -1, "reverse engaged from 1st at a standstill (%d)", last().r.gear);
    set_pedal(0.6f);
    run(60);
    CHECK(car_speed() < -0.5, "throttle in R drives backwards (%.2f m/s)", car_speed());

    // ---- pause: nothing held, then again
    set_pause(1);
    run(25);
    const std::uint64_t paused_gear = applied(&g6_dt_status::applied_gear);
    run(10);
    CHECK(applied(&g6_dt_status::applied_gear) == paused_gear && !last().claimed, "paused: targets lapse, claims off");
    set_pause(0);
    set_pedal(0.0f);
    run(5);
    CHECK(last().claimed && last().r.gear == -1 && (last().r.live_targets & G6_DT_GEAR), "after the pause: R held again");

    // ---- drivetrain off: nothing held, the reason on the HUD
    dt_enable(0);
    run(5);
    CHECK(!last().claimed, "drivetrain off: no claims");
    capture_ui("drivetrain off");
    CHECK(std::strstr(ui_transcript(), "manual transmission off: drivetrain unavailable") != nullptr, "reason shown on the HUD:\n%s", ui_transcript());
    dt_enable(1);
    run(5);
    CHECK(last().claimed, "drivetrain back: active");

    // ---- a menu holds the input modal (the g6modmenu call): no shift, no claims, nothing held; the HUD still draws
    CHECK(g6_input_has_modal(in), "input ABI 1.1 (modal)");
    CHECK(in->modal_set("modmenu", 1) == G6_OK, "modmenu takes the input modal");
    run(2);
    CHECK(!last().claimed && last().r.live_targets == 0, "menu open: claims released, targets cleared at once (live 0x%x)", last().r.live_targets);
    tap(G6_PAD_B);
    run(10);
    CHECK(last().r.gear == -1 && !last().claimed, "B while the menu is open does not shift (gear %d)", last().r.gear);
    capture_ui("menu open");
    CHECK(std::strstr(ui_transcript(), "draw ") != nullptr, "the gauges keep drawing while a menu is open");
    CHECK(in->modal_set("modmenu", 0) == G6_OK, "modmenu gives the modal back");
    run(3);
    CHECK(last().claimed && last().r.gear == -1 && (last().r.live_targets & G6_DT_GEAR), "menu closed: R held again");

    // ---- settings (mock settings over the test package): a change event rebinds the whole action
    {
        const g6_settings_api* st = g6_settings_get(api);
        g6_settings sh = nullptr;
        CHECK(st && st->open_dir(g_pkg_dir.c_str(), &sh) == G6_OK, "the package's settings (%s)", g_pkg_dir.c_str());
        g6_input_action upa = 0, cla = 0;
        char b[160] = {};
        CHECK(in->action_find("mt.shift_up", &upa) == G6_OK && in->action_find("mt.clutch", &cla) == G6_OK, "actions found");
        CHECK(in->action_bindings(upa, b, sizeof b) == G6_OK && std::strcmp(b, "KEY_E, PAD_B") == 0, "shift_up from settings.json: %s", b);
        CHECK(in->action_bindings(cla, b, sizeof b) == G6_OK && std::strcmp(b, "KEY_LSHIFT, PAD_LB") == 0, "clutch from settings.json: %s", b);
        if (st && sh) {
            CHECK(st->set_keybind(sh, "shift_up", 0x55, G6_PAD_Y) == G6_OK, "shift_up -> U / Y");
            run(2);
            CHECK(in->action_bindings(upa, b, sizeof b) == G6_OK && std::strcmp(b, "KEY_U, PAD_Y") == 0, "rebound on the change event: %s", b);
            tap(G6_PAD_B);
            run(30);
            CHECK(last().r.gear == -1, "B no longer shifts (gear %d)", last().r.gear);
            set_seat(G6_SEAT_DRIVER, 2, 0);   // another car, at rest in 1st (the first one still rolls backwards)
            run(5);
            tap(G6_PAD_Y);
            run(30);
            CHECK(last().r.gear == 2, "Y shifts 1 -> 2 (gear %d)", last().r.gear);
            // manual_clutch: LB is the clutch (digital); held, it opens the clutch; let go, the clutch goes back to the game
            CHECK(st->set_text(sh, "mode", "manual_clutch") == G6_OK, "mode -> manual_clutch");
            run(2);
            g6_pad_state p = pad(G6_PAD_LB);
            set_pad(0, &p);
            run(4);
            CHECK((last().r.live_targets & G6_DT_CLUTCH) && last().r.clutch_engagement == 0.0f, "LB held: clutch open (live 0x%x, %.2f)",
                  last().r.live_targets, static_cast<double>(last().r.clutch_engagement));
            p = pad(0);
            set_pad(0, &p);
            run(10);
            CHECK(!(last().r.live_targets & G6_DT_CLUTCH), "LB let go: the clutch back to the game");
            CHECK(st->set_text(sh, "mode", "manual") == G6_OK && st->set_keybind(sh, "shift_up", 0x45, G6_PAD_B) == G6_OK, "settings back");
            run(2);
            CHECK(in->action_bindings(upa, b, sizeof b) == G6_OK && std::strcmp(b, "KEY_E, PAD_B") == 0, "E / B again: %s", b);
        }
    }

    // ---- out of the car: released at once (claims) and within the lapse (targets)
    g_in_car = false;
    set_seat(G6_SEAT_NONE, 0, 0);
    run(20);
    const std::uint64_t exit_gear = applied(&g6_dt_status::applied_gear);
    run(20);
    CHECK(!last().claimed && applied(&g6_dt_status::applied_gear) == exit_gear, "on foot again: targets lapsed, no claims");

    // ---- stop and unload while driving
    g_in_car = true;
    set_seat(G6_SEAT_DRIVER, 1, 0);
    run(5);
    CHECK(last().claimed, "driving before stop");
    stop();
    run(3);
    CHECK(!last().claimed && !(last().r.live_targets & ~0u), "stop: claims and targets released (live 0x%x)", last().r.live_targets);
    api->script_unregister(probe_id);
    unload();
    CHECK(ui_registered() == 0, "unload unregisters the HUD");
    CHECK(ui_errors() == 0, "no UI errors (%d)", ui_errors());

    if (write_log) {
        FILE* f = nullptr;
        if (fopen_s(&f, write_log, "wb") == 0 && f) {
            std::fputs("# Mock UI transcript of sdk/examples/manual_transmission (manual_transmission.dll) in mt_mock_test.exe.\n", f);
            std::fputs("# Written by: build\\mt_mock_test.exe build\\gta6mod_mock.dll build\\manual_transmission.dll --write-ui-log <this file>\n", f);
            std::fputs(g_ui_log.c_str(), f);
            std::fclose(f);
            std::printf("wrote %s\n", write_log);
        }
    }
    if (expect_log) {
        std::string want_log = read_file(expect_log);
        size_t pos = 0;
        while (pos < want_log.size() && want_log[pos] == '#') pos = want_log.find('\n', pos) + 1;
        want_log = want_log.substr(pos);
        CHECK(want_log == g_ui_log, "HUD transcript equals %s (rewrite with --write-ui-log after a deliberate change)", expect_log);
        if (want_log != g_ui_log) {
            size_t i = 0;
            while (i < want_log.size() && i < g_ui_log.size() && want_log[i] == g_ui_log[i]) ++i;
            const size_t ls = g_ui_log.rfind('\n', i) == std::string::npos ? 0 : g_ui_log.rfind('\n', i) + 1;
            std::printf("first difference at byte %zu, line: %.160s\n", i, g_ui_log.c_str() + ls);
        }
    }
    std::printf("mt_mock_test: %d passed, %d failed\n", mt_test::g_pass, mt_test::g_fail);
    return mt_test::g_fail ? 1 : 0;
}
