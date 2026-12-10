// Offline test of the asset overlay (sdk/runtime/loader/src/assets.cpp, sdk/docs/assets.md):
//   1. name64 (Murmur3 h1 of the normalised stem) against values from rpf9go/names and findings/phase3/12;
//   2. file names, the #td parser on a dictionary laid out like txdbuild writes it, and its refusals;
//   3. apply() on a fake resource map (unplaced dictionary in a virtual and a physical chunk): copy, descriptor
//      mismatch, missing name, refusals;
//   4. the u64-keyed store map walk;
//   5. start() with a fake Load (the real 15-byte TxdStore prologue) hooked by the real detour: the replacement
//      surface lands in the game's buffer, the original Load still runs, other stores and other slots pass, stop
//      restores the bytes;
//   6. script programs: name32, the #script parser on synthetic programs and its refusals, script_fits/apply on fake
//      maps (one and two pages, links, sizes), the u32-keyed map walk and slot residency, start_scripts() with a fake
//      ScriptStore Load (the real 20-byte prologue) hooked by the real detour, the request-log-only mode;
//   7. with G6_DUMP: derive() and derive_scripts() on the exe's sections (every pin, call target and vtable slot, the
//      add-new path).
#include "assets.hpp"
#include "assets_consts.hpp"
#include "log.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace as = g6rt::assets;
namespace bc = g6rt::assets::bc;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (cond) { ++g_pass; }                                                 \
        else { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__);       \
               std::printf(__VA_ARGS__); std::printf("\n"); }                   \
    } while (0)

template <class T> static void put(std::uint8_t* p, std::size_t off, T v) { std::memcpy(p + off, &v, sizeof v); }
template <class T> static T get(const std::uint8_t* p, std::size_t off) { T v; std::memcpy(&v, p + off, sizeof v); return v; }

