// Input layer of gta6mod_runtime.dll: host sampling around the shared engine (g6_input_engine.h). sdk/docs/input.md.
//
// Sources, sampled once per script tick in tick_begin (nothing else polls the host):
//   XInput   xinput1_4.dll (else xinput9_1_0.dll, xinput1_3.dll), loaded dynamically. Only slots known to hold a pad
//            are asked on the script thread; empty slots are asked once a second by a watcher thread, because a
//            query of an empty slot can take tens of ms (LarpCity measured ~67 ms) and must not stall a frame.
//   page     LarpCity's shared input page v2 (docs/larp_input_page_v2.md) when it is mapped and carries the
//            extension: its OR of every host pad's buttons and host pad 0's axes (SDL and PlayStation HID pads
//            included, which XInput does not see), and the keys LarpCity read. Claims and injection go there too.
//   keys     without the page: GetAsyncKeyState for the keys some binding uses (or key_down asked about), only while
//            this process owns the foreground window.
#include "input.hpp"

#include "g6_input_engine.h"
#include "log.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <new>

namespace g6rt::input {
namespace {

struct XState {   // XINPUT_STATE without <xinput.h>
    DWORD packet;
    WORD buttons;
    BYTE lt, rt;
    SHORT lx, ly, rx, ry;
};
using XGetFn = DWORD(WINAPI*)(DWORD, XState*);

constexpr DWORD kEmptySlotRecheckMs = 1000;
constexpr ULONGLONG kPageProbeMs = 1000;
constexpr ULONGLONG kSaveDelayMs = 5000;

Config g_cfg;
std::atomic<bool> g_started{ false };
SRWLOCK g_lock = SRWLOCK_INIT;
g6ie_engine* g_e = nullptr;
wchar_t g_ini[1100] = {};

XGetFn g_xget = nullptr;
std::atomic<std::uint32_t> g_xmask{ 0 };   // slots that held a pad when last asked
const char* g_xdll = "";

std::uint8_t g_asked[256] = {};            // keys key_down asked about (kept in the snapshot from then on)
std::uint8_t g_interest[256] = {};

g6ie_vpage* g_page = nullptr;
std::uintptr_t g_page_addr = static_cast<std::uintptr_t>(G6IE_PAGE_ADDRESS);
ULONGLONG g_page_next_probe = 0;
bool g_page_logged_absent = false;
g6ie_page_writer g_pw{};
bool g_claims_logged = false, g_inject_logged = false, g_keymap_logged = false;
g6_pad_state g_page_pad{};                 // the last consistent page read (kept when a read is torn)
std::uint8_t g_page_keys[256] = {};
std::uint32_t g_page_torn = 0;

bool g_stopped = false;
std::uint64_t g_last_ms = 0;
ULONGLONG g_unsaved_since = 0;

int g_force_focus = -1;                    // test: -1 real check
bool g_test_keys_on = false;
std::uint8_t g_test_keys[256] = {};

struct Shared {
    Shared() { AcquireSRWLockShared(&g_lock); }
    ~Shared() { ReleaseSRWLockShared(&g_lock); }
};
struct Excl {
    Excl() { AcquireSRWLockExclusive(&g_lock); }
    ~Excl() { ReleaseSRWLockExclusive(&g_lock); }
};

bool focused() noexcept {
    if (g_force_focus >= 0) return g_force_focus != 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

bool on_script_thread() noexcept { return !g_cfg.on_script_thread || g_cfg.on_script_thread(); }

// ---------------------------------------------------------------- XInput
void load_xinput() noexcept {
    for (const char* dll : { "xinput1_4.dll", "xinput9_1_0.dll", "xinput1_3.dll" }) {
        HMODULE m = LoadLibraryExA(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) continue;
        auto fn = reinterpret_cast<XGetFn>(reinterpret_cast<void*>(GetProcAddress(m, "XInputGetState")));
        if (fn) { g_xget = fn; g_xdll = dll; return; }
        FreeLibrary(m);
    }
}

DWORD WINAPI empty_slot_watcher(void*) {
    for (;;) {
        for (DWORD s = 0; s < G6_INPUT_MAX_PADS; ++s) {
            if (g_xmask.load(std::memory_order_relaxed) & (1u << s)) continue;
            XState st{};
            if (g_xget(s, &st) == ERROR_SUCCESS) g_xmask.fetch_or(1u << s);
        }
        Sleep(kEmptySlotRecheckMs);
    }
}

float stick(SHORT v) noexcept { const float f = static_cast<float>(v) / 32767.f; return f < -1.f ? -1.f : f; }

void sample_xinput(g6ie_raw& raw) noexcept {
    if (!g_xget) return;
    const std::uint32_t mask = g_xmask.load(std::memory_order_relaxed);
    for (DWORD s = 0; s < G6_INPUT_MAX_PADS; ++s) {
        if (!(mask & (1u << s))) continue;
        XState st{};
        if (g_xget(s, &st) != ERROR_SUCCESS) { g_xmask.fetch_and(~(1u << s)); continue; }
        g6_pad_state& p = raw.pads[s];
        p.connected = 1;
        p.sequence = st.packet;
        p.buttons = st.buttons & 0xF3FFu;   // no Guide / reserved bits
        p.lt = static_cast<float>(st.lt) / 255.f;
        p.rt = static_cast<float>(st.rt) / 255.f;
        p.lx = stick(st.lx); p.ly = stick(st.ly); p.rx = stick(st.rx); p.ry = stick(st.ry);
    }
}

// ---------------------------------------------------------------- page
// Mapped, committed, read-write, 4 KiB from the address, not a guard page; then the spec's header checks.
bool page_mapped(std::uintptr_t at) noexcept {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof mbi)) return false;
    const DWORD prot = mbi.Protect & 0xFF;
    const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
           (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE) && end >= at + sizeof(g6ie_page);
}

void probe_page(bool force) noexcept {
    if (!g_cfg.page || g_page) return;
    const ULONGLONG now = GetTickCount64();
    if (!force && now < g_page_next_probe) return;
    g_page_next_probe = now + kPageProbeMs;
    if (page_mapped(g_page_addr) && g6ie_page_ok(reinterpret_cast<g6ie_vpage*>(g_page_addr))) {
        g_page = reinterpret_cast<g6ie_vpage*>(g_page_addr);
        g_pw = g6ie_page_writer{};
        g_page_pad = g6_pad_state{};
        g_page_pad.size = sizeof g_page_pad;
        std::memset(g_page_keys, 0, sizeof g_page_keys);
        G6LOG_I("input: LarpCity input page v2 found at 0x%llx (ext_version %u): pads and keys from the page; claims and "
                "injection available", static_cast<unsigned long long>(g_page_addr), g_page->ext_version);
    } else if (!g_page_logged_absent) {
        g_page_logged_absent = true;
        G6LOG_I("input: no LarpCity input page v2 at 0x%llx (needs LARP_TRAINER=1 and a LarpCity with the extension): "
                "claiming and injection unavailable; pads from XInput, keys from GetAsyncKeyState; probing again every %llu ms",
                static_cast<unsigned long long>(g_page_addr), static_cast<unsigned long long>(kPageProbeMs));
    }
}

void clear_page() noexcept {
    if (!g_page || !g6ie_page_ok(g_page)) return;
    g6ie_engine* e = g_e;
    for (std::uint32_t& w : e->pc_keys) w = 0;
    e->pc_buttons = e->pc_flags = 0;
    g6ie_page_write_claims(g_page, e, &g_pw);
    g6_pad_state none{};
    none.size = sizeof none;
    g6ie_page_write_inject(g_page, &none, 0, &g_pw);
}

// ---------------------------------------------------------------- ini
bool read_file(const wchar_t* path, char** out) noexcept {
    *out = nullptr;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(f, &sz) && sz.QuadPart >= 0 && sz.QuadPart < (1 << 20);
    char* buf = ok ? new (std::nothrow) char[static_cast<std::size_t>(sz.QuadPart) + 1] : nullptr;
    DWORD got = 0;
    ok = buf && ReadFile(f, buf, static_cast<DWORD>(sz.QuadPart), &got, nullptr) && got == sz.QuadPart;
    CloseHandle(f);
    if (!ok) { delete[] buf; return false; }
    buf[got] = 0;
    *out = buf;
    return true;
}

g6_status load_locked() noexcept {
    if (!g_ini[0]) return G6_E_NOT_IMPLEMENTED;
    char* text = nullptr;
    if (!read_file(g_ini, &text)) return G6_E_INVALID_ARG;
    char err[200];
    const std::uint32_t bad = g6ie_ini_parse(g_e, text, err, sizeof err);
    delete[] text;
    if (bad) G6LOG_W("input: %ls: %u bad line(s) skipped; first: %s", g_ini, bad, err);
    G6LOG_I("input: %ls read: %u binding line(s), %u claim_actions line(s)", g_ini, g_e->nov, g_e->ncm);
    return G6_OK;
}

g6_status save_locked() noexcept {
    if (!g_ini[0]) return G6_E_NOT_IMPLEMENTED;
    static char buf[1 << 17];
    const std::size_t n = g6ie_ini_write(g_e, buf, sizeof buf);
    if (!n) return G6_E_INTERNAL;
    wchar_t tmp[1200];
    std::swprintf(tmp, 1200, L"%ls.tmp", g_ini);
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return G6_E_INVALID_ARG;
    DWORD put = 0;
    const bool ok = WriteFile(f, buf, static_cast<DWORD>(n), &put, nullptr) && put == n;
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp, g_ini, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(tmp); return G6_E_INTERNAL; }
    g_e->unsaved = 0;
    g_unsaved_since = 0;
    return G6_OK;
}

