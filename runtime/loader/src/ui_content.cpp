#include "ui_content.hpp"

#include "build_consts.hpp"
#include "hook.hpp"
#include "identity.hpp"
#include "log.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace g6rt::ui_content {
namespace bc = g6rt::build;

namespace {

#define UCLOG(lvl, ...) ::g6rt::log::write(::g6rt::log::Level::lvl, "ui_content", __VA_ARGS__)

void say(char* buf, std::size_t cap, const char* fmt, ...) noexcept {
    if (!buf || !cap) return;
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
}

std::uint16_t rd16(const std::uint8_t* p) noexcept { std::uint16_t v; std::memcpy(&v, p, 2); return v; }
std::uint32_t rd32u(const std::uint8_t* p) noexcept { std::uint32_t v; std::memcpy(&v, p, 4); return v; }
std::int32_t rd32s(const std::uint8_t* p) noexcept { std::int32_t v; std::memcpy(&v, p, 4); return v; }
std::uint64_t rd64(const std::uint8_t* p) noexcept { std::uint64_t v; std::memcpy(&v, p, 8); return v; }

constexpr std::uint8_t kMagic[4] = { 'R', 'B', 'F', '0' };
constexpr std::uint8_t kTokVersion = 0xFB, kTokBytes = 0xFD, kTokClose = 0xFF;
constexpr std::uint8_t kElement = 0x00, kInt = 0x10, kTrue = 0x20, kFalse = 0x30, kFloat = 0x40, kVec3 = 0x50, kString = 0x60;
constexpr unsigned kMaxDescriptors = kTokVersion;   // indexes 0xfb.. are tokens

bool in_range(const std::uint8_t* p, std::size_t n, const std::uint8_t* lo, const std::uint8_t* hi) noexcept {
    return p && lo && hi && p >= lo && p <= hi && static_cast<std::size_t>(hi - p) >= n;
}

const std::uint8_t* call_target(const std::uint8_t* at) noexcept {   // E8 rel32 at `at`
    return at + 5 + rd32s(at + 1);
}

// A pointer stored in the image: live (relocated) or, in the offline file image, a preferred-base VA.
const std::uint8_t* image_ptr(const std::uint8_t* base, std::size_t size, std::uint64_t v) noexcept {
    const auto b = reinterpret_cast<std::uint64_t>(base);
    if (v >= b && v - b < size) return reinterpret_cast<const std::uint8_t*>(v);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const std::uint64_t ib = nt->OptionalHeader.ImageBase;
    if (v >= ib && v - ib < size) return base + (v - ib);
    return nullptr;
}

// ---------------------------------------------------------------- published state
struct Override {
    std::uint32_t name32 = 0;
    std::uint32_t size = 0;
    const std::uint8_t* data = nullptr;
    char root[kMaxRootName] = {};
    char rel[kMaxRelPath + 16] = {};
    std::atomic<std::uint32_t> logged{ 0 };   // bit per log-once reason
    std::atomic<std::uint32_t> uses{ 0 };
};
struct Table {
    std::uint32_t n = 0;
    Override* items = nullptr;
};

enum LogBit : std::uint32_t {
    kLogUsed = 1, kLogGuard = 2, kLogResource = 4, kLogMap = 8, kLogNotRbf = 16, kLogRoot = 32,
};

using LoadFn = std::uint64_t (*)(void* store, std::uint32_t index, void* info);

std::atomic<bool> g_active{ false };
std::atomic<const Table*> g_table{ nullptr };
Engine g_eng;                     // written before publish, read only after g_active (acquire)
GateFn g_gate = nullptr;
LoadFn g_orig = nullptr;
hook::InlineHook* g_hook = nullptr;   // never deleted once enabled: the trampoline must stay reachable
SRWLOCK g_ctl = SRWLOCK_INIT;     // start/stop
std::atomic<std::uint32_t> g_subs{ 0 }, g_falls{ 0 }, g_calls{ 0 }, g_faults{ 0 };

// name32 -> local slot through the store's own map, the way FindSlot (vtable slot 2) walks it. No lock, as there
// FindSlot takes none. Returns kLocalIndexMask when absent.
std::uint32_t slot_of(const std::uint8_t* store, std::uint32_t name32) noexcept {
    const std::uint8_t* nodes = reinterpret_cast<const std::uint8_t*>(rd64(store + bc::kStoreMapNodes));
    const std::uint8_t* heads = reinterpret_cast<const std::uint8_t*>(rd64(store + bc::kStoreMapHeads));
    const std::uint32_t buckets = rd32u(store + bc::kStoreMapBuckets);
    if (!nodes || !heads || !buckets) return bc::kLocalIndexMask;
    std::uint32_t i = rd32u(heads + 4ull * (name32 % buckets));
    for (unsigned steps = 0; i != bc::kMapNoNode && steps < 65536; ++steps) {
        const std::uint8_t* node = nodes + static_cast<std::uint64_t>(i) * bc::kMapNodeSize;
        if (rd32u(node) == name32) {
            const std::uint32_t slot = rd32u(node + bc::kMapNodeSlot);
            return slot == bc::kMapNoNode ? bc::kLocalIndexMask : (slot & bc::kLocalIndexMask);
        }
        i = rd32u(node + bc::kMapNodeNext);
    }
    return bc::kLocalIndexMask;
}

void note(Override* o, std::uint32_t bit, log::Level lvl, const char* fmt, ...) noexcept {
    if (o->logged.fetch_or(bit) & bit) return;
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    log::write(lvl, "ui_content", "'%s' (name32 0x%08X): %s", o->rel, o->name32, line);
}

// Decides whether this Load call gets the replacement; on yes fills `map` and `li` (caller's stack buffers).
// Reads game memory: called only under SEH (decide_seh).
bool decide(const std::uint8_t* store, std::uint32_t index, const std::uint8_t* info, std::uint8_t* map, std::uint8_t* li) noexcept {
    const Table* t = g_table.load(std::memory_order_acquire);
    if (!t || !t->n || !info) return false;
    const std::uint32_t seen = g_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if ((seen & (seen - 1)) == 0)   // 1, 2, 4, 8, ...: proof that Load is reached, with a bounded number of lines
        UCLOG(info, "%u MetaDataStore Load call(s) seen while active (thread %lu): %u replaced, %u kept the original",
              seen, GetCurrentThreadId(), g_subs.load(), g_falls.load());
    const std::uint32_t local = index & bc::kLocalIndexMask;
    if (local == bc::kLocalIndexMask) return false;
    Override* o = nullptr;
    for (std::uint32_t i = 0; i < t->n; ++i)
        if (slot_of(store, t->items[i].name32) == local) { o = &t->items[i]; break; }
    if (!o) return false;
    if (!g_gate || !g_gate()) {
        g_falls.fetch_add(1, std::memory_order_relaxed);
        note(o, kLogGuard, log::Level::warn, "original kept: single-player guard closed (see the guard lines)");
        return false;
    }
    const std::uint32_t sidx = (rd32u(store + bc::kStoreStreamBase) + local) & bc::kStrIndexMask;
    const std::uint32_t* bits = *g_eng.resource_bits;
    if (!bits || ((bits[sidx >> 5] >> (sidx & 31)) & 1u)) {
        g_falls.fetch_add(1, std::memory_order_relaxed);
        note(o, kLogResource, log::Level::warn, "original kept: streaming index 0x%X is a resource entry (or no bit array); "
             "only raw (RBF0) rows are replaced", sidx);
        return false;
    }
    const std::uint8_t* m0 = reinterpret_cast<const std::uint8_t*>(rd64(info));
    if (!m0) { g_falls.fetch_add(1); note(o, kLogMap, log::Level::warn, "original kept: no resource map"); return false; }
    const unsigned count = m0[0];
    std::uint64_t size = 0;
    if (count == 0 || count > bc::kMapMaxChunks) {
        g_falls.fetch_add(1);
        note(o, kLogMap, log::Level::warn, "original kept: implausible chunk count %u", count);
        return false;
    }
    for (unsigned c = 0; c < count; ++c) size += rd64(m0 + bc::kMapChunks + c * bc::kMapChunkSize + bc::kMapChunkLen);
    const std::uint8_t* data = reinterpret_cast<const std::uint8_t*>(rd64(m0 + bc::kMapBase));
    char oroot[kMaxRootName];
    if (!data || size < 8 || size > kMaxFileBytes || std::memcmp(data, kMagic, 4) != 0) {
        g_falls.fetch_add(1);
        note(o, kLogNotRbf, log::Level::warn, "original kept: the original is not an RBF0 file (%llu bytes)",
             static_cast<unsigned long long>(size));
        return false;
    }
    if (!rbf0_root_name(data, static_cast<std::size_t>(size), oroot, sizeof oroot) || std::strcmp(oroot, o->root) != 0) {
        g_falls.fetch_add(1);
        note(o, kLogRoot, log::Level::warn, "original kept: root element differs (original '%s', replacement '%s')",
             oroot[0] ? oroot : "?", o->root);
        return false;
    }
    std::memset(map, 0, bc::kMapSize);
    map[0] = 1;
    const auto buf = reinterpret_cast<std::uint64_t>(o->data);
    const std::uint64_t len = o->size;
    std::memcpy(map + bc::kMapBase, &buf, 8);
    std::memcpy(map + bc::kMapChunks, &buf, 8);
    std::memcpy(map + bc::kMapChunks + 8, &buf, 8);
    std::memcpy(map + bc::kMapChunks + bc::kMapChunkLen, &len, 8);
    std::memcpy(li, info, bc::kLoadInfoSize);
    const auto mp = reinterpret_cast<std::uint64_t>(map);
    std::memcpy(li, &mp, 8);
    g_subs.fetch_add(1, std::memory_order_relaxed);
    const std::uint32_t uses = o->uses.fetch_add(1) + 1;
    if (!(o->logged.fetch_or(kLogUsed) & kLogUsed))
        UCLOG(info, "'%s' (name32 0x%08X): replacement loaded (%u bytes instead of %llu, root %s, slot 0x%X, thread %lu)",
              o->rel, o->name32, o->size, static_cast<unsigned long long>(size), o->root, local, GetCurrentThreadId());
    else
        UCLOG(debug, "'%s': replacement loaded again (use %u)", o->rel, uses);
    return true;
}

bool decide_seh(const std::uint8_t* store, std::uint32_t index, const std::uint8_t* info, std::uint8_t* map, std::uint8_t* li) noexcept {
    __try {
        return decide(store, index, info, map, li);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_active.store(false);   // pass-through from now on; the original Load still runs below
        if (g_faults.fetch_add(1) == 0)
            log::write(log::Level::error, "ui_content", "exception 0x%08lX while deciding a Load call; overrides off (pass-through)",
                       GetExceptionCode());
        return false;
    }
}

std::uint64_t detour_load(void* store, std::uint32_t index, void* info) {
    alignas(16) std::uint8_t map[bc::kMapSize];
    alignas(16) std::uint8_t li[bc::kLoadInfoSize];
    void* use = info;
    if (g_active.load(std::memory_order_acquire) && static_cast<const std::uint8_t*>(store) == g_eng.store &&
        decide_seh(static_cast<const std::uint8_t*>(store), index, static_cast<const std::uint8_t*>(info), map, li))
        use = li;
    return g_orig(store, index, use);   // outside the SEH scope: a fault in the game's own code is not ours to catch
}

// ---------------------------------------------------------------- files
struct Found { std::string rel; std::wstring full; };

void walk(const std::wstring& dir, const std::string& rel, unsigned depth, std::vector<Found>& out, std::uint32_t& skipped) {
    if (depth > kMaxDirDepth) { ++skipped; UCLOG(warn, "'%s': deeper than %u folders, not scanned", rel.c_str(), kMaxDirDepth); return; }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ++skipped; continue; }   // no junction loops
        char nm[kMaxRelPath + 1];
        const int k = WideCharToMultiByte(CP_UTF8, 0, name.c_str(), -1, nm, sizeof nm, nullptr, nullptr);
        const std::string r = rel.empty() ? std::string(k > 0 ? nm : "?") : rel + "/" + (k > 0 ? nm : "?");
        if (k <= 0 || r.size() > kMaxRelPath) { ++skipped; UCLOG(warn, "a path below '%s' is too long or not convertible; skipped", rel.c_str()); continue; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) walk(dir + L"\\" + name, r, depth + 1, out, skipped);
        else if (out.size() < kMaxFiles * 2) out.push_back({ r, dir + L"\\" + name });
        else ++skipped;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool read_file(const std::wstring& path, std::vector<std::uint8_t>& out, char* why, std::size_t cap) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { say(why, cap, "cannot open (error %lu)", GetLastError()); return false; }
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(f, &sz) != 0;
    if (!ok) say(why, cap, "size unknown (error %lu)", GetLastError());
    else if (sz.QuadPart < 8 || static_cast<std::uint64_t>(sz.QuadPart) > kMaxFileBytes) {
        say(why, cap, "size %lld outside 8..%zu bytes", static_cast<long long>(sz.QuadPart), kMaxFileBytes);
        ok = false;
    }
    if (ok) {
        out.resize(static_cast<std::size_t>(sz.QuadPart));
        DWORD got = 0;
        ok = ReadFile(f, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
        if (!ok) say(why, cap, "short read");
    }
    CloseHandle(f);
    return ok;
}

void free_table(Table* t) noexcept {   // only for a table that was never published
    if (!t) return;
    for (std::uint32_t i = 0; i < t->n; ++i) delete[] t->items[i].data;
    delete[] t->items;
    delete t;
}

void stop_locked(const char* why) noexcept {
    const bool was = g_active.exchange(false, std::memory_order_acq_rel);
    if (was)
        UCLOG(info, "stopping (%s): %u Load call(s) seen, %u replaced, %u kept the original, %u fault(s)", why, g_calls.load(),
              g_subs.load(), g_falls.load(), g_faults.load());
    char err[256] = {};
    if (g_hook && g_hook->enabled()) {
        if (g_hook->disable(err, sizeof err)) UCLOG(info, "Load hook removed (%s); original bytes restored, trampoline kept", why);
        else UCLOG(error, "Load hook removal failed (%s): %s; it stays installed as a pass-through", why, err);
    } else if (was) {
        UCLOG(info, "overrides off (%s)", why);
    }
    // g_table, the replacement buffers and the trampoline stay: a thread may still be inside the detour.
}

} // namespace