static std::uint32_t joaat_lower(const char* s) {
    std::uint32_t h = 0;
    for (; *s; ++s) {
        std::uint8_t c = static_cast<std::uint8_t>(*s);
        if (c >= 'A' && c <= 'Z') c = static_cast<std::uint8_t>(c + 32);
        h += c; h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

struct Tex { const char* name; std::uint16_t w, h; std::uint8_t fmt, mips; std::uint32_t size; std::uint8_t fill; };

// A dictionary as txdbuild lays it out (tools/phase3/rsc8go/txd/writer.go): root 0x40, page map 0x30, texture +
// view pairs of 0x70 from 0x70, entries, codes, name nodes; surfaces 4 KiB aligned. Textures sorted by code here.
static std::vector<std::uint8_t> build_txd(std::vector<Tex> t) {
    std::sort(t.begin(), t.end(), [](const Tex& a, const Tex& b) { return joaat_lower(a.name) < joaat_lower(b.name); });
    const std::size_t n = t.size();
    const std::size_t texAt = 0x70, ents = (texAt + n * 0x70 + 15) & ~std::size_t{ 15 }, codes = (ents + 8 * n + 15) & ~std::size_t{ 15 };
    std::vector<std::size_t> names;
    std::size_t end = codes + 4 * n;
    for (const Tex& x : t) { end = (end + 7) & ~std::size_t{ 7 }; names.push_back(end); end += 8 + std::strlen(x.name) + 1; }
    const std::size_t vs = (end + 15) & ~std::size_t{ 15 };
    std::vector<std::size_t> dat;
    std::size_t pe = 0;
    for (const Tex& x : t) { pe = (pe + 4095) & ~std::size_t{ 4095 }; dat.push_back(pe); pe += x.size; }
    const std::size_t ps = (pe + 4095) & ~std::size_t{ 4095 };
    std::vector<std::uint8_t> f(16 + vs + ps, 0);
    put<std::uint32_t>(f.data(), 0, 0x38435352u);
    put<std::uint32_t>(f.data(), 4, 0x1f03u);
    put<std::uint32_t>(f.data(), 8, static_cast<std::uint32_t>(vs));
    put<std::uint32_t>(f.data(), 12, static_cast<std::uint32_t>(ps) | 3u);
    std::uint8_t* v = f.data() + 16;
    std::uint8_t* p = v + vs;
    const std::uint64_t VB = bc::kVirtualBase, PB = bc::kPhysicalBase;
    put<std::uint64_t>(v, 8, VB + 0x40);
    put<std::uint32_t>(v, 0x18, 1);
    put<std::uint64_t>(v, 0x20, VB + codes); put<std::uint16_t>(v, 0x28, static_cast<std::uint16_t>(n)); put<std::uint16_t>(v, 0x2a, static_cast<std::uint16_t>(n));
    put<std::uint64_t>(v, 0x30, VB + ents); put<std::uint16_t>(v, 0x38, static_cast<std::uint16_t>(n)); put<std::uint16_t>(v, 0x3a, static_cast<std::uint16_t>(n));
    v[0x48] = 1; v[0x49] = 1;
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* b = v + texAt + i * 0x70;
        put<std::uint32_t>(b, 8, t[i].size / 16); put<std::uint16_t>(b, 0xc, 16); put<std::uint16_t>(b, 0xe, 8); put<std::uint16_t>(b, 0x10, 0x980);
        put<std::uint64_t>(b, 0x18, PB + dat[i]); put<std::uint64_t>(b, 0x28, VB + texAt + i * 0x70 + 0x50); put<std::uint64_t>(b, 0x30, VB + names[i]);
        put<std::uint16_t>(b, 0x38, t[i].w); put<std::uint16_t>(b, 0x3a, t[i].h); put<std::uint16_t>(b, 0x3c, 1);
        b[0x3e] = 1; b[0x3f] = t[i].fmt; b[0x40] = 5; b[0x42] = t[i].mips;
        put<std::uint64_t>(v, ents + 8 * i, VB + texAt + i * 0x70);
        put<std::uint32_t>(v, codes + 4 * i, joaat_lower(t[i].name));
        std::memcpy(v + names[i] + 8, t[i].name, std::strlen(t[i].name));
        std::memset(p + dat[i], t[i].fill, t[i].size);
    }
    return f;
}

static void test_name64() {
    struct V { const char* s; std::uint64_t h; } vs[] = {
        { "story000", 0x047e6e6147fa3186ull },                      // findings/phase3/12 §1 (archive row)
        { "g6_example_icons", 0x683e313b949b2a4cull },              // rpf9go/names.Murmur64
        { "A\\B/CDEFGHIJKLMNOPQRSTUV.x", 0xd73ce9617d441a68ull },   // normalisation + a 16-byte block + an 11-byte tail
        { "", 0ull },
        { "abcdefgh", 0xcc8a0ab037ef8c02ull },
    };
    for (const V& v : vs) CHECK(as::name64(v.s, std::strlen(v.s)) == v.h, "name64(%s) = %016llx", v.s, static_cast<unsigned long long>(as::name64(v.s, std::strlen(v.s))));
    std::uint64_t n = 0;
    char why[200];
    CHECK(as::name64_of_file("g6_example_icons.#td", n, why, sizeof why) && n == 0x683e313b949b2a4cull, "stem");
    CHECK(as::name64_of_file("0x047E6E6147FA3186.#td", n, why, sizeof why) && n == 0x047e6e6147fa3186ull, "0x form");
    for (const char* bad : { "Upper.#td", "a b.#td", "x.ytd", ".#td", "0x12345.#td", "0x047e6e6147fa318g.#td" })
        CHECK(!as::name64_of_file(bad, n, why, sizeof why), "accepted %s", bad);
}

static void test_parse() {
    const auto f = build_txd({ { "G6_Badge", 64, 64, 98, 1, 4096, 0xAB }, { "g6_flat", 4, 4, 28, 1, 4096, 0xCD } });
    std::vector<as::TexDesc> t;
    char why[240] = {};
    CHECK(as::parse_txd(f.data(), f.size(), t, why, sizeof why), "parse: %s", why);
    CHECK(t.size() == 2, "count %zu", t.size());
    for (const auto& x : t) {
        CHECK(x.code == joaat_lower(x.name), "code");
        CHECK(x.size == 4096 && x.swizzle == 5 && x.dimension == 1 && x.depth == 1, "desc %s", x.name);
        CHECK(x.data && (x.data[0] == 0xAB || x.data[0] == 0xCD), "data %s", x.name);
    }
    auto bad = [&](const char* what, auto mut) {
        auto g = f;
        mut(g);
        std::vector<as::TexDesc> o;
        CHECK(!as::parse_txd(g.data(), g.size(), o, why, sizeof why), "accepted: %s", what);
    };
    bad("magic", [](std::vector<std::uint8_t>& g) { g[0] = 'X'; });
    bad("version", [](std::vector<std::uint8_t>& g) { g[4] = 0x41; });
    bad("length", [](std::vector<std::uint8_t>& g) { g.pop_back(); });
    bad("codes order", [](std::vector<std::uint8_t>& g) {
        const std::size_t c = get<std::uint64_t>(g.data() + 16, 0x20) - bc::kVirtualBase;
        const std::uint32_t a = get<std::uint32_t>(g.data() + 16, c), b = get<std::uint32_t>(g.data() + 16, c + 4);
        put<std::uint32_t>(g.data() + 16, c, b); put<std::uint32_t>(g.data() + 16, c + 4, a);
    });
    bad("surface out", [](std::vector<std::uint8_t>& g) { put<std::uint64_t>(g.data() + 16, 0x70 + 0x18, bc::kPhysicalBase + 0x100000); });
    bad("name hash", [](std::vector<std::uint8_t>& g) {
        const std::size_t np = get<std::uint64_t>(g.data() + 16, 0x70 + 0x30) - bc::kVirtualBase;
        g[16 + np + 9] = static_cast<std::uint8_t>(g[16 + np + 9] + 1);   // another letter (case does not change joaat_lower)
    });
}

// A fake map over the unplaced bytes of `f` copied into separate virtual and physical buffers.
struct FakeMap {
    std::vector<std::uint8_t> v, p;
    alignas(16) std::uint8_t map[0x70] = {};
    explicit FakeMap(const std::vector<std::uint8_t>& f) {
        const std::size_t vs = get<std::uint32_t>(f.data(), 8) & 0x7ffffff0u;
        v.assign(f.begin() + 16, f.begin() + 16 + vs);
        p.assign(f.begin() + 16 + vs, f.end());
        map[0] = 1; map[1] = 1;
        put<std::uint64_t>(map, 8, reinterpret_cast<std::uint64_t>(v.data()));
        put<std::uint64_t>(map, 0x10, bc::kVirtualBase); put<std::uint64_t>(map, 0x18, reinterpret_cast<std::uint64_t>(v.data())); put<std::uint64_t>(map, 0x20, v.size());
        put<std::uint64_t>(map, 0x28, bc::kPhysicalBase); put<std::uint64_t>(map, 0x30, reinterpret_cast<std::uint64_t>(p.data())); put<std::uint64_t>(map, 0x38, p.size());
    }
    std::uint8_t first_byte_of(const char* name) const {
        const std::size_t ents = get<std::uint64_t>(v.data(), 0x30) - bc::kVirtualBase;
        const unsigned n = get<std::uint16_t>(v.data(), 0x38);
        for (unsigned i = 0; i < n; ++i) {
            const std::size_t tx = get<std::uint64_t>(v.data(), ents + 8 * i) - bc::kVirtualBase;
            const std::size_t np = get<std::uint64_t>(v.data(), tx + 0x30) - bc::kVirtualBase;
            if (std::strcmp(reinterpret_cast<const char*>(v.data() + np + 8), name) == 0)
                return p[get<std::uint64_t>(v.data(), tx + 0x18) - bc::kPhysicalBase];
        }
        return 0;
    }
};

static void test_apply() {
    const auto game = build_txd({ { "G6_Badge", 64, 64, 98, 1, 4096, 0x11 }, { "g6_flat", 4, 4, 28, 1, 4096, 0x22 }, { "g6_other", 8, 8, 71, 1, 4096, 0x33 } });
    const auto mod = build_txd({ { "g6_badge", 64, 64, 98, 1, 4096, 0xEE }, { "g6_flat", 4, 4, 71, 1, 4096, 0x99 }, { "g6_absent", 4, 4, 28, 1, 4096, 0x77 } });
    std::vector<as::TexDesc> r;
    char why[240] = {};
    CHECK(as::parse_txd(mod.data(), mod.size(), r, why, sizeof why), "parse mod: %s", why);
    FakeMap fm(game);
    as::Applied a;
    CHECK(as::apply(fm.map, r.data(), r.size(), a, why, sizeof why), "apply: %s", why);
    CHECK(a.copied == 1 && a.mismatched == 1 && a.missing == 1, "copied %u mismatched %u missing %u", a.copied, a.mismatched, a.missing);
    CHECK(fm.first_byte_of("G6_Badge") == 0xEE, "badge not replaced");
    CHECK(fm.first_byte_of("g6_flat") == 0x22, "flat (format differs) changed");
    CHECK(fm.first_byte_of("g6_other") == 0x33, "other changed");
    CHECK(a.first_issue[0] != 0, "no issue text");
    // refusals: bad counts, placed root, chunk 0 not the root
    FakeMap f2(game);
    f2.map[0] = 3;
    CHECK(!as::apply(f2.map, r.data(), r.size(), a, why, sizeof why), "3 virtual chunks accepted");
    FakeMap f3(game);
    put<std::uint64_t>(f3.v.data(), 0, 0x1234);
    CHECK(!as::apply(f3.map, r.data(), r.size(), a, why, sizeof why), "placed root accepted");
    FakeMap f4(game);
    put<std::uint64_t>(f4.map, 8, 0x1000);
    CHECK(!as::apply(f4.map, r.data(), r.size(), a, why, sizeof why), "root mismatch accepted");
    // a surface that does not fit its chunk is left alone
    FakeMap f5(game);
    put<std::uint64_t>(f5.map, 0x38, 0x800);
    CHECK(as::apply(f5.map, r.data(), r.size(), a, why, sizeof why) && a.copied == 0, "short physical chunk: copied %u", a.copied);
}

struct FakeStore {
    alignas(16) std::uint8_t obj[0x100] = {};
    std::uint32_t heads[7];
    std::uint8_t nodes[16 * 4] = {};
    FakeStore(std::uint64_t key, std::uint32_t slot) {
        std::memset(heads, 0xff, sizeof heads);
        put<std::uint64_t>(nodes, 0, key + 7); put<std::uint32_t>(nodes, 8, 9); put<std::uint32_t>(nodes, 12, 0xffffffffu);   // collision decoy
        put<std::uint64_t>(nodes, 16, key); put<std::uint32_t>(nodes, 24, slot); put<std::uint32_t>(nodes, 28, 0);
        heads[key % 7] = 1;
        heads[(key + 7) % 7] = 1;   // same bucket: chain 1 -> 0
        put<std::uint64_t>(obj, bc::kStoreMapNodes, reinterpret_cast<std::uint64_t>(nodes));
        put<std::uint64_t>(obj, bc::kStoreMapHeads, reinterpret_cast<std::uint64_t>(heads));
        put<std::uint32_t>(obj, bc::kStoreMapBuckets, 7);
    }
};

static void test_slot_of() {
    const std::uint64_t key = 0x683e313b949b2a4cull;
    FakeStore s(key, 0x400005);
    CHECK(as::slot_of(s.obj, key) == 5, "slot %x", as::slot_of(s.obj, key));
    CHECK(as::slot_of(s.obj, key + 7) == 9, "decoy");
    CHECK(as::slot_of(s.obj, 1234) == bc::kLocalMask, "absent");
}

static bool g_gate_open = true;
static bool gate() noexcept { return g_gate_open; }

static void test_hook() {
    // fake Load: the real 15-byte prologue, then an epilogue returning 0x5151.
    std::uint8_t* code = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!code) { CHECK(false, "VirtualAlloc"); return; }
    std::memcpy(code, bc::kLoadPin, bc::kLoadHookBytes);
    const std::uint8_t tail[] = { 0x48, 0x83, 0xC4, 0x48, 0x5B, 0x5F, 0x5E, 0x41, 0x5E, 0xB8, 0x51, 0x51, 0x00, 0x00, 0xC3 };
    std::memcpy(code + bc::kLoadHookBytes, tail, sizeof tail);
    FlushInstructionCache(GetCurrentProcess(), code, 64);
    using Fn = std::uint64_t (*)(void*, std::uint32_t, void*);
    const Fn load = reinterpret_cast<Fn>(code);

    const std::uint64_t key = as::name64("g6_game_dict", 12);
    FakeStore store(key, 0x400005);
    const auto game = build_txd({ { "tex_a", 64, 64, 98, 1, 4096, 0x11 } });
    const auto mod = build_txd({ { "tex_a", 64, 64, 98, 1, 4096, 0xEE } });

    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = std::wstring(tmp) + L"g6_assets_test_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW((root + L"\\replace").c_str(), nullptr);
    CreateDirectoryW((root + L"\\replace\\txd").c_str(), nullptr);
    const std::wstring file = root + L"\\replace\\txd\\g6_game_dict.#td";
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD wr = 0;
    WriteFile(h, mod.data(), static_cast<DWORD>(mod.size()), &wr, nullptr);
    CloseHandle(h);

    as::Engine e;
    e.load = code;
    e.store = store.obj;
    e.ok = true;
    char rep[400] = {};
    CHECK(as::start(e, {}, &gate, rep, sizeof rep) == as::Start::no_files, "no folders: %s", rep);
    const as::Start s = as::start(e, { root }, &gate, rep, sizeof rep);
    CHECK(s == as::Start::active, "start: %s", rep);
    CHECK(as::start(e, { root }, &gate, rep, sizeof rep) == as::Start::refused, "second start");
    CHECK(std::memcmp(code, bc::kLoadPin, 5) != 0, "Load not patched");

    alignas(16) std::uint8_t info[0x18] = {};
    // other store: untouched
    {
        FakeMap fm(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(fm.map));
        alignas(16) std::uint8_t other[0x100] = {};
        CHECK(load(other, 5, info) == 0x5151, "original did not run (other store)");
        CHECK(fm.first_byte_of("tex_a") == 0x11, "other store patched");
    }
    // other slot: untouched
    {
        FakeMap fm(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(fm.map));
        CHECK(load(store.obj, 6, info) == 0x5151, "original (other slot)");
        CHECK(fm.first_byte_of("tex_a") == 0x11, "other slot patched");
    }
    // guard closed: untouched
    {
        g_gate_open = false;
        FakeMap fm(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(fm.map));
        CHECK(load(store.obj, 0x400005, info) == 0x5151, "original (guard)");
        CHECK(fm.first_byte_of("tex_a") == 0x11, "patched with the guard closed");
        g_gate_open = true;
    }
    // the slot: replaced, original runs
    {
        FakeMap fm(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(fm.map));
        CHECK(load(store.obj, 0x400005, info) == 0x5151, "original (slot)");
        CHECK(fm.first_byte_of("tex_a") == 0xEE, "not replaced");
    }
    // a broken map: pass-through, no fault
    {
        alignas(16) std::uint8_t junk[0x70] = {};
        junk[0] = 9;
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(junk));
        CHECK(load(store.obj, 0x400005, info) == 0x5151, "original (bad map)");
    }
    const as::Stats st = as::stats();
    CHECK(st.dictionaries == 1 && st.textures == 1 && st.copied == 1 && st.patched == 1 && st.faults == 0 && st.loads >= 4,
          "stats dict %u tex %u copied %u patched %u faults %u loads %u", st.dictionaries, st.textures, st.copied, st.patched, st.faults, st.loads);
    as::stop("test");
    CHECK(std::memcmp(code, bc::kLoadPin, bc::kLoadHookBytes) == 0, "bytes not restored");
    {
        FakeMap fm(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(fm.map));
        CHECK(load(store.obj, 0x400005, info) == 0x5151 && fm.first_byte_of("tex_a") == 0x11, "after stop");
    }
    CHECK(as::start(e, { root }, &gate, rep, sizeof rep) == as::Start::active, "restart: %s", rep);
    as::stop("test 2");
    as::Engine bad;
    CHECK(as::start(bad, { root }, &gate, rep, sizeof rep) == as::Start::refused, "incomplete engine accepted");
    // add-new refuses without the path map or the engine pieces
    CHECK(as::register_new(e, { root }, "", rep, sizeof rep) == 0, "add-new without path_map");
    DeleteFileW(file.c_str());
    RemoveDirectoryW((root + L"\\replace\\txd").c_str());
    RemoveDirectoryW((root + L"\\replace").c_str());
    RemoveDirectoryW(root.c_str());
}

