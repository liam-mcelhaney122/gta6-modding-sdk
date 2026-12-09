// g6ui.dll: Dear ImGui overlay on the host's D3D12 swap chain (see g6ui.h, sdk/runtime/loader/README.md "UI overlay").
//
// Threads: Present runs on the host's presenting thread (the "render thread"); the WndProc on the window's
// thread; start/stop on the runtime's init/shutdown thread. g_lock (a CRITICAL_SECTION, recursive) guards the
// ImGui context, the bound-swap-chain state and the frame registry. Detours check g_active before and after
// taking it, so stop() only has to clear g_active and take the lock once to know no thread draws any more.
#define G6UI_BUILDING 1
#include "g6ui.h"
#include "ui_logic.hpp"

#include "hook.hpp"
#include "../../src/ui_draw_check.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_dx12.h"
#include "backends/imgui_impl_win32.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <memory>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace g6ui {
namespace {

namespace lg = logic;
namespace hook = g6rt::hook;

// COM vtable slots (stable ABI): IDXGISwapChain = IUnknown(3) + IDXGIObject(4) + IDXGIDeviceSubObject(1) + ...
constexpr int kSlotPresent = 8;          // IDXGISwapChain::Present
constexpr int kSlotResizeBuffers = 13;   // IDXGISwapChain::ResizeBuffers
constexpr int kSlotExecute = 10;         // ID3D12CommandQueue::ExecuteCommandLists (IUnknown 3, ID3D12Object 4, DeviceChild 1, 2 tile calls)
constexpr UINT kFrames = 3;              // our command allocators / ImGui frame resources in flight
constexpr UINT kRtvSlots = 16;           // DXGI_MAX_SWAP_CHAIN_BUFFERS
constexpr DWORD kFenceWaitMs = 250;      // a frame whose ring slot is still busy after this is skipped
constexpr ULONGLONG kSwitchAfterMs = 2000;   // another swap chain takes over after the bound one is silent this long
constexpr UINT kMaxCands = 8;

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

// ------------------------------------------------------------------ globals
g6ui_config g_cfg{};
std::atomic<bool> g_active{ false };    // hooks published and overlay running
bool g_published = false;               // start() succeeded (owned by the start/stop thread)

struct Lock {
    CRITICAL_SECTION cs;
    Lock() noexcept { InitializeCriticalSectionAndSpinCount(&cs, 1000); }
    ~Lock() { DeleteCriticalSection(&cs); }
};
Lock g_lockobj;
struct Guard {
    Guard() noexcept { EnterCriticalSection(&g_lockobj.cs); }
    ~Guard() { LeaveCriticalSection(&g_lockobj.cs); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
};

hook::InlineHook g_hooks[3];            // 0 Present, 1 ResizeBuffers, 2 ExecuteCommandLists
void* g_targets[3] = {};
const char* const kHookNames[3] = { "IDXGISwapChain::Present", "IDXGISwapChain::ResizeBuffers", "ID3D12CommandQueue::ExecuteCommandLists" };
PresentFn g_orig_present = nullptr;
ResizeFn g_orig_resize = nullptr;
ExecuteFn g_orig_execute = nullptr;

thread_local int t_internal = 0;        // our own D3D12 calls: the ExecuteCommandLists detour passes them through
thread_local int t_in_frame = 0;        // inside a mod frame callback: widget functions are live

std::atomic<std::uint64_t> s_present{ 0 }, s_resize{ 0 }, s_ecl{ 0 }, s_drawn{ 0 }, s_skipped{ 0 }, s_callbacks{ 0 }, s_gated{ 0 };
std::atomic<std::uint64_t> g_present_seq{ 1 };
char g_last_error[256] = {};

void logf(int level, const char* fmt, ...) noexcept {
    char buf[600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (level >= 2) std::snprintf(g_last_error, sizeof g_last_error, "%s", buf);
    if (g_cfg.log) g_cfg.log(level, buf);
}

template <class T> void release(T*& p) noexcept {
    if (p) { p->Release(); p = nullptr; }
}

// ------------------------------------------------------------------ frame registry
struct Entry {
    g6_ui_id id = 0;
    std::uint32_t flags = 0;
    char name[64] = {};
    g6_ui_frame_fn draw = nullptr;
    void* user = nullptr;
    void* owner = nullptr;
    bool active = true;
    std::uint32_t errors = 0;
    std::uint32_t draw_logs = 0;        // drawing problems logged (rejections, clip repairs): at most kDrawLogs
};
constexpr std::uint32_t kDrawLogs = 5;
std::vector<Entry> g_entries;
g6_ui_id g_next_id = 1;
int g_dispatching = 0;                  // > 0 while callbacks run (entries are only marked inactive then)

void sweep_entries() noexcept {
    if (g_dispatching) return;
    for (std::size_t i = 0; i < g_entries.size();)
        if (!g_entries[i].active) g_entries.erase(g_entries.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
}

// ------------------------------------------------------------------ HUD drawing state (g6_ui_draw_api)
// Touched only on the render thread under g_lock while callbacks run, except the snapshots behind g_snap_lock
// (font metrics and viewport), which text_size/viewport read from any thread.
struct DrawBudget {
    const void* key = nullptr;          // the plugin (owner) or, without one, the frame entry
    std::uint32_t vtx = 0, calls = 0;
    bool over = false;
};
std::vector<DrawBudget> g_budgets;      // this frame's, cleared by draw_frame
const void* g_budget_logged[64] = {};   // plugins whose budget overrun was logged (once each)
struct DrawCtx {
    bool live = false;                  // a frame callback runs (draw calls allowed)
    std::size_t budget = 0;             // index into g_budgets
    std::uint32_t layer = G6_UI_LAYER_BACKGROUND;
    std::uint8_t clips[G6_UI_DRAW_MAX_CLIP_DEPTH] = {};   // layer of each clip rect this callback pushed
    std::uint32_t nclips = 0;
    bool rejected_logged = false;
    g6_ui_id id = 0;
    char name[64] = {};
};
DrawCtx g_dc;
std::atomic<bool> g_draw_outside_logged{ false };
std::atomic<std::uint64_t> s_draw_calls{ 0 }, s_draw_rejected{ 0 }, s_draw_over_budget{ 0 }, s_draw_outside{ 0 }, s_draw_clip_repairs{ 0 };

struct FontMetrics {                    // what ImFont::CalcTextSizeA reads, copied once the atlas is built
    std::vector<float> advance;         // ImFont::IndexAdvanceX
    float fallback = 0.f, font_size = 0.f, default_size = 0.f;
    const void* font = nullptr;
};
struct ViewSnap {
    float w = 0.f, h = 0.f, dpi = 1.f, font = 0.f;
    std::uint64_t frame = 0;
    bool valid = false;
};
g6ui_draw_lists g_last_lists{};        // test API: the layers of the last drawn frame (under g_lock)
SRWLOCK g_snap_lock = SRWLOCK_INIT;
std::shared_ptr<const FontMetrics> g_metrics;
ViewSnap g_view;

// ------------------------------------------------------------------ bound swap chain
struct Bound {
    IDXGISwapChain* sc = nullptr;       // identity only (no reference held)
    HWND hwnd = nullptr;
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    UINT width = 0, height = 0, buffers = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    ID3D12DescriptorHeap* srv_heap = nullptr;
    UINT rtv_inc = 0;
    bool srv_used = false;
    ID3D12CommandAllocator* alloc[kFrames] = {};
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE event = nullptr;
    UINT64 fence_value = 0;
    UINT64 slot_value[kFrames] = {};
    UINT64 render_count = 0;
    bool dx12_backend = false;
    ID3D12Resource* readback = nullptr;
    ULONGLONG last_present_ms = 0;
};
Bound g_b;
ImGuiContext* g_ctx = nullptr;
bool g_win32_backend = false;
HWND g_win32_hwnd = nullptr;
bool g_visible = false;
std::atomic<bool> g_visible_pub{ false };   // g_visible for other threads (g6ui_menu_open)
std::uint32_t g_binds = 0, g_backend_inits = 0, g_queue_source = 0, g_recoveries = 0;
std::uint64_t g_last_draw_cmds = 0;
std::uint64_t g_frame_no = 0;
LARGE_INTEGER g_qpf{}, g_last_frame_qpc{};
IDXGISwapChain* g_rejected[8] = {};     // swap chains that are not D3D12 (GetBuffer(ID3D12Resource) failed)

// pixel probe (tests)
struct Probe {
    bool requested = false, pending = false, done = false;
    UINT x = 0, y = 0;
    UINT64 fence = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::uint32_t rgba = 0;
};
Probe g_probe;

// WndProc subclass
std::atomic<WNDPROC> g_orig_wndproc{ nullptr };
HWND g_wndproc_hwnd = nullptr;
LRESULT CALLBACK ui_wndproc(HWND h, UINT m, WPARAM w, LPARAM l);

// ExecuteCommandLists candidates (queue matching); references held while listed
SRWLOCK g_cand_lock = SRWLOCK_INIT;
struct Cand { ID3D12CommandQueue* q; ID3D12Device* dev; std::uint32_t tid; std::uint64_t seq; };
Cand g_cands[kMaxCands] = {};
UINT g_ncands = 0;
std::atomic<bool> g_want_queue{ false };
std::atomic<ID3D12Device*> g_want_device{ nullptr };   // compare only; nullptr = any device
std::uint32_t g_ambiguous_logs = 0;

void clear_cands() noexcept {
    AcquireSRWLockExclusive(&g_cand_lock);
    for (UINT i = 0; i < g_ncands; ++i) release(g_cands[i].q);
    g_ncands = 0;
    ReleaseSRWLockExclusive(&g_cand_lock);
}

// ------------------------------------------------------------------ ImGui allocator (shared with plugins)
void* imgui_alloc(size_t size, void*) { return std::malloc(size); }
void imgui_free(void* p, void*) { std::free(p); }

// ImGui's recoverable user errors (unbalanced Begin/End, ...): dispatch() reports which callback, this
// says what ImGui found. Rate-limited; ImGui would otherwise printf or assert.
void imgui_error(ImGuiContext*, void*, const char* msg) {
    static std::atomic<std::uint32_t> n{ 0 };
    if (n.fetch_add(1) < 20) logf(2, "ImGui: %s", msg);
}

void imgui_assert(const char* expr, const char* file, int line) {
    static std::atomic<std::uint32_t> n{ 0 };
    if (n.fetch_add(1) < 20) logf(2, "ImGui check failed: %s (%s:%d)", expr, file, line);
}

// ------------------------------------------------------------------ teardown of the bound state
// Waits (bounded) for our submitted work, then releases everything tied to the bound device. With
// wait_gpu == false (device removed) nothing is waited for.
void wait_idle(bool wait_gpu) noexcept {
    if (!wait_gpu || !g_b.fence || !g_b.event || g_b.fence_value == 0) return;
    if (g_b.fence->GetCompletedValue() >= g_b.fence_value) return;
    if (SUCCEEDED(g_b.fence->SetEventOnCompletion(g_b.fence_value, g_b.event)) &&
        WaitForSingleObject(g_b.event, 2000) != WAIT_OBJECT_0)
        logf(2, "GPU did not finish the overlay's last frame within 2 s; releasing its objects anyway");
}

void shutdown_dx12_backend() noexcept {
    if (g_b.dx12_backend && g_ctx) {
        ImGui::SetCurrentContext(g_ctx);
        ImGui_ImplDX12_Shutdown();
    }
    g_b.dx12_backend = false;
    g_b.srv_used = false;
}

void unbind(bool wait_gpu, const char* why) noexcept {
    if (!g_b.sc && !g_b.queue && !g_b.device) return;
    logf(1, "overlay detached from swap chain %p (%s)", static_cast<void*>(g_b.sc), why);
    wait_idle(wait_gpu);
    shutdown_dx12_backend();
    release(g_b.readback);
    for (auto& a : g_b.alloc) release(a);
    release(g_b.list);
    release(g_b.fence);
    if (g_b.event) CloseHandle(g_b.event);
    release(g_b.rtv_heap);
    release(g_b.srv_heap);
    release(g_b.queue);
    release(g_b.device);
    g_probe = Probe{};
    g_b = Bound{};
}

void shutdown_imgui() noexcept {
    if (!g_ctx) return;
    ImGui::SetCurrentContext(g_ctx);
    if (g_win32_backend) ImGui_ImplWin32_Shutdown();
    g_win32_backend = false;
    g_win32_hwnd = nullptr;
    ImGui::DestroyContext(g_ctx);
    g_ctx = nullptr;
    std::shared_ptr<const FontMetrics> old;
    AcquireSRWLockExclusive(&g_snap_lock);
    old = std::move(g_metrics);   // text_size answers G6_E_NOT_IMPLEMENTED again until a new frame
    g_view = ViewSnap{};
    ReleaseSRWLockExclusive(&g_snap_lock);
}

// Restores the window procedure when nobody subclassed after us; otherwise ours stays and passes through.
void restore_wndproc() noexcept {
    if (!g_wndproc_hwnd) return;
    const WNDPROC orig = g_orig_wndproc.load();
    if (IsWindow(g_wndproc_hwnd)) {
        const LONG_PTR cur = GetWindowLongPtrW(g_wndproc_hwnd, GWLP_WNDPROC);
        if (cur == reinterpret_cast<LONG_PTR>(&ui_wndproc)) {
            SetWindowLongPtrW(g_wndproc_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
            g_orig_wndproc.store(nullptr);
            logf(1, "window procedure of %p restored", static_cast<void*>(g_wndproc_hwnd));
        } else {
            logf(2, "window %p was subclassed after the overlay; its procedure stays chained (inactive pass-through)",
                 static_cast<void*>(g_wndproc_hwnd));
            return;   // g_orig_wndproc stays: ui_wndproc keeps forwarding to it
        }
    } else {
        g_orig_wndproc.store(nullptr);
    }
    g_wndproc_hwnd = nullptr;
}

bool install_wndproc(HWND hwnd) noexcept {
    if (g_wndproc_hwnd == hwnd) return true;
    restore_wndproc();
    if (g_wndproc_hwnd) return false;   // could not restore the old one: do not stack a second subclass
    SetLastError(0);
    const LONG_PTR prev = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (!prev) { logf(2, "GetWindowLongPtrW(GWLP_WNDPROC) of %p failed (%lu): no input", static_cast<void*>(hwnd), GetLastError()); return false; }
    g_orig_wndproc.store(reinterpret_cast<WNDPROC>(prev));
    SetLastError(0);
    const LONG_PTR old = SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ui_wndproc));
    if (!old && GetLastError() != 0) {
        g_orig_wndproc.store(nullptr);
        logf(2, "SetWindowLongPtrW(GWLP_WNDPROC) on %p failed (%lu): no input", static_cast<void*>(hwnd), GetLastError());
        return false;
    }
    if (old != prev) g_orig_wndproc.store(reinterpret_cast<WNDPROC>(old));
    g_wndproc_hwnd = hwnd;
    logf(1, "input: window %p subclassed (toggle key VK 0x%02X)", static_cast<void*>(hwnd), g_cfg.toggle_vk);
    return true;
}

// ------------------------------------------------------------------ ImGui setup
bool ensure_context(HWND hwnd) noexcept {
    if (!g_ctx) {
        IMGUI_CHECKVERSION();
        ImGui::SetAllocatorFunctions(imgui_alloc, imgui_free, nullptr);
        g6_imgui_assert_hook = imgui_assert;
        g_ctx = ImGui::CreateContext();
        if (!g_ctx) return false;
        ImGui::SetCurrentContext(g_ctx);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;   // nothing written into the game folder
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigErrorRecovery = true;
        io.ConfigErrorRecoveryEnableAssert = false;
        io.ConfigErrorRecoveryEnableDebugLog = false;   // reported through imgui_error instead (ImGui would printf)
        io.ConfigErrorRecoveryEnableTooltip = false;
        g_ctx->ErrorCallback = imgui_error;
        ImGui::StyleColorsDark();
    }
    ImGui::SetCurrentContext(g_ctx);
    if (g_win32_backend && g_win32_hwnd != hwnd) {
        ImGui_ImplWin32_Shutdown();
        g_win32_backend = false;
    }
    if (!g_win32_backend) {
        if (!ImGui_ImplWin32_Init(hwnd)) { logf(3, "ImGui_ImplWin32_Init failed"); return false; }
        g_win32_backend = true;
        g_win32_hwnd = hwnd;
    }
    return true;
}

void srv_alloc(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    // The 1.91 backend allocates exactly one descriptor (the font texture); the heap has one slot.
    IM_ASSERT(!g_b.srv_used);
    g_b.srv_used = true;
    *cpu = info->SrvDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    *gpu = info->SrvDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
}
void srv_free(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_GPU_DESCRIPTOR_HANDLE) { g_b.srv_used = false; }

bool init_dx12_backend() noexcept {
    ImGui_ImplDX12_InitInfo ii;
    ii.Device = g_b.device;
    ii.CommandQueue = g_b.queue;
    ii.NumFramesInFlight = static_cast<int>(kFrames);
    ii.RTVFormat = g_b.format;
    ii.DSVFormat = DXGI_FORMAT_UNKNOWN;
    ii.SrvDescriptorHeap = g_b.srv_heap;
    ii.SrvDescriptorAllocFn = srv_alloc;
    ii.SrvDescriptorFreeFn = srv_free;
    if (!ImGui_ImplDX12_Init(&ii)) { logf(3, "ImGui_ImplDX12_Init failed"); return false; }
    g_b.dx12_backend = true;
    g_b.render_count = 0;   // the backend's frame index restarts with it
    ++g_backend_inits;
    return true;
}

// ------------------------------------------------------------------ binding
bool is_rejected(IDXGISwapChain* sc) noexcept {
    for (auto* r : g_rejected) if (r == sc) return true;
    return false;
}
void reject(IDXGISwapChain* sc, const char* why) noexcept {
    for (auto*& r : g_rejected) if (!r) { r = sc; break; }
    logf(2, "swap chain %p ignored: %s", static_cast<void*>(sc), why);
}

// The command queue the swap chain presents on. Fills `out` with a reference, or returns false (not yet).
bool find_queue(IDXGISwapChain3* sc, ID3D12CommandQueue** out) noexcept {
    *out = nullptr;
    if (g_cfg.queue_source == G6UI_QUEUE_AUTO) {
        ID3D12CommandQueue* q = nullptr;
        // DXGI hands back the object the swap chain was created with (for D3D12: the command queue).
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&q))) && q) {
            const D3D12_COMMAND_QUEUE_DESC d = q->GetDesc();
            if (d.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                *out = q;
                g_queue_source = 1;
                return true;
            }
            q->Release();
        }
    }
    // ExecuteCommandLists match: ask the detour for candidates, decide on a later Present.
    if (!g_want_queue.load()) {
        ID3D12Device* dev = nullptr;
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) && dev) {
            g_want_device.store(dev);
            dev->Release();   // compare only
        } else {
            g_want_device.store(nullptr);
        }
        g_want_queue.store(true);
        return false;
    }
    AcquireSRWLockExclusive(&g_cand_lock);
    lg::QueueCand view[kMaxCands] = {};
    ID3D12Device* want = g_want_device.load();
    for (UINT i = 0; i < g_ncands; ++i)
        view[i] = { g_cands[i].q, (!want || g_cands[i].dev == want) ? 1u : 0u, g_cands[i].tid, g_cands[i].seq };
    const int pick = lg::choose_queue(view, g_ncands, GetCurrentThreadId(), g_present_seq.load());
    if (pick >= 0) {
        *out = g_cands[pick].q;
        g_cands[pick].q = nullptr;   // reference moves to the caller
    }
    ReleaseSRWLockExclusive(&g_cand_lock);
    if (pick == lg::kQueueAmbiguous && g_ambiguous_logs++ < 5)
        logf(2, "several DIRECT queues executed on other threads since the last Present; waiting for a frame that singles one out");
    if (pick < 0) return false;
    g_want_queue.store(false);
    clear_cands();
    g_queue_source = 2;
    return true;
}

