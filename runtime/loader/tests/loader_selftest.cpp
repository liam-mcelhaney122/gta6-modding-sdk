// Offline self-test for gta6mod_runtime.dll: loads the DLL with autostart disabled and
// exercises the parts that do not need the game. With G6_DUMP set (folder containing
// game_scarlett_master.exe) it also maps the exe FILE section by section (no code runs)
// and checks identity, every anchor and every native handler against the manifest.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "g6rt_test_api.h"
#include "drivetrain_logic.hpp"   // the runtime's target rules, compared with the mock car's (g6_vehicle_sim.h)
#include "inventory_consts.hpp"   // the vtable slots the inventory self-check reads (relocated here as the loader would)
#include "g6_vehicle_sim.h"
#include "gta6mod/patterns.hpp"
#include "gta6mod/script_objects.h"

/* natives.json for 1.0.2.1: 6,813 .pdata-scanned handlers + 16 .pdata-less wrappers found as NATIVE
   operands in decoded bytecode (findings/phase3/09, rounds 2-3). Update with the manifest. */
static constexpr unsigned kExpectedNatives = 6829;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (cond) { ++g_pass; }                                                 \
        else { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__);       \
               std::printf(__VA_ARGS__); std::printf("\n"); }                   \
    } while (0)

static const g6rt_test_api* T = nullptr;
static const g6_host_api* H = nullptr;

// ------------------------------------------------------------------ decoder
struct Vec { const char* name; std::vector<uint8_t> b; uint32_t len, rip, disp_off, branch, term; };

static void test_decoder() {
    const Vec v[] = {
        { "mov rax,[rip+d32]", { 0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x44 }, 7, 1, 3, 0, 0 },
        { "call rel32", { 0xE8, 0, 0, 0, 0 }, 5, 0, 0, 3, 0 },
        { "jz rel32", { 0x0F, 0x84, 0x10, 0, 0, 0 }, 6, 0, 0, 5, 0 },
        { "jmp rel8", { 0xEB, 0xF0 }, 2, 0, 0, 1, 1 },
        { "mov rax,gs:[0x58]", { 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0 }, 9, 0, 0, 0, 0 },
        { "vmovaps [rsp+20],xmm6", { 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20 }, 6, 0, 0, 0, 0 },
        { "vmovaps [rsp+b0],xmm8", { 0xC5, 0x78, 0x29, 0x84, 0x24, 0xB0, 0, 0, 0 }, 9, 0, 0, 0, 0 },
        { "movabs rcx,imm64", { 0x48, 0xB9, 0x58, 0xC2, 0x7B, 0xF9, 0x94, 0xFD, 0xF5, 0xF9 }, 10, 0, 0, 0, 0 },
        { "test byte [rip+d],1", { 0xF6, 0x05, 0x78, 0x56, 0x34, 0x12, 0x01 }, 7, 1, 2, 0, 0 },
        { "push r15", { 0x41, 0x57 }, 2, 0, 0, 0, 0 },
        { "sub rsp,0x30", { 0x48, 0x83, 0xEC, 0x30 }, 4, 0, 0, 0, 0 },
        { "cmp dword [rcx+0x10],0", { 0x83, 0x79, 0x10, 0x00 }, 4, 0, 0, 0, 0 },
        { "nopw [rax+rax]", { 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00 }, 6, 0, 0, 0, 0 },
        { "nop4", { 0x0F, 0x1F, 0x40, 0x00 }, 4, 0, 0, 0, 0 },
        { "lea rcx,[rip]", { 0x48, 0x8D, 0x0D, 0, 0, 0, 0 }, 7, 1, 3, 0, 0 },
        { "vpmovzxbw xmm0,xmm0", { 0xC4, 0xE2, 0x79, 0x30, 0xC0 }, 5, 0, 0, 0, 0 },
        { "vpxor xmm0,xmm0,[rip+d]", { 0xC5, 0xF9, 0xEF, 0x05, 1, 2, 3, 4 }, 8, 1, 4, 0, 0 },
        { "lock cmpxchg [rip+d],rdx", { 0xF0, 0x48, 0x0F, 0xB1, 0x15, 0xDC, 0xF9, 0xAD, 0x05 }, 9, 1, 5, 0, 0 },
        { "extrq xmm0,5,16", { 0x66, 0x0F, 0x78, 0xC0, 0x05, 0x10 }, 6, 0, 0, 0, 0 },
        { "loop rel8", { 0xE2, 0xFE }, 2, 0, 0, 6, 0 },
        { "jmp [rip+0]", { 0xFF, 0x25, 0, 0, 0, 0 }, 6, 1, 2, 0, 1 },
        { "mov rax,[rsp+0x90]", { 0x48, 0x8B, 0x84, 0x24, 0x90, 0, 0, 0 }, 8, 0, 0, 0, 0 },
        { "EVEX vmovaps zmm0,[rip]", { 0x62, 0xF1, 0x7C, 0x48, 0x28, 0x05, 0, 0, 0, 0 }, 10, 1, 6, 0, 0 },
        { "ret", { 0xC3 }, 1, 0, 0, 0, 1 },
        { "int3", { 0xCC }, 1, 0, 0, 0, 1 },
        { "lea r11,[rip+d]", { 0x4C, 0x8D, 0x1D, 0x11, 0x22, 0x33, 0x44 }, 7, 1, 3, 0, 0 },
        { "mov r15d,[rax+0x348]", { 0x44, 0x8B, 0xB8, 0x48, 0x03, 0, 0 }, 7, 0, 0, 0, 0 },
        { "mov dword [rsp+20],-1", { 0xC7, 0x44, 0x24, 0x20, 0xFF, 0xFF, 0xFF, 0xFF }, 8, 0, 0, 0, 0 },
        { "mov ax,imm16", { 0x66, 0xB8, 0x34, 0x12 }, 4, 0, 0, 0, 0 },
        { "js rel8", { 0x78, 0x3B }, 2, 0, 0, 4, 0 },
    };
    for (const Vec& t : v) {
        g6rt_insn_info in{};
        const int n = T->decode(t.b.data(), t.b.size(), &in);
        CHECK(n == static_cast<int>(t.len), "%s: len %d, want %u", t.name, n, t.len);
        CHECK(in.rip_relative == t.rip, "%s: rip %u, want %u", t.name, in.rip_relative, t.rip);
        if (t.rip) CHECK(in.disp_off == t.disp_off, "%s: disp_off %u, want %u", t.name, in.disp_off, t.disp_off);
        CHECK(in.branch == t.branch, "%s: branch %u, want %u", t.name, in.branch, t.branch);
        CHECK(in.terminator == t.term, "%s: terminator %u, want %u", t.name, in.terminator, t.term);
    }
    const uint8_t refuse[][4] = { { 0x0F, 0x0F, 0xC1, 0xB4 }, { 0x8F, 0xE8, 0x78, 0xC2 }, { 0x0F, 0x20, 0xC0, 0 }, { 0x06, 0, 0, 0 } };
    for (const auto& r : refuse) CHECK(T->decode(r, 4, nullptr) == 0, "refusal expected for %02X %02X", r[0], r[1]);
    CHECK(T->decode((const uint8_t*)"\x48\x8B\x05\x11", 4, nullptr) == 0, "truncated instruction must be refused");

    // The real scrExecContext::Run prologue (1.0.2.1, 0x143de1f10) incl. the gs load at +0x15.
    const uint8_t run[] = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x30,
                            0x48, 0x8B, 0x41, 0x08, 0x48, 0x89, 0xCE, 0x65, 0x48, 0x8B, 0x0C, 0x25, 0x58, 0, 0, 0, 0x4C, 0x89, 0xCB };
    const int want[] = { 2, 2, 2, 1, 1, 1, 1, 4, 4, 3, 9, 3 };
    size_t off = 0;
    for (int w : want) {
        const int n = T->decode(run + off, sizeof run - off, nullptr);
        CHECK(n == w, "Run prologue at +0x%zx: len %d want %d", off, n, w);
        off += n > 0 ? static_cast<size_t>(n) : 1;
    }
    std::printf("decoder: done\n");
}

// ------------------------------------------------------------------ scanner
static uint32_t lcg(uint32_t& s) { s = s * 1664525u + 1013904223u; return s >> 8; }

static uint32_t naive_count(const uint8_t* b, size_t n, const char* sig) {
    std::vector<int> pat;
    for (const char* s = sig; *s;) {
        if (*s == ' ') { ++s; continue; }
        if (*s == '?') { pat.push_back(-1); ++s; if (*s == '?') ++s; continue; }
        pat.push_back(static_cast<int>(std::strtoul(std::string(s, 2).c_str(), nullptr, 16))); s += 2;
    }
    uint32_t c = 0;
    for (size_t i = 0; i + pat.size() <= n; ++i) {
        bool ok = true;
        for (size_t k = 0; k < pat.size() && ok; ++k) ok = pat[k] < 0 || b[i + k] == pat[k];
        c += ok;
    }
    return c;
}

static void test_scanner() {
    std::vector<uint8_t> buf(1 << 20);
    uint32_t s = 12345;
    for (auto& b : buf) b = static_cast<uint8_t>(lcg(s));
    const uint8_t a[] = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x41, 0x08 };
    std::memcpy(&buf[123457], a, sizeof a);
    const uint8_t bpat[] = { 0x4C, 0x8D, 0x1D, 0xAA, 0xBB, 0xCC, 0xDD, 0xC5, 0xF8, 0x57, 0xC0, 0x45 };
    std::memcpy(&buf[1000], bpat, sizeof bpat);
    std::memcpy(&buf[900000], bpat, sizeof bpat);
    buf[900003] = 0x11;  // differs only in a wildcard position
    const char* sigs[] = {
        "41 57 41 56 41 54 56 57 55 53 48 83 EC 30 48 8B 41 08",  // once
        "4C 8D 1D ? ? ? ? C5 F8 57 C0 45",                        // twice (single-? wildcards)
        "?? ?? 41 54 56 57 55 53 48 83 EC 30",                   // leading wildcards, once
        "DE AD BE EF DE AD BE EF 13 37",                          // absent
        "",                                                       // unsigned
        "41 57 41 56 41 54 56 57 55 53 48 83 EC 30 48 8B 41 08 FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF",  // runs past nothing
    };
    const size_t n = sizeof sigs / sizeof sigs[0];
    uint32_t counts[n] = {};
    size_t first[n] = {};
    CHECK(T->scan(buf.data(), buf.size(), sigs, n, counts, first) == 0, "scan failed");
    CHECK(counts[0] == 1 && first[0] == 123457, "sig0 count %u first %zu", counts[0], first[0]);
    CHECK(counts[1] == 2 && first[1] == 1000, "sig1 count %u first %zu", counts[1], first[1]);
    CHECK(counts[2] == 1 && first[2] == 123459, "sig2 count %u first %zu", counts[2], first[2]);
    CHECK(counts[3] == 0, "sig3 count %u", counts[3]);
    CHECK(counts[4] == 0, "unsigned sig count %u", counts[4]);
    for (size_t i = 0; i < n; ++i)
        if (sigs[i][0]) CHECK(counts[i] == naive_count(buf.data(), buf.size(), sigs[i]), "sig%zu disagrees with naive scan", i);
    // pattern at the very end of the range
    std::memcpy(&buf[buf.size() - sizeof a], a, sizeof a);
    CHECK(T->scan(buf.data(), buf.size(), sigs, 1, counts, first) == 0 && counts[0] == 2, "pattern at range end: %u", counts[0]);
    const char* bad[] = { "4G 00" };
    CHECK(T->scan(buf.data(), buf.size(), bad, 1, counts, first) == -1, "malformed signature must be rejected");
    std::printf("scanner: done\n");
}

// ------------------------------------------------------------------ trampoline (pure)
static void put32(uint8_t* p, int64_t v) { int32_t x = static_cast<int32_t>(v); std::memcpy(p, &x, 4); }

static void test_builder() {
    uint8_t out[160]; size_t len = 0, stolen = 0; char err[200];
    const uint64_t src = 0x7FF600001000ull;
    const uint64_t far_t = src + 0x100000000ull;   // 4 GiB away: rel32 cannot reach back
    // rip-relative + far_t trampoline -> refused
    uint8_t f1[32] = { 0x48, 0x8B, 0x05, 0, 0, 0, 0, 0xE8, 0, 0, 0, 0, 0x48, 0x83, 0xC0, 0x01, 0xC3 };
    put32(f1 + 3, 0x7F9);
    CHECK(!T->build_trampoline(f1, src, sizeof f1, 5, far_t, out, sizeof out, &len, &stolen, err, sizeof err),
          "far_t rip-relative must be refused");
    CHECK(std::strstr(err, "rip-relative") != nullptr, "error text: %s", err);
    // near trampoline: rip disp rewritten so the target is unchanged
    const uint64_t near_t = src + 0x10000;
    CHECK(T->build_trampoline(f1, src, sizeof f1, 5, near_t, out, sizeof out, &len, &stolen, err, sizeof err), "near: %s", err);
    CHECK(stolen == 7 && len == 7 + 14, "near: stolen %zu len %zu", stolen, len);
    int32_t d; std::memcpy(&d, out + 3, 4);
    CHECK(near_t + 7 + static_cast<int64_t>(d) == src + 7 + 0x7F9, "rip target moved");
    uint64_t back; std::memcpy(&back, out + 7 + 6, 8);
    CHECK(out[7] == 0xFF && out[8] == 0x25 && back == src + 7, "back jump");
    // call rel32 at the start + far_t trampoline -> absolute call form
    uint8_t f3[32] = { 0xE8, 0, 0, 0, 0, 0x48, 0x89, 0xC8, 0x48, 0x01, 0xD0, 0xC3 };
    put32(f3 + 1, 0x2FB);  // target src + 0x300
    CHECK(T->build_trampoline(f3, src, sizeof f3, 5, far_t, out, sizeof out, &len, &stolen, err, sizeof err), "far_t call: %s", err);
    uint64_t abs; std::memcpy(&abs, out + 8, 8);
    CHECK(out[0] == 0xFF && out[1] == 0x15 && out[6] == 0xEB && abs == src + 0x300, "far_t call encoding");
    // f3 with a 14-byte patch: function ends (ret at +11) inside the patch -> refused
    CHECK(!T->build_trampoline(f3, src, sizeof f3, 14, far_t, out, sizeof out, &len, &stolen, err, sizeof err) &&
          std::strstr(err, "ends") != nullptr, "short function must be refused: %s", err);
    // jcc rel8 leaving the stolen range, far_t -> inverted jcc over an absolute jmp
    uint8_t fj[32] = { 0x74, 0x03, 0x90, 0x90, 0x90, 0xC3 };
    CHECK(T->build_trampoline(fj, src, sizeof fj, 5, far_t, out, sizeof out, &len, &stolen, err, sizeof err), "jcc: %s", err);
    std::memcpy(&abs, out + 2 + 6, 8);
    CHECK(out[0] == 0x75 && out[1] == 14 && out[2] == 0xFF && abs == src + 5, "far_t jcc encoding");
    // jcc into the stolen range -> refused
    uint8_t fi[32] = { 0x74, 0x01, 0x90, 0x90, 0x90, 0x90, 0xC3 };
    CHECK(!T->build_trampoline(fi, src, sizeof fi, 5, near_t, out, sizeof out, &len, &stolen, err, sizeof err) &&
          std::strstr(err, "stolen range") != nullptr, "internal branch must be refused: %s", err);
    uint8_t fl[32] = { 0xE2, 0xFE, 0x90, 0x90, 0x90, 0xC3 };
    CHECK(!T->build_trampoline(fl, src, sizeof fl, 5, near_t, out, sizeof out, &len, &stolen, err, sizeof err), "loop must be refused");
    uint8_t fu[32] = { 0x0F, 0x0F, 0xC1, 0xB4, 0x90, 0x90, 0xC3 };
    CHECK(!T->build_trampoline(fu, src, sizeof fu, 5, near_t, out, sizeof out, &len, &stolen, err, sizeof err) &&
          std::strstr(err, "undecodable") != nullptr, "undecodable must be refused: %s", err);
    // Run prologue: 5-byte patch copies the three pushes, 14-byte patch copies exactly 14 bytes
    const uint8_t run[64] = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x30,
                              0x48, 0x8B, 0x41, 0x08, 0x48, 0x89, 0xCE, 0xE8, 0, 0, 0, 0, 0x0F, 0x1F, 0x40, 0x00 };
    CHECK(T->build_trampoline(run, src, sizeof run, 5, near_t, out, sizeof out, &len, &stolen, err, sizeof err) && stolen == 6,
          "Run rel32 stolen %zu", stolen);
    CHECK(T->build_trampoline(run, src, sizeof run, 14, far_t, out, sizeof out, &len, &stolen, err, sizeof err) && stolen == 14,
          "Run abs14 stolen %zu", stolen);
    std::printf("trampoline builder: done\n");
}

// ------------------------------------------------------------------ live hooks on local code
typedef uint64_t (*F1)(uint64_t);
typedef uint64_t (*F2)(const uint64_t*);
typedef uint64_t (*F3)(uint64_t, uint64_t);
static F1 o1; static F2 o2; static F3 o3;
static int n1, n2, n3;
static uint64_t d1(uint64_t x) { ++n1; return o1(x) + 100000; }
static uint64_t d2(const uint64_t* c) { ++n2; return o2(c) + 1000; }
static uint64_t d3(uint64_t a, uint64_t b) { ++n3; return o3(a, b) + 500; }

