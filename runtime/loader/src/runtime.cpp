// gta6mod_runtime: in-process runtime for GTA VI 1.0.2.1 under a VIctory-style host.
// Contract: docs/runtime_design.md. Read-only by default (see README.md).
#include "gta6mod/gta6mod.h"
#include "gta6mod/patterns.hpp"

#include "binder.hpp"
#include "drivetrain.hpp"
#include "draw.hpp"
#include "g6ui.h"
#include "build_consts.hpp"
#include "g6rt_test_api.h"
#include "game_clock.hpp"
#include "guard.hpp"
#include "hook.hpp"
#include "identity.hpp"
#include "input.hpp"
#include "inventory.hpp"
#include "log.hpp"
#include "manifest_1_0_2_1.inc"
#include "natives.hpp"
#include "pattern_scan.hpp"
#include "scheduler.hpp"
#include "settings_core.hpp"
#include "script_objects.hpp"
#include "ui_content.hpp"
#include "assets.hpp"
#include "ui_retained.h"
#include "vehicle_state.hpp"
#include "ui_apps.hpp"
#include "vfs.hpp"
#include "x64_decode.hpp"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <new>
#include <vector>

#define G6RT_VERSION "0.2.0"

namespace g6rt {
namespace {

namespace m = g6rt::manifest;
namespace bc = g6rt::build;

// ------------------------------------------------------------------ config
enum class Mode : int { readonly = 0, observe = 1, full = 2 };
// Which script thread plugin scripts tick on (design §4, G-095): bind::Mode, see binder.hpp.
// stable (alias first) = the alive thread with the longest continuous presence; hash = the same among
// threads with host_script_hash; observe = never tick, log only.
using Bind = bind::Mode;

struct Config {
    Mode mode = Mode::readonly;
    bool strict_identity = false;
    bool strict_patterns = false;
    wchar_t exe_path[1024] = {};
    std::uint32_t wait_for_game_ms = 120000;
    std::uint32_t host_script_hash = 0;
    Bind bind = Bind::stable;
    std::uint32_t bind_observe_ms = 3000;      // [script] bind_observe_ms
    std::uint32_t rebind_absent_ms = 3000;     // [script] rebind_absent_ms
    bool clock_system = false;                 // [clock] source=system: never use the game timer
    vfs::Config vfs;
    char vfs_root[520] = {};                   // [vfs] root: overlay queued by the runtime itself
    std::uint32_t min_tick_interval_ms = 0;
    std::uint32_t fiber_stack_kb = 1024;
    bool offline_attested = false;             // [guard] offline_attested=1 (design §7 input 1)
    std::uint32_t guard_interval_ms = 5000;    // [guard] scan_interval_ms (design §7 input 2)
    bool ui_overlay = false;                   // [ui] overlay=1: load g6ui.dll (needs mode=full)
    std::uint32_t ui_toggle_vk = 0x2D;         // [ui] toggle_key: virtual-key code, default VK_INSERT
    std::uint32_t ui_queue = G6UI_QUEUE_AUTO;  // [ui] queue=auto|ecl
    bool ui_content = false;                   // [ui] content_overrides=1: replace ui_content rows (G-119, needs mode=full)
    wchar_t ui_content_root[1024] = {};        // [ui] content_root: mods folder; empty = [vfs] root, else <runtime>\mods
    bool assets_replace = false;               // [assets] replace=1: texture replacements (G-140, needs mode=full)
    bool assets_add = false;                   // [assets] add_new=1: register new dictionaries (G-140, needs [vfs] path_map)
    wchar_t assets_root[1024] = {};            // [assets] root: folder holding replace\ and add\; empty = <mods folder>\assets
    bool assets_scripts = false;               // [assets] scripts=1: ScriptStore Load hook: request log + program replacement (G-141)
    bool assets_scripts_add = false;           // [assets] scripts_add=1: register new programs (G-141, needs [vfs] path_map)
    bool input_xinput = true;                  // [input] xinput=0: no XInput
    bool input_page = true;                    // [input] page=off: ignore LarpCity's input page
    bool dt_enable = false;                    // [drivetrain] enable=1: drivetrain reads and targets (default off until
                                               // live check 1, sdk/docs/drivetrain_abi.md)
    drivetrain::Config dt;                     // [drivetrain] hook_* / player_only / lapse_ms
    bool draw_enabled = true;                  // [draw] enabled=0: no draw layer (needs mode=full)
    std::uint32_t draw_max_items = 200;        // [draw] max_items: draw-list entries per frame for all plugins
    bool inventory_enable = true;              // [inventory] enable=0: the read-only money/garage table answers
                                               // G6_E_NOT_IMPLEMENTED (sdk/docs/inventory.md)
    bool ui_apps_calls = false;                // [ui_apps] calls=1: allow launch/close of the game's UI apps (needs
                                               // mode=full; default off until the live checks of sdk/docs/ui_apps.md)
    log::Level level = log::Level::info;
};

Config g_cfg;
wchar_t g_dir[1024] = {};

char g_ini_a[1200] = {};   // ANSI path of the ini, for the [vfs] strings the engine consumes as char*

void read_config() noexcept {
    wchar_t ini[1100];
    std::swprintf(ini, 1100, L"%ls\\gta6mod_runtime.ini", g_dir);
    WideCharToMultiByte(CP_ACP, 0, ini, -1, g_ini_a, static_cast<int>(sizeof g_ini_a), nullptr, nullptr);
    wchar_t v[1024];
    GetPrivateProfileStringW(L"runtime", L"mode", L"readonly", v, 1024, ini);
    if (_wcsicmp(v, L"observe") == 0) g_cfg.mode = Mode::observe;
    else if (_wcsicmp(v, L"full") == 0) g_cfg.mode = Mode::full;
    else g_cfg.mode = Mode::readonly;
    GetPrivateProfileStringW(L"runtime", L"identity", L"normal", v, 1024, ini);
    g_cfg.strict_identity = _wcsicmp(v, L"strict") == 0;
    g_cfg.strict_patterns = GetPrivateProfileIntW(L"runtime", L"strict_patterns", 0, ini) != 0;
    GetPrivateProfileStringW(L"runtime", L"exe_path", L"", g_cfg.exe_path, 1024, ini);
    g_cfg.wait_for_game_ms = GetPrivateProfileIntW(L"runtime", L"wait_for_game_ms", 120000, ini);
    GetPrivateProfileStringW(L"script", L"host_script_hash", L"0", v, 1024, ini);
    g_cfg.host_script_hash = static_cast<std::uint32_t>(std::wcstoull(v, nullptr, 0));
    GetPrivateProfileStringW(L"script", L"bind", L"", v, 1024, ini);
    if (_wcsicmp(v, L"observe") == 0) g_cfg.bind = Bind::observe;
    else if (_wcsicmp(v, L"hash") == 0) g_cfg.bind = Bind::hash;
    else if (_wcsicmp(v, L"stable") == 0 || _wcsicmp(v, L"first") == 0) g_cfg.bind = Bind::stable;
    else g_cfg.bind = g_cfg.host_script_hash ? Bind::hash : Bind::stable;   // key absent: round-1 behaviour
    g_cfg.bind_observe_ms = GetPrivateProfileIntW(L"script", L"bind_observe_ms", 3000, ini);
    if (g_cfg.bind_observe_ms > 60000) g_cfg.bind_observe_ms = 60000;
    g_cfg.rebind_absent_ms = GetPrivateProfileIntW(L"script", L"rebind_absent_ms", 3000, ini);
    if (g_cfg.rebind_absent_ms < 500) g_cfg.rebind_absent_ms = 500;
    if (g_cfg.rebind_absent_ms > 60000) g_cfg.rebind_absent_ms = 60000;
    GetPrivateProfileStringW(L"clock", L"source", L"auto", v, 1024, ini);
    g_cfg.clock_system = _wcsicmp(v, L"system") == 0;
    GetPrivateProfileStringW(L"vfs", L"mode", L"off", v, 1024, ini);
    g_cfg.vfs.enabled = _wcsicmp(v, L"overlay") == 0;
    GetPrivateProfileStringA("vfs", "path_map", "", g_cfg.vfs.path_map, sizeof g_cfg.vfs.path_map, g_ini_a);
    GetPrivateProfileStringA("vfs", "mount_points", "platform:/,common:/", g_cfg.vfs.mount_points, sizeof g_cfg.vfs.mount_points, g_ini_a);
    GetPrivateProfileStringA("vfs", "root", "", g_cfg.vfs_root, sizeof g_cfg.vfs_root, g_ini_a);
    g_cfg.min_tick_interval_ms = GetPrivateProfileIntW(L"script", L"min_tick_interval_ms", 0, ini);
    g_cfg.fiber_stack_kb = GetPrivateProfileIntW(L"script", L"fiber_stack_kb", 1024, ini);
    g_cfg.offline_attested = GetPrivateProfileIntW(L"guard", L"offline_attested", 0, ini) == 1;
    g_cfg.guard_interval_ms = GetPrivateProfileIntW(L"guard", L"scan_interval_ms", 5000, ini);
    if (g_cfg.guard_interval_ms < 1000) g_cfg.guard_interval_ms = 1000;
    if (g_cfg.guard_interval_ms > 10000) g_cfg.guard_interval_ms = 10000;   // must stay well under Gate::kStaleMs
    g_cfg.ui_overlay = GetPrivateProfileIntW(L"ui", L"overlay", 0, ini) == 1;
    GetPrivateProfileStringW(L"ui", L"toggle_key", L"0x2D", v, 1024, ini);
    g_cfg.ui_toggle_vk = static_cast<std::uint32_t>(std::wcstoul(v, nullptr, 0));
    if (g_cfg.ui_toggle_vk == 0 || g_cfg.ui_toggle_vk > 0xFE) g_cfg.ui_toggle_vk = 0x2D;
    GetPrivateProfileStringW(L"ui", L"queue", L"auto", v, 1024, ini);
    g_cfg.ui_queue = _wcsicmp(v, L"ecl") == 0 ? G6UI_QUEUE_ECL : G6UI_QUEUE_AUTO;
    g_cfg.ui_content = GetPrivateProfileIntW(L"ui", L"content_overrides", 0, ini) == 1;
    GetPrivateProfileStringW(L"ui", L"content_root", L"", g_cfg.ui_content_root, 1024, ini);
    g_cfg.assets_replace = GetPrivateProfileIntW(L"assets", L"replace", 0, ini) == 1;
    g_cfg.assets_add = GetPrivateProfileIntW(L"assets", L"add_new", 0, ini) == 1;
    GetPrivateProfileStringW(L"assets", L"root", L"", g_cfg.assets_root, 1024, ini);
    g_cfg.assets_scripts = GetPrivateProfileIntW(L"assets", L"scripts", 0, ini) == 1;
    g_cfg.assets_scripts_add = GetPrivateProfileIntW(L"assets", L"scripts_add", 0, ini) == 1;
    g_cfg.input_xinput = GetPrivateProfileIntW(L"input", L"xinput", 1, ini) != 0;
    GetPrivateProfileStringW(L"input", L"page", L"auto", v, 1024, ini);
    g_cfg.input_page = _wcsicmp(v, L"off") != 0;
    g_cfg.dt_enable = GetPrivateProfileIntW(L"drivetrain", L"enable", 0, ini) == 1;
    g_cfg.inventory_enable = GetPrivateProfileIntW(L"inventory", L"enable", 1, ini) != 0;
    g_cfg.dt.hook_prestep = GetPrivateProfileIntW(L"drivetrain", L"hook_prestep", 1, ini) != 0;
    g_cfg.dt.hook_throttle = GetPrivateProfileIntW(L"drivetrain", L"hook_throttle", 1, ini) != 0;
    g_cfg.dt.hook_clutch = GetPrivateProfileIntW(L"drivetrain", L"hook_clutch", 1, ini) != 0;
    g_cfg.dt.hook_upshift = GetPrivateProfileIntW(L"drivetrain", L"hook_upshift", 1, ini) != 0;
    g_cfg.dt.player_only = GetPrivateProfileIntW(L"drivetrain", L"player_only", 1, ini) != 0;
    {
        const UINT lapse = GetPrivateProfileIntW(L"drivetrain", L"lapse_ms", drivetrain::kDefaultLapseMs, ini);
        g_cfg.dt.default_lapse_ms = lapse < drivetrain::kMinLapseMs ? drivetrain::kMinLapseMs
                                  : lapse > drivetrain::kMaxLapseMs ? drivetrain::kMaxLapseMs : lapse;
    }
    g_cfg.draw_enabled = GetPrivateProfileIntW(L"draw", L"enabled", 1, ini) != 0;
    g_cfg.draw_max_items = static_cast<std::uint32_t>(GetPrivateProfileIntW(L"draw", L"max_items", 200, ini));
    g_cfg.ui_apps_calls = GetPrivateProfileIntW(L"ui_apps", L"calls", 0, ini) == 1;
    GetPrivateProfileStringW(L"log", L"level", L"info", v, 1024, ini);
    if (_wcsicmp(v, L"debug") == 0) g_cfg.level = log::Level::debug;
    else if (_wcsicmp(v, L"warn") == 0) g_cfg.level = log::Level::warn;
    else g_cfg.level = log::Level::info;
}

const char* mode_str(Mode md) noexcept {
    return md == Mode::full ? "full" : md == Mode::observe ? "observe" : "readonly";
}
const char* bind_str(Bind b) noexcept { return b == Bind::hash ? "hash" : b == Bind::observe ? "observe" : "stable"; }

// ------------------------------------------------------------------ state
std::atomic<int> g_init_status{ G6_E_UNSUPPORTED_BUILD };   // result of init (G6_OK when identity+patterns passed)
std::atomic<bool> g_identity_ok{ false };
std::uint8_t* g_base = nullptr;
std::size_t g_size = 0;
const std::uint8_t* g_text_lo = nullptr;
const std::uint8_t* g_text_hi = nullptr;
std::uint8_t g_exe_sha[32] = {};

struct AnchorResult {
    const g6::patterns::anchor* a = nullptr;
    std::uint32_t count = 0;
    const std::uint8_t* addr = nullptr;   // after deref; valid when count == 1
    const std::uint8_t* site = nullptr;   // signature match (before deref); null for chain anchors
    std::int64_t manifest_rva = -1;
    bool bad_signature = false;
    bool chain = false;                   // resolved through an xref chain (empty signature)
};
std::vector<AnchorResult> g_anchors;
const std::uint8_t* g_run = nullptr;
ui_content::Engine g_uc_eng;   // G-119: derived read-only in init; used only with [ui] content_overrides=1 and mode=full
assets::Engine g_as_eng;       // G-140: derived read-only in init; used only with [assets] replace/add_new=1 and mode=full
std::vector<std::wstring> g_as_folders;   // [assets] root (or <mods>\assets), then every enabled package's assets component
std::atomic<bool> g_as_add_pending{ false };
assets::ScriptEngine g_sc_eng;   // G-141: derived read-only in init; used only with [assets] scripts/scripts_add=1 and mode=full
std::atomic<bool> g_sc_add_pending{ false };

// ------------------------------------------------------------------ anchors
std::int64_t manifest_anchor_rva(const char* name) noexcept {
    std::size_t lo = 0, hi = sizeof(m::kAnchorRvas) / sizeof(m::kAnchorRvas[0]);
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        const int c = std::strcmp(m::kAnchorRvas[mid].name, name);
        if (c == 0) return m::kAnchorRvas[mid].rva;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return -1;
}

const IMAGE_NT_HEADERS64* nt_of(const std::uint8_t* base) noexcept {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    return reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
}

struct AnchorSummary {
    std::uint32_t exact = 0, missing = 0, ambiguous = 0, unsigned_n = 0, bad_sig = 0, rva_mismatch = 0, no_manifest = 0;
    std::uint32_t via_chain = 0, chain_failed = 0;            // unsigned anchors resolved by g6::patterns::resolve_anchor
    std::uint32_t xcheck = 0, xcheck_bad = 0;                 // signed anchors re-resolved by resolve_anchor (sample)
    bool required_ok = false;
    char required_detail[512] = {};
    const std::uint8_t* text_lo = nullptr;
    const std::uint8_t* text_hi = nullptr;
    const std::uint8_t* run = nullptr;
};

void appendf(char* buf, std::size_t cap, const char* fmt, ...) noexcept {
    const std::size_t used = std::strlen(buf);
    if (used + 1 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf + used, cap - used, fmt, ap);
    va_end(ap);
}

const AnchorResult* find_result(const std::vector<AnchorResult>& v, const char* name) noexcept {
    for (const auto& r : v) if (std::strcmp(r.a->name, name) == 0) return &r;
    return nullptr;
}

// Headers must already be validated (identity::check_headers) for `base`.
bool resolve_all(const std::uint8_t* base, std::size_t size, std::vector<AnchorResult>& out, AnchorSummary& sum,
                 bool log_each, std::size_t xcheck_stride) {
    out.clear();
    sum = AnchorSummary{};
    const auto* nt = nt_of(base);
    const auto* sh = IMAGE_FIRST_SECTION(nt);
    std::vector<scan::Compiled> pats(g6::patterns::count);
    out.resize(g6::patterns::count);
    for (std::size_t i = 0; i < g6::patterns::count; ++i) {
        out[i].a = &g6::patterns::table[i];
        out[i].manifest_rva = manifest_anchor_rva(out[i].a->name);
        if (!out[i].a->signature[0]) continue;
        if (!scan::parse(out[i].a->signature, pats[i])) out[i].bad_signature = true;
    }
    std::vector<const std::uint8_t*> first(g6::patterns::count, nullptr);
    for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
        if (!(sh[s].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const std::size_t va = sh[s].VirtualAddress;
        std::size_t len = sh[s].Misc.VirtualSize;
        if (va >= size) continue;
        if (len > size - va) len = size - va;
        if (!sum.text_lo || base + va < sum.text_lo) sum.text_lo = base + va;
        if (base + va + len > sum.text_hi) sum.text_hi = base + va + len;
        if (!identity::readable_range(base + va, len)) {
            appendf(sum.required_detail, sizeof sum.required_detail, "section %u not fully readable; ", s);
            return false;
        }
        std::vector<scan::Hit> hits;
        scan::scan_all(base + va, len, pats, hits);
        for (std::size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].count && !first[i]) first[i] = base + va + hits[i].first;
            out[i].count += hits[i].count;
        }
    }
    // The largest executable section is the `code` range for resolve_anchor (chains + cross-check).
    const std::uint8_t* code = nullptr;
    std::size_t code_size = 0;
    for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
        if (!(sh[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) || sh[s].VirtualAddress >= size) continue;
        std::size_t len = sh[s].Misc.VirtualSize;
        if (len > size - sh[s].VirtualAddress) len = size - sh[s].VirtualAddress;
        if (len > code_size) { code = base + sh[s].VirtualAddress; code_size = len; }
    }
    std::size_t signed_seen = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        AnchorResult& r = out[i];
        if (!r.a->signature[0]) {
            // Xref-chain anchors (patterns.hpp chains[]): resolved by the generated resolver itself.
            if (!g6::patterns::chain_by_name(r.a->name) || !code) {
                ++sum.unsigned_n;
                if (log_each) G6LOG_I("anchor %-48s unsigned by design (no chain; not resolved)", r.a->name);
                continue;
            }
            const g6::patterns::result cr = g6::patterns::resolve_anchor(base, size, code, code_size, *r.a);
            r.chain = true;
            if (cr.state != g6::patterns::status::ok || !cr.address) {
                ++sum.chain_failed;
                r.count = cr.state == g6::patterns::status::ambiguous ? 2u : 0u;
                if (log_each) G6LOG_W("anchor %-48s chain FAILED (state %d)", r.a->name, static_cast<int>(cr.state));
                continue;
            }
            r.count = 1;
            r.addr = cr.address;
            ++sum.via_chain;
            const std::int64_t rva = r.addr - base;
            if (r.manifest_rva >= 0 && rva != r.manifest_rva) {
                ++sum.rva_mismatch;
                if (log_each) G6LOG_W("anchor %-48s chain rva 0x%llx != manifest 0x%llx (chain wins)", r.a->name,
                                      static_cast<long long>(rva), static_cast<long long>(r.manifest_rva));
            } else if (log_each) {
                G6LOG_I("anchor %-48s rva 0x%llx via xref chain", r.a->name, static_cast<long long>(rva));
            }
            continue;
        }
        if (r.bad_signature) { ++sum.bad_sig; G6LOG_W("anchor %-48s signature does not parse", r.a->name); continue; }
        if (r.count == 0) { ++sum.missing; if (log_each) G6LOG_W("anchor %-48s NOT FOUND", r.a->name); continue; }
        if (r.count > 1) { ++sum.ambiguous; if (log_each) G6LOG_W("anchor %-48s AMBIGUOUS (%u matches)", r.a->name, r.count); continue; }
        r.site = first[i];
        r.addr = g6::patterns::deref(first[i], *r.a);
        ++sum.exact;
        if (xcheck_stride && code && (signed_seen++ % xcheck_stride) == 0) {
            // Same anchor through the generated resolve_anchor (find + deref): must agree with the one-pass scanner.
            const g6::patterns::result gr = g6::patterns::resolve_anchor(base, size, code, code_size, *r.a);
            ++sum.xcheck;
            if (gr.state != g6::patterns::status::ok || gr.address != r.addr) {
                ++sum.xcheck_bad;
                G6LOG_W("anchor %-48s scanner/resolve_anchor disagree (state %d)", r.a->name, static_cast<int>(gr.state));
            }
        }
        const std::int64_t rva = r.addr - base;
        if (r.manifest_rva < 0) {
            ++sum.no_manifest;
            if (log_each) G6LOG_I("anchor %-48s rva 0x%llx (no manifest RVA)", r.a->name, static_cast<long long>(rva));
        } else if (rva != r.manifest_rva) {
            ++sum.rva_mismatch;
            if (log_each) G6LOG_W("anchor %-48s rva 0x%llx != manifest 0x%llx (pattern wins)", r.a->name,
                                  static_cast<long long>(rva), static_cast<long long>(r.manifest_rva));
        } else if (log_each) {
            G6LOG_D("anchor %-48s rva 0x%llx ok", r.a->name, static_cast<long long>(rva));
        }
    }

