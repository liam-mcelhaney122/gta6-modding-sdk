// Manual transmission: the SettingsSource over the runtime's settings table (g6::Settings, gta6mod/settings.hpp).
// A key the package's settings.json does not declare (a tunable left at its built-in value) reads the fallback
// without a warning; a declared key of another type still warns once (g6::Settings).
#pragma once
#include <memory>

#include "gta6mod/gta6mod.h"
#include "gta6mod/settings.hpp"
#include "mt_tuning.hpp"

namespace mt {

class G6Settings final : public SettingsSource {
public:
    explicit G6Settings(g6::Settings s) : s_(s) {}
    bool get_bool(const char* k, bool f) const override { return has(k) ? s_.get_bool(k, f) : f; }
    std::int32_t get_int(const char* k, std::int32_t f) const override { return has(k) ? s_.get_int(k, f) : f; }
    double get_float(const char* k, double f) const override { return has(k) ? s_.get_float(k, f) : f; }
    std::uint32_t get_key(const char* k, std::uint32_t f) const override { return has(k) ? s_.get_key(k, f) : f; }
    std::uint32_t get_color(const char* k, std::uint32_t f) const override { return has(k) ? s_.get_color(k, f) : f; }
    std::string get_text(const char* k, const char* f) const override { return has(k) ? s_.get_text(k, f) : std::string(f); }
    Bind get_keybind(const char* k, Bind f) const override {
        // settings ABI 1.0 tables have no get_keybind: g6::Settings would read past their end
        if (!has(k) || !s_.api() || s_.api()->abi_minor < 1 || s_.api()->size < sizeof(g6_settings_api)) return f;
        return s_.get_keybind(k, f);
    }
    bool subscribe(ChangeFn fn, void* user) override {
        fn_ = fn;
        user_ = user;
        return s_.subscribe(&G6Settings::thunk, this, &sub_) == G6_OK;
    }
    void unsubscribe() {
        if (sub_) s_.unsubscribe(sub_);
        sub_ = 0;
    }
    bool valid() const { return s_.valid(); }

private:
    bool has(const char* k) const {
        std::uint32_t idx = 0;
        return s_.valid() && s_.api()->find(s_.handle(), k, &idx) == G6_OK;
    }
    static void G6_CALL thunk(g6_settings, const char* key, void* self) {
        auto* me = static_cast<G6Settings*>(self);
        if (me->fn_) me->fn_(me->user_, key);
    }
    g6::Settings s_;
    ChangeFn fn_ = nullptr;
    void* user_ = nullptr;
    std::uint32_t sub_ = 0;
};

// The package's settings (found from this DLL's folder: bin\ up to the folder with mod.json). *real = false when the
// runtime has no settings table or no package was found (every value is then its built-in default).
inline std::unique_ptr<G6Settings> make_settings_source(const g6_host_api* api, bool* real = nullptr) {
    auto s = std::make_unique<G6Settings>(g6::Settings::open_self(api));
    if (real) *real = s->valid();
    return s;
}

}  // namespace mt
