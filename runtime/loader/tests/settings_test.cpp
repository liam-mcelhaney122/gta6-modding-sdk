// Offline test of the mod settings core (runtime/src/settings_core.cpp) and gta6mod/settings.hpp.
// Usage: settings_test.exe <sdk folder> <work folder>   (the work folder is emptied first)
#include "settings_core.hpp"

#include "gta6mod/settings.hpp"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace S = g6settings;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (cond) { ++g_pass; }                                                \
        else {                                                                 \
            ++g_fail;                                                          \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                   \
            std::printf(__VA_ARGS__);                                          \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

static const g6_settings_api* A = nullptr;
static std::vector<std::string> g_log;

static void test_log(int level, const char* m) {
    g_log.emplace_back(m);
    if (level >= 2) std::printf("  [log %d] %s\n", level, m);
}
static void* g_owner_now = nullptr;
static void* test_owner() { return g_owner_now; }

static std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
static void write_text(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}
static std::string u8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}
static bool log_has(const char* needle) {
    for (const auto& l : g_log)
        if (l.find(needle) != std::string::npos) return true;
    return false;
}

// ------------------------------------------------------------------ JSON
static void test_json() {
    struct Case { const char* text; bool ok; };
    const Case cases[] = {
        { "{}", true }, { "[]", true }, { "  {\"a\": [1, -2.5e3, true, false, null, \"x\"]}  ", true },
        { "\xEF\xBB\xBF{\"bom\": 1}", true },
        { "{\"a\":1,}", false }, { "[1,]", false }, { "{\"a\":1 \"b\":2}", false }, { "{\"a\":1,\"a\":2}", false },
        { "01", false }, { "1.", false }, { ".5", false }, { "-", false }, { "1e", false }, { "1e999", false },
        { "\"\\u0041\\u00e9\\ud83d\\ude00\"", true }, { "\"\\ud83d\"", false }, { "\"\\ude00\"", false },
        { "\"\\u0000\"", false }, { "\"a\x01\"", false }, { "\"\\q\"", false },
        { "\"\xC3\xA9\"", true }, { "\"\xC0\xAF\"", false }, { "\"\xED\xA0\x80\"", false }, { "\"\xF4\x90\x80\x80\"", false },
        { "\"\xE2\x82\"", false }, { "tru", false }, { "{} x", false }, { "", false },
    };
    for (const Case& c : cases) {
        // check_settings_text parses first; a JSON error always says "at byte"
        const std::string r = S::check_settings_text(c.text);
        const bool json_ok = r.find("at byte") == std::string::npos;
        CHECK(json_ok == c.ok, "json '%s': got '%s'", c.text, r.c_str());
    }
    std::string deep(40, '[');
    deep += std::string(40, ']');
    CHECK(S::check_settings_text(deep).find("nested too deep") != std::string::npos, "depth limit");
}

// ------------------------------------------------------------------ key names
static void test_keys() {
    int bad = 0;
    for (std::uint32_t vk = 0; vk <= 0xFE; ++vk) {
        const std::string n = S::vk_to_name(vk);
        if (S::name_to_vk(n) != static_cast<int>(vk)) { ++bad; std::printf("  vk 0x%02X -> %s -> %d\n", vk, n.c_str(), S::name_to_vk(n)); }
    }
    CHECK(bad == 0, "%d virtual keys do not round-trip", bad);
    CHECK(S::name_to_vk("LSHIFT") == 0xA0 && S::name_to_vk("F24") == 0x87 && S::name_to_vk("F1") == 0x70, "named keys");
    CHECK(S::name_to_vk("MOUSE1") == 0x01 && S::name_to_vk("MOUSE5") == 0x06 && S::name_to_vk("NUMPAD7") == 0x67, "mouse/numpad");
    CHECK(S::name_to_vk("E") == 'E' && S::name_to_vk("7") == '7' && S::name_to_vk("VK_BA") == 0xBA, "letters, digits, VK_xx");
    CHECK(S::name_to_vk("F25") < 0 && S::name_to_vk("F0") < 0 && S::name_to_vk("F01") < 0 && S::name_to_vk("e") < 0 &&
              S::name_to_vk("VK_ba") < 0 && S::name_to_vk("VK_00") < 0 && S::name_to_vk("VK_FF") < 0 && S::name_to_vk("") < 0,
          "unknown names refused");
    CHECK(S::vk_to_name(0xBA) == "OEM_1" && S::vk_to_name(0x07) == "VK_07" && S::vk_to_name(0) == "NONE", "canonical names");
}