static void test_live_hooks() {
    uint8_t* P = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    CHECK(P != nullptr, "VirtualAlloc");
    if (!P) return;
    std::memset(P, 0xCC, 0x1000);
    // f1 @0: mov rax,[rip->data]; call helper; add rax,1; ret
    uint8_t f1[] = { 0x48, 0x8B, 0x05, 0, 0, 0, 0, 0xE8, 0, 0, 0, 0, 0x48, 0x83, 0xC0, 0x01, 0xC3 };
    put32(f1 + 3, 0x800 - 7);
    put32(f1 + 8, 0x100 - 12);
    std::memcpy(P, f1, sizeof f1);
    const uint8_t helper[] = { 0x48, 0x01, 0xC8, 0xC3 };  // add rax,rcx; ret
    std::memcpy(P + 0x100, helper, sizeof helper);
    const uint64_t data = 1000;
    std::memcpy(P + 0x800, &data, 8);
    // f2 @0x200: Run-like prologue with a host-style "call thunk; nop4" at +0x15
    uint8_t f2[] = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x30,
                     0x48, 0x8B, 0x41, 0x08, 0x48, 0x89, 0xCE, 0xE8, 0, 0, 0, 0, 0x0F, 0x1F, 0x40, 0x00,
                     0x48, 0x89, 0xC8, 0x48, 0x03, 0x46, 0x08, 0x48, 0x83, 0xC4, 0x30,
                     0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5C, 0x41, 0x5E, 0x41, 0x5F, 0xC3 };
    put32(f2 + 22, 0x300 - (0x200 + 26));
    std::memcpy(P + 0x200, f2, sizeof f2);
    const uint8_t thunk[] = { 0xB9, 0x07, 0, 0, 0, 0xC3 };  // mov ecx,7; ret
    std::memcpy(P + 0x300, thunk, sizeof thunk);
    // f3 @0x400: call thunk; mov rax,rcx; add rax,rdx; ret
    uint8_t f3[] = { 0xE8, 0, 0, 0, 0, 0x48, 0x89, 0xC8, 0x48, 0x01, 0xD0, 0xC3 };
    put32(f3 + 1, 0x300 - (0x400 + 5));
    std::memcpy(P + 0x400, f3, sizeof f3);
    DWORD old;
    VirtualProtect(P, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), P, 0x1000);

    F1 f1p = reinterpret_cast<F1>(P);
    F2 f2p = reinterpret_cast<F2>(P + 0x200);
    F3 f3p = reinterpret_cast<F3>(P + 0x400);
    const uint64_t ctx[2] = { 0, 35 };
    CHECK(f1p(5) == 1006 && f2p(ctx) == 42 && f3p(0, 10) == 17, "unhooked baseline");

    char err[256];
    for (int abs = 0; abs < 2; ++abs) {
        void* orig = nullptr;
        void* h = T->hook_create(P, reinterpret_cast<void*>(&d1), abs ? 0 : 1, &orig, err, sizeof err);
        CHECK(h != nullptr, "f1 create (abs=%d): %s", abs, err);
        if (!h) continue;
        int kind; size_t stolen, plen;
        T->hook_info(h, &kind, &stolen, &plen);
        CHECK(kind == abs && stolen == (abs ? 16u : 7u) && plen == (abs ? 14u : 5u), "f1 info kind %d stolen %zu plen %zu", kind, stolen, plen);
        o1 = reinterpret_cast<F1>(orig);
        uint8_t before[16]; std::memcpy(before, P, 16);
        CHECK(T->hook_enable(h, err, sizeof err) == 1, "f1 enable: %s", err);
        n1 = 0;
        const uint64_t r = f1p(5);
        CHECK(r == 101006 && n1 == 1, "f1 hooked (abs=%d) -> %llu calls %d", abs, static_cast<unsigned long long>(r), n1);
        CHECK(o1(5) == 1006, "f1 via trampoline");
        CHECK(T->hook_disable(h, err, sizeof err) == 1, "f1 disable: %s", err);
        CHECK(std::memcmp(before, P, 16) == 0, "f1 bytes restored");
        CHECK(f1p(5) == 1006, "f1 unhooked again");
        T->hook_destroy(h);
    }
    {
        void* orig = nullptr;
        void* h = T->hook_create(P + 0x200, reinterpret_cast<void*>(&d2), 1, &orig, err, sizeof err);
        CHECK(h != nullptr, "f2 create: %s", err);
        if (h) {
            int kind; size_t stolen, plen;
            T->hook_info(h, &kind, &stolen, &plen);
            CHECK(stolen == 6, "f2 stolen %zu (must stop before the +0x15 call)", stolen);
            o2 = reinterpret_cast<F2>(orig);
            CHECK(T->hook_enable(h, err, sizeof err) == 1, "f2 enable: %s", err);
            n2 = 0;
            CHECK(f2p(ctx) == 1042 && n2 == 1, "f2 hooked");
            CHECK(T->hook_disable(h, err, sizeof err) == 1 && f2p(ctx) == 42, "f2 restored");
            T->hook_destroy(h);
        }
        h = T->hook_create(P + 0x200, reinterpret_cast<void*>(&d2), 0, &orig, err, sizeof err);
        CHECK(h != nullptr, "f2 abs create: %s", err);
        if (h) {
            o2 = reinterpret_cast<F2>(orig);
            CHECK(T->hook_enable(h, err, sizeof err) == 1 && f2p(ctx) == 1042, "f2 abs hooked");
            CHECK(T->hook_disable(h, err, sizeof err) == 1 && f2p(ctx) == 42, "f2 abs restored");
            T->hook_destroy(h);
        }
    }
    {
        void* orig = nullptr;
        void* h = T->hook_create(P + 0x400, reinterpret_cast<void*>(&d3), 1, &orig, err, sizeof err);
        CHECK(h != nullptr, "f3 create: %s", err);
        if (h) {
            o3 = reinterpret_cast<F3>(orig);
            CHECK(T->hook_enable(h, err, sizeof err) == 1, "f3 enable: %s", err);
            n3 = 0;
            CHECK(f3p(0, 10) == 517 && n3 == 1, "f3 hooked (relocated call executes)");
            CHECK(T->hook_disable(h, err, sizeof err) == 1 && f3p(0, 10) == 17, "f3 restored");
            T->hook_destroy(h);
        }
        h = T->hook_create(P + 0x400, reinterpret_cast<void*>(&d3), 0, &orig, err, sizeof err);
        CHECK(h == nullptr && std::strstr(err, "ends") != nullptr, "f3 abs14 must be refused: %s", err);
    }
    // double enable is idempotent, disable without enable is a no-op
    {
        void* orig = nullptr;
        void* h = T->hook_create(P, reinterpret_cast<void*>(&d1), 1, &orig, err, sizeof err);
        if (h) {
            o1 = reinterpret_cast<F1>(orig);
            CHECK(T->hook_disable(h, err, sizeof err) == 1, "disable before enable");
            CHECK(T->hook_enable(h, err, sizeof err) == 1 && T->hook_enable(h, err, sizeof err) == 1, "double enable");
            CHECK(f1p(5) == 101006, "hooked once");
            CHECK(T->hook_disable(h, err, sizeof err) == 1 && f1p(5) == 1006, "restored");
            T->hook_destroy(h);
        }
    }
    VirtualFree(P, 0, MEM_RELEASE);
    std::printf("live hooks: done\n");
}

// ------------------------------------------------------------------ late-load patch safety
// The runtime can be injected while the title's threads run. enable()/disable() suspend every other
// thread and refuse while one is inside the bytes being replaced. Checked here with a thread parked
// (never started, RIP set by SetThreadContext) inside / outside the range, one moved out during the
// retries, and a worker calling the function in a loop while the hook is toggled.
typedef uint64_t (*F4)(uint64_t);
static F4 o4;
static uint64_t d4(uint64_t x) { return o4(x) + 1000; }
static DWORD WINAPI park_fn(void*) { return 0; }  // never runs

static bool set_rip(HANDLE t, uint64_t rip) {
    CONTEXT c{};
    c.ContextFlags = CONTEXT_CONTROL;
    if (!GetThreadContext(t, &c)) return false;
    c.Rip = rip;
    return SetThreadContext(t, &c) != 0;
}
// Moves the parked thread out of the range once the hook has started its second freeze round,
// i.e. after at least one round saw the thread inside.
struct Mover { HANDLE t; uint64_t rip; void* hook; volatile LONG moved; };
static DWORD WINAPI mover_fn(void* p) {
    auto* m = static_cast<Mover*>(p);
    for (int i = 0; i < 60000; ++i) {
        uint32_t attempts = 0;
        T->hook_freeze_info(m->hook, nullptr, &attempts, nullptr, nullptr);
        if (attempts >= 2) break;
        Sleep(1);
    }
    if (set_rip(m->t, m->rip)) InterlockedExchange(&m->moved, 1);
    return 0;
}
struct Hammer { F4 f; volatile LONG stop; LONG64 calls, hooked, bad; };
static DWORD WINAPI hammer_fn(void* p) {
    auto* h = static_cast<Hammer*>(p);
    for (uint64_t x = 0; !h->stop && x < (1ull << 40); ++x) {
        const uint64_t r = h->f(x);
        ++h->calls;
        if (r == x + 1003) ++h->hooked;
        else if (r != x + 3) ++h->bad;
    }
    return 0;
}

static void test_late_load() {
    // pure range check
    CHECK(T->hook_rip_in_range(0x1000, 0x1000, 6) == 1, "rip == lo is inside");
    CHECK(T->hook_rip_in_range(0x1005, 0x1000, 6) == 1, "rip == lo+n-1 is inside");
    CHECK(T->hook_rip_in_range(0x1006, 0x1000, 6) == 0, "rip == lo+n is outside");
    CHECK(T->hook_rip_in_range(0x0FFF, 0x1000, 6) == 0, "rip == lo-1 is outside");
    CHECK(T->hook_rip_in_range(0x1000, 0x1000, 0) == 0, "empty range contains nothing");
    CHECK(T->hook_rip_in_range(~0ull, ~0ull - 3, 14) == 1, "range ending past 2^64: last address inside");
    CHECK(T->hook_rip_in_range(5, ~0ull - 3, 14) == 0, "range ending past 2^64 does not wrap to low addresses");
    CHECK(T->hook_rip_in_range(0, 0, 1) == 1 && T->hook_rip_in_range(1, 0, 1) == 0, "range at address 0");
    CHECK(T->hook_guarded_len(5, 6) == 6, "rel32 on Run: guard the 6 relocated bytes");
    CHECK(T->hook_guarded_len(14, 14) == 14 && T->hook_guarded_len(5, 5) == 5 && T->hook_guarded_len(14, 16) == 16,
          "guarded length = max(patch, relocated)");

    uint8_t* P = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    CHECK(P != nullptr, "VirtualAlloc");
    if (!P) return;
    std::memset(P, 0xCC, 0x1000);
    const uint8_t f4[] = { 0x48, 0x8D, 0x41, 0x01, 0x48, 0x83, 0xC0, 0x02, 0xC3 };  // lea rax,[rcx+1]; add rax,2; ret
    std::memcpy(P, f4, sizeof f4);
    DWORD old;
    VirtualProtect(P, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), P, 0x1000);
    const F4 f4p = reinterpret_cast<F4>(P);
    const uint64_t base = reinterpret_cast<uint64_t>(P);
    CHECK(f4p(1) == 4, "f4 baseline");

    char err[256] = {};
    void* orig = nullptr;
    void* h = T->hook_create(P, reinterpret_cast<void*>(&d4), 1, &orig, err, sizeof err);
    CHECK(h != nullptr, "f4 create: %s", err);
    DWORD ptid = 0;
    HANDLE parked = CreateThread(nullptr, 0, park_fn, nullptr, CREATE_SUSPENDED, &ptid);
    CHECK(parked != nullptr, "parked thread");
    if (!h || !parked) {
        if (parked) { TerminateThread(parked, 0); CloseHandle(parked); }
        VirtualFree(P, 0, MEM_RELEASE);
        return;
    }
    o4 = reinterpret_cast<F4>(orig);
    int kind; size_t stolen, plen;
    T->hook_info(h, &kind, &stolen, &plen);
    CHECK(kind == 0 && plen == 5 && stolen == 8 && T->hook_guarded_len(plen, stolen) == 8, "f4 rel32: patch %zu stolen %zu", plen, stolen);
    uint8_t before[16];
    std::memcpy(before, P, 16);
    uint32_t threads = 0, attempts = 0, btid = 0;
    uint64_t brip = 0;

    // 1. a thread at an instruction boundary inside the patch (+4): refused, nothing written
    CHECK(set_rip(parked, base + 4), "SetThreadContext +4");
    const ULONGLONG t0 = GetTickCount64();
    CHECK(T->hook_enable(h, err, sizeof err) == 0, "enable must refuse while a thread is at +4");
    const ULONGLONG dt = GetTickCount64() - t0;
    CHECK(std::strstr(err, "inside the patch range") != nullptr && std::strstr(err, "nothing written") != nullptr, "refusal text: %s", err);
    T->hook_freeze_info(h, &threads, &attempts, &btid, &brip);
    CHECK(btid == ptid && brip == base + 4 && attempts >= 2, "blocking tid %u (want %lu) rip %llx attempts %u", btid, ptid,
          static_cast<unsigned long long>(brip), attempts);
    CHECK(dt <= 10000 + 2000, "refusal is time-bounded: %llu ms", static_cast<unsigned long long>(dt));
    CHECK(std::memcmp(before, P, 16) == 0 && f4p(1) == 4, "bytes untouched after the refusal");
    std::printf("late load: refusal after %u attempts in %llu ms: %s\n", attempts, static_cast<unsigned long long>(dt), err);

    // 2. the same thread just past the guarded range (+8): enabled on the first attempt
    CHECK(set_rip(parked, base + 8), "SetThreadContext +8");
    CHECK(T->hook_enable(h, err, sizeof err) == 1, "enable with a thread at +8: %s", err);
    T->hook_freeze_info(h, &threads, &attempts, &btid, &brip);
    CHECK(attempts == 1 && threads >= 1 && btid == 0, "first-attempt freeze: threads %u attempts %u", threads, attempts);
    CHECK(f4p(1) == 1004, "f4 hooked");
    CHECK(T->hook_disable(h, err, sizeof err) == 1 && f4p(1) == 4 && std::memcmp(before, P, 16) == 0, "f4 restored: %s", err);

    // 3. a thread inside the range that leaves during the retries: enabled after more than one attempt
    CHECK(set_rip(parked, base + 4), "SetThreadContext +4 (again)");
    Mover mv{ parked, base + 8, h, 0 };
    HANDLE mt = CreateThread(nullptr, 0, mover_fn, &mv, 0, nullptr);
    CHECK(mt != nullptr, "mover thread");
    CHECK(T->hook_enable(h, err, sizeof err) == 1, "enable after the thread left: %s", err);
    T->hook_freeze_info(h, &threads, &attempts, &btid, &brip);
    if (mt) { WaitForSingleObject(mt, 60000); CloseHandle(mt); }
    CHECK(mv.moved == 1 && attempts >= 2 && attempts < 200, "retried then enabled: attempts %u (moved %ld)", attempts, mv.moved);
    CHECK(f4p(2) == 1005, "f4 hooked after retries");
    CHECK(T->hook_disable(h, err, sizeof err) == 1 && f4p(2) == 5, "f4 restored after retries: %s", err);
    TerminateThread(parked, 0);
    WaitForSingleObject(parked, 5000);
    CloseHandle(parked);

    // 4. a thread executing the function in a loop while the hook is toggled 20 times
    Hammer hm{ f4p, 0, 0, 0, 0 };
    HANDLE ht = CreateThread(nullptr, 0, hammer_fn, &hm, 0, nullptr);
    CHECK(ht != nullptr, "hammer thread");
    int toggles = 0, retried = 0;
    uint32_t max_attempts = 0;
    for (int i = 0; ht && i < 20; ++i) {
        const int on = T->hook_enable(h, err, sizeof err);
        T->hook_freeze_info(h, &threads, &attempts, &btid, &brip);
        if (attempts > 1) ++retried;
        if (attempts > max_attempts) max_attempts = attempts;
        Sleep(1);
        const int off = on ? T->hook_disable(h, err, sizeof err) : 0;
        T->hook_freeze_info(h, &threads, &attempts, &btid, &brip);
        if (attempts > 1) ++retried;
        if (attempts > max_attempts) max_attempts = attempts;
        if (on && off) ++toggles;
        else break;
    }
    if (ht) {
        InterlockedExchange(&hm.stop, 1);
        WaitForSingleObject(ht, 10000);
        CloseHandle(ht);
    }
    CHECK(toggles == 20, "20 enable/disable cycles under load: %d (%s)", toggles, err);
    CHECK(hm.bad == 0 && hm.calls > 0, "worker: %lld calls, %lld through the detour, %lld wrong results", hm.calls, hm.hooked, hm.bad);
    CHECK(std::memcmp(before, P, 16) == 0, "bytes restored after the toggles");
    std::printf("late load: worker made %lld calls (%lld hooked) during 20 toggles; %d writes needed a retry (max %u attempts)\n",
                hm.calls, hm.hooked, retried, max_attempts);
    T->hook_destroy(h);
    VirtualFree(P, 0, MEM_RELEASE);
    std::printf("late load: done\n");
}

// ------------------------------------------------------------------ handler self-id (synthetic)
static void test_selfid() {
    uint8_t h[256];
    std::memset(h, 0xCC, sizeof h);
    // GET_ENTITY_ALPHA shape: push rsi; push rdi; sub rsp,38; cmp [rcx+10],0; mov rsi,rcx; js +0x3b
    const uint8_t pro[] = { 0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE, 0x78, 0x3B };
    std::memcpy(h, pro, sizeof pro);
    const uint64_t id = 0xB050D415E44AFE9Dull;
    uint8_t tail[] = { 0x48, 0x8B, 0x06, 0x48, 0xB9, 0, 0, 0, 0, 0, 0, 0, 0, 0x48, 0x89, 0x08, 0xEB, 0xB3 };
    std::memcpy(tail + 5, &id, 8);
    std::memcpy(h + 0x0F + 0x3B, tail, sizeof tail);
    const uint64_t x = (id << 32) | (id >> 32);
    const uint64_t hash = ~x;   // id = rotl64(~hash, 32)
    uint64_t got = 0;
    CHECK(T->verify_selfid(h, h, h + sizeof h, hash, &got) == 1 && got == id, "synthetic self-id ok (state %d)",
          T->verify_selfid(h, h, h + sizeof h, hash, &got));
    CHECK(T->verify_selfid(h, h, h + sizeof h, hash ^ 1, &got) == 5, "wrong hash -> id_mismatch");
    h[6] = 0x90;  // break the cmp
    CHECK(T->verify_selfid(h, h, h + sizeof h, hash, &got) != 1, "broken prologue must fail");
    std::printf("handler self-id: done\n");
}

// ------------------------------------------------------------------ scheduler + host API
static int a_ticks = 0, b_ticks = 0;
static g6_status a_wait_status = G6_E_INTERNAL, a_invoke_status = G6_OK;
static void G6_CALL tick_a(void*) {
    ++a_ticks;
    g6_native_call c{}; c.size = sizeof c;
    a_invoke_status = H->native_invoke_hash(0x06843DA7060A026Bull, &c);
    a_wait_status = H->script_wait(100);
    ++a_ticks;
}
static void G6_CALL tick_b(void*) { ++b_ticks; }
static void G6_CALL tick_ui(const g6_ui_frame*, void*) {}