static bool read_all(const std::string& p, std::vector<std::uint8_t>& out) {
    HANDLE f = CreateFileA(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    out.resize(static_cast<std::size_t>(sz.QuadPart));
    DWORD got = 0;
    const bool ok = ReadFile(f, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
    CloseHandle(f);
    return ok;
}

static void test_dump() {
    char dir[1024] = {};
    const DWORD dn = GetEnvironmentVariableA("G6_DUMP", dir, sizeof dir);
    if (dn == 0 || dn >= sizeof dir) { std::printf("dump: skipped (set G6_DUMP to the folder of game_scarlett_master.exe)\n"); return; }
    std::vector<std::uint8_t> file;
    if (!read_all(std::string(dir) + "\\game_scarlett_master.exe", file)) { CHECK(false, "cannot read the exe in %s", dir); return; }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data())->e_lfanew);
    const std::size_t size = nt->OptionalHeader.SizeOfImage;
    std::uint8_t* img = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!img) { CHECK(false, "arena"); return; }
    std::memcpy(img, file.data(), nt->OptionalHeader.SizeOfHeaders);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    const std::uint8_t *lo = nullptr, *hi = nullptr;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const std::uint32_t n = std::min(sec[i].SizeOfRawData, sec[i].Misc.VirtualSize);
        if (sec[i].PointerToRawData + static_cast<std::uint64_t>(n) <= file.size() && sec[i].VirtualAddress + static_cast<std::uint64_t>(n) <= size)
            std::memcpy(img + sec[i].VirtualAddress, file.data() + sec[i].PointerToRawData, n);
        if (std::memcmp(sec[i].Name, ".text", 5) == 0) { lo = img + sec[i].VirtualAddress; hi = lo + sec[i].Misc.VirtualSize; }
    }
    auto at = [&](std::uint64_t va) -> const std::uint8_t* { return img + (va - 0x140000000ull); };
    as::Anchors a;   // VAs of re-db/builds/1.0.2.1/anchors/parts/assets.json and the anchors they cite
    a.load = at(0x1423c5540); a.vtable = at(0x1461cf7c0); a.store = at(0x14ab42e88); a.find_slot = at(0x142226c20);
    a.resource_ctor = at(0x1450f7620); a.placement = at(0x144da6330); a.fixup = at(0x144da62a0);
    a.register_by_path = at(0x14258e470); a.rawstreamer = at(0x147bc7fc0);
    as::Engine e;
    const bool ok = as::derive(a, img, size, lo, hi, false, e);
    CHECK(ok && e.ok && e.register_by_path, "derive on the exe: %s", e.why);
    std::printf("dump: %s\n", e.why);
    as::Anchors b = a;
    b.fixup = at(0x144da62d0);   // get_delta, not the fix-up: the call-target check must refuse
    CHECK(!as::derive(b, img, size, lo, hi, false, e), "a wrong call target passed");
    as::Anchors c = a;
    c.load = at(0x142221460);    // MetaDataStore::Load
    CHECK(!as::derive(c, img, size, lo, hi, false, e), "MetaDataStore Load passed as TxdStore Load");

    // scripts: VAs of the anchors script.store.load / .vtable / .find_slot, streaming.store.script, resource.ctor,
    // script.program.place and the add-new pair
    as::ScriptAnchors sa;
    sa.load = at(0x142994aa0); sa.vtable = at(0x146309050); sa.store = at(0x149dd7bc8); sa.find_slot = at(0x141d3d110);
    sa.resource_ctor = at(0x1450f7620); sa.place = at(0x143e091c0); sa.register_by_path = at(0x14258e470); sa.rawstreamer = at(0x147bc7fc0);
    as::ScriptEngine se;
    const bool sok = as::derive_scripts(sa, img, size, lo, hi, false, se);
    CHECK(sok && se.ok && se.register_by_path, "derive_scripts on the exe: %s", se.why);
    std::printf("dump: %s\n", se.why);
    as::ScriptAnchors sv = sa;
    sv.load = nullptr;           // the runtime's case: script.store.load is unsigned, Load comes from vtable slot 3
    CHECK(as::derive_scripts(sv, img, size, lo, hi, false, se) && se.load == at(0x142994aa0), "Load from the vtable: %s", se.why);
    as::ScriptAnchors sb = sa;
    sb.place = at(0x143e09470);  // post_load, not the placement: the call-target check must refuse
    CHECK(!as::derive_scripts(sb, img, size, lo, hi, false, se), "a wrong placement target passed");
    as::ScriptAnchors sc = sa;
    sc.load = at(0x1423c5540);   // TxdStore::Load
    CHECK(!as::derive_scripts(sc, img, size, lo, hi, false, se), "TxdStore Load passed as ScriptStore Load");
    as::ScriptAnchors sd = sa;
    sd.vtable = at(0x1461cf7c0); // TxdStore vtable
    CHECK(!as::derive_scripts(sd, img, size, lo, hi, false, se), "another vtable passed");
    VirtualFree(img, 0, MEM_RELEASE);
}

