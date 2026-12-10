// Asset overlay (G-140): mods bring their own textures.
//
// Replace: a texture dictionary file <folder>\replace\txd\<dictionary>.#td (built by `rsc8go txdbuild`) holds textures
// with the names of textures of a game dictionary and the same GPU surface (format, size, mips, swizzle). This module
// detours TxdStore::Load (vtable slot 3): when the game loads that dictionary, the resource bytes the streaming loader
// read are still unplaced in the map's chunk buffers; for every replacement texture whose descriptor equals the game
// texture's, the replacement's tiled surface is copied over the game texture's surface in the game's own physical
// buffer. Then the game's Load runs on its own map. Nothing else changes: same sizes, same memory, same bookkeeping.
//
// Add: a dictionary file <folder>\add\txd\<name>.#td is registered under its own name through the game's loose-file
// path (streaming.register_file_by_path -> RawStreamer), the way the game registers STREAMING_FILE data files. Needs
// the game-side path of the file ([vfs] path_map, G-008) and a name no archive uses (a second registration of a name
// reaches an int3 in RegisterFile).
//
// Evidence: findings/phase3/27_custom_assets.md; build-dependent values: assets_consts.hpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace g6rt::assets {

// ---------------------------------------------------------------- pure parts (offline-tested)
inline constexpr std::size_t kMaxFileBytes = std::size_t{ 256 } << 20;
inline constexpr std::size_t kMaxTotalBytes = std::size_t{ 1024 } << 20;
inline constexpr std::size_t kMaxFiles = 1024;
inline constexpr std::size_t kMaxTextures = 4096;
inline constexpr std::size_t kMaxName = 128;

// MurmurHash3_x64_128 h1, seed 0, over the bytes normalised by the stem LUT 0x1465b23b0 (A-Z -> a-z, '\' -> '/'):
// the archive's name64 column and TxdStore's key (findings/phase2/11 §1, phase3/12 §1, phase3/27 §3).
std::uint64_t name64(const char* s, std::size_t n) noexcept;
// "<stem>.#td" (stem: [a-z0-9_.-], up to 96, lower case) or "0x<16 hex>.#td" -> name64. False with a reason otherwise.
bool name64_of_file(const char* filename, std::uint64_t& out, char* why, std::size_t cap) noexcept;

struct TexDesc {
    std::uint32_t code = 0;   // joaat(lower(name)): the dictionary's code
    std::uint16_t width = 0, height = 0, depth = 0;
    std::uint8_t dimension = 0, format = 0, swizzle = 0, mips = 0;
    std::uint64_t size = 0;                     // units * unit
    const std::uint8_t* data = nullptr;         // replacement surface (inside the file buffer)
    char name[kMaxName] = {};
};
// Parses a #td file (RSC8 header + virtual + physical, as txdbuild writes it): root, codes (strictly ascending),
// entries, texture descriptors, names (code must equal joaat of the name), surfaces inside the physical segment.
bool parse_txd(const std::uint8_t* p, std::size_t n, std::vector<TexDesc>& out, char* why, std::size_t cap);

struct Chunk { std::uint64_t src = 0, dest = 0, size = 0; };
// Reads the map's chunk list (virtual then physical). False when the counts or bases are implausible.
bool map_chunks(const std::uint8_t* map, Chunk* out, unsigned& n, char* why, std::size_t cap) noexcept;

struct Applied {
    unsigned copied = 0;        // textures whose surface was replaced
    unsigned mismatched = 0;    // name found, descriptor differs: left as the game's
    unsigned missing = 0;       // no texture of that code in the game dictionary
    char first_issue[240] = {};
};
// Copies the surfaces of `repl` over the textures of the unplaced dictionary described by `map` (reads and writes
// only inside the map's chunks). Caller provides SEH. False when the dictionary itself is not as expected.
bool apply(const std::uint8_t* map, const TexDesc* repl, std::size_t n, Applied& a, char* why, std::size_t cap) noexcept;

// slot of a u64 key in a u64-keyed store map (the walk of FindSlot 0x142226c20); kLocalMask when absent.
std::uint32_t slot_of(const std::uint8_t* store, std::uint64_t key) noexcept;