static void test_sched() {
    CHECK(H && H->size == sizeof(g6_host_api) && H->version_major == G6_API_VERSION_MAJOR, "host api table");
    {   // API 0.8 settings table (behaviour: settings_test.exe); no package around the test exe
        const g6_settings_api* st = g6_settings_get(H);
        CHECK(st && st->abi_major == G6_SETTINGS_ABI_MAJOR && st->size == sizeof(g6_settings_api), "settings table");
        g6_settings none = nullptr;
        CHECK(st && st->open_dir("Z:\\no\\such\\package", &none) == G6_E_NOT_FOUND && !none, "settings: missing package");
    }
    {   // API 0.3 UI table without the overlay ([ui] overlay=0, no game): present, every call refused or a no-op
        const g6_ui_api* ui = g6_ui_get(H);
        CHECK(ui && ui->abi_major == G6_UI_ABI_MAJOR && ui->size == sizeof(g6_ui_api), "ui table reachable through g6_ui_get");
        g6_ui_id id = 7;
        const g6_ui_frame_desc d{ sizeof(g6_ui_frame_desc), 0, "selftest", tick_ui, nullptr };
        CHECK(ui && ui->frame_register(&d, &id) == G6_E_NOT_IMPLEMENTED && id == 0, "frame_register without the overlay: not implemented");
        std::int32_t v = 1;
        CHECK(ui && ui->begin("x", nullptr, 0) == 0 && ui->checkbox("x", &v) == 0 && v == 1, "widgets without the overlay do nothing");
    }
    g6_native_handle nh = nullptr;
    CHECK(H->native_resolve(0x06843DA7060A026Bull, &nh) == G6_OK && nh, "resolve SET_ENTITY_COORDS");
    CHECK(H->native_resolve(0x1234ull, &nh) == G6_E_UNKNOWN_NATIVE, "unknown hash");
    g6_native_call c{}; c.size = sizeof c;
    CHECK(H->native_invoke_hash(0x06843DA7060A026Bull, &c) == G6_E_NOT_ON_SCRIPT_THREAD, "invoke off the script thread");
    CHECK(H->script_wait(10) == G6_E_NOT_ON_SCRIPT_THREAD, "wait off a script fiber");
    uintptr_t addr = 1;
    CHECK(H->anchor_address("script.exec.run", &addr) == G6_E_UNSUPPORTED_BUILD && addr == 0, "anchor without a game");
    g6_build_info bi{}; bi.size = sizeof bi;
    CHECK(H->get_build_info(&bi) == G6_E_UNSUPPORTED_BUILD && bi.natives_known == kExpectedNatives, "build info (known %u)", bi.natives_known);

    g6_script_desc da{ sizeof(g6_script_desc), "a", tick_a, nullptr };
    g6_script_desc db{ sizeof(g6_script_desc), "b", tick_b, nullptr };
    g6_script_id ia = 0, ib = 0;
    CHECK(H->script_register(&da, &ia) == G6_OK && H->script_register(&db, &ib) == G6_OK, "register");
    T->sched_tick(0);
    CHECK(a_ticks == 1 && b_ticks == 1, "t=0: a %d b %d", a_ticks, b_ticks);
    CHECK(a_invoke_status == G6_E_UNSUPPORTED_BUILD, "invoke on the script fiber without a game: %d", a_invoke_status);
    T->sched_tick(50);
    CHECK(a_ticks == 1 && b_ticks == 2, "t=50: a %d b %d (a waits)", a_ticks, b_ticks);
    T->sched_tick(100);
    CHECK(a_ticks == 2 && a_wait_status == G6_OK && b_ticks == 3, "t=100: a resumed (%d), wait %d", a_ticks, a_wait_status);
    T->sched_tick(110);
    CHECK(a_ticks == 3, "t=110: a ticks again (%d)", a_ticks);
    CHECK(H->script_unregister(ia) == G6_OK && H->script_unregister(ia) == G6_E_INVALID_ARG, "unregister a");
    T->sched_tick(300);
    T->sched_tick(400);
    CHECK(a_ticks == 3 && b_ticks == 6, "a removed while waiting (a %d, b %d)", a_ticks, b_ticks);
    CHECK(H->script_unregister(ib) == G6_OK, "unregister b");
    T->sched_tick(500);
    CHECK(b_ticks == 6, "b removed");
    std::printf("scheduler: done\n");
}

// ------------------------------------------------------------------ plugin stop event (g6_plugin_stop)
static int g_seq = 0, stop_seq[3], unload_seq[3], stop_calls[3];
static g6_status stop_invoke[3];
static void stop_body(int i) {
    ++stop_calls[i];
    stop_seq[i] = ++g_seq;
    g6_native_call c{}; c.size = sizeof c;
    stop_invoke[i] = H->native_invoke_hash(0x06843DA7060A026Bull, &c);   // which thread is this on?
}
static void G6_CALL stop0(void) { stop_body(0); }
static void G6_CALL stop1(void) { stop_body(1); }
static void G6_CALL unload0(void) { unload_seq[0] = ++g_seq; }
static void G6_CALL unload1(void) { unload_seq[1] = ++g_seq; }
static void G6_CALL unload2(void) { unload_seq[2] = ++g_seq; }

static void reset_stop_counters() {
    g_seq = 0;
    for (int i = 0; i < 3; ++i) { stop_seq[i] = unload_seq[i] = stop_calls[i] = 0; stop_invoke[i] = G6_E_INTERNAL; }
}

static void test_plugin_stop() {
    const g6_plugin_stop_fn stops[3] = { stop0, stop1, nullptr };   // plugin 2 has no stop export (API 0.1)
    const g6_plugin_unload_fn unloads[3] = { unload0, unload1, unload2 };
    // A script tick arrives: the stop event runs in a script fiber (the thread check passes, so the call gets
    // as far as the build check), once per plugin, before any unload.
    reset_stop_counters();
    CHECK(T->plugin_stop_run(stops, unloads, 3, 1, 1000) == 1, "stop event queued as a script");
    CHECK(stop_calls[0] == 1 && stop_calls[1] == 1, "each stop called once (%d, %d)", stop_calls[0], stop_calls[1]);
    CHECK(stop_invoke[0] == G6_E_UNSUPPORTED_BUILD && stop_invoke[1] == G6_E_UNSUPPORTED_BUILD,
          "stop ran on the script fiber: natives pass the thread check (%d, %d)", stop_invoke[0], stop_invoke[1]);
    CHECK(stop_seq[0] < stop_seq[1] && stop_seq[1] < unload_seq[0] && unload_seq[0] < unload_seq[1] &&
          unload_seq[1] < unload_seq[2], "order: stops, then unloads (%d %d | %d %d %d)", stop_seq[0], stop_seq[1],
          unload_seq[0], unload_seq[1], unload_seq[2]);
    // No tick (game paused or exiting): stop still runs once before unload, on this thread, where natives are refused.
    reset_stop_counters();
    CHECK(T->plugin_stop_run(stops, unloads, 3, 0, 2000) == 1, "stop event queued (no tick follows)");
    CHECK(stop_calls[0] == 1 && stop_calls[1] == 1, "fallback: each stop called once (%d, %d)", stop_calls[0], stop_calls[1]);
    CHECK(stop_invoke[0] == G6_E_NOT_ON_SCRIPT_THREAD, "fallback stop is off the script thread (%d)", stop_invoke[0]);
    CHECK(stop_seq[1] < unload_seq[0], "fallback: stops before unloads");
    // Only plugins without the export: nothing is queued, they are just unloaded.
    reset_stop_counters();
    const g6_plugin_stop_fn none[1] = { nullptr };
    CHECK(T->plugin_stop_run(none, unloads + 2, 1, 1, 3000) == 0 && unload_seq[2] == 1, "no stop export: plain unload");
    std::printf("plugin stop event: done\n");
}

// ------------------------------------------------------------------ game clock (synthetic)
static void put_rel(uint8_t* buf, size_t at_insn, size_t insn_len, size_t disp_off, size_t target) {
    put32(buf + at_insn + disp_off, static_cast<int64_t>(target) - static_cast<int64_t>(at_insn + insn_len));
}

static void test_clock_decode() {
    uint8_t b[0x200];
    std::memset(b, 0xCC, sizeof b);
    // GET_GAME_TIMER shape (1.0.2.1 0x143e85810): push rsi; sub rsp,20; cmp [rcx+10],0; mov rsi,rcx; js; call core; cdqe ...
    const uint8_t h[] = { 0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE, 0x78, 0x14,
                          0xE8, 0, 0, 0, 0, 0x48, 0x8B, 0x4E, 0x08, 0x48, 0x98, 0x48, 0x89, 0x01, 0x48, 0x83, 0xC4, 0x20, 0x5E, 0xC3 };
    std::memcpy(b, h, sizeof h);
    put_rel(b, 14, 5, 1, 0x40);
    const uint8_t core[] = { 0x8B, 0x05, 0, 0, 0, 0, 0xC3 };
    std::memcpy(b + 0x40, core, sizeof core);
    put_rel(b, 0x40, 6, 2, 0x100);
    const uint8_t* tgt = nullptr; const uint8_t* cr = nullptr; char why[160];
    CHECK(T->clock_find_load(b, b, b + sizeof b, 0, &tgt, &cr, why, sizeof why) == 1 && tgt == b + 0x100 && cr == b + 0x40,
          "timer via core: %s", why);
    CHECK(T->clock_find_load(b, b, b + sizeof b, 1, &tgt, &cr, why, sizeof why) == 0, "wrong kind must fail");
    // GET_FRAME_TIME core: vmovss xmm0,[rip+d]; ret
    const uint8_t core2[] = { 0xC5, 0xFA, 0x10, 0x05, 0, 0, 0, 0, 0xC3 };
    std::memcpy(b + 0x40, core2, sizeof core2);
    put_rel(b, 0x40, 8, 4, 0x10c);
    CHECK(T->clock_find_load(b, b, b + sizeof b, 1, &tgt, &cr, why, sizeof why) == 1 && tgt == b + 0x10c, "frame time via core: %s", why);
    // core that is not `load; ret`
    const uint8_t core3[] = { 0x8B, 0x05, 0, 0, 0, 0, 0x90, 0xC3 };
    std::memcpy(b + 0x40, core3, sizeof core3);
    CHECK(T->clock_find_load(b, b, b + sizeof b, 0, &tgt, &cr, why, sizeof why) == 0 && std::strstr(why, "ret"), "load;nop;ret refused: %s", why);
    // 64-bit load is not the u32 timer
    const uint8_t core4[] = { 0x48, 0x8B, 0x05, 0, 0, 0, 0, 0xC3 };
    std::memcpy(b + 0x40, core4, sizeof core4);
    CHECK(T->clock_find_load(b, b, b + sizeof b, 0, &tgt, &cr, why, sizeof why) == 0, "mov rax,[rip] refused");
    // call target outside the code range
    CHECK(T->clock_find_load(b, b, b + 0x30, 0, &tgt, &cr, why, sizeof why) == 0 && std::strstr(why, "outside"), "range: %s", why);
    // inline load in the handler (another build could inline the core)
    uint8_t c[0x80];
    std::memset(c, 0xCC, sizeof c);
    const uint8_t hi[] = { 0x83, 0x79, 0x10, 0x00, 0x78, 0x10, 0x8B, 0x05, 0, 0, 0, 0, 0x48, 0x8B, 0x49, 0x08, 0x89, 0x01, 0xC3 };
    std::memcpy(c, hi, sizeof hi);
    put_rel(c, 6, 6, 2, 0x70);
    CHECK(T->clock_find_load(c, c, c + sizeof c, 0, &tgt, &cr, why, sizeof why) == 1 && tgt == c + 0x70 && cr == nullptr, "inline: %s", why);
    // a handler that returns before any load
    const uint8_t hr[] = { 0x83, 0x79, 0x10, 0x00, 0xC3 };
    std::memcpy(c, hr, sizeof hr);
    CHECK(T->clock_find_load(c, c, c + sizeof c, 0, &tgt, &cr, why, sizeof why) == 0, "ret before load refused");
    std::printf("clock decode: done\n");
}

static void test_clock_mixer() {
    std::vector<uint32_t> g; std::vector<uint64_t> w;
    uint64_t now = 0; int st = -1; uint32_t nt = 0, na = 0, nr = 0;
    auto run = [&](int has) { return T->clock_mix(has, g.data(), w.data(), g.size(), &now, &st, &nt, &na, &nr); };
    // steady 16 ms frames
    for (int i = 0; i < 200; ++i) { g.push_back(5000 + 16u * i); w.push_back(1000000 + 16ull * i); }
    CHECK(run(1) == 1 && st == 1 && nt == 1 && na == 0, "steady: state %d trusted %u anomalies %u", st, nt, na);
    CHECK(now == 199ull * 16, "steady: output %llu (want %u)", static_cast<unsigned long long>(now), 199u * 16);
    // game paused before validation: stays candidate, follows the wall clock
    g.assign(200, 777u);
    CHECK(run(1) == 1 && st == 0 && now == 199ull * 16, "paused: state %d out %llu", st, static_cast<unsigned long long>(now));
    // paused after trust: output stops with the game
    g.clear(); w.clear();
    for (int i = 0; i < 100; ++i) { g.push_back(16u * i); w.push_back(16ull * i); }
    for (int i = 100; i < 200; ++i) { g.push_back(16u * 99); w.push_back(16ull * i); }
    CHECK(run(1) == 1 && st == 1 && now == 16ull * 99, "pause after trust: out %llu want %u", static_cast<unsigned long long>(now), 16u * 99);
    // u32 wrap is a normal step
    g.clear(); w.clear();
    for (int i = 0; i < 200; ++i) { g.push_back(0xFFFFF000u + 16u * i); w.push_back(16ull * i); }
    CHECK(run(1) == 1 && st == 1 && na == 0 && now == 199ull * 16, "wrap: state %d anomalies %u", st, na);
    // one reset after trust: anomaly, still trusted, output monotonic (run() returns -1 otherwise)
    g.clear(); w.clear();
    for (int i = 0; i < 100; ++i) { g.push_back(100000 + 16u * i); w.push_back(16ull * i); }
    for (int i = 0; i < 100; ++i) { g.push_back(16u * i); w.push_back(1600 + 16ull * i); }
    CHECK(run(1) == 1 && st == 1 && na == 1, "reset after trust: state %d anomalies %u", st, na);
    // repeated backwards steps while validating: rejected, system timer
    g.clear(); w.clear();
    for (int i = 0; i < 200; ++i) { g.push_back((i % 10 == 9) ? 0u : 10000 + 16u * i); w.push_back(16ull * i); }
    CHECK(run(1) == 1 && st == 2 && nr == 1 && nt == 0, "flapping: state %d rejected %u trusted %u", st, nr, nt);
    // implausible jump while validating restarts validation
    g.clear(); w.clear();
    for (int i = 0; i < 20; ++i) { g.push_back(16u * i); w.push_back(16ull * i); }
    g.push_back(16u * 19 + 600000); w.push_back(16ull * 20);
    CHECK(run(1) == 1 && st == 0 && na == 1, "jump: state %d anomalies %u", st, na);
    // no game timer: system timer, each step capped at 1000 ms
    g.assign(3, 0u); w = { 0, 5000, 5500 };
    CHECK(run(0) == 1 && st == 2 && now == 1500, "system only: state %d out %llu", st, static_cast<unsigned long long>(now));
    std::printf("clock mixer: done\n");
}

// ------------------------------------------------------------------ vfs (pure + fake engine)
static void test_vfs_map() {
    char out[256];
    CHECK(T->vfs_map_path("C:\\Games\\GTA6\\mods", "C:\\Games\\GTA6|G:\\", out, sizeof out) == 1 && std::strcmp(out, "G:\\mods") == 0, "map1 '%s'", out);
    CHECK(T->vfs_map_path("c:/games/gta6/mods/", "C:\\Games\\GTA6\\ | G:", out, sizeof out) == 1 && std::strcmp(out, "G:/mods") == 0, "map2 '%s'", out);
    CHECK(T->vfs_map_path("C:\\Games\\GTA6x\\mods", "C:\\Games\\GTA6|G:", out, sizeof out) == 0, "prefix boundary");
    CHECK(T->vfs_map_path("D:\\mods", "C:\\Games|G:", out, sizeof out) == 0, "not under prefix");
    CHECK(T->vfs_map_path("C:\\Games\\mods", "", out, sizeof out) == 0, "empty map");
    CHECK(T->vfs_map_path("C:\\Games\\mods", "C:\\Games", out, sizeof out) == 0, "map without |");
    CHECK(T->vfs_map_path("C:\\Games\\m\xC3\xBC", "C:\\Games|G:", out, sizeof out) == 0, "non-ASCII refused");
    std::string longp = "C:\\Games\\" + std::string(200, 'a');
    CHECK(T->vfs_map_path(longp.c_str(), "C:\\Games|G:", out, sizeof out) == 0, "too long refused");
    std::printf("vfs path map: done\n");
}

struct FakeEntry { const char* prefix; uint16_t flag, len; uint32_t pad; int32_t cap, count; void** devs; };
static_assert(sizeof(FakeEntry) == 0x20, "mount entry is 0x20 bytes");
static void* g_fake_rel_vt[81];
static void* g_fake_par_vt[81];
static void* g_fake_parent[2] = { g_fake_par_vt, nullptr };
static void* g_plat_devs[8]; static void* g_comm_devs[8];
static FakeEntry g_fake_entries[2];
static struct { int32_t cap, count; FakeEntry* entries; } g_fake_tbl;
static uint8_t g_dev_a[0x200], g_dev_b[0x200];

