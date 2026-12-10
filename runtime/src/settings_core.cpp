// Mod settings: see settings_core.hpp and sdk/docs/mod_package.md section 4.
#include "settings_core.hpp"

#include <windows.h>

#include <charconv>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <regex>
#include <utility>
#include <algorithm>
#include <vector>

namespace g6settings {

// ======================================================================= JSON
namespace json {

struct Value {
    Kind kind = Kind::null;
    bool b = false;
    double num = 0;
    bool is_int = false;            // a number written without fraction or exponent that fits int64
    std::int64_t i = 0;
    std::string str;
    std::vector<Value> arr;
    std::vector<std::string> keys;  // object members in file order (keys[i] -> vals[i])
    std::vector<Value> vals;

    const Value* get(std::string_view k) const {
        for (std::size_t n = 0; n < keys.size(); ++n)
            if (keys[n] == k) return &vals[n];
        return nullptr;
    }
};

namespace {
constexpr int kMaxDepth = 32;

struct Parser {
    const char* begin;
    const char* p;
    const char* e;
    std::string* err;
    int depth = 0;

    bool fail(const char* msg) {
        char b[192];
        std::snprintf(b, sizeof b, "%s at byte %zu", msg, static_cast<std::size_t>(p - begin));
        *err = b;
        return false;
    }
    void ws() {
        while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool literal(const char* word) {
        const std::size_t n = std::strlen(word);
        if (static_cast<std::size_t>(e - p) < n || std::memcmp(p, word, n) != 0) return fail("invalid literal");
        p += n;
        return true;
    }
    static void put_utf8(std::string& out, std::uint32_t cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(std::uint32_t& v) {
        if (e - p < 4) return fail("short \\u escape");
        v = 0;
        for (int k = 0; k < 4; ++k, ++p) {
            const char c = *p;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return fail("bad hex digit in \\u escape");
        }
        return true;
    }
    // One raw UTF-8 sequence starting at p (lead byte >= 0x80), validated (no overlongs, surrogates, > U+10FFFF).
    bool raw_utf8(std::string& out) {
        const auto u = [](char c) { return static_cast<unsigned char>(c); };
        const unsigned char c0 = u(*p);
        int n = 0;
        unsigned char lo = 0x80, hi = 0xBF;
        if (c0 >= 0xC2 && c0 <= 0xDF) n = 1;
        else if (c0 == 0xE0) { n = 2; lo = 0xA0; }
        else if ((c0 >= 0xE1 && c0 <= 0xEC) || c0 == 0xEE || c0 == 0xEF) n = 2;
        else if (c0 == 0xED) { n = 2; hi = 0x9F; }
        else if (c0 == 0xF0) { n = 3; lo = 0x90; }
        else if (c0 >= 0xF1 && c0 <= 0xF3) n = 3;
        else if (c0 == 0xF4) { n = 3; hi = 0x8F; }
        else return fail("invalid UTF-8");
        if (e - p < n + 1) return fail("truncated UTF-8");
        const unsigned char c1 = u(p[1]);
        if (c1 < lo || c1 > hi) return fail("invalid UTF-8");
        for (int k = 2; k <= n; ++k)
            if (u(p[k]) < 0x80 || u(p[k]) > 0xBF) return fail("invalid UTF-8");
        out.append(p, static_cast<std::size_t>(n + 1));
        p += n + 1;
        return true;
    }
    bool string(std::string& out) {
        ++p;   // opening quote
        out.clear();
        for (;;) {
            if (p >= e) return fail("unterminated string");
            const unsigned char c = static_cast<unsigned char>(*p);
            if (c == '"') { ++p; return true; }
            if (c < 0x20) return fail("control character in string");
            if (c == '\\') {
                ++p;
                if (p >= e) return fail("unterminated escape");
                const char x = *p++;
                switch (x) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    std::uint32_t v = 0;
                    if (!hex4(v)) return false;
                    if (v >= 0xDC00 && v <= 0xDFFF) return fail("unpaired low surrogate");
                    if (v >= 0xD800 && v <= 0xDBFF) {
                        std::uint32_t w = 0;
                        if (e - p < 2 || p[0] != '\\' || p[1] != 'u') return fail("unpaired high surrogate");
                        p += 2;
                        if (!hex4(w)) return false;
                        if (w < 0xDC00 || w > 0xDFFF) return fail("unpaired high surrogate");
                        v = 0x10000 + ((v - 0xD800) << 10) + (w - 0xDC00);
                    }
                    if (v == 0) return fail("\\u0000 is not supported");
                    put_utf8(out, v);
                    break;
                }
                default: return fail("unknown escape");
                }
                continue;
            }
            if (c < 0x80) { out += static_cast<char>(c); ++p; continue; }
            if (!raw_utf8(out)) return false;
        }
    }
    bool number(Value& v) {
        const char* s = p;
        bool frac = false;
        if (p < e && *p == '-') ++p;
        if (p >= e) return fail("bad number");
        if (*p == '0') {
            ++p;
        } else if (*p >= '1' && *p <= '9') {
            while (p < e && *p >= '0' && *p <= '9') ++p;
        } else {
            return fail("bad number");
        }
        if (p < e && *p == '.') {
            frac = true;
            ++p;
            if (p >= e || *p < '0' || *p > '9') return fail("bad number");
            while (p < e && *p >= '0' && *p <= '9') ++p;
        }
        if (p < e && (*p == 'e' || *p == 'E')) {
            frac = true;
            ++p;
            if (p < e && (*p == '+' || *p == '-')) ++p;
            if (p >= e || *p < '0' || *p > '9') return fail("bad number");
            while (p < e && *p >= '0' && *p <= '9') ++p;
        }
        v.kind = Kind::number;
        const auto r = std::from_chars(s, p, v.num);
        if (r.ec != std::errc() || r.ptr != p || !std::isfinite(v.num)) return fail("number out of range");
        v.is_int = false;
        if (!frac) {
            std::int64_t iv = 0;
            const auto ri = std::from_chars(s, p, iv);
            if (ri.ec == std::errc() && ri.ptr == p) { v.is_int = true; v.i = iv; }
        }
        return true;
    }
    bool value(Value& v) {
        ws();
        if (p >= e) return fail("unexpected end");
        switch (*p) {
        case '{': return object(v);
        case '[': return array(v);
        case '"': v.kind = Kind::string; return string(v.str);
        case 't': v.kind = Kind::boolean; v.b = true; return literal("true");
        case 'f': v.kind = Kind::boolean; v.b = false; return literal("false");
        case 'n': v.kind = Kind::null; return literal("null");
        default:
            if (*p == '-' || (*p >= '0' && *p <= '9')) return number(v);
            return fail("unexpected character");
        }
    }
    bool array(Value& v) {
        if (++depth > kMaxDepth) return fail("nested too deep");
        ++p;
        v.kind = Kind::array;
        ws();
        if (p < e && *p == ']') { ++p; --depth; return true; }
        for (;;) {
            v.arr.emplace_back();
            if (!value(v.arr.back())) return false;
            ws();
            if (p < e && *p == ',') { ++p; continue; }
            if (p < e && *p == ']') { ++p; --depth; return true; }
            return fail("expected ',' or ']'");
        }
    }
    bool object(Value& v) {
        if (++depth > kMaxDepth) return fail("nested too deep");
        ++p;
        v.kind = Kind::object;
        ws();
        if (p < e && *p == '}') { ++p; --depth; return true; }
        for (;;) {
            ws();
            if (p >= e || *p != '"') return fail("expected a member name");
            std::string k;
            if (!string(k)) return false;
            for (const std::string& o : v.keys)
                if (o == k) return fail("duplicate member name");
            ws();
            if (p >= e || *p != ':') return fail("expected ':'");
            ++p;
            v.keys.push_back(std::move(k));
            v.vals.emplace_back();
            if (!value(v.vals.back())) return false;
            ws();
            if (p < e && *p == ',') { ++p; continue; }
            if (p < e && *p == '}') { ++p; --depth; return true; }
            return fail("expected ',' or '}'");
        }
    }
};
}  // namespace

bool parse(std::string_view text, Value& out, std::string& err) {
    out = Value{};
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);
    Parser ps{ text.data(), text.data(), text.data() + text.size(), &err };
    if (!ps.value(out)) return false;
    ps.ws();
    if (ps.p != ps.e) return ps.fail("text after the JSON value");
    return true;
}

}  // namespace json

// ======================================================================= key names
namespace {
struct KeyName { const char* name; std::uint32_t vk; };
// Windows virtual-key codes (WinUser.h); letters, digits, F1-F24 and NUMPAD0-9 are computed.
constexpr KeyName kKeys[] = {
    { "MULTIPLY", 0x6A }, { "ADD", 0x6B }, { "SUBTRACT", 0x6D }, { "DECIMAL", 0x6E }, { "DIVIDE", 0x6F },
    { "LSHIFT", 0xA0 }, { "RSHIFT", 0xA1 }, { "LCTRL", 0xA2 }, { "RCTRL", 0xA3 }, { "LALT", 0xA4 }, { "RALT", 0xA5 },
    { "SPACE", 0x20 }, { "ENTER", 0x0D }, { "TAB", 0x09 }, { "BACKSPACE", 0x08 }, { "ESCAPE", 0x1B }, { "CAPSLOCK", 0x14 },
    { "UP", 0x26 }, { "DOWN", 0x28 }, { "LEFT", 0x25 }, { "RIGHT", 0x27 }, { "INSERT", 0x2D }, { "DELETE", 0x2E },
    { "HOME", 0x24 }, { "END", 0x23 }, { "PAGEUP", 0x21 }, { "PAGEDOWN", 0x22 },
    { "OEM_1", 0xBA }, { "OEM_PLUS", 0xBB }, { "OEM_COMMA", 0xBC }, { "OEM_MINUS", 0xBD }, { "OEM_PERIOD", 0xBE },
    { "OEM_2", 0xBF }, { "OEM_3", 0xC0 }, { "OEM_4", 0xDB }, { "OEM_5", 0xDC }, { "OEM_6", 0xDD }, { "OEM_7", 0xDE },
    { "OEM_8", 0xDF }, { "OEM_102", 0xE2 },
    { "MOUSE1", 0x01 }, { "MOUSE2", 0x02 }, { "MOUSE3", 0x04 }, { "MOUSE4", 0x05 }, { "MOUSE5", 0x06 },
};

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
bool all_digits(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}
}  // namespace

