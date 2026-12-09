// UI content overrides (G-119): replace data/ui/ui_content RBF0 rows (fwui prefabs, screens, flows, ...) with files
// from the mods folder. ui_content rows are MetaDataStore entries registered from the archive index, so a loose file
// cannot shadow them; this module detours MetaDataStore::Load (vtable slot 3) and, for a slot whose name32 has a
// validated replacement, hands the original Load a one-chunk resource map over the replacement bytes instead of the
// bytes the streaming loader read. Everything else passes through unchanged. Evidence and the hook choice:
// findings/phase5/39_ui_content_override.md; build-dependent values: build_consts.hpp.
#pragma once
#include <cstddef>
#include <cstdint>

namespace g6rt::ui_content {

// ---------------------------------------------------------------- pure parts (offline-tested)
inline constexpr std::size_t kMaxFileBytes = std::size_t{ 16 } << 20;   // largest ui_content row: 2,372,401 bytes
inline constexpr std::size_t kMaxTotalBytes = std::size_t{ 64 } << 20;
inline constexpr std::size_t kMaxFiles = 512;
inline constexpr std::size_t kMaxRootName = 128;
inline constexpr std::size_t kMaxRelPath = 240;
inline constexpr unsigned kMaxDirDepth = 16;
inline constexpr unsigned kMaxRbfDepth = 256;   // tools: gta6mod.formats.rbf MAX_DEPTH

struct RbfInfo {
    char root[kMaxRootName] = {};   // name of the root element (the parser structure, e.g. rage__fwuiPrefab)
    std::uint32_t elements = 0;
    std::uint32_t names = 0;
    int version = -1;               // -1: no FB FF version token (legacy form)
};
// The token rules of gta6mod.formats.rbf.parse (one root element, exact consumption, defined descriptors in
// first-use order, ASCII names, attribute counts honoured, depth <= 256, no reserved tokens). `why` gets the reason
// when it returns false.
bool rbf0_validate(const std::uint8_t* p, std::size_t n, RbfInfo& info, char* why, std::size_t cap) noexcept;
// Root element name from the header alone: magic, optional version token, first token = element 0 defining its name.
bool rbf0_root_name(const std::uint8_t* p, std::size_t n, char* out, std::size_t cap) noexcept;

// joaat over ASCII-lowercased bytes (GET_HASH_KEY / the archive's name32 column).
std::uint32_t joaat(const char* s, std::size_t n) noexcept;
// `rel` is a path below <mods>/data/ui/ui_content/ ('/' or '\\'), ending in ".zmt" (any case). The name32 is joaat of
// the lower-cased stem with '/' separators (hud/controls/ammo/ammo_counter.zmt -> 0x03c297dd); a last component of
// the form 0x<8 hex digits> names an unnamed row directly. Refuses empty, '.', '..' components, characters outside
// printable ASCII and other extensions.
bool name32_of_path(const char* rel, std::uint32_t& name32, char* why, std::size_t cap) noexcept;

// ---------------------------------------------------------------- engine
struct Anchors {
    const std::uint8_t* load = nullptr;          // streaming.metadata.load
    const std::uint8_t* vtable = nullptr;        // streaming.metadata.vtable (after deref)
    const std::uint8_t* store = nullptr;         // streaming.metadata.store (after deref: the store object)
    const std::uint8_t* find_slot = nullptr;     // streaming.metadata.find_slot
    const std::uint8_t* is_resource = nullptr;   // streaming.info.is_resource
    const std::uint8_t* resource_bits = nullptr; // streaming.info.resource_bits (the global holding the array address)
    const std::uint8_t* load_object_memory = nullptr;   // parser.load_object_memory
};

struct Engine {
    void* load = nullptr;                                  // the function the detour replaces
    const std::uint8_t* store = nullptr;                   // the MetaDataStore instance (filter for the shared Load)
    const std::uint32_t* const* resource_bits = nullptr;   // address of the pointer to the resource bit array
    bool ok = false;
    char why[320] = {};
};

// Checks every pinned byte sequence of build_consts.hpp and the call/rip targets against the other anchors, and
// fills `e`. `live`: also require the store's first qword to be the vtable (the constructor has run). Reads only.
bool derive(const Anchors& a, const std::uint8_t* base, std::size_t size, const std::uint8_t* text_lo,
            const std::uint8_t* text_hi, bool live, Engine& e) noexcept;

// ---------------------------------------------------------------- runtime glue
using GateFn = bool (*)() noexcept;   // the single-player guard; substitution only while it returns true

enum class Start : int { active = 0, no_files = 1, refused = 2, failed = 3 };
// Loads and validates <mods_root>\data\ui\ui_content\**\*.zmt, then installs the detour on e.load and publishes the
// table. Every step must succeed before anything is published; on failure everything done so far is undone. A
// second start while active is refused. `report` gets one line.
Start start(const Engine& e, const wchar_t* mods_root, GateFn gate, char* report, std::size_t cap) noexcept;
// Unpublishes and restores the original bytes (shared by failed start and runtime teardown). The trampoline and
// the replacement buffers stay allocated: a thread may still be inside the detour.
void stop(const char* why) noexcept;
bool active() noexcept;

struct Stats {
    std::uint32_t files = 0;           // replacements in the published table
    std::uint32_t substitutions = 0;   // Load calls served from a replacement
    std::uint32_t fallbacks = 0;       // Load calls for a replaced slot that kept the original bytes (reason logged once)
    std::uint32_t calls = 0;           // MetaDataStore Load calls seen while active
    std::uint32_t faults = 0;          // exceptions while deciding (the feature turns itself off on the first)
};
Stats stats() noexcept;

} // namespace g6rt::ui_content