static uint32_t fake_par_getattr(void*, const char* p) { return std::strcmp(p, "G:/mods") == 0 ? 0x10u : 0xFFFFFFFFu; }
static void* fake_ctor(void* d) { auto* p = static_cast<uint8_t*>(d); void* vt = g_fake_rel_vt; std::memcpy(p, &vt, 8); std::memset(p + 8, 0, 8); return d; }
static void* fake_ctor_bad(void* d) { return d; }
static void fake_init(void* d, const char* root, bool ro, void* parent) {
    auto* p = static_cast<uint8_t*>(d);
    std::snprintf(reinterpret_cast<char*>(p + 0x10), 0x100, "%s", root);
    p[0x114] = ro ? 1 : 0;
    void* par = parent ? parent : static_cast<void*>(g_fake_parent);
    std::memcpy(p + 8, &par, 8);
}
static void fake_init_fault(void*, const char*, bool, void*) { *static_cast<volatile int*>(nullptr) = 1; }
static bool fake_mount_as(void* d, const char* mp) {
    for (auto& e : g_fake_entries) {
        if (std::strcmp(e.prefix, mp) != 0) continue;
        if (e.count >= e.cap) return false;
        e.devs[e.count++] = d;
        const int32_t n = static_cast<int32_t>(std::strlen(mp)) - 1;
        std::memcpy(static_cast<uint8_t*>(d) + 0x110, &n, 4);
        return true;
    }
    return false;
}
static bool fake_mount_false(void*, const char*) { return false; }

static void test_vfs_fake() {
    static void* game_dev_vt[81] = {};
    static void* game_dev[2] = { game_dev_vt, nullptr };
    g_fake_par_vt[0x168 / 8] = reinterpret_cast<void*>(&fake_par_getattr);
    g_plat_devs[0] = game_dev; g_plat_devs[1] = game_dev; g_comm_devs[0] = game_dev;
    g_fake_entries[0] = { "platform:/", 0, 10, 0, 8, 2, g_plat_devs };
    g_fake_entries[1] = { "common:/", 0, 8, 0, 8, 1, g_comm_devs };
    g_fake_tbl = { 256, 2, g_fake_entries };
    void* slot = &g_fake_tbl.entries;   // count at slot-4, capacity at slot-8
    char why[400];
    auto mount = [&](void* ctor, void* init, void* ma, const char* root, const char* mp, uint8_t* dev) {
        return T->vfs_mount_fake(ctor, init, ma, g_fake_rel_vt, slot, 0x118, root, mp, dev, why, sizeof why);
    };
    int r = mount(reinterpret_cast<void*>(&fake_ctor), reinterpret_cast<void*>(&fake_init), reinterpret_cast<void*>(&fake_mount_as),
                  "G:/mods", "platform:/", g_dev_a);
    int32_t mlen; std::memcpy(&mlen, g_dev_a + 0x110, 4);
    CHECK(r == 0 && g_fake_entries[0].count == 3 && g_plat_devs[2] == g_dev_a && mlen == 9 && g_dev_a[0x114] == 1 &&
          std::strstr(why, "newest = ours"), "mount platform: r %d count %d why %s", r, g_fake_entries[0].count, why);
    r = mount(reinterpret_cast<void*>(&fake_ctor), reinterpret_cast<void*>(&fake_init), reinterpret_cast<void*>(&fake_mount_as),
              "G:/mods", "update:/", g_dev_b);
    CHECK(r == 1 && std::strstr(why, "not in the mount table"), "absent mount point: r %d %s", r, why);
    r = mount(reinterpret_cast<void*>(&fake_ctor), reinterpret_cast<void*>(&fake_init), reinterpret_cast<void*>(&fake_mount_as),
              "G:/missing", "common:/", g_dev_b);
    CHECK(r == 1 && std::strstr(why, "missing") && g_fake_entries[1].count == 1, "missing root: r %d %s", r, why);
    r = mount(reinterpret_cast<void*>(&fake_ctor), reinterpret_cast<void*>(&fake_init), reinterpret_cast<void*>(&fake_mount_false),
              "G:/mods", "common:/", g_dev_b);
    CHECK(r == 1 && std::strstr(why, "returned false"), "MountAs false: r %d %s", r, why);
    r = mount(reinterpret_cast<void*>(&fake_ctor_bad), reinterpret_cast<void*>(&fake_init), reinterpret_cast<void*>(&fake_mount_as),
              "G:/mods", "common:/", g_dev_b);
    CHECK(r == 1 && std::strstr(why, "vtable"), "ctor without vtable: r %d %s", r, why);
    r = mount(reinterpret_cast<void*>(&fake_ctor), reinterpret_cast<void*>(&fake_init_fault), reinterpret_cast<void*>(&fake_mount_as),
              "G:/mods", "common:/", g_dev_b);
    CHECK(r == 2 && std::strstr(why, "faulted"), "faulting Init: r %d %s", r, why);
    r = mount(reinterpret_cast<void*>(&fake_ctor), reinterpret_cast<void*>(&fake_init), reinterpret_cast<void*>(&fake_mount_as),
              "G:/mods", "common:/", g_dev_b);
    CHECK(r == 0 && g_fake_entries[1].count == 2 && g_comm_devs[1] == g_dev_b, "mount common: r %d %s", r, why);
    g6_status st = H->vfs_add_overlay("C:\\", 0);
    CHECK(st == G6_E_UNSUPPORTED_BUILD, "vfs_add_overlay without a game: %d", static_cast<int>(st));
    std::printf("vfs fake engine: done\n");
}

// ------------------------------------------------------------------ single-player guard
static void test_guard() {
    struct V4 { uint8_t a[4]; int cls; } v4[] = {
        { { 127, 0, 0, 1 }, 0 }, { { 127, 255, 1, 2 }, 0 }, { { 169, 254, 10, 1 }, 1 }, { { 0, 0, 0, 0 }, 2 },
        { { 10, 1, 2, 3 }, 3 }, { { 172, 16, 0, 1 }, 3 }, { { 172, 31, 255, 1 }, 3 }, { { 172, 32, 0, 1 }, 4 },
        { { 192, 168, 1, 1 }, 3 }, { { 100, 64, 0, 1 }, 3 }, { { 8, 8, 8, 8 }, 4 }, { { 52, 1, 2, 3 }, 4 }, { { 169, 253, 0, 1 }, 4 },
    };
    for (const auto& t : v4)
        CHECK(T->guard_classify(0, t.a) == t.cls, "v4 %u.%u.%u.%u: class %d want %d", t.a[0], t.a[1], t.a[2], t.a[3],
              T->guard_classify(0, t.a), t.cls);
    struct V6 { uint8_t a[16]; int cls; } v6[] = {
        { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }, 0 },
        { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, 2 },
        { { 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 }, 1 },
        { { 0xfe, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }, 1 },
        { { 0xfe, 0xc0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }, 4 },
        { { 0xfd, 0x12, 0x34, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }, 3 },
        { { 0xfc, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 }, 3 },
        { { 0x20, 0x01, 0x48, 0x60, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x88, 0x88 }, 4 },
        { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 127, 0, 0, 1 }, 0 },     // ::ffff:127.0.0.1
        { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 8, 8, 4, 4 }, 4 },       // ::ffff:8.8.4.4
        { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 192, 168, 0, 9 }, 3 },
    };
    for (size_t i = 0; i < sizeof v6 / sizeof v6[0]; ++i)
        CHECK(T->guard_classify(1, v6[i].a) == v6[i].cls, "v6 case %zu: class %d want %d", i, T->guard_classify(1, v6[i].a), v6[i].cls);
    // decision: only ESTABLISHED (5) and SYN_SENT (3), only non-loopback non-link-local remotes
    for (int c = 0; c <= 4; ++c) {
        const int want = (c >= 2) ? 1 : 0;
        CHECK(T->guard_trips(c, 5) == want && T->guard_trips(c, 3) == want, "class %d ESTABLISHED/SYN_SENT -> %d", c, want);
        CHECK(T->guard_trips(c, 2) == 0 && T->guard_trips(c, 8) == 0 && T->guard_trips(c, 11) == 0, "class %d LISTEN/CLOSE_WAIT/TIME_WAIT ignored", c);
    }
    // latch semantics
    {
        const int ops[] = { 5, 2, 5, 1, 5, 2, 5, 5, 5, 3, 5, 2, 5, 4, 4, 5, 2, 5, 0, 1, 5 };
        const uint64_t t[] = { 0, 1000, 1000, 0, 1000, 2000, 2000, 21999, 22001, 0, 22001, 23000, 23000, 0, 0, 23000, 24000, 24000, 0, 0, 24000 };
        const size_t n = sizeof ops / sizeof ops[0];
        int out[n];
        CHECK(T->guard_gate_run(ops, t, n, out) == 1, "gate script");
        CHECK(out[0] == 0, "closed at start");
        CHECK(out[2] == 0, "a clean scan alone does not open it (no attestation)");
        CHECK(out[4] == 1, "attested + clean scan -> open");
        CHECK(out[6] == 1 && out[7] == 1 && out[8] == 0, "stale after 20 s without a clean scan (%d %d %d)", out[6], out[7], out[8]);
        CHECK(out[10] == 0, "failed scan closes it");
        CHECK(out[12] == 1, "reopens after the next clean scan");
        CHECK(out[13] == 1 && out[14] == 0, "trip reports once");
        CHECK(out[15] == 0 && out[17] == 0 && out[20] == 0, "tripped stays closed after clean scans and re-attestation");
    }
    // live: the test process has no TCP connections
    uint32_t own = 99, trip = 99; unsigned long err = 0;
    CHECK(T->guard_scan_self(&own, &trip, &err) == 1, "GetExtendedTcpTable on the test process failed (%lu)", err);
    CHECK(own == 0 && trip == 0, "test process owns %u TCP row(s), %u tripping (want 0)", own, trip);
    g6_native_call c{}; c.size = sizeof c;
    CHECK(H->native_invoke_hash(0x06843DA7060A026Bull, &c) == G6_E_NOT_ON_SCRIPT_THREAD, "invoke still refused off the script thread");
    std::printf("guard: done (live scan: %u own rows)\n", own);
}

// ------------------------------------------------------------------ scrThread fields (G-093)
static void test_thread_fields() {
    alignas(16) uint8_t thr[0x400] = {};
    const uint32_t name = 0xB407AF85u, id = 28;
    std::memcpy(thr + 0x2b8, &name, 4);
    const uint8_t live_state[4] = { 0x01, 0x00, 0xB3, 0x3F };   // stage 2 read 0x3FB30001 as a u32
    std::memcpy(thr + 0x344, live_state, 4);
    std::memcpy(thr + 0x348, &id, 4);
    uint32_t n = 0, s = 0, i = 0;
    T->thread_fields(thr, &n, &s, &i);
    CHECK(n == name && s == 1 && i == id, "thread fields: name 0x%08X state %u id %u (want state 1: a u8 at +0x344)", n, s, i);
    thr[0x344] = 3; thr[0x345] = 0x7F;   // 0x7F03 as a u32
    T->thread_fields(thr, &n, &s, &i);
    CHECK(s == 3, "thread fields: state %u, upper bytes ignored", s);
}

// ------------------------------------------------------------------ script-thread binder (G-095)
namespace {
struct Sim {
    void* b;
    uint32_t gen = 0, bound = 0;
    explicit Sim(int mode = 0, uint32_t hash = 0, uint32_t observe_ms = 3000, uint32_t absent_ms = 3000)
        : b(T->binder_create(mode, hash, observe_ms, absent_ms)) {}
    ~Sim() { T->binder_destroy(b); }
    Sim(const Sim&) = delete;
    Sim& operator=(const Sim&) = delete;
    int run(uint32_t id, uint32_t name, uint8_t state, uint64_t t) { return T->binder_run(b, id, name, state, t, &gen, &bound); }
    uint32_t binds() { uint32_t x = 0; T->binder_counts(b, &x, nullptr, nullptr, nullptr); return x; }
    uint32_t unbinds() { uint32_t x = 0; T->binder_counts(b, nullptr, &x, nullptr, nullptr); return x; }
    uint32_t gone() { uint32_t x = 0; T->binder_counts(b, nullptr, nullptr, &x, nullptr); return x; }
};
constexpr uint32_t kStub = 0xB407AF85u, kRealA = 0x5B5EEFFEu, kRealB = 0x2F44071Au, kRealC = 0x889F3695u;
}

static void test_binder() {
    CHECK(T->binder_create(3, 0, 0, 0) == nullptr, "binder: bad mode refused");
    {   // Stage-3 shape: short-lived threads at state 1 (0xB407AF85), real scripts at 3/2. Bind only after the
        // observation window, never a state-1 thread, and keep the binding while the real thread runs.
        Sim s;
        int early_ticks = 0, stub_ticks = 0, ticks = 0;
        uint32_t stub_id = 100;
        for (uint64_t t = 0; t < 20000; t += 100) {
            if (t % 900 == 0) ++stub_id;                                   // a new stub instance every 0.9 s
            stub_ticks += s.run(stub_id, kStub, 1, t);
            const int k = s.run(2, kRealA, (t / 100) % 2 ? 3 : 2, t + 1);
            if (t < 3000) early_ticks += k; else ticks += k;
        }
        CHECK(early_ticks == 0, "binder: no tick inside the observation window (%d)", early_ticks);
        CHECK(stub_ticks == 0, "binder: a thread at state 1 never ticks (%d)", stub_ticks);
        CHECK(s.bound == 2 && s.binds() == 1 && s.unbinds() == 0, "binder: bound %u, binds %u, unbinds %u", s.bound, s.binds(),
              s.unbinds());
        CHECK(ticks >= 169, "binder: ticks %d on the bound thread after the window (want every call from ~3.1 s)", ticks);
    }
    {   // Prefer the longer continuous presence: A runs since 0 s, B since 2 s; both eligible at 5 s.
        Sim s;
        for (uint64_t t = 0; t < 6000; t += 100) {
            if (t >= 2000) s.run(3, kRealB, 3, t);
            s.run(2, kRealA, 3, t + 1);
        }
        CHECK(s.bound == 2, "binder: longest continuous presence wins (bound %u)", s.bound);
    }
    {   // bind=hash only considers the host hash, even when another thread is older.
        Sim s(1, kRealB);
        for (uint64_t t = 0; t < 8000; t += 100) {
            s.run(2, kRealA, 3, t);
            if (t >= 1000) s.run(3, kRealB, 2, t + 1);
        }
        CHECK(s.bound == 3, "binder hash: bound %u (want 3)", s.bound);
        Sim o(2);
        int k = 0;
        for (uint64_t t = 0; t < 8000; t += 100) k += o.run(2, kRealA, 3, t);
        CHECK(k == 0 && o.bound == 0 && o.binds() == 0, "binder observe: never binds");
    }
    {   // Bound thread finishes (state 4..7): the replacement takes over on the same call.
        Sim s;
        for (uint64_t t = 0; t < 5000; t += 100) { s.run(2, kRealA, 3, t); s.run(3, kRealB, 3, t + 1); }
        const uint32_t g0 = s.gen;
        CHECK(s.bound == 2, "binder: A bound first (%u)", s.bound);
        s.run(2, kRealA, 5, 5000);
        CHECK(s.bound == 3 && s.gen == g0 + 1 && s.unbinds() == 1, "binder: finishing A -> B bound (bound %u gen %u -> %u)",
              s.bound, g0, s.gen);
    }
    {   // Bound thread disappears; a replacement takes over after rebind_absent_ms of others running.
        Sim s;
        uint64_t switched = 0;
        for (uint64_t t = 0; t < 25000; t += 100) {
            if (t < 8000) s.run(2, kRealA, 3, t);
            s.run(3, kRealB, 3, t + 1);
            if (!switched && s.bound == 3) switched = t;
        }
        CHECK(switched >= 8000 + 3000 - 200 && switched <= 8000 + 3000 + 200, "binder: replacement after absence at %llu ms "
              "(want ~11000)", static_cast<unsigned long long>(switched));
        CHECK(s.binds() == 2 && s.unbinds() == 1, "binder: one rebind (binds %u unbinds %u)", s.binds(), s.unbinds());
        CHECK(s.gone() >= 1, "binder: the vanished thread is forgotten (gone %u)", s.gone());
    }
    {   // A global stall (load screen: no Run calls at all) is not absence.
        Sim s;
        for (uint64_t t = 0; t < 5000; t += 100) { s.run(2, kRealA, 3, t); s.run(3, kRealB, 3, t + 1); }
        const uint32_t b0 = s.bound;
        for (uint64_t t = 25000; t < 27000; t += 100) { s.run(3, kRealB, 3, t + 1); s.run(2, kRealA, 3, t); }
        CHECK(s.bound == b0 && s.binds() == 1 && s.unbinds() == 0, "binder: stall keeps the binding (bound %u -> %u, binds %u)",
              b0, s.bound, s.binds());
    }
    {   // Tick rate across rebinds: 10 Run calls/s per thread. A finishes at 10 s (state 5), B vanishes at 20 s.
        Sim s;
        int win[40] = {};
        for (uint64_t t = 0; t < 40000; t += 100) {
            if (t < 10000) win[t / 1000] += s.run(1, kRealA, t == 9900 ? 5 : 3, t);
            if (t < 20000) win[t / 1000] += s.run(2, kRealB, 2, t + 1);
            win[t / 1000] += s.run(3, kRealC, 3, t + 2);
        }
        bool steady = true;
        for (int w = 4; w < 40; ++w) {
            if (w >= 20 && w <= 23) continue;                    // the absence window after B vanished
            if (win[w] < 9 || win[w] > 10) { steady = false; std::printf("    window %d s: %d ticks\n", w, win[w]); }
        }
        CHECK(steady, "binder: 9..10 ticks per second before, between and after both rebinds");
        int dup = 0;
        for (int w = 0; w < 40; ++w) dup += win[w] > 10;
        CHECK(dup == 0 && s.binds() == 3, "binder: never more than one ticking thread per call (binds %u)", s.binds());
    }
    {   // Two OS threads race for the first binding: exactly one winner, and only it ever ticks.
        // Shared clock (one tick per 4 calls); observe 1 ms, so both become eligible together; absence 60 s,
        // so a descheduled worker is never "absent" and every extra bind would be a race.
        Sim s(0, 0, 1, 60000);
        std::atomic<uint64_t> clock{ 0 };
        std::atomic<int> go{ 0 };
        std::atomic<uint32_t> tick_ids[2] = { 0, 0 };
        std::atomic<int> ticks[2] = { 0, 0 };
        auto worker = [&](int k) {
            while (!go.load()) {}
            uint32_t g = 0, b = 0;
            for (int i = 0; i < 20000; ++i) {
                const uint64_t t = clock.fetch_add(1) / 4;
                if (T->binder_run(s.b, 500 + k, kRealA + k, 3, t, &g, &b)) { ticks[k].fetch_add(1); tick_ids[k].store(500 + k); }
            }
        };
        std::thread a(worker, 0), b(worker, 1);
        go.store(1);
        a.join();
        b.join();
        const int winners = (ticks[0].load() > 0) + (ticks[1].load() > 0);
        CHECK(winners == 1 && s.binds() == 1 && s.unbinds() == 0, "binder race: %d thread(s) ticked (%d / %d), binds %u",
              winners, ticks[0].load(), ticks[1].load(), s.binds());
    }
}

