// manual_transmission.dll: Forza-style manual gearbox for GTA VI, a gta6mod plugin built ONLY on the SDK's C ABI:
// the input layer (actions and claims), the vehicle-state readers, the drivetrain targets, the HUD drawing table,
// the mod settings (through mt::SettingsSource) and three natives (vehicle speed, rumble). No offsets, no hooks of
// its own. The logic lives in pure files: mt_gearbox (shifts), mt_tuning (settings), mt_gauges (HUD geometry).
//
// Threads: tick() runs on the game script thread (inputs, readings, targets, natives) and publishes what the HUD
// shows under a lock; hud() runs on the render thread and only draws that snapshot (natives are refused there).
#include "gta6mod/gta6mod.h"

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "mt_gauges.hpp"
#include "mt_gearbox.hpp"
#include "mt_settings_g6.hpp"
#include "mt_tuning.hpp"

namespace {

// Natives (sdk/include/gta6mod/natives.h, all [observed] in 1.0.2.1; signatures from the manifest).
constexpr std::uint64_t kPlayerPedId = 0x096275889B8E0EE0ull;          // Ped PLAYER_PED_ID_0EE0()                       ">e"
constexpr std::uint64_t kGetVehiclePedIsUsing = 0x6094AD011A2EA87Dull; // Vehicle GET_VEHICLE_PED_IS_USING(Ped, u64)     "eq>e"
constexpr std::uint64_t kGetEntitySpeed = 0xFB6BA510A533DF81ull;       // float GET_ENTITY_SPEED(Entity) m/s             "e>f"
constexpr std::uint64_t kSetControlShake = 0x48B3886C1358D0D5ull;      // void SET_CONTROL_SHAKE(int pad, int ms, int f) "iii>n"

constexpr const char* kName = "manual_transmission";
constexpr double kMessageMs = 5000.0;   // how long a "why it is off" line stays on the HUD

struct HudSnap {
    bool visible = false;
    bool have_rpm = false;
    double rpm = 0, redline_rpm = mt::kNaN, rev_limit_rpm = mt::kNaN;
    std::string gear = "-";
    bool shift_light = false;
    double speed_mps = mt::kNaN, top_speed_mps = mt::kNaN;
    bool mph = false;
    std::uint32_t needle = 0;
    double scale = 1.0;
    char message[160] = {};
};

struct State {
    const g6_host_api* api = nullptr;
    const g6_input_api* in = nullptr;
    const g6_vehicle_state_api* vs = nullptr;
    const g6_drivetrain_api* dt = nullptr;
    const g6_ui_api* ui = nullptr;
    const g6_ui_draw_api* draw = nullptr;
    std::unique_ptr<mt::G6Settings> settings;
    mt::Tuning tune;
    mt::Gearbox box;
    g6_script_id script = 0;
    g6_ui_id frame = 0;
    g6_input_action up = 0, down = 0, clutch = 0;
    bool claimed = false;
    std::uint32_t sent = 0;               // target bits sent last tick
    g6_status last_target_error = G6_OK;
    mt::Inactive last_why = mt::Inactive::OnFoot;
    double message_until = 0;
    std::string message;
    bool stall_noted = false;
    bool stopped = false;
} g;

std::mutex g_hud_lock;
HudSnap g_hud;

void logf(g6_log_level level, const char* fmt, ...) {
    if (!g.api || !g.api->log) return;
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g.api->log(level, kName, buf);
}

struct Call {
    g6_native_call c{};
    Call() { c.size = sizeof c; }
    Call& u(std::uint64_t v) { if (c.argc < G6_MAX_NATIVE_ARGS) c.args[c.argc++] = v; return *this; }
    Call& e(g6_entity v) { return u(v.lo).u(v.hi); }
    bool run(std::uint64_t hash) { return g.api->native_invoke_hash(hash, &c) == G6_OK; }
};

// m/s of the vehicle the player uses; NaN when a native is refused or there is no vehicle.
double vehicle_speed() {
    Call ped;
    if (!ped.run(kPlayerPedId)) return mt::kNaN;
    Call veh;
    if (!veh.e(g6_entity{ ped.c.ret[0], ped.c.ret[1] }).u(0).run(kGetVehiclePedIsUsing)) return mt::kNaN;
    const g6_entity v{ veh.c.ret[0], veh.c.ret[1] };
    if (!g6_entity_valid(v)) return mt::kNaN;
    Call sp;
    if (!sp.e(v).run(kGetEntitySpeed)) return mt::kNaN;
    const double s = g6_ret_float(sp.c.ret[0]);
    return std::isfinite(s) && s >= 0.0 && s < 300.0 ? s : mt::kNaN;   // reject implausible values
}

void rumble(std::int32_t ms, double strength) {
    if (ms <= 0 || strength <= 0) return;
    const auto f = static_cast<std::int32_t>(std::lround(std::fmin(1.0, strength) * 255.0));
    Call().u(g6_arg_int(0)).u(g6_arg_int(ms)).u(g6_arg_int(f)).run(kSetControlShake);
}

mt::Drivetrain convert(const g6_dt_reading& rd) {
    mt::Drivetrain r;
    r.valid = rd.valid != 0;
    r.gear = rd.gear;
    r.target_gear = rd.target_gear;
    const std::int32_t count = static_cast<std::int32_t>(rd.ratio_count < G6_DT_MAX_RATIOS ? rd.ratio_count : G6_DT_MAX_RATIOS);
    int fwd = rd.forward_gears;
    if (fwd > mt::kMaxForwardGears) fwd = mt::kMaxForwardGears;
    if (fwd < 0) fwd = 0;
    for (int i = 0; i < fwd; ++i) {
        const std::int32_t idx = rd.first_forward_index + i;
        if (idx < 0 || idx >= count) { fwd = i; break; }
        const double q = std::fabs(static_cast<double>(rd.ratios[idx]));
        if (!std::isfinite(q) || q <= 0) { fwd = i; break; }
        r.forward_ratio[static_cast<size_t>(i)] = q;
    }
    r.forward_gears = fwd;
    if (rd.reverse_index >= 0 && rd.reverse_index < count) {
        const double q = std::fabs(static_cast<double>(rd.ratios[rd.reverse_index]));
        r.has_reverse = std::isfinite(q) && q > 0;
        r.reverse_ratio = r.has_reverse ? q : 0.0;
    }
    r.final_drive = rd.final_drive;
    r.engine_rad_s = rd.engine_rad_s;
    r.idle_rad_s = rd.idle_rad_s;
    r.redline_rad_s = rd.redline_rad_s;
    r.rev_limit_rad_s = rd.rev_limit_rad_s;
    r.clutch_engagement = rd.clutch_engagement;
    r.shifting = rd.shifting != 0;
    r.continuous_ratio = rd.continuous_ratio != 0;
    r.engine_count = rd.engine_count;
    if (!std::isfinite(r.engine_rad_s)) r.valid = false;
    return r;
}

std::uint32_t send_targets(const mt::Targets& t) {
    g6_dt_targets q{};
    q.size = sizeof q;
    if (t.gear) { q.set |= G6_DT_GEAR; q.gear = t.gear_value; }
    if (t.clutch) { q.set |= G6_DT_CLUTCH; q.clutch = static_cast<float>(t.clutch_value); }
    if (t.throttle != mt::ThrottleMode::None) {
        q.set |= G6_DT_THROTTLE;
        q.throttle_mode = t.throttle == mt::ThrottleMode::Absolute ? G6_DT_THROTTLE_ABSOLUTE : G6_DT_THROTTLE_SCALE;
        q.throttle_value = static_cast<float>(t.throttle_value);
        q.throttle_min = static_cast<float>(t.throttle_min);
        q.throttle_max = static_cast<float>(t.throttle_max);
    }
    if (t.limiter) {
        q.set |= G6_DT_LIMITER;
        q.limiter_rad_s = static_cast<float>(t.limiter_rad_s);
        q.limiter_band_rad_s = static_cast<float>(t.limiter_band_rad_s);
    }
    if (t.reverse_clamp) { q.set |= G6_DT_REVERSE_CLAMP; q.reverse_clamp = G6_DT_REVCLAMP_FORWARD_GEARS; }
    if (t.engine_match) { q.set |= G6_DT_ENGINE; q.engine_mode = G6_DT_ENGINE_MATCH_GEAR; q.engine_match_gear = t.engine_match_gear; }
    if (t.shift_time) { q.set |= G6_DT_SHIFT_TIME; q.shift_time_s = static_cast<float>(t.shift_time_s); }
    q.clear = g.sent & ~q.set;
    if (!q.set && !q.clear) return 0;
    const g6_status st = g.dt->set_targets(G6_DT_PLAYER_VEHICLE, &q);
    if (st != G6_OK) {
        // a clear-only request refused (drivetrain just turned off, vehicle gone) is fine: those targets lapse anyway
        if (q.set && st != g.last_target_error) logf(G6_LOG_WARN, "drivetrain refused the targets (status %d, bits 0x%02x)", static_cast<int>(st), q.set);
        g.last_target_error = st;
        return 0;   // a refused request changed nothing; whatever lived lapses on its own
    }
    g.last_target_error = G6_OK;
    return q.set;
}

void set_claims(bool on) {
    if (on == g.claimed || !g.in) return;
    for (g6_input_action a : { g.up, g.down, g.clutch })
        if (a) g.in->claim_set(a, on ? 1 : 0);
    g.claimed = on;
}

// The settings own the bindings: the whole action follows its keybind setting (an ini line written from an older
// default cannot shadow it). The clutch keeps a trigger term from the ini (an analog clutch on LT).
void bind_actions(const mt::Tuning& t) {
    if (!g.in) return;
    auto set = [](g6_input_action a, const std::string& text) {
        if (a && g.in->action_rebind(a, text.c_str()) != G6_OK) logf(G6_LOG_WARN, "could not bind '%s'", text.c_str());
    };
    set(g.up, mt::bind_text(t.shift_up));
    set(g.down, mt::bind_text(t.shift_down));
    if (g.clutch) {
        char cur[256] = {};
        if (g.in->action_bindings(g.clutch, cur, sizeof cur) == G6_OK) set(g.clutch, mt::clutch_text(t.clutch, cur));
    }
}

void apply_tuning(const mt::Tuning& t) {
    const mt::Tuning old = g.tune;
    g.tune = t;
    if (old.mode != t.mode) logf(G6_LOG_INFO, "mode: %s", mt::mode_text(t.mode));
    const auto same = [](mt::Bind a, mt::Bind b) { return a.vk == b.vk && a.button == b.button; };
    if (!same(old.shift_up, t.shift_up) || !same(old.shift_down, t.shift_down) || !same(old.clutch, t.clutch)) bind_actions(t);
}

// settings change event (script thread, the tick after the change; once per changed key)
void G6_CALL on_setting(void*, const char* key) {
    logf(G6_LOG_DEBUG, "setting changed: %s", key ? key : "?");
    apply_tuning(mt::load_tuning(*g.settings));
}

bool state(g6_input_action a, g6_input_action_state& s) {
    s = {};
    s.size = sizeof s;
    return g.in && a && g.in->action_state(a, &s) == G6_OK;
}

void G6_CALL tick(void*) {
    if (g.stopped) return;
    const mt::Tuning& tune = g.tune;
    if (tune.stall && !g.stall_noted) {
        g.stall_noted = true;
        logf(G6_LOG_INFO, "'stall' is not supported: the game holds the engine at idle and no SDK target stops it; ignored");
    }

    mt::World w;
    w.now_ms = static_cast<double>(g.api->game_time_ms());
    g6_vehicle_state vs{};
    vs.size = sizeof vs;
    if (g.vs && g.vs->read(&vs) == G6_OK) {
        w.in_play = vs.in_play != 0;
        w.aircraft = vs.aircraft != 0;
        w.vehicle = vs.vehicle;
        w.seat = vs.seat == G6_SEAT_DRIVER ? mt::Seat::Driver
               : vs.seat == G6_SEAT_AIRCRAFT_PILOT ? mt::Seat::Pilot
               : vs.seat == G6_SEAT_PASSENGER ? mt::Seat::Passenger : mt::Seat::None;
    }
    g6_dt_status st{};
    st.size = sizeof st;
    w.dt_available = g.dt && g.dt->status(&st) == G6_OK && st.available != 0;
    const bool driving = w.seat == mt::Seat::Driver && w.in_play && !w.aircraft;
    mt::Drivetrain r;
    if (driving && w.dt_available) {
        g6_dt_reading rd{};
        rd.size = sizeof rd;
        if (g.dt->read(G6_DT_PLAYER_VEHICLE, &rd) == G6_OK) r = convert(rd);
    }
    if (driving) w.speed_mps = vehicle_speed();
    if (g.in) {
        g6_input_frame f{};
        f.size = sizeof f;
        // the overlay menu, another owner's input modal (g6modmenu), the window in the background, runtime stopping
        w.input_gated = g.in->frame_info(&f) == G6_OK && f.gate != 0;
    }

    mt::Controls c;
    g6_input_action_state s;
    if (state(g.up, s)) c.up = s.just_pressed != 0;
    if (state(g.down, s)) c.down = s.just_pressed != 0;
    if (state(g.clutch, s)) c.pedal = s.value;

    const mt::Output o = g.box.step(tune, w, r, c);

    set_claims(o.claim);
    if (g.dt && (o.t.any() || g.sent)) g.sent = send_targets(o.t);

    if (o.inactive != g.last_why) {
        const bool tell = o.inactive == mt::Inactive::DrivetrainUnavailable || o.inactive == mt::Inactive::NoReading ||
                          o.inactive == mt::Inactive::ContinuousRatio || o.inactive == mt::Inactive::NoGearbox;
        if (tell) {
            char line[200];
            if (o.inactive == mt::Inactive::DrivetrainUnavailable && st.reason[0])
                std::snprintf(line, sizeof line, "manual transmission off: %s (%.120s)", mt::inactive_text(o.inactive), st.reason);
            else
                std::snprintf(line, sizeof line, "manual transmission off: %s", mt::inactive_text(o.inactive));
            logf(G6_LOG_INFO, "%s", line);
            g.message = line;
            g.message_until = w.now_ms + kMessageMs;
        } else {
            logf(G6_LOG_DEBUG, "%s", mt::inactive_text(o.inactive));
        }
        g.last_why = o.inactive;
    }
    if (o.ev.shift_started) logf(G6_LOG_DEBUG, "shift %s from %d", o.ev.shift_started > 0 ? "up" : "down", g.box.held_gear());
    if (o.ev.missed != mt::Missed::None) logf(G6_LOG_INFO, "missed shift: %s", mt::missed_text(o.ev.missed));
    if (tune.rumble) {
        if (o.ev.rumble == mt::Rumble::Shift) rumble(tune.shift_rumble_ms, tune.shift_rumble_strength);
        else if (o.ev.rumble == mt::Rumble::Missed) rumble(tune.missed_rumble_ms, tune.missed_rumble_strength);
    }

    HudSnap h;
    h.visible = tune.show_gauges && o.d.driving;
    h.have_rpm = o.d.have_reading;
    h.rpm = o.d.rpm;
    h.redline_rpm = o.d.redline_rpm;
    h.rev_limit_rpm = o.d.rev_limit_rpm;
    h.gear = o.d.gear;
    h.shift_light = o.d.shift_light;
    h.speed_mps = o.d.speed_mps;
    h.top_speed_mps = o.d.top_speed_mps;
    h.mph = tune.unit == mt::SpeedUnit::Mph;
    h.needle = mt::gauge::from_settings_rgba(tune.needle_rgba);
    h.scale = tune.gauge_scale;
    if (w.now_ms < g.message_until) std::snprintf(h.message, sizeof h.message, "%s", g.message.c_str());
    std::lock_guard<std::mutex> lk(g_hud_lock);
    g_hud = h;
}

void replay(const g6_ui_draw_api* d, const std::vector<mt::gauge::Cmd>& cmds) {
    using mt::gauge::Kind;
    std::vector<g6_ui_vec2> pts;
    for (const mt::gauge::Cmd& k : cmds) {
        const float x0 = static_cast<float>(k.x0), y0 = static_cast<float>(k.y0), x1 = static_cast<float>(k.x1),
                    y1 = static_cast<float>(k.y1), r0 = static_cast<float>(k.r0), w = static_cast<float>(k.width);
        switch (k.kind) {
        case Kind::CircleFilled: d->circle_filled(x0, y0, r0, k.color, 0); break;
        case Kind::Circle: d->circle(x0, y0, r0, k.color, 0, w); break;
        case Kind::Arc: d->arc(x0, y0, r0, static_cast<float>(k.a0), static_cast<float>(k.a1), k.color, 0, w); break;
        case Kind::Line: d->line(x0, y0, x1, y1, k.color, w); break;
        case Kind::Text: d->text(x0, y0, w, k.color, k.align, k.text.c_str()); break;
        case Kind::ConvexPoly:
        case Kind::Polyline:
            pts.clear();
            for (const auto& p : k.points) pts.push_back(g6_ui_vec2{ static_cast<float>(p.x), static_cast<float>(p.y) });
            if (k.kind == Kind::ConvexPoly) d->convex_poly_filled(pts.data(), static_cast<std::int32_t>(pts.size()), k.color);
            else d->polyline(pts.data(), static_cast<std::int32_t>(pts.size()), k.color, w, 0);
            break;
        }
    }
}

void G6_CALL hud(const g6_ui_frame* frame, void*) {
    HudSnap h;
    {
        std::lock_guard<std::mutex> lk(g_hud_lock);
        h = g_hud;
    }
    if (!h.visible || !g.draw || !frame) return;
    g6_ui_viewport vp{};
    vp.size = sizeof vp;
    const double dpi = g.draw->viewport(&vp) == G6_OK ? vp.dpi_scale : 1.0;
    mt::gauge::HudView v;
    v.rpm = h.rpm;
    v.have_rpm = h.have_rpm;
    v.redline_rpm = h.redline_rpm;
    v.rev_limit_rpm = h.rev_limit_rpm;
    v.gear = h.gear;
    v.shift_light = h.shift_light;
    v.speed_mps = h.speed_mps;
    v.top_speed_mps = h.top_speed_mps;
    v.mph = h.mph;
    v.needle = h.needle;
    v.message = h.message;
    replay(g.draw, mt::gauge::build_hud(v, mt::gauge::layout(frame->display_w, frame->display_h, dpi, h.scale)));
}

g6_input_action add_action(const char* name, std::uint32_t kind, const std::string& bindings, const char* label) {
    g6_input_action_desc d{};
    d.size = sizeof d;
    d.kind = kind;
    d.name = name;
    d.bindings = bindings.c_str();
    d.label = label;
    g6_input_action a = 0;
    const g6_status s = g.in->action_register(&d, &a);
    if (s != G6_OK) logf(G6_LOG_WARN, "input action %s not registered (status %d)", name, static_cast<int>(s));
    return s == G6_OK ? a : 0;
}

void release_all() {
    set_claims(false);
    if (g.dt && g.sent) {
        g6_dt_targets q{};
        q.size = sizeof q;
        q.clear = G6_DT_ALL;
        g.dt->set_targets(G6_DT_PLAYER_VEHICLE, &q);
        g.sent = 0;
    }
    std::lock_guard<std::mutex> lk(g_hud_lock);
    g_hud.visible = false;
}

}  // namespace