bool create_objects() noexcept {
    HRESULT hr;
    D3D12_DESCRIPTOR_HEAP_DESC rd{ D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvSlots, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    if (FAILED(hr = g_b.device->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&g_b.rtv_heap)))) { logf(3, "RTV heap: 0x%08lX", hr); return false; }
    g_b.rtv_inc = g_b.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_DESCRIPTOR_HEAP_DESC sd{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    if (FAILED(hr = g_b.device->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&g_b.srv_heap)))) { logf(3, "SRV heap: 0x%08lX", hr); return false; }
    for (auto& a : g_b.alloc)
        if (FAILED(hr = g_b.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) { logf(3, "allocator: 0x%08lX", hr); return false; }
    if (FAILED(hr = g_b.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_b.alloc[0], nullptr, IID_PPV_ARGS(&g_b.list)))) {
        logf(3, "command list: 0x%08lX", hr);
        return false;
    }
    g_b.list->Close();
    if (FAILED(hr = g_b.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_b.fence)))) { logf(3, "fence: 0x%08lX", hr); return false; }
    g_b.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return g_b.event != nullptr;
}

// Binds the overlay to `sc` (identity, queue, device, our objects, ImGui backends, WndProc).
// False: not now (no queue yet) or refused; the frame is not drawn.
bool bind(IDXGISwapChain* sc, IDXGISwapChain3* sc3, const DXGI_SWAP_CHAIN_DESC1& d, HWND hwnd) noexcept {
    ID3D12Resource* probe_buffer = nullptr;
    if (FAILED(sc3->GetBuffer(0, IID_PPV_ARGS(&probe_buffer)))) { reject(sc, "GetBuffer(ID3D12Resource) failed: not a D3D12 swap chain"); return false; }
    probe_buffer->Release();
    ID3D12CommandQueue* q = nullptr;
    if (!find_queue(sc3, &q)) return false;
    unbind(true, "another swap chain");
    g_b.sc = sc;
    g_b.hwnd = hwnd;
    g_b.queue = q;
    if (FAILED(q->GetDevice(IID_PPV_ARGS(&g_b.device)))) { logf(3, "queue GetDevice failed"); unbind(false, "no device"); return false; }
    g_b.width = d.Width;
    g_b.height = d.Height;
    g_b.buffers = d.BufferCount;
    g_b.format = d.Format;
    if (!create_objects() || !ensure_context(hwnd)) { unbind(true, "object creation failed"); return false; }
    if (!init_dx12_backend()) { unbind(true, "backend init failed"); return false; }
    install_wndproc(hwnd);
    ++g_binds;
    logf(1, "overlay bound: swap chain %p, window %p, %ux%u format %d, %u buffers, queue %p (%s), device %p",
         static_cast<void*>(sc), static_cast<void*>(hwnd), d.Width, d.Height, static_cast<int>(d.Format), d.BufferCount,
         static_cast<void*>(q), g_queue_source == 1 ? "swap chain's own queue" : "ExecuteCommandLists match",
         static_cast<void*>(g_b.device));
    return true;
}