// ------------------------------------------------------------------ simulated host TLS rewrite (G-091)
// Byte-for-byte the rewrite of DexNom crates/victory-loader/src/tls.rs `patch` (@2e01ab4), which VIctory-family
// hosts apply to every executable section when the image does not get TLS index 0 (always, mapped as a DLL):
// `mov r64, gs:[0x58]` = 65 (48|4C) 8B ModRM(&C7 == 04, reg != rsp) 25 58 00 00 00
//   -> E8 rel32(thunks + reg*32) 0F 1F 40 00, then the scan continues after the 9 bytes.
// The thunk page sits within rel32 reach; live it was 0x10000 below the image (findings/live stage 1).
static constexpr size_t kExpectedTlsLoads = 53246;   // 1.0.2.1: all 53,246 hits are instruction starts (tls.rs)

static size_t host_patch(uint8_t* code, size_t len, uintptr_t at, uintptr_t thunks) {
    size_t count = 0;
    for (size_t i = 0; i + 9 <= len;) {
        const uint8_t* c = code + i;
        const uint8_t rex = c[1];
        const unsigned reg = ((c[3] >> 3) & 7u) | ((rex & 4) ? 8u : 0u);
        if (c[0] == 0x65 && (rex == 0x48 || rex == 0x4C) && c[2] == 0x8B && (c[3] & 0xC7) == 0x04 && c[4] == 0x25 &&
            c[5] == 0x58 && c[6] == 0 && c[7] == 0 && c[8] == 0 && reg != 4) {
            const int64_t rel = static_cast<int64_t>(thunks + reg * 32) - static_cast<int64_t>(at + i + 5);
            const int32_t rel32 = static_cast<int32_t>(rel);
            code[i] = 0xE8;
            std::memcpy(code + i + 1, &rel32, 4);
            const uint8_t nop4[4] = { 0x0F, 0x1F, 0x40, 0x00 };
            std::memcpy(code + i + 5, nop4, 4);
            ++count;
            i += 9;
        } else {
            ++i;
        }
    }
    return count;
}

static size_t simulate_host_tls_rewrite(uint8_t* img, size_t img_size) {
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(img + reinterpret_cast<const IMAGE_DOS_HEADER*>(img)->e_lfanew);
    const auto* sh = IMAGE_FIRST_SECTION(nt);
    const uintptr_t thunks = reinterpret_cast<uintptr_t>(img) - 0x10000;
    size_t n = 0;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (!(sh[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const size_t len = std::min<size_t>(sh[i].Misc.VirtualSize, img_size - std::min<size_t>(img_size, sh[i].VirtualAddress));
        n += host_patch(img + sh[i].VirtualAddress, len, reinterpret_cast<uintptr_t>(img) + sh[i].VirtualAddress, thunks);
    }
    return n;
}

static void test_host_rewrite() {
    // rax (48/04), r8 (4C/04), r12 (4C/24), rsp (48/24: skipped by the host), a 4? REX the host ignores (41)
    uint8_t code[] = { 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0,
                       0x65, 0x4C, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0,
                       0x65, 0x4C, 0x8B, 0x24, 0x25, 0x58, 0, 0, 0,
                       0x65, 0x48, 0x8B, 0x24, 0x25, 0x58, 0, 0, 0,
                       0x65, 0x41, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0, 0xC3 };
    const uintptr_t at = 0x7ffc3ce80000ull, thunks = 0x7ffc3ce70000ull;
    CHECK(host_patch(code, sizeof code, at, thunks) == 3, "host rewrite: 3 loads patched");
    auto target = [&](size_t i) { int32_t r; std::memcpy(&r, code + i + 1, 4); return at + i + 5 + static_cast<int64_t>(r); };
    CHECK(code[0] == 0xE8 && target(0) == thunks + 0 * 32 && code[5] == 0x0F && code[6] == 0x1F && code[7] == 0x40 && code[8] == 0,
          "host rewrite: rax load -> call thunk[0]; nop4");
    CHECK(code[9] == 0xE8 && target(9) == thunks + 8 * 32, "host rewrite: r8 load -> call thunk[8]");
    CHECK(code[18] == 0xE8 && target(18) == thunks + 12 * 32, "host rewrite: r12 load -> call thunk[12]");
    CHECK(code[27] == 0x65 && code[36] == 0x65, "host rewrite: rsp and REX 41 forms left alone");
}

// ------------------------------------------------------------------ script objects (G-120)
struct ObjSeen {
    int calls = 0;
    const void* s0 = nullptr;   // args[0] as the native saw it
    uint64_t a1 = 0;
    const void* t2 = nullptr;
    uint64_t a3 = 0;
};
static void G6_CALL obj_fn(g6_native_call* c, void* user) {
    auto* o = static_cast<ObjSeen*>(user);
    ++o->calls;
    o->s0 = reinterpret_cast<const void*>(static_cast<uintptr_t>(c->args[0]));
    o->a1 = c->args[1];
    o->t2 = reinterpret_cast<const void*>(static_cast<uintptr_t>(c->args[2]));
    o->a3 = c->args[3];
}
static void test_objects() {
    alignas(16) static uint8_t type_rec[0x88], elem_rec[0x88];
    const char* hello = "hello";
    const char* objective = "Lose the cops";
    g6_native_call c{};
    c.size = sizeof c;
    c.argc = 4;
    c.args[0] = reinterpret_cast<uintptr_t>(hello);
    c.args[1] = 42;
    c.args[2] = reinterpret_cast<uintptr_t>(objective);
    c.args[3] = 0;                       // a null String stays 0
    c.string_slots = 0x9;                // slots 0 and 3
    c.text_slots = 0x4;                  // slot 2
    ObjSeen o;
    CHECK(T->objects_call(type_rec, elem_rec, 1, &c, obj_fn, &o) == G6_OK && o.calls == 1, "objects_call ok");
    const uint8_t* s = static_cast<const uint8_t*>(o.s0);
    CHECK(s && s != reinterpret_cast<const uint8_t*>(hello), "slot 0 became an object");
    if (s) {
        const void* tr; const void* er; uint32_t cap, stride; uint64_t q18;
        std::memcpy(&tr, s + G6_SSTR_TYPE, 8); std::memcpy(&er, s + G6_SSTR_ELEM, 8);
        std::memcpy(&cap, s + G6_SSTR_CAPACITY, 4); std::memcpy(&stride, s + G6_SSTR_STRIDE, 4); std::memcpy(&q18, s + G6_SSTR_Q18, 8);
        CHECK(tr == type_rec && er == elem_rec, "String records at +0x00 / +0x20");
        CHECK(g6_script_string_length(s) == 5 && cap == 6 && stride == 1 && s[G6_SSTR_FLAGS] == 0 && q18 == 9,
              "String header: length 5, capacity 6, stride 1, inline, +0x18 = 9");
        CHECK(std::strcmp(g6_script_string_text(s), "hello") == 0 && s[G6_SSTR_TEXT + 5] == 0, "String text inline at +0x28");
    }
    CHECK(o.a1 == 42 && o.a3 == 0, "unmasked slot untouched, null String passed as 0");
    const char* got = o.t2 ? g6_script_text_read(o.t2) : nullptr;
    CHECK(got && std::strcmp(got, objective) == 0, "text object read through +0x18 and virtual +0x18: %s", got ? got : "(null)");
    CHECK(c.args[0] == reinterpret_cast<uintptr_t>(hello) && c.args[2] == reinterpret_cast<uintptr_t>(objective),
          "caller's slots restored after the call");
    ObjSeen o2;
    CHECK(T->objects_call(type_rec, elem_rec, 1, &c, obj_fn, &o2) == G6_OK && o2.s0 == o.s0 && o2.t2 == o.t2,
          "the same text gives the same (interned) object");
    uint32_t ns = 0, nt = 0, ntmp = 0; size_t nb = 0;
    T->objects_stats(&ns, &nt, &ntmp, &nb);
    CHECK(ns >= 1 && nt >= 1 && ntmp == 0 && nb > 0, "interned: %u strings, %u texts, %zu bytes", ns, nt, nb);
    // refusals change nothing and do not call the native
    ObjSeen o3;
    c.text_slots = 0x1;  // overlaps string_slots
    CHECK(T->objects_call(type_rec, elem_rec, 1, &c, obj_fn, &o3) == G6_E_INVALID_ARG && o3.calls == 0, "overlapping masks refused");
    c.text_slots = 0x10;  // beyond argc
    CHECK(T->objects_call(type_rec, elem_rec, 1, &c, obj_fn, &o3) == G6_E_INVALID_ARG && o3.calls == 0, "mask beyond argc refused");
    c.text_slots = 0x4;
    CHECK(T->objects_call(nullptr, nullptr, 1, &c, obj_fn, &o3) == G6_E_NO_SUCH_ANCHOR && o3.calls == 0,
          "String refused without the records");
    CHECK(T->objects_call(type_rec, elem_rec, 0, &c, obj_fn, &o3) == G6_E_NO_SUCH_ANCHOR && o3.calls == 0,
          "text refused when the text path did not check out");
    CHECK(c.args[0] == reinterpret_cast<uintptr_t>(hello) && c.args[2] == reinterpret_cast<uintptr_t>(objective), "refusals leave the slots");
    c.size = G6_NATIVE_CALL_V3_SIZE;  // an API 0.3 caller: no masks
    ObjSeen o4;
    CHECK(T->objects_call(nullptr, nullptr, 0, &c, obj_fn, &o4) == G6_OK && o4.s0 == hello, "API 0.3 call: masks ignored");
}

// ------------------------------------------------------------------ UI content overrides (G-119)
// RBF0 documents built token by token (the gta6mod.formats.rbf rules).
struct RbfB {
    std::vector<uint8_t> b;
    std::vector<std::string> names;
    bool wide = true;
    explicit RbfB(bool version = true) : wide(version) {
        b = { 'R', 'B', 'F', '0' };
        if (version) b.insert(b.end(), { 0xFB, 0xFF, 0x01, 0x00 });
    }
    void u16(uint16_t v) { b.push_back(static_cast<uint8_t>(v)); b.push_back(static_cast<uint8_t>(v >> 8)); }
    void head(const std::string& n, uint8_t typ) {
        for (size_t i = 0; i < names.size(); ++i)
            if (names[i] == n) { b.push_back(static_cast<uint8_t>(i)); b.push_back(typ); return; }
        b.push_back(static_cast<uint8_t>(names.size())); b.push_back(typ);
        names.push_back(n);
        u16(static_cast<uint16_t>(n.size()));
        b.insert(b.end(), n.begin(), n.end());
    }
    RbfB& elem(const std::string& n, uint16_t nattr) { head(n, 0x00); u16(0); u16(0); u16(nattr); return *this; }
    RbfB& integer(const std::string& n, int64_t v) {
        head(n, 0x10);
        for (size_t i = 0; i < (wide ? 8u : 4u); ++i) b.push_back(static_cast<uint8_t>(static_cast<uint64_t>(v) >> (8 * i)));
        return *this;
    }
    RbfB& str(const std::string& n, const std::string& v) { head(n, 0x60); u16(static_cast<uint16_t>(v.size())); b.insert(b.end(), v.begin(), v.end()); return *this; }
    RbfB& flag(const std::string& n, bool v) { head(n, v ? 0x20 : 0x30); return *this; }
    RbfB& text(const std::string& t) {
        b.push_back(0xFD); b.push_back(0xFF);
        const uint32_t k = static_cast<uint32_t>(t.size() + 1);
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(k >> (8 * i)));
        b.insert(b.end(), t.begin(), t.end()); b.push_back(0);
        return *this;
    }
    RbfB& close() { b.push_back(0xFF); b.push_back(0xFF); return *this; }
};

static std::vector<uint8_t> prefab_doc(const std::string& id, int64_t width, const char* root = "rage__fwuiPrefab") {
    RbfB d;
    d.elem(root, 1).str("Id", id).elem("PrefabObject", 2).str("type", "rage__fwuiPanel").flag("Visible", true)
     .integer("maxWidth", width).elem("Label", 0).text("x").close().close().close();
    return d.b;
}

static void test_ui_content_pure() {
    char root[160], why[200];
    const std::vector<uint8_t> ok = prefab_doc("hud/controls/ammo/ammo_counter", 242);
    CHECK(T->rbf0_check(ok.data(), ok.size(), root, sizeof root, why, sizeof why) == 1 && std::strcmp(root, "rage__fwuiPrefab") == 0,
          "valid prefab: root %s (%s)", root, why);
    RbfB legacy(false);
    legacy.elem("uiCreditsConfig", 0).integer("Pages", 3).close();
    CHECK(T->rbf0_check(legacy.b.data(), legacy.b.size(), root, sizeof root, why, sizeof why) == 1, "legacy form (4-byte numbers): %s", why);
    struct Bad { const char* what; std::vector<uint8_t> b; const char* expect; };
    std::vector<Bad> bad;
    { auto v = ok; v.pop_back(); bad.push_back({ "truncated", v, "truncated" }); }
    { auto v = ok; v[3] = '1'; bad.push_back({ "magic", v, "magic" }); }
    { auto v = ok; v.push_back(0); bad.push_back({ "trailing byte", v, "after the root" }); }
    { RbfB d; d.elem("A", 2).str("x", "1").close(); bad.push_back({ "attributes pending at close", d.b, "pending" }); }
    { RbfB d; d.elem("A", 0); d.b.push_back(0xFC); d.b.push_back(0x10); bad.push_back({ "reserved token", d.b, "reserved" }); }
    { RbfB d; d.elem("A", 0); d.b.push_back(5); d.b.push_back(0x20); bad.push_back({ "undefined descriptor", d.b, "undefined" }); }
    { RbfB d; d.elem("A", 0); d.head("v", 0x70); bad.push_back({ "unknown value type", d.b, "unknown value type" }); }
    { RbfB d; d.elem("A", 0).elem("\xC3\xA9", 0).close().close(); bad.push_back({ "non-ASCII name", d.b, "ASCII" }); }
    { RbfB d; d.elem("A", 1); d.text("t"); bad.push_back({ "content while attributes pending", d.b, "pending" }); }
    { RbfB d; for (int i = 0; i < 257; ++i) d.elem("E", 0); for (int i = 0; i < 257; ++i) d.close(); bad.push_back({ "depth 257", d.b, "deeper" }); }
    { RbfB d; d.elem("A", 0); bad.push_back({ "unterminated", d.b, "unterminated" }); }
    { RbfB d; d.b.push_back(0xFF); d.b.push_back(0xFF); bad.push_back({ "close without element", d.b, "close without" }); }
    { RbfB d; d.str("v", "x"); bad.push_back({ "value outside an element", d.b, "outside" }); }
    for (const Bad& x : bad) {
        why[0] = 0;
        CHECK(T->rbf0_check(x.b.data(), x.b.size(), root, sizeof root, why, sizeof why) == 0 && std::strstr(why, x.expect) != nullptr,
              "RBF0 refused (%s): %s", x.what, why);
    }
    struct NameCase { const char* rel; int ok; uint32_t h; };
    const NameCase nc[] = {
        { "hud/controls/ammo/ammo_counter.zmt", 1, 0x03c297ddu },       // findings/phase5/35 §1.3
        { "HUD\\Controls\\Ammo\\Ammo_Counter.ZMT", 1, 0x03c297ddu },    // case and separators do not matter
        { "hud/feeds/toast/toast_template.zmt", 1, 0xd749b4b8u },
        { "0x03C297DD.zmt", 1, 0x03c297ddu },                           // unnamed rows by name32
        { "_unnamed/0x0000018f.zmt", 1, 0x0000018fu },
        { "0x03c297d.zmt", 1, 0 },                                      // 7 digits: an ordinary name, hashed
        { "hud/ammo_counter.xml", 0, 0 }, { "hud/../ammo.zmt", 0, 0 }, { "hud//ammo.zmt", 0, 0 }, { ".zmt", 0, 0 },
        { "hud/\x01.zmt", 0, 0 }, { "hud/\xC3\xA9.zmt", 0, 0 }, { "./a.zmt", 0, 0 },
    };
    for (const NameCase& c : nc) {
        uint32_t h = 0;
        why[0] = 0;
        const int r = T->ui_name32(c.rel, &h, why, sizeof why);
        CHECK(r == c.ok && (!c.ok || !c.h || h == c.h), "name32 of '%s': %d 0x%08x (%s)", c.rel, r, h, why);
    }
    std::printf("ui_content pure: done\n");
}

// Fake MetaDataStore::Load: the real 24-byte prologue (pushes, sub rsp,0x118, mov esi,edx, mov r14,r8), then the raw
// branch in C++: data = map+8, size = sum of the count byte's chunk sizes; records what it was given.
struct LoadSeen { int calls = 0; uint32_t index = 0; uint64_t size = 0; const uint8_t* data = nullptr; uint8_t head[48] = {}; };
static LoadSeen g_load_seen;
static uint64_t fake_load_body(void* store, uint32_t index, void* info) {
    (void)store;
    ++g_load_seen.calls;
    g_load_seen.index = index;
    const uint8_t* map = *static_cast<uint8_t* const*>(info);
    uint64_t size = 0;
    for (unsigned c = 0; c < map[0]; ++c) { uint64_t s; std::memcpy(&s, map + 0x20 + c * 0x18, 8); size += s; }
    const uint8_t* data; std::memcpy(&data, map + 8, 8);
    g_load_seen.size = size;
    g_load_seen.data = data;
    std::memcpy(g_load_seen.head, data, static_cast<size_t>(std::min<uint64_t>(size, sizeof g_load_seen.head)));
    return 0x77;
}
typedef uint64_t (*FakeLoadFn)(void*, uint32_t, void*);

struct FakeMap {   // MetaDataStore name map: nodes {hash, slot, next}, heads, bucket count (FindSlot 0x142221190)
    uint32_t nodes[64 * 3];
    uint32_t heads[7];
    uint32_t n = 0;
    FakeMap() { std::memset(heads, 0xFF, sizeof heads); }
    void add(uint32_t hash, uint32_t slot) {
        uint32_t* nd = nodes + 3 * n;
        nd[0] = hash; nd[1] = slot; nd[2] = heads[hash % 7];
        heads[hash % 7] = n++;
    }
};

static void put_store(uint8_t* store, uint32_t base, FakeMap& m) {
    std::memset(store, 0, 0x100);
    std::memcpy(store + 0x08, &base, 4);
    const uint64_t nodes = reinterpret_cast<uint64_t>(m.nodes), heads = reinterpret_cast<uint64_t>(m.heads);
    const uint32_t buckets = 7;
    std::memcpy(store + 0x80, &nodes, 8);
    std::memcpy(store + 0x90, &heads, 8);
    std::memcpy(store + 0x98, &buckets, 4);
}

static bool write_file_w(const std::wstring& path, const std::vector<uint8_t>& b) {
    for (size_t i = 1; i < path.size(); ++i)
        if (path[i] == L'\\') CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    const bool ok = WriteFile(f, b.data(), static_cast<DWORD>(b.size()), &w, nullptr) && w == b.size();
    CloseHandle(f);
    return ok;
}
static void remove_tree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring n = fd.cFileName;
            if (n == L"." || n == L"..") continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(dir + L"\\" + n);
            else DeleteFileW((dir + L"\\" + n).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

static void test_ui_content_mock() {
    uint8_t* P = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    CHECK(P != nullptr, "VirtualAlloc (fake Load)");
    if (!P) return;
    std::memset(P, 0xCC, 0x1000);
    std::vector<uint8_t> stub = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
                                  0x48, 0x81, 0xEC, 0x18, 0x01, 0x00, 0x00, 0x89, 0xD6, 0x4D, 0x89, 0xC6,   // == build_consts kLoadHead
                                  0x48, 0x89, 0xCF,                     // mov rdi,rcx
                                  0x48, 0x89, 0xF9, 0x89, 0xF2, 0x4D, 0x89, 0xF0,   // rcx = rdi, edx = esi, r8 = r14
                                  0x48, 0xB8 };                         // mov rax, imm64
    const uint64_t body = reinterpret_cast<uint64_t>(&fake_load_body);
    for (int i = 0; i < 8; ++i) stub.push_back(static_cast<uint8_t>(body >> (8 * i)));
    stub.insert(stub.end(), { 0xFF, 0xD0, 0x48, 0x81, 0xC4, 0x18, 0x01, 0x00, 0x00,
                              0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5C, 0x41, 0x5D, 0x41, 0x5E, 0x41, 0x5F, 0xC3 });
    std::memcpy(P, stub.data(), stub.size());
    const uint8_t loop_fn[] = { 0xE2, 0xFE, 0xC3 };   // loop $: the trampoline builder refuses it
    std::memcpy(P + 0x200, loop_fn, sizeof loop_fn);
    DWORD old;
    VirtualProtect(P, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), P, 0x1000);
    const auto load = reinterpret_cast<FakeLoadFn>(P);
    uint8_t before[32];
    std::memcpy(before, P, sizeof before);

    // names, slots and the replacement files
    uint32_t h_ammo = 0, h_screen = 0, h_res = 0, h_psin = 0;
    char why[200];
    T->ui_name32("hud/controls/ammo/ammo_counter.zmt", &h_ammo, why, sizeof why);
    T->ui_name32("screens/other.zmt", &h_screen, why, sizeof why);
    T->ui_name32("hud/res_entry.zmt", &h_res, why, sizeof why);
    T->ui_name32("hud/psin_entry.zmt", &h_psin, why, sizeof why);
    FakeMap map;
    map.add(h_ammo, 5); map.add(h_screen, 6); map.add(h_res, 7); map.add(h_psin, 8); map.add(0x11111111u, 9); map.add(0x00c0ffeeu, 10);
    alignas(16) static uint8_t store[0x100], other_store[0x100];
    put_store(store, 100, map);
    put_store(other_store, 100, map);
    static uint32_t bits[8] = {};
    bits[(100 + 7) >> 5] |= 1u << ((100 + 7) & 31);   // slot 7 is a resource entry
    static const uint32_t* bits_ptr = bits;

    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = std::wstring(tmp) + L"g6rt_ui_content_" + std::to_wstring(GetCurrentProcessId());
    const std::wstring dir = root + L"\\data\\ui\\ui_content\\";
    remove_tree(root);
    const std::vector<uint8_t> repl = prefab_doc("hud/controls/ammo/ammo_counter", 300);
    const std::vector<uint8_t> orig = prefab_doc("hud/controls/ammo/ammo_counter", 242);
    CHECK(repl.size() == orig.size() && repl != orig, "replacement differs from the original by the edited value only");
    bool w = write_file_w(dir + L"hud\\controls\\ammo\\ammo_counter.zmt", repl);
    w &= write_file_w(dir + L"screens\\other.zmt", prefab_doc("screens/other", 1, "UIScreen"));
    w &= write_file_w(dir + L"hud\\res_entry.zmt", prefab_doc("hud/res_entry", 1));
    w &= write_file_w(dir + L"hud\\psin_entry.zmt", prefab_doc("hud/psin_entry", 1));
    w &= write_file_w(dir + L"0x00C0FFEE.zmt", prefab_doc("unnamed", 7));
    w &= write_file_w(dir + L"zz_dup\\0x03c297dd.zmt", prefab_doc("dup", 1));         // same name32 as ammo_counter: skipped
    auto broken = repl; broken.resize(broken.size() - 3);
    w &= write_file_w(dir + L"hud\\broken.zmt", broken);                                // invalid RBF0: skipped
    w &= write_file_w(dir + L"readme.txt", { 'h', 'i' });                               // not .zmt: ignored
    CHECK(w, "replacement files written below %ls", dir.c_str());

    alignas(16) uint8_t omap[0x70] = {};
    const uint8_t psin[16] = { 'P', 'S', 'I', 'N', 0, 0, 0, 0x10 };
    struct { const uint8_t* map; uint32_t sidx; uint32_t pad; const char* name; } info = { omap, 0, 0, "" };
    auto set_orig = [&](const uint8_t* data, uint64_t size) {
        std::memset(omap, 0, sizeof omap);
        omap[0] = 1;
        std::memcpy(omap + 8, &data, 8);
        std::memcpy(omap + 0x10, &data, 8);
        std::memcpy(omap + 0x20, &size, 8);
    };
    auto call = [&](void* st, uint32_t index, const uint8_t* data, uint64_t size) {
        set_orig(data, size);
        g_load_seen = LoadSeen{};
        return load(st, index, &info);
    };
    auto got_repl = [&]() { return g_load_seen.calls == 1 && g_load_seen.size == repl.size() && std::memcmp(g_load_seen.head, repl.data(), 48) == 0; };
    auto got_orig = [&](const uint8_t* data, uint64_t size) { return g_load_seen.calls == 1 && g_load_seen.data == data && g_load_seen.size == size; };

    char rep[600];
    volatile int gate = 1;
    CHECK(T->ui_content_start_fake(nullptr, store, &bits_ptr, root.c_str(), &gate, rep, sizeof rep) == 2, "incomplete engine refused: %s", rep);
    CHECK(T->ui_content_start_fake(P + 0x200, store, &bits_ptr, root.c_str(), &gate, rep, sizeof rep) == 3 && std::memcmp(P + 0x200, loop_fn, sizeof loop_fn) == 0,
          "unhookable Load: failed, nothing written: %s", rep);
    const std::wstring empty = root + L"_empty";
    CreateDirectoryW(empty.c_str(), nullptr);
    CHECK(T->ui_content_start_fake(P, store, &bits_ptr, empty.c_str(), &gate, rep, sizeof rep) == 1 && std::memcmp(P, before, sizeof before) == 0,
          "no ui_content folder: nothing hooked: %s", rep);
    RemoveDirectoryW(empty.c_str());

    const int st = T->ui_content_start_fake(P, store, &bits_ptr, root.c_str(), &gate, rep, sizeof rep);
    std::printf("ui_content mock start: %s\n", rep);
    uint32_t files = 0, subs = 0, falls = 0, calls = 0, faults = 0;
    T->ui_content_stats(&files, &subs, &falls, &calls, &faults);
    CHECK(st == 0 && files == 5, "start active with 5 replacements (got %d, %u files)", st, files);
    CHECK(std::memcmp(P, before, sizeof before) != 0, "Load patched while active");
    CHECK(T->ui_content_start_fake(P, store, &bits_ptr, root.c_str(), &gate, rep, sizeof rep) == 2, "second start refused: %s", rep);

    CHECK(call(store, 5, orig.data(), orig.size()) == 0x77 && got_repl(), "slot 5 (ammo_counter) served from the replacement");
    { const uint8_t* d; std::memcpy(&d, omap + 8, 8); CHECK(omap[0] == 1 && d == orig.data() && info.map == omap,
                                                            "caller's info and map untouched (still the original bytes)"); }
    CHECK(call(store, 5 | (3u << 22), orig.data(), orig.size()) == 0x77 && got_repl(), "module bits above the local index ignored");
    const std::vector<uint8_t> unnamed = prefab_doc("unnamed", 7);
    CHECK(call(store, 10, orig.data(), orig.size()) == 0x77 && g_load_seen.size == unnamed.size() &&
          std::memcmp(g_load_seen.head, unnamed.data(), 48) == 0, "slot 10 (0x00C0FFEE.zmt) served from its replacement");
    CHECK(call(store, 9, orig.data(), orig.size()) == 0x77 && got_orig(orig.data(), orig.size()), "slot 9 (no replacement) unchanged");
    CHECK(call(store, 6, orig.data(), orig.size()) == 0x77 && got_orig(orig.data(), orig.size()), "slot 6: root differs (UIScreen vs prefab): original kept");
    CHECK(call(store, 7, orig.data(), orig.size()) == 0x77 && got_orig(orig.data(), orig.size()), "slot 7: resource entry: original kept");
    CHECK(call(store, 8, psin, sizeof psin) == 0x77 && got_orig(psin, sizeof psin), "slot 8: original is PSIN: kept");
    CHECK(call(other_store, 5, orig.data(), orig.size()) == 0x77 && got_orig(orig.data(), orig.size()), "another store sharing Load: unchanged");
    CHECK(call(store, 0x3fffff, orig.data(), orig.size()) == 0x77 && got_orig(orig.data(), orig.size()), "invalid index passes through");
    gate = 0;
    CHECK(call(store, 5, orig.data(), orig.size()) == 0x77 && got_orig(orig.data(), orig.size()), "guard closed: original kept");
    gate = 1;
    T->ui_content_stats(&files, &subs, &falls, &calls, &faults);
    CHECK(subs == 3 && falls == 4 && faults == 0, "counters: %u substitutions (want 3), %u fallbacks (want 4), %u faults", subs, falls, faults);

    T->ui_content_stop();
    CHECK(std::memcmp(P, before, sizeof before) == 0, "stop restores the Load bytes");
    CHECK(call(store, 5, orig.data(), orig.size()) == 0x77 && got_orig(orig.data(), orig.size()), "after stop: original");
    T->ui_content_stop();   // idempotent
    CHECK(T->ui_content_start_fake(P, store, &bits_ptr, root.c_str(), &gate, rep, sizeof rep) == 0, "restart after stop: %s", rep);
    CHECK(call(store, 5, orig.data(), orig.size()) == 0x77 && got_repl(), "restart serves the replacement again");
    T->ui_content_stop();
    CHECK(std::memcmp(P, before, sizeof before) == 0, "second stop restores the bytes");
    remove_tree(root);
    VirtualFree(P, 0, MEM_RELEASE);   // safe here: no thread is inside the fake Load
    std::printf("ui_content mock: done\n");
}