extern "C" {

__declspec(dllexport) const g6_plugin_info* G6_CALL g6_plugin_query(void) {
    static const g6_plugin_info info = { sizeof(g6_plugin_info), kName, "0.1.0", G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR };
    return &info;
}

__declspec(dllexport) g6_status G6_CALL g6_plugin_load(const g6_host_api* api) {
    if (!api) return G6_E_INVALID_ARG;
    g.api = api;
    g.stopped = false;
    g.in = g6_input_get(api);
    g.vs = g6_vehicle_state_get(api);
    g.dt = g6_drivetrain_get(api);
    g.ui = g6_ui_get(api);
    g.draw = g.ui ? g6_ui_draw_get(g.ui) : nullptr;
    bool real = false;
    g.settings = mt::make_settings_source(api, &real);
    g.tune = mt::load_tuning(*g.settings);
    if (!g.vs || !g.dt) logf(G6_LOG_WARN, "the runtime has no vehicle-state or drivetrain table (API 0.6 needed): the mod stays off");
    if (!real) logf(G6_LOG_INFO, "no settings table or package: using the built-in defaults (mode %s)", mt::mode_text(g.tune.mode));

    if (g.in) {
        // the actions' names are the modal owner "mt" (sdk/docs/input.md, "Modal")
        g.up = add_action("mt.shift_up", G6_INPUT_DIGITAL, mt::bind_text(g.tune.shift_up), "Shift up (settings: shift_up)");
        g.down = add_action("mt.shift_down", G6_INPUT_DIGITAL, mt::bind_text(g.tune.shift_down), "Shift down (settings: shift_down)");
        g.clutch = add_action("mt.clutch", G6_INPUT_ANALOG, mt::bind_text(g.tune.clutch),
                              "Clutch (settings: clutch; an analog trigger term here is kept)");
        bind_actions(g.tune);   // over an ini line from an older default
        if (!(g.in->caps() & G6_INPUT_CAP_CLAIM_PAGE))
            logf(G6_LOG_INFO, "input claiming unavailable (no LarpCity input page): the game also sees the shift buttons");
    } else {
        logf(G6_LOG_WARN, "the runtime has no input table (API 0.5 needed): no shifting");
    }

    g6_script_desc sd{};
    sd.size = sizeof sd;
    sd.name = kName;
    sd.tick = tick;
    const g6_status s = api->script_register(&sd, &g.script);
    if (s != G6_OK) return s;
    if (real && !g.settings->subscribe(on_setting, nullptr)) logf(G6_LOG_WARN, "settings change events unavailable: changes apply at the next start");

    if (g.draw) {
        g6_ui_frame_desc fd{};
        fd.size = sizeof fd;
        fd.flags = G6_UI_FRAME_ALWAYS;
        fd.name = kName;
        fd.draw = hud;
        if (g.ui->frame_register(&fd, &g.frame) != G6_OK) {
            g.frame = 0;
            logf(G6_LOG_INFO, "HUD not available (UI overlay off)");
        }
    } else {
        logf(G6_LOG_INFO, "HUD not available (no UI drawing table)");
    }
    return G6_OK;
}

__declspec(dllexport) void G6_CALL g6_plugin_stop(void) {
    release_all();
    g.stopped = true;
}

__declspec(dllexport) void G6_CALL g6_plugin_unload(void) {
    if (!g.stopped) release_all();
    g.stopped = true;
    if (g.ui && g.frame) g.ui->frame_unregister(g.frame);
    if (g.script) g.api->script_unregister(g.script);
    for (g6_input_action a : { g.up, g.down, g.clutch })
        if (g.in && a) g.in->action_unregister(a);
    g.frame = 0;
    g.script = 0;
    g.up = g.down = g.clutch = 0;
    if (g.settings) g.settings->unsubscribe();
    g.settings.reset();
}

}  // extern "C"