// ---------------------------------------------------------------- API
#define G6IN_READY() do { if (!g_started.load(std::memory_order_acquire)) return G6_E_NOT_IMPLEMENTED; } while (0)
#define G6IN_SCRIPT() do { G6IN_READY(); if (!on_script_thread()) return G6_E_NOT_ON_SCRIPT_THREAD; } while (0)

g6_status G6_CALL a_frame_info(g6_input_frame* out) {
    G6IN_SCRIPT();
    if (!out || out->size < sizeof(g6_input_frame)) return G6_E_INVALID_ARG;
    Shared l;
    out->gate = g_e->gate | (g6ie_modal_count(g_e) ? G6_INPUT_GATE_MODAL : 0u);
    out->pads = 0;
    for (std::uint32_t s = 0; s < G6_INPUT_MAX_PADS; ++s) if (g_e->raw.pads[s].connected) out->pads |= 1u << s;
    out->sources = (g_xget ? G6_INPUT_SOURCE_XINPUT : 0u) | G6_INPUT_SOURCE_KEYBOARD | (g_page ? G6_INPUT_SOURCE_PAGE : 0u);
    out->frame = g_e->frame;
    out->time_ms = g_e->time_ms;
    return G6_OK;
}
g6_status G6_CALL a_pad_state(std::uint32_t slot, g6_pad_state* out) {
    G6IN_SCRIPT();
    Shared l;
    return g6ie_pad_state(g_e, slot, out);
}
std::int32_t G6_CALL a_key_down(std::uint32_t vk) {
    if (!g_started.load(std::memory_order_acquire) || !on_script_thread() || vk > 255) return 0;
    Excl l;
    if (g_interest[vk]) return g_e->raw.keys[vk] ? 1 : 0;
    g_asked[vk] = 1;   // in the snapshot from the next tick on; read once now
    if (g_e->gate) return 0;
    if (g_page) return g_page_keys[vk];
    if (g_test_keys_on) return g_test_keys[vk];
    return GetAsyncKeyState(static_cast<int>(vk)) < 0 ? 1 : 0;
}
g6_status G6_CALL a_register(const g6_input_action_desc* d, g6_input_action* out) {
    G6IN_READY();
    char err[160];
    Excl l;
    const g6_status st = g6ie_register(g_e, d, g_cfg.owner ? g_cfg.owner() : nullptr, out, err, sizeof err);
    if (st != G6_OK) G6LOG_W("input: action_register('%s'): %s", d && d->name ? d->name : "?", err);
    return st;
}
g6_status G6_CALL a_find(const char* name, g6_input_action* out) { G6IN_READY(); Excl l; return g6ie_find(g_e, name, out); }
g6_status G6_CALL a_unregister(g6_input_action a) { G6IN_READY(); Excl l; return g6ie_unregister(g_e, a); }
g6_status G6_CALL a_state(g6_input_action a, g6_input_action_state* out) {
    G6IN_SCRIPT();
    Shared l;
    return g6ie_state(g_e, a, out);
}
g6_status G6_CALL a_bindings(g6_input_action a, char* buf, std::size_t cap) { G6IN_READY(); Shared l; return g6ie_bindings_text(g_e, a, buf, cap); }
g6_status G6_CALL a_rebind(g6_input_action a, const char* text) {
    G6IN_READY();
    char err[160] = {};
    Excl l;
    const g6_status st = g6ie_rebind(g_e, a, text, err, sizeof err);
    if (st != G6_OK && err[0]) G6LOG_W("input: rebind: %s", err);
    return st;
}
g6_status G6_CALL a_load(void) { G6IN_READY(); Excl l; return load_locked(); }
g6_status G6_CALL a_save(void) { G6IN_READY(); Excl l; return save_locked(); }
g6_status G6_CALL a_claim(g6_input_action a, std::int32_t active) { G6IN_READY(); Excl l; return g6ie_claim_set(g_e, a, active); }
std::uint32_t G6_CALL a_caps(void) {
    if (!g_started.load(std::memory_order_acquire)) return 0;
    Shared l;
    return (g_page ? (G6_INPUT_CAP_CLAIM_PAGE | G6_INPUT_CAP_INJECT) : 0u) |
           (g_page && g6ie_page_ext(g_page) >= 2 ? (G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_KEY_TAPS) : 0u) |
           (g_e->ncm ? G6_INPUT_CAP_CLAIM_DISABLE : 0u);
}
g6_status G6_CALL a_inject(const char* source, const g6_pad_state* st) {
    G6IN_SCRIPT();
    Excl l;
    if (!g_page) return G6_E_NOT_IMPLEMENTED;
    return g6ie_inject_set(g_e, source, st, g_e->frame);
}