int name_to_vk(std::string_view n) noexcept {
    if (n == "NONE") return 0;
    if (n.size() == 1 && ((n[0] >= 'A' && n[0] <= 'Z') || (n[0] >= '0' && n[0] <= '9'))) return n[0];
    if (n.size() >= 2 && n.size() <= 3 && n[0] == 'F' && all_digits(n.substr(1)) && n[1] != '0') {
        const int f = n.size() == 2 ? n[1] - '0' : (n[1] - '0') * 10 + (n[2] - '0');
        if (f >= 1 && f <= 24) return 0x70 + f - 1;
        return -1;
    }
    if (n.size() == 7 && n.substr(0, 6) == "NUMPAD" && n[6] >= '0' && n[6] <= '9') return 0x60 + (n[6] - '0');
    if (n.size() == 5 && n.substr(0, 3) == "VK_") {
        const int a = hexval(n[3]), b = hexval(n[4]);
        if (a < 0 || b < 0 || (n[3] >= 'a' && n[3] <= 'f') || (n[4] >= 'a' && n[4] <= 'f')) return -1;
        const int v = a * 16 + b;
        return (v >= 0x01 && v <= 0xFE) ? v : -1;
    }
    for (const KeyName& k : kKeys)
        if (n == k.name) return static_cast<int>(k.vk);
    return -1;
}

std::string vk_to_name(std::uint32_t vk) {
    if (vk == 0) return "NONE";
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    if (vk >= 0x70 && vk <= 0x87) return "F" + std::to_string(vk - 0x70 + 1);
    if (vk >= 0x60 && vk <= 0x69) return "NUMPAD" + std::to_string(vk - 0x60);
    for (const KeyName& k : kKeys)
        if (k.vk == vk) return k.name;
    char b[8];
    std::snprintf(b, sizeof b, "VK_%02X", vk & 0xFFu);
    return b;
}

// ======================================================================= Xbox button names (type keybind)
namespace {
struct ButtonName { const char* name; std::uint32_t code; };
// sdk/docs/mod_package.md 4.4. Codes: the G6_PAD_* button bits and G6_KEYBIND_LT / _RT.
constexpr ButtonName kButtons[] = {
    { "A", G6_PAD_A }, { "B", G6_PAD_B }, { "X", G6_PAD_X }, { "Y", G6_PAD_Y }, { "LB", G6_PAD_LB }, { "RB", G6_PAD_RB },
    { "LT", G6_KEYBIND_LT }, { "RT", G6_KEYBIND_RT }, { "LS", G6_PAD_LS }, { "RS", G6_PAD_RS },
    { "BACK", G6_PAD_BACK }, { "START", G6_PAD_START },
    { "DPAD_UP", G6_PAD_UP }, { "DPAD_DOWN", G6_PAD_DOWN }, { "DPAD_LEFT", G6_PAD_LEFT }, { "DPAD_RIGHT", G6_PAD_RIGHT },
};
// 0 for "NONE", -1 for an unknown name.
std::int64_t name_to_button(std::string_view n) {
    if (n == "NONE") return 0;
    for (const ButtonName& b : kButtons)
        if (n == b.name) return b.code;
    return -1;
}
const char* button_to_name(std::uint32_t code) {   // nullptr for an unknown code
    if (code == 0) return "NONE";
    for (const ButtonName& b : kButtons)
        if (b.code == code) return b.name;
    return nullptr;
}
// A keybind value in Val::i: the key's virtual-key code in the low 8 bits, the button code above them.
constexpr std::int64_t bind_pack(std::uint32_t vk, std::uint32_t button) {
    return static_cast<std::int64_t>(vk & 0xFFu) | (static_cast<std::int64_t>(button) << 8);
}
constexpr std::uint32_t bind_vk(std::int64_t v) { return static_cast<std::uint32_t>(v & 0xFF); }
constexpr std::uint32_t bind_button(std::int64_t v) { return static_cast<std::uint32_t>((v >> 8) & 0xFFFFFFFFll); }
}  // namespace

// ======================================================================= definitions and values
namespace {
using json::Kind;
using json::Value;

struct Option { std::string value, label; };

struct Val {
    std::int64_t i = 0;   // bool 0/1, int, key vk, color 0xRRGGBBAA, enum option index, keybind (bind_pack)
    double f = 0;         // float
    std::string s;        // string
};

struct Def {
    std::string key, label, description, group, group_label, unit;
    g6_setting_type type = G6_SETTING_BOOL;
    bool restart = false, allow_none = false, alpha = false;
    std::int64_t imin = 0, imax = 0, istep = 1;
    double fmin = 0, fmax = 0, fstep = 0;
    int decimals = -1, max_length = 0;
    std::string pattern_src;
    std::shared_ptr<std::regex> pattern;
    std::vector<Option> options;
    std::string vis_key;
    int vis_target = -1;
    std::vector<std::string> vis_values;   // canonical texts of the target's value that make this visible
    Val def;
};

std::size_t cp_len(std::string_view s) {
    std::size_t n = 0;
    for (char c : s)
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++n;
    return n;
}

// Well-formed UTF-8 (no overlongs, surrogates or code points above U+10FFFF; RFC 3629 table 3-7).
bool utf8_valid(std::string_view s) {
    const auto u = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    for (std::size_t k = 0; k < s.size();) {
        const unsigned char c0 = u(k);
        if (c0 < 0x80) { ++k; continue; }
        std::size_t n = 0;
        unsigned char lo = 0x80, hi = 0xBF;
        if (c0 >= 0xC2 && c0 <= 0xDF) n = 1;
        else if (c0 == 0xE0) { n = 2; lo = 0xA0; }
        else if ((c0 >= 0xE1 && c0 <= 0xEC) || c0 == 0xEE || c0 == 0xEF) n = 2;
        else if (c0 == 0xED) { n = 2; hi = 0x9F; }
        else if (c0 == 0xF0) { n = 3; lo = 0x90; }
        else if (c0 >= 0xF1 && c0 <= 0xF3) n = 3;
        else if (c0 == 0xF4) { n = 3; hi = 0x8F; }
        else return false;
        if (k + n >= s.size()) return false;   // truncated sequence
        if (u(k + 1) < lo || u(k + 1) > hi) return false;
        for (std::size_t m = 2; m <= n; ++m)
            if (u(k + m) < 0x80 || u(k + m) > 0xBF) return false;
        k += n + 1;
    }
    return true;
}

bool has_control(std::string_view s) {
    for (char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) return true;
    }
    return false;
}

