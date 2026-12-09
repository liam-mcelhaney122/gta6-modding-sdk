// C++ helper over g6_settings_api (gta6mod.h, API 0.8). Header-only; the C table is the contract.
//
//   g6::Settings cfg = g6::Settings::open_self(api);    // in g6_plugin_load
//   int ms = cfg.get_int("shift_time_ms", 180);          // fallback when settings are missing or the key is wrong
//
// Every getter returns the fallback when the runtime has no settings (API < 0.8, the C mock), the package has no
// settings.json, or the key/type does not match. Only the first failure is logged (host_api->log), so a getter may run every tick.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

#include "gta6mod/gta6mod.h"

namespace g6 {

// A keybind setting's value: a keyboard key and an Xbox button for one action (either may be 0 = none).
struct KeyBind {
    std::uint32_t vk = 0;       // Windows virtual-key code
    std::uint32_t button = 0;   // one G6_PAD_* button bit, or G6_KEYBIND_LT / G6_KEYBIND_RT
};

// The input layer's binding text for a keybind ("KEY_0x45, PAD_B"; "none" when both halves are empty): pass it to
// g6_input_api.action_register (g6_input_action_desc bindings) or action_rebind, so one action follows the setting.
inline std::string binding_text(KeyBind b) {
    static constexpr struct { std::uint32_t code; const char* name; } kPad[] = {
        { G6_PAD_A, "PAD_A" }, { G6_PAD_B, "PAD_B" }, { G6_PAD_X, "PAD_X" }, { G6_PAD_Y, "PAD_Y" },
        { G6_PAD_LB, "PAD_LB" }, { G6_PAD_RB, "PAD_RB" }, { G6_KEYBIND_LT, "PAD_LT" }, { G6_KEYBIND_RT, "PAD_RT" },
        { G6_PAD_LS, "PAD_LS" }, { G6_PAD_RS, "PAD_RS" }, { G6_PAD_BACK, "PAD_BACK" }, { G6_PAD_START, "PAD_START" },
        { G6_PAD_UP, "PAD_UP" }, { G6_PAD_DOWN, "PAD_DOWN" }, { G6_PAD_LEFT, "PAD_LEFT" }, { G6_PAD_RIGHT, "PAD_RIGHT" },
    };
    std::string out;
    if (b.vk >= 1 && b.vk <= 0xFE) {
        char k[16];
        std::snprintf(k, sizeof k, "KEY_0x%02X", static_cast<unsigned>(b.vk));
        out = k;
    }
    for (const auto& p : kPad)
        if (p.code == b.button) {
            if (!out.empty()) out += ", ";
            out += p.name;
        }
    return out.empty() ? std::string("none") : out;
}

class Settings {
public:
    Settings() = default;

    // The package of the module this header is compiled into (its DLL's folder, see mod_package.md section 6).
    static Settings open_self(const g6_host_api* host) {
        Settings s;
        s.host_ = host;
        s.api_ = g6_settings_get(host);
        if (!s.api_) return s;
        const g6_status st = s.api_->open_self(reinterpret_cast<const void*>(&Settings::open_self), &s.h_);
        if (st != G6_OK) s.note("open_self", st);
        return s;
    }
    static Settings open_dir(const g6_host_api* host, const char* package_dir_utf8) {
        Settings s;
        s.host_ = host;
        s.api_ = g6_settings_get(host);
        if (!s.api_) return s;
        const g6_status st = s.api_->open_dir(package_dir_utf8, &s.h_);
        if (st != G6_OK) s.note("open_dir", st);
        return s;
    }

    bool valid() const { return api_ && h_; }
    g6_settings handle() const { return h_; }
    const g6_settings_api* api() const { return api_; }