// ------------------------------------------------------------------ settings.json checks
static const char* kAllTypes = R"({
  "$schema": "../../schemas/settings.schema.json",
  "format": 1,
  "groups": [ { "id": "main", "label": "Main" } ],
  "settings": [
    { "key": "flag", "type": "bool", "label": "Flag", "group": "main", "default": true },
    { "key": "count", "type": "int", "label": "Count", "default": 10, "min": 0, "max": 100, "step": 5, "unit": "x" },
    { "key": "ratio", "type": "float", "label": "Ratio", "default": 0.5, "min": 0, "max": 1, "step": 0.05, "decimals": 2 },
    { "key": "mode", "type": "enum", "label": "Mode", "default": "b",
      "options": [ { "value": "a", "label": "A" }, { "value": "b", "label": "B" }, { "value": "c", "label": "C" } ] },
    { "key": "name", "type": "string", "label": "Name", "default": "car", "max_length": 8, "pattern": "^[a-z]*$" },
    { "key": "text", "type": "string", "label": "Text", "default": "", "max_length": 4 },
    { "key": "hotkey", "type": "key", "label": "Hotkey", "default": "F5", "allow_none": true },
    { "key": "strict_key", "type": "key", "label": "Strict key", "default": "E" },
    { "key": "tint", "type": "color", "label": "Tint", "default": "#ff8800" },
    { "key": "tint_a", "type": "color", "label": "Tint A", "default": "#11223344", "alpha": true },
    { "key": "boot", "type": "int", "label": "Boot", "default": 1, "min": 1, "max": 3, "apply": "restart" },
    { "key": "only_c", "type": "bool", "label": "Only C", "default": false, "visible_if": { "key": "mode", "in": ["c"] } },
    { "key": "only_flag", "type": "int", "label": "Only flag", "default": 0, "min": 0, "max": 1,
      "visible_if": { "key": "flag", "equals": true } }
  ]
})";

static std::string with(const char* settings_item) {
    return std::string(R"({"format":1,"groups":[{"id":"g","label":"G"}],"settings":[)") + settings_item + "]}";
}

static void test_checks(const fs::path& sdk) {
    CHECK(S::check_settings_text(kAllTypes).empty(), "all-types file: %s", S::check_settings_text(kAllTypes).c_str());
    const std::string example = read_text(sdk / "examples/manual_transmission/package/settings.json");
    CHECK(!example.empty(), "example settings.json not found under %s", u8(sdk).c_str());
    CHECK(S::check_settings_text(example).empty(), "example settings.json: %s", S::check_settings_text(example).c_str());

    struct Bad { std::string text; const char* expect; };
    const Bad bads[] = {
        { R"({"format":2,"settings":[]})", "'format' must be 1" },
        { R"({"format":1})", "'settings'" },
        { R"({"format":1,"settings":[],"extra":1})", "unknown field 'extra'" },
        { with(R"({"key":"Bad","type":"bool","label":"L","default":true})"), "'key' must match" },
        { with(R"({"key":"k","type":"weird","label":"L","default":true})"), "'type' must be" },
        { with(R"({"key":"k","type":"bool","label":"L"})"), "'default' is required" },
        { with(R"({"key":"k","type":"bool","label":"","default":true})"), "'label' must be 1 to 48" },
        { with(R"({"key":"k","type":"bool","label":"L","default":"yes"})"), "expected true or false" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"min":0})"), "unknown field 'min'" },
        { with(R"({"key":"k","type":"int","label":"L","default":1})"), "'min' is required" },
        { with(R"({"key":"k","type":"int","label":"L","default":1,"min":5,"max":1})"), "'min' is above 'max'" },
        { with(R"({"key":"k","type":"int","label":"L","default":7,"min":0,"max":10,"step":5})"), "multiple of step" },
        { with(R"({"key":"k","type":"int","label":"L","default":11,"min":0,"max":10})"), "outside 0..10" },
        { with(R"({"key":"k","type":"int","label":"L","default":1.5,"min":0,"max":10})"), "whole number" },
        { with(R"({"key":"k","type":"float","label":"L","default":2,"min":0,"max":1})"), "outside" },
        { with(R"({"key":"k","type":"float","label":"L","default":0,"min":0,"max":1,"step":0})"), "'step' must be above 0" },
        { with(R"({"key":"k","type":"float","label":"L","default":0,"min":0,"max":1,"decimals":7})"), "'decimals'" },
        { with(R"({"key":"k","type":"enum","label":"L","default":"a","options":[{"value":"a","label":"A"}]})"), "2 to 64" },
        { with(R"({"key":"k","type":"enum","label":"L","default":"z","options":[{"value":"a","label":"A"},{"value":"b","label":"B"}]})"), "not an option" },
        { with(R"({"key":"k","type":"enum","label":"L","default":"a","options":[{"value":"a","label":"A"},{"value":"a","label":"B"}]})"), "appears twice" },
        { with(R"({"key":"k","type":"string","label":"L","default":""})"), "'max_length' is required" },
        { with(R"({"key":"k","type":"string","label":"L","default":"toolong","max_length":3})"), "longer than max_length" },
        { with(R"({"key":"k","type":"string","label":"L","default":"A","max_length":3,"pattern":"^[a-z]+$"})"), "does not match" },
        { with(R"({"key":"k","type":"string","label":"L","default":"a","max_length":3,"pattern":"(["})"), "not a valid regular" },
        { with(R"({"key":"k","type":"string","label":"L","default":"a\tb","max_length":9})"), "control character" },
        { with(R"({"key":"k","type":"key","label":"L","default":"lshift"})"), "not a key name" },
        { with(R"({"key":"k","type":"key","label":"L","default":"NONE"})"), "NONE is not allowed" },
        { with(R"({"key":"k","type":"color","label":"L","default":"#11223344"})"), "is not #RRGGBB" },
        { with(R"({"key":"k","type":"color","label":"L","default":"red"})"), "is not" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"group":"nope"})"), "group 'nope' is not in" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"apply":"later"})"), "'apply'" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true},{"key":"k","type":"bool","label":"L","default":true})"), "appears twice" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"visible_if":{"key":"k","equals":true}})"), "names itself" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"visible_if":{"key":"zz","equals":true}})"), "does not exist" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"visible_if":{"key":"n","equals":true}},{"key":"n","type":"int","label":"N","default":0,"min":0,"max":1})"), "must be a bool or enum" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"visible_if":{"key":"m","equals":"x"}},{"key":"m","type":"bool","label":"M","default":true})"), "is not a value of" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"visible_if":{"key":"m"}},{"key":"m","type":"bool","label":"M","default":true})"), "exactly one of" },
        { with(R"({"key":"k","type":"bool","label":"L","default":true,"visible_if":{"key":"m","equals":true,"in":[true]}},{"key":"m","type":"bool","label":"M","default":true})"), "exactly one of" },
    };
    for (const Bad& b : bads) {
        const std::string r = S::check_settings_text(b.text);
        CHECK(r.find(b.expect) != std::string::npos, "expected '%s', got '%s' for %s", b.expect, r.c_str(), b.text.c_str());
    }
}