    // Required anchors.
    bool ok = true;
    auto need = [&](const char* name) -> const AnchorResult* {
        const AnchorResult* r = find_result(out, name);
        if (!r) { ok = false; appendf(sum.required_detail, sizeof sum.required_detail, "%s absent from patterns.hpp; ", name); return nullptr; }
        if (r->count != 1) { ok = false; appendf(sum.required_detail, sizeof sum.required_detail, "%s matched %u times; ", name, r->count); return nullptr; }
        return r;
    };
    const AnchorResult* run = need("script.exec.run");
    const AnchorResult* vt = need("script.exec.vtable");
    const AnchorResult* sec = need("script.native.handler.set_entity_coords");
    need("script.native.lock_fn");
    if (run && vt) {
        const std::uint8_t* slot = vt->addr + 8 * bc::kExecVtableRunSlot;
        if (vt->addr < base || slot + 8 > base + size || !identity::readable_range(slot, 8)) {
            ok = false;
            appendf(sum.required_detail, sizeof sum.required_detail, "exec vtable outside the image; ");
        } else {
            std::uint64_t v;
            std::memcpy(&v, slot, 8);
            const std::uint64_t run_rva = static_cast<std::uint64_t>(run->addr - base);
            if (v != reinterpret_cast<std::uint64_t>(run->addr) && v - nt->OptionalHeader.ImageBase != run_rva) {
                ok = false;
                appendf(sum.required_detail, sizeof sum.required_detail, "exec vtable slot %u = 0x%llx is not Run; ",
                        bc::kExecVtableRunSlot, static_cast<unsigned long long>(v));
            }
        }
        sum.run = run->addr;
    }
    if (sec) {
        const std::ptrdiff_t ni = natives::find(bc::kCheckNativeHash);
        if (ni < 0 || sec->addr != base + natives::rva_at(static_cast<std::size_t>(ni))) {
            ok = false;
            appendf(sum.required_detail, sizeof sum.required_detail, "SET_ENTITY_COORDS anchor != manifest handler RVA; ");
        } else {
            std::uint64_t id = 0;
            const natives::Verify v = natives::verify_selfid(sec->addr, sum.text_lo, sum.text_hi, bc::kCheckNativeHash, &id);
            if (v != natives::Verify::ok) {
                ok = false;
                appendf(sum.required_detail, sizeof sum.required_detail, "SET_ENTITY_COORDS self-id: %s; ", natives::verify_str(v));
            }
        }
    }
    sum.required_ok = ok;
    return ok;
}

// G-120: what the runtime needs to build script String / text objects (script_objects.hpp), from the anchors.
// String: both records read from the opcode 52 handler and equal to the two data anchors. Text: the accessor reads
// +0x18 and calls the dispatcher, whose body is the virtual +0x18 tail call. Writes a one-line report to `why`.
struct ObjectSetup { const void* type = nullptr; const void* elem = nullptr; bool text_ok = false; };
ObjectSetup derive_objects(const std::vector<AnchorResult>& v, const std::uint8_t* lo, const std::uint8_t* hi,
                           const std::uint8_t* base, char* why, std::size_t cap) noexcept {
    auto get = [&](const char* n) -> const std::uint8_t* {
        const AnchorResult* r = find_result(v, n);
        return r && r->count == 1 ? r->addr : nullptr;
    };
    ObjectSetup o;
    why[0] = 0;
    const std::uint8_t* op = get("script.string.literal_op");
    const void* t = nullptr;
    const void* e = nullptr;
    if (!op) {
        appendf(why, cap, "String: script.string.literal_op not resolved");
    } else if (!objects::literal_op_records(op, lo, hi, &t, &e)) {
        appendf(why, cap, "String: opcode 52 handler bytes differ");
    } else if (t != get("script.string.type_record") || e != get("script.string.literal_elem_record")) {
        appendf(why, cap, "String: records from opcode 52 disagree with the data anchors");
    } else {
        o.type = t;
        o.elem = e;
        appendf(why, cap, "String: type record rva 0x%llx, element record rva 0x%llx",
                static_cast<long long>(static_cast<const std::uint8_t*>(t) - base),
                static_cast<long long>(static_cast<const std::uint8_t*>(e) - base));
    }
    const std::uint8_t* tg = get("script.text.get");
    const std::uint8_t* ng = get("script.text.native_get");
    o.text_ok = tg && ng && objects::text_path_ok(tg, ng, lo, hi);
    appendf(why, cap, "; text: %s", o.text_ok ? "accessor and dispatcher check out"
                                              : !tg || !ng ? "script.text.get / native_get not resolved"
                                                           : "accessor or dispatcher bytes differ");
    return o;
}

vfs::Anchors vfs_anchors(const std::vector<AnchorResult>& v) noexcept {
    auto get = [&](const char* n) -> const std::uint8_t* {
        const AnchorResult* r = find_result(v, n);
        return r && r->count == 1 ? r->addr : nullptr;
    };
    vfs::Anchors a;
    a.mount_global = get("fs.mount.mount_global");
    a.rel_init = get("fs.device.relative.init");
    a.rel_mount_as = get("fs.device.relative.mount_as");
    a.rel_vtable = get("fs.device.relative.vtable");
    if (const AnchorResult* r = find_result(v, "fs.device.relative.vtable"); r && r->count == 1) a.rel_vtable_site = r->site;
    a.base_ctor = get("fs.device.base.ctor");
    a.mount_table = get("fs.mount.table");
    a.vt_base = get("fs.device.base.vtable");
    a.vt_local = get("fs.device.local.vtable");
    a.vt_packfile = get("fs.device.packfile.vtable");
    a.vt_memory = get("fs.device.memory.vtable");
    a.vt_growbuffer = get("fs.device.growbuffer.vtable");
    a.vt_count = get("fs.device.count.vtable");
    a.vt_dstorage = get("fs.device.dstorage.vtable");
    a.vt_rawstreamer = get("fs.device.rawstreamer.vtable");
    return a;
}

// G-119: MetaDataStore::Load and what the override detour needs (ui_content.hpp).
ui_content::Anchors ui_content_anchors(const std::vector<AnchorResult>& v) noexcept {
    auto get = [&](const char* n) -> const std::uint8_t* {
        const AnchorResult* r = find_result(v, n);
        return r && r->count == 1 ? r->addr : nullptr;
    };
    ui_content::Anchors a;
    a.load = get("streaming.metadata.load");
    a.vtable = get("streaming.metadata.vtable");
    a.store = get("streaming.metadata.store");
    a.find_slot = get("streaming.metadata.find_slot");
    a.is_resource = get("streaming.info.is_resource");
    a.resource_bits = get("streaming.info.resource_bits");
    a.load_object_memory = get("parser.load_object_memory");
    return a;
}

// G-140: TxdStore Load, its FindSlot and the loose-file registration (assets.hpp).
assets::Anchors assets_anchors(const std::vector<AnchorResult>& v) noexcept {
    auto get = [&](const char* n) -> const std::uint8_t* {
        const AnchorResult* r = find_result(v, n);
        return r && r->count == 1 ? r->addr : nullptr;
    };
    assets::Anchors a;
    a.load = get("streaming.txd.load");
    a.vtable = get("streaming.txd.vtable");
    a.store = get("streaming.store.txd");
    a.find_slot = get("streaming.txd.find_slot");
    a.resource_ctor = get("resource.ctor");
    a.placement = get("resource.pgbase.placement_ctor");
    a.fixup = get("resource.fixup.pointer");
    a.register_by_path = get("streaming.register_file_by_path");
    a.rawstreamer = get("fs.rawstreamer.instance");
    return a;
}

// G-141: ScriptStore Load, its FindSlot, the program placement and the loose-file registration (assets.hpp).
assets::ScriptAnchors script_anchors(const std::vector<AnchorResult>& v) noexcept {
    auto get = [&](const char* n) -> const std::uint8_t* {
        const AnchorResult* r = find_result(v, n);
        return r && r->count == 1 ? r->addr : nullptr;
    };
    assets::ScriptAnchors a;
    a.load = get("script.store.load");
    a.vtable = get("script.store.vtable");
    a.store = get("streaming.store.script");
    a.find_slot = get("script.store.find_slot");
    a.resource_ctor = get("resource.ctor");
    a.place = get("script.program.place");
    a.register_by_path = get("streaming.register_file_by_path");
    a.rawstreamer = get("fs.rawstreamer.instance");
    return a;
}

// The draw layer: texture factory, the script draw list's sprite worker and the native lock (draw.hpp).
draw::Anchors draw_anchors(const std::vector<AnchorResult>& v) noexcept {
    auto get = [&](const char* n) -> const std::uint8_t* {
        const AnchorResult* r = find_result(v, n);
        return r && r->count == 1 ? r->addr : nullptr;
    };
    draw::Anchors a;
    a.texture_create = get("gfx.texture.create");
    a.texture_release = get("gfx.texture.release");
    a.queue_sprite = get("script.draw.queue_sprite");
    a.native_lock = get("script.native.lock");
    a.lock_fn = get("script.native.lock_fn");
    a.unlock_fn = get("script.native.unlock_fn");
    a.screen_resolution = get("gfx.screen.resolution");
    return a;
}

// The mods folder the overrides are read from: [ui] content_root, else [vfs] root, else <runtime folder>/mods.
void ui_content_root(wchar_t* out, std::size_t cap) noexcept {
    if (g_cfg.ui_content_root[0]) { std::swprintf(out, cap, L"%ls", g_cfg.ui_content_root); return; }
    if (g_cfg.vfs_root[0] && MultiByteToWideChar(CP_ACP, 0, g_cfg.vfs_root, -1, out, static_cast<int>(cap)) > 0) return;
    std::swprintf(out, cap, L"%ls\\mods", g_dir);
}

// ------------------------------------------------------------------ TLS publish
enum class TlsMode : int { unavailable = 0, native_gs = 1, host_thunk = 2 };
TlsMode g_tls_mode = TlsMode::unavailable;
using TlsThunk = void** (*)();
TlsThunk g_tls_thunk = nullptr;