g6_status G6_CALL a_modal_set(const char* owner, std::int32_t active) {
    G6IN_READY();
    void* plugin = g_cfg.owner ? g_cfg.owner() : nullptr;
    Excl l;
    const g6_status st = g6ie_modal_set(g_e, owner, active, plugin);
    if (st == G6_E_INTERNAL) G6LOG_W("input: modal_set('%s'): %u owners already hold the modal", owner, G6_INPUT_MAX_MODALS);
    return st;
}
std::int32_t G6_CALL a_modal_held(const char* owner) {
    if (!g_started.load(std::memory_order_acquire)) return 0;
    Shared l;
    return g6ie_modal_held(g_e, owner);
}

g6_status G6_CALL a_keymap_set(const char* owner, std::int32_t active) {
    G6IN_READY();
    void* plugin = g_cfg.owner ? g_cfg.owner() : nullptr;
    Excl l;
    const g6_status st = g6ie_keymap_set(g_e, owner, active, plugin);
    if (st == G6_E_INTERNAL) G6LOG_W("input: host_keymap_set('%s'): %u owners already hold it", owner, G6_INPUT_MAX_KEYMAP_HOLDS);
    else if (st == G6_OK) G6LOG_D("input: host keymap %s by '%s' (%d holder(s))", active ? "held" : "given back", owner, g6ie_keymap_held(g_e, nullptr));
    return st;
}
std::int32_t G6_CALL a_keymap_held(const char* owner) {
    if (!g_started.load(std::memory_order_acquire)) return 0;
    Shared l;
    return g6ie_keymap_held(g_e, owner);
}