// ------------------------------------------------------------------ packages through the C table
struct Hit { g6_settings s; std::string key; void* user; };
static std::vector<Hit> g_hits;
static void G6_CALL on_change(g6_settings s, const char* key, void* user) { g_hits.push_back({ s, key, user }); }
static std::uint32_t g_self_unsub = 0;
static void G6_CALL on_change_unsub(g6_settings, const char*, void*) { A->unsubscribe(g_self_unsub); }

static std::string get_text(g6_settings s, const char* key) {
    char b[64];
    size_t len = 0;
    return A->get_text(s, key, b, sizeof b, &len) == G6_OK ? std::string(b, len) : std::string("<err>");
}

// ------------------------------------------------------------------ keybind (a key and an Xbox button)
static void test_keybind_checks() {
    const char* ok[] = {
        R"({"key":"k","type":"keybind","label":"L","default":{"key":"E","button":"B"}})",
        R"({"key":"k","type":"keybind","label":"L","default":{"key":"LSHIFT"}})",
        R"({"key":"k","type":"keybind","label":"L","default":{"button":"DPAD_UP"}})",
        R"({"key":"k","type":"keybind","label":"L","default":{"key":"NONE","button":"LT"}})",
        R"({"key":"k","type":"keybind","label":"L","default":{},"allow_none":true})",
    };
    for (const char* item : ok) CHECK(S::check_settings_text(with(item)).empty(), "keybind accepted: %s: %s", item, S::check_settings_text(with(item)).c_str());
    struct Bad { const char* item; const char* expect; };
    const Bad bads[] = {
        { R"({"key":"k","type":"keybind","label":"L","default":"E"})", "expected {" },
        { R"({"key":"k","type":"keybind","label":"L","default":{}})", "needs a key or a button" },
        { R"({"key":"k","type":"keybind","label":"L","default":{"key":"NONE","button":"NONE"}})", "needs a key or a button" },
        { R"({"key":"k","type":"keybind","label":"L","default":{"key":"E","button":"Z"}})", "not an Xbox button name" },
        { R"({"key":"k","type":"keybind","label":"L","default":{"key":"e","button":"B"}})", "not a key name" },
        { R"({"key":"k","type":"keybind","label":"L","default":{"key":"E","pad":"B"}})", "unknown field 'pad'" },
        { R"({"key":"k","type":"keybind","label":"L","default":{"key":"E","button":7}})", "must be a string" },
        { R"({"key":"k","type":"keybind","label":"L","default":{"key":"E"},"alpha":true})", "unknown field 'alpha'" },
    };
    for (const Bad& b : bads) {
        const std::string why = S::check_settings_text(with(b.item));
        CHECK(why.find(b.expect) != std::string::npos, "keybind refused with '%s': got '%s' for %s", b.expect, why.c_str(), b.item);
    }
}

