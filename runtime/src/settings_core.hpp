// Mod settings (gta6mod.h g6_settings_api, API 0.8): settings.json definitions, settings.user.json values.
// Formats: sdk/docs/mod_package.md section 4. Shared by the in-game runtime and the offline tests; no game access.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "gta6mod/gta6mod.h"

namespace g6settings {

// Host hooks. log: level 0 debug .. 3 error. owner: the plugin calling right now (for subscriptions), or null.
using LogFn = void (*)(int level, const char* message);
using OwnerFn = void* (*)();
void set_log(LogFn fn) noexcept;
void set_owner_fn(OwnerFn fn) noexcept;

// The table handed to plugins (never null).
const g6_settings_api* table() noexcept;

// Runs the queued change events: call on the script thread inside a script fiber (the runtime does this from a
// runtime-owned script). Returns the number of callbacks run.
std::size_t dispatch() noexcept;

// Drops every subscription made by `owner` (plugin unload or a failed g6_plugin_load).
void unregister_owner(void* owner) noexcept;

// Opens every <root>\packages\<folder> that has settings.json or mod.json (log lines for each). Returns the count.
std::size_t scan_packages(const wchar_t* runtime_dir) noexcept;

// The "plugin" components of every enabled <root>\packages\<folder>\mod.json, as full DLL paths, ordered by folder
// name (byte order). A component is left out, with a log line, when its path leaves the package folder, the file is
// missing, or mod.json asks for a newer host API than api_major.api_minor. The dependency order of
// sdk/docs/mod_package.md section 5 is not built yet.
std::vector<std::wstring> package_plugins(const wchar_t* runtime_dir, unsigned api_major, unsigned api_minor);
// The "assets" component folders of every enabled package (sdk/docs/assets.md), in package-folder order.
std::vector<std::wstring> package_assets(const wchar_t* runtime_dir, unsigned api_major, unsigned api_minor);

// ---- pure parts, exposed for the tests
namespace json {
enum class Kind { null, boolean, number, string, array, object };
struct Value;
// Strict RFC 8259 parse (UTF-8, optional BOM, depth <= 32, duplicate object keys refused). On failure: false and
// `err` says where.
bool parse(std::string_view text, Value& out, std::string& err);
}  // namespace json

// Key names of sdk/docs/mod_package.md 4.3. name_to_vk: 0 for "NONE", -1 for unknown. vk_to_name: canonical name.
int name_to_vk(std::string_view name) noexcept;
std::string vk_to_name(std::uint32_t vk);

// Checks a settings.json text without opening a package. "" = valid, else the first problem.
std::string check_settings_text(std::string_view text);

}  // namespace g6settings