// ---------------------------------------------------------------- engine
struct Anchors {
    const std::uint8_t* load = nullptr;              // streaming.txd.load
    const std::uint8_t* vtable = nullptr;            // streaming.txd.vtable
    const std::uint8_t* store = nullptr;             // streaming.store.txd (the TxdStore object)
    const std::uint8_t* find_slot = nullptr;         // streaming.txd.find_slot
    const std::uint8_t* resource_ctor = nullptr;     // resource.ctor
    const std::uint8_t* placement = nullptr;         // resource.pgbase.placement_ctor
    const std::uint8_t* fixup = nullptr;             // resource.fixup.pointer
    const std::uint8_t* register_by_path = nullptr;  // streaming.register_file_by_path
    const std::uint8_t* rawstreamer = nullptr;       // fs.rawstreamer.instance (holds the object pointer)
};

struct Engine {
    void* load = nullptr;
    const std::uint8_t* store = nullptr;
    void* register_by_path = nullptr;                // null: add-new not established
    const void* const* rawstreamer = nullptr;
    bool ok = false;                                 // replace established
    char why[360] = {};
};
// Checks the pins of assets_consts.hpp, the call targets against the other anchors, the vtable slots, and fills `e`.
// `live`: also require the store to hold its vtable. Reads only.
bool derive(const Anchors& a, const std::uint8_t* base, std::size_t size, const std::uint8_t* text_lo,
            const std::uint8_t* text_hi, bool live, Engine& e) noexcept;

// ---------------------------------------------------------------- runtime glue
using GateFn = bool (*)() noexcept;
enum class Start : int { active = 0, no_files = 1, refused = 2, failed = 3 };
// Reads <folder>\replace\txd\*.#td of every folder (in order: earlier folders win a texture), validates them, then
// hooks e.load. All-or-nothing, as ui_content.
Start start(const Engine& e, const std::vector<std::wstring>& folders, GateFn gate, char* report, std::size_t cap) noexcept;
void stop(const char* why) noexcept;
bool active() noexcept;

struct Stats {
    std::uint32_t dictionaries = 0, textures = 0;
    std::uint32_t loads = 0;       // TxdStore Load calls seen while active
    std::uint32_t patched = 0;     // dictionary loads where at least one texture was replaced
    std::uint32_t copied = 0;      // textures replaced in all
    std::uint32_t kept = 0;        // replacement textures left out (descriptor differs, name missing, guard closed)
    std::uint32_t faults = 0;
};
Stats stats() noexcept;

// Add-new. Lists <folder>\add\txd\*.#td (validated with parse_txd), maps each host path to the game-side path with
// `path_map` ("host_prefix|game_prefix", vfs::map_path) and registers the names that TxdStore does not hold yet.
// Script thread, single-player only. Returns how many were registered; `report` gets one line.
unsigned register_new(const Engine& e, const std::vector<std::wstring>& folders, const char* path_map, char* report,
                      std::size_t cap) noexcept;

// =====================================================================================================================
// Script programs (findings/phase4/13_script_store.md, gap G-141).
//
// Replace: <folder>\replace\script\<name>.#script (built by `g6script fit` or `wrap`) is a program resource whose pages
// fit the game program's pages exactly (same page count, same first-page size, every chunk inside one page). This
// module detours ScriptStore::Load (vtable slot 3): for the slot of name32 <name>, the unplaced original is still in
// the map's chunk buffers; if the replacement's links are a subset of the original's (the slot's dependencies were
// registered for the original at mount), its pages are copied over the game's chunks, the rest zero-filled, and the
// game's Load places it. Every ScriptStore Load while active is written to the request log.
//
// Add: <folder>\add\script\<name>.#script (built by `g6script new`) is registered through the loose-file streaming
// path under joaat(<name>) with its own slot, if the ScriptStore does not hold that name. Its only link must be the
// self link (a loose registration has no dependency list). Needs [vfs] path_map (G-008), like add-new textures.

// joaat over the stem LUT (A-Z -> a-z, '\' -> '/'): the archive name32 column and the ScriptStore key
// (findings/phase3/12 §1; RawStreamer name32 0x1409ed480 -> 0x144fc21d0).
std::uint32_t name32(const char* s, std::size_t n) noexcept;
// "<stem>.#script" (stem [a-z0-9_.-], 1..96) or "0x<8 hex>.#script" -> name32. `need_name`: the 0x form is refused.
bool name32_of_file(const char* filename, bool need_name, std::uint32_t& out, char* why, std::size_t cap) noexcept;