void classify_tls_site(const std::uint8_t* run) noexcept {
    g_tls_mode = TlsMode::unavailable;
    const std::uint8_t* site = run + bc::kRunTlsSiteOff;
    if (!identity::readable_range(site, 9 + sizeof bc::kRunTlsSiteTail)) { G6LOG_W("TLS site unreadable"); return; }
    G6LOG_I("TLS site Run+0x%x: %02X %02X %02X %02X %02X %02X %02X %02X %02X", bc::kRunTlsSiteOff, site[0], site[1], site[2],
            site[3], site[4], site[5], site[6], site[7], site[8]);
    if (std::memcmp(site + 9, bc::kRunTlsSiteTail, sizeof bc::kRunTlsSiteTail) != 0) {
        G6LOG_W("TLS site tail differs from 1.0.2.1 (mov r14,[rax]; mov r12,[r14+0x1478]; mov [r14+0x1478],rsi): ticks disabled");
        return;
    }
    if (std::memcmp(site, bc::kRunTlsSiteGs, 9) == 0) {
        g_tls_mode = TlsMode::native_gs;
        G6LOG_I("TLS access: console-faithful gs:[0x58] load");
        return;
    }
    if (site[0] == 0xE8) {
        std::int32_t rel;
        std::memcpy(&rel, site + 1, 4);
        const std::uint8_t* thunk = site + 5 + rel;
        MEMORY_BASIC_INFORMATION mbi{};
        const bool exec = VirtualQuery(thunk, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
                          ((mbi.Protect & 0xFF) == PAGE_EXECUTE_READ || (mbi.Protect & 0xFF) == PAGE_EXECUTE ||
                           (mbi.Protect & 0xFF) == PAGE_EXECUTE_READWRITE);
        const bool in_image = thunk >= g_base && thunk < g_base + g_size;
        if (!exec || in_image) {
            G6LOG_W("TLS site calls %p (exec=%d in_image=%d): not a host TLS thunk, ticks disabled", thunk, exec, in_image);
            return;
        }
        g_tls_thunk = reinterpret_cast<TlsThunk>(const_cast<std::uint8_t*>(thunk));
        g_tls_mode = TlsMode::host_thunk;
        G6LOG_I("TLS access: host thunk %p (replaces mov rax,gs:[0x58]; research/03 §2.1) [unverified live]", thunk);
        return;
    }
    G6LOG_W("TLS site has an unknown form: ticks disabled");
}

// Address of this thread's active-exec-context TLS slot, or null.
void** tls_active_ctx_slot() noexcept {
    void** arr = nullptr;
    if (g_tls_mode == TlsMode::native_gs) arr = reinterpret_cast<void**>(__readgsqword(0x58));
    else if (g_tls_mode == TlsMode::host_thunk) arr = g_tls_thunk();
    else return nullptr;
    if (!arr) return nullptr;
    std::uint8_t* block = static_cast<std::uint8_t*>(arr[0]);   // the game reads [rax] (its _tls_index is 0)
    if (!block) return nullptr;
    static std::uint8_t* s_checked = nullptr;   // only the bound script thread gets here
    if (s_checked != block) {
        if (!identity::readable_range(block, bc::kTlsBlockSize)) return nullptr;
        s_checked = block;
    }
    return reinterpret_cast<void**>(block + bc::kTlsActiveExecCtx);
}

// ------------------------------------------------------------------ single-player guard
// design §7: attestation + own-process TCP check (guard.cpp). No native is called for it.
enum class Session : int { unknown = 0, single_player = 1, online = 2 };
std::atomic<int> g_session{ static_cast<int>(Session::unknown) };
std::atomic<DWORD> g_tick_tid{ 0 };   // OS thread currently inside our tick window
guard::Gate g_gate;

void set_session(Session s, const char* why) noexcept {
    const int old = g_session.exchange(static_cast<int>(s));
    if (old != static_cast<int>(s))
        G6LOG_I("guard -> %s (%s)", s == Session::single_player ? "OPEN (offline attested, no remote connection)" :
                s == Session::online ? "CLOSED" : "closed", why);
}

// Called each tick on the script thread, and by the native/overlay paths before they act.
bool guard_open() noexcept {
    const std::uint64_t now = GetTickCount64();
    if (g_gate.open(now)) { set_session(Session::single_player, "both checks pass"); return true; }
    set_session(g_gate.tripped() ? Session::online : Session::unknown, g_gate.why(now));
    return false;
}
void guard_evaluate() noexcept { (void)guard_open(); }

// ------------------------------------------------------------------ game clock
// game_time_ms = clock::Mixer output: the game timer block once validated, the system timer before
// that and as the fallback. Updated from the Run hook (every tick, and every >= 50 ms in observe).
std::atomic<std::uint64_t> g_game_ms{ 0 };
LARGE_INTEGER g_qpf{};
const volatile std::uint32_t* g_clock_ptr = nullptr;   // game ms (block +0), null = system timer only
clock::Mixer g_mixer;
std::atomic<bool> g_clock_busy{ false };
ULONGLONG g_last_clock_sample = 0;

std::uint64_t wall_ms() noexcept {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return g_qpf.QuadPart ? static_cast<std::uint64_t>(now.QuadPart / g_qpf.QuadPart * 1000 +
                                                       (now.QuadPart % g_qpf.QuadPart) * 1000 / g_qpf.QuadPart)
                          : GetTickCount64();
}

const char* clock_state_str() noexcept {
    switch (g_mixer.state()) {
    case clock::Mixer::State::trusted: return "game timer";
    case clock::Mixer::State::candidate: return "system timer (game timer being validated)";
    default: return "system timer";
    }
}

void clock_update() noexcept {
    if (g_clock_busy.exchange(true, std::memory_order_acquire)) return;   // another thread is sampling
    const bool has = g_clock_ptr != nullptr;
    const std::uint32_t v = has ? *g_clock_ptr : 0;
    const clock::Mixer::Event ev = g_mixer.feed(has, v, wall_ms());
    g_game_ms.store(g_mixer.now());
    switch (ev) {
    case clock::Mixer::Event::trusted:
        G6LOG_I("game clock: validated (%u consecutive plausible samples, game timer %u ms); game_time_ms now follows the game timer",
                clock::Mixer::kNeedGood, v);
        break;
    case clock::Mixer::Event::anomaly:
        if (g_mixer.anomalies() <= 4)
            G6LOG_W("game clock: %s (sample %u ms); %u of %u anomalies", g_mixer.last_reason(), v, g_mixer.anomalies(), clock::Mixer::kMaxAnomalies);
        break;
    case clock::Mixer::Event::rejected:
        G6LOG_W("game clock: %s; game_time_ms falls back to the system timer for this session", g_mixer.last_reason());
        break;
    default: break;
    }
    g_clock_busy.store(false, std::memory_order_release);
}

// GET_GAME_TIMER / GET_FRAME_COUNT / GET_FRAME_TIME handler bodies -> one data block (build_consts.hpp).
// Returns the block or null, with the reason in `why`.
const std::uint8_t* resolve_clock(const std::uint8_t* base, std::size_t size, const std::uint8_t* lo, const std::uint8_t* hi, bool live,
                                  char* why, std::size_t cap) noexcept {
    struct Want { std::uint64_t hash; clock::LoadKind kind; std::uint32_t off; const char* name; };
    const Want want[3] = {
        { bc::kNativeGetGameTimer, clock::LoadKind::mov_eax_rip32, 0, "GET_GAME_TIMER" },
        { bc::kNativeGetFrameCount, clock::LoadKind::mov_eax_rip32, bc::kClockFrameCountOff, "GET_FRAME_COUNT" },
        { bc::kNativeGetFrameTime, clock::LoadKind::vmovss_xmm0_rip, bc::kClockTimeStepOff, "GET_FRAME_TIME" },
    };
    const std::uint8_t* block = nullptr;
    why[0] = 0;
    for (const Want& w : want) {
        const std::ptrdiff_t i = natives::find(w.hash);
        if (i < 0) { std::snprintf(why, cap, "%s 0x%016llX not in the manifest", w.name, static_cast<unsigned long long>(w.hash)); return nullptr; }
        const std::uint8_t* fn = base + natives::rva_at(static_cast<std::size_t>(i));
        std::uint64_t id = 0;
        const natives::Verify sv = natives::verify_selfid(fn, lo, hi, w.hash, &id);
        if (sv != natives::Verify::ok) { std::snprintf(why, cap, "%s handler self-id: %s", w.name, natives::verify_str(sv)); return nullptr; }
        const clock::LoadSite ls = clock::find_handler_load(fn, lo, hi, w.kind);
        if (!ls.target) { std::snprintf(why, cap, "%s handler rva 0x%llx: %s", w.name, static_cast<long long>(fn - base), ls.why); return nullptr; }
        if (!block) block = ls.target - w.off;
        if (ls.target != block + w.off) {
            std::snprintf(why, cap, "%s reads rva 0x%llx, expected block+0x%x = rva 0x%llx", w.name, static_cast<long long>(ls.target - base),
                          w.off, static_cast<long long>(block + w.off - base));
            return nullptr;
        }
        appendf(why, cap, "%s rva 0x%llx -> %s0x%llx; ", w.name, static_cast<long long>(fn - base), ls.core ? "core " : "inline ",
                static_cast<long long>((ls.core ? ls.core : ls.insn) - base));
    }
    char sec[16] = {};
    const char* bad = clock::check_block(base, size, block, bc::kClockBlockLen, live, sec, sizeof sec);
    if (bad) { std::snprintf(why, cap, "clock block rva 0x%llx: %s", static_cast<long long>(block - base), bad); return nullptr; }
    appendf(why, cap, "block rva 0x%llx in %s (writable, not executable)", static_cast<long long>(block - base), sec);
    return block;
}

// ------------------------------------------------------------------ hook
hook::InlineHook g_run_hook;
using RunFn = std::uint64_t (*)(void*, void*, std::uint64_t, void*, void*, std::uint64_t);
RunFn g_orig_run = nullptr;
std::atomic<bool> g_hook_active{ false };
std::atomic<bool> g_ticks_enabled{ false };
std::atomic<std::uint32_t> g_hook_faults{ 0 };

struct SeenThread { std::uint32_t id, name; };
SeenThread g_seen[256];
std::uint32_t g_nseen = 0;
// Distinct scrThread name hashes (thread+0x2b8) and the states (thread+0x344, bit per value < 32) seen with each.
struct SeenName { std::uint32_t name, states, other_states; };
SeenName g_names[512];
std::uint32_t g_nnames = 0, g_name_logs = 0;
SRWLOCK g_seen_lock = SRWLOCK_INIT;
std::atomic<std::uint64_t> g_run_calls{ 0 };
ULONGLONG g_last_stats = 0;
bind::Binder g_binder;
ULONGLONG g_last_tick_ms = 0;

void note_name(std::uint32_t id, std::uint32_t name, std::uint32_t state) noexcept {
    SeenName* e = nullptr;
    for (std::uint32_t i = 0; i < g_nnames; ++i) if (g_names[i].name == name) { e = &g_names[i]; break; }
    const std::uint32_t bit = state < 32 ? (1u << state) : 0u;
    if (!e) {
        if (g_nnames >= 512) return;
        e = &g_names[g_nnames++];
        *e = { name, bit, bit ? 0u : 1u };
        if (g_name_logs++ < 2000)
            G6LOG_I("script name hash first seen: 0x%08X state=%u (thread id=%u); distinct names so far: %u", name, state, id, g_nnames);
        return;
    }
    if (bit ? !(e->states & bit) : !e->other_states) {
        if (bit) e->states |= bit; else e->other_states = 1;
        if (g_name_logs++ < 2000) G6LOG_I("script name hash 0x%08X: new state %u (thread id=%u)", name, state, id);
    }
}

void observe(std::uint32_t id, std::uint32_t name, std::uint32_t state, void* ctx, void* thread) noexcept {
    g_run_calls.fetch_add(1, std::memory_order_relaxed);
    if (!TryAcquireSRWLockExclusive(&g_seen_lock)) return;
    bool seen = false;
    for (std::uint32_t i = 0; i < g_nseen; ++i) if (g_seen[i].id == id) { seen = true; break; }
    if (!seen && g_nseen < 256) {
        g_seen[g_nseen++] = { id, name };
        G6LOG_I("script thread first seen: id=%u name_hash=0x%08X state=%u thread=%p ctx=%p", id, name, state, thread, ctx);
    }
    note_name(id, name, state);
    const ULONGLONG now = GetTickCount64();
    if (now - g_last_stats >= 10000) {
        G6LOG_I("Run calls so far: %llu; distinct script threads: %u, names: %u; bind=%s bound thread id: %u; game_time_ms=%llu "
                "(%s; game timer reads %u)", static_cast<unsigned long long>(g_run_calls.load()), g_nseen, g_nnames,
                bind_str(g_cfg.bind), g_binder.bound_id(), static_cast<unsigned long long>(g_game_ms.load()), clock_state_str(),
                g_clock_ptr ? *g_clock_ptr : 0u);
        g_last_stats = now;
    }
    ReleaseSRWLockExclusive(&g_seen_lock);
}

void log_bind_events(const bind::Decision& d) noexcept {
    for (std::uint32_t i = 0; i < d.nev; ++i) {
        const bind::Event& e = d.ev[i];
        if (e.kind == bind::Event::bound)
            G6LOG_I("binding plugin scripts to script thread id=%u name_hash=0x%08X state=%u (bind=%s, generation %u: %s, "
                    "%llu ms continuous, %llu alive Run calls)", e.id, e.name, e.state, bind_str(g_cfg.bind), e.generation,
                    e.why, static_cast<unsigned long long>(e.presence_ms), static_cast<unsigned long long>(e.runs));
        else if (e.kind == bind::Event::unbound)
            G6LOG_I("unbinding plugin scripts from script thread id=%u name_hash=0x%08X state=%u (generation %u): %s",
                    e.id, e.name, e.state, e.generation, e.why);
        else if (e.kind == bind::Event::gone)
            G6LOG_D("script thread gone: id=%u name_hash=0x%08X last state=%u, seen for %llu ms, %llu Run calls",
                    e.id, e.name, e.state, static_cast<unsigned long long>(e.presence_ms), static_cast<unsigned long long>(e.runs));
    }
}

// The fields the runtime reads from a scrThread (build_consts.hpp). The state is one byte (G-093).
struct ThreadFields { std::uint32_t name, id; std::uint8_t state; };
ThreadFields read_thread_fields(const std::uint8_t* thread) noexcept {
    ThreadFields f{};
    std::memcpy(&f.name, thread + bc::kThreadNameHash, sizeof f.name);
    std::memcpy(&f.state, thread + bc::kThreadState, sizeof f.state);
    std::memcpy(&f.id, thread + bc::kThreadId, sizeof f.id);
    return f;
}

void** g_pending_slot = nullptr;
void* g_pending_prev = nullptr;

void after_run(void* ctx) {
    const DWORD tid = GetCurrentThreadId();
    if (g_tick_tid.load(std::memory_order_relaxed) == tid) return;   // Run re-entered from our own tick
    std::uint8_t* thread = *reinterpret_cast<std::uint8_t**>(static_cast<std::uint8_t*>(ctx) + bc::kCtxThread);
    if (!thread) return;
    const ThreadFields tf = read_thread_fields(thread);
    const std::uint32_t name = tf.name, id = tf.id, state = tf.state;
    observe(id, name, state, ctx, thread);
    const bind::Decision bd = g_binder.on_run(id, name, tf.state, GetTickCount64());
    if (bd.nev) log_bind_events(bd);
    vfs::dump_once("first Run call");   // read-only; scripts run, so the game's own mounts exist
    const ULONGLONG now = GetTickCount64();
    if (now - g_last_clock_sample >= 50) {
        g_last_clock_sample = now;
        clock_update();                  // observe mode validates the game clock too
    }
    if (g_cfg.mode != Mode::full || !g_ticks_enabled.load(std::memory_order_relaxed)) return;
    if (!bd.tick) return;   // only the bound thread, in state 2 or 3 (binder.hpp)
    if (g_cfg.min_tick_interval_ms && now - g_last_tick_ms < g_cfg.min_tick_interval_ms) return;
    g_last_tick_ms = now;
    void** slot = tls_active_ctx_slot();
    if (!slot) {
        g_ticks_enabled.store(false);
        G6LOG_E("TLS active-context slot unavailable on the script thread; plugin ticks disabled");
        return;
    }
    DWORD idle = 0;
    if (!g_tick_tid.compare_exchange_strong(idle, tid)) return;   // another OS thread is ticking
    if (g_binder.generation() != bd.generation || g_binder.bound_id() != id) {   // rebound since the decision
        g_tick_tid.store(0);
        return;
    }
    clock_update();
    g_pending_prev = *slot;
    g_pending_slot = slot;
    *slot = ctx;                       // natives see this script's exec context, as inside Run
    guard_evaluate();
    vfs::process_pending(guard_open());
    if (g_as_add_pending.load(std::memory_order_acquire) && guard_open()) {   // G-140 add-new: once, on the script thread
        g_as_add_pending.store(false);
        char rep[400];
        const unsigned n = assets::register_new(g_as_eng, g_as_folders, g_cfg.vfs.path_map, rep, sizeof rep);
        if (n) G6LOG_I("assets: %s", rep);
        else G6LOG_W("assets: add-new: %s", rep);
    }
    if (g_sc_add_pending.load(std::memory_order_acquire) && guard_open()) {   // G-141 new programs: once, on the script thread
        g_sc_add_pending.store(false);
        char rep[400];
        const unsigned n = assets::register_new_scripts(g_sc_eng, g_as_folders, g_cfg.vfs.path_map, rep, sizeof rep);
        if (n) G6LOG_I("assets: scripts: %s", rep);
        else G6LOG_W("assets: scripts add-new: %s", rep);
    }
    input::tick_begin(g_game_ms.load());   // the frame's one input snapshot, before any plugin script
    draw::tick_begin();                    // a new draw frame: budget reset, unused images released
    sched::tick_all(g_game_ms.load());
    drivetrain::tick();                    // frees lapsed target slots (nothing while the drivetrain is off)
    input::tick_end();                     // claims and injection to the host page, claim fallback disables
    *slot = g_pending_prev;
    g_pending_slot = nullptr;
    g_tick_tid.store(0);
}

void after_run_seh(void* ctx) noexcept {
    __try {
        after_run(ctx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_tick_tid.load() == GetCurrentThreadId()) {
            if (g_pending_slot) { *g_pending_slot = g_pending_prev; g_pending_slot = nullptr; }
            g_tick_tid.store(0);
        }
        g_ticks_enabled.store(false);
        g_hook_active.store(false);    // the detour stays installed as a pure pass-through
        if (g_hook_faults.fetch_add(1) == 0)
            log::write(log::Level::error, "runtime", "exception 0x%08lX in the Run hook; hook now pass-through only", GetExceptionCode());
    }
}

std::uint64_t detour_run(void* ctx, void* entry, std::uint64_t argc, void* args, void* ret, std::uint64_t retc) {
    const std::uint64_t r = g_orig_run(ctx, entry, argc, args, ret, retc);
    if (ctx && g_hook_active.load(std::memory_order_acquire)) after_run_seh(ctx);
    return r;
}

// ------------------------------------------------------------------ plugins
struct Plugin {
    HMODULE mod = nullptr;
    char name[64] = {};
    g6_plugin_unload_fn unload = nullptr;
    g6_plugin_stop_fn stop = nullptr;   // optional export (API 0.2): the stop event
    bool loaded = false;
    bool stop_called = false;
};
Plugin g_plugins[32];
std::size_t g_nplugins = 0;
void* g_loading_plugin = nullptr;
const g6_host_api* host_api() noexcept;
void ui_unregister_owner(void* owner) noexcept;   // UI overlay section below

template <class Fn> Fn proc(HMODULE mod, const char* name) noexcept {
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(mod, name)));
}

// Loads one plugin DLL (full path). `shown` is the name for the log.
void load_plugin_file(const wchar_t* path, const wchar_t* shown) noexcept {
    if (g_nplugins >= 32) { G6LOG_W("plugin limit (32) reached; %ls not loaded", shown); return; }
    for (std::size_t i = 0; i < g_nplugins; ++i) {   // a package DLL that is also in the plugins folder: once only
        wchar_t have[1400] = {};
        if (GetModuleFileNameW(g_plugins[i].mod, have, 1400) && _wcsicmp(have, path) == 0) return;
    }
    HMODULE mod = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod) { G6LOG_W("plugin %ls: LoadLibrary failed (%lu)", shown, GetLastError()); return; }
    auto query = proc<g6_plugin_query_fn>(mod, "g6_plugin_query");
    auto load = proc<g6_plugin_load_fn>(mod, "g6_plugin_load");
    auto unload = proc<g6_plugin_unload_fn>(mod, "g6_plugin_unload");
    const g6_plugin_info* info = query ? query() : nullptr;
    if (!load || !info || info->size < sizeof(g6_plugin_info) || info->api_major != G6_API_VERSION_MAJOR) {
        G6LOG_W("plugin %ls: missing exports or API %u.x (runtime %u.%u); not loaded", shown,
                info ? info->api_major : 0xFFFFu, G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR);
        FreeLibrary(mod);
        return;
    }
    Plugin& p = g_plugins[g_nplugins++];
    p.mod = mod;
    std::snprintf(p.name, sizeof p.name, "%s", info->name ? info->name : "?");
    p.unload = unload;
    p.stop = proc<g6_plugin_stop_fn>(mod, "g6_plugin_stop");
    p.stop_called = false;
    g_loading_plugin = &p;
    const g6_status st = load(host_api());
    g_loading_plugin = nullptr;
    if (st != G6_OK) {
        sched::unregister_owner(&p);
        ui_unregister_owner(&p);
        input::unregister_owner(&p);
        draw::unregister_owner(&p);
        g6settings::unregister_owner(&p);
        G6LOG_W("plugin '%s' (%ls) g6_plugin_load returned %d; its scripts were removed, module left loaded", p.name,
                shown, static_cast<int>(st));
        return;
    }
    p.loaded = true;
    G6LOG_I("plugin '%s' %s loaded from %ls", p.name, info->version ? info->version : "", shown);
    g6_settings own = nullptr;   // list the plugin's package for menus even before the plugin opens it
    const g6_status sst = g6settings::table()->open_self(reinterpret_cast<const void*>(mod), &own);
    if (sst != G6_OK && sst != G6_E_NOT_FOUND)
        G6LOG_W("plugin '%s': its settings did not open (%d); see the settings lines above", p.name, static_cast<int>(sst));
}