// ---------------------------------------------------------------- pure
bool rbf0_validate(const std::uint8_t* p, std::size_t n, RbfInfo& info, char* why, std::size_t cap) noexcept {
    info = RbfInfo{};
    if (!p || n < 4 || std::memcmp(p, kMagic, 4) != 0) { say(why, cap, "not RBF0 (magic)"); return false; }
    std::size_t pos = 4;
    if (n >= 8 && p[4] == kTokVersion && p[5] == 0xFF) {
        info.version = rd16(p + 6);
        pos = 8;
    }
    const std::size_t width = info.version > 0 ? 8 : 4;   // rbf.py: 8 if version else 4
    std::uint32_t name_off[kMaxDescriptors];
    std::uint16_t name_len[kMaxDescriptors];
    unsigned names = 0;
    std::uint16_t pending[kMaxRbfDepth];
    unsigned depth = 0;
    bool root_seen = false;
#define NEED(k) do { if (pos + (k) > n || pos + (k) < pos) { say(why, cap, "truncated at 0x%zx", pos); return false; } } while (0)
    while (pos < n) {
        NEED(2);
        const std::uint8_t idx = p[pos], typ = p[pos + 1];
        const std::size_t at = pos;
        pos += 2;
        if (idx == kTokClose) {
            if (typ != 0xFF) { say(why, cap, "bad close token at 0x%zx", at); return false; }
            if (!depth) { say(why, cap, "close without element at 0x%zx", at); return false; }
            if (pending[depth - 1]) { say(why, cap, "element closed with %u attributes pending at 0x%zx", pending[depth - 1], at); return false; }
            if (--depth == 0) {
                if (pos != n) { say(why, cap, "%zu bytes after the root element", n - pos); return false; }
                info.names = names;
                return true;
            }
            continue;
        }
        if (idx == kTokBytes) {
            if (typ != 0xFF) { say(why, cap, "bad bytes token at 0x%zx", at); return false; }
            NEED(4);
            const std::uint32_t k = rd32u(p + pos);
            pos += 4;
            NEED(k);
            if (!depth) { say(why, cap, "content outside an element at 0x%zx", at); return false; }
            if (pending[depth - 1]) { say(why, cap, "content while attributes are pending at 0x%zx", at); return false; }
            pos += k;
            continue;
        }
        if (idx >= kMaxDescriptors) { say(why, cap, "reserved token 0x%02x at 0x%zx", idx, at); return false; }
        if (idx == names) {
            NEED(2);
            const std::uint16_t k = rd16(p + pos);
            NEED(2u + k);
            for (std::size_t i = 0; i < k; ++i)
                if (p[pos + 2 + i] >= 0x80) { say(why, cap, "name of descriptor %u is not ASCII at 0x%zx", idx, at); return false; }
            name_off[names] = static_cast<std::uint32_t>(pos + 2);
            name_len[names] = k;
            ++names;
            pos += 2u + k;
        } else if (idx > names) {
            say(why, cap, "descriptor %u undefined (have %u) at 0x%zx", idx, names, at);
            return false;
        }
        if (typ == kElement) {
            NEED(6);
            const std::uint16_t nattr = rd16(p + pos + 4);
            pos += 6;
            if (depth) {
                if (pending[depth - 1]) { say(why, cap, "element inside attribute list at 0x%zx", at); return false; }
            } else if (root_seen) {
                say(why, cap, "second root element at 0x%zx", at);
                return false;
            } else {
                root_seen = true;
                if (name_len[idx] == 0 || name_len[idx] >= sizeof info.root) { say(why, cap, "root name length %u", name_len[idx]); return false; }
                std::memcpy(info.root, p + name_off[idx], name_len[idx]);
                info.root[name_len[idx]] = 0;
            }
            if (depth >= kMaxRbfDepth) { say(why, cap, "nesting deeper than %u", kMaxRbfDepth); return false; }
            pending[depth++] = nattr;
            ++info.elements;
            continue;
        }
        if (typ == kInt || typ == kFloat) {
            NEED(width);
            pos += width;
        } else if (typ == kVec3) {
            NEED(12);
            pos += 12;
        } else if (typ == kTrue || typ == kFalse) {
        } else if (typ == kString) {
            NEED(2);
            const std::uint16_t k = rd16(p + pos);
            NEED(2u + k);
            pos += 2u + k;
        } else {
            say(why, cap, "unknown value type 0x%02x at 0x%zx", typ, at);
            return false;
        }
        if (!depth) { say(why, cap, "value outside an element at 0x%zx", at); return false; }
        if (pending[depth - 1]) --pending[depth - 1];
    }
#undef NEED
    say(why, cap, "unterminated document (%u open elements)", depth);
    return false;
}