bool is_name(std::string_view s, std::size_t max) {   // ^[a-z][a-z0-9_]{0,max-1}$
    if (s.empty() || s.size() > max || s[0] < 'a' || s[0] > 'z') return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

bool is_option_value(std::string_view s) {   // ^[a-z0-9_]{1,32}$
    if (s.empty() || s.size() > 32) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

std::string fmt_double(double d) {
    char b[64];
    const auto r = std::to_chars(b, b + sizeof b, d);
    return std::string(b, r.ptr);
}

bool parse_color(std::string_view s, bool alpha, std::uint32_t& out) {
    if (s.size() != 7 && s.size() != 9) return false;
    if (s[0] != '#' || (s.size() == 9 && !alpha)) return false;
    std::uint32_t v = 0;
    for (std::size_t k = 1; k < s.size(); ++k) {
        const int h = hexval(s[k]);
        if (h < 0) return false;
        v = (v << 4) | static_cast<std::uint32_t>(h);
    }
    out = s.size() == 7 ? ((v << 8) | 0xFFu) : v;
    return true;
}

std::string color_text(std::uint32_t rgba, bool alpha) {
    char b[16];
    if (alpha) std::snprintf(b, sizeof b, "#%08X", rgba);
    else std::snprintf(b, sizeof b, "#%06X", rgba >> 8);
    return b;
}

std::string text_of(const Def& d, const Val& v) {
    switch (d.type) {
    case G6_SETTING_BOOL: return v.i ? "true" : "false";
    case G6_SETTING_INT: return std::to_string(v.i);
    case G6_SETTING_FLOAT: return fmt_double(v.f);
    case G6_SETTING_ENUM: return d.options[static_cast<std::size_t>(v.i)].value;
    case G6_SETTING_STRING: return v.s;
    case G6_SETTING_KEY: return vk_to_name(static_cast<std::uint32_t>(v.i));
    case G6_SETTING_COLOR: return color_text(static_cast<std::uint32_t>(v.i), d.alpha);
    case G6_SETTING_KEYBIND: {
        const char* b = button_to_name(bind_button(v.i));
        return vk_to_name(bind_vk(v.i)) + "/" + (b ? b : "NONE");
    }
    }
    return {};
}

bool same(const Def& d, const Val& a, const Val& b) {
    if (d.type == G6_SETTING_FLOAT) return a.f == b.f;
    if (d.type == G6_SETTING_STRING) return a.s == b.s;
    return a.i == b.i;
}

// Range, step, options, pattern. `why` gets the reason when false.
bool check_value(const Def& d, const Val& v, std::string& why) {
    char b[160];
    switch (d.type) {
    case G6_SETTING_BOOL: return true;
    case G6_SETTING_INT:
        if (v.i < d.imin || v.i > d.imax) {
            std::snprintf(b, sizeof b, "%lld is outside %lld..%lld", static_cast<long long>(v.i),
                          static_cast<long long>(d.imin), static_cast<long long>(d.imax));
            why = b;
            return false;
        }
        if ((v.i - d.imin) % d.istep != 0) {
            std::snprintf(b, sizeof b, "%lld is not min %lld plus a multiple of step %lld", static_cast<long long>(v.i),
                          static_cast<long long>(d.imin), static_cast<long long>(d.istep));
            why = b;
            return false;
        }
        return true;
    case G6_SETTING_FLOAT:
        if (!std::isfinite(v.f) || v.f < d.fmin || v.f > d.fmax) {
            why = fmt_double(v.f) + " is outside " + fmt_double(d.fmin) + ".." + fmt_double(d.fmax);
            return false;
        }
        return true;
    case G6_SETTING_ENUM:
        if (v.i < 0 || static_cast<std::size_t>(v.i) >= d.options.size()) { why = "not an option"; return false; }
        return true;
    case G6_SETTING_STRING:
        if (!utf8_valid(v.s)) { why = "invalid UTF-8"; return false; }
        if (has_control(v.s)) { why = "control character"; return false; }
        if (cp_len(v.s) > static_cast<std::size_t>(d.max_length)) {
            why = "longer than max_length " + std::to_string(d.max_length);
            return false;
        }
        if (d.pattern) {
            bool ok = false;
            try {
                ok = std::regex_search(v.s, *d.pattern);
            } catch (const std::exception&) {
                why = "pattern check failed";
                return false;
            }
            if (!ok) { why = "does not match pattern " + d.pattern_src; return false; }
        }
        return true;
    case G6_SETTING_KEY:
        if (v.i == 0 && !d.allow_none) { why = "NONE is not allowed"; return false; }
        if (v.i < 0 || v.i > 0xFE) { why = "not a virtual-key code"; return false; }
        return true;
    case G6_SETTING_COLOR:
        if (!d.alpha && (v.i & 0xFF) != 0xFF) { why = "this colour has no alpha"; return false; }
        if (v.i < 0 || v.i > 0xFFFFFFFFll) { why = "not a colour"; return false; }
        return true;
    case G6_SETTING_KEYBIND:
        if (v.i < 0 || bind_vk(v.i) > 0xFE || bind_pack(bind_vk(v.i), bind_button(v.i)) != v.i) { why = "not a key and a button"; return false; }
        if (!button_to_name(bind_button(v.i))) { why = "not an Xbox button"; return false; }
        if (v.i == 0 && !d.allow_none) { why = "a keybind needs a key or a button (allow_none is not set)"; return false; }
        return true;
    }
    why = "unknown type";
    return false;
}

// A string form (JSON string value or set_text) -> Val for the string-shaped types.
bool from_string_form(const Def& d, std::string_view s, Val& out, std::string& why) {
    switch (d.type) {
    case G6_SETTING_ENUM:
        for (std::size_t k = 0; k < d.options.size(); ++k)
            if (d.options[k].value == s) { out.i = static_cast<std::int64_t>(k); return true; }
        why = "'" + std::string(s) + "' is not an option";
        return false;
    case G6_SETTING_STRING: out.s.assign(s); return true;
    case G6_SETTING_KEY: {
        const int vk = name_to_vk(s);
        if (vk < 0) { why = "'" + std::string(s) + "' is not a key name"; return false; }
        out.i = vk;
        return true;
    }
    case G6_SETTING_COLOR: {
        std::uint32_t c = 0;
        if (!parse_color(s, d.alpha, c)) { why = "'" + std::string(s) + "' is not " + (d.alpha ? "#RRGGBB[AA]" : "#RRGGBB"); return false; }
        out.i = c;
        return true;
    }
    case G6_SETTING_KEYBIND: {   // "<key>/<button>"
        const std::size_t cut = s.find('/');
        if (cut == std::string_view::npos) { why = "'" + std::string(s) + "' is not <key>/<button>"; return false; }
        const int vk = name_to_vk(s.substr(0, cut));
        const std::int64_t b = name_to_button(s.substr(cut + 1));
        if (vk < 0) { why = "'" + std::string(s.substr(0, cut)) + "' is not a key name"; return false; }
        if (b < 0) { why = "'" + std::string(s.substr(cut + 1)) + "' is not an Xbox button name"; return false; }
        out.i = bind_pack(static_cast<std::uint32_t>(vk), static_cast<std::uint32_t>(b));
        return true;
    }
    default: why = "expected a non-string value"; return false;
    }
}

bool from_json(const Def& d, const Value& j, Val& out, std::string& why) {
    out = Val{};
    switch (d.type) {
    case G6_SETTING_BOOL:
        if (j.kind != Kind::boolean) { why = "expected true or false"; return false; }
        out.i = j.b ? 1 : 0;
        break;
    case G6_SETTING_INT:
        if (j.kind != Kind::number || std::trunc(j.num) != j.num || j.num < -2147483648.0 || j.num > 2147483647.0) {
            why = "expected a whole number (32-bit)";
            return false;
        }
        out.i = j.is_int ? j.i : static_cast<std::int64_t>(j.num);
        break;
    case G6_SETTING_FLOAT:
        if (j.kind != Kind::number) { why = "expected a number"; return false; }
        out.f = j.num;
        break;
    case G6_SETTING_KEYBIND: {   // { "key": "E", "button": "B" }; a missing half is NONE
        if (j.kind != Kind::object) { why = "expected { \"key\": ..., \"button\": ... }"; return false; }
        std::uint32_t vk = 0, button = 0;
        for (const std::string& name : j.keys) {
            const Value* x = j.get(name.c_str());
            if (name != "key" && name != "button") { why = "unknown field '" + name + "' in a keybind"; return false; }
            if (!x || x->kind != Kind::string) { why = "'" + name + "' must be a string"; return false; }
            if (name == "key") {
                const int k = name_to_vk(x->str);
                if (k < 0) { why = "'" + x->str + "' is not a key name"; return false; }
                vk = static_cast<std::uint32_t>(k);
            } else {
                const std::int64_t b = name_to_button(x->str);
                if (b < 0) { why = "'" + x->str + "' is not an Xbox button name"; return false; }
                button = static_cast<std::uint32_t>(b);
            }
        }
        out.i = bind_pack(vk, button);
        break;
    }
    default:
        if (j.kind != Kind::string) { why = "expected a string"; return false; }
        if (!from_string_form(d, j.str, out, why)) return false;
        break;
    }
    return check_value(d, out, why);
}

bool from_text(const Def& d, std::string_view t, Val& out, std::string& why) {
    out = Val{};
    switch (d.type) {
    case G6_SETTING_BOOL:
        if (t == "true" || t == "1") out.i = 1;
        else if (t == "false" || t == "0") out.i = 0;
        else { why = "expected true/false"; return false; }
        break;
    case G6_SETTING_INT: {
        std::int64_t v = 0;
        const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
        if (t.empty() || r.ec != std::errc() || r.ptr != t.data() + t.size() || v < INT32_MIN || v > INT32_MAX) {
            why = "expected a whole number (32-bit)";
            return false;
        }
        out.i = v;
        break;
    }
    case G6_SETTING_FLOAT: {
        double v = 0;
        const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
        if (t.empty() || r.ec != std::errc() || r.ptr != t.data() + t.size() || !std::isfinite(v)) {
            why = "expected a number";
            return false;
        }
        out.f = v;
        break;
    }
    default:
        if (!from_string_form(d, t, out, why)) return false;
        break;
    }
    return check_value(d, out, why);
}

// ---- settings.json
bool only_fields(const Value& o, std::initializer_list<const char*> allowed, std::string& bad) {
    for (const std::string& k : o.keys) {
        bool ok = false;
        for (const char* a : allowed)
            if (k == a) { ok = true; break; }
        if (!ok) { bad = k; return false; }
    }
    return true;
}

bool get_text_field(const Value& o, const char* name, bool required, std::size_t min_cp, std::size_t max_cp, std::string& out,
                    std::string& err) {
    const Value* v = o.get(name);
    if (!v) {
        if (required) { err = std::string("'") + name + "' is required"; return false; }
        return true;
    }
    if (v->kind != Kind::string) { err = std::string("'") + name + "' must be a string"; return false; }
    const std::size_t n = cp_len(v->str);
    if (n < min_cp || n > max_cp) {
        err = std::string("'") + name + "' must be " + std::to_string(min_cp) + " to " + std::to_string(max_cp) + " characters";
        return false;
    }
    if (has_control(v->str)) { err = std::string("'") + name + "' has a control character"; return false; }
    out = v->str;
    return true;
}

bool get_int_field(const Value& o, const char* name, bool required, std::int64_t lo, std::int64_t hi, std::int64_t& out,
                   std::string& err) {
    const Value* v = o.get(name);
    if (!v) {
        if (required) { err = std::string("'") + name + "' is required"; return false; }
        return true;
    }
    if (v->kind != Kind::number || std::trunc(v->num) != v->num || v->num < static_cast<double>(lo) || v->num > static_cast<double>(hi)) {
        err = std::string("'") + name + "' must be a whole number in " + std::to_string(lo) + ".." + std::to_string(hi);
        return false;
    }
    out = v->is_int ? v->i : static_cast<std::int64_t>(v->num);
    return true;
}

bool get_num_field(const Value& o, const char* name, bool required, double& out, std::string& err) {
    const Value* v = o.get(name);
    if (!v) {
        if (required) { err = std::string("'") + name + "' is required"; return false; }
        return true;
    }
    if (v->kind != Kind::number) { err = std::string("'") + name + "' must be a number"; return false; }
    out = v->num;
    return true;
}

bool get_bool_field(const Value& o, const char* name, bool& out, std::string& err) {
    const Value* v = o.get(name);
    if (!v) return true;
    if (v->kind != Kind::boolean) { err = std::string("'") + name + "' must be true or false"; return false; }
    out = v->b;
    return true;
}

bool parse_type(std::string_view t, g6_setting_type& out) {
    static constexpr std::pair<const char*, g6_setting_type> kTypes[] = {
        { "bool", G6_SETTING_BOOL }, { "int", G6_SETTING_INT }, { "float", G6_SETTING_FLOAT }, { "enum", G6_SETTING_ENUM },
        { "string", G6_SETTING_STRING }, { "key", G6_SETTING_KEY }, { "color", G6_SETTING_COLOR },
        { "keybind", G6_SETTING_KEYBIND },
    };
    for (const auto& [n, ty] : kTypes)
        if (t == n) { out = ty; return true; }
    return false;
}

bool parse_setting(const Value& s, Def& d, std::string& err) {
    if (s.kind != Kind::object) { err = "must be an object"; return false; }
    const Value* tv = s.get("type");
    if (!tv || tv->kind != Kind::string || !parse_type(tv->str, d.type)) {
        err = "'type' must be one of bool, int, float, enum, string, key, color, keybind";
        return false;
    }
    std::string bad;
    bool fields_ok = true;
    switch (d.type) {
    case G6_SETTING_BOOL:
        fields_ok = only_fields(s, { "key", "type", "label", "description", "group", "apply", "visible_if", "default" }, bad);
        break;
    case G6_SETTING_INT:
        fields_ok = only_fields(s, { "key", "type", "label", "description", "group", "apply", "visible_if", "default", "min", "max", "step", "unit" }, bad);
        break;
    case G6_SETTING_FLOAT:
        fields_ok = only_fields(s, { "key", "type", "label", "description", "group", "apply", "visible_if", "default", "min", "max", "step", "decimals", "unit" }, bad);
        break;
    case G6_SETTING_ENUM:
        fields_ok = only_fields(s, { "key", "type", "label", "description", "group", "apply", "visible_if", "default", "options" }, bad);
        break;
    case G6_SETTING_STRING:
        fields_ok = only_fields(s, { "key", "type", "label", "description", "group", "apply", "visible_if", "default", "max_length", "pattern" }, bad);
        break;
    case G6_SETTING_KEY:
    case G6_SETTING_KEYBIND:
        fields_ok = only_fields(s, { "key", "type", "label", "description", "group", "apply", "visible_if", "default", "allow_none" }, bad);
        break;
    case G6_SETTING_COLOR:
        fields_ok = only_fields(s, { "key", "type", "label", "description", "group", "apply", "visible_if", "default", "alpha" }, bad);
        break;
    }
    if (!fields_ok) { err = "unknown field '" + bad + "' for type " + tv->str; return false; }

    const Value* kv = s.get("key");
    if (!kv || kv->kind != Kind::string || !is_name(kv->str, 48)) { err = "'key' must match ^[a-z][a-z0-9_]{0,47}$"; return false; }
    d.key = kv->str;
    if (!get_text_field(s, "label", true, 1, 48, d.label, err)) return false;
    if (!get_text_field(s, "description", false, 0, 300, d.description, err)) return false;
    if (const Value* g = s.get("group")) {
        if (g->kind != Kind::string || !is_name(g->str, 48)) { err = "'group' must be a group id"; return false; }
        d.group = g->str;
    }
    if (const Value* a = s.get("apply")) {
        if (a->kind != Kind::string || (a->str != "live" && a->str != "restart")) { err = "'apply' must be live or restart"; return false; }
        d.restart = a->str == "restart";
    }
    if (const Value* vi = s.get("visible_if")) {
        if (vi->kind != Kind::object || !only_fields(*vi, { "key", "equals", "in" }, bad)) { err = "'visible_if' takes key and equals or in"; return false; }
        const Value* k = vi->get("key");
        const Value* eq = vi->get("equals");
        const Value* in = vi->get("in");
        if (!k || k->kind != Kind::string || !is_name(k->str, 48)) { err = "'visible_if.key' must be a setting key"; return false; }
        if ((eq != nullptr) == (in != nullptr)) { err = "'visible_if' needs exactly one of equals, in"; return false; }
        d.vis_key = k->str;
        const auto add = [&](const Value& x) {
            if (x.kind == Kind::boolean) { d.vis_values.push_back(x.b ? "true" : "false"); return true; }
            if (x.kind == Kind::string) { d.vis_values.push_back(x.str); return true; }
            return false;
        };
        if (eq && !add(*eq)) { err = "'visible_if.equals' must be true, false or an option value"; return false; }
        if (in) {
            if (in->kind != Kind::array || in->arr.empty()) { err = "'visible_if.in' must be a non-empty array"; return false; }
            for (const Value& x : in->arr)
                if (!add(x)) { err = "'visible_if.in' items must be true, false or option values"; return false; }
        }
    }

    switch (d.type) {
    case G6_SETTING_BOOL: break;
    case G6_SETTING_INT:
        if (!get_int_field(s, "min", true, INT32_MIN, INT32_MAX, d.imin, err)) return false;
        if (!get_int_field(s, "max", true, INT32_MIN, INT32_MAX, d.imax, err)) return false;
        if (!get_int_field(s, "step", false, 1, INT32_MAX, d.istep, err)) return false;
        if (!get_text_field(s, "unit", false, 0, 16, d.unit, err)) return false;
        if (d.imin > d.imax) { err = "'min' is above 'max'"; return false; }
        break;
    case G6_SETTING_FLOAT: {
        if (!get_num_field(s, "min", true, d.fmin, err)) return false;
        if (!get_num_field(s, "max", true, d.fmax, err)) return false;
        if (!get_num_field(s, "step", false, d.fstep, err)) return false;
        std::int64_t dec = -1;
        if (!get_int_field(s, "decimals", false, 0, 6, dec, err)) return false;
        d.decimals = static_cast<int>(dec);
        if (!get_text_field(s, "unit", false, 0, 16, d.unit, err)) return false;
        if (d.fmin > d.fmax) { err = "'min' is above 'max'"; return false; }
        if (s.get("step") && !(d.fstep > 0)) { err = "'step' must be above 0"; return false; }
        break;
    }
    case G6_SETTING_ENUM: {
        const Value* o = s.get("options");
        if (!o || o->kind != Kind::array || o->arr.size() < 2 || o->arr.size() > 64) { err = "'options' must have 2 to 64 entries"; return false; }
        for (const Value& x : o->arr) {
            if (x.kind != Kind::object || !only_fields(x, { "value", "label" }, bad)) { err = "each option takes value and label"; return false; }
            Option op;
            const Value* v = x.get("value");
            if (!v || v->kind != Kind::string || !is_option_value(v->str)) { err = "option values must match ^[a-z0-9_]{1,32}$"; return false; }
            op.value = v->str;
            if (!get_text_field(x, "label", true, 1, 48, op.label, err)) { err = "option '" + op.value + "': " + err; return false; }
            for (const Option& prev : d.options)
                if (prev.value == op.value) { err = "option '" + op.value + "' appears twice"; return false; }
            d.options.push_back(std::move(op));
        }
        break;
    }
    case G6_SETTING_STRING: {
        std::int64_t ml = 0;
        if (!get_int_field(s, "max_length", true, 1, 1024, ml, err)) return false;
        d.max_length = static_cast<int>(ml);
        if (const Value* pv = s.get("pattern")) {
            if (pv->kind != Kind::string || pv->str.size() > 256) { err = "'pattern' must be a string of at most 256 bytes"; return false; }
            d.pattern_src = pv->str;
            try {
                d.pattern = std::make_shared<std::regex>(pv->str, std::regex::ECMAScript);
            } catch (const std::exception&) {
                err = "'pattern' is not a valid regular expression";
                return false;
            }
        }
        break;
    }
    case G6_SETTING_KEY:
    case G6_SETTING_KEYBIND:
        if (!get_bool_field(s, "allow_none", d.allow_none, err)) return false;
        break;
    case G6_SETTING_COLOR:
        if (!get_bool_field(s, "alpha", d.alpha, err)) return false;
        break;
    }

    const Value* dv = s.get("default");
    if (!dv) { err = "'default' is required"; return false; }
    std::string why;
    if (!from_json(d, *dv, d.def, why)) { err = "'default': " + why; return false; }
    return true;
}

struct Defs {
    std::vector<std::pair<std::string, std::string>> groups;   // id, label
    std::vector<Def> defs;
};

bool parse_settings(const Value& root, Defs& out, std::string& err) {
    if (root.kind != Kind::object) { err = "the file must hold a JSON object"; return false; }
    std::string bad;
    if (!only_fields(root, { "$schema", "format", "groups", "settings" }, bad)) { err = "unknown field '" + bad + "'"; return false; }
    const Value* f = root.get("format");
    if (!f || f->kind != Kind::number || f->num != 1) { err = "'format' must be 1"; return false; }
    if (const Value* g = root.get("groups")) {
        if (g->kind != Kind::array || g->arr.size() > 32) { err = "'groups' must be an array of at most 32"; return false; }
        for (std::size_t k = 0; k < g->arr.size(); ++k) {
            const Value& x = g->arr[k];
            const std::string where = "groups[" + std::to_string(k) + "]: ";
            if (x.kind != Kind::object || !only_fields(x, { "id", "label" }, bad)) { err = where + "takes id and label"; return false; }
            const Value* id = x.get("id");
            if (!id || id->kind != Kind::string || !is_name(id->str, 48)) { err = where + "'id' must match ^[a-z][a-z0-9_]{0,47}$"; return false; }
            std::string label;
            if (!get_text_field(x, "label", true, 1, 48, label, err)) { err = where + err; return false; }
            for (const auto& pg : out.groups)
                if (pg.first == id->str) { err = where + "id '" + id->str + "' appears twice"; return false; }
            out.groups.emplace_back(id->str, label);
        }
    }
    const Value* st = root.get("settings");
    if (!st || st->kind != Kind::array || st->arr.size() > 256) { err = "'settings' must be an array of at most 256"; return false; }
    for (std::size_t k = 0; k < st->arr.size(); ++k) {
        Def d;
        if (!parse_setting(st->arr[k], d, err)) {
            const Value* kv = st->arr[k].kind == Kind::object ? st->arr[k].get("key") : nullptr;
            err = "settings[" + std::to_string(k) + "]" + (kv && kv->kind == Kind::string ? " '" + kv->str + "'" : std::string()) + ": " + err;
            return false;
        }
        for (const Def& prev : out.defs)
            if (prev.key == d.key) { err = "settings[" + std::to_string(k) + "]: key '" + d.key + "' appears twice"; return false; }
        out.defs.push_back(std::move(d));
    }
    for (Def& d : out.defs) {
        if (!d.group.empty()) {
            bool found = false;
            for (const auto& g : out.groups)
                if (g.first == d.group) { d.group_label = g.second; found = true; }
            if (!found) { err = "setting '" + d.key + "': group '" + d.group + "' is not in 'groups'"; return false; }
        }
        if (!d.vis_key.empty()) {
            if (d.vis_key == d.key) { err = "setting '" + d.key + "': visible_if names itself"; return false; }
            int t = -1;
            for (std::size_t k = 0; k < out.defs.size(); ++k)
                if (out.defs[k].key == d.vis_key) t = static_cast<int>(k);
            if (t < 0) { err = "setting '" + d.key + "': visible_if key '" + d.vis_key + "' does not exist"; return false; }
            const Def& td = out.defs[static_cast<std::size_t>(t)];
            if (td.type != G6_SETTING_BOOL && td.type != G6_SETTING_ENUM) {
                err = "setting '" + d.key + "': visible_if key '" + d.vis_key + "' must be a bool or enum setting";
                return false;
            }
            for (const std::string& want : d.vis_values) {
                bool ok = false;
                if (td.type == G6_SETTING_BOOL) ok = want == "true" || want == "false";
                else
                    for (const Option& o : td.options)
                        if (o.value == want) ok = true;
                if (!ok) { err = "setting '" + d.key + "': visible_if value '" + want + "' is not a value of '" + d.vis_key + "'"; return false; }
            }
            d.vis_target = t;
        }
    }
    return true;
}

// ======================================================================= packages
struct Sub {
    std::uint32_t id;
    void* pkg;
    g6_settings_changed_fn fn;
    void* user;
    void* owner;
};

struct Package {
    std::wstring dir_w;
    std::string dir, id, name, version;
    bool has_mod_json = false, user_bad = false, dirty = false, restart_needed = false;
    std::uint64_t revision = 0;
    Defs d;
    std::vector<Val> vals;
    std::vector<char> pending;
};

SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<std::unique_ptr<Package>> g_pkgs;
std::vector<Sub> g_subs;
std::vector<std::pair<Package*, std::uint32_t>> g_events;
std::uint32_t g_next_sub = 1;
LogFn g_log = nullptr;
OwnerFn g_owner = nullptr;
constexpr std::size_t kMaxPackages = 256;
constexpr std::size_t kMaxSubs = 1024;
constexpr DWORD kMaxSettingsBytes = 256 * 1024;
constexpr DWORD kMaxModJsonBytes = 64 * 1024;

struct Excl {
    Excl() { AcquireSRWLockExclusive(&g_lock); }
    ~Excl() { ReleaseSRWLockExclusive(&g_lock); }
    Excl(const Excl&) = delete;
    Excl& operator=(const Excl&) = delete;
};
struct Shared {
    Shared() { AcquireSRWLockShared(&g_lock); }
    ~Shared() { ReleaseSRWLockShared(&g_lock); }
    Shared(const Shared&) = delete;
    Shared& operator=(const Shared&) = delete;
};

void slog(int level, const char* fmt, ...) {
    if (!g_log) return;
    char b[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    g_log(level, b);
}

std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool to_wide(const char* s, std::wstring& out) {
    const int len = static_cast<int>(std::strlen(s));
    if (len == 0) { out.clear(); return true; }
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, len, nullptr, 0);
    if (n <= 0) return false;
    out.assign(static_cast<std::size_t>(n), L'\0');
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, len, out.data(), n) == n;
}

bool full_path(const std::wstring& in, std::wstring& out) {
    const DWORD n = GetFullPathNameW(in.c_str(), 0, nullptr, nullptr);
    if (n == 0) return false;
    out.assign(n, L'\0');
    const DWORD m = GetFullPathNameW(in.c_str(), n, out.data(), nullptr);
    if (m == 0 || m >= n) return false;
    out.resize(m);
    while (out.size() > 3 && (out.back() == L'\\' || out.back() == L'/')) out.pop_back();
    return true;
}

bool same_path(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool exists_file(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool exists_dir(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

enum class Read { ok, missing, too_big, error };
Read read_file(const std::wstring& path, DWORD max, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? Read::missing : Read::error;
    }
    LARGE_INTEGER sz{};
    Read r = Read::ok;
    if (!GetFileSizeEx(h, &sz)) r = Read::error;
    else if (sz.QuadPart > static_cast<LONGLONG>(max)) r = Read::too_big;
    else {
        out.assign(static_cast<std::size_t>(sz.QuadPart), '\0');
        DWORD got = 0, total = 0;
        while (total < out.size()) {
            if (!ReadFile(h, out.data() + total, static_cast<DWORD>(out.size()) - total, &got, nullptr) || got == 0) { r = Read::error; break; }
            total += got;
        }
    }
    CloseHandle(h);
    return r;
}

bool write_file_atomic(const std::wstring& path, const std::string& text) {
    const std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &put, nullptr) && put == text.size() && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

std::wstring folder_name(const std::wstring& dir) {
    const std::size_t k = dir.find_last_of(L"\\/");
    return k == std::wstring::npos ? dir : dir.substr(k + 1);
}

void json_escape(std::string& out, std::string_view s) {
    out += '"';
    for (char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (u < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04X", u);
            out += b;
        } else out += c;
    }
    out += '"';
}

std::string json_of(const Def& d, const Val& v) {
    switch (d.type) {
    case G6_SETTING_BOOL: return v.i ? "true" : "false";
    case G6_SETTING_INT: return std::to_string(v.i);
    case G6_SETTING_FLOAT: return fmt_double(v.f);
    case G6_SETTING_KEYBIND: {
        const char* b = button_to_name(bind_button(v.i));
        return "{ \"key\": \"" + vk_to_name(bind_vk(v.i)) + "\", \"button\": \"" + (b ? b : "NONE") + "\" }";
    }
    default: {
        std::string s;
        json_escape(s, text_of(d, v));
        return s;
    }
    }
}

std::string user_file_text(const Package& p) {
    std::string out = "{\n  \"format\": 1,\n  \"mod_version\": ";
    json_escape(out, p.version);
    out += ",\n  \"values\": {";
    bool first = true;
    for (std::size_t k = 0; k < p.d.defs.size(); ++k) {
        const Def& d = p.d.defs[k];
        if (same(d, p.vals[k], d.def)) continue;
        out += first ? "\n    " : ",\n    ";
        first = false;
        json_escape(out, d.key);
        out += ": ";
        out += json_of(d, p.vals[k]);
    }
    out += first ? "}\n}\n" : "\n  }\n}\n";
    return out;
}

// mod.json: only what this layer needs (the full check is the package loader's, mod_package.md section 5).
struct ModJson {
    bool ok = false;
    std::string id, name, version;
    std::vector<std::string> plugin_paths;
    std::vector<std::string> asset_paths;    // components of type "assets" (sdk/docs/assets.md)
    double api_major = -1, api_minor = -1;   // requires.api; -1 = not given
};
ModJson read_mod_json(const std::wstring& dir) {
    ModJson m;
    std::string text, err;
    const Read r = read_file(dir + L"\\mod.json", kMaxModJsonBytes, text);
    if (r == Read::missing) return m;
    json::Value v;
    if (r != Read::ok || !json::parse(text, v, err) || v.kind != Kind::object) {
        slog(2, "settings: %s\\mod.json unreadable (%s); using the folder name", to_utf8(dir).c_str(),
             r == Read::too_big ? "larger than 64 KB" : r != Read::ok ? "read error" : err.empty() ? "not an object" : err.c_str());
        return m;
    }
    m.ok = true;
    if (const Value* x = v.get("id"); x && x->kind == Kind::string) m.id = x->str;
    if (const Value* x = v.get("name"); x && x->kind == Kind::string) m.name = x->str;
    if (const Value* x = v.get("version"); x && x->kind == Kind::string) m.version = x->str;
    if (const Value* c = v.get("components"); c && c->kind == Kind::array)
        for (const Value& comp : c->arr) {
            const Value* t = comp.kind == Kind::object ? comp.get("type") : nullptr;
            const Value* pth = comp.kind == Kind::object ? comp.get("path") : nullptr;
            if (t && pth && t->kind == Kind::string && pth->kind == Kind::string && t->str == "plugin") m.plugin_paths.push_back(pth->str);
            if (t && pth && t->kind == Kind::string && pth->kind == Kind::string && t->str == "assets") m.asset_paths.push_back(pth->str);
        }
    if (const Value* r2 = v.get("requires"); r2 && r2->kind == Kind::object)
        if (const Value* a = r2->get("api"); a && a->kind == Kind::object) {
            if (const Value* x = a->get("major"); x && x->kind == Kind::number) m.api_major = x->num;
            if (const Value* x = a->get("minor"); x && x->kind == Kind::number) m.api_minor = x->num;
        }
    return m;
}

void apply_user_file(Package& p) {
    const std::wstring path = p.dir_w + L"\\settings.user.json";
    std::string text, err;
    const Read r = read_file(path, kMaxSettingsBytes, text);
    if (r == Read::missing) return;
    json::Value v;
    bool good = r == Read::ok && json::parse(text, v, err);
    if (good) {
        const Value* f = v.kind == Kind::object ? v.get("format") : nullptr;
        const Value* vals = v.kind == Kind::object ? v.get("values") : nullptr;
        if (!f || f->kind != Kind::number || f->num != 1 || !vals || vals->kind != Kind::object) {
            good = false;
            err = "not a format-1 file with a 'values' object";
        } else {
            for (std::size_t k = 0; k < vals->keys.size(); ++k) {
                int idx = -1;
                for (std::size_t n = 0; n < p.d.defs.size(); ++n)
                    if (p.d.defs[n].key == vals->keys[k]) idx = static_cast<int>(n);
                if (idx < 0) {
                    slog(2, "settings: %s: saved value for '%s' dropped (no such setting now)", p.id.c_str(), vals->keys[k].c_str());
                    continue;
                }
                Val nv;
                std::string why;
                const Def& d = p.d.defs[static_cast<std::size_t>(idx)];
                if (!from_json(d, vals->vals[k], nv, why)) {
                    slog(2, "settings: %s: saved value for '%s' dropped (%s); default used", p.id.c_str(), d.key.c_str(), why.c_str());
                    continue;
                }
                p.vals[static_cast<std::size_t>(idx)] = std::move(nv);
            }
            return;
        }
    }
    const std::wstring bad = path + L".bad";
    const bool moved = MoveFileExW(path.c_str(), bad.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    p.user_bad = true;
    slog(3, "settings: %s: settings.user.json is unusable (%s); %s, defaults used", p.id.c_str(),
         r == Read::too_big ? "larger than 256 KB" : r != Read::ok ? "read error" : err.c_str(),
         moved ? "renamed to settings.user.json.bad" : "could not rename it");
}

Package* find_open(const std::wstring& dir) {
    for (auto& p : g_pkgs)
        if (same_path(p->dir_w, dir)) return p.get();
    return nullptr;
}

// Caller holds the exclusive lock. dir: full path.
g6_status open_locked(const std::wstring& dir, Package** out) {
    if (Package* p = find_open(dir)) { *out = p; return G6_OK; }
    if (g_pkgs.size() >= kMaxPackages) { slog(3, "settings: package limit (%zu) reached", kMaxPackages); return G6_E_INTERNAL; }
    if (!exists_dir(dir)) return G6_E_NOT_FOUND;
    const bool has_settings = exists_file(dir + L"\\settings.json");
    const bool has_mod = exists_file(dir + L"\\mod.json");
    if (!has_settings && !has_mod) return G6_E_NOT_FOUND;

    auto p = std::make_unique<Package>();
    p->dir_w = dir;
    p->dir = to_utf8(dir);
    const ModJson m = read_mod_json(dir);
    const std::string folder = to_utf8(folder_name(dir));
    p->has_mod_json = m.ok && !m.id.empty();
    p->id = p->has_mod_json ? m.id : folder;
    p->name = m.ok && !m.name.empty() ? m.name : p->id;
    p->version = m.ok ? m.version : std::string();
    if (p->has_mod_json && m.id != folder)
        slog(2, "settings: %s: mod.json id '%s' differs from the folder name '%s'", p->dir.c_str(), m.id.c_str(), folder.c_str());

    if (has_settings) {
        std::string text, err;
        const Read r = read_file(dir + L"\\settings.json", kMaxSettingsBytes, text);
        if (r != Read::ok) {
            slog(3, "settings: %s: settings.json %s", p->id.c_str(), r == Read::too_big ? "is larger than 256 KB" : "could not be read");
            return r == Read::too_big ? G6_E_BAD_DATA : G6_E_IO;
        }
        json::Value v;
        if (!json::parse(text, v, err) || !parse_settings(v, p->d, err)) {
            slog(3, "settings: %s: settings.json refused: %s", p->id.c_str(), err.c_str());
            return G6_E_BAD_DATA;
        }
    }
    p->vals.reserve(p->d.defs.size());
    for (const Def& d : p->d.defs) p->vals.push_back(d.def);
    p->pending.assign(p->d.defs.size(), 0);
    apply_user_file(*p);
    slog(1, "settings: opened %s (%s %s): %zu setting(s)%s", p->dir.c_str(), p->id.c_str(), p->version.c_str(), p->d.defs.size(),
         p->user_bad ? ", saved values reset" : "");
    *out = p.get();
    g_pkgs.push_back(std::move(p));
    return G6_OK;
}

// Caller holds a lock. Null if `s` is not a handle this layer gave out.
Package* pkg_of(g6_settings s) {
    for (auto& p : g_pkgs)
        if (reinterpret_cast<g6_settings>(p.get()) == s) return p.get();
    return nullptr;
}

int index_of(const Package& p, const char* key) {
    if (!key) return -1;
    for (std::size_t k = 0; k < p.d.defs.size(); ++k)
        if (p.d.defs[k].key == key) return static_cast<int>(k);
    return -1;
}

// Caller holds the exclusive lock; v already checked.
void store(Package& p, std::size_t k, Val v) {
    const Def& d = p.d.defs[k];
    if (same(d, p.vals[k], v)) return;
    p.vals[k] = std::move(v);
    p.dirty = true;
    ++p.revision;
    if (d.restart) { p.restart_needed = true; return; }
    if (!p.pending[k]) {
        p.pending[k] = 1;
        g_events.emplace_back(&p, static_cast<std::uint32_t>(k));
    }
}

// ---- the C table
g6_status G6_CALL api_open_dir(const char* dir_utf8, g6_settings* out) {
    if (!out) return G6_E_INVALID_ARG;
    *out = nullptr;
    std::wstring w, full;
    if (!dir_utf8 || !*dir_utf8 || !to_wide(dir_utf8, w) || !full_path(w, full)) return G6_E_INVALID_ARG;
    Excl l;
    Package* p = nullptr;
    const g6_status st = open_locked(full, &p);
    if (st == G6_OK) *out = reinterpret_cast<g6_settings>(p);
    return st;
}

bool module_path(HMODULE mod, std::wstring& out) {
    std::wstring b(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(mod, b.data(), static_cast<DWORD>(b.size()));
        if (n == 0) return false;
        if (n < b.size()) { b.resize(n); out = b; return true; }
        if (b.size() >= 32768) return false;
        b.resize(b.size() * 2);
    }
}

g6_status G6_CALL api_open_self(const void* addr, g6_settings* out) {
    if (!out) return G6_E_INVALID_ARG;
    *out = nullptr;
    HMODULE mod = nullptr;
    if (!addr || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     static_cast<LPCWSTR>(addr), &mod))
        return G6_E_INVALID_ARG;
    std::wstring dll, dll_full;
    if (!module_path(mod, dll) || !full_path(dll, dll_full)) return G6_E_INTERNAL;
    const std::size_t slash = dll_full.find_last_of(L'\\');
    if (slash == std::wstring::npos) return G6_E_NOT_FOUND;
    const std::wstring dll_dir = dll_full.substr(0, slash);
    std::wstring stem = dll_full.substr(slash + 1);
    if (const std::size_t dot = stem.find_last_of(L'.'); dot != std::wstring::npos) stem.resize(dot);

    Excl l;
    // A package lists this DLL as a "plugin" component: its folder is the DLL's folder or one of two parents.
    std::wstring root = dll_dir;
    for (int up = 0; up < 3 && !root.empty(); ++up) {
        if (exists_file(root + L"\\mod.json")) {
            const ModJson m = read_mod_json(root);
            for (const std::string& rel : m.plugin_paths) {
                std::wstring wrel, cand;
                if (!to_wide(rel.c_str(), wrel)) continue;
                for (wchar_t& c : wrel)
                    if (c == L'/') c = L'\\';
                if (full_path(root + L"\\" + wrel, cand) && same_path(cand, dll_full)) {
                    Package* p = nullptr;
                    const g6_status st = open_locked(root, &p);
                    if (st == G6_OK) *out = reinterpret_cast<g6_settings>(p);
                    return st;
                }
            }
        }
        const std::size_t k = root.find_last_of(L'\\');
        if (k == std::wstring::npos || k < 3) break;
        root.resize(k);
    }
    // A loose plugin (plugins\name.dll) keeps its package files in plugins\name\.
    const std::wstring side = dll_dir + L"\\" + stem;
    Package* p = nullptr;
    const g6_status st = open_locked(side, &p);
    if (st == G6_OK) *out = reinterpret_cast<g6_settings>(p);
    return st;
}

std::uint32_t G6_CALL api_package_count(void) {
    Shared l;
    return static_cast<std::uint32_t>(g_pkgs.size());
}

g6_status G6_CALL api_package_at(std::uint32_t i, g6_settings* out) {
    if (!out) return G6_E_INVALID_ARG;
    Shared l;
    if (i >= g_pkgs.size()) { *out = nullptr; return G6_E_NOT_FOUND; }
    *out = reinterpret_cast<g6_settings>(g_pkgs[i].get());
    return G6_OK;
}

g6_status G6_CALL api_info(g6_settings s, g6_settings_info* out) {
    if (!out || out->size < sizeof(g6_settings_info)) return G6_E_INVALID_ARG;
    Shared l;
    const Package* p = pkg_of(s);
    if (!p) return G6_E_INVALID_ARG;
    out->count = static_cast<std::uint32_t>(p->d.defs.size());
    out->group_count = static_cast<std::uint32_t>(p->d.groups.size());
    out->flags = (p->dirty ? G6_SETTINGS_DIRTY : 0u) | (p->user_bad ? G6_SETTINGS_USER_FILE_BAD : 0u) |
                 (p->restart_needed ? G6_SETTINGS_RESTART_NEEDED : 0u) | (p->has_mod_json ? G6_SETTINGS_HAS_MOD_JSON : 0u);
    out->id = p->id.c_str();
    out->name = p->name.c_str();
    out->version = p->version.c_str();
    out->dir = p->dir.c_str();
    out->revision = p->revision;
    return G6_OK;
}

g6_status G6_CALL api_describe(g6_settings s, std::uint32_t index, g6_setting_desc* out) {
    if (!out || out->size < sizeof(g6_setting_desc)) return G6_E_INVALID_ARG;
    Shared l;
    const Package* p = pkg_of(s);
    if (!p) return G6_E_INVALID_ARG;
    if (index >= p->d.defs.size()) return G6_E_NOT_FOUND;
    const Def& d = p->d.defs[index];
    out->type = static_cast<std::uint32_t>(d.type);
    out->flags = (d.restart ? G6_SETTING_RESTART : 0u) | (d.allow_none ? G6_SETTING_ALLOW_NONE : 0u) | (d.alpha ? G6_SETTING_ALPHA : 0u) |
                 (same(d, p->vals[index], d.def) ? 0u : G6_SETTING_CHANGED);
    out->option_count = static_cast<std::uint32_t>(d.options.size());
    out->key = d.key.c_str();
    out->label = d.label.c_str();
    out->description = d.description.c_str();
    out->group = d.group.c_str();
    out->group_label = d.group_label.c_str();
    out->unit = d.unit.c_str();
    out->visible_if = d.vis_key.empty() ? nullptr : d.vis_key.c_str();
    out->min = d.type == G6_SETTING_INT ? static_cast<double>(d.imin) : d.type == G6_SETTING_FLOAT ? d.fmin : 0;
    out->max = d.type == G6_SETTING_INT ? static_cast<double>(d.imax) : d.type == G6_SETTING_FLOAT ? d.fmax : 0;
    out->step = d.type == G6_SETTING_INT ? static_cast<double>(d.istep) : d.type == G6_SETTING_FLOAT ? d.fstep : 0;
    out->decimals = d.decimals;
    out->max_length = d.max_length;
    return G6_OK;
}

g6_status G6_CALL api_find(g6_settings s, const char* key, std::uint32_t* index) {
    if (!index) return G6_E_INVALID_ARG;
    Shared l;
    const Package* p = pkg_of(s);
    if (!p || !key) return G6_E_INVALID_ARG;
    const int i = index_of(*p, key);
    if (i < 0) return G6_E_NOT_FOUND;
    *index = static_cast<std::uint32_t>(i);
    return G6_OK;
}

g6_status G6_CALL api_option(g6_settings s, std::uint32_t index, std::uint32_t opt, const char** value, const char** label) {
    Shared l;
    const Package* p = pkg_of(s);
    if (!p) return G6_E_INVALID_ARG;
    if (index >= p->d.defs.size() || opt >= p->d.defs[index].options.size()) return G6_E_NOT_FOUND;
    const Option& o = p->d.defs[index].options[opt];
    if (value) *value = o.value.c_str();
    if (label) *label = o.label.c_str();
    return G6_OK;
}

g6_status G6_CALL api_group(g6_settings s, std::uint32_t gi, const char** id, const char** label) {
    Shared l;
    const Package* p = pkg_of(s);
    if (!p) return G6_E_INVALID_ARG;
    if (gi >= p->d.groups.size()) return G6_E_NOT_FOUND;
    if (id) *id = p->d.groups[gi].first.c_str();
    if (label) *label = p->d.groups[gi].second.c_str();
    return G6_OK;
}

std::int32_t G6_CALL api_is_visible(g6_settings s, std::uint32_t index) {
    Shared l;
    const Package* p = pkg_of(s);
    if (!p || index >= p->d.defs.size()) return 0;
    const Def& d = p->d.defs[index];
    if (d.vis_target < 0) return 1;
    const std::size_t t = static_cast<std::size_t>(d.vis_target);
    const std::string cur = text_of(p->d.defs[t], p->vals[t]);
    for (const std::string& w : d.vis_values)
        if (w == cur) return 1;
    return 0;
}

// Typed get: finds the key, checks the type, copies the value out under the lock.
template <class F>
g6_status get_typed(g6_settings s, const char* key, g6_setting_type want, F&& f) {
    Shared l;
    const Package* p = pkg_of(s);
    if (!p || !key) return G6_E_INVALID_ARG;
    const int i = index_of(*p, key);
    if (i < 0) return G6_E_NOT_FOUND;
    const std::size_t k = static_cast<std::size_t>(i);
    if (p->d.defs[k].type != want) return G6_E_INVALID_ARG;
    f(p->vals[k]);
    return G6_OK;
}

g6_status G6_CALL api_get_bool(g6_settings s, const char* key, std::int32_t* out) {
    if (!out) return G6_E_INVALID_ARG;
    return get_typed(s, key, G6_SETTING_BOOL, [&](const Val& v) { *out = v.i ? 1 : 0; });
}
g6_status G6_CALL api_get_int(g6_settings s, const char* key, std::int32_t* out) {
    if (!out) return G6_E_INVALID_ARG;
    return get_typed(s, key, G6_SETTING_INT, [&](const Val& v) { *out = static_cast<std::int32_t>(v.i); });
}
g6_status G6_CALL api_get_float(g6_settings s, const char* key, double* out) {
    if (!out) return G6_E_INVALID_ARG;
    return get_typed(s, key, G6_SETTING_FLOAT, [&](const Val& v) { *out = v.f; });
}
g6_status G6_CALL api_get_key(g6_settings s, const char* key, std::uint32_t* out) {
    if (!out) return G6_E_INVALID_ARG;
    return get_typed(s, key, G6_SETTING_KEY, [&](const Val& v) { *out = static_cast<std::uint32_t>(v.i); });
}
g6_status G6_CALL api_get_color(g6_settings s, const char* key, std::uint32_t* out) {
    if (!out) return G6_E_INVALID_ARG;
    return get_typed(s, key, G6_SETTING_COLOR, [&](const Val& v) { *out = static_cast<std::uint32_t>(v.i); });
}

g6_status G6_CALL api_get_text(g6_settings s, const char* key, char* buf, std::size_t cap, std::size_t* len) {
    std::string t;
    {
        Shared l;
        const Package* p = pkg_of(s);
        if (!p || !key) return G6_E_INVALID_ARG;
        const int i = index_of(*p, key);
        if (i < 0) return G6_E_NOT_FOUND;
        const std::size_t k = static_cast<std::size_t>(i);
        t = text_of(p->d.defs[k], p->vals[k]);
    }
    if (len) *len = t.size();
    if (!buf || cap <= t.size()) return G6_E_INVALID_ARG;
    std::memcpy(buf, t.c_str(), t.size() + 1);
    return G6_OK;
}

// Typed set: builds the value with `make` (returns false + why on a bad value), checks it, stores it.
template <class F>
g6_status set_with(g6_settings s, const char* key, F&& make) {
    Excl l;
    Package* p = pkg_of(s);
    if (!p || !key) return G6_E_INVALID_ARG;
    const int i = index_of(*p, key);
    if (i < 0) return G6_E_NOT_FOUND;
    const std::size_t k = static_cast<std::size_t>(i);
    const Def& d = p->d.defs[k];
    Val v;
    std::string why;
    if (!make(d, v, why) || !check_value(d, v, why)) {
        slog(0, "settings: %s: '%s' refused: %s", p->id.c_str(), d.key.c_str(), why.c_str());
        return G6_E_INVALID_ARG;
    }
    store(*p, k, std::move(v));
    return G6_OK;
}

g6_status G6_CALL api_set_bool(g6_settings s, const char* key, std::int32_t value) {
    return set_with(s, key, [&](const Def& d, Val& v, std::string& why) {
        if (d.type != G6_SETTING_BOOL) { why = "not a bool setting"; return false; }
        v.i = value ? 1 : 0;
        return true;
    });
}
g6_status G6_CALL api_set_int(g6_settings s, const char* key, std::int32_t value) {
    return set_with(s, key, [&](const Def& d, Val& v, std::string& why) {
        if (d.type != G6_SETTING_INT) { why = "not an int setting"; return false; }
        v.i = value;
        return true;
    });
}
g6_status G6_CALL api_set_float(g6_settings s, const char* key, double value) {
    return set_with(s, key, [&](const Def& d, Val& v, std::string& why) {
        if (d.type != G6_SETTING_FLOAT) { why = "not a float setting"; return false; }
        v.f = value;
        return true;
    });
}
g6_status G6_CALL api_set_key(g6_settings s, const char* key, std::uint32_t vk) {
    return set_with(s, key, [&](const Def& d, Val& v, std::string& why) {
        if (d.type != G6_SETTING_KEY) { why = "not a key setting"; return false; }
        v.i = vk;
        return true;
    });
}
g6_status G6_CALL api_set_color(g6_settings s, const char* key, std::uint32_t rgba) {
    return set_with(s, key, [&](const Def& d, Val& v, std::string& why) {
        if (d.type != G6_SETTING_COLOR) { why = "not a color setting"; return false; }
        v.i = rgba;
        return true;
    });
}
g6_status G6_CALL api_get_keybind(g6_settings s, const char* key, std::uint32_t* vk, std::uint32_t* button) {
    return get_typed(s, key, G6_SETTING_KEYBIND, [&](const Val& v) {
        if (vk) *vk = bind_vk(v.i);
        if (button) *button = bind_button(v.i);
    });
}
g6_status G6_CALL api_set_keybind(g6_settings s, const char* key, std::uint32_t vk, std::uint32_t button) {
    return set_with(s, key, [&](const Def& d, Val& v, std::string& why) {
        if (d.type != G6_SETTING_KEYBIND) { why = "not a keybind setting"; return false; }
        if (vk > 0xFE) { why = "not a virtual-key code"; return false; }
        v.i = bind_pack(vk, button);
        return true;
    });
}
g6_status G6_CALL api_set_text(g6_settings s, const char* key, const char* text) {
    if (!text) return G6_E_INVALID_ARG;
    return set_with(s, key, [&](const Def& d, Val& v, std::string& why) { return from_text(d, text, v, why); });
}

g6_status G6_CALL api_reset(g6_settings s, const char* key) {
    Excl l;
    Package* p = pkg_of(s);
    if (!p) return G6_E_INVALID_ARG;
    if (!key) {
        for (std::size_t k = 0; k < p->d.defs.size(); ++k) store(*p, k, p->d.defs[k].def);
        return G6_OK;
    }
    const int i = index_of(*p, key);
    if (i < 0) return G6_E_NOT_FOUND;
    store(*p, static_cast<std::size_t>(i), p->d.defs[static_cast<std::size_t>(i)].def);
    return G6_OK;
}

g6_status G6_CALL api_save(g6_settings s) {
    Excl l;
    Package* p = pkg_of(s);
    if (!p) return G6_E_INVALID_ARG;
    if (!p->dirty) return G6_OK;
    if (!write_file_atomic(p->dir_w + L"\\settings.user.json", user_file_text(*p))) {
        slog(3, "settings: %s: settings.user.json could not be written (%lu)", p->id.c_str(), GetLastError());
        return G6_E_IO;
    }
    p->dirty = false;
    slog(1, "settings: %s: saved settings.user.json", p->id.c_str());
    return G6_OK;
}

g6_status G6_CALL api_subscribe(g6_settings s, g6_settings_changed_fn fn, void* user, std::uint32_t* out_id) {
    if (!fn) return G6_E_INVALID_ARG;
    void* owner = g_owner ? g_owner() : nullptr;   // outside the lock: the host's owner lookup takes its own locks
    Excl l;
    if (!pkg_of(s)) return G6_E_INVALID_ARG;
    if (g_subs.size() >= kMaxSubs) return G6_E_INTERNAL;
    const std::uint32_t id = g_next_sub++;
    g_subs.push_back(Sub{ id, reinterpret_cast<void*>(s), fn, user, owner });
    if (out_id) *out_id = id;
    return G6_OK;
}

g6_status G6_CALL api_unsubscribe(std::uint32_t id) {
    Excl l;
    for (std::size_t k = 0; k < g_subs.size(); ++k)
        if (g_subs[k].id == id) {
            g_subs.erase(g_subs.begin() + static_cast<std::ptrdiff_t>(k));
            return G6_OK;
        }
    return G6_E_NOT_FOUND;
}

const g6_settings_api g_table = {
    sizeof(g6_settings_api), G6_SETTINGS_ABI_MAJOR, G6_SETTINGS_ABI_MINOR,
    api_open_self, api_open_dir, api_package_count, api_package_at,
    api_info, api_describe, api_find, api_option, api_group, api_is_visible,
    api_get_bool, api_get_int, api_get_float, api_get_key, api_get_color, api_get_text,
    api_set_bool, api_set_int, api_set_float, api_set_key, api_set_color, api_set_text, api_reset, api_save,
    api_subscribe, api_unsubscribe,
    api_get_keybind, api_set_keybind,
};
}  // namespace

void set_log(LogFn fn) noexcept { g_log = fn; }
void set_owner_fn(OwnerFn fn) noexcept { g_owner = fn; }
const g6_settings_api* table() noexcept { return &g_table; }

std::size_t dispatch() noexcept {
    std::vector<std::pair<Package*, std::uint32_t>> ev;
    {
        Excl l;
        if (g_events.empty()) return 0;
        ev.swap(g_events);
        for (const auto& [p, k] : ev) p->pending[k] = 0;
    }
    std::size_t ran = 0;
    std::vector<std::uint32_t> ids;
    for (const auto& [p, k] : ev) {
        const char* key = p->d.defs[k].key.c_str();   // definitions never change after open
        ids.clear();
        {
            Shared l;
            for (const Sub& x : g_subs)
                if (x.pkg == p) ids.push_back(x.id);
        }
        // Each subscription is looked up again right before its call, so a callback may unsubscribe itself or
        // another one; subscriptions made during this event get the next one.
        for (const std::uint32_t id : ids) {
            Sub sub{};
            bool live = false;
            {
                Shared l;
                for (const Sub& x : g_subs)
                    if (x.id == id) { sub = x; live = true; break; }
            }
            if (!live) continue;
            sub.fn(reinterpret_cast<g6_settings>(p), key, sub.user);
            ++ran;
        }
    }
    return ran;
}

void unregister_owner(void* owner) noexcept {
    if (!owner) return;
    Excl l;
    std::size_t w = 0;
    for (std::size_t k = 0; k < g_subs.size(); ++k)
        if (g_subs[k].owner != owner) g_subs[w++] = g_subs[k];
    g_subs.resize(w);
}

std::size_t scan_packages(const wchar_t* runtime_dir) noexcept {
    if (!runtime_dir) return 0;
    const std::wstring root = std::wstring(runtime_dir) + L"\\packages";
    WIN32_FIND_DATAW fd{};
    HANDLE f = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) { slog(1, "settings: no packages folder at %s", to_utf8(root).c_str()); return 0; }
    std::size_t n = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        const std::wstring dir = root + L"\\" + fd.cFileName;
        if (exists_file(dir + L"\\.disabled")) {
            slog(1, "settings: %s is disabled (.disabled); not opened", to_utf8(dir).c_str());
            continue;
        }
        std::wstring full;
        if (!full_path(dir, full)) continue;
        Excl l;
        Package* p = nullptr;
        if (open_locked(full, &p) == G6_OK) ++n;
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}

namespace {
// Components of one type of every enabled package, as full paths that stay inside the package folder.
// assets = false: "plugin" files; true: "assets" folders.
std::vector<std::wstring> package_components(const wchar_t* runtime_dir, unsigned api_major, unsigned api_minor, bool assets) {
    std::vector<std::wstring> out;
    if (!runtime_dir) return out;
    const std::wstring root = std::wstring(runtime_dir) + L"\\packages";
    std::vector<std::wstring> folders;
    WIN32_FIND_DATAW fd{};
    HANDLE f = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return out;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') folders.emplace_back(fd.cFileName);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    std::sort(folders.begin(), folders.end());
    for (const std::wstring& name : folders) {
        std::wstring dir;
        if (!full_path(root + L"\\" + name, dir)) continue;
        if (exists_file(dir + L"\\.disabled") || !exists_file(dir + L"\\mod.json")) continue;
        const ModJson m = read_mod_json(dir);
        if (!m.ok) continue;   // read_mod_json logged why
        if (m.api_major >= 0 && (m.api_major != api_major || m.api_minor > api_minor)) {
            slog(2, "packages: %s needs host API %.0f.%.0f (this runtime is %u.%u); its %s are not loaded",
                 to_utf8(dir).c_str(), m.api_major, m.api_minor < 0 ? 0.0 : m.api_minor, api_major, api_minor,
                 assets ? "assets" : "plugins");
            continue;
        }
        const char* what = assets ? "assets" : "plugin";
        for (const std::string& rel : assets ? m.asset_paths : m.plugin_paths) {
            std::wstring wrel, cand;
            if (!to_wide(rel.c_str(), wrel)) continue;
            for (wchar_t& c : wrel)
                if (c == L'/') c = L'\\';
            const std::wstring prefix = dir + L"\\";
            if (!full_path(prefix + wrel, cand) || cand.size() <= prefix.size() ||
                _wcsnicmp(cand.c_str(), prefix.c_str(), prefix.size()) != 0) {
                slog(2, "packages: %s: %s path '%s' leaves the package folder; not loaded", to_utf8(dir).c_str(), what, rel.c_str());
                continue;
            }
            const DWORD attr = GetFileAttributesW(cand.c_str());
            const bool is_dir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
            if (assets ? !is_dir : !exists_file(cand)) {
                slog(2, "packages: %s: %s '%s' is missing; not loaded", to_utf8(dir).c_str(), what, rel.c_str());
                continue;
            }
            out.push_back(cand);
        }
    }
    return out;
}
} // namespace

std::vector<std::wstring> package_plugins(const wchar_t* runtime_dir, unsigned api_major, unsigned api_minor) {
    return package_components(runtime_dir, api_major, api_minor, false);
}

std::vector<std::wstring> package_assets(const wchar_t* runtime_dir, unsigned api_major, unsigned api_minor) {
    return package_components(runtime_dir, api_major, api_minor, true);
}

std::string check_settings_text(std::string_view text) {
    json::Value v;
    std::string err;
    Defs d;
    if (!json::parse(text, v, err) || !parse_settings(v, d, err)) return err.empty() ? "invalid" : err;
    return {};
}

}  // namespace g6settings