// =====================================================================================================================
// Script programs. Synthetic programs only: a header with the fields the loader reads, a page map, a code block of a
// fill byte, one entry, a link table. Nothing from the game.

static std::uint32_t rol32(std::uint32_t x, int r) { return (x << r) | (x >> (32 - r)); }

struct ProgSpec {
    std::uint32_t hash;
    std::vector<std::uint32_t> links;   // hashes of link records 1..n
    std::size_t code_len;               // code block length (fill byte `fill`)
    std::uint8_t fill;
    std::size_t pad_to = 0;             // virtual size (0: packed); two pages when above 64 KiB and not a multiple
};

// Layout: header 0x180, page map 0x180 (0x20), entries 0x1a0 (0x10), links 0x1b0, code from 0x200 (page 0 when it fits,
// else from the second page). Returns the RSC8 file.
static std::vector<std::uint8_t> build_script(const ProgSpec& s) {
    const std::size_t links_at = 0x1b0, nl = s.links.size() + 1;
    std::size_t code_at = (links_at + nl * 0x18 + 15) & ~std::size_t{ 15 };
    std::size_t vs = (code_at + s.code_len + 15) & ~std::size_t{ 15 };
    if (s.pad_to > vs) vs = s.pad_to;
    const unsigned pages = (vs <= 0x10000 || vs % 0x10000 == 0) ? 1 : 2;
    if (pages == 2 && code_at + s.code_len > vs / 0x10000 * 0x10000) code_at = vs / 0x10000 * 0x10000;   // keep it in one page
    std::vector<std::uint8_t> f(16 + vs, 0);
    put<std::uint32_t>(f.data(), 0, 0x38435352u);
    f[4] = 0x31; f[5] = 0x1f;
    put<std::uint32_t>(f.data(), 8, static_cast<std::uint32_t>(vs) | 3);
    put<std::uint32_t>(f.data(), 12, 1);
    std::uint8_t* v = f.data() + 16;
    const std::uint64_t V = bc::kVirtualBase;
    put<std::uint64_t>(v, 0x08, V + 0x180);
    put<std::uint32_t>(v, 0x10, s.hash);
    put<std::uint16_t>(v, 0x18, 0x6f);
    put<std::uint32_t>(v, 0x24, rol32(s.hash ^ bc::kNativeKeyDelta, 12));
    put<std::uint64_t>(v, 0xe8, V + code_at);
    put<std::uint32_t>(v, 0xf8, static_cast<std::uint32_t>(s.code_len));
    put<std::uint32_t>(v, 0xc8, 1);
    put<std::uint64_t>(v, 0x100, V + 0x1a0);
    put<std::uint32_t>(v, 0x140, static_cast<std::uint32_t>(nl));
    put<std::uint32_t>(v, 0x144, static_cast<std::uint32_t>(nl));
    put<std::uint64_t>(v, 0x148, V + links_at);
    v[0x180 + 8] = static_cast<std::uint8_t>(pages);
    for (std::size_t i = 0; i < s.links.size(); ++i) put<std::uint32_t>(v, links_at + (i + 1) * 0x18 + 8, s.links[i]);
    std::memset(v + code_at, s.fill, s.code_len);
    return f;
}