// ------------------------------------------------------------------ drawing
const char* vk_name(std::uint32_t vk) noexcept {
    static char buf[64];
    const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    LONG lp = static_cast<LONG>(sc << 16);
    if (vk == VK_INSERT || vk == VK_DELETE || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT) lp |= 1 << 24;
    if (!GetKeyNameTextA(lp, buf, sizeof buf)) std::snprintf(buf, sizeof buf, "VK 0x%02X", vk);
    return buf;
}

int call_seh(g6_ui_frame_fn fn, const g6_ui_frame* f, void* user, DWORD* code) noexcept {
    __try {
        fn(f, user);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = GetExceptionCode();
        return 0;
    }
}

void draw_begin_callback(const Entry& e);
void draw_end_callback() noexcept;
void draw_frame_start(HWND hwnd, std::uint64_t frame_no);

void dispatch(const g6_ui_frame& fr, bool visible, bool gate_open) {
    ++g_dispatching;
    for (std::size_t i = 0; i < g_entries.size(); ++i) {
        if (!g_entries[i].active) continue;
        if (!visible && !(g_entries[i].flags & G6_UI_FRAME_ALWAYS)) continue;
        if (!gate_open) continue;
        const g6_ui_id id = g_entries[i].id;
        const g6_ui_frame_fn fn = g_entries[i].draw;
        void* const user = g_entries[i].user;
        ImGui::PushID(static_cast<int>(id));
        ImGuiErrorRecoveryState before;
        ImGui::ErrorRecoveryStoreState(&before);
        DWORD code = 0;
        draw_begin_callback(g_entries[i]);
        t_in_frame = 1;
        const int ok = call_seh(fn, &fr, user, &code);
        t_in_frame = 0;
        draw_end_callback();
        s_callbacks.fetch_add(1);
        ImGuiErrorRecoveryState after;
        ImGui::ErrorRecoveryStoreState(&after);
        const bool unbalanced = std::memcmp(&before, &after, sizeof before) != 0;
        if (unbalanced) ImGui::ErrorRecoveryTryToRecoverState(&before);
        ImGui::PopID();
        Entry* e = nullptr;   // re-find: the callback may have registered (vector growth) or unregistered
        for (auto& x : g_entries) if (x.id == id) e = &x;
        if (unbalanced) {
            ++g_recoveries;
            if (e && e->errors++ < 5)
                logf(2, "ui frame '%s' left ImGui scopes open (begin/end, tree, tab, push); repaired", e->name);
        }
        if (!ok) {
            ++g_recoveries;
            if (e) {
                logf(3, "ui frame '%s' raised exception 0x%08lX; it is unregistered", e->name, code);
                e->active = false;
            }
        }
    }
    --g_dispatching;
    sweep_entries();
}