static void test_package(const fs::path& work) {
    const fs::path dir = work / "packages" / "all_types";
    write_text(dir / "settings.json", kAllTypes);
    write_text(dir / "mod.json", R"({"format":1,"id":"all_types","name":"All Types","version":"1.2.3","authors":["t"],
        "game":{"builds":["1.0.2.1"]},"requires":{"api":{"major":0,"minor":5}},"components":[{"type":"plugin","path":"bin/x.dll"}]})");

    g6_settings s = nullptr;
    CHECK(A->open_dir(u8(dir).c_str(), &s) == G6_OK && s, "open_dir");
    g6_settings s2 = nullptr;
    CHECK(A->open_dir((u8(dir) + "\\").c_str(), &s2) == G6_OK && s2 == s, "same folder gives the same handle");
    g6_settings_info inf{};
    inf.size = sizeof inf;
    CHECK(A->info(s, &inf) == G6_OK, "info");
    CHECK(inf.count == 13 && inf.group_count == 1 && std::strcmp(inf.id, "all_types") == 0 && std::strcmp(inf.name, "All Types") == 0 &&
              std::strcmp(inf.version, "1.2.3") == 0 && (inf.flags & G6_SETTINGS_HAS_MOD_JSON) && !(inf.flags & G6_SETTINGS_DIRTY),
          "info fields: count %u flags 0x%x id %s", inf.count, inf.flags, inf.id);

    // defaults
    std::int32_t b = -1, i = -1;
    double f = -1;
    std::uint32_t vk = 1, rgba = 0;
    CHECK(A->get_bool(s, "flag", &b) == G6_OK && b == 1, "flag default");
    CHECK(A->get_int(s, "count", &i) == G6_OK && i == 10, "count default");
    CHECK(A->get_float(s, "ratio", &f) == G6_OK && f == 0.5, "ratio default");
    CHECK(A->get_key(s, "hotkey", &vk) == G6_OK && vk == 0x74, "hotkey default F5 -> 0x74, got 0x%x", vk);
    CHECK(A->get_color(s, "tint", &rgba) == G6_OK && rgba == 0xFF8800FFu, "tint 0x%08X", rgba);
    CHECK(A->get_color(s, "tint_a", &rgba) == G6_OK && rgba == 0x11223344u, "tint_a 0x%08X", rgba);
    CHECK(get_text(s, "mode") == "b" && get_text(s, "name") == "car" && get_text(s, "tint") == "#FF8800" &&
              get_text(s, "hotkey") == "F5" && get_text(s, "flag") == "true" && get_text(s, "ratio") == "0.5",
          "text forms: %s %s %s", get_text(s, "mode").c_str(), get_text(s, "tint").c_str(), get_text(s, "ratio").c_str());

    // wrong type / key / buffer
    CHECK(A->get_int(s, "flag", &i) == G6_E_INVALID_ARG, "get_int on a bool");
    CHECK(A->get_int(s, "nope", &i) == G6_E_NOT_FOUND, "unknown key");
    CHECK(A->get_int(reinterpret_cast<g6_settings>(&i), "count", &i) == G6_E_INVALID_ARG, "foreign handle");
    char tiny[2];
    size_t need = 0;
    CHECK(A->get_text(s, "name", tiny, sizeof tiny, &need) == G6_E_INVALID_ARG && need == 3, "small buffer gives the length");

    // describe
    std::uint32_t idx = 99;
    CHECK(A->find(s, "count", &idx) == G6_OK && idx == 1, "find");
    g6_setting_desc d{};
    d.size = sizeof d;
    CHECK(A->describe(s, 1, &d) == G6_OK && d.type == G6_SETTING_INT && d.min == 0 && d.max == 100 && d.step == 5 &&
              std::strcmp(d.unit, "x") == 0 && !(d.flags & G6_SETTING_CHANGED),
          "describe count");
    CHECK(A->describe(s, 0, &d) == G6_OK && std::strcmp(d.group, "main") == 0 && std::strcmp(d.group_label, "Main") == 0, "group label");
    CHECK(A->describe(s, 3, &d) == G6_OK && d.option_count == 3, "enum options");
    const char* ov = nullptr;
    const char* ol = nullptr;
    CHECK(A->option(s, 3, 2, &ov, &ol) == G6_OK && std::strcmp(ov, "c") == 0 && std::strcmp(ol, "C") == 0, "option");
    CHECK(A->option(s, 3, 3, &ov, &ol) == G6_E_NOT_FOUND, "option out of range");
    CHECK(A->describe(s, 10, &d) == G6_OK && (d.flags & G6_SETTING_RESTART), "restart flag");
    CHECK(A->describe(s, 6, &d) == G6_OK && (d.flags & G6_SETTING_ALLOW_NONE), "allow_none flag");
    CHECK(A->describe(s, 9, &d) == G6_OK && (d.flags & G6_SETTING_ALPHA), "alpha flag");
    CHECK(A->describe(s, 13, &d) == G6_E_NOT_FOUND, "describe out of range");
    CHECK(A->is_visible(s, 11) == 0 && A->is_visible(s, 12) == 1 && A->is_visible(s, 0) == 1, "visibility on defaults");

    // sets
    CHECK(A->set_int(s, "count", 15) == G6_OK && A->get_int(s, "count", &i) == G6_OK && i == 15, "set_int");
    CHECK(A->set_int(s, "count", 17) == G6_E_INVALID_ARG, "step refused");
    CHECK(A->set_int(s, "count", 105) == G6_E_INVALID_ARG, "range refused");
    CHECK(A->set_float(s, "ratio", 1.5) == G6_E_INVALID_ARG, "float range refused");
    CHECK(A->set_float(s, "ratio", std::numeric_limits<double>::quiet_NaN()) == G6_E_INVALID_ARG, "NaN refused");
    CHECK(A->set_float(s, "ratio", 0.25) == G6_OK, "set_float");
    CHECK(A->set_text(s, "mode", "c") == G6_OK && A->is_visible(s, 11) == 1, "enum set_text, visibility follows");
    CHECK(A->set_text(s, "mode", "z") == G6_E_INVALID_ARG, "bad option refused");
    CHECK(A->set_text(s, "name", "Car") == G6_E_INVALID_ARG, "pattern refused");
    CHECK(A->set_text(s, "name", "toolongname") == G6_E_INVALID_ARG, "max_length refused");
    CHECK(A->set_text(s, "text", "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9") == G6_OK, "4 code points in 8 bytes fit max_length 4");
    CHECK(A->set_text(s, "text", "\xC3") == G6_E_INVALID_ARG, "invalid UTF-8 refused");
    CHECK(A->set_text(s, "text", "a\nb") == G6_E_INVALID_ARG, "control character refused");
    CHECK(A->set_text(s, "text", "a\"\\") == G6_OK, "quote and backslash allowed");
    CHECK(A->set_key(s, "hotkey", 0) == G6_OK && get_text(s, "hotkey") == "NONE", "NONE with allow_none");
    CHECK(A->set_key(s, "strict_key", 0) == G6_E_INVALID_ARG, "NONE without allow_none refused");
    CHECK(A->set_key(s, "strict_key", 0x1FF) == G6_E_INVALID_ARG, "vk above 0xFE refused");
    CHECK(A->set_text(s, "strict_key", "LSHIFT") == G6_OK && A->get_key(s, "strict_key", &vk) == G6_OK && vk == 0xA0, "key by name");
    CHECK(A->set_color(s, "tint", 0x11223380u) == G6_E_INVALID_ARG, "alpha on a colour without alpha refused");
    CHECK(A->set_text(s, "tint", "#00ff00") == G6_OK && get_text(s, "tint") == "#00FF00", "colour text normalised");
    CHECK(A->set_text(s, "flag", "maybe") == G6_E_INVALID_ARG && A->set_text(s, "flag", "0") == G6_OK, "bool text forms");
    CHECK(A->is_visible(s, 12) == 0, "visible_if equals true hides when false");
    CHECK(A->set_bool(s, "count", 1) == G6_E_INVALID_ARG, "set_bool on int");

    A->info(s, &inf);
    CHECK((inf.flags & G6_SETTINGS_DIRTY) && inf.revision > 0, "dirty and revision after sets");
    CHECK(A->describe(s, 1, &d) == G6_OK && (d.flags & G6_SETTING_CHANGED), "changed flag");

    // save -> file with only non-default values, in settings order
    CHECK(A->set_int(s, "count", 10) == G6_OK, "back to default");
    CHECK(A->save(s) == G6_OK, "save");
    A->info(s, &inf);
    CHECK(!(inf.flags & G6_SETTINGS_DIRTY), "clean after save");
    const std::string saved = read_text(dir / "settings.user.json");
    CHECK(saved.find("\"count\"") == std::string::npos, "default value not written:\n%s", saved.c_str());
    CHECK(saved.find("\"flag\": false") != std::string::npos && saved.find("\"ratio\": 0.25") != std::string::npos &&
              saved.find("\"mode\": \"c\"") != std::string::npos && saved.find("\"hotkey\": \"NONE\"") != std::string::npos &&
              saved.find("\"text\": \"a\\\"\\\\\"") != std::string::npos && saved.find("\"mod_version\": \"1.2.3\"") != std::string::npos,
          "saved text:\n%s", saved.c_str());
    CHECK(saved.find("\"flag\"") < saved.find("\"mode\""), "settings order kept");
    CHECK(!fs::exists(dir / "settings.user.json.tmp"), "no temp file left");

    // the saved file reads back in a fresh package folder (a copy: open_dir caches by folder)
    const fs::path copy = work / "packages" / "all_types_copy";
    write_text(copy / "settings.json", kAllTypes);
    write_text(copy / "settings.user.json", saved);
    g6_settings c = nullptr;
    CHECK(A->open_dir(u8(copy).c_str(), &c) == G6_OK, "open copy");
    bool same = true;
    for (const char* k : { "flag", "count", "ratio", "mode", "name", "text", "hotkey", "strict_key", "tint", "tint_a", "boot" })
        if (get_text(c, k) != get_text(s, k)) { same = false; std::printf("  %s: %s vs %s\n", k, get_text(c, k).c_str(), get_text(s, k).c_str()); }
    CHECK(same, "saved values read back equal");
    CHECK(A->info(c, &inf) == G6_OK && !(inf.flags & G6_SETTINGS_HAS_MOD_JSON) && std::strcmp(inf.id, "all_types_copy") == 0,
          "no mod.json: id is the folder name");

    // reset
    CHECK(A->reset(s, "mode") == G6_OK && get_text(s, "mode") == "b", "reset one");
    CHECK(A->reset(s, nullptr) == G6_OK && get_text(s, "flag") == "true" && get_text(s, "text").empty(), "reset all");
    CHECK(A->reset(s, "nope") == G6_E_NOT_FOUND, "reset unknown key");
}