// The game's side: the unplaced program split into separately allocated pages, and the 0x70-byte map.
struct FakeScriptMap {
    alignas(16) std::uint8_t map[0x70] = {};
    std::vector<std::vector<std::uint8_t>> pages;
    explicit FakeScriptMap(const std::vector<std::uint8_t>& file) {
        const std::size_t vs = file.size() - 16;
        std::vector<std::size_t> sz;
        if (vs <= 0x10000 || vs % 0x10000 == 0) sz = { vs }; else sz = { vs / 0x10000 * 0x10000, vs % 0x10000 };
        map[0] = static_cast<std::uint8_t>(sz.size());
        std::size_t off = 0;
        for (std::size_t i = 0; i < sz.size(); ++i) {
            pages.emplace_back(file.begin() + 16 + off, file.begin() + 16 + off + sz[i]);
            put<std::uint64_t>(map, 0x10 + i * 0x18, bc::kVirtualBase + off);
            put<std::uint64_t>(map, 0x18 + i * 0x18, reinterpret_cast<std::uint64_t>(pages.back().data()));
            put<std::uint64_t>(map, 0x20 + i * 0x18, sz[i]);
            off += sz[i];
        }
        put<std::uint64_t>(map, 8, reinterpret_cast<std::uint64_t>(pages[0].data()));
    }
    std::uint8_t code_byte() const {   // first code byte, through the header's code pointer
        const std::uint64_t c = get<std::uint64_t>(pages[0].data(), 0xe8) - bc::kVirtualBase;
        return c < pages[0].size() ? pages[0][c] : pages[1][c - pages[0].size()];
    }
};