void status_window(bool gate_open, const char* why) {
    ImGui::SetNextWindowPos(ImVec2(16, 16), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.85f);
    if (ImGui::Begin("gta6mod", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
        std::size_t n = 0;
        for (const auto& e : g_entries) n += e.active ? 1 : 0;
        ImGui::Text("gta6mod overlay (Dear ImGui %s) - %s hides", IMGUI_VERSION, vk_name(g_cfg.toggle_vk));
        ImGui::Text("%zu mod UI(s) registered", n);
        if (!gate_open) ImGui::TextColored(ImVec4(1.f, 0.4f, 0.3f, 1.f), "mod UIs paused: %s", why);
    }
    ImGui::End();
}

bool format_is_8bit_rgba(DXGI_FORMAT f) noexcept {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM ||
           f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    return b;
}

void draw_frame(IDXGISwapChain3* sc3) {
    bool any_always = false;
    for (const auto& e : g_entries) if (e.active && (e.flags & G6_UI_FRAME_ALWAYS)) any_always = true;
    const bool visible = g_visible;
    if (!visible && !any_always && !g_probe.requested) return;

    const UINT slot = static_cast<UINT>(g_b.render_count % kFrames);
    if (g_b.fence->GetCompletedValue() < g_b.slot_value[slot]) {
        g_b.fence->SetEventOnCompletion(g_b.slot_value[slot], g_b.event);
        if (WaitForSingleObject(g_b.event, kFenceWaitMs) != WAIT_OBJECT_0) { s_skipped.fetch_add(1); return; }
    }

    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO& io = ImGui::GetIO();
    ImGuiContext& g = *g_ctx;
    ImGui_ImplDX12_NewFrame();
    const int queued_before = g.InputEventsQueue.Size;
    ImGui_ImplWin32_NewFrame();
    // The Win32 backend works in client pixels; DXGI stretches the back buffer over the client area.
    RECT rc{};
    GetClientRect(g_b.hwnd, &rc);
    const UINT cw = static_cast<UINT>(rc.right - rc.left), ch = static_cast<UINT>(rc.bottom - rc.top);
    for (int i = queued_before; i < g.InputEventsQueue.Size; ++i) {   // events NewFrame itself added (cursor fallback)
        ImGuiInputEvent& ev = g.InputEventsQueue[i];
        if (ev.Type == ImGuiInputEventType_MousePos && ev.MousePos.PosX != -FLT_MAX) {
            ev.MousePos.PosX = lg::client_to_bb(ev.MousePos.PosX, cw, g_b.width);
            ev.MousePos.PosY = lg::client_to_bb(ev.MousePos.PosY, ch, g_b.height);
        }
    }
    io.DisplaySize = ImVec2(static_cast<float>(g_b.width), static_cast<float>(g_b.height));
    io.DisplayFramebufferScale = ImVec2(1.f, 1.f);
    io.MouseDrawCursor = visible;
    if (visible) io.ConfigFlags &= ~(ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard);
    else io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
    const float scale = static_cast<float>(g_b.height) / 1080.f;
    io.FontGlobalScale = scale > 1.f ? static_cast<float>(static_cast<int>(scale * 4.f + 0.5f)) / 4.f : 1.f;
    ImGui::NewFrame();

    char why[200] = "open";
    const bool gate_open = g_cfg.gate ? g_cfg.gate(why, sizeof why) != 0 : true;
    if (!gate_open) s_gated.fetch_add(1);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    g6_ui_frame fr{};
    fr.size = sizeof fr;
    fr.menu_open = visible ? 1u : 0u;
    fr.display_w = io.DisplaySize.x;
    fr.display_h = io.DisplaySize.y;
    fr.delta_s = g_last_frame_qpc.QuadPart && g_qpf.QuadPart
                     ? static_cast<float>(static_cast<double>(now.QuadPart - g_last_frame_qpc.QuadPart) / static_cast<double>(g_qpf.QuadPart))
                     : 0.f;
    fr.frame = g_frame_no++;
    g_last_frame_qpc = now;
    draw_frame_start(g_b.hwnd, fr.frame);
    dispatch(fr, visible, gate_open);
    if (visible) status_window(gate_open, why);
    ImDrawList* const layers[2] = { ImGui::GetBackgroundDrawList(), ImGui::GetForegroundDrawList() };
    ImGui::Render();
    ImDrawData* dd = ImGui::GetDrawData();
    g_last_lists.size = sizeof g_last_lists;
    g_last_lists.valid = 1;
    for (int k = 0; k < 2; ++k) {
        g6ui_draw_list_info& li = g_last_lists.layer[k];
        li = g6ui_draw_list_info{};
        li.vtx_count = static_cast<std::uint32_t>(layers[k]->VtxBuffer.Size);
        li.idx_count = static_cast<std::uint32_t>(layers[k]->IdxBuffer.Size);
        for (const ImDrawCmd& c : layers[k]->CmdBuffer) {
            if (c.ElemCount == 0) continue;
            ++li.cmd_count;
            if (li.nclips < 16) {
                float* r = li.clip[li.nclips++];
                r[0] = c.ClipRect.x; r[1] = c.ClipRect.y; r[2] = c.ClipRect.z; r[3] = c.ClipRect.w;
            }
        }
    }
    std::uint64_t cmds = 0;
    for (int i = 0; i < dd->CmdListsCount; ++i) cmds += static_cast<std::uint64_t>(dd->CmdLists[i]->CmdBuffer.Size);
    g_last_draw_cmds = cmds;
    const bool probe = g_probe.requested && g_probe.x < g_b.width && g_probe.y < g_b.height && format_is_8bit_rgba(g_b.format);
    if ((dd->TotalVtxCount == 0 && !probe) || dd->DisplaySize.x <= 0.f || dd->DisplaySize.y <= 0.f) return;

    ID3D12Resource* bb = nullptr;
    const UINT index = sc3->GetCurrentBackBufferIndex();
    if (index >= kRtvSlots || FAILED(sc3->GetBuffer(index, IID_PPV_ARGS(&bb)))) { s_skipped.fetch_add(1); return; }
    if (probe && !g_b.readback) {
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0 };
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        g_b.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                            IID_PPV_ARGS(&g_b.readback));
    }
    ID3D12CommandAllocator* alloc = g_b.alloc[slot];
    alloc->Reset();
    g_b.list->Reset(alloc, nullptr);
    const D3D12_RESOURCE_BARRIER to_rt = transition(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    g_b.list->ResourceBarrier(1, &to_rt);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_b.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(index) * g_b.rtv_inc;
    g_b.device->CreateRenderTargetView(bb, nullptr, rtv);
    g_b.list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = { g_b.srv_heap };
    g_b.list->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(dd, g_b.list);
    const bool do_probe = probe && g_b.readback;
    if (do_probe) {
        const D3D12_RESOURCE_BARRIER to_src = transition(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        g_b.list->ResourceBarrier(1, &to_src);
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = g_b.readback;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint = { g_b.format, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT };
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = bb;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = 0;
        const D3D12_BOX box{ g_probe.x, g_probe.y, 0, g_probe.x + 1, g_probe.y + 1, 1 };
        g_b.list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        const D3D12_RESOURCE_BARRIER back = transition(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        g_b.list->ResourceBarrier(1, &back);
    } else {
        const D3D12_RESOURCE_BARRIER back = transition(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        g_b.list->ResourceBarrier(1, &back);
    }
    const HRESULT closed = g_b.list->Close();
    bb->Release();
    if (FAILED(closed)) { logf(3, "overlay command list Close failed 0x%08lX", closed); s_skipped.fetch_add(1); return; }
    ID3D12CommandList* lists[] = { g_b.list };
    g_b.queue->ExecuteCommandLists(1, lists);   // t_internal: the detour passes it through
    g_b.queue->Signal(g_b.fence, ++g_b.fence_value);
    g_b.slot_value[slot] = g_b.fence_value;
    ++g_b.render_count;
    s_drawn.fetch_add(1);
    if (do_probe) {
        g_probe.requested = false;
        g_probe.pending = true;
        g_probe.fence = g_b.fence_value;
        g_probe.format = g_b.format;
    }
}

// One Present of `sc` while active, under g_lock.
void on_present(IDXGISwapChain* sc) {
    if (is_rejected(sc)) return;
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(sc->QueryInterface(IID_PPV_ARGS(&sc3))) || !sc3) return;
    DXGI_SWAP_CHAIN_DESC1 d{};
    HWND hwnd = nullptr;
    sc3->GetDesc1(&d);
    sc3->GetHwnd(&hwnd);
    const ULONGLONG now = GetTickCount64();
    if (g_b.sc && g_b.sc != sc) {
        // A window has one flip-model swap chain at a time: a new one on the bound window replaces it.
        if (hwnd == g_b.hwnd) unbind(true, "a new swap chain on the same window");
        else if (now - g_b.last_present_ms < kSwitchAfterMs) { sc3->Release(); return; }   // not the bound one
        else unbind(true, "the bound swap chain stopped presenting");
    }
    if (g_b.sc == sc && g_b.hwnd != hwnd) unbind(true, "window changed");
    if (g_b.device && g_b.device->GetDeviceRemovedReason() != S_OK) {
        logf(3, "device removed (0x%08lX); overlay detached until a new swap chain presents", g_b.device->GetDeviceRemovedReason());
        unbind(false, "device removed");
        sc3->Release();
        return;
    }
    if (!g_b.sc) {
        if (!hwnd || !bind(sc, sc3, d, hwnd)) { s_skipped.fetch_add(1); sc3->Release(); return; }
    }
    g_b.last_present_ms = now;
    if (d.Width != g_b.width || d.Height != g_b.height || d.Format != g_b.format || d.BufferCount != g_b.buffers) {
        logf(1, "swap chain resized: %ux%u format %d -> %ux%u format %d, %u buffers", g_b.width, g_b.height,
             static_cast<int>(g_b.format), d.Width, d.Height, static_cast<int>(d.Format), d.BufferCount);
        const bool fmt = d.Format != g_b.format;
        g_b.width = d.Width;
        g_b.height = d.Height;
        g_b.buffers = d.BufferCount;
        if (fmt) {
            wait_idle(true);
            shutdown_dx12_backend();
            g_b.format = d.Format;
            if (!init_dx12_backend()) { unbind(true, "backend re-init failed"); sc3->Release(); return; }
        }
    }
    if (g_b.width && g_b.height) draw_frame(sc3);
    sc3->Release();
}

// ------------------------------------------------------------------ detours
HRESULT STDMETHODCALLTYPE present_detour(IDXGISwapChain* sc, UINT sync, UINT flags) {
    s_present.fetch_add(1, std::memory_order_relaxed);
    if (sc && g_active.load(std::memory_order_acquire) && !(flags & DXGI_PRESENT_TEST)) {
        Guard lk;
        if (g_active.load()) {
            t_internal = 1;
            on_present(sc);
            t_internal = 0;
            g_present_seq.fetch_add(1);
        }
    }
    return g_orig_present(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE resize_detour(IDXGISwapChain* sc, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    s_resize.fetch_add(1, std::memory_order_relaxed);
    if (sc && g_active.load(std::memory_order_acquire)) {
        Guard lk;
        if (g_active.load() && g_b.sc == sc) wait_idle(true);   // our commands referenced the old buffers
    }
    return g_orig_resize(sc, count, w, h, fmt, flags);
}

void note_queue(ID3D12CommandQueue* q) noexcept {
    const D3D12_COMMAND_QUEUE_DESC d = q->GetDesc();
    if (d.Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
    ID3D12Device* dev = nullptr;
    if (SUCCEEDED(q->GetDevice(IID_PPV_ARGS(&dev))) && dev) dev->Release();   // compare only; the queue keeps it alive
    const std::uint32_t tid = GetCurrentThreadId();
    const std::uint64_t seq = g_present_seq.load();
    AcquireSRWLockExclusive(&g_cand_lock);
    bool found = false;
    for (UINT i = 0; i < g_ncands; ++i)
        if (g_cands[i].q == q) { g_cands[i].tid = tid; g_cands[i].seq = seq; found = true; }
    if (!found && g_ncands < kMaxCands) {
        q->AddRef();
        g_cands[g_ncands++] = { q, dev, tid, seq };
    }
    ReleaseSRWLockExclusive(&g_cand_lock);
}

void STDMETHODCALLTYPE execute_detour(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists) {
    s_ecl.fetch_add(1, std::memory_order_relaxed);
    if (q && !t_internal && g_want_queue.load(std::memory_order_relaxed) && g_active.load(std::memory_order_relaxed)) note_queue(q);
    g_orig_execute(q, n, lists);
}

LRESULT CALLBACK ui_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    const WNDPROC orig = g_orig_wndproc.load();
    auto forward = [&]() -> LRESULT { return orig ? CallWindowProcW(orig, h, m, w, l) : DefWindowProcW(h, m, w, l); };
    if (!g_active.load(std::memory_order_acquire)) return forward();
    const lg::Msg cls = lg::classify(m, static_cast<std::uint64_t>(w), static_cast<std::int64_t>(l), g_cfg.toggle_vk);
    if (cls == lg::Msg::other) return forward();
    lg::Action act;
    LRESULT handled = 0;
    {
        Guard lk;
        if (!g_active.load()) return forward();
        act = lg::decide(g_visible, cls);
        g_visible_pub.store(g_visible, std::memory_order_relaxed);
        if (act.toggled) logf(0, "menu %s", g_visible ? "shown" : "hidden");
        if (g_ctx && g_win32_backend && h == g_win32_hwnd) {
            ImGui::SetCurrentContext(g_ctx);
            if (act.release) {
                ImGui::GetIO().AddFocusEvent(false);   // drops held keys and mouse buttons
                if (GetCapture() == h) ReleaseCapture();
            }
            if (act.to_imgui) {
                LPARAM l2 = l;
                if (m == WM_MOUSEMOVE && g_b.width && g_b.height) {   // client pixels -> back-buffer pixels
                    RECT rc{};
                    GetClientRect(h, &rc);
                    const float x = lg::client_to_bb(static_cast<float>(static_cast<short>(LOWORD(l))), static_cast<std::uint32_t>(rc.right), g_b.width);
                    const float y = lg::client_to_bb(static_cast<float>(static_cast<short>(HIWORD(l))), static_cast<std::uint32_t>(rc.bottom), g_b.height);
                    l2 = MAKELPARAM(static_cast<short>(x), static_cast<short>(y));
                }
                handled = ImGui_ImplWin32_WndProcHandler(h, m, w, l2);
            }
        }
    }
    if (cls == lg::Msg::set_cursor && act.to_imgui && handled) return TRUE;
    if (act.swallow) return act.def_proc ? DefWindowProcW(h, m, w, l) : 0;
    return forward();
}

// ------------------------------------------------------------------ entry points (dummy swap chain)
bool module_of(const void* p, wchar_t* name, std::size_t cap, HMODULE* mod) noexcept {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(p), &m) || !m)
        return false;
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(m, path, MAX_PATH);
    const wchar_t* base = std::wcsrchr(path, L'\\');
    std::swprintf(name, cap, L"%ls", base ? base + 1 : path);
    if (mod) *mod = m;
    return true;
}

LRESULT CALLBACK dummy_proc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

// Reads Present/ResizeBuffers from a dummy swap chain's vtable and ExecuteCommandLists from a dummy queue's,
// then checks that they lie in dxgi.dll and in a D3D12 runtime module.
bool find_targets() noexcept {
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    wchar_t cls[64];
    std::swprintf(cls, 64, L"g6ui_dummy_%lu", GetCurrentProcessId());
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = dummy_proc;
    wc.hInstance = inst;
    wc.lpszClassName = cls;
    const ATOM atom = RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, cls, L"g6ui", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
    bool ok = false;
    IDXGIFactory4* factory = nullptr;
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDXGISwapChain1* sc1 = nullptr;
    const char* adapter = "default adapter";
    do {
        if (!hwnd) { logf(3, "dummy window: CreateWindowExW failed (%lu)", GetLastError()); break; }
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr)) { logf(3, "CreateDXGIFactory1 failed 0x%08lX", hr); break; }
        hr = D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
        if (FAILED(hr)) {
            IDXGIAdapter* warp = nullptr;
            if (SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) {
                hr = D3D12CreateDevice(warp, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
                warp->Release();
                adapter = "WARP";
            }
            if (FAILED(hr)) { logf(3, "D3D12CreateDevice failed 0x%08lX (default and WARP)", hr); break; }
        }
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(hr = device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) { logf(3, "dummy queue 0x%08lX", hr); break; }
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = 64;
        sd.Height = 64;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (FAILED(hr = factory->CreateSwapChainForHwnd(queue, hwnd, &sd, nullptr, nullptr, &sc1))) { logf(3, "dummy swap chain 0x%08lX", hr); break; }
        void** svt = *reinterpret_cast<void***>(sc1);
        void** qvt = *reinterpret_cast<void***>(queue);
        g_targets[0] = svt[kSlotPresent];
        g_targets[1] = svt[kSlotResizeBuffers];
        g_targets[2] = qvt[kSlotExecute];
        const HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
        wchar_t m0[MAX_PATH], m1[MAX_PATH], m2[MAX_PATH];
        HMODULE h0 = nullptr, h1 = nullptr, h2 = nullptr;
        if (!module_of(g_targets[0], m0, MAX_PATH, &h0) || !module_of(g_targets[1], m1, MAX_PATH, &h1) ||
            !module_of(g_targets[2], m2, MAX_PATH, &h2)) {
            logf(3, "a swap chain or queue entry point is not inside a loaded module (vtable replaced by someone?)");
            break;
        }
        if (h0 != dxgi || h1 != dxgi) {
            logf(3, "Present/ResizeBuffers are in %ls / %ls, not dxgi.dll (vtable replaced by another overlay?); refusing", m0, m1);
            break;
        }
        if (_wcsnicmp(m2, L"d3d12", 5) != 0) {
            logf(3, "ExecuteCommandLists is in %ls, not a D3D12 runtime module; refusing", m2);
            break;
        }
        logf(1, "entry points (dummy device on %s): Present %p, ResizeBuffers %p in dxgi.dll; ExecuteCommandLists %p in %ls",
             adapter, g_targets[0], g_targets[1], g_targets[2], m2);
        ok = true;
    } while (false);
    release(sc1);
    release(queue);
    release(device);
    release(factory);
    if (hwnd) DestroyWindow(hwnd);
    if (atom) UnregisterClassW(cls, inst);
    return ok;
}

// ------------------------------------------------------------------ hooks
bool hooks_created = false;

bool create_hooks() noexcept {
    if (hooks_created) return true;
    void* const detours[3] = { reinterpret_cast<void*>(&present_detour), reinterpret_cast<void*>(&resize_detour),
                               reinterpret_cast<void*>(&execute_detour) };
    for (int i = 0; i < 3; ++i) {
        char err[256] = {};
        hook::Options opt;
        if (!g_hooks[i].create(g_targets[i], detours[i], opt, err, sizeof err)) {
            logf(3, "%s hook not prepared: %s", kHookNames[i], err);
            for (int k = 0; k < i; ++k) g_hooks[k].release_unsafe();   // never enabled: nothing can be inside
            return false;
        }
    }
    g_orig_present = reinterpret_cast<PresentFn>(g_hooks[0].original());
    g_orig_resize = reinterpret_cast<ResizeFn>(g_hooks[1].original());
    g_orig_execute = reinterpret_cast<ExecuteFn>(g_hooks[2].original());
    hooks_created = true;
    return true;
}

void disable_hooks(int upto) noexcept {
    for (int k = upto - 1; k >= 0; --k) {
        char err[256] = {};
        if (!g_hooks[k].enabled()) continue;
        if (g_hooks[k].disable(err, sizeof err)) logf(1, "%s hook removed (original bytes restored)", kHookNames[k]);
        else logf(3, "%s hook removal failed: %s (left installed, pass-through)", kHookNames[k], err);
    }
}

// ------------------------------------------------------------------ C ABI (g6_ui_api)
ImGuiWindowFlags window_flags(std::uint32_t f) noexcept {
    ImGuiWindowFlags r = ImGuiWindowFlags_None;
    if (f & G6_UI_WINDOW_NO_TITLE_BAR) r |= ImGuiWindowFlags_NoTitleBar;
    if (f & G6_UI_WINDOW_NO_RESIZE) r |= ImGuiWindowFlags_NoResize;
    if (f & G6_UI_WINDOW_NO_MOVE) r |= ImGuiWindowFlags_NoMove;
    if (f & G6_UI_WINDOW_NO_COLLAPSE) r |= ImGuiWindowFlags_NoCollapse;
    if (f & G6_UI_WINDOW_AUTO_RESIZE) r |= ImGuiWindowFlags_AlwaysAutoResize;
    if (f & G6_UI_WINDOW_NO_BACKGROUND) r |= ImGuiWindowFlags_NoBackground;
    if (f & G6_UI_WINDOW_NO_INPUTS) r |= ImGuiWindowFlags_NoInputs;
    return r;
}

bool live() noexcept { return t_in_frame && g_ctx; }

g6_status register_owned(const g6_ui_frame_desc* desc, void* owner, g6_ui_id* out) noexcept {
    if (!desc || desc->size < sizeof(g6_ui_frame_desc) || !desc->draw) return G6_E_INVALID_ARG;
    Guard lk;
    try {
        Entry e;
        e.id = g_next_id++;
        e.flags = desc->flags;
        std::snprintf(e.name, sizeof e.name, "%s", desc->name ? desc->name : "ui");
        e.draw = desc->draw;
        e.user = desc->user;
        e.owner = owner;
        g_entries.push_back(e);
        if (out) *out = e.id;
        logf(0, "ui frame '%s' registered (id %u%s)", e.name, e.id, (e.flags & G6_UI_FRAME_ALWAYS) ? ", always" : "");
    } catch (...) {
        return G6_E_INTERNAL;
    }
    return G6_OK;
}

g6_status G6_CALL api_frame_register(const g6_ui_frame_desc* desc, g6_ui_id* out) { return register_owned(desc, nullptr, out); }
g6_status G6_CALL api_frame_unregister(g6_ui_id id) {
    Guard lk;   // recursive: a callback may unregister itself
    for (auto& e : g_entries)
        if (e.id == id && e.active) { e.active = false; sweep_entries(); return G6_OK; }
    return G6_E_INVALID_ARG;
}
g6_status G6_CALL api_imgui_info(g6_ui_imgui_info* out) {
    if (!out || out->size < sizeof(g6_ui_imgui_info)) return G6_E_INVALID_ARG;
    out->version_num = IMGUI_VERSION_NUM;
    out->version = IMGUI_VERSION;
    out->sizeof_io = sizeof(ImGuiIO);
    out->sizeof_style = sizeof(ImGuiStyle);
    out->sizeof_vec2 = sizeof(ImVec2);
    out->sizeof_vec4 = sizeof(ImVec4);
    out->sizeof_draw_vert = sizeof(ImDrawVert);
    out->sizeof_draw_idx = sizeof(ImDrawIdx);
    out->context = g_ctx;
    out->alloc_fn = imgui_alloc;
    out->free_fn = imgui_free;
    out->alloc_user = nullptr;
    return g_ctx ? G6_OK : G6_E_NOT_IMPLEMENTED;
}

int32_t G6_CALL w_begin(const char* title, int32_t* open, std::uint32_t flags) {
    if (!live() || !title) return 0;
    bool o = open ? *open != 0 : true;
    const bool r = ImGui::Begin(title, open ? &o : nullptr, window_flags(flags));
    if (open) *open = o ? 1 : 0;
    return r ? 1 : 0;
}
void G6_CALL w_end(void) { if (live()) ImGui::End(); }
void G6_CALL w_next_pos(float x, float y, std::uint32_t cond) {
    if (live()) ImGui::SetNextWindowPos(ImVec2(x, y), cond == G6_UI_COND_FIRST_USE ? ImGuiCond_FirstUseEver : ImGuiCond_Always);
}
void G6_CALL w_next_size(float wd, float ht, std::uint32_t cond) {
    if (live()) ImGui::SetNextWindowSize(ImVec2(wd, ht), cond == G6_UI_COND_FIRST_USE ? ImGuiCond_FirstUseEver : ImGuiCond_Always);
}
void G6_CALL w_text(const char* t) { if (live() && t) ImGui::TextUnformatted(t); }
void G6_CALL w_text_colored(float r, float g, float b, float a, const char* t) {
    if (!live() || !t) return;
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(r, g, b, a));
    ImGui::TextUnformatted(t);
    ImGui::PopStyleColor();
}
int32_t G6_CALL w_button(const char* label) { return live() && label && ImGui::Button(label) ? 1 : 0; }
int32_t G6_CALL w_checkbox(const char* label, int32_t* v) {
    if (!live() || !label || !v) return 0;
    bool b = *v != 0;
    const bool c = ImGui::Checkbox(label, &b);
    *v = b ? 1 : 0;
    return c ? 1 : 0;
}
int32_t G6_CALL w_slider_int(const char* label, int32_t* v, int32_t lo, int32_t hi) {
    if (!live() || !label || !v) return 0;
    int x = *v;
    const bool c = ImGui::SliderInt(label, &x, lo, hi);
    *v = x;
    return c ? 1 : 0;
}
int32_t G6_CALL w_slider_float(const char* label, float* v, float lo, float hi, const char* fmt) {
    return live() && label && v && ImGui::SliderFloat(label, v, lo, hi, fmt ? fmt : "%.3f") ? 1 : 0;
}
int32_t G6_CALL w_input_text(const char* label, char* buf, size_t cap) {
    if (!live() || !label || !buf || cap == 0) return 0;
    if (cap > INT_MAX) cap = INT_MAX;
    buf[cap - 1] = 0;
    return ImGui::InputText(label, buf, cap) ? 1 : 0;
}
int32_t G6_CALL w_combo(const char* label, int32_t* cur, const char* const* items, int32_t count) {
    if (!live() || !label || !cur || count < 0 || (count > 0 && !items)) return 0;
    for (int32_t i = 0; i < count; ++i) if (!items[i]) return 0;
    int x = *cur;
    const bool c = ImGui::Combo(label, &x, items, count);
    *cur = x;
    return c ? 1 : 0;
}
void G6_CALL w_separator(void) { if (live()) ImGui::Separator(); }
void G6_CALL w_same_line(void) { if (live()) ImGui::SameLine(); }
int32_t G6_CALL w_tree_node(const char* label) { return live() && label && ImGui::TreeNode(label) ? 1 : 0; }
void G6_CALL w_tree_pop(void) { if (live()) ImGui::TreePop(); }
int32_t G6_CALL w_begin_tab_bar(const char* id) { return live() && id && ImGui::BeginTabBar(id) ? 1 : 0; }
void G6_CALL w_end_tab_bar(void) { if (live()) ImGui::EndTabBar(); }
int32_t G6_CALL w_begin_tab_item(const char* label) { return live() && label && ImGui::BeginTabItem(label) ? 1 : 0; }
void G6_CALL w_end_tab_item(void) { if (live()) ImGui::EndTabItem(); }
int32_t G6_CALL w_color_edit(const char* label, float rgba[4], std::uint32_t flags) {
    if (!live() || !label || !rgba) return 0;
    return ImGui::ColorEdit4(label, rgba, (flags & G6_UI_COLOR_NO_ALPHA) ? ImGuiColorEditFlags_NoAlpha : 0) ? 1 : 0;
}
void G6_CALL w_plot_lines(const char* label, const float* values, int32_t count, const char* overlay, float smin, float smax,
                          float wd, float ht) {
    if (!live() || !label || (!values && count > 0) || count < 0) return;
    if (smin >= smax) smin = smax = FLT_MAX;
    ImGui::PlotLines(label, values, count, 0, overlay, smin, smax, ImVec2(wd, ht));
}