static void test_user_files(const fs::path& work) {
    // good, bad, unknown values in one file
    const fs::path dir = work / "packages" / "partial";
    write_text(dir / "settings.json", kAllTypes);
    write_text(dir / "settings.user.json", R"({"format":1,"mod_version":"0.0.1","values":{
        "count": 20, "ratio": 7, "mode": "gone", "hotkey": "F9", "removed_key": 1, "tint": "#ABCDEF", "name": "UPPER"}})");
    g_log.clear();
    g6_settings s = nullptr;
    CHECK(A->open_dir(u8(dir).c_str(), &s) == G6_OK, "open partial");
    std::int32_t i = 0;
    double f = 0;
    CHECK(A->get_int(s, "count", &i) == G6_OK && i == 20, "good int kept");
    CHECK(A->get_float(s, "ratio", &f) == G6_OK && f == 0.5, "out-of-range float dropped");
    CHECK(get_text(s, "mode") == "b" && get_text(s, "name") == "car", "bad option / pattern dropped");
    CHECK(get_text(s, "hotkey") == "F9" && get_text(s, "tint") == "#ABCDEF", "good key / colour kept");
    CHECK(log_has("'removed_key' dropped (no such setting now)") && log_has("'ratio' dropped"), "drops are logged");
    g6_settings_info inf{};
    inf.size = sizeof inf;
    CHECK(A->info(s, &inf) == G6_OK && !(inf.flags & G6_SETTINGS_DIRTY) && !(inf.flags & G6_SETTINGS_USER_FILE_BAD), "not dirty after load");

    // unreadable user file -> .bad, defaults
    const fs::path bad = work / "packages" / "bad_user";
    write_text(bad / "settings.json", kAllTypes);
    write_text(bad / "settings.user.json", "{ not json");
    CHECK(A->open_dir(u8(bad).c_str(), &s) == G6_OK, "open bad_user");
    CHECK(A->info(s, &inf) == G6_OK && (inf.flags & G6_SETTINGS_USER_FILE_BAD), "bad flag");
    CHECK(!fs::exists(bad / "settings.user.json") && fs::exists(bad / "settings.user.json.bad"), "renamed to .bad");
    CHECK(get_text(s, "mode") == "b", "defaults after a bad file");

    const fs::path wrongfmt = work / "packages" / "wrong_format";
    write_text(wrongfmt / "settings.json", kAllTypes);
    write_text(wrongfmt / "settings.user.json", R"({"format":2,"values":{}})");
    CHECK(A->open_dir(u8(wrongfmt).c_str(), &s) == G6_OK && A->info(s, &inf) == G6_OK && (inf.flags & G6_SETTINGS_USER_FILE_BAD),
          "format 2 user file treated as bad");

    // broken settings.json -> refused, not registered
    const fs::path broken = work / "packages" / "broken";
    write_text(broken / "settings.json", R"({"format":1,"settings":[{"key":"k","type":"int","label":"K","default":5,"min":0,"max":1}]})");
    const std::uint32_t before = A->package_count();
    CHECK(A->open_dir(u8(broken).c_str(), &s) == G6_E_BAD_DATA, "broken settings.json refused");
    CHECK(A->package_count() == before, "refused package not listed");
    CHECK(log_has("settings.json refused") && log_has("outside 0..1"), "refusal logged with the reason");

    // nothing there
    CHECK(A->open_dir(u8(work / "packages" / "missing").c_str(), &s) == G6_E_NOT_FOUND, "missing folder");
    fs::create_directories(work / "empty_pkg");
    CHECK(A->open_dir(u8(work / "empty_pkg").c_str(), &s) == G6_E_NOT_FOUND, "folder without settings.json or mod.json");
    // mod.json only: opens with no settings
    write_text(work / "mod_only" / "mod.json", R"({"id":"mod_only","name":"Mod only","version":"0.1.0"})");
    CHECK(A->open_dir(u8(work / "mod_only").c_str(), &s) == G6_OK && A->info(s, &inf) == G6_OK && inf.count == 0, "mod.json only");
    CHECK(A->open_dir(nullptr, &s) == G6_E_INVALID_ARG && A->open_dir("\xC3", &s) == G6_E_INVALID_ARG, "bad open_dir input");
}