// The DLLs of the plugins folder first, then the "plugin" components of each packages/<mod>/mod.json (sdk/docs/mod_package.md).
void load_plugins() noexcept {
    wchar_t pat[1100];
    std::swprintf(pat, 1100, L"%ls\\plugins\\*.dll", g_dir);
    WIN32_FIND_DATAW fd{};
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) {
        G6LOG_I("no plugins in %ls\\plugins", g_dir);
    } else {
        do {
            wchar_t path[1400];
            std::swprintf(path, 1400, L"%ls\\plugins\\%ls", g_dir, fd.cFileName);
            load_plugin_file(path, fd.cFileName);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    try {
        const std::vector<std::wstring> pk = g6settings::package_plugins(g_dir, G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR);
        const std::size_t skip = std::wcslen(g_dir) + 1;
        for (const std::wstring& path : pk) load_plugin_file(path.c_str(), path.size() > skip ? path.c_str() + skip : path.c_str());
        if (!pk.empty()) G6LOG_I("packages: %zu plugin component(s) found in %ls\\packages", pk.size(), g_dir);
    } catch (...) {
        G6LOG_W("packages: listing the package plugins failed; none loaded");
    }
}

// ------------------------------------------------------------------ UI overlay (g6ui.dll)
// Loaded only with [ui] overlay=1 and mode=full, from the runtime's folder (never from plugins\), and pinned.
// Plugins get g_ui_table: g6ui.dll's g6_ui_api with frame_register replaced, so each registration carries the
// registering plugin (unregistered with it). Without the overlay they get g_ui_stub (G6_E_NOT_IMPLEMENTED).
using UiStartFn = g6_status(G6_CALL*)(const g6ui_config*);
using UiStopFn = void(G6_CALL*)(void);
using UiApiFn = const g6_ui_api*(G6_CALL*)(void);
using UiOwnedFn = g6_status(G6_CALL*)(const g6_ui_frame_desc*, void*, g6_ui_id*);
using UiUnownFn = void(G6_CALL*)(void*);
UiStopFn g_ui_stop = nullptr;
UiOwnedFn g_ui_register_owned = nullptr;
UiUnownFn g_ui_unregister_owner = nullptr;
using UiMenuOpenFn = std::int32_t(G6_CALL*)(void);
std::atomic<UiMenuOpenFn> g_ui_menu_open{ nullptr };   // g6ui_menu_open (older g6ui.dll: absent, never gates)
g6_ui_api g_ui_table{};
std::atomic<bool> g_ui_running{ false };

g6_status G6_CALL stub_frame_register(const g6_ui_frame_desc*, g6_ui_id* out) { if (out) *out = 0; return G6_E_NOT_IMPLEMENTED; }
g6_status G6_CALL stub_frame_unregister(g6_ui_id) { return G6_E_INVALID_ARG; }
g6_status G6_CALL stub_imgui_info(g6_ui_imgui_info*) { return G6_E_NOT_IMPLEMENTED; }
std::int32_t G6_CALL stub_begin(const char*, std::int32_t*, std::uint32_t) { return 0; }
void G6_CALL stub_void(void) {}
void G6_CALL stub_pos(float, float, std::uint32_t) {}
void G6_CALL stub_text(const char*) {}
void G6_CALL stub_text_colored(float, float, float, float, const char*) {}
std::int32_t G6_CALL stub_label(const char*) { return 0; }
std::int32_t G6_CALL stub_checkbox(const char*, std::int32_t*) { return 0; }
std::int32_t G6_CALL stub_slider_int(const char*, std::int32_t*, std::int32_t, std::int32_t) { return 0; }
std::int32_t G6_CALL stub_slider_float(const char*, float*, float, float, const char*) { return 0; }
std::int32_t G6_CALL stub_input_text(const char*, char*, std::size_t) { return 0; }
std::int32_t G6_CALL stub_combo(const char*, std::int32_t*, const char* const*, std::int32_t) { return 0; }
std::int32_t G6_CALL stub_color(const char*, float*, std::uint32_t) { return 0; }
void G6_CALL stub_plot(const char*, const float*, std::int32_t, const char*, float, float, float, float) {}
const g6_ui_draw_api* G6_CALL stub_draw(void) { return nullptr; }   // no overlay: no drawing (g6_ui_draw_get -> NULL)
const g6_ui_api g_ui_stub = {
    sizeof(g6_ui_api), G6_UI_ABI_MAJOR, G6_UI_ABI_MINOR,
    stub_frame_register, stub_frame_unregister, stub_imgui_info,
    stub_begin, stub_void, stub_pos, stub_pos, stub_text, stub_text_colored, stub_label, stub_checkbox,
    stub_slider_int, stub_slider_float, stub_input_text, stub_combo, stub_void, stub_void,
    stub_label, stub_void, stub_label, stub_void, stub_label, stub_void, stub_color, stub_plot,
    stub_draw,
};

g6_status G6_CALL ui_frame_register(const g6_ui_frame_desc* desc, g6_ui_id* out) {
    void* owner = sched::current_owner();
    if (!owner) owner = g_loading_plugin;
    return g_ui_register_owned(desc, owner, out);
}

void ui_unregister_owner(void* owner) noexcept {
    if (g_ui_running.load() && g_ui_unregister_owner) g_ui_unregister_owner(owner);
}

void ui_log(int level, const char* message) {
    log::write(static_cast<log::Level>(level < 0 ? 0 : level > 3 ? 3 : level), "ui", "%s", message ? message : "");
}
// Mods' frame callbacks run only while the single-player guard is open (the overlay itself still draws).
int ui_gate(char* why, std::size_t cap) {
    if (guard_open()) return 1;
    std::snprintf(why, cap, "%s", g_gate.why(GetTickCount64()));
    return 0;
}

void load_ui() noexcept {
    wchar_t path[1100];
    std::swprintf(path, 1100, L"%ls\\g6ui.dll", g_dir);
    HMODULE mod = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod) { G6LOG_E("ui: [ui] overlay=1 but %ls did not load (%lu); no overlay", path, GetLastError()); return; }
    auto start = reinterpret_cast<UiStartFn>(reinterpret_cast<void*>(GetProcAddress(mod, "g6ui_start")));
    auto stop = reinterpret_cast<UiStopFn>(reinterpret_cast<void*>(GetProcAddress(mod, "g6ui_stop")));
    auto api = reinterpret_cast<UiApiFn>(reinterpret_cast<void*>(GetProcAddress(mod, "g6ui_api")));
    auto owned = reinterpret_cast<UiOwnedFn>(reinterpret_cast<void*>(GetProcAddress(mod, "g6ui_frame_register_owned")));
    auto unown = reinterpret_cast<UiUnownFn>(reinterpret_cast<void*>(GetProcAddress(mod, "g6ui_unregister_owner")));
    const g6_ui_api* t = api ? api() : nullptr;
    if (!start || !stop || !owned || !unown || !t || t->size < G6_UI_API_SIZE_1_0 || t->abi_major != G6_UI_ABI_MAJOR) {
        G6LOG_E("ui: %ls lacks the g6ui exports or has UI ABI %u (runtime %u); no overlay", path, t ? t->abi_major : 0u,
                static_cast<unsigned>(G6_UI_ABI_MAJOR));
        return;   // left loaded: it pins itself
    }
    g6ui_config c{};
    c.size = sizeof c;
    c.toggle_vk = g_cfg.ui_toggle_vk;
    c.queue_source = g_cfg.ui_queue;
    c.log = ui_log;
    c.gate = ui_gate;
    c.test_fail_hook = -1;
    const g6_status st = start(&c);
    if (st != G6_OK) {
        G6LOG_E("ui: overlay not started (%d); see the ui lines above. Plugins get G6_E_NOT_IMPLEMENTED from frame_register",
                static_cast<int>(st));
        return;
    }
    // A g6ui.dll of UI ABI 1.0 has a shorter table: copy what it has; plugins then get no drawing table.
    g_ui_table = g6_ui_api{};
    std::memcpy(&g_ui_table, t, t->size < sizeof(g6_ui_api) ? t->size : sizeof(g6_ui_api));
    g_ui_table.size = t->size < sizeof(g6_ui_api) ? static_cast<std::uint32_t>(G6_UI_API_SIZE_1_0) : static_cast<std::uint32_t>(sizeof(g6_ui_api));
    g_ui_table.frame_register = ui_frame_register;
    g_ui_register_owned = owned;
    g_ui_unregister_owner = unown;
    g_ui_stop = stop;
    g_ui_menu_open.store(reinterpret_cast<UiMenuOpenFn>(reinterpret_cast<void*>(GetProcAddress(mod, "g6ui_menu_open"))));
    g_ui_running.store(true);
    G6LOG_I("ui: overlay started (g6ui.dll, Dear ImGui %s, toggle VK 0x%02X, queue=%s); mods' UI runs while the guard is open",
            G6_UI_IMGUI_VERSION, g_cfg.ui_toggle_vk, g_cfg.ui_queue == G6UI_QUEUE_ECL ? "ecl" : "auto");
}

const g6_ui_api* G6_CALL api_ui(void) { return g_ui_running.load() ? &g_ui_table : &g_ui_stub; }

// ------------------------------------------------------------------ host API
std::uint8_t g_handle_tokens[sizeof(m::kNatives) / sizeof(m::kNatives[0])];

g6_native_handle handle_of(std::size_t i) noexcept { return reinterpret_cast<g6_native_handle>(&g_handle_tokens[i]); }
std::ptrdiff_t index_of(g6_native_handle h) noexcept {
    const std::uint8_t* p = reinterpret_cast<const std::uint8_t*>(h);
    if (p < g_handle_tokens || p >= g_handle_tokens + sizeof g_handle_tokens) return -1;
    return p - g_handle_tokens;
}

g6_status G6_CALL api_get_build_info(g6_build_info* out) {
    if (!out || out->size < sizeof(g6_build_info)) return G6_E_INVALID_ARG;
    out->game_version = m::kGameBuild;
    out->platform = "xbox-scarlett-host";
    std::memcpy(out->exe_sha256, g_exe_sha, 32);
    out->natives_known = static_cast<std::uint32_t>(natives::table_size());
    out->natives_verified = natives::verified_count();
    return g_identity_ok.load() ? G6_OK : G6_E_UNSUPPORTED_BUILD;
}

void G6_CALL api_log(g6_log_level level, const char* plugin, const char* message) {
    const int l = static_cast<int>(level);
    log::write(static_cast<log::Level>(l < 0 ? 0 : l > 3 ? 3 : l), plugin ? plugin : "plugin", "%s", message ? message : "");
}

g6_status G6_CALL api_native_resolve(std::uint64_t hash, g6_native_handle* out) {
    if (!out) return G6_E_INVALID_ARG;
    *out = nullptr;
    const std::ptrdiff_t i = natives::find(hash);
    if (i < 0) return G6_E_UNKNOWN_NATIVE;
    const natives::Verify v = natives::state_at(static_cast<std::size_t>(i));
    if (v != natives::Verify::unchecked && v != natives::Verify::ok) return G6_E_UNVERIFIED_NATIVE;
    *out = handle_of(static_cast<std::size_t>(i));
    return G6_OK;
}

std::atomic<std::uint32_t> g_refused_online_logs{ 0 };

g6_status G6_CALL api_native_invoke(g6_native_handle h, g6_native_call* call) {
    if (!h || !call || call->size < G6_NATIVE_CALL_V3_SIZE) return G6_E_INVALID_ARG;
    const std::ptrdiff_t i = index_of(h);
    if (i < 0) return G6_E_INVALID_ARG;
    if (g_tick_tid.load(std::memory_order_relaxed) != GetCurrentThreadId() || !sched::in_script_fiber())
        return G6_E_NOT_ON_SCRIPT_THREAD;
    if (!g_identity_ok.load()) return G6_E_UNSUPPORTED_BUILD;
    if (call->argc > G6_MAX_NATIVE_ARGS) return G6_E_TOO_MANY_ARGS;
    const std::size_t idx = static_cast<std::size_t>(i);
    if (natives::is_network(idx) || !guard_open()) {
        if (g_refused_online_logs.fetch_add(1) < 20)
            G6LOG_W("refused native %s: %s", natives::name_at(idx),
                    natives::is_network(idx) ? "NETWORK native (always refused)" : g_gate.why(GetTickCount64()));
        return G6_E_ONLINE_SESSION;
    }
    return natives::call_handler(idx, call);
}

g6_status G6_CALL api_native_invoke_hash(std::uint64_t hash, g6_native_call* call) {
    g6_native_handle h = nullptr;
    const g6_status s = api_native_resolve(hash, &h);
    return s == G6_OK ? api_native_invoke(h, call) : s;
}

g6_status G6_CALL api_script_register(const g6_script_desc* desc, g6_script_id* out) {
    void* owner = sched::current_owner();
    if (!owner) owner = g_loading_plugin;
    return sched::register_script(desc, owner, out);
}
g6_status G6_CALL api_script_unregister(g6_script_id id) { return sched::unregister_script(id); }
g6_status G6_CALL api_script_wait(std::uint32_t ms) { return sched::wait(ms); }

g6_status G6_CALL api_anchor_address(const char* name, std::uintptr_t* out) {
    if (!name || !out) return G6_E_INVALID_ARG;
    *out = 0;
    if (!g_identity_ok.load()) return G6_E_UNSUPPORTED_BUILD;
    const AnchorResult* r = find_result(g_anchors, name);
    if (!r || r->count != 1 || !r->addr) return G6_E_NO_SUCH_ANCHOR;
    *out = reinterpret_cast<std::uintptr_t>(r->addr);
    return G6_OK;
}

// Queues the overlay (vfs.cpp); the mount itself runs on the script thread. G6_OK = accepted.
g6_status G6_CALL api_vfs_add_overlay(const char* mods_root, std::int32_t priority) {
    if (!g_identity_ok.load()) return G6_E_UNSUPPORTED_BUILD;
    return vfs::request(mods_root, priority);
}

std::uint64_t G6_CALL api_game_time_ms(void) { return g_game_ms.load(); }

const g6_input_api* G6_CALL api_input(void) { return input::api(); }
const g6_draw_api* G6_CALL api_draw(void) { return draw::api(); }

// draw::Config callbacks: the calling plugin, and SET_SCRIPT_GFX_DRAW_ORDER for set_layer (guarded like a plugin call).
void* draw_owner() { void* o = sched::current_owner(); return o ? o : g_loading_plugin; }
constexpr std::uint64_t kSetScriptGfxDrawOrder = 0xCFCC78391C8B3814ull;   // 'i>n', observed
bool draw_set_order(std::int32_t layer) {
    if (!guard_open()) return false;
    const std::ptrdiff_t i = natives::find(kSetScriptGfxDrawOrder);
    if (i < 0) return false;
    g6_native_call c{};
    c.size = sizeof c;
    c.argc = 1;
    c.args[0] = static_cast<std::uint64_t>(static_cast<std::int64_t>(layer));
    return natives::call_handler(static_cast<std::size_t>(i), &c) == G6_OK;
}

// ------------------------------------------------------------------ vehicle state and drivetrain (API 0.6)
// sdk/docs/vehicle.md. The vehicle-state readers (vehicle_state.cpp) are bound right after identity accepted the build;
// the drivetrain module (drivetrain.cpp) resolves its hook sites read-only at init and starts only with
// [drivetrain] enable=1 in mode=full. Its hooks install on the first accepted target; teardown() stops it.
drivetrain::Sites g_dt_sites;
char g_dt_reason[200] = "runtime not initialised: the game build was not accepted, or init has not finished";

void dt_unavailable(const char* fmt, ...) noexcept {
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(g_dt_reason, sizeof g_dt_reason, fmt, ap);
    va_end(ap);
}