// ------------------------------------------------------------------ HUD drawing (g6_ui_draw_api, UI ABI 1.1)
// Validation: ui_draw_check.h (the same rules as the mock and the retained parser). Accounting per plugin and frame
// (g_budgets); clip rects pushed by a callback are popped by the overlay when the callback leaves them.

// Text size as ImFont::CalcTextSizeA computes it (no wrap), from a copy of the font's advances: valid on any thread.
void measure_text(const FontMetrics& m, float size, const char* s, const char* e, float* out_w, float* out_h) noexcept {
    const float scale = m.font_size > 0.f ? size / m.font_size : 1.f;
    float w = 0.f, h = 0.f, line = 0.f;
    while (s < e) {
        unsigned int c = static_cast<unsigned char>(*s);
        if (c < 0x80) ++s;
        else s += ImTextCharFromUtf8(&c, s, e);
        if (c == '\n') { w = std::max(w, line); h += size; line = 0.f; continue; }
        if (c == '\r') continue;
        line += (c < m.advance.size() ? m.advance[c] : m.fallback) * scale;
    }
    w = std::max(w, line);
    if (line > 0.f || h == 0.f) h += size;
    *out_w = w;
    *out_h = h;
}

std::shared_ptr<const FontMetrics> metrics_snapshot() noexcept {
    AcquireSRWLockShared(&g_snap_lock);
    std::shared_ptr<const FontMetrics> m = g_metrics;
    ReleaseSRWLockShared(&g_snap_lock);
    return m;
}