const g6_input_api g_api = {
    sizeof(g6_input_api), G6_INPUT_ABI_MAJOR, G6_INPUT_ABI_MINOR,
    a_frame_info, a_pad_state, a_key_down,
    a_register, a_find, a_unregister, a_state, a_bindings, a_rebind,
    a_load, a_save,
    a_claim, a_caps, a_inject,
    a_modal_set, a_modal_held,
    a_keymap_set, a_keymap_held,
};

// Before start (or when the engine could not be allocated) every call returns G6_E_NOT_IMPLEMENTED (or 0).
} // namespace

void start(const Config& cfg) noexcept {
    if (g_started.load()) return;
    g_cfg = cfg;
    g_e = new (std::nothrow) g6ie_engine;
    if (!g_e) { G6LOG_E("input: out of memory; the input layer stays off"); return; }
    g6ie_init(g_e);
    if (cfg.ini_path) std::swprintf(g_ini, 1100, L"%ls", cfg.ini_path);
    if (cfg.xinput) {
        load_xinput();
        if (g_xget) {
            HANDLE t = CreateThread(nullptr, 0, empty_slot_watcher, nullptr, 0, nullptr);
            if (t) CloseHandle(t);
            else { G6LOG_W("input: empty-slot watcher not started; XInput pads are not detected"); }
            G6LOG_I("input: XInput from %s (connected slots asked once per tick; empty slots once a second by a watcher)", g_xdll);
        } else {
            G6LOG_W("input: no XInput DLL loaded: PAD_ bindings see only the LarpCity page's pad");
        }
    }
    {
        Excl l;
        if (g_ini[0]) {
            const g6_status st = load_locked();
            if (st == G6_E_INVALID_ARG) G6LOG_I("input: %ls not there yet; written once a mod registers an action", g_ini);
        }
        probe_page(true);
    }
    g_started.store(true, std::memory_order_release);
}