// The vehicle's ECS id (+0x9c, build_consts.hpp kEntityEcsId) read under SEH: the generation the drivetrain module keys
// targets by, so a vehicle slot reused at the same address with another id is a new vehicle. Whether the id changes
// on reuse is not established (sdk/docs/vehicle.md, concerns); the module also checks the owner and this id per substep.
__declspec(noinline) void load_u32(std::uint32_t* out, std::uintptr_t src) { *out = *reinterpret_cast<const volatile std::uint32_t*>(src); }
bool guarded_u32(std::uint64_t addr, std::uint32_t& out) noexcept {
    __try {
        load_u32(&out, static_cast<std::uintptr_t>(addr));
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// The drivetrain's vehicle source: the vehicle the player DRIVES (vehicle_state.cpp: in play, driver seat, not an
// aircraft). Script handles are refused: the runtime has no handle -> entity resolver yet.
class PlayerVehicleSource final : public drivetrain::VehicleSource {
public:
    bool player_vehicle(drivetrain::VehicleRef& out) noexcept override {
        vehicle::State s;
        vehicle::read_state(s);
        if (s.seat != vehicle::Seat::driver || s.vehicle == 0) return false;
        std::uint32_t id = 0;
        if (!guarded_u32(s.vehicle + bc::kEntityEcsId, id)) return false;
        out.entity = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(s.vehicle));
        out.generation = id;
        return true;
    }
    bool vehicle(std::int32_t, drivetrain::VehicleRef&) noexcept override { return false; }
};
PlayerVehicleSource g_dt_source;

// Identity accepted the build: bind the readers, verify the drivetrain sites (reads only). Shared by run_init and
// the self-test (t_vehicle_wire).
void vehicle_wire(const std::uint8_t* base, std::size_t size, const std::uint8_t* text_lo, const std::uint8_t* text_hi) noexcept {
    if (vehicle::bind(base, size, m::kGameBuild)) G6LOG_I("vehicle state: readers bound to build %s", m::kGameBuild);
    else G6LOG_W("vehicle state: readers NOT bound (the image does not match build %s); every answer is none (why = unbound)",
                 m::kGameBuild);
    if (drivetrain::resolve_sites(base, size, text_lo, text_hi, g_dt_sites)) {
        G6LOG_I("drivetrain: %s", g_dt_sites.why);
        dt_unavailable("not started");
    } else {
        G6LOG_W("drivetrain: hook sites not verified (%s); the drivetrain stays unavailable", g_dt_sites.why);
        dt_unavailable("hook sites not verified on this image: %s", g_dt_sites.why);
    }
}

// mode=full, before the plugins load: start the module when [drivetrain] enable=1 (no byte is patched until a target).
bool drivetrain_start(bool enable, const drivetrain::Config& cfg) noexcept {
    if (!g_dt_sites.ok) return false;   // the reason was set by vehicle_wire
    if (!enable) {
        dt_unavailable("disabled: [drivetrain] enable=0 in gta6mod_runtime.ini (the default until live check 1, "
                       "sdk/docs/drivetrain_abi.md)");
        G6LOG_I("drivetrain: [drivetrain] enable=0 (the default): reads and targets are unavailable");
        return false;
    }
    char rep[300] = {};
    if (!drivetrain::start(g_dt_sites, &g_dt_source, cfg, rep, sizeof rep)) {
        dt_unavailable("start refused: %s", rep);
        G6LOG_E("drivetrain: start refused: %s", rep);
        return false;
    }
    G6LOG_I("drivetrain: %s", rep);
    return true;
}

// teardown(): drop every target, restore the originals, remove the patches; then unbind the readers.
void vehicle_unwire(const char* why) noexcept {
    if (drivetrain::running()) {
        drivetrain::stop(why);
        dt_unavailable("stopped (%s)", why);
    }
    vehicle::unbind();
}

std::int32_t G6_CALL vs_in_play(void) { return vehicle::in_play() ? 1 : 0; }
std::int32_t G6_CALL vs_seat(void) { return static_cast<std::int32_t>(vehicle::seat()); }
std::uint64_t G6_CALL vs_player_vehicle(void) { return vehicle::player_vehicle(); }
std::int32_t G6_CALL vs_is_aircraft(std::uint64_t v) { return vehicle::vehicle_is_aircraft(v) ? 1 : 0; }
std::int32_t G6_CALL vs_cinematic(void) { return vehicle::cinematic_camera_active() ? 1 : 0; }
g6_status G6_CALL vs_read(g6_vehicle_state* out) {
    if (!out || out->size < sizeof(g6_vehicle_state)) return G6_E_INVALID_ARG;
    vehicle::State s;
    vehicle::read_state(s);
    const std::uint32_t size = out->size;
    std::memset(out, 0, sizeof(g6_vehicle_state));
    out->size = size;
    out->bound = s.bound ? 1 : 0;
    out->in_play = s.in_play ? 1 : 0;
    out->aircraft = s.aircraft ? 1 : 0;
    out->cinematic = s.cinematic ? 1 : 0;
    out->seat = static_cast<std::int32_t>(s.seat);
    out->why = static_cast<std::int32_t>(s.why);
    out->vehicle_type = s.vehicle_type;
    out->vehicle = s.vehicle;
    return G6_OK;
}
const g6_vehicle_state_api g_vehicle_api = {
    sizeof(g6_vehicle_state_api), G6_VEHICLE_ABI_MAJOR, G6_VEHICLE_ABI_MINOR,
    vs_in_play, vs_seat, vs_player_vehicle, vs_is_aircraft, vs_cinematic, vs_read,
};
const g6_vehicle_state_api* G6_CALL api_vehicle_state(void) { return &g_vehicle_api; }

// ------------------------------------------------------------------ UI apps (API 0.10)
// sdk/docs/ui_apps.md. The readers (ui_apps.cpp) are bound right after identity accepted the build, like the
// vehicle state; they never call into the game. Launch and close call the game's own functions, so they need what a
// native needs (script thread inside a plugin fiber, identity, an open guard) plus mode=full and [ui_apps] calls=1.
void uiapps_wire(const std::uint8_t* base, std::size_t size) noexcept {
    const uiapps::BindResult r = uiapps::bind(base, size, m::kGameBuild);
    if (r.reads && r.calls)
        G6LOG_I("ui apps: readers and calls bound to build %s; [ui_apps] calls=%d", m::kGameBuild, g_cfg.ui_apps_calls ? 1 : 0);
    else if (r.reads)
        G6LOG_W("ui apps: readers bound, calls NOT bound (%s); launch/close will refuse", r.why);
    else
        G6LOG_W("ui apps: NOT bound (%s); every read answers why = unbound", r.why);
}

std::uint32_t G6_CALL ua_caps(void) {
    std::uint32_t c = uiapps::bound() ? G6_UIAPPS_CAP_READ : 0u;
    if (uiapps::calls_bound() && g_cfg.mode == Mode::full && g_cfg.ui_apps_calls) c |= G6_UIAPPS_CAP_LAUNCH | G6_UIAPPS_CAP_CLOSE;
    return c;
}
g6_status G6_CALL ua_read(std::uint32_t app, g6_ui_app_info* out) {
    if (!out || out->size < sizeof(g6_ui_app_info)) return G6_E_INVALID_ARG;
    uiapps::AppInfo a;
    uiapps::read(app, a);
    const std::uint32_t size = out->size;
    std::memset(out, 0, sizeof(g6_ui_app_info));
    out->size = size;
    out->app = a.app;
    out->bound = a.bound ? 1 : 0;
    out->registered = a.registered ? 1 : 0;
    out->active = a.active ? 1 : 0;
    out->running = a.running ? 1 : 0;
    out->state = a.state;
    out->stack_depth = a.stack_depth;
    out->flags = a.flags;
    out->blocker = a.blocker;
    out->phase = a.phase;
    out->why = static_cast<std::int32_t>(a.why);
    return G6_OK;
}
std::int32_t G6_CALL ua_is_active(std::uint32_t app) { uiapps::AppInfo a; uiapps::read(app, a); return a.active ? 1 : 0; }
std::int32_t G6_CALL ua_is_running(std::uint32_t app) { uiapps::AppInfo a; uiapps::read(app, a); return a.running ? 1 : 0; }
std::uint32_t G6_CALL ua_state(std::uint32_t app) { uiapps::AppInfo a; uiapps::read(app, a); return a.state; }
std::uint32_t G6_CALL ua_list(std::uint32_t* out, std::uint32_t cap) { return uiapps::list(out, out ? cap : 0); }

std::atomic<std::uint32_t> g_ua_refusal_logs{ 0 };
g6_status ua_call_gate(const char* what) {
    if (g_tick_tid.load(std::memory_order_relaxed) != GetCurrentThreadId() || !sched::in_script_fiber())
        return G6_E_NOT_ON_SCRIPT_THREAD;
    if (!g_identity_ok.load()) return G6_E_UNSUPPORTED_BUILD;
    if (!guard_open()) return G6_E_ONLINE_SESSION;
    if (g_cfg.mode != Mode::full || !g_cfg.ui_apps_calls || !uiapps::calls_bound()) {
        if (g_ua_refusal_logs.fetch_add(1) < 5)
            G6LOG_W("ui apps: %s refused: %s", what,
                    !uiapps::calls_bound() ? "calls not bound to this build"
                    : g_cfg.mode != Mode::full ? "needs [runtime] mode=full"
                                               : "[ui_apps] calls=0 (the default until the live checks pass)");
        return G6_E_NOT_IMPLEMENTED;
    }
    return G6_OK;
}
g6_status ua_call_status(uiapps::Call c, const char* what, std::uint32_t app) {
    switch (c) {
    case uiapps::Call::ok: return G6_OK;
    case uiapps::Call::not_found: return G6_E_NOT_FOUND;
    case uiapps::Call::gated: return G6_E_NOT_IMPLEMENTED;
    case uiapps::Call::faulted:
        G6LOG_E("ui apps: %s 0x%08X faulted inside the game; launch/close are off until restart (a game lock may be held)",
                what, app);
        return G6_E_INTERNAL;
    default:
        if (g_ua_refusal_logs.fetch_add(1) < 5) G6LOG_W("ui apps: %s 0x%08X refused (code %d)", what, app, static_cast<int>(c));
        return G6_E_NOT_IMPLEMENTED;
    }
}
g6_status G6_CALL ua_launch(std::uint32_t app, std::uint32_t entry_point, std::int32_t* result) {
    if (result) *result = 0;
    const g6_status gate = ua_call_gate("launch");
    if (gate != G6_OK) return gate;
    std::int32_t r = 0;
    const uiapps::Call c = uiapps::launch(app, entry_point, r);
    if (result) *result = r;
    if (c == uiapps::Call::ok) G6LOG_D("ui apps: launch 0x%08X entry 0x%08X -> %d", app, entry_point, r);
    return ua_call_status(c, "launch", app);
}
g6_status G6_CALL ua_close(std::uint32_t app, std::int32_t flag) {
    const g6_status gate = ua_call_gate("close");
    if (gate != G6_OK) return gate;
    const uiapps::Call c = uiapps::close(app, flag);
    if (c == uiapps::Call::ok) G6LOG_D("ui apps: close 0x%08X", app);
    return ua_call_status(c, "close", app);
}
const g6_ui_apps_api g_ui_apps_api = {
    sizeof(g6_ui_apps_api), G6_UI_APPS_ABI_MAJOR, G6_UI_APPS_ABI_MINOR,
    ua_caps, ua_is_active, ua_is_running, ua_state, ua_read, ua_list, ua_launch, ua_close,
};
const g6_ui_apps_api* G6_CALL api_ui_apps(void) { return &g_ui_apps_api; }

static_assert(sizeof(drivetrain::Reading::ratios) == sizeof(g6_dt_reading::ratios), "ratio arrays");
g6_status G6_CALL dt_read(std::int32_t vehicle, g6_dt_reading* out) {
    if (!out || out->size < sizeof(g6_dt_reading)) return G6_E_INVALID_ARG;
    const std::uint32_t size = out->size;
    std::memset(out, 0, sizeof(g6_dt_reading));
    out->size = size;
    drivetrain::Reading r;
    const g6_status st = drivetrain::read(vehicle, r);
    if (st != G6_OK) return st;
    out->valid = r.valid;
    out->uncertain = r.uncertain;
    out->gear = r.gear;
    out->target_gear = r.target_gear;
    out->gear_index = r.gear_index;
    out->target_gear_index = r.target_gear_index;
    out->gear_count = r.gear_count;
    out->reverse_index = r.reverse_index;
    out->first_forward_index = r.first_forward_index;
    out->min_gear_index = r.min_gear_index;
    out->max_gear_index = r.max_gear_index;
    out->forward_gears = r.forward_gears;
    out->ratio_count = r.ratio_count;
    std::memcpy(out->ratios, r.ratios, sizeof out->ratios);
    out->final_drive = r.final_drive;
    out->overall_ratio = r.overall_ratio;
    out->engine_rad_s = r.engine_rad_s;
    out->engine_rpm = r.engine_rpm;
    out->redline_rad_s = r.redline_rad_s;
    out->idle_rad_s = r.idle_rad_s;
    out->rev_limit_rad_s = r.rev_limit_rad_s;
    out->clutch_mode = r.clutch_mode;
    out->clutch_engagement = r.clutch_engagement;
    out->clutch_position = r.clutch_position;
    out->clutch_target = r.clutch_target;
    out->throttle = r.throttle;
    out->shift_timer_s = r.shift_timer_s;
    out->continuous_ratio = r.continuous_ratio;
    out->shifting = r.shifting;
    out->engine_count = r.engine_count;
    out->live_targets = r.live_targets;
    return G6_OK;
}
g6_status G6_CALL dt_set_targets(std::int32_t vehicle, const g6_dt_targets* t) {
    if (!t || t->size < sizeof(g6_dt_targets)) return G6_E_INVALID_ARG;
    drivetrain::TargetRequest q;
    q.set = t->set;
    q.clear = t->clear;
    q.lapse_ms = t->lapse_ms;
    q.gear = t->gear;
    q.clutch = t->clutch;
    q.throttle_mode = static_cast<drivetrain::ThrottleMode>(t->throttle_mode);
    q.throttle_value = t->throttle_value;
    q.throttle_min = t->throttle_min;
    q.throttle_max = t->throttle_max;
    q.reverse_clamp = static_cast<drivetrain::ReverseClamp>(t->reverse_clamp);
    q.limiter_rad_s = t->limiter_rad_s;
    q.limiter_band_rad_s = t->limiter_band_rad_s;
    q.engine_mode = static_cast<drivetrain::EngineMode>(t->engine_mode);
    q.engine_rad_s = t->engine_rad_s;
    q.engine_match_gear = t->engine_match_gear;
    q.engine_offset_rad_s = t->engine_offset_rad_s;
    q.shift_time_s = t->shift_time_s;
    return drivetrain::set_targets(vehicle, q);
}
g6_status G6_CALL dt_clear(std::int32_t vehicle) { return drivetrain::clear_targets(vehicle); }
g6_status G6_CALL dt_status(g6_dt_status* out) {
    if (!out || out->size < sizeof(g6_dt_status)) return G6_E_INVALID_ARG;
    const std::uint32_t size = out->size;
    std::memset(out, 0, sizeof(g6_dt_status));
    out->size = size;
    const drivetrain::Stats s = drivetrain::stats();
    out->available = drivetrain::running() ? 1u : 0u;
    out->hooks = static_cast<std::uint32_t>(s.hooks);
    out->live_vehicles = s.live_slots;
    out->lost_restores = s.lost_restores;
    out->faults = s.faults;
    out->applied_gear = s.applied_gear;
    out->applied_clutch = s.applied_clutch;
    out->applied_throttle = s.applied_throttle;
    out->applied_engine = s.applied_engine;
    out->applied_shift = s.applied_shift;
    out->upshift_blocked = s.upshift_blocked;
    out->unmatched = s.unmatched;
    out->owner_mismatch = s.owner_mismatch;
    out->prestep_calls = s.prestep_calls;
    out->throttle_calls = s.throttle_calls;
    out->clutch_calls = s.clutch_calls;
    out->upshift_calls = s.upshift_calls;
    std::snprintf(out->reason, sizeof out->reason, "%s", out->available ? s.hook_error : g_dt_reason);
    return G6_OK;
}
const g6_drivetrain_api g_drivetrain_api = {
    sizeof(g6_drivetrain_api), G6_DRIVETRAIN_ABI_MAJOR, G6_DRIVETRAIN_ABI_MINOR,
    dt_read, dt_set_targets, dt_clear, dt_status,
};
const g6_drivetrain_api* G6_CALL api_drivetrain(void) { return &g_drivetrain_api; }

// input::Config callbacks
bool input_on_script_thread() { return g_tick_tid.load(std::memory_order_relaxed) == GetCurrentThreadId(); }
void* input_owner() { void* o = sched::current_owner(); return o ? o : g_loading_plugin; }
bool input_menu_open() {
    const UiMenuOpenFn f = g_ui_menu_open.load();
    return g_ui_running.load() && f && f() != 0;
}
// Claim fallback (b): DISABLE_CONTROL_ACTION(0, action, false) on the script thread, like a plugin's call (guarded).
constexpr std::uint64_t kDisableControlAction = 0xFE99B66D079CF6BCull;   // 'iub>n', observed
std::atomic<std::uint32_t> g_disable_logs{ 0 };
void input_disable_action(std::uint32_t action) {
    if (!guard_open()) return;
    const std::ptrdiff_t i = natives::find(kDisableControlAction);
    if (i < 0) {
        if (g_disable_logs.fetch_add(1) == 0) G6LOG_W("input: DISABLE_CONTROL_ACTION not in the manifest; claim_actions do nothing");
        return;
    }
    g6_native_call c{};
    c.size = sizeof c;
    c.argc = 3;
    c.args[0] = 0;
    c.args[1] = action;
    c.args[2] = 0;
    const g6_status st = natives::call_handler(static_cast<std::size_t>(i), &c);
    if (st != G6_OK && g_disable_logs.fetch_add(1) < 5) G6LOG_W("input: DISABLE_CONTROL_ACTION(0, 0x%08X) returned %d", action, static_cast<int>(st));
}

// Mod settings (runtime/src/settings_core.cpp). Change events run from a runtime-owned script, so callbacks are on
// the script thread inside a fiber; subscriptions carry the plugin that made them (dropped at its unload).
const g6_settings_api* G6_CALL api_settings(void) { return g6settings::table(); }
void settings_log(int level, const char* message) {
    log::write(static_cast<log::Level>(level < 0 ? 0 : level > 3 ? 3 : level), "settings", "%s", message ? message : "");
}
void* settings_owner() {
    void* owner = sched::current_owner();
    return owner ? owner : g_loading_plugin;
}
struct SettingsHooks {
    SettingsHooks() noexcept {
        g6settings::set_log(settings_log);
        g6settings::set_owner_fn(settings_owner);
    }
} g_settings_hooks;
void G6_CALL settings_events_tick(void*) { g6settings::dispatch(); }

// Read-only inventory / money / owned cars (inventory.cpp, sdk/docs/inventory.md). Its calls run game code and
// natives, so they share the natives' thread rule; natives go through api_native_invoke_hash (guard, identity,
// verified handler).
bool inventory_on_script_thread() { return g_tick_tid.load(std::memory_order_relaxed) == GetCurrentThreadId() && sched::in_script_fiber(); }
bool inventory_native_ready(std::uint64_t hash) {
    const std::ptrdiff_t i = natives::find(hash);
    return i >= 0 && natives::state_at(static_cast<std::size_t>(i)) == natives::Verify::ok;
}
g6_status inventory_invoke(std::uint64_t hash, g6_native_call* call) { return api_native_invoke_hash(hash, call); }
void inventory_wire(const std::uint8_t* base, std::size_t size) noexcept {
    inventory::Config ic;
    ic.enable = g_cfg.inventory_enable;
    ic.on_script_thread = inventory_on_script_thread;
    ic.invoke = inventory_invoke;
    ic.native_ready = inventory_native_ready;
    const bool ok = inventory::bind(base, size, m::kGameBuild, ic);
    g6_inventory_status st{};
    st.size = sizeof st;
    inventory::table()->status(&st);
    if (ok) G6LOG_I("inventory: %s", st.reason);
    else G6LOG_W("inventory: %s (money %s, garage %s, natives %s)", st.reason, st.money_ok ? "ok" : "NOT ok",
                 st.garage_ok ? "ok" : "NOT ok", st.natives_ok ? "ok" : "NOT ok");
}
const g6_inventory_api* G6_CALL api_inventory(void) { return inventory::table(); }

const g6_host_api g_api = {
    sizeof(g6_host_api), G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR,
    api_get_build_info, api_log,
    api_native_resolve, api_native_invoke, api_native_invoke_hash,
    api_script_register, api_script_unregister, api_script_wait,
    api_anchor_address, api_vfs_add_overlay,
    api_game_time_ms,
    api_ui,
    api_input,
    api_vehicle_state,
    api_drivetrain,
    api_draw,
    api_settings,
    api_inventory,
    api_ui_apps,
};
const g6_host_api* host_api() noexcept { return &g_api; }

// ------------------------------------------------------------------ stop event
// gta6mod.h g6_plugin_stop: before unloading, each loaded plugin gets its stop call once, preferably from a
// script fiber on the game script thread (natives work there), else from the shutdown thread.
constexpr DWORD kStopWaitMs = 1000;
std::atomic<bool> g_stop_done{ false };
g6_script_id g_stop_script = 0;

void call_plugin_stops(std::size_t first, const char* where) noexcept {
    for (std::size_t i = first; i < g_nplugins; ++i) {
        Plugin& p = g_plugins[i];
        if (!p.loaded || !p.stop || p.stop_called) continue;
        p.stop_called = true;
        G6LOG_I("stop event -> plugin '%s' (%s)", p.name, where);
        p.stop();
    }
}

void G6_CALL stop_event_tick(void*) {   // runtime-owned script: one fiber on the script thread
    call_plugin_stops(0, "script thread");
    sched::unregister_script(g_stop_script);
    g_stop_done.store(true, std::memory_order_release);
}

bool stop_pending(std::size_t first) noexcept {
    for (std::size_t i = first; i < g_nplugins; ++i)
        if (g_plugins[i].loaded && g_plugins[i].stop && !g_plugins[i].stop_called) return true;
    return false;
}

// Queue the stop event as a script; the next scheduler tick runs it. False when nothing was queued.
bool request_stop_event() noexcept {
    g_stop_done.store(false);
    g6_script_desc d{ sizeof(g6_script_desc), "runtime.stop", stop_event_tick, nullptr };
    if (sched::register_script(&d, nullptr, &g_stop_script) != G6_OK) { g_stop_script = 0; return false; }
    return true;
}

// Plugins from `first` on: the stop call for every plugin that has not had it (this thread), then unload.
void stop_and_unload_plugins(std::size_t first) noexcept {
    if (g_stop_script && !g_stop_done.load()) sched::unregister_script(g_stop_script);  // never ran
    g_stop_script = 0;
    call_plugin_stops(first, "shutdown thread; natives are refused here");
    for (std::size_t i = first; i < g_nplugins; ++i) {
        if (g_plugins[i].loaded && g_plugins[i].unload) g_plugins[i].unload();
        g_plugins[i].loaded = false;
        ui_unregister_owner(&g_plugins[i]);   // frames the plugin did not unregister itself
        input::unregister_owner(&g_plugins[i]);
        draw::unregister_owner(&g_plugins[i]);
        g6settings::unregister_owner(&g_plugins[i]);
    }
}

// ------------------------------------------------------------------ init / teardown
void teardown(const char* why) noexcept {
    G6LOG_W("teardown: %s", why);
    input::stop();   // every action released from here on; page claims and injection cleared
    if (stop_pending(0)) {
        // Ticks still run: let the script thread raise the stop event, so plugin cleanup can call natives.
        const bool ticking = g_cfg.mode == Mode::full && g_ticks_enabled.load() &&
                             g_tick_tid.load() != GetCurrentThreadId();
        if (ticking && request_stop_event()) {
            const ULONGLONG t0 = GetTickCount64();
            while (!g_stop_done.load(std::memory_order_acquire) && GetTickCount64() - t0 < kStopWaitMs) Sleep(1);
        }
        if (!g_stop_done.load()) G6LOG_W("stop event: no script tick within %lu ms; stopping plugins on this thread", kStopWaitMs);
    }
    g_ticks_enabled.store(false);
    g_hook_active.store(false, std::memory_order_release);
    for (int k = 0; k < 2000 && g_tick_tid.load() != 0; ++k) Sleep(1);
    // Drivetrain: every target dropped, the physics side restores clutch mode and gear limits (up to 500 ms), the
    // patches are removed, the rest is restored from here (owner-checked). After the plugins' stop event, so their own
    // clears ran; before they unload. Trampolines stay allocated (the DLL is pinned).
    if (drivetrain::running()) {
        drivetrain::stop("teardown");
        dt_unavailable("stopped (teardown)");
    }
    char err[256] = {};
    if (g_run_hook.enabled()) {
        if (g_run_hook.disable(err, sizeof err)) G6LOG_I("Run hook removed (original bytes restored; trampoline kept allocated)");
        else G6LOG_E("Run hook removal failed: %s (left installed, inert)", err);
    }
    ui_content::stop("teardown");   // shared with a failed start; restores the Load bytes, keeps the buffers
    assets::stop("teardown");       // likewise for the TxdStore Load hook
    assets::stop_scripts("teardown");   // and the ScriptStore Load hook
    if (g_ui_running.exchange(false)) {   // no frame callback runs after g6ui_stop returns: plugins can unload
        g_ui_stop();
        G6LOG_I("ui: overlay stopped (hooks removed, window procedure restored; g6ui.dll stays loaded)");
    }
    stop_and_unload_plugins(0);
    draw::stop();   // after the plugins: their images are released here, except ones drawn in the last frames
    vehicle_unwire("teardown");   // the readers last: a plugin's stop or unload may still read the vehicle state
    inventory::unbind();
    uiapps::unbind();             // the same for the UI-app readers
    if (g_tick_tid.load() == 0) sched::delete_all();
}

int hex_nibble(char c) noexcept { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; }

g6_status run_init() {
    G6LOG_I("gta6mod_runtime %s for GTA VI %s; mode=%s identity=%s strict_patterns=%d", G6RT_VERSION, m::kGameBuild,
            mode_str(g_cfg.mode), g_cfg.strict_identity ? "strict" : "normal", g_cfg.strict_patterns ? 1 : 0);
    for (int i = 0; i < 32; ++i) g_exe_sha[i] = static_cast<std::uint8_t>((hex_nibble(m::kExeSha256Hex[2 * i]) << 4) | hex_nibble(m::kExeSha256Hex[2 * i + 1]));

    // 1. game module
    identity::GameModule gm;
    const ULONGLONG t0 = GetTickCount64();
    while (!identity::find_game_module(gm)) {
        if (GetTickCount64() - t0 >= g_cfg.wait_for_game_ms) {
            G6LOG_E("no module exporting __XMemAllocationHooks__ after %u ms; nothing to do", g_cfg.wait_for_game_ms);
            return G6_E_UNSUPPORTED_BUILD;
        }
        Sleep(250);
    }
    g_base = gm.base;
    g_size = gm.size;
    G6LOG_I("game module at %p size 0x%zx (%s) path '%ls'", gm.base, gm.size, gm.from_loader_list ? "loader list" : "memory scan", gm.path);

    // 2. identity
    if (!identity::readable_range(gm.base, 0x1000)) { G6LOG_E("game headers unreadable"); return G6_E_UNSUPPORTED_BUILD; }
    identity::Report ir;
    identity::check_headers(gm.base, gm.size, ir);
    G6LOG_I("identity: headers %s, exports %s%s%s", ir.headers_ok ? "match" : "MISMATCH", ir.exports_ok ? "match" : "MISMATCH",
            ir.detail[0] ? " - " : "", ir.detail);
    G6LOG_I("identity: host-patched fields (informational): Characteristics 0x%04x, entry RVA 0x%x (file 0x%x), import dir 0x%x "
            "(file 0x%x), TLS dir 0x%x, ImageBase 0x%llx", ir.characteristics, ir.entry_rva, m::kEntryRva, ir.import_dir_rva,
            m::kOrigImportDirRva, ir.tls_dir_rva, static_cast<unsigned long long>(ir.header_image_base));
    if (!ir.headers_ok || !ir.exports_ok) { G6LOG_E("refusing: unknown build (G6_E_UNSUPPORTED_BUILD)"); return G6_E_UNSUPPORTED_BUILD; }
    identity::check_imphash(gm.base, gm.size, ir);
    G6LOG_I("identity: imphash of original import descriptors (RVA 0x%x): %s (%s)", m::kOrigImportDirRva,
            ir.imphash == identity::Tri::match ? "match" : ir.imphash == identity::Tri::mismatch ? "MISMATCH" : "unavailable",
            ir.imphash_hex[0] ? ir.imphash_hex : "-");
    if (gm.path[0]) {
        if (identity::sha256_file(gm.path, ir.module_file_sha_hex))
            ir.module_file_sha = std::strcmp(ir.module_file_sha_hex, m::kExeSha256Hex) == 0 ? identity::Tri::match : identity::Tri::mismatch;
        G6LOG_I("identity: SHA-256 of mapped module file: %s (%s)%s", ir.module_file_sha_hex[0] ? ir.module_file_sha_hex : "unreadable",
                ir.module_file_sha == identity::Tri::match ? "match" : ir.module_file_sha == identity::Tri::mismatch ? "differs" : "n/a",
                ir.module_file_sha == identity::Tri::mismatch ? " - expected under VIctory, which maps a patched copy" : "");
    }
    if (g_cfg.exe_path[0]) {
        if (identity::sha256_file(g_cfg.exe_path, ir.exe_path_sha_hex))
            ir.exe_path_sha = std::strcmp(ir.exe_path_sha_hex, m::kExeSha256Hex) == 0 ? identity::Tri::match : identity::Tri::mismatch;
        G6LOG_I("identity: SHA-256 of exe_path '%ls': %s (%s)", g_cfg.exe_path, ir.exe_path_sha_hex[0] ? ir.exe_path_sha_hex : "unreadable",
                ir.exe_path_sha == identity::Tri::match ? "match" : "NO MATCH");
    }
    const bool file_sha = ir.module_file_sha == identity::Tri::match || ir.exe_path_sha == identity::Tri::match;
    const bool corroborated = file_sha || ir.imphash == identity::Tri::match;
    if (g_cfg.strict_identity ? !file_sha : !corroborated) {
        G6LOG_E("refusing: %s (set [runtime] exe_path to the original game_scarlett_master.exe to corroborate by SHA-256)",
                g_cfg.strict_identity ? "identity=strict needs a file SHA-256 match" : "no content corroboration (imphash or file SHA-256)");
        return G6_E_UNSUPPORTED_BUILD;
    }
    G6LOG_I("identity: build %s accepted (%s)", m::kGameBuild, file_sha ? "file SHA-256" : "headers + imphash");

    // 3. patterns
    AnchorSummary sum;
    const ULONGLONG ts = GetTickCount64();
    const bool req = resolve_all(gm.base, gm.size, g_anchors, sum, true, 0);
    G6LOG_I("patterns: %zu anchors in %llu ms: %u exact by signature, %u via xref chain (%u chain failures), %u missing, %u ambiguous, "
            "%u unsigned, %u bad signature; RVA cross-check: %u mismatches, %u without manifest RVA", g_anchors.size(),
            static_cast<unsigned long long>(GetTickCount64() - ts), sum.exact, sum.via_chain, sum.chain_failed, sum.missing,
            sum.ambiguous, sum.unsigned_n, sum.bad_sig, sum.rva_mismatch, sum.no_manifest);
    if (!req) { G6LOG_E("refusing: required anchors failed: %s", sum.required_detail); return G6_E_UNSUPPORTED_BUILD; }
    if (g_cfg.strict_patterns && (sum.missing || sum.ambiguous || sum.bad_sig || sum.chain_failed)) {
        G6LOG_E("refusing: strict_patterns=1 and not every signed anchor matched exactly once");
        return G6_E_UNSUPPORTED_BUILD;
    }
    // The required anchors are re-resolved through the generated g6::patterns::resolve_anchor: the
    // one-pass scanner is only a faster equivalent and must agree with it exactly.
    for (const char* name : { "script.exec.run", "script.exec.vtable", "script.native.handler.set_entity_coords", "script.native.lock_fn" }) {
        const AnchorResult* r = find_result(g_anchors, name);
        const g6::patterns::result gr = g6::patterns::resolve_anchor(gm.base, gm.size, sum.text_lo,
                                                                     static_cast<std::size_t>(sum.text_hi - sum.text_lo), *r->a);
        if (gr.state != g6::patterns::status::ok || gr.address != r->addr) {
            G6LOG_E("refusing: %s: scanner %p vs resolve_anchor %p (state %d)", name, r->addr, gr.address, static_cast<int>(gr.state));
            return G6_E_UNSUPPORTED_BUILD;
        }
    }
    G6LOG_I("required anchors ok: script.exec.run at %p (vtable slot %u agrees), SET_ENTITY_COORDS handler self-id ok, "
            "resolve_anchor agrees on all four", sum.run, bc::kExecVtableRunSlot);
    g_text_lo = sum.text_lo;
    g_text_hi = sum.text_hi;
    g_run = sum.run;

    // 4. natives (static, read-only)
    std::uint32_t bad = 0;
    const std::uint32_t okn = natives::bind_and_verify(gm.base, g_text_lo, g_text_hi, &bad);
    G6LOG_I("natives: %u of %zu handlers verified statically (cmp [rcx+0x10],0 / js / imm64 == rotl64(~hash,32)); %u failed",
            okn, natives::table_size(), bad);
    g_identity_ok.store(true);

    // 4a. script String / text arguments (G-120): refused unless their anchors check out
    {
        char why[400];
        const ObjectSetup os = derive_objects(g_anchors, g_text_lo, g_text_hi, gm.base, why, sizeof why);
        objects::configure(os.type, os.elem, os.text_ok);
        G6LOG_I("script objects: %s", why);
    }

    // 4b. game clock block (read-only: decodes three handler bodies)
    {
        char why[700];
        const std::uint8_t* blk = resolve_clock(gm.base, gm.size, g_text_lo, g_text_hi, true, why, sizeof why);
        if (!blk) {
            G6LOG_W("game clock: not resolved (%s); game_time_ms uses the system timer", why);
        } else if (g_cfg.clock_system) {
            G6LOG_I("game clock: resolved (%s) but [clock] source=system; game_time_ms uses the system timer", why);
        } else {
            g_clock_ptr = reinterpret_cast<const volatile std::uint32_t*>(blk);
            G6LOG_I("game clock: %s; current value %u ms; used after %u plausible samples in the Run hook", why, *g_clock_ptr,
                    clock::Mixer::kNeedGood);
        }
    }

    // 4c. mods/ overlay engine ABI (read-only checks) + mount table dump
    {
        const vfs::Anchors va = vfs_anchors(g_anchors);
        vfs::Engine eng;
        if (vfs::derive(va, gm.base, gm.size, g_text_lo, g_text_hi, eng))
            G6LOG_I("vfs: engine ABI checks passed (Relative ctor %p, Init %p, MountAs %p, MountGlobal %p, sizeof(Relative) 0x%x); "
                    "[vfs] mode=%s", reinterpret_cast<void*>(eng.ctor), reinterpret_cast<void*>(eng.init),
                    reinterpret_cast<void*>(eng.mount_as), va.mount_global, eng.dev_size, g_cfg.vfs.enabled ? "overlay" : "off");
        else
            G6LOG_W("vfs: engine ABI not established: %s; vfs_add_overlay will refuse", eng.why);
        vfs::configure(g_cfg.vfs, eng, va);
        vfs::dump_mounts(eng, va, "init");
    }

    // 4d. UI content overrides (G-119): engine checks only (read-only); the hook is installed in step 7
    if (ui_content::derive(ui_content_anchors(g_anchors), gm.base, gm.size, g_text_lo, g_text_hi, true, g_uc_eng))
        G6LOG_I("ui_content: engine checks passed (%s); [ui] content_overrides=%d", g_uc_eng.why, g_cfg.ui_content ? 1 : 0);
    else
        G6LOG_W("ui_content: engine not established: %s; [ui] content_overrides will refuse", g_uc_eng.why);

    // 4d'. asset overlay (G-140): engine checks only (read-only); started in step 7
    if (assets::derive(assets_anchors(g_anchors), gm.base, gm.size, g_text_lo, g_text_hi, true, g_as_eng))
        G6LOG_I("assets: engine checks passed (%s); [assets] replace=%d add_new=%d", g_as_eng.why, g_cfg.assets_replace ? 1 : 0,
                g_cfg.assets_add ? 1 : 0);
    else
        G6LOG_W("assets: engine not established: %s; [assets] replace/add_new will refuse", g_as_eng.why);
    if (assets::derive_scripts(script_anchors(g_anchors), gm.base, gm.size, g_text_lo, g_text_hi, true, g_sc_eng))
        G6LOG_I("assets: script engine checks passed (%s); [assets] scripts=%d scripts_add=%d", g_sc_eng.why, g_cfg.assets_scripts ? 1 : 0,
                g_cfg.assets_scripts_add ? 1 : 0);
    else
        G6LOG_W("assets: script engine not established: %s; [assets] scripts/scripts_add will refuse", g_sc_eng.why);

    // 4e. vehicle-state readers (bound now: identity accepted the build) and the drivetrain sites (read-only checks;
    //     the module starts in step 7 only with [drivetrain] enable=1)
    vehicle_wire(gm.base, gm.size, g_text_lo, g_text_hi);

    // 4e2. read-only inventory / money / owned cars (API 0.9): code pins checked now, calls on the script thread only
    inventory_wire(gm.base, gm.size);
    // 4e'. UI-app readers (API 0.10): pinned-code checks only (read-only); launch/close are allowed later in mode=full
    //      with [ui_apps] calls=1
    uiapps_wire(gm.base, gm.size);

    // 4f. draw layer: anchors and prologue bytes (read-only); started in step 7 when mode=full
    {
        char why[240] = {};
        if (draw::derive(draw_anchors(g_anchors), g_text_lo, g_text_hi, why, sizeof why))
            G6LOG_I("draw: engine checks passed (%s)", why);
        else
            G6LOG_W("draw: engine not established: %s; the draw layer will refuse every call", why);
    }

    // 5. TLS publish site (read-only inspection)
    classify_tls_site(g_run);
    // 5b. single-player guard (design §7): attestation + read-only TCP check of this process
    g_gate.set_attested(g_cfg.offline_attested);
    {
        const guard::ScanResult r0 = guard::scan_process(GetCurrentProcessId());
        G6LOG_I("guard: offline_attested=%d; initial connection scan: %s, %u own TCP row(s), %u to a remote%s%s",
                g_cfg.offline_attested ? 1 : 0, r0.ok ? "ok" : "FAILED", r0.own_rows, r0.tripping,
                r0.tripping ? ", first " : "", r0.first_trip);
        const bool started = guard::start_worker(&g_gate, g_cfg.guard_interval_ms);
        if (!started) G6LOG_E("guard: worker thread not started; the guard stays closed");
        if (!g_cfg.offline_attested)
            G6LOG_W("guard: [guard] offline_attested is not 1: every plugin native call and overlay mount is refused "
                    "(G6_E_ONLINE_SESSION)");
    }

    if (g_cfg.bind == Bind::hash && g_cfg.host_script_hash == 0) {
        G6LOG_W("[script] bind=hash without host_script_hash: treated as bind=observe (no plugin ticks)");
        g_cfg.bind = Bind::observe;
    }
    {
        bind::Config bc_cfg;
        bc_cfg.mode = g_cfg.bind;
        bc_cfg.hash = g_cfg.host_script_hash;
        bc_cfg.observe_ms = g_cfg.bind_observe_ms;
        bc_cfg.absent_ms = g_cfg.rebind_absent_ms;
        g_binder.configure(bc_cfg);
        G6LOG_I("script binding: bind=%s host_script_hash=0x%08X bind_observe_ms=%u rebind_absent_ms=%u gap_ms=%u "
                "(eligible: scrThread state byte 2 or 3)", bind_str(g_cfg.bind), g_cfg.host_script_hash, bc_cfg.observe_ms,
                bc_cfg.absent_ms, bc_cfg.gap_ms);
    }

    if (g_cfg.ui_overlay && g_cfg.mode != Mode::full)
        G6LOG_W("ui: [ui] overlay=1 is ignored in mode=%s: the overlay is loaded only with [runtime] mode=full", mode_str(g_cfg.mode));
    if (g_cfg.ui_content && g_cfg.mode != Mode::full)
        G6LOG_W("ui_content: [ui] content_overrides=1 refused in mode=%s: game data is replaced only with [runtime] mode=full "
                "(nothing hooked)", mode_str(g_cfg.mode));
    if ((g_cfg.assets_replace || g_cfg.assets_add) && g_cfg.mode != Mode::full)
        G6LOG_W("assets: [assets] replace/add_new refused in mode=%s: game data is changed only with [runtime] mode=full", mode_str(g_cfg.mode));
    if ((g_cfg.assets_scripts || g_cfg.assets_scripts_add) && g_cfg.mode != Mode::full)
        G6LOG_W("assets: [assets] scripts/scripts_add refused in mode=%s: game data is changed only with [runtime] mode=full", mode_str(g_cfg.mode));
    if (g_cfg.ui_apps_calls && g_cfg.mode != Mode::full)
        G6LOG_W("ui apps: [ui_apps] calls=1 is ignored in mode=%s: launch/close need [runtime] mode=full", mode_str(g_cfg.mode));
    if (g_cfg.mode != Mode::full && g_dt_sites.ok)
        dt_unavailable("[runtime] mode=%s: the drivetrain needs mode=full", mode_str(g_cfg.mode));
    if (g_cfg.mode == Mode::readonly) {
        G6LOG_I("mode=readonly: Run hook NOT installed, plugins NOT loaded. Set [runtime] mode=observe for the next step.");
        return G6_OK;
    }

    // 6. hook
    {
        char err[256] = {};
        hook::Options opt;
        if (!g_run_hook.create(const_cast<std::uint8_t*>(g_run), reinterpret_cast<void*>(&detour_run), opt, err, sizeof err)) {
            G6LOG_E("Run hook create failed: %s", err);
            teardown("hook create failed");
            return G6_E_INTERNAL;
        }
        g_orig_run = reinterpret_cast<RunFn>(g_run_hook.original());
        const std::uint8_t* sb = g_run_hook.saved_bytes();
        G6LOG_I("Run hook prepared: %s patch, %zu bytes relocated, original bytes %02X %02X %02X %02X %02X ..., trampoline %p",
                g_run_hook.kind() == hook::PatchKind::rel32_via_relay ? "5-byte rel32" : "14-byte abs", g_run_hook.stolen(),
                sb[0], sb[1], sb[2], sb[3], sb[4], g_run_hook.original());
        g_hook_active.store(true, std::memory_order_release);
        // The runtime may be injected after the title's threads are running: enable() suspends every
        // other thread and refuses while any RIP is inside the bytes it replaces (hook.cpp write_patch).
        if (!g_run_hook.enable(err, sizeof err)) {
            G6LOG_E("Run hook NOT installed: %s", err);
            teardown("hook enable failed");
            return G6_E_INTERNAL;
        }
        const hook::FreezeStats& fs = g_run_hook.last_freeze();
        G6LOG_I("Run hook installed at %p (%u other thread(s) suspended during the write, %u attempt(s) in %u ms, guarded range %zu bytes)",
                g_run, fs.threads, fs.attempts, fs.elapsed_ms, hook::guarded_len(g_run_hook.patch_len(), g_run_hook.stolen()));
    }
    if (g_cfg.mode == Mode::observe) {
        G6LOG_I("mode=observe: hook logs script threads only; plugins NOT loaded");
        return G6_OK;
    }

    // 7. plugins
    sched::set_fiber_stack(static_cast<std::size_t>(g_cfg.fiber_stack_kb) << 10);
    if (g_tls_mode != TlsMode::unavailable) g_ticks_enabled.store(true);
    else G6LOG_W("plugin ticks stay disabled: TLS publish site not understood");
    if (g_cfg.bind == Bind::observe) G6LOG_W("[script] bind=observe: plugins load but their scripts never tick");
    if (g_cfg.vfs.enabled && g_cfg.vfs_root[0]) vfs::request(g_cfg.vfs_root, 0);
    if (g_cfg.ui_content) {
        wchar_t root[1100];
        ui_content_root(root, sizeof root / sizeof root[0]);
        char rep[600];
        const ui_content::Start r = ui_content::start(g_uc_eng, root, []() noexcept { return guard_open(); }, rep, sizeof rep);
        if (r == ui_content::Start::active)
            G6LOG_I("ui_content: %s; mods folder '%ls'; replacements apply to loads after this point, only while the "
                    "single-player guard is open", rep, root);
        else
            G6LOG_W("ui_content: %s (mods folder '%ls'); game data unchanged", rep, root);
    } else {
        G6LOG_I("ui_content: [ui] content_overrides=0 (the default): ui_content rows load unchanged");
    }
    if (g_cfg.assets_replace || g_cfg.assets_add || g_cfg.assets_scripts || g_cfg.assets_scripts_add) {
        try {
            wchar_t root[1100];
            if (g_cfg.assets_root[0]) std::swprintf(root, 1100, L"%ls", g_cfg.assets_root);
            else { ui_content_root(root, 1100); wcscat_s(root, L"\\assets"); }
            g_as_folders.assign(1, root);
            for (const std::wstring& f : g6settings::package_assets(g_dir, G6_API_VERSION_MAJOR, G6_API_VERSION_MINOR)) g_as_folders.push_back(f);
            G6LOG_I("assets: %zu folder(s): '%ls' and %zu package component(s)", g_as_folders.size(), root, g_as_folders.size() - 1);
        } catch (...) {
            G6LOG_W("assets: listing the asset folders failed");
        }
    }
    if (g_cfg.assets_replace) {
        char rep[600];
        const assets::Start r = assets::start(g_as_eng, g_as_folders, []() noexcept { return guard_open(); }, rep, sizeof rep);
        if (r == assets::Start::active)
            G6LOG_I("assets: %s; replacements apply to dictionaries loaded after this point, only while the single-player guard is open", rep);
        else
            G6LOG_W("assets: %s; game textures unchanged", rep);
    } else {
        G6LOG_I("assets: [assets] replace=0 (the default): game texture dictionaries load unchanged");
    }
    if (g_cfg.assets_add) g_as_add_pending.store(true, std::memory_order_release);   // registered on the next open tick
    if (g_cfg.assets_scripts) {
        char rep[600];
        const assets::Start r = assets::start_scripts(g_sc_eng, g_as_folders, []() noexcept { return guard_open(); }, rep, sizeof rep);
        if (r == assets::Start::active)
            G6LOG_I("assets: scripts: %s; every ScriptStore Load is logged; replacements apply to programs loaded after this point, only "
                    "while the single-player guard is open", rep);
        else
            G6LOG_W("assets: scripts: %s; programs load unchanged, no request log", rep);
    } else {
        G6LOG_I("assets: [assets] scripts=0 (the default): script programs load unchanged, no request log");
    }
    if (g_cfg.assets_scripts_add) g_sc_add_pending.store(true, std::memory_order_release);   // registered on the next open tick
    if (g_cfg.ui_overlay) load_ui();   // before the plugins, so they can register frames in g6_plugin_load
    else G6LOG_I("ui: [ui] overlay=0 (the default): no overlay; frame_register returns G6_E_NOT_IMPLEMENTED");
    // Retained UI for hosts that must not run on the render thread (g6_python: exports g6_ui_retained_*,
    // runtime/src/ui_retained.h). Its frames are registered through this table, so they carry the calling plugin.
    g6uiret::bind(&g_api);
    {
        wchar_t ini[1100];
        std::swprintf(ini, 1100, L"%ls\\gta6mod_input.ini", g_dir);
        input::Config ic;
        ic.xinput = g_cfg.input_xinput;
        ic.page = g_cfg.input_page;
        ic.ini_path = ini;
        ic.on_script_thread = input_on_script_thread;
        ic.owner = input_owner;
        ic.menu_open = input_menu_open;
        ic.disable_action = input_disable_action;
        input::start(ic);   // copies the path
    }
    drivetrain_start(g_cfg.dt_enable, g_cfg.dt);   // before the plugins, so g6_plugin_load can use it
    {
        draw::Config dc;
        dc.enabled = g_cfg.draw_enabled;
        dc.max_items = g_cfg.draw_max_items;
        dc.on_script_thread = input_on_script_thread;
        dc.guard_open = []() { return guard_open(); };
        dc.owner = draw_owner;
        dc.set_draw_order = draw_set_order;
        draw::start(dc);
    }
    G6LOG_I("settings: %zu package(s) opened from %ls\\packages", g6settings::scan_packages(g_dir), g_dir);
    {
        g6_script_desc d{ sizeof(g6_script_desc), "runtime.settings", settings_events_tick, nullptr };
        g6_script_id sid = 0;
        if (sched::register_script(&d, nullptr, &sid) != G6_OK)
            G6LOG_W("settings: change-event script not registered; subscribe() callbacks will not run");
    }
    load_plugins();
    G6LOG_I("init complete: %zu plugin module(s), %zu active script(s)", g_nplugins, sched::active_count());
    return G6_OK;
}

DWORD WINAPI init_thread(void*) {
    wchar_t logp[1100];
    std::swprintf(logp, 1100, L"%ls\\gta6mod_runtime.log", g_dir);
    read_config();
    log::open(logp);
    log::set_level(g_cfg.level);
    QueryPerformanceFrequency(&g_qpf);
    g6_status st = G6_E_INTERNAL;
    try {
        st = run_init();
    } catch (...) {
        G6LOG_E("init: C++ exception (out of memory?)");
        teardown("init exception");
        st = G6_E_INTERNAL;
    }
    g_init_status.store(st);
    G6LOG_I("init finished: %d (%s)", static_cast<int>(st), st == G6_OK ? "ok" : "refused/failed");
    return 0;
}

// ------------------------------------------------------------------ test API
int t_decode(const std::uint8_t* p, std::size_t n, g6rt_insn_info* o) {
    const x64::Insn in = x64::decode(p, n);
    if (!o) return in.len;
    *o = g6rt_insn_info{ in.len, in.op_off, in.map, in.op, in.rip_relative ? 1u : 0u, in.disp_off,
                         static_cast<std::uint32_t>(in.branch), in.rel_off, in.rel_size, in.terminator ? 1u : 0u, in.imm_size };
    return in.len;
}
int t_scan(const std::uint8_t* base, std::size_t size, const char* const* sigs, std::size_t n, std::uint32_t* counts, std::size_t* first) {
    try {
        std::vector<scan::Compiled> pats(n);
        for (std::size_t i = 0; i < n; ++i) if (!scan::parse(sigs[i], pats[i])) return -1;
        std::vector<scan::Hit> hits;
        scan::scan_all(base, size, pats, hits);
        for (std::size_t i = 0; i < n; ++i) { counts[i] = hits[i].count; first[i] = hits[i].first; }
        return 0;
    } catch (...) { return -2; }
}
int t_build(const std::uint8_t* src, std::uint64_t src_addr, std::size_t avail, std::size_t min_bytes, std::uint64_t tramp,
            std::uint8_t* out, std::size_t cap, std::size_t* out_len, std::size_t* stolen, char* err, std::size_t errcap) {
    hook::BuildResult r;
    const bool ok = hook::build_trampoline(src, src_addr, avail, min_bytes, tramp, out, cap, r);
    if (out_len) *out_len = r.code_len;
    if (stolen) *stolen = r.stolen;
    if (err && errcap) std::snprintf(err, errcap, "%s", r.error);
    return ok ? 1 : 0;
}
void* t_hook_create(void* target, void* detour, int allow_rel32, void** original, char* err, std::size_t errcap) {
    auto* h = new (std::nothrow) hook::InlineHook();
    if (!h) return nullptr;
    hook::Options o;
    o.allow_rel32 = allow_rel32 != 0;
    if (!h->create(target, detour, o, err, errcap)) { delete h; return nullptr; }
    if (original) *original = h->original();
    return h;
}
int t_hook_enable(void* h, char* err, std::size_t cap) { return static_cast<hook::InlineHook*>(h)->enable(err, cap) ? 1 : 0; }
int t_hook_disable(void* h, char* err, std::size_t cap) { return static_cast<hook::InlineHook*>(h)->disable(err, cap) ? 1 : 0; }
void t_hook_destroy(void* h) {
    auto* p = static_cast<hook::InlineHook*>(h);
    p->release_unsafe();
    delete p;
}
int t_hook_info(void* h, int* kind, std::size_t* stolen, std::size_t* patch_len) {
    auto* p = static_cast<hook::InlineHook*>(h);
    if (kind) *kind = static_cast<int>(p->kind());
    if (stolen) *stolen = p->stolen();
    if (patch_len) *patch_len = p->patch_len();
    return 1;
}
int t_rip_in_range(std::uint64_t rip, std::uint64_t lo, std::size_t n) { return hook::rip_in_range(rip, lo, n) ? 1 : 0; }
std::size_t t_guarded_len(std::size_t patch_len, std::size_t stolen) { return hook::guarded_len(patch_len, stolen); }
int t_hook_freeze_info(void* h, std::uint32_t* threads, std::uint32_t* attempts, std::uint32_t* blocking_tid, std::uint64_t* blocking_rip) {
    const hook::FreezeStats& f = static_cast<hook::InlineHook*>(h)->last_freeze();
    if (threads) *threads = f.threads;
    if (attempts) *attempts = f.attempts;
    if (blocking_tid) *blocking_tid = f.blocking_tid;
    if (blocking_rip) *blocking_rip = f.blocking_rip;
    return 1;
}
int t_verify_selfid(const std::uint8_t* fn, const std::uint8_t* lo, const std::uint8_t* hi, std::uint64_t hash, std::uint64_t* id) {
    return static_cast<int>(natives::verify_selfid(fn, lo, hi, hash, id));
}
int t_check_image(const std::uint8_t* base, std::size_t size, char* report, std::size_t cap) {
    identity::Report r;
    identity::check_headers(base, size, r);
    if (r.headers_ok && r.exports_ok) identity::check_imphash(base, size, r);
    if (report && cap)
        std::snprintf(report, cap, "headers %s, exports %s, imphash %s (%s) %s", r.headers_ok ? "match" : "MISMATCH",
                      r.exports_ok ? "match" : "MISMATCH",
                      r.imphash == identity::Tri::match ? "match" : r.imphash == identity::Tri::mismatch ? "MISMATCH" : "unavailable",
                      r.imphash_hex, r.detail);
    return r.headers_ok && r.exports_ok && r.imphash == identity::Tri::match ? 1 : 0;
}
int t_resolve_anchors(const std::uint8_t* base, std::size_t size, char* report, std::size_t cap) {
    try {
        identity::Report r;
        identity::check_headers(base, size, r);
        if (!r.headers_ok) { if (report) std::snprintf(report, cap, "headers mismatch: %s", r.detail); return 0; }
        std::vector<AnchorResult> res;
        AnchorSummary s;
        const bool ok = resolve_all(base, size, res, s, false, 25);
        if (report && cap) {
            std::snprintf(report, cap, "%zu anchors: %u exact, %u via chain, %u chain failed, %u missing, %u ambiguous, %u unsigned, "
                          "%u bad sig, %u rva mismatch, %u no manifest rva; resolve_anchor cross-check %u/%u agree; required %s %s",
                          res.size(), s.exact, s.via_chain, s.chain_failed, s.missing, s.ambiguous, s.unsigned_n, s.bad_sig,
                          s.rva_mismatch, s.no_manifest, s.xcheck - s.xcheck_bad, s.xcheck, ok ? "ok" : "FAILED", s.required_detail);
            for (const auto& a : res) {
                if ((a.a->signature[0] || a.chain) && a.count != 1) appendf(report, cap, "\n    not exact: %s (%u)", a.a->name, a.count);
                else if (a.count == 1 && a.manifest_rva >= 0 && a.addr - base != a.manifest_rva)
                    appendf(report, cap, "\n    rva mismatch: %s", a.a->name);
            }
        }
        return ok && s.xcheck_bad == 0 && s.chain_failed == 0 && s.rva_mismatch == 0 ? 1 : 0;
    } catch (...) { return -2; }
}
int t_verify_handlers(const std::uint8_t* base, std::size_t size, std::uint32_t* ok, std::uint32_t* bad) {
    const auto* nt = nt_of(base);
    const auto* sh = IMAGE_FIRST_SECTION(nt);
    const std::uint8_t* lo = base + sh[0].VirtualAddress;
    const std::uint8_t* hi = lo + sh[0].Misc.VirtualSize;
    if (hi > base + size) return 0;
    std::uint32_t b = 0;
    const std::uint32_t o = natives::bind_and_verify(const_cast<std::uint8_t*>(base), lo, hi, &b);
    if (ok) *ok = o;
    if (bad) *bad = b;
    return 1;
}
int t_sched_tick(std::uint64_t now_ms) {
    g_tick_tid.store(GetCurrentThreadId());
    sched::tick_all(now_ms);
    g_tick_tid.store(0);
    return 1;
}

int t_clock_find_load(const std::uint8_t* fn, const std::uint8_t* lo, const std::uint8_t* hi, int kind, const std::uint8_t** target,
                      const std::uint8_t** core, char* why, std::size_t cap) {
    const clock::LoadSite s = clock::find_handler_load(fn, lo, hi, kind == 1 ? clock::LoadKind::vmovss_xmm0_rip : clock::LoadKind::mov_eax_rip32);
    if (target) *target = s.target;
    if (core) *core = s.core;
    if (why && cap) std::snprintf(why, cap, "%s", s.why);
    return s.target ? 1 : 0;
}
int t_clock_mix(int has_game, const std::uint32_t* game, const std::uint64_t* wall, std::size_t n, std::uint64_t* out_now, int* state,
                std::uint32_t* n_trusted, std::uint32_t* n_anomaly, std::uint32_t* n_rejected) {
    clock::Mixer mx;
    std::uint32_t t = 0, a = 0, r = 0;
    std::uint64_t prev = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const clock::Mixer::Event e = mx.feed(has_game != 0, game[i], wall[i]);
        t += e == clock::Mixer::Event::trusted;
        a += e == clock::Mixer::Event::anomaly;
        r += e == clock::Mixer::Event::rejected;
        if (mx.now() < prev) return -1;   // the output must never go backwards
        prev = mx.now();
    }
    if (out_now) *out_now = mx.now();
    if (state) *state = static_cast<int>(mx.state());
    if (n_trusted) *n_trusted = t;
    if (n_anomaly) *n_anomaly = a;
    if (n_rejected) *n_rejected = r;
    return 1;
}
int t_resolve_engine(const std::uint8_t* base, std::size_t size, char* report, std::size_t cap, std::uint32_t* clock_rva, int* vfs_ok) {
    try {
        if (clock_rva) *clock_rva = 0;
        if (vfs_ok) *vfs_ok = 0;
        identity::Report ir;
        identity::check_headers(base, size, ir);
        if (!ir.headers_ok) { std::snprintf(report, cap, "headers mismatch: %s", ir.detail); return 0; }
        std::vector<AnchorResult> res;
        AnchorSummary s;
        resolve_all(base, size, res, s, false, 0);
        char why[700];
        const std::uint8_t* blk = resolve_clock(base, size, s.text_lo, s.text_hi, true, why, sizeof why);
        if (blk && clock_rva) *clock_rva = static_cast<std::uint32_t>(blk - base);
        std::snprintf(report, cap, "clock: %s%s", blk ? "" : "NOT RESOLVED: ", why);
        vfs::Engine e;
        const bool ok = vfs::derive(vfs_anchors(res), base, size, s.text_lo, s.text_hi, e);
        if (vfs_ok) *vfs_ok = ok ? 1 : 0;
        appendf(report, cap, "\n    vfs: %s (sizeof(Relative) 0x%x, ctor rva 0x%llx)", e.why, e.dev_size,
                ok ? static_cast<long long>(reinterpret_cast<const std::uint8_t*>(e.ctor) - base) : -1ll);
        return blk && ok ? 1 : 0;
    } catch (...) { return -2; }
}
int t_objects_resolve(const std::uint8_t* base, std::size_t size, std::uint32_t* type_rva, std::uint32_t* elem_rva,
                      int* text_ok, char* report, std::size_t cap) {
    try {
        if (type_rva) *type_rva = 0;
        if (elem_rva) *elem_rva = 0;
        if (text_ok) *text_ok = 0;
        identity::Report ir;
        identity::check_headers(base, size, ir);
        if (!ir.headers_ok) { std::snprintf(report, cap, "headers mismatch: %s", ir.detail); return 0; }
        std::vector<AnchorResult> res;
        AnchorSummary s;
        resolve_all(base, size, res, s, false, 0);
        const ObjectSetup o = derive_objects(res, s.text_lo, s.text_hi, base, report, cap);
        if (type_rva && o.type) *type_rva = static_cast<std::uint32_t>(static_cast<const std::uint8_t*>(o.type) - base);
        if (elem_rva && o.elem) *elem_rva = static_cast<std::uint32_t>(static_cast<const std::uint8_t*>(o.elem) - base);
        if (text_ok) *text_ok = o.text_ok ? 1 : 0;
        return o.type && o.text_ok ? 1 : 0;
    } catch (...) { return -2; }
}
// Configures the object store (unconfigured again afterwards: only for the offline self-test), converts `call`
// and passes it to fn.
int t_objects_call(const void* type, const void* elem, int text_ok, g6_native_call* call,
                   void (*fn)(g6_native_call*, void*), void* user) {
    objects::configure(type, elem, text_ok != 0);
    g6_status st;
    {
        objects::CallObjects o;
        st = o.prepare(call);
        if (st == G6_OK && fn) fn(call, user);
    }
    objects::configure(nullptr, nullptr, false);
    return static_cast<int>(st);
}
void t_objects_stats(std::uint32_t* strings, std::uint32_t* texts, std::uint32_t* temporaries, std::size_t* bytes) {
    const objects::Stats st = objects::stats();
    if (strings) *strings = st.strings;
    if (texts) *texts = st.texts;
    if (temporaries) *temporaries = st.temporaries;
    if (bytes) *bytes = st.bytes;
}
int t_vfs_map_path(const char* host, const char* map, char* out, std::size_t cap) {
    const char* why = "";
    return vfs::map_path(host, map, out, cap, &why) ? 1 : 0;
}
int t_vfs_mount_fake(void* ctor, void* init, void* mount_as, const void* rel_vtable, void* mount_table_slot, std::uint32_t dev_size,
                     const char* root, const char* mp, std::uint8_t* dev_mem, char* why, std::size_t cap) {
    vfs::Engine e;
    e.ctor = reinterpret_cast<vfs::CtorFn>(ctor);
    e.init = reinterpret_cast<vfs::InitFn>(init);
    e.mount_as = reinterpret_cast<vfs::MountAsFn>(mount_as);
    e.rel_vtable = rel_vtable;
    e.mount_table = static_cast<std::uint8_t*>(mount_table_slot);
    e.dev_size = dev_size;
    e.ok = true;
    return static_cast<int>(vfs::mount_one(e, root, mp, dev_mem, why, cap));
}