static void test_name32() {
    // TOC name32 values of named programs (findings/phase3/12 §3: shared, native; findings/phase3/10: story000)
    CHECK(as::name32("shared", 6) == 0x08d17348u, "shared %08x", as::name32("shared", 6));
    CHECK(as::name32("native", 6) == 0x48391b87u, "native %08x", as::name32("native", 6));
    CHECK(as::name32("SHARED", 6) == 0x08d17348u, "case folding");
    std::uint32_t h = 0;
    char why[240] = {};
    CHECK(as::name32_of_file("shared.#script", false, h, why, sizeof why) && h == 0x08d17348u, "file name: %s", why);
    CHECK(as::name32_of_file("0x08d17348.#script", false, h, why, sizeof why) && h == 0x08d17348u, "0x form: %s", why);
    CHECK(!as::name32_of_file("0x08d17348.#script", true, h, why, sizeof why), "0x form accepted for a new program");
    CHECK(!as::name32_of_file("0x8d17348.#script", false, h, why, sizeof why), "short 0x form");
    CHECK(!as::name32_of_file("Shared.#script", false, h, why, sizeof why), "upper case accepted");
    CHECK(!as::name32_of_file("a.b.#script", false, h, why, sizeof why), "dot in the stem accepted");
    CHECK(!as::name32_of_file("shared.#td", false, h, why, sizeof why), "other extension accepted");
}

static void test_parse_script() {
    char why[240] = {};
    as::ScriptFile f;
    const auto one = build_script({ 0x1234abcd, { 0x08d17348 }, 0x100, 0xAA });
    CHECK(as::parse_script(one.data(), one.size(), f, why, sizeof why), "one page: %s", why);
    CHECK(f.hash == 0x1234abcd && f.pages == 1 && f.nlinks == 1 && f.links[0] == 0x08d17348u, "fields");
    const auto two = build_script({ 0x1234abcd, {}, 0x3000, 0xBB, 0x13000 });
    CHECK(as::parse_script(two.data(), two.size(), f, why, sizeof why), "two pages: %s", why);
    CHECK(f.pages == 2 && f.page_size[0] == 0x10000 && f.page_size[1] == 0x3000 && f.nlinks == 0, "split %u %llx", f.pages,
          static_cast<unsigned long long>(f.page_size[0]));
    auto bad = [&](std::vector<std::uint8_t> b, const char* what) {
        as::ScriptFile g;
        char w[240] = {};
        CHECK(!as::parse_script(b.data(), b.size(), g, w, sizeof w), "accepted: %s", what);
    };
    { auto b = one; b[4] = 0x03; bad(b, "texture version"); }
    { auto b = one; b[5] = 0x00; bad(b, "compressed"); }
    { auto b = one; put<std::uint32_t>(b.data(), 12, 0x1001); bad(b, "physical part"); }
    { auto b = one; b.push_back(0); bad(b, "length"); }
    { auto b = one; put<std::uint32_t>(b.data(), 16 + 0x24, 0); bad(b, "native key"); }
    { auto b = one; put<std::uint16_t>(b.data(), 16 + 0x18, 0x6e); bad(b, "format"); }
    { auto b = one; put<std::uint64_t>(b.data(), 16 + 0xe8, bc::kVirtualBase + 0x100000); bad(b, "code outside"); }
    { auto b = one; put<std::uint32_t>(b.data(), 16 + 0xf8, 0x100000); bad(b, "code length"); }
    { auto b = one; b[16 + 0x180 + 8] = 2; bad(b, "page count"); }
    { auto b = one; put<std::uint64_t>(b.data(), 16 + 0x108, bc::kVirtualBase); bad(b, "+0x108"); }
    { auto b = one; put<std::uint32_t>(b.data(), 16 + 0x144, 0); bad(b, "no self link"); }
    {   // a chunk across the page boundary
        auto b = two;
        put<std::uint64_t>(b.data(), 16 + 0xe8, bc::kVirtualBase + 0x10000 - 0x10);
        bad(b, "code across pages");
    }
}