static void test_events(const fs::path& work) {
    const fs::path dir = work / "packages" / "events";
    write_text(dir / "settings.json", kAllTypes);
    g6_settings s = nullptr;
    CHECK(A->open_dir(u8(dir).c_str(), &s) == G6_OK, "open events");
    S::dispatch();   // drain anything earlier tests queued
    g_hits.clear();

    int owner_a = 0, owner_b = 0;
    std::uint32_t id1 = 0, id2 = 0;
    g_owner_now = &owner_a;
    CHECK(A->subscribe(s, on_change, &owner_a, &id1) == G6_OK, "subscribe a");
    g_owner_now = &owner_b;
    CHECK(A->subscribe(s, on_change, &owner_b, &id2) == G6_OK, "subscribe b");
    g_owner_now = nullptr;

    A->set_int(s, "count", 20);
    A->set_int(s, "count", 25);   // one event per key per tick
    A->set_bool(s, "flag", true); // same value: no event
    A->set_int(s, "boot", 2);     // restart: no event
    CHECK(g_hits.empty(), "callbacks wait for dispatch");
    CHECK(S::dispatch() == 2 && g_hits.size() == 2 && g_hits[0].key == "count" && g_hits[0].s == s, "two callbacks for count");
    g6_settings_info inf{};
    inf.size = sizeof inf;
    CHECK(A->info(s, &inf) == G6_OK && (inf.flags & G6_SETTINGS_RESTART_NEEDED), "restart flag set");
    std::int32_t i = 0;
    CHECK(A->get_int(s, "boot", &i) == G6_OK && i == 2, "restart value stored");
    CHECK(S::dispatch() == 0, "nothing queued after dispatch");

    S::unregister_owner(&owner_a);
    g_hits.clear();
    A->set_int(s, "count", 30);
    CHECK(S::dispatch() == 1 && g_hits.size() == 1 && g_hits[0].user == &owner_b, "owner a dropped");
    CHECK(A->unsubscribe(id2) == G6_OK && A->unsubscribe(id2) == G6_E_NOT_FOUND, "unsubscribe");

    // a callback that unsubscribes itself runs once
    CHECK(A->subscribe(s, on_change_unsub, nullptr, &g_self_unsub) == G6_OK, "subscribe self-unsub");
    A->set_int(s, "count", 35);
    A->set_int(s, "count", 40);
    CHECK(S::dispatch() == 1, "self-unsubscribing callback ran once");
    A->set_int(s, "count", 45);
    CHECK(S::dispatch() == 0, "and not again");
    (void)id1;
}