// ------------------------------------------------------------------ dump (optional)
// ------------------------------------------------------------------ input layer (input.cpp, sdk/docs/input.md)
// The runtime's own host side: API 0.5 table, script-thread rule, the LarpCity page v2 found at a test address
// (VirtualQuery + header checks), its pad and keys read, claims and injection written, the gate and teardown
// clearing them, keys without the page. Page offsets and GameInput bits from docs/larp_input_page_v2.md.
namespace inp {
struct Ctx {
    const g6_input_api* in = nullptr;
    g6_input_action up = 0, clutch = 0, tap = 0;
    g6_input_action_state up_s{}, clutch_s{}, tap_s{};
    g6_status inject_st = G6_E_INTERNAL;
    bool inject = false;
};
static uint32_t& u32(uint8_t* page, size_t off) { return *reinterpret_cast<uint32_t*>(page + off); }
static float& f32(uint8_t* page, size_t off) { return *reinterpret_cast<float*>(page + off); }
static int scripts(void* user) {
    Ctx& c = *static_cast<Ctx*>(user);
    c.up_s = g6_input_action_state{};
    c.up_s.size = sizeof c.up_s;
    c.clutch_s = c.up_s;
    c.in->action_state(c.up, &c.up_s);
    c.in->action_state(c.clutch, &c.clutch_s);
    c.tap_s = c.up_s;
    if (c.tap) c.in->action_state(c.tap, &c.tap_s);
    if (c.inject) {
        g6_pad_state p{};
        p.size = sizeof p;
        p.buttons = G6_PAD_A;
        p.rt = 0.5f;
        c.inject_st = c.in->inject_set("selftest", &p);
    }
    return 0;
}
} // namespace inp

// Draw layer: the shared engine over a recording backend, and the host table before start (a stub that refuses).
static void test_draw() {
    char rep[300] = {};
    CHECK(T->draw_engine_test(rep, sizeof rep) == 1, "%s", rep);
    std::printf("%s\n", rep);
    const g6_draw_api* d = g6_draw_get(H);
    CHECK(d != nullptr, "g6_draw_get on the runtime's host table (API 0.7)");
    if (d) {
        CHECK(d->caps() == 0, "draw caps before start: 0 (layer not started outside the game)");
        CHECK(d->rect(0, 0, 10, 10, 0xFFFFFFFFu) == G6_E_NOT_IMPLEMENTED, "rect refused before start");
        g6_draw_image img = 7;
        CHECK(d->image_create(1, 1, "\xff\xff\xff\xff", 0, &img) == G6_E_NOT_IMPLEMENTED && img == 0, "image_create refused before start");
        g6_draw_screen s{};
        s.size = sizeof s;
        CHECK(d->screen(&s) == G6_E_NOT_IMPLEMENTED && s.canvas_w == 1920.0f && s.pixel_h == 1080, "screen defaults before start");
    }
    std::printf("draw: done\n");
}