float window_dpi_scale(HWND hwnd) noexcept {
    using GetDpiFn = UINT(WINAPI*)(HWND);
    static const GetDpiFn get_dpi = reinterpret_cast<GetDpiFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));
    const UINT dpi = (get_dpi && hwnd) ? get_dpi(hwnd) : 0;
    return dpi ? static_cast<float>(dpi) / 96.f : 1.f;
}

// Once per drawn frame, before the callbacks: budgets cleared, viewport and font metrics published.
void draw_frame_start(HWND hwnd, std::uint64_t frame_no) {
    g_budgets.clear();
    ImGuiIO& io = ImGui::GetIO();
    ImFont* font = ImGui::GetFont();
    const float base = font ? font->FontSize * io.FontGlobalScale : 0.f;
    std::shared_ptr<const FontMetrics> fresh;
    if (font && io.Fonts->IsBuilt() && font->FontSize > 0.f) {
        const std::shared_ptr<const FontMetrics> cur = metrics_snapshot();
        if (!cur || cur->font != font || cur->default_size != base || cur->font_size != font->FontSize) {
            try {
                auto m = std::make_shared<FontMetrics>();
                m->advance.assign(font->IndexAdvanceX.begin(), font->IndexAdvanceX.end());
                m->fallback = font->FallbackAdvanceX;
                m->font_size = font->FontSize;
                m->default_size = base;
                m->font = font;
                fresh = std::move(m);
            } catch (...) {
                fresh.reset();   // keep the old snapshot
            }
        }
    }
    const float dpi = window_dpi_scale(hwnd);
    std::shared_ptr<const FontMetrics> old;
    AcquireSRWLockExclusive(&g_snap_lock);
    if (fresh) { old = std::move(g_metrics); g_metrics = std::move(fresh); }
    g_view.w = io.DisplaySize.x;
    g_view.h = io.DisplaySize.y;
    g_view.dpi = dpi;
    g_view.font = base;
    g_view.frame = frame_no;
    g_view.valid = true;
    ReleaseSRWLockExclusive(&g_snap_lock);
}   // `old` is released here, outside the lock

void draw_begin_callback(const Entry& e) {
    g_dc = DrawCtx{};
    const void* key = e.owner ? e.owner : reinterpret_cast<const void*>(static_cast<std::uintptr_t>(e.id) | (std::uintptr_t{ 1 } << 62));
    std::size_t i = 0;
    while (i < g_budgets.size() && g_budgets[i].key != key) ++i;
    if (i == g_budgets.size()) {
        try {
            g_budgets.push_back(DrawBudget{ key, 0, 0, false });
        } catch (...) {
            return;   // g_dc.live stays false: this callback draws nothing
        }
    }
    g_dc.budget = i;
    std::snprintf(g_dc.name, sizeof g_dc.name, "%s", e.name);
    g_dc.id = e.id;
    g_dc.live = true;
}

// One more drawing problem of the running callback may be logged (kDrawLogs per frame entry, then silence).
bool draw_log_allowed() noexcept {
    for (auto& x : g_entries)
        if (x.id == g_dc.id) return x.draw_logs++ < kDrawLogs;
    return false;
}

ImDrawList* layer_list(std::uint32_t layer) noexcept {
    return layer == G6_UI_LAYER_FOREGROUND ? ImGui::GetForegroundDrawList() : ImGui::GetBackgroundDrawList();
}

void draw_end_callback() noexcept {
    if (g_dc.live && g_dc.nclips) {
        s_draw_clip_repairs.fetch_add(1);
        if (draw_log_allowed()) logf(2, "ui frame '%s' left %u clip rect(s) pushed; popped (drawing problems of a frame are logged %u times)",
                                     g_dc.name, g_dc.nclips, kDrawLogs);
        while (g_dc.nclips) layer_list(g_dc.clips[--g_dc.nclips])->PopClipRect();
    }
    g_dc = DrawCtx{};
}

// The gate of every draw call: inside a callback, input valid, and (budgeted calls) budget left. Returns the target
// list or nullptr.
ImDrawList* draw_enter(const char* fn, const char* bad, bool budgeted = true) noexcept {
    if (!t_in_frame || !g_ctx || !g_dc.live) {
        s_draw_outside.fetch_add(1);
        if (!g_draw_outside_logged.exchange(true))
            logf(2, "ui draw.%s called outside a frame callback: ignored (draw calls work only inside one; logged once)", fn);
        return nullptr;
    }
    if (bad) {
        s_draw_rejected.fetch_add(1);
        if (!g_dc.rejected_logged) {
            g_dc.rejected_logged = true;
            if (draw_log_allowed())
                logf(2, "ui frame '%s': draw.%s rejected: %s (first rejection of this frame; drawing problems of a frame are "
                        "logged %u times)", g_dc.name, fn, bad, kDrawLogs);
        }
        return nullptr;
    }
    if (!budgeted) return layer_list(g_dc.layer);
    DrawBudget& b = g_budgets[g_dc.budget];
    if (b.vtx >= G6_UI_DRAW_MAX_VERTICES || b.calls >= G6_UI_DRAW_MAX_CALLS) {
        s_draw_over_budget.fetch_add(1);
        if (!b.over) {
            b.over = true;
            bool seen = false;
            for (const void* k : g_budget_logged) seen = seen || k == b.key;
            if (!seen) {
                for (const void*& k : g_budget_logged) if (!k) { k = b.key; break; }
                logf(2, "ui frame '%s': its plugin passed the drawing budget (%u vertices, %u calls per frame); the rest of "
                        "the frame is not drawn (logged once per plugin)", g_dc.name, static_cast<unsigned>(G6_UI_DRAW_MAX_VERTICES),
                     static_cast<unsigned>(G6_UI_DRAW_MAX_CALLS));
            }
        }
        return nullptr;
    }
    ++b.calls;
    return layer_list(g_dc.layer);
}