static void test_fit_apply() {
    char why[240] = {};
    as::ScriptFit fit;
    as::ScriptFile f;
    const std::uint32_t H = 0x5eed0001;
    // one page: the game program and a modified one of the same size
    const auto game1 = build_script({ H, { 0x08d17348, 0x48391b87 }, 0x200, 0x11 });
    const auto mod1 = build_script({ H, { 0x48391b87 }, 0x180, 0xEE });
    CHECK(as::parse_script(mod1.data(), mod1.size(), f, why, sizeof why), "mod1: %s", why);
    {
        FakeScriptMap m(game1);
        CHECK(as::script_map_hash(m.map) == H, "map hash");
        CHECK(as::script_fits(m.map, f, H, fit, why, sizeof why), "fits: %s", why);
        CHECK(fit.original_links == 2 && fit.chunks == 1, "fit fields");
        as::script_apply(m.map, f);
        CHECK(m.code_byte() == 0xEE, "not copied");
        const std::size_t vs = mod1.size() - 16;
        CHECK(std::all_of(m.pages[0].begin() + vs, m.pages[0].end(), [](std::uint8_t x) { return x == 0; }), "tail not zero-filled");
        CHECK(std::memcmp(m.pages[0].data(), mod1.data() + 16, vs) == 0, "pages differ from the file");
    }
    {   // a link the original does not have
        const auto modx = build_script({ H, { 0x0badf00d }, 0x100, 0xEE });
        as::ScriptFile g;
        CHECK(as::parse_script(modx.data(), modx.size(), g, why, sizeof why), "modx");
        FakeScriptMap m(game1);
        CHECK(!as::script_fits(m.map, g, H, fit, why, sizeof why), "foreign link accepted");
        CHECK(m.code_byte() == 0x11, "touched on refusal");
    }
    {   // another program in the slot
        FakeScriptMap m(game1);
        CHECK(!as::script_fits(m.map, f, H + 1, fit, why, sizeof why), "hash mismatch accepted");
    }
    {   // bigger than the game's page
        const auto big = build_script({ H, {}, 0x400, 0xEE });
        as::ScriptFile g;
        CHECK(as::parse_script(big.data(), big.size(), g, why, sizeof why), "big");
        FakeScriptMap m(game1);
        CHECK(!as::script_fits(m.map, g, H, fit, why, sizeof why), "larger page accepted");
    }
    // two pages: same first page, smaller tail fits; one-page replacement for a two-page game program does not
    const auto game2 = build_script({ H, {}, 0x3000, 0x22, 0x14000 });
    const auto mod2 = build_script({ H, {}, 0x2000, 0xDD, 0x12000 });
    as::ScriptFile g2;
    CHECK(as::parse_script(mod2.data(), mod2.size(), g2, why, sizeof why), "mod2: %s", why);
    {
        FakeScriptMap m(game2);
        CHECK(as::script_fits(m.map, g2, H, fit, why, sizeof why), "two pages fit: %s", why);
        std::memset(m.pages[1].data(), 0x77, m.pages[1].size());
        as::script_apply(m.map, g2);
        CHECK(m.code_byte() == 0xDD, "two pages: not copied");
        CHECK(m.pages[1][0x2000] == 0 && m.pages[1][0x3fff] == 0, "page 2 tail not zero-filled");
    }
    {
        FakeScriptMap m(game2);
        CHECK(!as::script_fits(m.map, f, H, fit, why, sizeof why), "page count mismatch accepted");
    }
    {
        const auto mod3 = build_script({ H, {}, 0x2000, 0xDD, 0x22000 });   // first page 0x20000
        as::ScriptFile g3;
        CHECK(as::parse_script(mod3.data(), mod3.size(), g3, why, sizeof why), "mod3: %s", why);
        FakeScriptMap m(game2);
        CHECK(!as::script_fits(m.map, g3, H, fit, why, sizeof why), "first page size mismatch accepted");
    }
    {   // a physical chunk: not a program map
        FakeScriptMap m(game1);
        m.map[1] = 1;
        CHECK(!as::script_fits(m.map, f, H, fit, why, sizeof why) && as::script_map_hash(m.map) == 0, "physical chunk accepted");
    }
}

struct FakeScriptStore {
    alignas(16) std::uint8_t obj[0x100] = {};
    alignas(16) std::uint8_t nodes[36] = {};
    std::uint32_t heads[5];
    alignas(16) std::uint8_t slots[16 * 0x38] = {};
    std::uint8_t bits[2] = {};
    FakeScriptStore(std::uint32_t key, std::uint32_t slot) {
        std::memset(heads, 0xff, sizeof heads);
        put<std::uint32_t>(nodes, 0, key + 5); put<std::uint32_t>(nodes, 4, 9); put<std::uint32_t>(nodes, 8, 0xffffffffu);   // decoy
        put<std::uint32_t>(nodes, 12, key); put<std::uint32_t>(nodes, 16, slot); put<std::uint32_t>(nodes, 20, 0);
        heads[key % 5] = 1;
        put<std::uint64_t>(obj, bc::kStoreMapNodes, reinterpret_cast<std::uint64_t>(nodes));
        put<std::uint64_t>(obj, bc::kStoreMapHeads, reinterpret_cast<std::uint64_t>(heads));
        put<std::uint32_t>(obj, bc::kStoreMapBuckets, 5);
        put<std::uint64_t>(obj, bc::kStoreSlots, reinterpret_cast<std::uint64_t>(slots));
        put<std::uint32_t>(obj, bc::kStoreSlotSize, 0x38);
        put<std::uint64_t>(obj, bc::kStoreSlotBits, reinterpret_cast<std::uint64_t>(bits));
    }
};

static void test_slot_of32() {
    const std::uint32_t key = 0x08d17348;
    FakeScriptStore s(key, 0x1400005);
    CHECK(as::slot_of32(s.obj, key) == 5, "slot %x", as::slot_of32(s.obj, key));
    CHECK(as::slot_of32(s.obj, key + 5) == 9, "decoy");
    CHECK(as::slot_of32(s.obj, 77) == bc::kLocalMask, "absent");
    CHECK(as::slot_object(s.obj, 5) == 0, "free slot has an object");
    put<std::uint64_t>(s.slots, 5 * 0x38, 0x1234);
    CHECK(as::slot_object(s.obj, 5) == 0, "bit clear but object returned");
    s.bits[0] = 1 << 5;
    CHECK(as::slot_object(s.obj, 5) == 0x1234, "resident object not returned");
}