int t_guard_classify(int v6, const std::uint8_t* a) {
    return static_cast<int>(v6 ? guard::classify_v6(a) : guard::classify_v4(a));
}
int t_guard_trips(int c, std::uint32_t state) { return guard::trips(static_cast<guard::AddrClass>(c), state) ? 1 : 0; }
int t_guard_gate_run(const int* ops, const std::uint64_t* t, std::size_t n, int* out) {
    guard::Gate g;
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = -1;
        switch (ops[i]) {
        case 0: g.set_attested(false); break;
        case 1: g.set_attested(true); break;
        case 2: g.scan_clean(t[i]); break;
        case 3: g.scan_failed(); break;
        case 4: out[i] = g.trip() ? 1 : 0; break;
        case 5: out[i] = g.open(t[i]) ? 1 : 0; break;
        default: return 0;
        }
    }
    return 1;
}
int t_guard_scan_self(std::uint32_t* own, std::uint32_t* trip, unsigned long* err) {
    const guard::ScanResult r = guard::scan_process(GetCurrentProcessId());
    if (own) *own = r.own_rows;
    if (trip) *trip = r.tripping;
    if (err) *err = r.error;
    return r.ok ? 1 : 0;
}

// Teardown's plugin sequence with fake plugins appended after the real ones: queue the stop event, optionally
// run one scheduler tick on this thread (acting as the script thread), then stop the rest and unload.
int t_plugin_stop_run(const g6_plugin_stop_fn* stops, const g6_plugin_unload_fn* unloads, std::size_t n, int tick,
                      std::uint64_t now_ms) {
    const std::size_t first = g_nplugins;
    if (n == 0 || first + n > sizeof g_plugins / sizeof g_plugins[0]) return -1;
    for (std::size_t i = 0; i < n; ++i) {
        Plugin& p = g_plugins[first + i];
        p = Plugin{};
        std::snprintf(p.name, sizeof p.name, "fake%zu", i);
        p.stop = stops ? stops[i] : nullptr;
        p.unload = unloads ? unloads[i] : nullptr;
        p.loaded = true;
    }
    g_nplugins = first + n;
    const int queued = stop_pending(first) && request_stop_event() ? 1 : 0;
    if (tick) t_sched_tick(now_ms);
    stop_and_unload_plugins(first);
    t_sched_tick(now_ms);   // frees the stop script's slot (pending delete)
    for (std::size_t i = first; i < g_nplugins; ++i) g_plugins[i] = Plugin{};
    g_nplugins = first;
    return queued;
}