// After a call drew into `dl`: count its vertices.
int32_t draw_leave(ImDrawList* dl, int vtx_before) noexcept {
    const int added = dl->VtxBuffer.Size - vtx_before;
    if (added > 0) g_budgets[g_dc.budget].vtx += static_cast<std::uint32_t>(added);
    s_draw_calls.fetch_add(1);
    return 1;
}

inline ImVec2 v2(float x, float y) noexcept { return ImVec2(x, y); }

g6_status G6_CALL d_viewport(g6_ui_viewport* out) {
    if (!out || out->size < sizeof(g6_ui_viewport)) return G6_E_INVALID_ARG;
    AcquireSRWLockShared(&g_snap_lock);
    const ViewSnap v = g_view;
    ReleaseSRWLockShared(&g_snap_lock);
    out->display_w = v.w;
    out->display_h = v.h;
    out->dpi_scale = v.valid ? v.dpi : 1.f;
    out->font_size = v.font;
    out->_pad = 0;
    out->frame = v.frame;
    return v.valid ? G6_OK : G6_E_NOT_IMPLEMENTED;
}

g6_status G6_CALL d_text_size(float size, const char* text, float* w, float* h) {
    if (w) *w = 0.f;
    if (h) *h = 0.f;
    if (!w || !h || !g6dc_text_size(size)) return G6_E_INVALID_ARG;
    const std::int32_t n = g6dc_text_len(text);
    if (n < 0) return G6_E_INVALID_ARG;
    const std::shared_ptr<const FontMetrics> m = metrics_snapshot();
    if (!m) return G6_E_NOT_IMPLEMENTED;
    measure_text(*m, size == 0.f ? m->default_size : size, text, text + n, w, h);
    return G6_OK;
}

int32_t G6_CALL d_set_layer(std::uint32_t layer) {
    if (!draw_enter("set_layer", g6dc_check_layer(layer), false)) return 0;
    g_dc.layer = layer;
    return 1;
}

int32_t G6_CALL d_push_clip(float x0, float y0, float x1, float y1) {
    const char* bad = g6dc_check_rect4(x0, y0, x1, y1);
    if (!bad && g_dc.nclips >= G6_UI_DRAW_MAX_CLIP_DEPTH) bad = "clip rects nested deeper than 32";
    ImDrawList* dl = draw_enter("push_clip_rect", bad);
    if (!dl) return 0;
    dl->PushClipRect(v2(std::min(x0, x1), std::min(y0, y1)), v2(std::max(x0, x1), std::max(y0, y1)), true);
    g_dc.clips[g_dc.nclips++] = static_cast<std::uint8_t>(g_dc.layer);
    s_draw_calls.fetch_add(1);
    return 1;
}

int32_t G6_CALL d_pop_clip(void) {
    ImDrawList* dl = draw_enter("pop_clip_rect", (g_dc.live && g_dc.nclips == 0) ? "no clip rect of this callback is pushed" : nullptr, false);
    if (!dl) return 0;
    layer_list(g_dc.clips[--g_dc.nclips])->PopClipRect();
    s_draw_calls.fetch_add(1);
    return 1;
}

int32_t G6_CALL d_line(float x0, float y0, float x1, float y1, std::uint32_t col, float t) {
    ImDrawList* dl = draw_enter("line", g6dc_check_line(x0, y0, x1, y1, t));
    if (!dl) return 0;
    const int before = dl->VtxBuffer.Size;
    dl->AddLine(v2(x0, y0), v2(x1, y1), col, t);
    return draw_leave(dl, before);
}

int32_t G6_CALL d_polyline(const g6_ui_vec2* p, int32_t n, std::uint32_t col, float t, std::uint32_t flags) {
    ImDrawList* dl = draw_enter("polyline", g6dc_check_polyline(p, n, t, flags));
    if (!dl) return 0;
    static_assert(sizeof(g6_ui_vec2) == sizeof(ImVec2), "g6_ui_vec2 is laid out as ImVec2");
    const int before = dl->VtxBuffer.Size;
    dl->AddPolyline(reinterpret_cast<const ImVec2*>(p), n, col, (flags & G6_UI_POLYLINE_CLOSED) ? ImDrawFlags_Closed : ImDrawFlags_None, t);
    return draw_leave(dl, before);
}

int32_t G6_CALL d_convex(const g6_ui_vec2* p, int32_t n, std::uint32_t col) {
    ImDrawList* dl = draw_enter("convex_poly_filled", g6dc_check_points(p, n, 3));
    if (!dl) return 0;
    const int before = dl->VtxBuffer.Size;
    dl->AddConvexPolyFilled(reinterpret_cast<const ImVec2*>(p), n, col);
    return draw_leave(dl, before);
}

int32_t G6_CALL d_circle(float cx, float cy, float r, std::uint32_t col, int32_t seg, float t) {
    const char* bad = g6dc_check_circle(cx, cy, r, seg);
    if (!bad && !g6dc_thickness(t)) bad = "thickness not in (0, 256]";
    ImDrawList* dl = draw_enter("circle", bad);
    if (!dl) return 0;
    const int before = dl->VtxBuffer.Size;
    dl->AddCircle(v2(cx, cy), r, col, seg, t);
    return draw_leave(dl, before);
}

int32_t G6_CALL d_circle_filled(float cx, float cy, float r, std::uint32_t col, int32_t seg) {
    ImDrawList* dl = draw_enter("circle_filled", g6dc_check_circle(cx, cy, r, seg));
    if (!dl) return 0;
    const int before = dl->VtxBuffer.Size;
    dl->AddCircleFilled(v2(cx, cy), r, col, seg);
    return draw_leave(dl, before);
}

// Segments of an arc of `span` radians at radius r: the explicit count scaled to the span, or ImGui's automatic one.
int arc_segments(const ImDrawList* dl, float r, float span, int32_t seg) noexcept {
    const float frac = std::fabs(span) / 6.28318530717958647692f;
    const int full = seg > 0 ? seg : dl->_CalcCircleAutoSegmentCount(r);
    const int n = static_cast<int>(std::ceil(static_cast<float>(full) * frac));
    return std::clamp(n, 1, G6_UI_DRAW_MAX_SEGMENTS);
}

int32_t G6_CALL d_arc(float cx, float cy, float r, float a0, float a1, std::uint32_t col, int32_t seg, float t) {
    const char* bad = g6dc_check_arc(cx, cy, r, a0, a1, seg);
    if (!bad && !g6dc_thickness(t)) bad = "thickness not in (0, 256]";
    ImDrawList* dl = draw_enter("arc", bad);
    if (!dl) return 0;
    a1 = g6dc_clamp_span(a0, a1);
    const int before = dl->VtxBuffer.Size;
    if (r > 0.f && a1 != a0) {
        dl->PathArcTo(v2(cx, cy), r, a0, a1, arc_segments(dl, r, a1 - a0, seg));
        dl->PathStroke(col, ImDrawFlags_None, t);
    }
    return draw_leave(dl, before);
}

int32_t G6_CALL d_ring(float cx, float cy, float ri, float ro, float a0, float a1, std::uint32_t col, int32_t seg) {
    ImDrawList* dl = draw_enter("ring_filled", g6dc_check_ring(cx, cy, ri, ro, a0, a1, seg));
    if (!dl) return 0;
    a1 = g6dc_clamp_span(a0, a1);
    const int before = dl->VtxBuffer.Size;
    if (ro > 0.f && a1 != a0) {
        // A full ring touches itself: draw it as two halves. Each piece is a simple polygon (outer arc out, inner
        // arc back, or the centre for a pie), filled by ImGui's concave filler.
        const int pieces = std::fabs(a1 - a0) > 6.28318530717958647692f - 1e-4f ? 2 : 1;
        const int n = std::max(1, arc_segments(dl, ro, a1 - a0, seg) / pieces);
        for (int k = 0; k < pieces; ++k) {
            const float b0 = a0 + (a1 - a0) * static_cast<float>(k) / static_cast<float>(pieces);
            const float b1 = a0 + (a1 - a0) * static_cast<float>(k + 1) / static_cast<float>(pieces);
            dl->PathClear();
            dl->PathArcTo(v2(cx, cy), ro, b0, b1, n);
            if (ri > 0.f) dl->PathArcTo(v2(cx, cy), ri, b1, b0, n);
            else dl->PathLineTo(v2(cx, cy));
            dl->PathFillConcave(col);
        }
    }
    return draw_leave(dl, before);
}

int32_t G6_CALL d_rect(float x0, float y0, float x1, float y1, std::uint32_t col, float rounding, float t) {
    const char* bad = g6dc_check_rect(x0, y0, x1, y1, rounding);
    if (!bad && !g6dc_thickness(t)) bad = "thickness not in (0, 256]";
    ImDrawList* dl = draw_enter("rect", bad);
    if (!dl) return 0;
    const int before = dl->VtxBuffer.Size;
    dl->AddRect(v2(std::min(x0, x1), std::min(y0, y1)), v2(std::max(x0, x1), std::max(y0, y1)), col, rounding, ImDrawFlags_None, t);
    return draw_leave(dl, before);
}

int32_t G6_CALL d_rect_filled(float x0, float y0, float x1, float y1, std::uint32_t col, float rounding) {
    ImDrawList* dl = draw_enter("rect_filled", g6dc_check_rect(x0, y0, x1, y1, rounding));
    if (!dl) return 0;
    const int before = dl->VtxBuffer.Size;
    dl->AddRectFilled(v2(std::min(x0, x1), std::min(y0, y1)), v2(std::max(x0, x1), std::max(y0, y1)), col, rounding);
    return draw_leave(dl, before);
}