static void test_script_hook() {
    // fake ScriptStore::Load: the real 20-byte prologue, then mov byte [rdx+2],0x51 (rdx = the map: proves the original
    // ran on the map it was given), the real epilogue.
    std::uint8_t* code = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!code) { CHECK(false, "VirtualAlloc"); return; }
    std::memcpy(code, bc::kScriptLoadPin, bc::kScriptLoadHookBytes);
    const std::uint8_t tail[] = { 0xC6, 0x42, 0x02, 0x51, 0x48, 0x83, 0xC4, 0x48, 0x5F, 0x5E, 0xC3 };
    std::memcpy(code + bc::kScriptLoadHookBytes, tail, sizeof tail);
    FlushInstructionCache(GetCurrentProcess(), code, 64);
    using Fn = void (*)(void*, std::uint32_t, void*);
    const Fn load = reinterpret_cast<Fn>(code);

    const std::uint32_t H = as::name32("g6_test_prog", 12);
    FakeScriptStore store(H, 0x1400005);
    const auto game = build_script({ H, { 0x08d17348 }, 0x200, 0x11 });
    const auto mod = build_script({ H, {}, 0x100, 0xEE });

    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = std::wstring(tmp) + L"g6_scripts_test_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW((root + L"\\replace").c_str(), nullptr);
    CreateDirectoryW((root + L"\\replace\\script").c_str(), nullptr);
    const std::wstring file = root + L"\\replace\\script\\g6_test_prog.#script";
    const std::wstring wrong = root + L"\\replace\\script\\g6_other_name.#script";   // header names another program
    for (const std::wstring* p : { &file, &wrong }) {
        HANDLE h = CreateFileW(p->c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD wr = 0;
        WriteFile(h, mod.data(), static_cast<DWORD>(mod.size()), &wr, nullptr);
        CloseHandle(h);
    }

    as::ScriptEngine e;
    e.load = code;
    e.store = store.obj;
    e.ok = true;
    char rep[400] = {};
    const as::Start s = as::start_scripts(e, { root }, &gate, rep, sizeof rep);
    CHECK(s == as::Start::active, "start: %s", rep);
    CHECK(std::strstr(rep, "1 replacement program") && std::strstr(rep, "1 file(s) skipped"), "report: %s", rep);
    CHECK(as::start_scripts(e, { root }, &gate, rep, sizeof rep) == as::Start::refused, "second start");
    CHECK(std::memcmp(code, bc::kScriptLoadPin, 5) != 0, "Load not patched");

    alignas(16) std::uint8_t info[0x18] = {};
    {   // other store
        FakeScriptMap m(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(m.map));
        alignas(16) std::uint8_t other[0x100] = {};
        load(other, 0x1400005, info);
        CHECK(m.map[2] == 0x51 && m.code_byte() == 0x11, "other store: original %02x code %02x", m.map[2], m.code_byte());
    }
    {   // other slot
        FakeScriptMap m(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(m.map));
        load(store.obj, 0x1400006, info);
        CHECK(m.map[2] == 0x51 && m.code_byte() == 0x11, "other slot");
    }
    {   // guard closed
        g_gate_open = false;
        FakeScriptMap m(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(m.map));
        load(store.obj, 0x1400005, info);
        CHECK(m.map[2] == 0x51 && m.code_byte() == 0x11, "guard closed");
        g_gate_open = true;
    }
    {   // the slot: replaced, the original Load ran on the same map
        FakeScriptMap m(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(m.map));
        load(store.obj, 0x1400005, info);
        CHECK(m.map[2] == 0x51 && m.code_byte() == 0xEE, "slot: original %02x code %02x", m.map[2], m.code_byte());
    }
    {   // a broken map: pass-through
        alignas(16) std::uint8_t junk[0x70] = {};
        junk[0] = 9;
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(junk));
        load(store.obj, 0x1400005, info);
        CHECK(junk[2] == 0x51, "bad map: original did not run");
    }
    const as::ScriptStats st = as::script_stats();
    CHECK(st.files == 1 && st.replaced == 1 && st.kept == 2 && st.faults == 0 && st.loads == 4,
          "stats files %u replaced %u kept %u faults %u loads %u", st.files, st.replaced, st.kept, st.faults, st.loads);
    as::stop_scripts("test");
    CHECK(!as::scripts_active() && std::memcmp(code, bc::kScriptLoadPin, bc::kScriptLoadHookBytes) == 0, "bytes not restored");
    {
        FakeScriptMap m(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(m.map));
        load(store.obj, 0x1400005, info);
        CHECK(m.map[2] == 0x51 && m.code_byte() == 0x11, "after stop");
    }
    // no files: the hook goes in as a request log
    DeleteFileW(file.c_str());
    DeleteFileW(wrong.c_str());
    CHECK(as::start_scripts(e, { root }, &gate, rep, sizeof rep) == as::Start::active && std::strstr(rep, "request log only"), "log only: %s", rep);
    {
        FakeScriptMap m(game);
        put<std::uint64_t>(info, 0, reinterpret_cast<std::uint64_t>(m.map));
        load(store.obj, 0x1400005, info);
        CHECK(m.code_byte() == 0x11 && as::script_stats().loads == 1, "log only changed the program");
    }
    as::stop_scripts("test 2");
    as::ScriptEngine bad;
    CHECK(as::start_scripts(bad, { root }, &gate, rep, sizeof rep) == as::Start::refused, "incomplete engine accepted");
    CHECK(as::register_new_scripts(e, { root }, "", rep, sizeof rep) == 0, "add-new without the engine pieces or path_map");
    RemoveDirectoryW((root + L"\\replace\\script").c_str());
    RemoveDirectoryW((root + L"\\replace").c_str());
    RemoveDirectoryW(root.c_str());
}

// Files named on the command line (for example the ones `rsc8go txdbuild` or `g6script new/fit` wrote) must pass the
// runtime's parser: .#td as a texture dictionary, .#script as a program.
static void test_files(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        std::vector<std::uint8_t> b;
        char why[240] = {};
        const std::size_t n = std::strlen(argv[i]);
        if (n > 8 && _stricmp(argv[i] + n - 8, ".#script") == 0) {
            as::ScriptFile f;
            const bool ok = read_all(argv[i], b) && as::parse_script(b.data(), b.size(), f, why, sizeof why);
            CHECK(ok, "%s: %s", argv[i], why);
            if (ok) std::printf("file %s: program 0x%08X, %llu bytes, %u page(s), %u link(s)\n", argv[i], f.hash,
                                static_cast<unsigned long long>(f.vsize), f.pages, f.nlinks);
            continue;
        }
        std::vector<as::TexDesc> t;
        const bool ok = read_all(argv[i], b) && as::parse_txd(b.data(), b.size(), t, why, sizeof why);
        CHECK(ok, "%s: %s", argv[i], why);
        if (ok) std::printf("file %s: %zu texture(s), first '%s' %ux%u format %u\n", argv[i], t.size(), t[0].name, t[0].width, t[0].height, t[0].format);
    }
}

int main(int argc, char** argv) {
    test_files(argc, argv);
    test_name64();
    test_parse();
    test_apply();
    test_slot_of();
    test_hook();
    test_name32();
    test_parse_script();
    test_fit_apply();
    test_slot_of32();
    test_script_hook();
    test_dump();
    std::printf("assets_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