bool rbf0_root_name(const std::uint8_t* p, std::size_t n, char* out, std::size_t cap) noexcept {
    if (out && cap) out[0] = 0;
    if (!p || !out || cap < 2 || n < 4 || std::memcmp(p, kMagic, 4) != 0) return false;
    std::size_t pos = 4;
    if (n >= 8 && p[4] == kTokVersion && p[5] == 0xFF) pos = 8;
    if (pos + 4 > n || p[pos] != 0 || p[pos + 1] != kElement) return false;   // element, descriptor 0 (defines its name)
    const std::uint16_t k = rd16(p + pos + 2);
    if (k == 0 || k >= cap || pos + 4 + k > n) return false;
    for (std::size_t i = 0; i < k; ++i)
        if (p[pos + 4 + i] >= 0x80) return false;
    std::memcpy(out, p + pos + 4, k);
    out[k] = 0;
    return true;
}

std::uint32_t joaat(const char* s, std::size_t n) noexcept {
    std::uint32_t h = 0;
    for (std::size_t i = 0; i < n; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        h += static_cast<std::uint8_t>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

bool name32_of_path(const char* rel, std::uint32_t& name32, char* why, std::size_t cap) noexcept {
    name32 = 0;
    if (!rel) { say(why, cap, "no path"); return false; }
    const std::size_t n = std::strlen(rel);
    if (n > kMaxRelPath) { say(why, cap, "path longer than %zu characters", kMaxRelPath); return false; }
    if (n < 5 || _stricmp(rel + n - 4, ".zmt") != 0) { say(why, cap, "not a .zmt file"); return false; }
    char stem[kMaxRelPath + 1];
    const std::size_t m = n - 4;
    std::size_t comp = 0, last = 0;
    for (std::size_t i = 0; i <= m; ++i) {
        const char c = i < m ? rel[i] : '/';
        if (c == '/' || c == '\\') {
            const std::size_t len = i - comp;
            if (len == 0 || (len == 1 && rel[comp] == '.') || (len == 2 && rel[comp] == '.' && rel[comp + 1] == '.')) {
                say(why, cap, "empty, '.' or '..' path component");
                return false;
            }
            if (i < m) { stem[i] = '/'; last = i + 1; }
            comp = i + 1;
            continue;
        }
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7F) {
            say(why, cap, "character 0x%02x outside printable ASCII", static_cast<unsigned char>(c));
            return false;
        }
        stem[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
    }
    stem[m] = 0;
    const char* tail = stem + last;
    if (std::strlen(tail) == 10 && tail[0] == '0' && tail[1] == 'x') {
        std::uint32_t v = 0;
        bool hex = true;
        for (int i = 2; i < 10 && hex; ++i) {
            const char c = tail[i];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (d < 0) hex = false; else v = (v << 4) | static_cast<std::uint32_t>(d);
        }
        if (hex) { name32 = v; return true; }
    }
    name32 = joaat(stem, m);
    return true;
}

// ---------------------------------------------------------------- engine
bool derive(const Anchors& a, const std::uint8_t* base, std::size_t size, const std::uint8_t* lo, const std::uint8_t* hi,
            bool live, Engine& e) noexcept {
    e = Engine{};
    const char* missing = !a.load ? "streaming.metadata.load" : !a.vtable ? "streaming.metadata.vtable"
                        : !a.store ? "streaming.metadata.store" : !a.find_slot ? "streaming.metadata.find_slot"
                        : !a.is_resource ? "streaming.info.is_resource" : !a.resource_bits ? "streaming.info.resource_bits"
                        : !a.load_object_memory ? "parser.load_object_memory" : nullptr;
    if (missing) { say(e.why, sizeof e.why, "anchor %s not resolved exactly once", missing); return false; }
    const std::uint8_t* L = a.load;
    if (!in_range(L, 0x100, lo, hi) || !in_range(a.is_resource, 0x24, lo, hi) || !in_range(a.find_slot, sizeof bc::kFindSlotBody, lo, hi)) {
        say(e.why, sizeof e.why, "Load, is_resource or FindSlot outside the executable range");
        return false;
    }
    struct Pin { std::uint32_t off; const std::uint8_t* b; std::size_t n; const char* what; };
    const Pin pins[] = {
        { 0, bc::kLoadHead, sizeof bc::kLoadHead, "prologue (esi = index, r14 = info)" },
        { bc::kLoadSidxOff, bc::kLoadSidx, sizeof bc::kLoadSidx, "streaming index call" },
        { bc::kLoadIsResOff, bc::kLoadIsRes, sizeof bc::kLoadIsRes, "resource bit call" },
        { bc::kLoadBranchOff, bc::kLoadBranch, sizeof bc::kLoadBranch, "raw-branch test" },
        { bc::kLoadRawOff, bc::kLoadRaw, sizeof bc::kLoadRaw, "raw branch (map, count, sizes, data)" },
        { bc::kLoadParseOff, bc::kLoadParse, sizeof bc::kLoadParse, "parser call" },
    };
    for (const Pin& pn : pins)
        if (std::memcmp(L + pn.off, pn.b, pn.n) != 0) {
            say(e.why, sizeof e.why, "Load+0x%x bytes differ: %s", pn.off, pn.what);
            return false;
        }
    const std::uint8_t* sidx = call_target(L + bc::kLoadSidxOff + 3);
    if (!in_range(sidx, sizeof bc::kSidxBody, lo, hi) || std::memcmp(sidx, bc::kSidxBody, sizeof bc::kSidxBody) != 0) {
        say(e.why, sizeof e.why, "the streaming-index helper called at Load+0x%x differs", bc::kLoadSidxOff + 3);
        return false;
    }
    if (call_target(L + bc::kLoadIsResOff + 4) != a.is_resource) {
        say(e.why, sizeof e.why, "Load+0x%x does not call streaming.info.is_resource", bc::kLoadIsResOff + 4);
        return false;
    }
    if (L + bc::kLoadBranchOff + 4 + L[bc::kLoadBranchOff + 3] != L + bc::kLoadRawOff) {
        say(e.why, sizeof e.why, "raw-branch target is not Load+0x%x", bc::kLoadRawOff);
        return false;
    }
    if (call_target(L + bc::kLoadParseOff + sizeof bc::kLoadParse - 1) != a.load_object_memory) {
        say(e.why, sizeof e.why, "Load does not call parser.load_object_memory at +0x%zx", bc::kLoadParseOff + sizeof bc::kLoadParse - 1);
        return false;
    }
    const std::uint8_t* R = a.is_resource;
    if (std::memcmp(R, bc::kIsResHead, sizeof bc::kIsResHead) != 0 ||
        std::memcmp(R + bc::kIsResRipOff + 4, bc::kIsResTail, sizeof bc::kIsResTail) != 0) {
        say(e.why, sizeof e.why, "streaming.info.is_resource bytes differ");
        return false;
    }
    if (R + bc::kIsResRipOff + 4 + rd32s(R + bc::kIsResRipOff) != a.resource_bits) {
        say(e.why, sizeof e.why, "is_resource does not read streaming.info.resource_bits");
        return false;
    }
    if (std::memcmp(a.find_slot, bc::kFindSlotBody, sizeof bc::kFindSlotBody) != 0) {
        say(e.why, sizeof e.why, "FindSlot bytes differ (map layout not established)");
        return false;
    }
    const std::uint8_t* vt = a.vtable;
    if (!identity::readable_range(vt, 8 * (bc::kMetaVtLoad + 1)) ||
        image_ptr(base, size, rd64(vt + 8 * bc::kMetaVtFindSlot)) != a.find_slot ||
        image_ptr(base, size, rd64(vt + 8 * bc::kMetaVtLoad)) != a.load) {
        say(e.why, sizeof e.why, "MetaDataStore vtable slots %u/%u are not FindSlot/Load", bc::kMetaVtFindSlot, bc::kMetaVtLoad);
        return false;
    }
    if (!identity::readable_range(a.store, bc::kStoreMapBuckets + 4) || !identity::readable_range(a.resource_bits, 8)) {
        say(e.why, sizeof e.why, "store or resource-bit global unreadable");
        return false;
    }
    if (live && image_ptr(base, size, rd64(a.store)) != vt) {
        say(e.why, sizeof e.why, "the MetaDataStore object does not hold its vtable yet (not constructed?)");
        return false;
    }
    e.load = const_cast<std::uint8_t*>(L);
    e.store = a.store;
    e.resource_bits = reinterpret_cast<const std::uint32_t* const*>(a.resource_bits);
    e.ok = true;
    say(e.why, sizeof e.why, "Load rva 0x%llx, store rva 0x%llx, resource bits rva 0x%llx, FindSlot map layout pinned%s",
        static_cast<long long>(L - base), static_cast<long long>(a.store - base), static_cast<long long>(a.resource_bits - base),
        live ? ", store constructed" : "");
    return true;
}

// ---------------------------------------------------------------- start / stop
Start start(const Engine& e, const wchar_t* mods_root, GateFn gate, char* report, std::size_t cap) noexcept {
    AcquireSRWLockExclusive(&g_ctl);
    Start res = Start::failed;
    Table* t = nullptr;
    hook::InlineHook* h = nullptr;
    try {
        if (g_active.load() || (g_hook && g_hook->enabled())) { say(report, cap, "refused: already active"); res = Start::refused; goto done; }
        if (!e.ok || !e.load || !e.store || !e.resource_bits) {
            say(report, cap, "refused: engine not established (%s)", e.why[0] ? e.why : "no derive");
            res = Start::refused;
            goto done;
        }
        if (!gate) { say(report, cap, "refused: no single-player gate"); res = Start::refused; goto done; }
        if (!mods_root || !mods_root[0]) { say(report, cap, "refused: no mods folder"); res = Start::refused; goto done; }
        {
            const std::wstring dir = std::wstring(mods_root) + L"\\data\\ui\\ui_content";
            const DWORD attr = GetFileAttributesW(dir.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                say(report, cap, "no folder '%ls'; nothing to override", dir.c_str());
                res = Start::no_files;
                goto done;
            }
            std::vector<Found> found;
            std::uint32_t skipped = 0;
            walk(dir, "", 0, found, skipped);
            std::sort(found.begin(), found.end(), [](const Found& x, const Found& y) { return x.rel < y.rel; });
            struct Good { std::uint32_t name32; std::uint8_t* data; std::uint32_t size; RbfInfo info; std::string rel; };
            std::vector<Good> good;
            std::size_t total = 0;
            for (const Found& f : found) {
                char why[200] = {};
                std::uint32_t h32 = 0;
                if (!name32_of_path(f.rel.c_str(), h32, why, sizeof why)) {
                    if (f.rel.size() >= 4 && _stricmp(f.rel.c_str() + f.rel.size() - 4, ".zmt") == 0)
                        UCLOG(warn, "'%s' skipped: %s", f.rel.c_str(), why);
                    ++skipped;
                    continue;
                }
                if (good.size() >= kMaxFiles) { UCLOG(warn, "'%s' skipped: more than %zu files", f.rel.c_str(), kMaxFiles); ++skipped; continue; }
                bool dup = false;
                for (const Good& g : good) if (g.name32 == h32) { dup = true; UCLOG(warn, "'%s' skipped: name32 0x%08X already taken by '%s'", f.rel.c_str(), h32, g.rel.c_str()); }
                if (dup) { ++skipped; continue; }
                std::vector<std::uint8_t> bytes;
                if (!read_file(f.full, bytes, why, sizeof why)) { UCLOG(warn, "'%s' skipped: %s", f.rel.c_str(), why); ++skipped; continue; }
                RbfInfo info;
                if (!rbf0_validate(bytes.data(), bytes.size(), info, why, sizeof why)) {
                    UCLOG(warn, "'%s' skipped: invalid RBF0: %s", f.rel.c_str(), why);
                    ++skipped;
                    continue;
                }
                if (total + bytes.size() > kMaxTotalBytes) { UCLOG(warn, "'%s' skipped: more than %zu bytes in all", f.rel.c_str(), kMaxTotalBytes); ++skipped; continue; }
                auto* copy = new std::uint8_t[bytes.size()];
                std::memcpy(copy, bytes.data(), bytes.size());
                total += bytes.size();
                good.push_back({ h32, copy, static_cast<std::uint32_t>(bytes.size()), info, f.rel });
                UCLOG(info, "'%s' -> name32 0x%08X: %zu bytes, root %s, %u elements, version %d", f.rel.c_str(), h32, bytes.size(),
                      info.root, info.elements, info.version);
            }
            if (good.empty()) {
                say(report, cap, "no valid .zmt file below '%ls' (%u skipped); nothing hooked", dir.c_str(), skipped);
                res = Start::no_files;
                goto done;
            }
            t = new Table();
            t->items = new Override[good.size()];
            for (std::size_t i = 0; i < good.size(); ++i) {
                Override& o = t->items[i];
                o.name32 = good[i].name32;
                o.data = good[i].data;
                o.size = good[i].size;
                std::snprintf(o.root, sizeof o.root, "%s", good[i].info.root);
                std::snprintf(o.rel, sizeof o.rel, "%s", good[i].rel.c_str());
                t->n = static_cast<std::uint32_t>(i + 1);
            }
            // Hook: prepared first (nothing written), then published state, then the patch itself.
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
            g_subs = 0; g_falls = 0; g_calls = 0; g_faults = 0;
            g_table.store(t, std::memory_order_release);
            g_active.store(true, std::memory_order_release);
            if (!h->enable(err, sizeof err)) {
                g_active.store(false);
                g_table.store(nullptr);
                if (std::memcmp(e.load, h->saved_bytes(), h->patch_len()) != 0) {
                    // Not the original bytes any more (a concurrent writer, or a readback mismatch): the detour may
                    // be reachable, so the trampoline and the table stay allocated (pass-through: g_active is off).
                    say(report, cap, "failed: Load hook not installed: %s; target bytes are not the original ones, "
                        "trampoline and table kept", err);
                    h = nullptr;
                    t = nullptr;
                } else {
                    say(report, cap, "failed: Load hook not installed: %s; nothing written", err);
                }
                goto done;
            }
            g_hook = h;
            h = nullptr;
            t = nullptr;
            const hook::FreezeStats& fs = g_hook->last_freeze();
            say(report, cap, "active: %zu replacement(s), %u skipped, %zu bytes; Load hook at %p (%s, %zu bytes relocated, %u thread(s) "
                "suspended, %u attempt(s))", good.size(), skipped, total, e.load,
                g_hook->kind() == hook::PatchKind::rel32_via_relay ? "5-byte rel32" : "14-byte abs", g_hook->stolen(), fs.threads, fs.attempts);
            res = Start::active;
        }
    } catch (...) {
        say(report, cap, "failed: out of memory while loading the replacements");
        res = Start::failed;
    }
done:
    if (res != Start::active) {
        // Nothing was published (the patch write is all-or-nothing): what start allocated can go.
        if (h) { h->release_unsafe(); delete h; }   // not enabled: release_unsafe refuses an enabled hook anyway
        free_table(t);
    }
    ReleaseSRWLockExclusive(&g_ctl);
    return res;
}

void stop(const char* why) noexcept {
    AcquireSRWLockExclusive(&g_ctl);
    stop_locked(why);
    ReleaseSRWLockExclusive(&g_ctl);
}

bool active() noexcept { return g_active.load(); }

Stats stats() noexcept {
    Stats s;
    const Table* t = g_table.load();
    s.files = t ? t->n : 0;
    s.substitutions = g_subs.load();
    s.fallbacks = g_falls.load();
    s.calls = g_calls.load();
    s.faults = g_faults.load();
    return s;
}

} // namespace g6rt::ui_content