static void test_threads(const fs::path& work) {
    const fs::path dir = work / "packages" / "threads";
    write_text(dir / "settings.json", kAllTypes);
    g6_settings s = nullptr;
    CHECK(A->open_dir(u8(dir).c_str(), &s) == G6_OK, "open threads");
    std::atomic<int> errors{ 0 };
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t)
        ts.emplace_back([&, t] {
            for (int n = 0; n < 2000; ++n) {
                const std::int32_t v = ((n + t) % 21) * 5;
                if (A->set_int(s, "count", v) != G6_OK) ++errors;
                std::int32_t r = -1;
                if (A->get_int(s, "count", &r) != G6_OK || r < 0 || r > 100 || r % 5) ++errors;
                if (get_text(s, "mode") != "b") ++errors;
            }
        });
    for (auto& t : ts) t.join();
    CHECK(errors.load() == 0, "%d errors under 4 threads", errors.load());
    S::dispatch();
}

static void test_scan_and_self(const fs::path& work, const fs::path& sdk) {
    // packages\* scan: disabled ones skipped
    const fs::path rt = work / "rt";
    write_text(rt / "packages" / "one" / "settings.json", kAllTypes);
    write_text(rt / "packages" / "two" / "mod.json", R"({"id":"two"})");
    write_text(rt / "packages" / "off" / "settings.json", kAllTypes);
    write_text(rt / "packages" / "off" / ".disabled", "");
    write_text(rt / "packages" / "loose.txt", "x");
    CHECK(S::scan_packages(rt.wstring().c_str()) == 2, "scan opened two");
    bool saw_off = false;
    for (std::uint32_t k = 0; k < A->package_count(); ++k) {
        g6_settings h = nullptr;
        g6_settings_info inf{};
        inf.size = sizeof inf;
        if (A->package_at(k, &h) == G6_OK && A->info(h, &inf) == G6_OK && std::strcmp(inf.id, "off") == 0) saw_off = true;
    }
    CHECK(!saw_off, "disabled package not listed");
    g6_settings h = nullptr;
    CHECK(A->package_at(A->package_count(), &h) == G6_E_NOT_FOUND, "package_at out of range");

    // open_self: this exe has no package -> NOT_FOUND; then a sidecar folder <dir>\settings_test\ -> found
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const fs::path exe_path(exe);
    const fs::path side = exe_path.parent_path() / exe_path.stem();
    fs::remove_all(side);
    fs::remove(exe_path.parent_path() / "mod.json");
    g6_settings self = nullptr;
    CHECK(A->open_self(reinterpret_cast<const void*>(&test_scan_and_self), &self) == G6_E_NOT_FOUND, "no package for this exe");
    write_text(side / "settings.json", kAllTypes);
    CHECK(A->open_self(reinterpret_cast<const void*>(&test_scan_and_self), &self) == G6_OK && self, "sidecar package");
    g6_settings_info inf{};
    inf.size = sizeof inf;
    CHECK(A->info(self, &inf) == G6_OK && std::strcmp(inf.id, "settings_test") == 0, "sidecar id %s", inf.id);
    // a mod.json beside the exe that lists it as a plugin component wins over the sidecar
    write_text(exe_path.parent_path() / "mod.json",
               R"({"id":"tester","components":[{"type":"plugin","path":")" + u8(exe_path.filename()) + R"("}]})");
    g6_settings via_mod = nullptr;
    CHECK(A->open_self(reinterpret_cast<const void*>(&test_scan_and_self), &via_mod) == G6_OK && via_mod != self, "mod.json component match");
    CHECK(A->info(via_mod, &inf) == G6_OK && std::strcmp(inf.id, "tester") == 0, "matched package id %s", inf.id);
    fs::remove(exe_path.parent_path() / "mod.json");
    fs::remove_all(side);
    CHECK(A->open_self(nullptr, &self) == G6_E_INVALID_ARG, "open_self(null)");
    (void)sdk;
}