struct ScriptFile {
    std::uint32_t hash = 0;                     // header +0x10
    std::uint64_t vsize = 0;                    // virtual segment size
    const std::uint8_t* seg = nullptr;          // the segment (inside the file buffer)
    unsigned pages = 0;                         // page split of vsize: 1 or 2
    std::uint64_t page_size[2] = {};
    std::uint32_t links[64] = {};               // link hashes of records 1..n-1 (record 0 is the program itself)
    unsigned nlinks = 0;
    std::uint32_t natives = 0;                  // header +0xb8
};
// Parses a script resource as g6script writes it: RSC8, version 0x31, stored, flags |3 / |1, no physical part, length;
// header format 0x6f, the native-key relation, page map count = page split, every relocated qword (header, records,
// +0x40 array, links) zero or inside the segment, chunks of known length inside one page, link table.
bool parse_script(const std::uint8_t* p, std::size_t n, ScriptFile& out, char* why, std::size_t cap) noexcept;

struct ScriptFit {
    std::uint32_t original_hash = 0;            // header +0x10 of the unplaced original
    unsigned chunks = 0;
    std::uint64_t bytes = 0;                    // sum of the game's chunk sizes
    unsigned original_links = 0;
};
// Can `f` replace the unplaced original described by `map` (virtual chunks only)? Same page count, first page the
// same size, every page within its chunk, original header format 0x6f with hash `want_hash`, f's links a subset of the
// original's. Reads only. Caller provides SEH.
bool script_fits(const std::uint8_t* map, const ScriptFile& f, std::uint32_t want_hash, ScriptFit& fit, char* why,
                 std::size_t cap) noexcept;
// Copies f's pages over the map's chunks and zero-fills each chunk's rest. Call only after script_fits().
void script_apply(const std::uint8_t* map, const ScriptFile& f) noexcept;
// Header hash of the unplaced program in `map` (0 when the map does not look like one). Caller provides SEH.
std::uint32_t script_map_hash(const std::uint8_t* map) noexcept;

// slot of a u32 key in a u32-keyed store map (the walk of FindSlot 0x141d3d110); kLocalMask when absent.
std::uint32_t slot_of32(const std::uint8_t* store, std::uint32_t key) noexcept;
// The object a store slot holds (slot getter 0x144da24a0 without the module bits): 0 when the slot is not in use.
std::uint64_t slot_object(const std::uint8_t* store, std::uint32_t slot) noexcept;

struct ScriptAnchors {
    const std::uint8_t* load = nullptr;              // script.store.load (unsigned: null means slot 3 of the vtable)
    const std::uint8_t* vtable = nullptr;            // script.store.vtable
    const std::uint8_t* store = nullptr;             // streaming.store.script (the ScriptStore object)
    const std::uint8_t* find_slot = nullptr;         // script.store.find_slot
    const std::uint8_t* resource_ctor = nullptr;     // resource.ctor
    const std::uint8_t* place = nullptr;             // script.program.place
    const std::uint8_t* register_by_path = nullptr;  // streaming.register_file_by_path
    const std::uint8_t* rawstreamer = nullptr;       // fs.rawstreamer.instance
};
struct ScriptEngine {
    void* load = nullptr;
    const std::uint8_t* store = nullptr;
    void* register_by_path = nullptr;                // null: add-new not established
    const void* const* rawstreamer = nullptr;
    bool ok = false;
    char why[360] = {};
};
// Checks kScriptLoadPin / kScriptFindSlotBody, the two call targets, vtable slots 2/3, the add-new pins; `live`: the
// store holds its vtable. Reads only.
bool derive_scripts(const ScriptAnchors& a, const std::uint8_t* base, std::size_t size, const std::uint8_t* text_lo,
                    const std::uint8_t* text_hi, bool live, ScriptEngine& e) noexcept;

// Reads <folder>\replace\script\*.#script (earlier folders win a name), validates them, hooks e.load. With no file the
// hook still goes in and only logs requests. All-or-nothing.
Start start_scripts(const ScriptEngine& e, const std::vector<std::wstring>& folders, GateFn gate, char* report,
                    std::size_t cap) noexcept;
void stop_scripts(const char* why) noexcept;
bool scripts_active() noexcept;

struct ScriptStats {
    std::uint32_t files = 0;
    std::uint32_t loads = 0;       // ScriptStore Load calls seen while active
    std::uint32_t replaced = 0;    // loads served from a mod file
    std::uint32_t kept = 0;        // loads of a replaced name left as the game's (guard closed, does not fit, ...)
    std::uint32_t faults = 0;
};
ScriptStats script_stats() noexcept;

// Add-new for <folder>\add\script\*.#script. Script thread, single-player only. Returns how many were registered.
unsigned register_new_scripts(const ScriptEngine& e, const std::vector<std::wstring>& folders, const char* path_map,
                              char* report, std::size_t cap) noexcept;

} // namespace g6rt::assets