void t_thread_fields(const std::uint8_t* thread, std::uint32_t* name, std::uint32_t* state, std::uint32_t* id) {
    const ThreadFields f = read_thread_fields(thread);
    if (name) *name = f.name;
    if (state) *state = f.state;
    if (id) *id = f.id;
}
void* t_binder_create(int mode, std::uint32_t hash, std::uint32_t observe_ms, std::uint32_t absent_ms) {
    if (mode < 0 || mode > 2) return nullptr;
    auto* b = new (std::nothrow) bind::Binder();
    if (!b) return nullptr;
    bind::Config c;
    c.mode = static_cast<bind::Mode>(mode);
    c.hash = hash;
    if (observe_ms) c.observe_ms = observe_ms;
    if (absent_ms) c.absent_ms = absent_ms;
    b->configure(c);
    return b;
}
int t_binder_run(void* b, std::uint32_t id, std::uint32_t name, std::uint8_t state, std::uint64_t now_ms, std::uint32_t* gen,
                 std::uint32_t* bound) {
    auto* x = static_cast<bind::Binder*>(b);
    const bind::Decision d = x->on_run(id, name, state, now_ms);
    if (gen) *gen = d.generation;
    if (bound) *bound = x->bound_id();
    return d.tick ? 1 : 0;
}
void t_binder_counts(void* b, std::uint32_t* binds, std::uint32_t* unbinds, std::uint32_t* gone, std::uint32_t* tracked) {
    const auto* x = static_cast<bind::Binder*>(b);
    const bind::Binder::Counts c = x->counts();
    if (binds) *binds = c.binds;
    if (unbinds) *unbinds = c.unbinds;
    if (gone) *gone = c.gone;
    if (tracked) *tracked = x->tracked();
}
void t_binder_destroy(void* b) { delete static_cast<bind::Binder*>(b); }

