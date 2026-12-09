// Mod settings for gta6mod_mock.dll: the runtime's own settings core (settings_core.cpp) behind two C entry points,
// so a plugin or a menu tested against the mock reads and writes real settings.json / settings.user.json files.
// Linked into the mock when it is built with G6_MOCK_SETTINGS (Windows builds; mock_backend.c says what it gets
// otherwise). Change events run from g6_mock_step, before the tick's scripts, as the runtime's "runtime.settings"
// script does in game.
#include "settings_core.hpp"

extern "C" {

void g6_mock_settings_log(int level, const char* message);   // mock_backend.c: the mock's log

const g6_settings_api* g6_mock_settings_table(void) {
    static const bool hooked = (g6settings::set_log(g6_mock_settings_log), true);
    (void)hooked;
    return g6settings::table();
}

unsigned g6_mock_settings_dispatch(void) { return static_cast<unsigned>(g6settings::dispatch()); }

}  // extern "C"