static void test_input() {
    using namespace inp;
    CHECK(H->size == sizeof(g6_host_api) && H->version_minor == G6_API_VERSION_MINOR, "host api size %u minor %u", H->size,
          H->version_minor);
    const g6_input_api* in = g6_input_get(H);
    CHECK(in != nullptr, "g6_input_get on the runtime");
    if (!in) return;
    g6_input_action id = 0;
    g6_input_action_desc d{ sizeof d, G6_INPUT_DIGITAL, "t.up", "PAD_RB, KEY_2", "Up" };
    CHECK(in->action_register(&d, &id) == G6_E_NOT_IMPLEMENTED, "before start the layer refuses");

    // no page at the test address yet
    uint8_t* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(page != nullptr, "test page");
    if (!page) return;
    std::uint32_t caps = T->input_setup(1, reinterpret_cast<uintptr_t>(page));
    CHECK((caps & (G6_INPUT_CAP_CLAIM_PAGE | G6_INPUT_CAP_INJECT)) == 0, "empty page: no claims (caps 0x%x)", caps);
    u32(page, 0x04) = 1;
    u32(page, 0x00) = 0x5A524F58u;   // v1 only: still unavailable
    caps = T->input_setup(1, reinterpret_cast<uintptr_t>(page));
    CHECK((caps & G6_INPUT_CAP_CLAIM_PAGE) == 0, "v1 page without the extension: unavailable (caps 0x%x)", caps);
    u32(page, 0x44) = 1;
    u32(page, 0x40) = 0x4C433647u;
    caps = T->input_setup(1, reinterpret_cast<uintptr_t>(page));
    CHECK(caps == (G6_INPUT_CAP_CLAIM_PAGE | G6_INPUT_CAP_INJECT), "page v2: claims and injection (caps 0x%x)", caps);

    Ctx c;
    c.in = in;
    CHECK(in->action_register(&d, &c.up) == G6_OK, "register t.up");
    g6_input_action_desc cd{ sizeof cd, G6_INPUT_ANALOG, "t.clutch", "PAD_LT", nullptr };
    CHECK(in->action_register(&cd, &c.clutch) == G6_OK, "register t.clutch");
    g6_input_action_state s{};
    s.size = sizeof s;
    CHECK(in->action_state(c.up, &s) == G6_E_NOT_ON_SCRIPT_THREAD, "state outside a tick is refused");
    // input ABI 1.1: the modal calls are in the runtime's table (the engine rules: tests/c/input_check.c, test_input.py)
    CHECK(g6_input_has_modal(in) && in->abi_minor >= 1, "input ABI 1.1: modal_set / modal_held");
    CHECK(in->modal_set("menu", 1) == G6_OK && in->modal_held(nullptr) == 1 && in->modal_held("menu") == 1, "modal taken");
    CHECK(in->modal_set("Bad Name", 1) == G6_E_INVALID_ARG, "bad modal owner refused");
    CHECK(in->modal_set("menu", 0) == G6_OK && in->modal_held(nullptr) == 0, "modal given back");

    std::uint64_t t = 1000;
    T->input_tick(t += 16, scripts, &c);                     // idle frame
    u32(page, 0x08) = 0x800;                                 // the host's RB (GameInput bit), as LarpCity publishes it
    f32(page, 0x58) = 0.6f;                                  // host pad 0 LT
    u32(page, 0x74) = 1;                                     // source: XInput
    u32(page, 0x70) += 2;                                    // published_seq: a seqlock, even when done
    T->input_tick(t += 16, scripts, &c);
    CHECK(c.up_s.pressed && c.up_s.just_pressed, "RB from the page presses t.up");
    CHECK(c.clutch_s.pressed && c.clutch_s.value > 0.59f && c.clutch_s.value < 0.61f, "LT from the page: %f", c.clutch_s.value);

    // a torn read (seqlock odd: LarpCity is writing) keeps the last snapshot
    u32(page, 0x70) += 1;
    f32(page, 0x58) = 0.f;
    T->input_tick(t += 16, scripts, &c);
    CHECK(c.clutch_s.pressed && c.clutch_s.value > 0.59f, "odd published_seq: last snapshot kept (%f)", c.clutch_s.value);
    f32(page, 0x58) = 0.6f;
    u32(page, 0x70) += 1;

    // claims: combined words, heartbeat every tick
    CHECK(in->claim_set(c.up, 1) == G6_OK, "claim");
    T->input_tick(t += 16, scripts, &c);
    const uint32_t hb = u32(page, 0x4C);
    CHECK(u32(page, 0x48) == 0x800 && (u32(page, 0x80 + 4) & (1u << ('2' - 32))) != 0 && hb != 0,
          "claim words buttons 0x%x keys1 0x%x hb %u", u32(page, 0x48), u32(page, 0x84), hb);
    T->input_tick(t += 16, scripts, &c);
    CHECK(u32(page, 0x4C) == hb + 1, "heartbeat bumped");

    // injection: seqlock even when done, slot 0
    c.inject = true;
    T->input_tick(t += 16, scripts, &c);
    c.inject = false;
    CHECK(c.inject_st == G6_OK, "inject_set: %d", static_cast<int>(c.inject_st));
    CHECK(u32(page, 0xC0) != 0 && (u32(page, 0xC0) & 1u) == 0 && u32(page, 0xC4) == 0x4 && f32(page, 0xCC) == 0.5f &&
          u32(page, 0xE0) == 0, "inject block seq %u buttons 0x%x", u32(page, 0xC0), u32(page, 0xC4));
    T->input_tick(t += 16, scripts, &c);
    T->input_tick(t += 16, scripts, &c);
    CHECK(u32(page, 0xC4) == 0 && f32(page, 0xCC) == 0.f, "a lapsed injection is cleared");

    // input ABI 1.2 on page extension 2: the host keymap hold (claim_flags bit 2) and taps (keys_pressed at 0x100)
    CHECK(g6_input_has_host_keymap(in) && in->abi_minor >= 2, "input ABI 1.2: host_keymap_set / _held");
    CHECK((in->caps() & (G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_KEY_TAPS)) == 0, "extension 1: no host keymap, no taps");
    CHECK(in->host_keymap_set("kb", 1) == G6_OK && in->host_keymap_held("kb") == 1, "host keymap taken");
    T->input_tick(t += 16, scripts, &c);
    CHECK((u32(page, 0x50) & 0x4u) == 0, "extension 1: bit 2 not written (flags 0x%x)", u32(page, 0x50));
    u32(page, 0x44) = 2;
    CHECK((in->caps() & (G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_KEY_TAPS)) == (G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_KEY_TAPS),
          "extension 2: host keymap and taps (caps 0x%x)", in->caps());
    T->input_tick(t += 16, scripts, &c);
    CHECK(u32(page, 0x50) == 0x4u && u32(page, 0x48) == 0x800, "host keymap bit beside the claim (flags 0x%x)", u32(page, 0x50));
    {
        g6_input_action_desc td{ sizeof td, G6_INPUT_DIGITAL, "t.tap", "KEY_0x47", nullptr };
        CHECK(in->action_register(&td, &c.tap) == G6_OK, "register t.tap");
        T->input_tick(t += 16, scripts, &c);
        u32(page, 0x100 + 4 * ('G' / 32)) |= 1u << ('G' % 32);   // LarpCity saw G go down (and up) between two snapshots
        T->input_tick(t += 16, scripts, &c);
        CHECK(c.tap_s.just_pressed && u32(page, 0x100 + 4 * ('G' / 32)) == 0, "a tap reads down once and is taken");
        T->input_tick(t += 16, scripts, &c);
        CHECK(!c.tap_s.pressed && c.tap_s.just_released, "a tap lasts one frame");
        CHECK(in->action_unregister(c.tap) == G6_OK, "unregister t.tap");
        c.tap = 0;
    }

    // focus loss: released, claims cleared
    T->input_setup(0, reinterpret_cast<uintptr_t>(page));
    T->input_tick(t += 16, scripts, &c);
    CHECK(c.up_s.just_released && !c.up_s.pressed, "focus loss releases");
    CHECK(u32(page, 0x48) == 0 && u32(page, 0x84) == 0, "focus loss clears the claims");
    CHECK(u32(page, 0x50) == 0, "focus loss drops the host keymap bit");
    const uint32_t hb2 = u32(page, 0x4C);
    T->input_tick(t += 16, scripts, &c);
    CHECK(u32(page, 0x4C) == hb2, "no heartbeat while gated");

    // back in focus, then teardown: released, claims and injection cleared
    T->input_setup(1, reinterpret_cast<uintptr_t>(page));
    u32(page, 0x08) = 0;
    u32(page, 0x70) += 2;
    T->input_tick(t += 16, scripts, &c);
    u32(page, 0x08) = 0x800;
    u32(page, 0x70) += 2;
    T->input_tick(t += 16, scripts, &c);
    CHECK(c.up_s.just_pressed && u32(page, 0x48) == 0x800, "claim back after focus returns");
    CHECK(u32(page, 0x50) == 0x4u, "host keymap bit back after focus returns");
    T->input_stop();
    CHECK(u32(page, 0x48) == 0 && u32(page, 0x50) == 0, "stop clears the claims and the host keymap bit");
    CHECK(in->host_keymap_held(nullptr) == 0, "stop gives back every host keymap hold");
    T->input_tick(t += 16, scripts, &c);
    CHECK(!c.up_s.pressed, "stopped: released");

    // without the page: keys (GetAsyncKeyState in game; the test's table here)
    VirtualFree(page, 0, MEM_RELEASE);
    caps = T->input_setup(1, 0x10000);   // nothing mapped there
    CHECK((caps & G6_INPUT_CAP_CLAIM_PAGE) == 0, "no page: claiming unavailable");
    T->input_tick(t += 16, scripts, &c);
    T->input_set_key('2', 1);
    T->input_tick(t += 16, scripts, &c);
    CHECK(c.up_s.just_pressed, "KEY_2 without the page");
    T->input_set_key('2', 0);
    c.inject = true;
    T->input_tick(t += 16, scripts, &c);
    c.inject = false;
    CHECK(c.inject_st == G6_E_NOT_IMPLEMENTED, "no page: inject unavailable (%d)", static_cast<int>(c.inject_st));
}


// ------------------------------------------------------------------ vehicle state and drivetrain (API 0.6)
static bool same(double a, double b) { return (a != a && b != b) || a == b || std::fabs(a - b) <= 1e-6 * (1.0 + std::fabs(a)); }

// The mock car (runtime/src/g6_vehicle_sim.h) must apply targets by the runtime's rules (drivetrain_logic.hpp).
static void test_vehicle_rules() {
    namespace dl = g6rt::drivetrain;
    unsigned bad = 0, n = 0;
    for (int32_t count = 0; count <= 17; ++count)
        for (int32_t rev = -2; rev <= 17; ++rev)
            for (int32_t first = -1; first <= 17; ++first) {
                const dl::GearLayout gl{ count, rev, first };
                for (int32_t g = -2; g <= 18; ++g, ++n) {
                    if (dl::gear_to_index(gl, g, 16) != g6vs_gear_to_index(count, rev, first, g, 16)) ++bad;
                    if (dl::index_to_gear(gl, g, 16) != g6vs_index_to_gear(count, rev, first, g, 16)) ++bad;
                }
            }
    CHECK(bad == 0, "gear numbering: %u of %u differ between the mock and the runtime", bad, n);
    const float vals[] = { -1.5f, -1.f, -0.3f, 0.f, 0.4f, 1.f, 2.f, NAN, INFINITY };
    bad = n = 0;
    for (float game : vals)
        for (uint32_t mode = 0; mode < 2; ++mode)
            for (float v : vals)
                for (float lo : vals)
                    for (float hi : vals) {
                        ++n;
                        const float a = dl::compose_throttle(game, static_cast<dl::ThrottleMode>(mode), v, lo, hi);
                        if (!same(a, g6vs_compose_throttle(game, mode, v, lo, hi))) ++bad;
                    }
    CHECK(bad == 0, "throttle composition: %u of %u differ", bad, n);
    bad = n = 0;
    for (float t : vals)
        for (int32_t gi = -1; gi <= 3; ++gi)
            for (int32_t ri = -1; ri <= 1; ++ri)
                for (uint32_t m = 0; m <= 2; ++m, ++n)
                    if (!same(dl::reverse_clamp(t, gi, ri, static_cast<dl::ReverseClamp>(m)), g6vs_reverse_clamp(t, gi, ri, m))) ++bad;
    CHECK(bad == 0, "reverse clamp: %u of %u differ", bad, n);
    bad = n = 0;
    {
        const float omegas[] = { 100.f, 590.f, 600.f, 610.f, 595.f, 579.f, 560.f, 600.f, NAN, 620.f, 500.f };
        const float limits[] = { 600.f, 0.f, NAN };
        const float bands[] = { 20.f, 0.f, -5.f, NAN };
        for (float lim : limits)
            for (float band : bands) {
                dl::BounceState bs;
                int cut = 0;
                for (float o : omegas) {
                    ++n;
                    if (dl::limiter_step(bs, o, lim, band) != (g6vs_limiter_step(&cut, o, lim, band) != 0) || bs.cut != (cut != 0)) ++bad;
                }
            }
    }
    CHECK(bad == 0, "limiter bounce: %u of %u differ", bad, n);
    bad = n = 0;
    for (int32_t mode = -1; mode <= 5; ++mode)
        for (float e : { 0.f, 0.01f, 0.02f, 0.021f, 0.5f, 1.f }) {
            ++n;
            if (dl::clutch_is_open(mode, e) != (g6vs_clutch_is_open(mode, e) != 0)) ++bad;
        }
    for (float t : vals)
        for (float idle : { 84.f, 0.f, NAN })
            for (float lim : { 680.f, 0.f, INFINITY }) {
                ++n;
                int ok = 0;
                const double m = g6vs_clamp_engine(t, idle, lim, &ok);
                const float r = dl::clamp_engine_omega(t, idle, lim);
                if ((r == r) != (ok != 0) || (ok && !same(r, m))) ++bad;
            }
    for (float el : { 0.f, 0.05f, 0.1f, 0.2f })
        for (float w : { 0.05f, 0.1f, 1.f }) {
            ++n;
            if (!same(dl::shift_timer_value(el, w, 10000.f), g6vs_shift_timer_value(el, w))) ++bad;
        }
    for (uint32_t ms : { 0u, 1u, 49u, 50u, 250u, 1999u, 2000u, 2001u, 100000u }) {
        ++n;
        const uint32_t l = ms ? ms : dl::kDefaultLapseMs;
        const uint32_t want = l < dl::kMinLapseMs ? dl::kMinLapseMs : (l > dl::kMaxLapseMs ? dl::kMaxLapseMs : l);
        if (g6vs_lapse(ms) != want) ++bad;
    }
    CHECK(bad == 0, "clutch open / engine clamp / shift timer / lapse: %u of %u differ", bad, n);
    CHECK(G6VS_T_GEAR == dl::kGear && G6VS_T_CLUTCH == dl::kClutch && G6VS_T_THROTTLE == dl::kThrottle &&
          G6VS_T_LIMITER == dl::kLimiter && G6VS_T_REVCLAMP == dl::kReverseClamp && G6VS_T_ENGINE == dl::kEngine &&
          G6VS_T_SHIFT == dl::kShiftTime && G6VS_T_ALL == dl::kAllTargets, "target bits");
    CHECK(G6_DT_GEAR == dl::kGear && G6_DT_CLUTCH == dl::kClutch && G6_DT_THROTTLE == dl::kThrottle && G6_DT_LIMITER == dl::kLimiter &&
          G6_DT_REVERSE_CLAMP == dl::kReverseClamp && G6_DT_ENGINE == dl::kEngine && G6_DT_SHIFT_TIME == dl::kShiftTime &&
          G6_DT_ALL == dl::kAllTargets, "gta6mod.h target bits == the module's");
    CHECK(G6_DT_HOOKS_LIVE == 3u && G6_DT_HOOKS_FAILED == 4u && G6_DT_HOOKS_REMOVED == 5u, "hook states");

    // The table the runtime keys targets in: a vehicle whose objects moved keeps its slot and targets, counted once
    // per change (drivetrain_test covers the details); the table-full latch fires once per state change.
    static dl::TargetTable table;
    dl::TargetValues v{};
    v.set = dl::kGear;
    v.gear_index = 2;
    const dl::VehicleKey k{ 0x110000, 7 };
    table.set(k, { 0x120000, 0x130000, 0x110000, 0x40002 }, v, 0, 250, 100);
    table.set(k, { 0x120000, 0x130000, 0x110000, 0x40002 }, v, 0, 250, 110);
    CHECK(table.refs_refreshed() == 0, "same objects: no refresh");
    table.set(k, { 0x140000, 0x150000, 0x110000, 0x40002 }, v, 0, 250, 120);
    dl::Slot* sl = table.enter(0x140000);
    CHECK(table.refs_refreshed() == 1 && sl != nullptr && table.enter(0x120000) == nullptr && table.live_bits_of(k, 130) == (int)dl::kGear,
          "moved transmission: the slot follows it, targets kept");
    if (sl) dl::TargetTable::leave(sl);
    dl::EdgeLatch latch;
    int fired = 0;
    for (int i = 0; i < 5; ++i) fired += latch.set() ? 1 : 0;
    CHECK(fired == 1 && latch.clear() && !latch.clear(), "table-full latch: once per state change");
}

// The host table of an unwired runtime (offline: init never ran): readers unbound, drivetrain unavailable with a reason.
static void test_vehicle_host() {
    const g6_vehicle_state_api* vs = g6_vehicle_state_get(H);
    const g6_drivetrain_api* dt = g6_drivetrain_get(H);
    CHECK(vs != nullptr && dt != nullptr, "g6_vehicle_state_get / g6_drivetrain_get on the runtime");
    if (!vs || !dt) return;
    CHECK(vs->abi_major == G6_VEHICLE_ABI_MAJOR && vs->size == sizeof(g6_vehicle_state_api) &&
          dt->abi_major == G6_DRIVETRAIN_ABI_MAJOR && dt->size == sizeof(g6_drivetrain_api), "table headers");
    g6_host_api old = *H;
    old.size = static_cast<uint32_t>(offsetof(g6_host_api, vehicle_state));   // an API 0.5 runtime
    CHECK(g6_vehicle_state_get(&old) == nullptr && g6_drivetrain_get(&old) == nullptr && g6_input_get(&old) != nullptr,
          "a 0.6 plugin on a 0.5 runtime: NULL for the new tables, the input table still there");
    g6_vehicle_state s{};
    s.size = sizeof s;
    CHECK(vs->read(&s) == G6_OK && s.bound == 0 && s.why == G6_VWHY_UNBOUND && s.seat == G6_SEAT_NONE && s.vehicle == 0 &&
          s.in_play == 0 && s.vehicle_type == 0xFFFFFFFFu, "unbound read: bound %u why %d seat %d", s.bound, s.why, s.seat);
    s.size = 4;
    CHECK(vs->read(&s) == G6_E_INVALID_ARG && vs->read(nullptr) == G6_E_INVALID_ARG, "read size check");
    CHECK(vs->in_play() == 0 && vs->seat() == G6_SEAT_NONE && vs->player_vehicle() == 0 && vs->vehicle_is_aircraft(0x10000) == 0 &&
          vs->cinematic_camera_active() == 0, "unbound answers");
    g6_dt_status st{};
    st.size = sizeof st;
    CHECK(dt->status(&st) == G6_OK && st.available == 0 && st.hooks == G6_DT_HOOKS_OFF && std::strstr(st.reason, "not initialised"),
          "unwired drivetrain: available %u hooks %u reason '%s'", st.available, st.hooks, st.reason);
    g6_dt_reading r{};
    r.size = sizeof r;
    CHECK(dt->read(0, &r) == G6_E_NOT_IMPLEMENTED && r.valid == 0 && r.size == sizeof r, "read while unavailable");
    g6_dt_targets t{};
    t.size = sizeof t;
    t.set = G6_DT_GEAR;
    t.gear = 1;
    CHECK(dt->set_targets(0, &t) == G6_E_NOT_IMPLEMENTED && dt->clear(0) == G6_E_NOT_IMPLEMENTED, "targets while unavailable");
    t.size = 8;
    CHECK(dt->set_targets(0, &t) == G6_E_INVALID_ARG && dt->set_targets(0, nullptr) == G6_E_INVALID_ARG, "targets size check");
    r.size = 8;
    st.size = 8;
    CHECK(dt->read(0, &r) == G6_E_INVALID_ARG && dt->status(&st) == G6_E_INVALID_ARG, "read / status size checks");
}

static void test_vehicle() {
    test_vehicle_rules();
    test_vehicle_host();
}

// With the dump: the runtime's own wiring over the file image (vehicle_wire / drivetrain_start / teardown path).
static void test_vehicle_dump(uint8_t* img, size_t img_size) {
    const g6_vehicle_state_api* vs = g6_vehicle_state_get(H);
    const g6_drivetrain_api* dt = g6_drivetrain_get(H);
    if (!vs || !dt) return;
    char rep[1200];
    const int w0 = T->vehicle_wire(img, img_size, 0, rep, sizeof rep);
    std::printf("dump vehicle wiring, enable=0: %s\n", rep);
    g6_dt_status st{};
    st.size = sizeof st;
    CHECK(w0 == 0 && dt->status(&st) == G6_OK && st.available == 0 && std::strstr(st.reason, "enable=0"),
          "enable=0: not started, reason '%s'", st.reason);
    g6_vehicle_state s{};
    s.size = sizeof s;
    CHECK(vs->read(&s) == G6_OK && s.bound == 1 && s.why != G6_VWHY_UNBOUND && s.seat == G6_SEAT_NONE,
          "readers bound to the file image: bound %u why %d seat %d", s.bound, s.why, s.seat);
    const int w1 = T->vehicle_wire(img, img_size, 1, rep, sizeof rep);
    std::printf("dump vehicle wiring, enable=1: %s\n", rep);
    st.size = sizeof st;
    CHECK(w1 == 1 && dt->status(&st) == G6_OK && st.available == 1 && st.hooks == G6_DT_HOOKS_OFF && st.live_vehicles == 0,
          "enable=1: started, hooks off until a target (available %u hooks %u)", st.available, st.hooks);
    g6_dt_reading r{};
    r.size = sizeof r;
    g6_dt_targets t{};
    t.size = sizeof t;
    t.set = G6_DT_GEAR;
    t.gear = 2;
    CHECK(dt->read(0, &r) == G6_E_INVALID_ARG && dt->set_targets(0, &t) == G6_E_INVALID_ARG && dt->set_targets(7, &t) == G6_E_INVALID_ARG,
          "no driver on the file image: reads and targets refused by the vehicle source, handles refused");
    st.size = sizeof st;
    CHECK(dt->status(&st) == G6_OK && st.hooks == G6_DT_HOOKS_OFF, "a refused target installs nothing (hooks %u)", st.hooks);
    T->vehicle_unwire();
    st.size = sizeof st;
    s.size = sizeof s;
    CHECK(dt->status(&st) == G6_OK && st.available == 0 && std::strstr(st.reason, "stopped"), "after the teardown path: '%s'", st.reason);
    CHECK(vs->read(&s) == G6_OK && s.bound == 0 && s.why == G6_VWHY_UNBOUND, "readers unbound after the teardown path");
}