const g6_input_api* api() noexcept { return &g_api; }

void tick_begin(std::uint64_t game_ms) noexcept {
    if (!g_started.load(std::memory_order_acquire)) return;
    Excl l;
    g_last_ms = game_ms;
    probe_page(false);
    if (g_page && !g6ie_page_ok(g_page)) {
        G6LOG_W("input: the LarpCity page lost its header; claims, injection and page input off");
        g_page = nullptr;
    }
    g6ie_raw raw{};
    for (g6_pad_state& p : raw.pads) p.size = sizeof p;
    raw.page.size = sizeof raw.page;
    sample_xinput(raw);
    const bool focus = focused();
    std::uint32_t gate = (focus ? 0u : G6_INPUT_GATE_UNFOCUSED) | (g_cfg.menu_open && g_cfg.menu_open() ? G6_INPUT_GATE_MENU : 0u) |
                         (g_stopped ? G6_INPUT_GATE_STOPPED : 0u);
    std::memset(g_interest, 0, sizeof g_interest);
    g6ie_key_interest(g_e, g_interest);
    for (int vk = 0; vk < 256; ++vk) g_interest[vk] |= g_asked[vk];
    if (g_page) {
        if (!g6ie_page_read(g_page, &g_page_pad, g_page_keys) && g_page_torn++ < 5)
            G6LOG_D("input: LarpCity page read torn four times; keeping the last snapshot");
        raw.page = g_page_pad;
        std::memcpy(raw.keys, g_page_keys, sizeof raw.keys);
        // extension 2: a key LarpCity saw go down since the last snapshot reads down for this frame (a tap)
        g6ie_page_take_taps(g_page, raw.keys);
    } else if (focus) {
        for (int vk = 8; vk < 256; ++vk)
            if (g_interest[vk]) raw.keys[vk] = g_test_keys_on ? g_test_keys[vk] : (GetAsyncKeyState(vk) < 0 ? 1 : 0);
    }
    g6ie_update(g_e, &raw, gate, game_ms);
}