int32_t G6_CALL d_text(float x, float y, float size, std::uint32_t col, std::uint32_t align, const char* text) {
    ImDrawList* dl = draw_enter("text", g6dc_check_text(x, y, size, align, text));
    if (!dl) return 0;
    const std::shared_ptr<const FontMetrics> m = metrics_snapshot();
    ImFont* font = ImGui::GetFont();
    const int before = dl->VtxBuffer.Size;
    if (m && font) {
        const float sz = size == 0.f ? m->default_size : size;
        const char* const end = text + std::strlen(text);
        float tw = 0.f, th = 0.f;
        measure_text(*m, sz, text, end, &tw, &th);
        float ty = y;
        if (align & G6_UI_ALIGN_MIDDLE) ty -= th * 0.5f;
        else if (align & G6_UI_ALIGN_BOTTOM) ty -= th;
        for (const char* line = text;;) {
            const char* nl = static_cast<const char*>(std::memchr(line, '\n', static_cast<std::size_t>(end - line)));
            const char* le = nl ? nl : end;
            float lw = 0.f, lh = 0.f;
            measure_text(*m, sz, line, le, &lw, &lh);
            float tx = x;
            if ((align & 0x3u) == G6_UI_ALIGN_CENTER) tx -= lw * 0.5f;
            else if ((align & 0x3u) == G6_UI_ALIGN_RIGHT) tx -= lw;
            if (le > line) dl->AddText(font, sz, v2(tx, ty), col, line, le);
            ty += sz;
            if (!nl) break;
            line = nl + 1;
        }
    }
    return draw_leave(dl, before);
}

const g6_ui_draw_api g_draw = {
    sizeof(g6_ui_draw_api), G6_UI_ABI_MAJOR, G6_UI_ABI_MINOR,
    d_viewport, d_text_size, d_set_layer, d_push_clip, d_pop_clip, d_line, d_polyline, d_convex, d_circle, d_circle_filled,
    d_arc, d_ring, d_rect, d_rect_filled, d_text,
};
const g6_ui_draw_api* G6_CALL api_draw(void) { return &g_draw; }

const g6_ui_api g_api = {
    sizeof(g6_ui_api), G6_UI_ABI_MAJOR, G6_UI_ABI_MINOR,
    api_frame_register, api_frame_unregister, api_imgui_info,
    w_begin, w_end, w_next_pos, w_next_size, w_text, w_text_colored, w_button, w_checkbox, w_slider_int, w_slider_float,
    w_input_text, w_combo, w_separator, w_same_line, w_tree_node, w_tree_pop, w_begin_tab_bar, w_end_tab_bar,
    w_begin_tab_item, w_end_tab_item, w_color_edit, w_plot_lines,
    api_draw,
};

// ------------------------------------------------------------------ test API
int t_stats(g6ui_stats* o) {
    if (!o || o->size < sizeof(g6ui_stats)) return 0;
    Guard lk;
    std::memset(reinterpret_cast<char*>(o) + sizeof o->size, 0, sizeof *o - sizeof o->size);
    o->hooks_published = g_active.load() ? 1u : 0u;
    o->present_calls = s_present.load();
    o->resize_calls = s_resize.load();
    o->ecl_calls = s_ecl.load();
    o->frames_drawn = s_drawn.load();
    o->frames_skipped = s_skipped.load();
    o->callbacks_run = s_callbacks.load();
    o->callbacks_gated = s_gated.load();
    o->draw_cmds = g_last_draw_cmds;
    o->binds = g_binds;
    o->backend_inits = g_backend_inits;
    o->queue_source = g_queue_source;
    o->visible = g_visible ? 1u : 0u;
    o->wndproc_installed = g_wndproc_hwnd ? 1u : 0u;
    o->bb_width = g_b.width;
    o->bb_height = g_b.height;
    o->rtv_format = static_cast<std::uint32_t>(g_b.format);
    o->recoveries = g_recoveries;
    o->bound_swapchain = g_b.sc;
    o->bound_queue = g_b.queue;
    std::snprintf(o->last_error, sizeof o->last_error, "%s", g_last_error);
    o->draw_calls = s_draw_calls.load();
    o->draw_rejected = s_draw_rejected.load();
    o->draw_over_budget = s_draw_over_budget.load();
    o->draw_outside = s_draw_outside.load();
    o->draw_clip_repairs = s_draw_clip_repairs.load();
    return 1;
}
void t_request_probe(std::uint32_t x, std::uint32_t y) {
    Guard lk;
    g_probe = Probe{};
    g_probe.requested = true;
    g_probe.x = x;
    g_probe.y = y;
}
int t_probe_result(std::uint32_t* rgba) {
    Guard lk;
    if (g_probe.done) { if (rgba) *rgba = g_probe.rgba; return 1; }
    if (!g_probe.pending || !g_b.fence || !g_b.readback) return 0;
    if (g_b.fence->GetCompletedValue() < g_probe.fence) return 0;
    void* p = nullptr;
    const D3D12_RANGE r{ 0, 4 };
    if (FAILED(g_b.readback->Map(0, &r, &p)) || !p) return 0;
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    const D3D12_RANGE none{ 0, 0 };
    g_b.readback->Unmap(0, &none);
    if (g_probe.format == DXGI_FORMAT_B8G8R8A8_UNORM || g_probe.format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
        v = (v & 0xFF00FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16);
    g_probe.rgba = v;
    g_probe.done = true;
    g_probe.pending = false;
    if (rgba) *rgba = v;
    return 1;
}
int t_choose_queue(const void* cands, std::uint32_t n, std::uint32_t tid, std::uint64_t seq) {
    return lg::choose_queue(static_cast<const lg::QueueCand*>(cands), n, tid, seq);
}
std::uint32_t t_window_flags(std::uint32_t f) { return static_cast<std::uint32_t>(window_flags(f)); }
int t_draw_lists(g6ui_draw_lists* o) {
    if (!o || o->size < sizeof(g6ui_draw_lists)) return 0;
    Guard lk;
    *o = g_last_lists;
    o->size = sizeof *o;
    return 1;
}

const g6ui_test_api g_test = { sizeof(g6ui_test_api), t_stats, t_request_probe, t_probe_result, t_choose_queue, t_window_flags,
                               t_draw_lists };

}  // namespace
}  // namespace g6ui

using namespace g6ui;

extern "C" {

G6UI_EXPORT g6_status G6_CALL g6ui_start(const g6ui_config* cfg) {
    if (!cfg || cfg->size < sizeof(g6ui_config)) return G6_E_INVALID_ARG;
    if (g_published) return G6_OK;
    g_cfg = *cfg;
    if (!g_cfg.toggle_vk) g_cfg.toggle_vk = VK_INSERT;
    QueryPerformanceFrequency(&g_qpf);
    if (!g_targets[0] && !find_targets()) return G6_E_INTERNAL;
    if (!create_hooks()) return G6_E_INTERNAL;
    // Publish in order; any failure undoes the hooks already written (newest first).
    for (int i = 0; i < 3; ++i) {
        char err[256] = {};
        const bool forced = g_cfg.test_fail_hook == i;
        if (forced || !g_hooks[i].enable(err, sizeof err)) {
            logf(3, "%s hook NOT installed: %s; rolling back %d hook(s)", kHookNames[i], forced ? "test_fail_hook" : err, i);
            disable_hooks(i);
            return G6_E_INTERNAL;
        }
        const hook::FreezeStats& fs = g_hooks[i].last_freeze();
        logf(1, "%s hook installed at %p (%s patch, %zu bytes relocated; %u thread(s) suspended, %u attempt(s), %u ms)",
             kHookNames[i], g_targets[i], g_hooks[i].kind() == hook::PatchKind::rel32_via_relay ? "5-byte rel32" : "14-byte abs",
             g_hooks[i].stolen(), fs.threads, fs.attempts, fs.elapsed_ms);
    }
    {
        Guard lk;
        g_visible = g_cfg.start_visible != 0;
        g_visible_pub.store(g_visible, std::memory_order_relaxed);
    }
    g_active.store(true, std::memory_order_release);
    g_published = true;
    logf(1, "overlay active: menu %s, toggle %s, queue source %s", g_visible ? "shown" : "hidden", vk_name(g_cfg.toggle_vk),
         g_cfg.queue_source == G6UI_QUEUE_ECL ? "ExecuteCommandLists match" : "auto");
    return G6_OK;
}

G6UI_EXPORT void G6_CALL g6ui_stop(void) {
    if (!g_published) return;
    g_active.store(false, std::memory_order_release);
    {
        Guard lk;   // a frame in progress finishes first; later ones see g_active == false
        g_want_queue.store(false);
        unbind(true, "overlay stopped");
        restore_wndproc();
        shutdown_imgui();
        g_visible = false;
        g_visible_pub.store(false, std::memory_order_relaxed);
        g_queue_source = 0;
    }
    clear_cands();
    disable_hooks(3);
    g_published = false;
    logf(1, "overlay stopped");
}

G6UI_EXPORT const g6_ui_api* G6_CALL g6ui_api(void) { return &g_api; }

G6UI_EXPORT g6_status G6_CALL g6ui_frame_register_owned(const g6_ui_frame_desc* desc, void* owner, g6_ui_id* out) {
    return register_owned(desc, owner, out);
}

G6UI_EXPORT void G6_CALL g6ui_unregister_owner(void* owner) {
    if (!owner) return;
    Guard lk;
    for (auto& e : g_entries)
        if (e.owner == owner && e.active) {
            e.active = false;
            logf(0, "ui frame '%s' unregistered with its plugin", e.name);
        }
    sweep_entries();
}

G6UI_EXPORT const g6ui_test_api* G6_CALL g6ui_get_test_api(void) { return &g_test; }

/* 1 while the menu is shown and has the input (the runtime's input layer gates mod input then). Any thread. */
G6UI_EXPORT int32_t G6_CALL g6ui_menu_open(void) { return g_visible_pub.load(std::memory_order_relaxed) ? 1 : 0; }

}  // extern "C"

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        HMODULE pinned = nullptr;   // hooks and the WndProc may point into this module for the rest of the process
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
    }
    return TRUE;
}
