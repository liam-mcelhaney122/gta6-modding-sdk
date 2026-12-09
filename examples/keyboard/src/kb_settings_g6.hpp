// Keyboard mod: the SettingsSource over the runtime's settings table (g6::Settings, gta6mod/settings.hpp). A key the
// package's settings.json does not declare reads the fallback without a warning.
#pragma once
#include <memory>

#include "gta6mod/gta6mod.h"
#include "gta6mod/settings.hpp"
#include "kb_config.hpp"

namespace kb {

class G6Settings final : public SettingsSource {
public:
    explicit G6Settings(g6::Settings s) : s_(s) {}
    bool get_bool(const char* k, bool f) const override { return has(k) ? s_.get_bool(k, f) : f; }
    std::int32_t get_int(const char* k, std::int32_t f) const override { return has(k) ? s_.get_int(k, f) : f; }
    double get_float(const char* k, double f) const override { return has(k) ? s_.get_float(k, f) : f; }
    std::uint32_t get_key(const char* k, std::uint32_t f) const override { return has(k) ? s_.get_key(k, f) : f; }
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

inline std::unique_ptr<G6Settings> make_settings_source(const g6_host_api* api, bool* real = nullptr) {
    auto s = std::make_unique<G6Settings>(g6::Settings::open_self(api));
    if (real) *real = s->valid();
    return s;
}

}  // namespace kb