void tick_end() noexcept {
    if (!g_started.load(std::memory_order_acquire)) return;
    std::uint32_t acts[64];
    std::uint32_t n = 0;
    {
        Excl l;
        if (g_page) {
            g6ie_page_claims(g_e);
            const bool had = g_pw.claims_live != 0;
            g6ie_page_write_claims(g_page, g_e, &g_pw);
            if (!had && g_pw.claims_live && !g_claims_logged) {
                g_claims_logged = true;
                G6LOG_I("input: first claim written to the LarpCity page (buttons 0x%x, trigger flags 0x%x)", g_e->pc_buttons, g_e->pc_flags);
            }
            if ((g_e->pc_flags & G6IE_PAGE_HOST_KEYMAP_OFF) && !g_keymap_logged) {
                g_keymap_logged = true;
                if (g6ie_page_ext(g_page) >= 2) G6LOG_I("input: host keymap held off on the LarpCity page (extension 2): LarpCity's key stand-in pad steps aside");
                else G6LOG_I("input: host keymap held, but the LarpCity page is extension %u (needs 2): LarpCity keeps mapping keys", g6ie_page_ext(g_page));
            }
            g6_pad_state inj{};
            const int active = g6ie_inject_combined(g_e, &inj);
            g6ie_page_write_inject(g_page, &inj, active, &g_pw);
            if (active && !g_inject_logged) { g_inject_logged = true; G6LOG_I("input: first injection written to the LarpCity page"); }
        } else {
            g6_pad_state inj{};
            (void)g6ie_inject_combined(g_e, &inj);
        }
        if (!g_e->gate && g_e->ncm) n = g6ie_claim_disables(g_e, acts, 64);
        if (g_e->unsaved && g_ini[0]) {
            const ULONGLONG now = GetTickCount64();
            if (!g_unsaved_since) g_unsaved_since = now;
            else if (now - g_unsaved_since >= kSaveDelayMs) {
                const g6_status st = save_locked();
                if (st == G6_OK) G6LOG_I("input: %ls written", g_ini);
                else { G6LOG_W("input: %ls not written (%d)", g_ini, static_cast<int>(st)); g_e->unsaved = 0; }
            }
        }
    }
    if (g_cfg.disable_action) for (std::uint32_t i = 0; i < n; ++i) g_cfg.disable_action(acts[i]);
}

void unregister_owner(void* owner) noexcept {
    if (!g_started.load(std::memory_order_acquire)) return;
    Excl l;
    g6ie_unregister_owner(g_e, owner);
}

void stop() noexcept {
    if (!g_started.load(std::memory_order_acquire)) return;
    Excl l;
    g_stopped = true;
    g6ie_modal_clear(g_e);
    g6ie_keymap_clear(g_e);
    g6ie_update(g_e, nullptr, G6_INPUT_GATE_STOPPED, g_last_ms);
    clear_page();
}

std::uint32_t test_setup(int force_focus, std::uintptr_t page_address) noexcept {
    g_force_focus = force_focus;
    {
        Excl l;
        const std::uintptr_t want = page_address ? page_address : static_cast<std::uintptr_t>(G6IE_PAGE_ADDRESS);
        if (want != g_page_addr) { g_page_addr = want; g_page = nullptr; }   // same page: keep it and its writer state
        g_page_logged_absent = false;
        g_stopped = false;
        g_test_keys_on = true;
        probe_page(true);
    }
    return a_caps();
}

void test_set_key(std::uint32_t vk, int down) noexcept {
    if (vk < 256) g_test_keys[vk] = down ? 1 : 0;
}

} // namespace g6rt::input