// gta6mod/settings.hpp over a fake host table that only has log + settings
static void G6_CALL host_log(g6_log_level, const char*, const char* m) { g_log.emplace_back(std::string("plugin: ") + m); }
static const g6_settings_api* G6_CALL host_settings(void) { return S::table(); }

static void test_helper(const fs::path& work) {
    g6_host_api host{};
    host.size = sizeof host;
    host.version_major = G6_API_VERSION_MAJOR;
    host.version_minor = G6_API_VERSION_MINOR;
    host.log = host_log;
    host.settings = host_settings;
    const fs::path dir = work / "packages" / "helper";
    write_text(dir / "settings.json", kAllTypes);
    g6::Settings cfg = g6::Settings::open_dir(&host, u8(dir).c_str());
    CHECK(cfg.valid(), "helper open_dir");
    CHECK(cfg.get_int("count", -1) == 10 && cfg.get_bool("flag", false) && cfg.get_float("ratio", 0) == 0.5, "helper getters");
    CHECK(cfg.get_text("mode", "?") == "b" && cfg.get_key("hotkey", 0) == 0x74 && cfg.get_color("tint", 0) == 0xFF8800FFu, "helper text/key/colour");
    g_log.clear();
    CHECK(cfg.get_int("nope", 77) == 77 && cfg.get_int("flag", 78) == 78, "fallbacks");
    std::size_t warn_lines = 0;
    for (const auto& l : g_log)
        if (l.rfind("plugin: ", 0) == 0) ++warn_lines;
    CHECK(warn_lines == 1, "first failure logged once, got %zu", warn_lines);
    const std::uint64_t r0 = cfg.revision();
    CHECK(cfg.set_int("count", 50) == G6_OK && cfg.revision() > r0 && cfg.get_int("count", 0) == 50, "helper set + revision");
    std::string long_text(200, 'x');
    const fs::path dir2 = work / "packages" / "helper_long";
    write_text(dir2 / "settings.json", with(R"({"key":"s","type":"string","label":"S","default":"","max_length":600})"));
    g6::Settings big = g6::Settings::open_dir(&host, u8(dir2).c_str());
    std::string very_long(500, 'y');
    CHECK(big.set_text("s", very_long.c_str()) == G6_OK && big.get_text("s", "") == very_long, "get_text beyond 256 bytes");

    g6_host_api old = host;   // an API 0.4 runtime: the table ends before .settings
    old.size = static_cast<std::uint32_t>(offsetof(g6_host_api, settings));
    g6::Settings none = g6::Settings::open_dir(&old, u8(dir).c_str());
    CHECK(!none.valid() && none.get_int("count", 9) == 9 && none.set_int("count", 1) == G6_E_NOT_IMPLEMENTED, "old runtime: fallbacks");
    (void)long_text;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::printf("usage: settings_test.exe <sdk folder> <work folder>\n");
        return 2;
    }
    const fs::path sdk = fs::path(argv[1]);
    const fs::path work = fs::absolute(fs::path(argv[2]));
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work);
    S::set_log(test_log);
    S::set_owner_fn(test_owner);
    A = S::table();
    CHECK(A && A->size == sizeof(g6_settings_api) && A->abi_major == G6_SETTINGS_ABI_MAJOR, "table header");

    test_json();
    test_keys();
    test_checks(sdk);
    test_keybind_checks();
    test_package(work);
    test_user_files(work);
    test_events(work);
    test_threads(work);
    test_scan_and_self(work, sdk);
    test_helper(work);

    std::printf("settings_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