    bool get_bool(const char* key, bool fallback) const {
        std::int32_t v = 0;
        return check(key, valid() ? api_->get_bool(h_, key, &v) : G6_E_NOT_IMPLEMENTED) ? v != 0 : fallback;
    }
    std::int32_t get_int(const char* key, std::int32_t fallback) const {
        std::int32_t v = 0;
        return check(key, valid() ? api_->get_int(h_, key, &v) : G6_E_NOT_IMPLEMENTED) ? v : fallback;
    }
    double get_float(const char* key, double fallback) const {
        double v = 0;
        return check(key, valid() ? api_->get_float(h_, key, &v) : G6_E_NOT_IMPLEMENTED) ? v : fallback;
    }
    std::uint32_t get_key(const char* key, std::uint32_t fallback_vk) const {
        std::uint32_t v = 0;
        return check(key, valid() ? api_->get_key(h_, key, &v) : G6_E_NOT_IMPLEMENTED) ? v : fallback_vk;
    }
    std::uint32_t get_color(const char* key, std::uint32_t fallback_rgba) const {
        std::uint32_t v = 0;
        return check(key, valid() ? api_->get_color(h_, key, &v) : G6_E_NOT_IMPLEMENTED) ? v : fallback_rgba;
    }
    KeyBind get_keybind(const char* key, KeyBind fallback) const {
        KeyBind v;
        return check(key, valid() ? api_->get_keybind(h_, key, &v.vk, &v.button) : G6_E_NOT_IMPLEMENTED) ? v : fallback;
    }
    // enum value, string, or any other type in its text form
    std::string get_text(const char* key, const char* fallback) const {
        if (!valid()) return fallback;
        size_t len = 0;
        char small[256];
        g6_status st = api_->get_text(h_, key, small, sizeof small, &len);
        if (st == G6_OK) return std::string(small, len);
        if (st == G6_E_INVALID_ARG && len >= sizeof small) {
            std::string big(len + 1, '\0');
            st = api_->get_text(h_, key, big.data(), big.size(), &len);
            if (st == G6_OK) { big.resize(len); return big; }
        }
        check(key, st);
        return fallback;
    }

    g6_status set_bool(const char* key, bool v) const { return valid() ? api_->set_bool(h_, key, v ? 1 : 0) : G6_E_NOT_IMPLEMENTED; }
    g6_status set_int(const char* key, std::int32_t v) const { return valid() ? api_->set_int(h_, key, v) : G6_E_NOT_IMPLEMENTED; }
    g6_status set_float(const char* key, double v) const { return valid() ? api_->set_float(h_, key, v) : G6_E_NOT_IMPLEMENTED; }
    g6_status set_key(const char* key, std::uint32_t vk) const { return valid() ? api_->set_key(h_, key, vk) : G6_E_NOT_IMPLEMENTED; }
    g6_status set_color(const char* key, std::uint32_t rgba) const { return valid() ? api_->set_color(h_, key, rgba) : G6_E_NOT_IMPLEMENTED; }
    g6_status set_keybind(const char* key, KeyBind b) const { return valid() ? api_->set_keybind(h_, key, b.vk, b.button) : G6_E_NOT_IMPLEMENTED; }
    g6_status set_text(const char* key, const char* text) const { return valid() ? api_->set_text(h_, key, text) : G6_E_NOT_IMPLEMENTED; }
    g6_status reset(const char* key = nullptr) const { return valid() ? api_->reset(h_, key) : G6_E_NOT_IMPLEMENTED; }
    g6_status save() const { return valid() ? api_->save(h_) : G6_E_NOT_IMPLEMENTED; }

    // fn runs on the script thread at the next tick after a "live" setting changed (once per key).
    g6_status subscribe(g6_settings_changed_fn fn, void* user, std::uint32_t* id = nullptr) const {
        return valid() ? api_->subscribe(h_, fn, user, id) : G6_E_NOT_IMPLEMENTED;
    }
    g6_status unsubscribe(std::uint32_t id) const { return api_ ? api_->unsubscribe(id) : G6_E_NOT_IMPLEMENTED; }

    // Polling alternative to subscribe: changes whenever any value changed.
    std::uint64_t revision() const {
        g6_settings_info i{};
        i.size = sizeof i;
        return valid() && api_->info(h_, &i) == G6_OK ? i.revision : 0;
    }

private:
    bool check(const char* key, g6_status st) const {
        if (st == G6_OK) return true;
        if (st != G6_E_NOT_IMPLEMENTED) note(key, st);
        return false;
    }
    void note(const char* what, g6_status st) const {
        if (warned_ || !host_ || !host_->log) return;
        warned_ = true;
        char msg[200];
        std::snprintf(msg, sizeof msg, "settings: %s failed (status %d); using the built-in default", what ? what : "?",
                      static_cast<int>(st));
        host_->log(G6_LOG_WARN, "settings", msg);
    }

    const g6_host_api* host_ = nullptr;
    const g6_settings_api* api_ = nullptr;
    g6_settings h_ = nullptr;
    mutable bool warned_ = false;
};

}  // namespace g6