// With the dump: the runtime's own inventory wiring over the file image (code pins, vtable slots, the three natives
// in the verified table). The file holds vtable slots at the preferred base; the loader relocates them, so the three
// the self-check reads are relocated here (and put back after).
static void test_inventory_dump(uint8_t* img, size_t img_size) {
    if (!T->inventory_wire) return;
    const g6_inventory_api* inv = g6_inventory_get(H);
    CHECK(inv != nullptr, "host table has the inventory table");
    if (!inv) return;
    namespace bi = g6rt::build::inv;
    uint64_t saved[sizeof bi::kVtPins / sizeof bi::kVtPins[0]] = {};
    for (size_t i = 0; i < sizeof bi::kVtPins / sizeof bi::kVtPins[0]; ++i) {
        uint8_t* at = img + bi::kVtPins[i].vtable + bi::kVtPins[i].slot * 8;
        std::memcpy(&saved[i], at, 8);
        const uint64_t v = saved[i] - 0x140000000ull + reinterpret_cast<uintptr_t>(img);
        std::memcpy(at, &v, 8);
    }
    char rep[400];
    const int w1 = T->inventory_wire(img, img_size, 1, rep, sizeof rep);
    std::printf("dump inventory wiring, enable=1: %s\n", rep);
    g6_inventory_status st{};
    st.size = sizeof st;
    CHECK(w1 == 1 && inv->status(&st) == G6_OK && st.available == 1 && st.money_ok && st.garage_ok && st.natives_ok,
          "inventory available over the file image: '%s'", st.reason);
    uint32_t id = 0;
    int64_t v = 0;
    CHECK(inv->local_player(&id) == G6_E_NOT_ON_SCRIPT_THREAD && inv->money_get(0, G6_SLOT_CASH, &v) == G6_E_NOT_ON_SCRIPT_THREAD,
          "calls off the script thread are refused before any game code runs");
    const int w0 = T->inventory_wire(img, img_size, 0, rep, sizeof rep);
    std::printf("dump inventory wiring, enable=0: %s\n", rep);
    st.size = sizeof st;
    CHECK(w0 == 0 && inv->status(&st) == G6_OK && st.available == 0 && std::strstr(st.reason, "enable=0"), "enable=0: '%s'", st.reason);
    for (size_t i = 0; i < sizeof bi::kVtPins / sizeof bi::kVtPins[0]; ++i)
        std::memcpy(img + bi::kVtPins[i].vtable + bi::kVtPins[i].slot * 8, &saved[i], 8);
    const int wr = T->inventory_wire(img, img_size, 1, rep, sizeof rep);
    CHECK(wr == 0 && std::strstr(rep, "vtable"), "unrelocated vtable slots keep the table off: '%s'", rep);
}

// UI apps (API 0.10, sdk/docs/ui_apps.md): the host table before any binding, and the gates of launch/close.
static void test_ui_apps_host() {
    const g6_ui_apps_api* ua = g6_ui_apps_get(H);
    CHECK(ua != nullptr && ua->abi_major == G6_UI_APPS_ABI_MAJOR && ua->size == sizeof(g6_ui_apps_api), "g6_ui_apps_get on the runtime");
    if (!ua) return;
    g6_host_api old = *H;
    old.size = static_cast<uint32_t>(offsetof(g6_host_api, ui_apps));   // an API 0.9 runtime
    CHECK(g6_ui_apps_get(&old) == nullptr && g6_draw_get(&old) != nullptr, "a 0.10 plugin on an older runtime: NULL table");
    g6_ui_app_info i{};
    i.size = sizeof i;
    CHECK(ua->read(G6_APP_CELLPHONE, &i) == G6_OK && i.bound == 0 && i.why == G6_UIWHY_UNBOUND && i.app == G6_APP_CELLPHONE &&
          i.active == 0 && i.state == 0, "unbound read: bound %u why %d", i.bound, i.why);
    i.size = 4;
    CHECK(ua->read(G6_APP_CELLPHONE, &i) == G6_E_INVALID_ARG && ua->read(G6_APP_CELLPHONE, nullptr) == G6_E_INVALID_ARG,
          "read size check");
    uint32_t ids[4] = {};
    CHECK(ua->caps() == 0 && ua->is_active(G6_APP_CELLPHONE) == 0 && ua->state(G6_APP_CELLPHONE) == 0 && ua->list(ids, 4) == 0 &&
          ua->list(nullptr, 0) == 0, "unbound answers");
    int32_t r = -1;
    CHECK(ua->launch(G6_APP_CELLPHONE, 0, &r) == G6_E_NOT_ON_SCRIPT_THREAD && r == 0 &&
          ua->close(G6_APP_CELLPHONE, 0) == G6_E_NOT_ON_SCRIPT_THREAD, "launch/close outside a plugin tick refused");
}

// With the dump: the runtime's binding over the file image. Its .bss holds a null registry pointer, so a bound read
// answers "no registry".
static void test_ui_apps_dump(uint8_t* img, size_t img_size) {
    const g6_ui_apps_api* ua = g6_ui_apps_get(H);
    if (!ua) return;
    char rep[400];
    const int w = T->ui_apps_wire(img, img_size, rep, sizeof rep);
    std::printf("dump ui apps: %s\n", rep);
    CHECK(w == 3, "ui apps bound to the file image (reads and calls): %s", rep);
    g6_ui_app_info i{};
    i.size = sizeof i;
    CHECK(ua->read(G6_APP_CELLPHONE, &i) == G6_OK && i.bound == 1 && i.why == G6_UIWHY_NO_REGISTRY && i.registered == 0,
          "bound read on the file image: why %d (want no_registry)", i.why);
    CHECK((ua->caps() & G6_UIAPPS_CAP_READ) && !(ua->caps() & G6_UIAPPS_CAP_LAUNCH), "caps: reads only (no mode=full here)");
    T->ui_apps_unwire();
    i.size = sizeof i;
    CHECK(ua->read(G6_APP_CELLPHONE, &i) == G6_OK && i.bound == 0 && i.why == G6_UIWHY_UNBOUND, "unbound after the teardown path");
    // one changed byte of a pinned function refuses the layer
    img[0x6e5d0 + 0x10] ^= 0xFF;
    CHECK(T->ui_apps_wire(img, img_size, rep, sizeof rep) == 0 && std::strstr(rep, "IsActive"), "a changed pin refuses: %s", rep);
    img[0x6e5d0 + 0x10] ^= 0xFF;
    T->ui_apps_unwire();
}

static void test_dump() {
    char dir[1024];
    if (!GetEnvironmentVariableA("G6_DUMP", dir, sizeof dir)) { std::printf("dump: skipped (G6_DUMP not set)\n"); return; }
    char path[1100];
    std::snprintf(path, sizeof path, "%s\\game_scarlett_master.exe", dir);
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE, "open %s", path);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz; GetFileSizeEx(f, &sz);
    std::vector<uint8_t> file(static_cast<size_t>(sz.QuadPart));
    DWORD got = 0; size_t off = 0;
    while (off < file.size() && ReadFile(f, file.data() + off, static_cast<DWORD>(std::min<size_t>(1u << 26, file.size() - off)), &got, nullptr) && got)
        off += got;
    CloseHandle(f);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + dos->e_lfanew);
    const size_t img_size = nt->OptionalHeader.SizeOfImage;
    uint8_t* img = static_cast<uint8_t*>(VirtualAlloc(nullptr, img_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(img != nullptr, "alloc image");
    if (!img) return;
    std::memcpy(img, file.data(), nt->OptionalHeader.SizeOfHeaders);
    const auto* sh = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const size_t n = std::min<size_t>(sh[i].SizeOfRawData, sh[i].Misc.VirtualSize);
        if (sh[i].PointerToRawData + n <= file.size() && sh[i].VirtualAddress + n <= img_size)
            std::memcpy(img + sh[i].VirtualAddress, file.data() + sh[i].PointerToRawData, n);
    }
    std::vector<uint8_t>().swap(file);
    char rep[8192];
    CHECK(T->check_image(img, img_size, rep, sizeof rep) == 1, "identity: %s", rep);
    std::printf("dump identity: %s\n", rep);
    const ULONGLONG t0 = GetTickCount64();
    const int ra = T->resolve_anchors(img, img_size, rep, sizeof rep);
    std::printf("dump anchors (%llu ms): %s\n", static_cast<unsigned long long>(GetTickCount64() - t0), rep);
    CHECK(ra == 1, "required anchors on the file image");
    unsigned exact = 0, chained = 0, chain_failed = 0, missing = 0, ambiguous = 0;
    CHECK(sscanf_s(rep, "%*u anchors: %u exact, %u via chain, %u chain failed, %u missing, %u ambiguous", &exact, &chained,
                      &chain_failed, &missing, &ambiguous) == 5 && missing == 0 && ambiguous == 0 && chain_failed == 0,
          "file image: %u missing, %u ambiguous, %u chain failed", missing, ambiguous, chain_failed);
    uint32_t ok = 0, bad = 0;
    CHECK(T->verify_handlers(img, img_size, &ok, &bad) == 1 && ok == kExpectedNatives && bad == 0, "handlers ok %u bad %u", ok, bad);
    std::printf("dump handlers: %u verified, %u failed\n", ok, bad);

    // Game clock: decode the real handler bytes (1.0.2.1 values from the disassembly in build_consts.hpp).
    // `sh` pointed into the freed file buffer: take .text from the image's own headers.
    const auto* ish = IMAGE_FIRST_SECTION(reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        img + reinterpret_cast<const IMAGE_DOS_HEADER*>(img)->e_lfanew));
    const uint8_t* tlo = img + ish[0].VirtualAddress;
    const uint8_t* thi = tlo + ish[0].Misc.VirtualSize;
    const uint8_t* tgt = nullptr; const uint8_t* core = nullptr; char why[200];
    CHECK(T->clock_find_load(img + 0x3e85810, tlo, thi, 0, &tgt, &core, why, sizeof why) == 1 && tgt == img + 0xabbef40 &&
          core == img + 0x5f2ef0, "GET_GAME_TIMER handler: target rva 0x%llx core rva 0x%llx (%s)",
          tgt ? static_cast<long long>(tgt - img) : -1ll, core ? static_cast<long long>(core - img) : -1ll, why);
    CHECK(T->clock_find_load(img + 0x3e85700, tlo, thi, 0, &tgt, &core, why, sizeof why) == 1 && tgt == img + 0xabbef44,
          "GET_FRAME_COUNT handler (%s)", why);
    CHECK(T->clock_find_load(img + 0x3e85740, tlo, thi, 1, &tgt, &core, why, sizeof why) == 1 && tgt == img + 0xabbef4c,
          "GET_FRAME_TIME handler (%s)", why);
    CHECK(T->clock_find_load(img + 0x3e85740, tlo, thi, 0, &tgt, &core, why, sizeof why) == 0, "GET_FRAME_TIME is not a u32 load");
    uint32_t crva = 0; int vok = 0;
    const ULONGLONG t1 = GetTickCount64();
    const int re = T->resolve_engine(img, img_size, rep, sizeof rep, &crva, &vok);
    std::printf("dump engine (%llu ms): %s\n", static_cast<unsigned long long>(GetTickCount64() - t1), rep);
    CHECK(re == 1 && crva == 0xabbef40, "clock block rva 0x%x (want 0xabbef40)", crva);
    // G-120: String records from the opcode 52 handler (== the data anchors) and the text accessor path
    uint32_t trva = 0, erva = 0; int tok = 0;
    const int ro = T->objects_resolve(img, img_size, &trva, &erva, &tok, rep, sizeof rep);
    std::printf("dump script objects: %s\n", rep);
    CHECK(ro == 1 && trva == 0xabc3fe0 && erva == 0xabc4640 && tok == 1,
          "script objects: type rva 0x%x (want 0xabc3fe0), element rva 0x%x (want 0xabc4640), text %d", trva, erva, tok);
    // G-119: MetaDataStore::Load, the store and the resource-bit global, with every pinned byte (build_consts.hpp)
    uint32_t ul = 0, us = 0, ub = 0;
    const int ru = T->ui_content_resolve(img, img_size, &ul, &us, &ub, rep, sizeof rep);
    std::printf("dump ui_content: %s\n", rep);
    CHECK(ru == 1 && ul == 0x2221460 && us == 0xabcc4b8 && ub == 0xabcc5b0,
          "ui_content engine on the file image: Load rva 0x%x (want 0x2221460), store 0x%x (want 0xabcc4b8), bits 0x%x (want 0xabcc5b0)",
          ul, us, ub);
    // Draw layer: the texture factory, its release, the sprite worker and the native unlock, with their pinned prologues
    uint32_t drv[4] = {};
    const int rd = T->draw_resolve(img, img_size, drv, rep, sizeof rep);
    std::printf("dump draw: %s\n", rep);
    CHECK(rd == 1 && drv[0] == 0x34beb0 && drv[1] == 0x4fb0380 && drv[2] == 0x3c34710 && drv[3] == 0x4d9dab0,
          "draw engine on the file image: create 0x%x (want 0x34beb0), release 0x%x (want 0x4fb0380), sprite 0x%x "
          "(want 0x3c34710), unlock 0x%x (want 0x4d9dab0)", drv[0], drv[1], drv[2], drv[3]);
    // G-016: the re-db anchor world.game_timer (xref chain from the GET_GAME_TIMER handler, generated patterns.hpp)
    // lands on the block the clock decode found.
    const g6::patterns::anchor* ga = g6::patterns::by_name("world.game_timer");
    CHECK(ga && !ga->signature[0] && g6::patterns::chain_by_name("world.game_timer"), "world.game_timer is a chain anchor in patterns.hpp");
    if (ga) {
        const g6::patterns::result gr = g6::patterns::resolve_anchor(img, img_size, tlo, static_cast<size_t>(thi - tlo), *ga);
        CHECK(gr.state == g6::patterns::status::ok && gr.address == img + crva && crva == 0xabbef40,
              "world.game_timer anchor: state %d rva 0x%llx, clock block rva 0x%x", static_cast<int>(gr.state),
              gr.address ? static_cast<long long>(gr.address - img) : -1ll, crva);
    }
    CHECK(vok == 1, "vfs ABI checks on the file image");
    test_vehicle_dump(img, img_size);
    test_inventory_dump(img, img_size);
    test_ui_apps_dump(img, img_size);

    // G-091: the same image after the VIctory-family host's TLS rewrite. Every anchor must still resolve
    // exactly (0 missing), as it must live under DexNom. Done in place: nothing below reads the original.
    const size_t rewritten = simulate_host_tls_rewrite(img, img_size);
    CHECK(rewritten == kExpectedTlsLoads, "simulated host: %zu gs:[0x58] loads rewritten (want %zu)", rewritten, kExpectedTlsLoads);
    const ULONGLONG t2 = GetTickCount64();
    const int rh = T->resolve_anchors(img, img_size, rep, sizeof rep);
    std::printf("dump anchors, simulated host (%zu loads rewritten, %llu ms): %s\n", rewritten,
                static_cast<unsigned long long>(GetTickCount64() - t2), rep);
    CHECK(rh == 1, "required anchors on the simulated-host image");
    exact = chained = chain_failed = missing = ambiguous = 0;
    CHECK(sscanf_s(rep, "%*u anchors: %u exact, %u via chain, %u chain failed, %u missing, %u ambiguous", &exact, &chained,
                      &chain_failed, &missing, &ambiguous) == 5 && missing == 0 && ambiguous == 0 && chain_failed == 0,
          "simulated host: %u missing, %u ambiguous, %u chain failed (every anchor must survive the host rewrite)",
          missing, ambiguous, chain_failed);
    ul = us = ub = 0;
    const int ruh = T->ui_content_resolve(img, img_size, &ul, &us, &ub, rep, sizeof rep);
    std::printf("dump ui_content, simulated host: %s\n", rep);
    CHECK(ruh == 1 && ul == 0x2221460 && us == 0xabcc4b8 && ub == 0xabcc5b0,
          "ui_content engine on the simulated-host image: Load rva 0x%x, store 0x%x, bits 0x%x", ul, us, ub);
    VirtualFree(img, 0, MEM_RELEASE);
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // output survives a crash
    SetEnvironmentVariableW(L"G6RT_NO_AUTOSTART", L"1");
    const char* dll = argc > 1 ? argv[1] : "gta6mod_runtime.dll";
    HMODULE m = LoadLibraryA(dll);
    if (!m) { std::printf("cannot load %s (%lu)\n", dll, GetLastError()); return 2; }
    auto get = reinterpret_cast<g6rt_get_test_api_fn>(reinterpret_cast<void*>(GetProcAddress(m, "g6rt_get_test_api")));
    auto host = reinterpret_cast<const g6_host_api* (G6_CALL*)(void)>(reinterpret_cast<void*>(GetProcAddress(m, "g6_get_host_api")));
    if (!get || !host) { std::printf("missing exports\n"); return 2; }
    T = get();
    H = host();
    if (!T || T->size != sizeof(g6rt_test_api)) { std::printf("test api size mismatch\n"); return 2; }
    test_decoder();
    test_scanner();
    test_builder();
    test_live_hooks();
    test_late_load();
    test_selfid();
    test_sched();
    test_plugin_stop();
    test_clock_decode();
    test_clock_mixer();
    test_vfs_map();
    test_vfs_fake();
    test_guard();
    test_host_rewrite();
    test_thread_fields();
    test_binder();
    test_objects();
    test_ui_content_pure();
    test_ui_content_mock();
    test_input();
    test_vehicle();
    test_draw();
    test_ui_apps_host();
    test_dump();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
