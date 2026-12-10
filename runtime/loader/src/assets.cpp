#include "assets.hpp"

#include "assets_consts.hpp"
#include "hook.hpp"
#include "identity.hpp"
#include "log.hpp"
#include "vfs.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

namespace g6rt::assets {

namespace {

#define ALOG(lvl, ...) ::g6rt::log::write(::g6rt::log::Level::lvl, "assets", __VA_ARGS__)

void say(char* buf, std::size_t cap, const char* fmt, ...) noexcept {
    if (!buf || !cap) return;
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
}

std::uint16_t rd16(const std::uint8_t* p) noexcept { std::uint16_t v; std::memcpy(&v, p, 2); return v; }
std::uint32_t rd32(const std::uint8_t* p) noexcept { std::uint32_t v; std::memcpy(&v, p, 4); return v; }
std::int32_t rd32s(const std::uint8_t* p) noexcept { std::int32_t v; std::memcpy(&v, p, 4); return v; }
std::uint64_t rd64(const std::uint8_t* p) noexcept { std::uint64_t v; std::memcpy(&v, p, 8); return v; }

std::uint64_t rotl(std::uint64_t x, int r) noexcept { return (x << r) | (x >> (64 - r)); }
std::uint64_t fmix(std::uint64_t k) noexcept {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdull;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ull;
    return k ^ (k >> 33);
}
std::uint8_t norm(std::uint8_t c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<std::uint8_t>(c | 0x20) : c == '\\' ? '/' : c; }

std::uint32_t joaat_lower(const char* s) noexcept {   // txd codes: joaat over lower-cased bytes (findings/phase3/19 §0)
    std::uint32_t h = 0;
    for (; *s; ++s) {
        std::uint8_t c = static_cast<std::uint8_t>(*s);
        if (c >= 'A' && c <= 'Z') c = static_cast<std::uint8_t>(c + 32);
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

const std::uint8_t* call_target(const std::uint8_t* at) noexcept { return at + 5 + rd32s(at + 1); }

bool in_range(const std::uint8_t* p, std::size_t n, const std::uint8_t* lo, const std::uint8_t* hi) noexcept {
    return p && lo && hi && p >= lo && p <= hi && static_cast<std::size_t>(hi - p) >= n;
}

const std::uint8_t* image_ptr(const std::uint8_t* base, std::size_t size, std::uint64_t v) noexcept {
    const auto b = reinterpret_cast<std::uint64_t>(base);
    if (v >= b && v - b < size) return reinterpret_cast<const std::uint8_t*>(v);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const std::uint64_t ib = nt->OptionalHeader.ImageBase;
    if (v >= ib && v - ib < size) return base + (v - ib);
    return nullptr;
}

// Resolves [ptr, ptr+len) through the chunk list: dest address when it lies inside one chunk, else null.
std::uint8_t* resolve(const Chunk* c, unsigned n, std::uint64_t ptr, std::uint64_t len) noexcept {
    for (unsigned i = 0; i < n; ++i)
        if (ptr >= c[i].src && ptr - c[i].src < c[i].size && len <= c[i].size - (ptr - c[i].src))
            return reinterpret_cast<std::uint8_t*>(c[i].dest + (ptr - c[i].src));
    return nullptr;
}

// ---------------------------------------------------------------- published state
struct Dict {
    std::uint64_t name64 = 0;
    char label[kMaxName] = {};        // file name, for the log
    std::vector<TexDesc> tex;         // sorted by code
    std::atomic<std::uint32_t> logged{ 0 };
};
struct Table {
    std::vector<std::unique_ptr<Dict>> dicts;
    std::vector<std::unique_ptr<std::uint8_t[]>> buffers;   // file bytes the TexDesc point into
};

using LoadFn = std::uint64_t (*)(void* store, std::uint32_t index, void* info);
using RegisterFn = void (*)(std::uint32_t* out, const char* path);

std::atomic<bool> g_active{ false };
std::atomic<const Table*> g_table{ nullptr };
Engine g_eng;
GateFn g_gate = nullptr;
LoadFn g_orig = nullptr;
hook::InlineHook* g_hook = nullptr;   // never deleted once enabled
SRWLOCK g_ctl = SRWLOCK_INIT;
std::atomic<std::uint32_t> g_loads{ 0 }, g_patched{ 0 }, g_copied{ 0 }, g_kept{ 0 }, g_faults{ 0 };

enum LogBit : std::uint32_t { kLogUsed = 1, kLogGuard = 2, kLogIssue = 4, kLogBad = 8 };

void decide(const std::uint8_t* store, std::uint32_t index, const std::uint8_t* info) noexcept {
    const Table* t = g_table.load(std::memory_order_acquire);
    if (!t || t->dicts.empty() || !info) return;
    const std::uint32_t seen = g_loads.fetch_add(1, std::memory_order_relaxed) + 1;
    if ((seen & (seen - 1)) == 0)
        ALOG(info, "%u TxdStore Load call(s) seen while active (thread %lu): %u dictionary load(s) patched, %u texture(s) replaced",
             seen, GetCurrentThreadId(), g_patched.load(), g_copied.load());
    const std::uint32_t local = index & bc::kLocalMask;
    if (local == bc::kLocalMask) return;
    Dict* d = nullptr;
    for (const auto& x : t->dicts)
        if (slot_of(store, x->name64) == local) { d = x.get(); break; }
    if (!d) return;
    if (!g_gate || !g_gate()) {
        g_kept.fetch_add(static_cast<std::uint32_t>(d->tex.size()));
        if (!(d->logged.fetch_or(kLogGuard) & kLogGuard))
            ALOG(warn, "'%s': game textures kept: single-player guard closed", d->label);
        return;
    }
    const std::uint8_t* map = reinterpret_cast<const std::uint8_t*>(rd64(info + bc::kLoadInfoMap));
    Applied a;
    char why[240] = {};
    if (!map || !apply(map, d->tex.data(), d->tex.size(), a, why, sizeof why)) {
        g_kept.fetch_add(static_cast<std::uint32_t>(d->tex.size()));
        if (!(d->logged.fetch_or(kLogBad) & kLogBad))
            ALOG(warn, "'%s' (slot 0x%X): game textures kept: %s", d->label, local, map ? why : "no resource map");
        return;
    }
    g_copied.fetch_add(a.copied);
    g_kept.fetch_add(a.mismatched + a.missing);
    if (a.copied) g_patched.fetch_add(1);
    if (!(d->logged.fetch_or(kLogUsed) & kLogUsed))
        ALOG(info, "'%s' (name64 0x%016llX, slot 0x%X, thread %lu): %u texture(s) replaced, %u kept (descriptor differs), %u not in the "
             "game dictionary%s%s", d->label, static_cast<unsigned long long>(d->name64), local, GetCurrentThreadId(), a.copied,
             a.mismatched, a.missing, a.first_issue[0] ? "; first: " : "", a.first_issue);
}

void decide_seh(const std::uint8_t* store, std::uint32_t index, const std::uint8_t* info) noexcept {
    __try {
        decide(store, index, info);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_active.store(false);
        if (g_faults.fetch_add(1) == 0)
            log::write(log::Level::error, "assets", "exception 0x%08lX while patching a TxdStore load; replacements off (pass-through)",
                       GetExceptionCode());
    }
}

std::uint64_t detour_load(void* store, std::uint32_t index, void* info) {
    if (g_active.load(std::memory_order_acquire) && static_cast<const std::uint8_t*>(store) == g_eng.store)
        decide_seh(static_cast<const std::uint8_t*>(store), index, static_cast<const std::uint8_t*>(info));
    return g_orig(store, index, info);   // the game's own Load, on its own map, outside the SEH scope
}

// ---------------------------------------------------------------- files
struct Found { std::wstring full; std::string name; };

void list_txd(const std::wstring& dir, std::vector<Found>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\*.#td").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<Found> here;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        char nm[MAX_PATH];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nm, sizeof nm, nullptr, nullptr) <= 0) continue;
        here.push_back({ dir + L"\\" + fd.cFileName, nm });
    } while (FindNextFileW(h, &fd) && here.size() < kMaxFiles);
    FindClose(h);
    std::sort(here.begin(), here.end(), [](const Found& a, const Found& b) { return a.name < b.name; });
    out.insert(out.end(), here.begin(), here.end());
}

bool read_file(const std::wstring& path, std::unique_ptr<std::uint8_t[]>& buf, std::size_t& n, char* why, std::size_t cap) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { say(why, cap, "cannot open (error %lu)", GetLastError()); return false; }
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(f, &sz) != 0 && sz.QuadPart >= 16 && static_cast<std::uint64_t>(sz.QuadPart) <= kMaxFileBytes;
    if (!ok) say(why, cap, "size %lld outside 16..%zu bytes", static_cast<long long>(sz.QuadPart), kMaxFileBytes);
    if (ok) {
        n = static_cast<std::size_t>(sz.QuadPart);
        buf.reset(new (std::nothrow) std::uint8_t[n]);
        DWORD got = 0;
        ok = buf && ReadFile(f, buf.get(), static_cast<DWORD>(n), &got, nullptr) && got == n;
        if (!ok) say(why, cap, "read failed");
    }
    CloseHandle(f);
    return ok;
}

void stop_locked(const char* why) noexcept {
    const bool was = g_active.exchange(false, std::memory_order_acq_rel);
    if (was)
        ALOG(info, "stopping (%s): %u Load call(s) seen, %u patched, %u texture(s) replaced, %u kept, %u fault(s)", why, g_loads.load(),
             g_patched.load(), g_copied.load(), g_kept.load(), g_faults.load());
    char err[256] = {};
    if (g_hook && g_hook->enabled()) {
        if (g_hook->disable(err, sizeof err)) ALOG(info, "TxdStore Load hook removed (%s); trampoline kept", why);
        else ALOG(error, "TxdStore Load hook removal failed (%s): %s; it stays as a pass-through", why, err);
    }
}

} // namespace

// ---------------------------------------------------------------- pure
std::uint64_t name64(const char* s, std::size_t n) noexcept {
    const std::uint64_t c1 = 0x87c37b91114253d5ull, c2 = 0x4cf5ad432745937full;
    std::uint64_t h1 = 0, h2 = 0;
    auto byte = [&](std::size_t i) -> std::uint64_t { return norm(static_cast<std::uint8_t>(s[i])); };
    const std::size_t nb = n / 16;
    for (std::size_t b = 0; b < nb; ++b) {
        std::uint64_t k1 = 0, k2 = 0;
        for (int i = 7; i >= 0; --i) { k1 = (k1 << 8) | byte(16 * b + i); k2 = (k2 << 8) | byte(16 * b + 8 + i); }
        k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1;
        h1 = rotl(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52dce729;
        k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2;
        h2 = rotl(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495ab5;
    }
    const std::size_t tail = 16 * nb, rem = n - tail;
    std::uint64_t k1 = 0, k2 = 0;
    for (std::size_t i = rem; i-- > 8;) k2 ^= byte(tail + i) << (8 * (i - 8));
    if (rem > 8) { k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2; }
    for (std::size_t i = std::min<std::size_t>(rem, 8); i-- > 0;) k1 ^= byte(tail + i) << (8 * i);
    if (rem > 0) { k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1; }
    h1 ^= n; h2 ^= n;
    h1 += h2; h2 += h1;
    h1 = fmix(h1); h2 = fmix(h2);
    return h1 + h2;
}

bool name64_of_file(const char* filename, std::uint64_t& out, char* why, std::size_t cap) noexcept {
    if (!filename) { say(why, cap, "no name"); return false; }
    const std::size_t n = std::strlen(filename);
    if (n < 5 || _stricmp(filename + n - 4, ".#td") != 0) { say(why, cap, "not a .#td file"); return false; }
    const std::size_t stem = n - 4;
    if (stem == 18 && filename[0] == '0' && filename[1] == 'x') {
        std::uint64_t v = 0;
        for (std::size_t i = 2; i < 18; ++i) {
            const char c = filename[i];
            const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d < 0) { say(why, cap, "'0x' name with a non-hex digit"); return false; }
            v = (v << 4) | static_cast<std::uint64_t>(d);
        }
        out = v;
        return true;
    }
    if (stem >= 2 && filename[0] == '0' && filename[1] == 'x') { say(why, cap, "a stem starting with 0x must be 0x + 16 hex digits"); return false; }
    if (stem == 0 || stem > 96) { say(why, cap, "stem of %zu characters (1..96)", stem); return false; }
    for (std::size_t i = 0; i < stem; ++i) {
        const char c = filename[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) {
            say(why, cap, "character '%c' in the stem (lower-case letters, digits, '_', '.', '-')", c);
            return false;
        }
    }
    out = name64(filename, stem);
    return true;
}

bool parse_txd(const std::uint8_t* p, std::size_t n, std::vector<TexDesc>& out, char* why, std::size_t cap) {
    out.clear();
    if (n < 16 || rd32(p) != 0x38435352u) { say(why, cap, "not an RSC8 file"); return false; }
    if (p[4] != 0x03 || p[5] != 0x1f) { say(why, cap, "RSC8 version bytes %02x %02x, want 03 1f (texture dictionary, stored)", p[4], p[5]); return false; }
    const std::uint64_t vs = rd32(p + 8) & 0x7ffffff0u, ps = rd32(p + 12) & 0xfffffff0u;
    if (16 + vs + ps != n) { say(why, cap, "length %zu != 16 + virtual %llu + physical %llu", n, static_cast<unsigned long long>(vs), static_cast<unsigned long long>(ps)); return false; }
    const std::uint8_t* v = p + 16;
    const std::uint8_t* ph = v + vs;
    auto vspan = [&](std::uint64_t ptr, std::uint64_t len) -> const std::uint8_t* {
        if (ptr < bc::kVirtualBase || ptr - bc::kVirtualBase > vs || len > vs - (ptr - bc::kVirtualBase)) return nullptr;
        return v + (ptr - bc::kVirtualBase);
    };
    const std::uint8_t* root = vspan(bc::kVirtualBase, 0x40);
    if (!root || rd64(root) != 0) { say(why, cap, "no dictionary root"); return false; }
    const unsigned nc = rd16(root + bc::kDictCodesCount), ne = rd16(root + bc::kDictEntriesCount);
    if (nc != ne || ne == 0 || ne > kMaxTextures) { say(why, cap, "%u codes, %u entries", nc, ne); return false; }
    const std::uint8_t* codes = vspan(rd64(root + bc::kDictCodes), 4ull * nc);
    const std::uint8_t* ents = vspan(rd64(root + bc::kDictEntries), 8ull * ne);
    if (!codes || !ents) { say(why, cap, "codes or entries outside the virtual segment"); return false; }
    for (unsigned i = 0; i < ne; ++i) {
        TexDesc t;
        t.code = rd32(codes + 4ull * i);
        if (i && t.code <= out.back().code) { say(why, cap, "codes not strictly ascending at %u", i); return false; }
        const std::uint8_t* tx = vspan(rd64(ents + 8ull * i), bc::kTexSize);
        if (!tx) { say(why, cap, "entry %u outside the virtual segment", i); return false; }
        t.width = rd16(tx + bc::kTexWidth); t.height = rd16(tx + bc::kTexHeight); t.depth = rd16(tx + bc::kTexDepth);
        t.dimension = tx[bc::kTexDim]; t.format = tx[bc::kTexFormat]; t.swizzle = tx[bc::kTexSwizzle]; t.mips = tx[bc::kTexMips];
        t.size = static_cast<std::uint64_t>(rd32(tx + bc::kTexUnits)) * (rd16(tx + bc::kTexUnit) & 0xfffu);
        if (!t.width || !t.height || !t.depth || !t.mips || !t.size) { say(why, cap, "entry %u: empty descriptor", i); return false; }
        const std::uint64_t dp = rd64(tx + bc::kTexData);
        if (dp < bc::kPhysicalBase || dp - bc::kPhysicalBase > ps || t.size > ps - (dp - bc::kPhysicalBase)) {
            say(why, cap, "entry %u: surface outside the physical segment", i);
            return false;
        }
        t.data = ph + (dp - bc::kPhysicalBase);
        const std::uint8_t* node = vspan(rd64(tx + bc::kTexName), 9);
        if (!node || (rd64(node) & 7) != 0) { say(why, cap, "entry %u: no name node of kind 0", i); return false; }
        const std::uint8_t* s = node + 8;
        const std::uint64_t room = vs - static_cast<std::uint64_t>(s - v);
        std::size_t len = 0;
        while (len < room && len < kMaxName && s[len]) ++len;
        if (len == 0 || len >= kMaxName || len >= room) { say(why, cap, "entry %u: name empty, unterminated or longer than %zu", i, kMaxName - 1); return false; }
        std::memcpy(t.name, s, len);
        if (joaat_lower(t.name) != t.code) { say(why, cap, "entry %u '%s': code 0x%08X is not joaat of the name", i, t.name, t.code); return false; }
        out.push_back(t);
    }
    return true;
}

bool map_chunks(const std::uint8_t* map, Chunk* out, unsigned& n, char* why, std::size_t cap) noexcept {
    const unsigned nv = map[bc::kMapVirtualCount], np = map[bc::kMapPhysicalCount];
    n = 0;
    if (nv < 1 || nv > 2 || np > 2 || nv + np > bc::kMapMaxChunks) { say(why, cap, "chunk counts %u virtual, %u physical", nv, np); return false; }
    for (unsigned i = 0; i < nv + np; ++i) {
        const std::uint8_t* c = map + bc::kMapChunks + i * bc::kMapChunkSize;
        Chunk k{ rd64(c), rd64(c + 8), rd64(c + 16) };
        const std::uint64_t base = i < nv ? bc::kVirtualBase : bc::kPhysicalBase;
        if (k.src < base || k.src - base >= 0x10000000 || !k.dest || !k.size || k.size > 0x7fff0000) {
            say(why, cap, "chunk %u implausible (src 0x%llx, size 0x%llx)", i, static_cast<unsigned long long>(k.src), static_cast<unsigned long long>(k.size));
            return false;
        }
        out[n++] = k;
    }
    if (out[0].src != bc::kVirtualBase || out[0].dest != rd64(map + bc::kMapRoot)) { say(why, cap, "virtual chunk 0 is not the root"); return false; }
    return true;
}

bool apply(const std::uint8_t* map, const TexDesc* repl, std::size_t nrep, Applied& a, char* why, std::size_t cap) noexcept {
    a = Applied{};
    Chunk ch[bc::kMapMaxChunks];
    unsigned nch = 0;
    if (!map_chunks(map, ch, nch, why, cap)) return false;
    const std::uint8_t* root = resolve(ch, nch, bc::kVirtualBase, 0x40);
    if (!root || rd64(root) != 0) { say(why, cap, "dictionary root not unplaced (vtable slot set)"); return false; }
    const unsigned nc = rd16(root + bc::kDictCodesCount), ne = rd16(root + bc::kDictEntriesCount);
    if (nc != ne || ne > 0x8000) { say(why, cap, "%u codes, %u entries", nc, ne); return false; }
    const std::uint8_t* codes = ne ? resolve(ch, nch, rd64(root + bc::kDictCodes), 4ull * ne) : nullptr;
    const std::uint8_t* ents = ne ? resolve(ch, nch, rd64(root + bc::kDictEntries), 8ull * ne) : nullptr;
    if (ne && (!codes || !ents)) { say(why, cap, "codes or entries outside the chunks"); return false; }
    for (std::size_t r = 0; r < nrep; ++r) {
        const TexDesc& t = repl[r];
        unsigned lo = 0, hi = ne;   // binary search: the code array is strictly ascending
        while (lo < hi) {
            const unsigned mid = (lo + hi) / 2;
            if (rd32(codes + 4ull * mid) < t.code) lo = mid + 1; else hi = mid;
        }
        if (lo >= ne || rd32(codes + 4ull * lo) != t.code) {
            ++a.missing;
            if (!a.first_issue[0]) say(a.first_issue, sizeof a.first_issue, "'%s' is not in the game dictionary", t.name);
            continue;
        }
        const std::uint8_t* tx = resolve(ch, nch, rd64(ents + 8ull * lo), bc::kTexSize);
        if (!tx || rd64(tx) != 0) { say(why, cap, "texture '%s' object outside the chunks or already placed", t.name); return false; }
        const std::uint64_t size = static_cast<std::uint64_t>(rd32(tx + bc::kTexUnits)) * (rd16(tx + bc::kTexUnit) & 0xfffu);
        const bool same = rd16(tx + bc::kTexWidth) == t.width && rd16(tx + bc::kTexHeight) == t.height && rd16(tx + bc::kTexDepth) == t.depth &&
                          tx[bc::kTexDim] == t.dimension && tx[bc::kTexFormat] == t.format && tx[bc::kTexSwizzle] == t.swizzle &&
                          tx[bc::kTexMips] == t.mips && size == t.size;
        if (!same) {
            ++a.mismatched;
            if (!a.first_issue[0])
                say(a.first_issue, sizeof a.first_issue, "'%s': game %ux%u format %u mips %u swizzle %u (%llu bytes), replacement %ux%u format %u "
                    "mips %u swizzle %u (%llu bytes)", t.name, rd16(tx + bc::kTexWidth), rd16(tx + bc::kTexHeight), tx[bc::kTexFormat],
                    tx[bc::kTexMips], tx[bc::kTexSwizzle], static_cast<unsigned long long>(size), t.width, t.height, t.format, t.mips,
                    t.swizzle, static_cast<unsigned long long>(t.size));
            continue;
        }
        const std::uint64_t dp = rd64(tx + bc::kTexData);
        std::uint8_t* dst = dp >= bc::kPhysicalBase ? resolve(ch, nch, dp, size) : nullptr;
        if (!dst) {
            ++a.mismatched;
            if (!a.first_issue[0]) say(a.first_issue, sizeof a.first_issue, "'%s': game surface not inside one physical chunk", t.name);
            continue;
        }
        std::memcpy(dst, t.data, static_cast<std::size_t>(size));
        ++a.copied;
    }
    return true;
}

std::uint32_t slot_of(const std::uint8_t* store, std::uint64_t key) noexcept {
    const std::uint8_t* nodes = reinterpret_cast<const std::uint8_t*>(rd64(store + bc::kStoreMapNodes));
    const std::uint8_t* heads = reinterpret_cast<const std::uint8_t*>(rd64(store + bc::kStoreMapHeads));
    const std::uint32_t buckets = rd32(store + bc::kStoreMapBuckets);
    if (!nodes || !heads || !buckets) return bc::kLocalMask;
    std::uint32_t i = rd32(heads + 4ull * (key % buckets));
    for (unsigned steps = 0; i != bc::kNoNode && steps < 1u << 20; ++steps) {
        const std::uint8_t* node = nodes + static_cast<std::uint64_t>(i) * bc::kNodeSize;
        if (rd64(node) == key) {
            const std::uint32_t slot = rd32(node + bc::kNodeSlot);
            return slot == bc::kNoNode ? bc::kLocalMask : (slot & bc::kLocalMask);
        }
        i = rd32(node + bc::kNodeNext);
    }
    return bc::kLocalMask;
}

// ---------------------------------------------------------------- engine
bool derive(const Anchors& a, const std::uint8_t* base, std::size_t size, const std::uint8_t* lo, const std::uint8_t* hi, bool live,
            Engine& e) noexcept {
    e = Engine{};
    const char* missing = !a.load ? "streaming.txd.load" : !a.vtable ? "streaming.txd.vtable" : !a.store ? "streaming.store.txd"
                        : !a.find_slot ? "streaming.txd.find_slot" : !a.resource_ctor ? "resource.ctor"
                        : !a.placement ? "resource.pgbase.placement_ctor" : !a.fixup ? "resource.fixup.pointer" : nullptr;
    if (missing) { say(e.why, sizeof e.why, "anchor %s not resolved exactly once", missing); return false; }
    if (!in_range(a.load, sizeof bc::kLoadPin, lo, hi) || !in_range(a.find_slot, sizeof bc::kFindSlotBody, lo, hi)) {
        say(e.why, sizeof e.why, "Load or FindSlot outside the executable range");
        return false;
    }
    if (std::memcmp(a.load, bc::kLoadPin, sizeof bc::kLoadPin) != 0) { say(e.why, sizeof e.why, "TxdStore Load bytes differ"); return false; }
    if (call_target(a.load + bc::kLoadCallResCtor) != a.resource_ctor || call_target(a.load + bc::kLoadCallPlace) != a.placement ||
        call_target(a.load + bc::kLoadCallFixup) != a.fixup) {
        say(e.why, sizeof e.why, "TxdStore Load does not call resource.ctor / placement / fix-up where pinned");
        return false;
    }
    if (std::memcmp(a.find_slot, bc::kFindSlotBody, sizeof bc::kFindSlotBody) != 0) { say(e.why, sizeof e.why, "FindSlot (u64 keys) bytes differ"); return false; }
    if (!identity::readable_range(a.vtable, 8 * (bc::kVtLoad + 1)) ||
        image_ptr(base, size, rd64(a.vtable + 8 * bc::kVtFindSlot)) != a.find_slot ||
        image_ptr(base, size, rd64(a.vtable + 8 * bc::kVtLoad)) != a.load) {
        say(e.why, sizeof e.why, "TxdStore vtable slots %u/%u are not FindSlot/Load", bc::kVtFindSlot, bc::kVtLoad);
        return false;
    }
    if (!identity::readable_range(a.store, bc::kStoreMapBuckets + 4)) { say(e.why, sizeof e.why, "TxdStore object unreadable"); return false; }
    if (live && image_ptr(base, size, rd64(a.store)) != a.vtable) {
        say(e.why, sizeof e.why, "the TxdStore object does not hold its vtable yet");
        return false;
    }
    e.load = const_cast<std::uint8_t*>(a.load);
    e.store = a.store;
    e.ok = true;
    const char* addnote = "add-new: anchors missing";
    if (a.register_by_path && a.rawstreamer && in_range(a.register_by_path, sizeof bc::kRegisterHead + 7, lo, hi)) {
        const std::uint8_t* R = a.register_by_path;
        const std::uint8_t* mov = R + bc::kRegisterRawMov;
        if (std::memcmp(R, bc::kRegisterHead, sizeof bc::kRegisterHead) != 0 || mov[0] != 0x48 || mov[1] != 0x8B || mov[2] != 0x1D)
            addnote = "add-new: register_file_by_path bytes differ";
        else if (mov + 7 + rd32s(mov + 3) != a.rawstreamer)
            addnote = "add-new: register_file_by_path does not read fs.rawstreamer.instance";
        else {
            e.register_by_path = const_cast<std::uint8_t*>(R);
            e.rawstreamer = reinterpret_cast<const void* const*>(a.rawstreamer);
            addnote = "add-new path pinned";
        }
    }
    say(e.why, sizeof e.why, "Load rva 0x%llx, store rva 0x%llx, FindSlot (u64 keys) pinned%s; %s", static_cast<long long>(a.load - base),
        static_cast<long long>(a.store - base), live ? ", store constructed" : "", addnote);
    return true;
}

// ---------------------------------------------------------------- start / stop
Start start(const Engine& e, const std::vector<std::wstring>& folders, GateFn gate, char* report, std::size_t cap) noexcept {
    AcquireSRWLockExclusive(&g_ctl);
    Start res = Start::failed;
    std::unique_ptr<Table> t;
    hook::InlineHook* h = nullptr;
    try {
        if (g_active.load() || (g_hook && g_hook->enabled())) { say(report, cap, "refused: already active"); res = Start::refused; goto done; }
        if (!e.ok || !e.load || !e.store) { say(report, cap, "refused: engine not established (%s)", e.why[0] ? e.why : "no derive"); res = Start::refused; goto done; }
        if (!gate) { say(report, cap, "refused: no single-player gate"); res = Start::refused; goto done; }
        {
            std::vector<Found> files;
            for (const std::wstring& f : folders) list_txd(f + L"\\replace\\txd", files);
            t = std::make_unique<Table>();
            std::size_t total = 0, ntex = 0;
            std::uint32_t skipped = 0;
            for (const Found& f : files) {
                char why[240] = {};
                std::uint64_t n64 = 0;
                if (!name64_of_file(f.name.c_str(), n64, why, sizeof why)) { ALOG(warn, "'%ls' skipped: %s", f.full.c_str(), why); ++skipped; continue; }
                std::unique_ptr<std::uint8_t[]> buf;
                std::size_t n = 0;
                if (!read_file(f.full, buf, n, why, sizeof why)) { ALOG(warn, "'%ls' skipped: %s", f.full.c_str(), why); ++skipped; continue; }
                if (total + n > kMaxTotalBytes) { ALOG(warn, "'%ls' skipped: more than %zu bytes in all", f.full.c_str(), kMaxTotalBytes); ++skipped; continue; }
                std::vector<TexDesc> tex;
                if (!parse_txd(buf.get(), n, tex, why, sizeof why)) { ALOG(warn, "'%ls' skipped: invalid texture dictionary: %s", f.full.c_str(), why); ++skipped; continue; }
                Dict* d = nullptr;
                for (auto& x : t->dicts) if (x->name64 == n64) d = x.get();
                if (!d) {
                    t->dicts.push_back(std::make_unique<Dict>());
                    d = t->dicts.back().get();
                    d->name64 = n64;
                    std::snprintf(d->label, sizeof d->label, "%s", f.name.c_str());
                }
                unsigned added = 0;
                for (const TexDesc& x : tex) {
                    const bool taken = std::any_of(d->tex.begin(), d->tex.end(), [&](const TexDesc& y) { return y.code == x.code; });
                    if (taken) { ALOG(warn, "'%ls': texture '%s' already replaced by an earlier file; this one ignored", f.full.c_str(), x.name); continue; }
                    if (ntex >= kMaxTextures) break;
                    d->tex.push_back(x);
                    ++added;
                    ++ntex;
                }
                std::sort(d->tex.begin(), d->tex.end(), [](const TexDesc& x, const TexDesc& y) { return x.code < y.code; });
                total += n;
                t->buffers.push_back(std::move(buf));
                ALOG(info, "'%ls' -> TxdStore name64 0x%016llX: %u replacement texture(s), %zu bytes", f.full.c_str(),
                     static_cast<unsigned long long>(n64), added, n);
            }
            std::erase_if(t->dicts, [](const std::unique_ptr<Dict>& d) { return d->tex.empty(); });
            if (t->dicts.empty()) {
                say(report, cap, "no valid replace\\txd\\*.#td in %zu folder(s) (%u skipped); nothing hooked", folders.size(), skipped);
                res = Start::no_files;
                goto done;
            }
            char err[256] = {};
            h = new hook::InlineHook();
            hook::Options opt;
            if (!h->create(e.load, reinterpret_cast<void*>(&detour_load), opt, err, sizeof err)) {
                say(report, cap, "failed: Load hook create: %s; nothing written", err);
                goto done;
            }
            g_eng = e;
            g_gate = gate;
            g_orig = reinterpret_cast<LoadFn>(h->original());
            g_loads = 0; g_patched = 0; g_copied = 0; g_kept = 0; g_faults = 0;
            const std::size_t ndict = t->dicts.size();
            Table* raw = t.release();
            g_table.store(raw, std::memory_order_release);
            g_active.store(true, std::memory_order_release);
            if (!h->enable(err, sizeof err)) {
                g_active.store(false);
                g_table.store(nullptr);
                if (std::memcmp(e.load, h->saved_bytes(), h->patch_len()) != 0) {
                    say(report, cap, "failed: Load hook not installed: %s; target bytes changed, trampoline and table kept", err);
                    h = nullptr;   // raw stays allocated on purpose
                } else {
                    t.reset(raw);
                    say(report, cap, "failed: Load hook not installed: %s; nothing written", err);
                }
                goto done;
            }
            g_hook = h;
            h = nullptr;
            say(report, cap, "active: %zu dictionary(ies), %zu texture(s), %u file(s) skipped, %zu bytes; TxdStore Load hook at %p", ndict,
                ntex, skipped, total, e.load);
            res = Start::active;
        }
    } catch (...) {
        say(report, cap, "failed: out of memory while loading the replacements");
        res = Start::failed;
    }
done:
    if (res != Start::active && h) { h->release_unsafe(); delete h; }
    ReleaseSRWLockExclusive(&g_ctl);
    return res;   // t (if still owned) is freed here: it was never published
}

void stop(const char* why) noexcept {
    AcquireSRWLockExclusive(&g_ctl);
    stop_locked(why);
    ReleaseSRWLockExclusive(&g_ctl);
}

bool active() noexcept { return g_active.load(); }

Stats stats() noexcept {
    Stats s;
    if (const Table* t = g_table.load()) {
        s.dictionaries = static_cast<std::uint32_t>(t->dicts.size());
        for (const auto& d : t->dicts) s.textures += static_cast<std::uint32_t>(d->tex.size());
    }
    s.loads = g_loads.load(); s.patched = g_patched.load(); s.copied = g_copied.load(); s.kept = g_kept.load(); s.faults = g_faults.load();
    return s;
}

// ---------------------------------------------------------------- add-new
namespace {
bool call_register_seh(void* fn, const char* path, std::uint32_t& out) noexcept {
    __try {
        reinterpret_cast<RegisterFn>(fn)(&out, path);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool slot_free_seh(const std::uint8_t* store, std::uint64_t key, bool& free_) noexcept {
    __try {
        free_ = slot_of(store, key) == bc::kLocalMask;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
} // namespace

unsigned register_new(const Engine& e, const std::vector<std::wstring>& folders, const char* path_map, char* report, std::size_t cap) noexcept {
    if (!e.ok || !e.register_by_path || !e.rawstreamer) { say(report, cap, "refused: add-new path not established (%s)", e.why); return 0; }
    if (!path_map || !path_map[0]) {
        say(report, cap, "refused: [vfs] path_map is empty; the game-side path of a mods file is not known (G-008)");
        return 0;
    }
    if (!*e.rawstreamer) { say(report, cap, "refused: the RawStreamer does not exist yet"); return 0; }
    unsigned done = 0, skipped = 0;
    try {
        std::vector<Found> files;
        for (const std::wstring& f : folders) list_txd(f + L"\\add\\txd", files);
        for (const Found& f : files) {
            char why[240] = {};
            std::uint64_t n64 = 0;
            if (!name64_of_file(f.name.c_str(), n64, why, sizeof why) || f.name.rfind("0x", 0) == 0) {
                ALOG(warn, "'%ls' skipped: %s", f.full.c_str(), why[0] ? why : "a new dictionary needs a real name, not a 0x name64");
                ++skipped;
                continue;
            }
            std::unique_ptr<std::uint8_t[]> buf;
            std::size_t n = 0;
            std::vector<TexDesc> tex;
            if (!read_file(f.full, buf, n, why, sizeof why) || !parse_txd(buf.get(), n, tex, why, sizeof why)) {
                ALOG(warn, "'%ls' skipped: %s", f.full.c_str(), why);
                ++skipped;
                continue;
            }
            bool free_ = false;
            if (!slot_free_seh(e.store, n64, free_)) { ALOG(error, "'%ls': reading the TxdStore map faulted; add-new stops", f.full.c_str()); break; }
            if (!free_) {
                ALOG(warn, "'%ls' skipped: TxdStore already holds name64 0x%016llX (a second registration traps in RegisterFile); "
                     "use replace\\txd for game dictionaries", f.full.c_str(), static_cast<unsigned long long>(n64));
                ++skipped;
                continue;
            }
            char host[MAX_PATH * 2], game[MAX_PATH * 2];
            const char* mwhy = nullptr;
            if (WideCharToMultiByte(CP_UTF8, 0, f.full.c_str(), -1, host, sizeof host, nullptr, nullptr) <= 0 ||
                !vfs::map_path(host, path_map, game, sizeof game, &mwhy)) {
                ALOG(warn, "'%ls' skipped: no game-side path (%s)", f.full.c_str(), mwhy ? mwhy : "conversion");
                ++skipped;
                continue;
            }
            std::uint32_t idx = bc::kStrIndexInvalid;
            if (!call_register_seh(e.register_by_path, game, idx)) {
                ALOG(error, "'%s': register_file_by_path faulted; add-new stops", game);
                break;
            }
            if ((idx & bc::kStrIndexInvalid) == bc::kStrIndexInvalid) {
                ALOG(warn, "'%s': the game did not register it (streaming index invalid): file not found on that path, or not an RSC8 #td",
                     game);
                ++skipped;
                continue;
            }
            ALOG(info, "'%s' registered: name64 0x%016llX, streaming index 0x%X, %zu texture(s); request it by name (REQUEST_STREAMED_TXD)",
                 game, static_cast<unsigned long long>(n64), idx, tex.size());
            ++done;
        }
    } catch (...) {
        say(report, cap, "failed: out of memory");
        return done;
    }
    say(report, cap, "%u new dictionary(ies) registered, %u skipped", done, skipped);
    return done;
}

// =====================================================================================================================
// Script programs (findings/phase4/13_script_store.md, G-141)

namespace {

std::uint32_t ror32(std::uint32_t x, int r) noexcept { return (x >> r) | (x << (32 - r)); }

void list_files(const std::wstring& dir, const wchar_t* pattern, std::vector<Found>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\" + pattern).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<Found> here;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        char nm[MAX_PATH];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nm, sizeof nm, nullptr, nullptr) <= 0) continue;
        here.push_back({ dir + L"\\" + fd.cFileName, nm });
    } while (FindNextFileW(h, &fd) && here.size() < kMaxFiles);
    FindClose(h);
    std::sort(here.begin(), here.end(), [](const Found& a, const Found& b) { return a.name < b.name; });
    out.insert(out.end(), here.begin(), here.end());
}

// The map of a program resource: 1..2 virtual chunks, contiguous from 0x50000000, no physical chunk, chunk 0 = root.
bool map_virtual(const std::uint8_t* map, Chunk* out, unsigned& n, char* why, std::size_t cap) noexcept {
    const unsigned nv = map[bc::kMapVirtualCount], np = map[bc::kMapPhysicalCount];
    n = 0;
    if (nv < 1 || nv > 2 || np != 0) { say(why, cap, "chunk counts %u virtual, %u physical (a program has 1..2 and 0)", nv, np); return false; }
    std::uint64_t next = bc::kVirtualBase;
    for (unsigned i = 0; i < nv; ++i) {
        const std::uint8_t* c = map + bc::kMapChunks + i * bc::kMapChunkSize;
        Chunk k{ rd64(c), rd64(c + 8), rd64(c + 16) };
        if (k.src != next || !k.dest || !k.size || k.size > 0x7fff0000) {
            say(why, cap, "chunk %u implausible (src 0x%llx, size 0x%llx)", i, static_cast<unsigned long long>(k.src), static_cast<unsigned long long>(k.size));
            return false;
        }
        next = k.src + k.size;
        out[n++] = k;
    }
    if (out[0].dest != rd64(map + bc::kMapRoot)) { say(why, cap, "virtual chunk 0 is not the root"); return false; }
    return true;
}

struct ScriptRep {
    std::uint32_t hash = 0;
    char label[kMaxName] = {};
    std::unique_ptr<std::uint8_t[]> buf;
    ScriptFile f;
    std::atomic<std::uint32_t> logged{ 0 };
};
struct ScriptTable { std::vector<std::unique_ptr<ScriptRep>> reps; };

using ScriptLoadFn = void (*)(void* store, std::uint32_t index, void* info);
std::atomic<bool> s_active{ false };
std::atomic<const ScriptTable*> s_table{ nullptr };
ScriptEngine s_eng;
GateFn s_gate = nullptr;
ScriptLoadFn s_orig = nullptr;
hook::InlineHook* s_hook = nullptr;   // never deleted once enabled
SRWLOCK s_ctl = SRWLOCK_INIT;
std::atomic<std::uint32_t> s_loads{ 0 }, s_replaced{ 0 }, s_kept{ 0 }, s_faults{ 0 };
constexpr std::uint32_t kRequestLogLines = 4096;   // every Load up to here, then powers of two

void decide_script(const std::uint8_t* store, std::uint32_t index, const std::uint8_t* info) noexcept {
    const std::uint32_t seen = s_loads.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::uint32_t local = index & bc::kLocalMask;
    const std::uint8_t* map = info ? reinterpret_cast<const std::uint8_t*>(rd64(info + bc::kLoadInfoMap)) : nullptr;
    Chunk ch[bc::kMapMaxChunks];
    unsigned nch = 0;
    char why[240] = {};
    std::uint64_t bytes = 0;
    const bool mapped = map && map_virtual(map, ch, nch, why, sizeof why);
    for (unsigned i = 0; mapped && i < nch; ++i) bytes += ch[i].size;
    const std::uint32_t hash = mapped ? script_map_hash(map) : 0;
    const ScriptTable* t = s_table.load(std::memory_order_acquire);
    ScriptRep* r = nullptr;
    if (t && local != bc::kLocalMask)
        for (const auto& x : t->reps)
            if (slot_of32(store, x->hash) == local) { r = x.get(); break; }
    char source[300] = "archive";
    if (r) {
        ScriptFit fit;
        if (!s_gate || !s_gate()) {
            s_kept.fetch_add(1);
            say(source, sizeof source, "archive: replacement '%s' not used, single-player guard closed", r->label);
        } else if (!mapped) {
            s_kept.fetch_add(1);
            say(source, sizeof source, "archive: replacement '%s' not used: %s", r->label, map ? why : "no resource map");
        } else if (!script_fits(map, r->f, r->hash, fit, why, sizeof why)) {
            s_kept.fetch_add(1);
            say(source, sizeof source, "archive: replacement '%s' not used: %s", r->label, why);
        } else {
            script_apply(map, r->f);
            s_replaced.fetch_add(1);
            say(source, sizeof source, "REPLACED by '%s' (%llu of %llu bytes, %u link(s) of the original's %u)", r->label,
                static_cast<unsigned long long>(r->f.vsize), static_cast<unsigned long long>(fit.bytes), r->f.nlinks, fit.original_links);
        }
        r->logged.fetch_add(1);
    } else if (map && !mapped) {
        say(source, sizeof source, "archive (map not a program map: %s)", why);
    }
    if (r || seen <= kRequestLogLines || (seen & (seen - 1)) == 0)
        ALOG(info, "request %u: ScriptStore Load name32 0x%08X slot 0x%X, %u chunk(s), %llu bytes, thread %lu: %s", seen, hash, local, nch,
             static_cast<unsigned long long>(bytes), GetCurrentThreadId(), source);
}

void decide_script_seh(const std::uint8_t* store, std::uint32_t index, const std::uint8_t* info) noexcept {
    __try {
        decide_script(store, index, info);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s_active.store(false);
        if (s_faults.fetch_add(1) == 0)
            log::write(log::Level::error, "assets", "exception 0x%08lX in the ScriptStore Load detour; script replacement off (pass-through)",
                       GetExceptionCode());
    }
}

void detour_script_load(void* store, std::uint32_t index, void* info) {
    if (s_active.load(std::memory_order_acquire) && static_cast<const std::uint8_t*>(store) == s_eng.store)
        decide_script_seh(static_cast<const std::uint8_t*>(store), index, static_cast<const std::uint8_t*>(info));
    s_orig(store, index, info);   // the game's Load on its own map (now holding the mod's pages if replaced)
}

bool probe_slot_seh(const std::uint8_t* store, std::uint32_t key, std::uint32_t& slot, std::uint64_t& obj) noexcept {
    __try {
        slot = slot_of32(store, key);
        obj = slot == bc::kLocalMask ? 0 : slot_object(store, slot);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

std::uint32_t name32(const char* s, std::size_t n) noexcept {
    std::uint32_t h = 0;
    for (std::size_t i = 0; i < n; ++i) {
        h += norm(static_cast<std::uint8_t>(s[i]));
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

bool name32_of_file(const char* filename, bool need_name, std::uint32_t& out, char* why, std::size_t cap) noexcept {
    static constexpr char kExt[] = ".#script";
    constexpr std::size_t ext = sizeof kExt - 1;
    if (!filename) { say(why, cap, "no name"); return false; }
    const std::size_t n = std::strlen(filename);
    if (n <= ext || _stricmp(filename + n - ext, kExt) != 0) { say(why, cap, "not a .#script file"); return false; }
    const std::size_t stem = n - ext;
    if (stem >= 2 && filename[0] == '0' && filename[1] == 'x') {
        if (need_name) { say(why, cap, "a new program needs a real name, not a 0x name32"); return false; }
        if (stem != 10) { say(why, cap, "a stem starting with 0x must be 0x + 8 hex digits"); return false; }
        std::uint32_t v = 0;
        for (std::size_t i = 2; i < 10; ++i) {
            const char c = filename[i];
            const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d < 0) { say(why, cap, "'0x' name with a non-hex digit"); return false; }
            v = (v << 4) | static_cast<std::uint32_t>(d);
        }
        out = v;
        return true;
    }
    if (stem == 0 || stem > 96) { say(why, cap, "stem of %zu characters (1..96)", stem); return false; }
    for (std::size_t i = 0; i < stem; ++i) {
        const char c = filename[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) {
            say(why, cap, "character '%c' in the stem (lower-case letters, digits, '_', '.', '-')", c);
            return false;
        }
    }
    if (std::memchr(filename, '.', stem)) { say(why, cap, "a '.' in the stem (the game cuts the name at the last '.')"); return false; }
    out = name32(filename, stem);
    return true;
}

bool parse_script(const std::uint8_t* p, std::size_t n, ScriptFile& f, char* why, std::size_t cap) noexcept {
    f = ScriptFile{};
    if (!p || n < 16 + bc::kProgHeader || rd32(p) != 0x38435352u) { say(why, cap, "not an RSC8 file"); return false; }
    if (p[4] != bc::kScriptResVersion || p[5] != 0x1f) {
        say(why, cap, "RSC8 version bytes %02x %02x, want 31 1f (script program, stored)", p[4], p[5]);
        return false;
    }
    const std::uint32_t vf = rd32(p + 8), pf = rd32(p + 12);
    if ((vf & 0xf) != bc::kScriptVirtNibble || pf != bc::kScriptPhysNibble) {
        say(why, cap, "flags 0x%08x 0x%08x, want virtual size|3 and physical 0|1", vf, pf);
        return false;
    }
    const std::uint64_t vs = vf & 0x7ffffff0u;
    if (16 + vs != n) { say(why, cap, "length %zu != 16 + virtual %llu", n, static_cast<unsigned long long>(vs)); return false; }
    const std::uint8_t* s = p + 16;
    f.seg = s;
    f.vsize = vs;
    if (vs <= bc::kPage || vs % bc::kPage == 0) { f.pages = 1; f.page_size[0] = vs; }
    else { f.pages = 2; f.page_size[0] = vs / bc::kPage * bc::kPage; f.page_size[1] = vs % bc::kPage; }
    if (rd16(s + bc::kProgFormat) != bc::kProgFormatValue) { say(why, cap, "header format 0x%x, want 0x6f", rd16(s + bc::kProgFormat)); return false; }
    f.hash = rd32(s + bc::kProgNameHash);
    if ((ror32(rd32(s + bc::kProgNativeKey), 12) ^ f.hash) != bc::kNativeKeyDelta) {
        say(why, cap, "+0x24 does not satisfy ror32(+0x24,12) ^ hash = 0x01d109b0 (the native base would be wrong)");
        return false;
    }
    auto off_of = [&](std::uint64_t ptr) -> std::uint64_t { return ptr - bc::kVirtualBase; };
    auto inside = [&](std::uint64_t ptr, std::uint64_t len) -> bool {
        return ptr >= bc::kVirtualBase && off_of(ptr) < vs && len <= vs - off_of(ptr);
    };
    auto one_page = [&](std::uint64_t ptr, std::uint64_t len) -> bool {
        if (len == 0) return true;
        const std::uint64_t a = off_of(ptr), b = a + len - 1;
        return (a < f.page_size[0]) == (b < f.page_size[0]);
    };
    for (std::uint32_t o : bc::kProgPtrs) {
        const std::uint64_t v = rd64(s + o);
        if (v && !inside(v, 1)) { say(why, cap, "header +0x%x = 0x%llx outside the segment", o, static_cast<unsigned long long>(v)); return false; }
    }
    if (rd64(s + bc::kProgRef108)) { say(why, cap, "+0x108 is set (format not modelled)"); return false; }
    const std::uint32_t nrec = rd32(s + bc::kProgRecordCount), n40 = rd32(s + bc::kProgArr40Count), nnat = rd32(s + bc::kProgNativeCount);
    const std::uint32_t nent = rd32(s + bc::kProgEntryCount), nlink = rd32(s + bc::kProgLinkCount);
    if (nrec > 0x10000 || n40 > 0x100000 || nnat > 0x10000 || nent > 0x10000) { say(why, cap, "implausible counts"); return false; }
    if (nlink == 0 || nlink > bc::kMaxLinks) { say(why, cap, "%u link records (1..%u)", nlink, bc::kMaxLinks); return false; }
    // need: a declared length without a pointer is refused (the code reads these through the pointer); the data block
    // and the two per-native tables are only checked when present
    struct Span { std::uint32_t ptr; std::uint64_t len; const char* what; bool need; };
    const Span spans[] = {
        { bc::kProgPageMap, 0x10ull + 8ull * f.pages, "page map", true },
        { bc::kProgCode, rd32(s + bc::kProgCodeLen), "code", true },
        { bc::kProgData, rd32(s + bc::kProgDataLen), "data", false },
        { bc::kProgEntries, 12ull * nent, "entries", true },
        { bc::kProgLinks, static_cast<std::uint64_t>(bc::kLinkSize) * nlink, "links", true },
        { bc::kProgRecords, static_cast<std::uint64_t>(bc::kRecordSize) * nrec, "records", true },
        { bc::kProgArr40, 16ull * n40, "+0x40 array", true },
        { 0xb0, 4ull * nnat, "+0xb0 table", false },
        { 0xa8, 8ull * nnat, "+0xa8 table", false },
    };
    for (const Span& sp : spans) {
        const std::uint64_t v = rd64(s + sp.ptr);
        if (!v) {
            if (sp.len && sp.need) { say(why, cap, "%s: %llu bytes declared, no pointer", sp.what, static_cast<unsigned long long>(sp.len)); return false; }
            continue;
        }
        if (!inside(v, sp.len) || !one_page(v, sp.len)) { say(why, cap, "%s outside the segment or across the page boundary", sp.what); return false; }
    }
    const std::uint64_t pm = rd64(s + bc::kProgPageMap);
    if (!pm || s[off_of(pm) + 8] != f.pages) { say(why, cap, "page map count is not %u (the page split of %llu bytes)", f.pages, static_cast<unsigned long long>(vs)); return false; }
    if (nrec) {
        const std::uint8_t* rec = s + off_of(rd64(s + bc::kProgRecords));
        for (std::uint32_t i = 0; i < nrec; ++i)
            for (std::uint32_t o : bc::kRecordPtrs) {
                const std::uint64_t v = rd64(rec + static_cast<std::uint64_t>(i) * bc::kRecordSize + o);
                if (v && !inside(v, 1)) { say(why, cap, "record %u +0x%x outside the segment", i, o); return false; }
            }
    }
    if (n40) {
        const std::uint8_t* a = s + off_of(rd64(s + bc::kProgArr40));
        for (std::uint32_t i = 0; i < n40; ++i) {
            const std::uint64_t v = rd64(a + 16ull * i);
            if (v && !inside(v, 1)) { say(why, cap, "+0x40 element %u outside the segment", i); return false; }
        }
    }
    const std::uint8_t* links = s + off_of(rd64(s + bc::kProgLinks));
    for (std::uint32_t i = 1; i < nlink; ++i) f.links[f.nlinks++] = rd32(links + static_cast<std::uint64_t>(i) * bc::kLinkSize + bc::kLinkHash);
    f.natives = nnat;
    return true;
}

std::uint32_t script_map_hash(const std::uint8_t* map) noexcept {
    Chunk ch[bc::kMapMaxChunks];
    unsigned n = 0;
    if (!map_virtual(map, ch, n, nullptr, 0)) return 0;
    const std::uint8_t* h = resolve(ch, n, bc::kVirtualBase, bc::kProgHeader);
    return h && rd16(h + bc::kProgFormat) == bc::kProgFormatValue ? rd32(h + bc::kProgNameHash) : 0;
}

bool script_fits(const std::uint8_t* map, const ScriptFile& f, std::uint32_t want_hash, ScriptFit& fit, char* why, std::size_t cap) noexcept {
    fit = ScriptFit{};
    Chunk ch[bc::kMapMaxChunks];
    unsigned n = 0;
    if (!map_virtual(map, ch, n, why, cap)) return false;
    for (unsigned i = 0; i < n; ++i) fit.bytes += ch[i].size;
    fit.chunks = n;
    if (n != f.pages) { say(why, cap, "the game program has %u page(s), the replacement %u (rebuild with g6script fit)", n, f.pages); return false; }
    for (unsigned i = 0; i < n; ++i)
        if (f.page_size[i] > ch[i].size || (i == 0 && n == 2 && f.page_size[0] != ch[0].size)) {
            say(why, cap, "page %u: replacement 0x%llx bytes, game 0x%llx (rebuild with g6script fit)", i,
                static_cast<unsigned long long>(f.page_size[i]), static_cast<unsigned long long>(ch[i].size));
            return false;
        }
    const std::uint8_t* h = resolve(ch, n, bc::kVirtualBase, bc::kProgHeader);
    if (!h || rd16(h + bc::kProgFormat) != bc::kProgFormatValue) { say(why, cap, "the game's resource is not an unplaced 0x6f program"); return false; }
    fit.original_hash = rd32(h + bc::kProgNameHash);
    if (fit.original_hash != want_hash) { say(why, cap, "the game program is 0x%08X, not 0x%08X", fit.original_hash, want_hash); return false; }
    const std::uint32_t nl = rd32(h + bc::kProgLinkCount);
    if (nl == 0 || nl > bc::kMaxLinks) { say(why, cap, "the game program has %u link records", nl); return false; }
    const std::uint8_t* L = resolve(ch, n, rd64(h + bc::kProgLinks), static_cast<std::uint64_t>(nl) * bc::kLinkSize);
    if (!L) { say(why, cap, "the game program's link table is outside its chunks"); return false; }
    fit.original_links = nl - 1;
    for (unsigned i = 0; i < f.nlinks; ++i) {
        bool found = false;
        for (std::uint32_t k = 1; k < nl && !found; ++k) found = rd32(L + static_cast<std::uint64_t>(k) * bc::kLinkSize + bc::kLinkHash) == f.links[i];
        if (!found) { say(why, cap, "link to 0x%08X is not a dependency of the game program (it may not be resident)", f.links[i]); return false; }
    }
    return true;
}

void script_apply(const std::uint8_t* map, const ScriptFile& f) noexcept {
    Chunk ch[bc::kMapMaxChunks];
    unsigned n = 0;
    if (!map_virtual(map, ch, n, nullptr, 0)) return;
    for (unsigned i = 0; i < n; ++i) {
        const std::uint64_t off = ch[i].src - bc::kVirtualBase;
        const std::uint64_t have = off < f.vsize ? std::min<std::uint64_t>(f.vsize - off, ch[i].size) : 0;
        auto* dst = reinterpret_cast<std::uint8_t*>(ch[i].dest);
        if (have) std::memcpy(dst, f.seg + off, static_cast<std::size_t>(have));
        if (have < ch[i].size) std::memset(dst + have, 0, static_cast<std::size_t>(ch[i].size - have));
    }
}

std::uint32_t slot_of32(const std::uint8_t* store, std::uint32_t key) noexcept {
    const std::uint8_t* nodes = reinterpret_cast<const std::uint8_t*>(rd64(store + bc::kStoreMapNodes));
    const std::uint8_t* heads = reinterpret_cast<const std::uint8_t*>(rd64(store + bc::kStoreMapHeads));
    const std::uint32_t buckets = rd32(store + bc::kStoreMapBuckets);
    if (!nodes || !heads || !buckets) return bc::kLocalMask;
    std::uint32_t i = rd32(heads + 4ull * (key % buckets));
    for (unsigned steps = 0; i != bc::kNoNode && steps < 1u << 20; ++steps) {
        const std::uint8_t* node = nodes + static_cast<std::uint64_t>(i) * bc::kNode32Size;
        if (rd32(node) == key) {
            const std::uint32_t slot = rd32(node + bc::kNode32Slot);
            return slot == bc::kNoNode ? bc::kLocalMask : (slot & bc::kLocalMask);
        }
        i = rd32(node + bc::kNode32Next);
    }
    return bc::kLocalMask;
}

std::uint64_t slot_object(const std::uint8_t* store, std::uint32_t slot) noexcept {
    const std::uint8_t* bits = reinterpret_cast<const std::uint8_t*>(rd64(store + bc::kStoreSlotBits));
    const std::uint8_t* slots = reinterpret_cast<const std::uint8_t*>(rd64(store + bc::kStoreSlots));
    const std::uint32_t size = rd32(store + bc::kStoreSlotSize);
    if (!bits || !slots || !size || slot >= bc::kLocalMask) return 0;
    if (!((bits[slot >> 3] >> (slot & 7)) & 1)) return 0;
    return rd64(slots + static_cast<std::uint64_t>(slot) * size);
}

bool derive_scripts(const ScriptAnchors& a, const std::uint8_t* base, std::size_t size, const std::uint8_t* lo, const std::uint8_t* hi,
                    bool live, ScriptEngine& e) noexcept {
    e = ScriptEngine{};
    // script.store.load has no signature of its own (anchors/parts/script-store.json): without it, Load is slot 3 of
    // the ScriptStore vtable, then the same whole-body pin decides.
    const std::uint8_t* load = a.load;
    if (!load && a.vtable && identity::readable_range(a.vtable, 8 * (bc::kVtLoad + 1)))
        load = image_ptr(base, size, rd64(a.vtable + 8 * bc::kVtLoad));
    const char* missing = !a.vtable ? "script.store.vtable" : !load ? "script.store.load (vtable slot 3)" : !a.store ? "streaming.store.script"
                        : !a.find_slot ? "script.store.find_slot" : !a.resource_ctor ? "resource.ctor"
                        : !a.place ? "script.program.place" : nullptr;
    if (missing) { say(e.why, sizeof e.why, "anchor %s not resolved exactly once", missing); return false; }
    if (!in_range(load, sizeof bc::kScriptLoadPin, lo, hi) || !in_range(a.find_slot, sizeof bc::kScriptFindSlotBody, lo, hi)) {
        say(e.why, sizeof e.why, "ScriptStore Load or FindSlot outside the executable range");
        return false;
    }
    if (std::memcmp(load, bc::kScriptLoadPin, sizeof bc::kScriptLoadPin) != 0) { say(e.why, sizeof e.why, "ScriptStore Load bytes differ"); return false; }
    if (call_target(load + bc::kScriptLoadCallResCtor) != a.resource_ctor || call_target(load + bc::kScriptLoadCallPlace) != a.place) {
        say(e.why, sizeof e.why, "ScriptStore Load does not call resource.ctor / script.program.place where pinned");
        return false;
    }
    if (std::memcmp(a.find_slot, bc::kScriptFindSlotBody, sizeof bc::kScriptFindSlotBody) != 0) {
        say(e.why, sizeof e.why, "FindSlot (u32 keys) bytes differ");
        return false;
    }
    if (!identity::readable_range(a.vtable, 8 * (bc::kVtLoad + 1)) ||
        image_ptr(base, size, rd64(a.vtable + 8 * bc::kVtFindSlot)) != a.find_slot ||
        image_ptr(base, size, rd64(a.vtable + 8 * bc::kVtLoad)) != load) {
        say(e.why, sizeof e.why, "ScriptStore vtable slots %u/%u are not FindSlot/Load", bc::kVtFindSlot, bc::kVtLoad);
        return false;
    }
    if (!identity::readable_range(a.store, bc::kStoreSlotBits + 8)) { say(e.why, sizeof e.why, "ScriptStore object unreadable"); return false; }
    if (live && image_ptr(base, size, rd64(a.store)) != a.vtable) {
        say(e.why, sizeof e.why, "the ScriptStore object does not hold its vtable yet");
        return false;
    }
    e.load = const_cast<std::uint8_t*>(load);
    e.store = a.store;
    e.ok = true;
    const char* addnote = "add-new: anchors missing";
    if (a.register_by_path && a.rawstreamer && in_range(a.register_by_path, sizeof bc::kRegisterHead + 7, lo, hi)) {
        const std::uint8_t* R = a.register_by_path;
        const std::uint8_t* mov = R + bc::kRegisterRawMov;
        if (std::memcmp(R, bc::kRegisterHead, sizeof bc::kRegisterHead) != 0 || mov[0] != 0x48 || mov[1] != 0x8B || mov[2] != 0x1D)
            addnote = "add-new: register_file_by_path bytes differ";
        else if (mov + 7 + rd32s(mov + 3) != a.rawstreamer)
            addnote = "add-new: register_file_by_path does not read fs.rawstreamer.instance";
        else {
            e.register_by_path = const_cast<std::uint8_t*>(R);
            e.rawstreamer = reinterpret_cast<const void* const*>(a.rawstreamer);
            addnote = "add-new path pinned";
        }
    }
    say(e.why, sizeof e.why, "ScriptStore Load rva 0x%llx, store rva 0x%llx, FindSlot (u32 keys) pinned%s; %s", static_cast<long long>(load - base),
        static_cast<long long>(a.store - base), live ? ", store constructed" : "", addnote);
    return true;
}

Start start_scripts(const ScriptEngine& e, const std::vector<std::wstring>& folders, GateFn gate, char* report, std::size_t cap) noexcept {
    AcquireSRWLockExclusive(&s_ctl);
    Start res = Start::failed;
    std::unique_ptr<ScriptTable> t;
    hook::InlineHook* h = nullptr;
    try {
        if (s_active.load() || (s_hook && s_hook->enabled())) { say(report, cap, "refused: already active"); res = Start::refused; goto done; }
        if (!e.ok || !e.load || !e.store) { say(report, cap, "refused: engine not established (%s)", e.why[0] ? e.why : "no derive"); res = Start::refused; goto done; }
        if (!gate) { say(report, cap, "refused: no single-player gate"); res = Start::refused; goto done; }
        {
            std::vector<Found> files;
            for (const std::wstring& f : folders) list_files(f + L"\\replace\\script", L"*.#script", files);
            t = std::make_unique<ScriptTable>();
            std::size_t total = 0;
            std::uint32_t skipped = 0;
            for (const Found& f : files) {
                char why[240] = {};
                std::uint32_t h32 = 0;
                if (!name32_of_file(f.name.c_str(), false, h32, why, sizeof why)) { ALOG(warn, "'%ls' skipped: %s", f.full.c_str(), why); ++skipped; continue; }
                if (std::any_of(t->reps.begin(), t->reps.end(), [&](const auto& x) { return x->hash == h32; })) {
                    ALOG(warn, "'%ls' skipped: program 0x%08X is already replaced by an earlier file", f.full.c_str(), h32);
                    ++skipped;
                    continue;
                }
                auto r = std::make_unique<ScriptRep>();
                std::size_t n = 0;
                if (!read_file(f.full, r->buf, n, why, sizeof why)) { ALOG(warn, "'%ls' skipped: %s", f.full.c_str(), why); ++skipped; continue; }
                if (total + n > kMaxTotalBytes) { ALOG(warn, "'%ls' skipped: more than %zu bytes in all", f.full.c_str(), kMaxTotalBytes); ++skipped; continue; }
                if (!parse_script(r->buf.get(), n, r->f, why, sizeof why)) { ALOG(warn, "'%ls' skipped: invalid program file: %s", f.full.c_str(), why); ++skipped; continue; }
                if (r->f.hash != h32) {
                    ALOG(warn, "'%ls' skipped: the file's header names program 0x%08X, the file name 0x%08X", f.full.c_str(), r->f.hash, h32);
                    ++skipped;
                    continue;
                }
                r->hash = h32;
                std::snprintf(r->label, sizeof r->label, "%s", f.name.c_str());
                std::uint32_t slot = bc::kLocalMask;
                std::uint64_t obj = 0;
                if (!probe_slot_seh(e.store, h32, slot, obj)) ALOG(warn, "'%s': reading the ScriptStore map faulted", r->label);
                else if (slot == bc::kLocalMask)
                    ALOG(warn, "'%s': the ScriptStore has no program 0x%08X: nothing to replace (a new program goes to add\\script)", r->label, h32);
                else if (obj)
                    ALOG(warn, "'%s': program 0x%08X (slot 0x%X) is resident now; the replacement applies the next time the game loads it",
                         r->label, h32, slot);
                ALOG(info, "'%ls' -> ScriptStore name32 0x%08X: %llu bytes, %u page(s), %u link(s), %u native table entries", f.full.c_str(), h32,
                     static_cast<unsigned long long>(r->f.vsize), r->f.pages, r->f.nlinks, r->f.natives);
                total += n;
                t->reps.push_back(std::move(r));
            }
            char err[256] = {};
            h = new hook::InlineHook();
            hook::Options opt;
            if (!h->create(e.load, reinterpret_cast<void*>(&detour_script_load), opt, err, sizeof err)) {
                say(report, cap, "failed: ScriptStore Load hook create: %s; nothing written", err);
                goto done;
            }
            s_eng = e;
            s_gate = gate;
            s_orig = reinterpret_cast<ScriptLoadFn>(h->original());
            s_loads = 0; s_replaced = 0; s_kept = 0; s_faults = 0;
            const std::size_t nrep = t->reps.size();
            ScriptTable* raw = t.release();
            s_table.store(raw, std::memory_order_release);
            s_active.store(true, std::memory_order_release);
            if (!h->enable(err, sizeof err)) {
                s_active.store(false);
                s_table.store(nullptr);
                if (std::memcmp(e.load, h->saved_bytes(), h->patch_len()) != 0) {
                    say(report, cap, "failed: ScriptStore Load hook not installed: %s; target bytes changed, trampoline and table kept", err);
                    h = nullptr;   // raw stays allocated on purpose
                } else {
                    t.reset(raw);
                    say(report, cap, "failed: ScriptStore Load hook not installed: %s; nothing written", err);
                }
                goto done;
            }
            s_hook = h;
            h = nullptr;
            say(report, cap, "active: %zu replacement program(s), %u file(s) skipped, %zu bytes%s; ScriptStore Load hook at %p", nrep, skipped, total,
                nrep ? "" : " (request log only)", e.load);
            res = Start::active;
        }
    } catch (...) {
        say(report, cap, "failed: out of memory while loading the programs");
        res = Start::failed;
    }
done:
    if (res != Start::active && h) { h->release_unsafe(); delete h; }
    ReleaseSRWLockExclusive(&s_ctl);
    return res;
}

void stop_scripts(const char* why) noexcept {
    AcquireSRWLockExclusive(&s_ctl);
    const bool was = s_active.exchange(false, std::memory_order_acq_rel);
    if (was)
        ALOG(info, "scripts stopping (%s): %u ScriptStore Load call(s) seen, %u replaced, %u kept, %u fault(s)", why, s_loads.load(),
             s_replaced.load(), s_kept.load(), s_faults.load());
    char err[256] = {};
    if (s_hook && s_hook->enabled()) {
        if (s_hook->disable(err, sizeof err)) ALOG(info, "ScriptStore Load hook removed (%s); trampoline kept", why);
        else ALOG(error, "ScriptStore Load hook removal failed (%s): %s; it stays as a pass-through", why, err);
    }
    ReleaseSRWLockExclusive(&s_ctl);
}

bool scripts_active() noexcept { return s_active.load(); }

ScriptStats script_stats() noexcept {
    ScriptStats s;
    if (const ScriptTable* t = s_table.load()) s.files = static_cast<std::uint32_t>(t->reps.size());
    s.loads = s_loads.load(); s.replaced = s_replaced.load(); s.kept = s_kept.load(); s.faults = s_faults.load();
    return s;
}

unsigned register_new_scripts(const ScriptEngine& e, const std::vector<std::wstring>& folders, const char* path_map, char* report,
                              std::size_t cap) noexcept {
    if (!e.ok || !e.register_by_path || !e.rawstreamer) { say(report, cap, "refused: add-new path not established (%s)", e.why); return 0; }
    if (!path_map || !path_map[0]) {
        say(report, cap, "refused: [vfs] path_map is empty; the game-side path of a mods file is not known (G-008)");
        return 0;
    }
    if (!*e.rawstreamer) { say(report, cap, "refused: the RawStreamer does not exist yet"); return 0; }
    unsigned done = 0, skipped = 0;
    try {
        std::vector<Found> files;
        for (const std::wstring& f : folders) list_files(f + L"\\add\\script", L"*.#script", files);
        for (const Found& f : files) {
            char why[240] = {};
            std::uint32_t h32 = 0;
            if (!name32_of_file(f.name.c_str(), true, h32, why, sizeof why)) { ALOG(warn, "'%ls' skipped: %s", f.full.c_str(), why); ++skipped; continue; }
            std::unique_ptr<std::uint8_t[]> buf;
            std::size_t n = 0;
            ScriptFile sf;
            if (!read_file(f.full, buf, n, why, sizeof why) || !parse_script(buf.get(), n, sf, why, sizeof why)) {
                ALOG(warn, "'%ls' skipped: %s", f.full.c_str(), why);
                ++skipped;
                continue;
            }
            if (sf.hash != h32) { ALOG(warn, "'%ls' skipped: header names 0x%08X, the file name 0x%08X", f.full.c_str(), sf.hash, h32); ++skipped; continue; }
            if (sf.nlinks) {
                ALOG(warn, "'%ls' skipped: it links %u other program(s); a loose registration has no dependency list, so links would stay "
                     "unresolved", f.full.c_str(), sf.nlinks);
                ++skipped;
                continue;
            }
            std::uint32_t slot = bc::kLocalMask;
            std::uint64_t obj = 0;
            if (!probe_slot_seh(e.store, h32, slot, obj)) { ALOG(error, "'%ls': reading the ScriptStore map faulted; add-new stops", f.full.c_str()); break; }
            if (slot != bc::kLocalMask) {
                ALOG(warn, "'%ls' skipped: the ScriptStore already holds 0x%08X (a second registration traps in RegisterFile); use replace\\script",
                     f.full.c_str(), h32);
                ++skipped;
                continue;
            }
            char host[MAX_PATH * 2], game[MAX_PATH * 2];
            const char* mwhy = nullptr;
            if (WideCharToMultiByte(CP_UTF8, 0, f.full.c_str(), -1, host, sizeof host, nullptr, nullptr) <= 0 ||
                !vfs::map_path(host, path_map, game, sizeof game, &mwhy)) {
                ALOG(warn, "'%ls' skipped: no game-side path (%s)", f.full.c_str(), mwhy ? mwhy : "conversion");
                ++skipped;
                continue;
            }
            for (char* c = game; *c; ++c) if (*c == '\\') *c = '/';   // the RawStreamer's name32 cuts the folder at the last '/' (0x1409ed4d0)
            std::uint32_t idx = bc::kStrIndexInvalid;
            if (!call_register_seh(e.register_by_path, game, idx)) { ALOG(error, "'%s': register_file_by_path faulted; add-new stops", game); break; }
            if ((idx & bc::kStrIndexInvalid) == bc::kStrIndexInvalid) {
                ALOG(warn, "'%s': the game did not register it (streaming index invalid): file not found on that path, not an RSC8 "
                     "#script, or the extension did not map to the ScriptStore", game);
                ++skipped;
                continue;
            }
            if (!probe_slot_seh(e.store, h32, slot, obj) || slot == bc::kLocalMask) {
                ALOG(warn, "'%s': registered (streaming index 0x%X) but the ScriptStore has no slot for 0x%08X: the game hashed another name "
                     "or put it in another store", game, idx, h32);
                ++skipped;
                continue;
            }
            ALOG(info, "'%s' registered: name32 0x%08X, slot 0x%X, streaming index 0x%X; request it (script request native) and start it "
                 "with START_NEW_SCRIPT_WITH_NAME_HASH", game, h32, slot, idx);
            ++done;
        }
    } catch (...) {
        say(report, cap, "failed: out of memory");
        return done;
    }
    say(report, cap, "%u new program(s) registered, %u skipped", done, skipped);
    return done;
}

} // namespace g6rt::assets