int t_rbf0_check(const std::uint8_t* p, std::size_t n, char* root, std::size_t rootcap, char* why, std::size_t whycap) {
    ui_content::RbfInfo info;
    char w[200] = {};
    const bool ok = ui_content::rbf0_validate(p, n, info, w, sizeof w);
    if (root && rootcap) std::snprintf(root, rootcap, "%s", info.root);
    if (why && whycap) std::snprintf(why, whycap, "%s", w);
    return ok ? 1 : 0;
}
int t_ui_name32(const char* rel, std::uint32_t* name32, char* why, std::size_t cap) {
    std::uint32_t h = 0;
    const bool ok = ui_content::name32_of_path(rel, h, why, cap);
    if (name32) *name32 = h;
    return ok ? 1 : 0;
}
int t_ui_content_resolve(const std::uint8_t* base, std::size_t size, std::uint32_t* load_rva, std::uint32_t* store_rva,
                         std::uint32_t* bits_rva, char* report, std::size_t cap) {
    try {
        if (load_rva) *load_rva = 0;
        if (store_rva) *store_rva = 0;
        if (bits_rva) *bits_rva = 0;
        identity::Report ir;
        identity::check_headers(base, size, ir);
        if (!ir.headers_ok) { std::snprintf(report, cap, "headers mismatch: %s", ir.detail); return 0; }
        std::vector<AnchorResult> res;
        AnchorSummary s;
        resolve_all(base, size, res, s, false, 0);
        ui_content::Engine e;
        const bool ok = ui_content::derive(ui_content_anchors(res), base, size, s.text_lo, s.text_hi, false, e);
        std::snprintf(report, cap, "%s", e.why);
        if (ok) {
            if (load_rva) *load_rva = static_cast<std::uint32_t>(static_cast<const std::uint8_t*>(e.load) - base);
            if (store_rva) *store_rva = static_cast<std::uint32_t>(e.store - base);
            if (bits_rva) *bits_rva = static_cast<std::uint32_t>(reinterpret_cast<const std::uint8_t*>(e.resource_bits) - base);
        }
        return ok ? 1 : 0;
    } catch (...) { return -2; }
}
const volatile int* g_fake_gate_flag = nullptr;
bool fake_gate() noexcept { return g_fake_gate_flag && *g_fake_gate_flag != 0; }
int t_ui_content_start_fake(void* load, const std::uint8_t* store, const std::uint32_t* const* bits, const wchar_t* mods_root,
                            const volatile int* gate_flag, char* report, std::size_t cap) {
    ui_content::Engine e;
    e.load = load;
    e.store = store;
    e.resource_bits = bits;
    e.ok = load && store && bits;
    std::snprintf(e.why, sizeof e.why, "%s", e.ok ? "test engine" : "test engine incomplete");
    g_fake_gate_flag = gate_flag;
    return static_cast<int>(ui_content::start(e, mods_root, &fake_gate, report, cap));
}
void t_ui_content_stop(void) { ui_content::stop("test"); }
void t_ui_content_stats(std::uint32_t* files, std::uint32_t* subs, std::uint32_t* falls, std::uint32_t* calls, std::uint32_t* faults) {
    const ui_content::Stats st = ui_content::stats();
    if (files) *files = st.files;
    if (subs) *subs = st.substitutions;
    if (falls) *falls = st.fallbacks;
    if (calls) *calls = st.calls;
    if (faults) *faults = st.faults;
}

std::uint32_t t_input_setup(int force_focus, std::uintptr_t page_address) {
    static bool started = false;
    if (!started) {
        started = true;
        input::Config ic;
        ic.on_script_thread = input_on_script_thread;
        ic.owner = input_owner;
        ic.xinput = false;   // the self-test must not depend on the machine's pads
        input::start(ic);
    }
    return input::test_setup(force_focus, page_address);
}
void t_input_tick(std::uint64_t now_ms, int (*scripts)(void*), void* user) {
    g_tick_tid.store(GetCurrentThreadId());
    input::tick_begin(now_ms);
    if (scripts) scripts(user);
    input::tick_end();
    g_tick_tid.store(0);
}
void t_input_set_key(std::uint32_t vk, int down) { input::test_set_key(vk, down); }
void t_input_stop(void) { input::stop(); }
int t_vehicle_wire(const std::uint8_t* base, std::size_t size, int enable, char* report, std::size_t cap) {
    try {
        identity::Report ir;
        identity::check_headers(base, size, ir);
        if (!ir.headers_ok) { std::snprintf(report, cap, "headers mismatch: %s", ir.detail); return -1; }
        std::vector<AnchorResult> res;
        AnchorSummary s;
        resolve_all(base, size, res, s, false, 0);
        vehicle_wire(base, size, s.text_lo, s.text_hi);
        drivetrain::Config cfg = g_cfg.dt;
        const bool started = drivetrain_start(enable != 0, cfg);
        std::snprintf(report, cap, "sites: %s; vehicle readers %s; drivetrain %s (%s)", g_dt_sites.why,
                      vehicle::bound() ? "bound" : "NOT bound", started ? "started" : "not started", started ? "-" : g_dt_reason);
        return started ? 1 : 0;
    } catch (...) { return -2; }
}
void t_vehicle_unwire(void) { vehicle_unwire("self-test"); }

int t_draw_resolve(const std::uint8_t* base, std::size_t size, std::uint32_t rvas[4], char* report, std::size_t cap) {
    try {
        for (int i = 0; i < 4; ++i) rvas[i] = 0;
        identity::Report ir;
        identity::check_headers(base, size, ir);
        if (!ir.headers_ok) { std::snprintf(report, cap, "headers mismatch: %s", ir.detail); return 0; }
        std::vector<AnchorResult> res;
        AnchorSummary s;
        resolve_all(base, size, res, s, false, 0);
        const draw::Anchors a = draw_anchors(res);
        const bool ok = draw::derive(a, s.text_lo, s.text_hi, report, cap);
        if (ok) {
            rvas[0] = static_cast<std::uint32_t>(a.texture_create - base);
            rvas[1] = static_cast<std::uint32_t>(a.texture_release - base);
            rvas[2] = static_cast<std::uint32_t>(a.queue_sprite - base);
            rvas[3] = static_cast<std::uint32_t>(a.unlock_fn - base);
        }
        return ok ? 1 : 0;
    } catch (...) { return -2; }
}
int t_draw_engine_test(char* report, std::size_t cap) { return draw::self_test(report, cap); }
int t_inventory_wire(const std::uint8_t* base, std::size_t size, int enable, char* report, std::size_t cap) {
    try {
        identity::Report ir;
        identity::check_headers(base, size, ir);
        if (!ir.headers_ok) { std::snprintf(report, cap, "headers mismatch: %s", ir.detail); return -1; }
        const bool keep = g_cfg.inventory_enable;
        g_cfg.inventory_enable = enable != 0;
        inventory_wire(base, size);
        g_cfg.inventory_enable = keep;
        g6_inventory_status st{};
        st.size = sizeof st;
        inventory::table()->status(&st);
        std::snprintf(report, cap, "%s (money %u, garage %u, natives %u)", st.reason, st.money_ok, st.garage_ok, st.natives_ok);
        return inventory::available() ? 1 : 0;
    } catch (...) { return -2; }
}
int t_ui_apps_wire(const std::uint8_t* base, std::size_t size, char* report, std::size_t cap) {
    const uiapps::BindResult r = uiapps::bind(base, size, m::kGameBuild);
    std::snprintf(report, cap, "reads %s, calls %s%s%s", r.reads ? "bound" : "NOT bound", r.calls ? "bound" : "NOT bound",
                  r.why[0] ? ": " : "", r.why);
    return (r.reads ? 1 : 0) | (r.calls ? 2 : 0);
}
void t_ui_apps_unwire(void) { uiapps::unbind(); }

const g6rt_test_api g_test_api = {
    sizeof(g6rt_test_api), t_decode, t_scan, t_build, t_hook_create, t_hook_enable, t_hook_disable, t_hook_destroy,
    t_hook_info, t_verify_selfid, t_check_image, t_resolve_anchors, t_verify_handlers, t_sched_tick,
    t_clock_find_load, t_clock_mix, t_resolve_engine, t_vfs_map_path, t_vfs_mount_fake,
    t_guard_classify, t_guard_trips, t_guard_gate_run, t_guard_scan_self,
    t_rip_in_range, t_guarded_len, t_hook_freeze_info, t_plugin_stop_run,
    t_thread_fields, t_binder_create, t_binder_run, t_binder_counts, t_binder_destroy,
    t_objects_resolve, t_objects_call, t_objects_stats,
    t_rbf0_check, t_ui_name32, t_ui_content_resolve, t_ui_content_start_fake, t_ui_content_stop, t_ui_content_stats,
    t_input_setup, t_input_tick, t_input_set_key, t_input_stop,
    t_vehicle_wire, t_vehicle_unwire,
    t_draw_resolve, t_draw_engine_test,
    t_inventory_wire,
    t_ui_apps_wire, t_ui_apps_unwire,
};

} // namespace
} // namespace g6rt

// ---------------------------------------------------------------------- exports
extern "C" {

G6_EXPORT const g6_host_api* G6_CALL g6_get_host_api(void) { return g6rt::host_api(); }

G6_EXPORT const char* G6_CALL g6_status_str(g6_status s) {
    switch (s) {
    case G6_OK: return "ok";
    case G6_E_INVALID_ARG: return "invalid argument";
    case G6_E_UNKNOWN_NATIVE: return "unknown native";
    case G6_E_UNVERIFIED_NATIVE: return "unverified native";
    case G6_E_TOO_MANY_ARGS: return "too many arguments";
    case G6_E_NOT_ON_SCRIPT_THREAD: return "not on script thread";
    case G6_E_UNSUPPORTED_BUILD: return "unsupported game build";
    case G6_E_ONLINE_SESSION: return "online session (refused)";
    case G6_E_NOT_IMPLEMENTED: return "not implemented";
    case G6_E_NO_SUCH_ANCHOR: return "no such anchor";
    case G6_E_NOT_FOUND: return "not found";
    case G6_E_BAD_DATA: return "bad data";
    case G6_E_IO: return "file read or write failed";
    default: return "internal error";
    }
}

// The mock-only entry points exist in the shared header; the real runtime rejects them.
G6_EXPORT g6_status G6_CALL g6_mock_register_native(uint64_t, g6_mock_native_fn, void*) { return G6_E_NOT_IMPLEMENTED; }
G6_EXPORT g6_status G6_CALL g6_mock_step(uint32_t) { return G6_E_NOT_IMPLEMENTED; }
G6_EXPORT int32_t G6_CALL g6_mock_ui_frame(void) { return -1; }
G6_EXPORT const char* G6_CALL g6_mock_ui_transcript(void) { return ""; }
G6_EXPORT g6_status G6_CALL g6_mock_ui_click(const char*) { return G6_E_NOT_IMPLEMENTED; }
G6_EXPORT g6_status G6_CALL g6_mock_ui_set(const char*, const char*) { return G6_E_NOT_IMPLEMENTED; }
G6_EXPORT void G6_CALL g6_mock_ui_set_menu_open(int32_t) {}
G6_EXPORT int32_t G6_CALL g6_mock_ui_pending(void) { return 0; }
G6_EXPORT int32_t G6_CALL g6_mock_ui_errors(void) { return 0; }
G6_EXPORT int32_t G6_CALL g6_mock_ui_registered(void) { return 0; }
G6_EXPORT g6_status G6_CALL g6_mock_input_set_pad(uint32_t, const g6_pad_state*) { return G6_E_NOT_IMPLEMENTED; }
G6_EXPORT g6_status G6_CALL g6_mock_input_set_key(uint32_t, int32_t) { return G6_E_NOT_IMPLEMENTED; }
G6_EXPORT void G6_CALL g6_mock_input_set_gate(uint32_t) {}
G6_EXPORT g6_status G6_CALL g6_mock_input_config(const char*) { return G6_E_NOT_IMPLEMENTED; }
G6_EXPORT void G6_CALL g6_mock_input_page(int32_t) {}
G6_EXPORT void* G6_CALL g6_mock_input_page_ptr(void) { return nullptr; }
G6_EXPORT void G6_CALL g6_mock_input_page_version(uint32_t) {}
G6_EXPORT void G6_CALL g6_mock_input_page_tap(uint32_t) {}
G6_EXPORT uint32_t G6_CALL g6_mock_input_disables(void) { return 0; }
G6_EXPORT void G6_CALL g6_mock_input_reset(void) {}

// Result of the background init (G6_OK, G6_E_UNSUPPORTED_BUILD, ...).
__declspec(dllexport) g6_status G6_CALL g6rt_init_status(void) { return static_cast<g6_status>(g6rt::g_init_status.load()); }

// Orderly stop: plugin ticks off, Run bytes restored, plugins' g6_plugin_unload called.
// The runtime DLL and the trampoline stay mapped (a thread may still be returning through them).
__declspec(dllexport) void G6_CALL g6rt_runtime_shutdown(void) { g6rt::teardown("g6rt_runtime_shutdown"); }

__declspec(dllexport) const g6rt_test_api* G6_CALL g6rt_get_test_api(void) { return &g6rt::g_test_api; }

} // extern "C"

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(inst);
    DWORD n = GetModuleFileNameW(inst, g6rt::g_dir, static_cast<DWORD>(sizeof g6rt::g_dir / sizeof g6rt::g_dir[0]));
    while (n > 0 && g6rt::g_dir[n - 1] != L'\\' && g6rt::g_dir[n - 1] != L'/') --n;
    if (n > 0) g6rt::g_dir[n - 1] = 0;
    wchar_t env[8];
    if (GetEnvironmentVariableW(L"G6RT_NO_AUTOSTART", env, 8) > 0) return TRUE;  // offline self-test
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
    HANDLE t = CreateThread(nullptr, 0, g6rt::init_thread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    return TRUE;
}
