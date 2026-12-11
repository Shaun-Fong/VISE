#ifndef _WIN32
#  error "dx12_imgui_overlay_tests.cpp is Windows-only"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <vise/dx12_imgui_overlay.hpp>
#include <vise/offline_core.hpp>
#include <vise.hpp>

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
#  include <imgui.h>
#endif

#include <vise/offline_plugin.hpp>
#include "dx12_overlay_test_config.hpp"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace {

using Microsoft::WRL::ComPtr;
using vise::core::Dx12ImGuiOverlay;
using vise::core::Dx12ImGuiStats;
using vise::core::Dx12OverlayStatus;
using vise::offline::Core;
using vise::offline::PluginLoadError;

constexpr UINT kInitialWidth = 640u;
constexpr UINT kInitialHeight = 360u;
constexpr UINT kResizedWidth = 800u;
constexpr UINT kResizedHeight = 450u;
constexpr UINT kBufferCount = 2u;
constexpr wchar_t kWindowClassName[] = L"ViseDx12ImGuiOverlayTestWindowClass";
constexpr wchar_t kWindowTitle[] = L"VISE DX12 ImGui Overlay Test";
// UTF-8 bytes for "ícone café.png", so the source file needs no non-ASCII.
constexpr const char* kUtf8Image = "\xC3\xAD" "cone caf\xC3\xA9" ".png";

int fail(const char* message)
{
    std::fprintf(stderr, "VISE DX12 ImGui overlay tests: %s\n", message);
    return 1;
}

int fail_hr(const char* step, HRESULT hr)
{
    std::fprintf(stderr, "VISE DX12 ImGui overlay tests: %s failed (HRESULT 0x%08lX)\n",
                 step, static_cast<unsigned long>(hr));
    return 1;
}

int fail_win32(const char* step, DWORD error)
{
    std::fprintf(stderr, "VISE DX12 ImGui overlay tests: %s failed (Win32 error %lu)\n",
                 step, static_cast<unsigned long>(error));
    return 1;
}

struct WindowMessageCounts {
    unsigned keydown_a = 0u;
    unsigned keydown_insert = 0u;
    unsigned keydown_f2 = 0u;
};

WindowMessageCounts g_msg_counts{};

LRESULT CALLBACK test_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_KEYDOWN) {
        if (wparam == 'A')
            ++g_msg_counts.keydown_a;
        else if (wparam == VK_INSERT)
            ++g_msg_counts.keydown_insert;
        else if (wparam == VK_F2)
            ++g_msg_counts.keydown_f2;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

struct HiddenWindow {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    bool class_registered = false;

    ~HiddenWindow()
    {
        if (hwnd != nullptr) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (class_registered) {
            UnregisterClassW(kWindowClassName, instance);
            class_registered = false;
        }
    }

    int create()
    {
        instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = test_window_proc;
        wc.hInstance = instance;
        wc.lpszClassName = kWindowClassName;

        if (RegisterClassExW(&wc) == 0u)
            return fail_win32("RegisterClassExW", GetLastError());
        class_registered = true;

        const DWORD style = WS_OVERLAPPEDWINDOW;
        RECT rect{0, 0, static_cast<LONG>(kInitialWidth), static_cast<LONG>(kInitialHeight)};
        if (!AdjustWindowRect(&rect, style, FALSE))
            return fail_win32("AdjustWindowRect", GetLastError());

        hwnd = CreateWindowExW(
            0u,
            kWindowClassName,
            kWindowTitle,
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            rect.right - rect.left,
            rect.bottom - rect.top,
            nullptr,
            nullptr,
            instance,
            nullptr);
        if (hwnd == nullptr)
            return fail_win32("CreateWindowExW", GetLastError());

        return 0;
    }
};

struct WarpDx12Fixture {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> command_queue;
    ComPtr<IDXGISwapChain3> swap_chain;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> command_list;
    ComPtr<ID3D12Fence> fence;
    HANDLE fence_event = nullptr;
    UINT64 fence_value = 0u;

    ~WarpDx12Fixture()
    {
        (void)wait_for_gpu();
        if (fence_event != nullptr) {
            CloseHandle(fence_event);
            fence_event = nullptr;
        }
        fence.Reset();
        command_list.Reset();
        allocator.Reset();
        swap_chain.Reset();
        command_queue.Reset();
        device.Reset();
        adapter.Reset();
        factory.Reset();
    }

    int initialize(HWND hwnd)
    {
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr))
            return fail_hr("CreateDXGIFactory1", hr);

        hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
        if (FAILED(hr))
            return fail_hr("IDXGIFactory4::EnumWarpAdapter", hr);

        hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
        if (FAILED(hr))
            return fail_hr("D3D12CreateDevice (WARP)", hr);

        D3D12_COMMAND_QUEUE_DESC qdesc{};
        qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qdesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qdesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        qdesc.NodeMask = 0u;
        hr = device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&command_queue));
        if (FAILED(hr))
            return fail_hr("ID3D12Device::CreateCommandQueue", hr);

        DXGI_SWAP_CHAIN_DESC1 sdesc{};
        sdesc.Width = kInitialWidth;
        sdesc.Height = kInitialHeight;
        sdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sdesc.Stereo = FALSE;
        sdesc.SampleDesc.Count = 1u;
        sdesc.SampleDesc.Quality = 0u;
        sdesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sdesc.BufferCount = kBufferCount;
        sdesc.Scaling = DXGI_SCALING_STRETCH;
        sdesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sdesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
        sdesc.Flags = 0u;

        ComPtr<IDXGISwapChain1> swap_chain1;
        hr = factory->CreateSwapChainForHwnd(
            command_queue.Get(), hwnd, &sdesc, nullptr, nullptr, &swap_chain1);
        if (FAILED(hr))
            return fail_hr("IDXGIFactory4::CreateSwapChainForHwnd", hr);

        hr = factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        if (FAILED(hr))
            return fail_hr("IDXGIFactory4::MakeWindowAssociation", hr);

        hr = swap_chain1.As(&swap_chain);
        if (FAILED(hr))
            return fail_hr("IDXGISwapChain1::As(IDXGISwapChain3)", hr);

        hr = device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
        if (FAILED(hr))
            return fail_hr("CreateCommandAllocator", hr);

        hr = device->CreateCommandList(
            0u, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
            IID_PPV_ARGS(&command_list));
        if (FAILED(hr))
            return fail_hr("CreateCommandList", hr);

        hr = command_list->Close();
        if (FAILED(hr))
            return fail_hr("Initial CommandList::Close", hr);

        hr = device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        if (FAILED(hr))
            return fail_hr("CreateFence", hr);

        fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (fence_event == nullptr)
            return fail_win32("CreateEventW", GetLastError());

        return 0;
    }

    HRESULT submit_noop_list()
    {
        HRESULT hr = wait_for_gpu();
        if (FAILED(hr))
            return hr;
        hr = allocator->Reset();
        if (FAILED(hr))
            return hr;
        hr = command_list->Reset(allocator.Get(), nullptr);
        if (FAILED(hr))
            return hr;
        hr = command_list->Close();
        if (FAILED(hr))
            return hr;

        ID3D12CommandList* lists[] = {command_list.Get()};
        command_queue->ExecuteCommandLists(1u, lists);
        return wait_for_gpu();
    }

    HRESULT wait_for_gpu()
    {
        if (!command_queue || !fence || fence_event == nullptr)
            return S_OK;
        const UINT64 target = ++fence_value;
        HRESULT hr = command_queue->Signal(fence.Get(), target);
        if (FAILED(hr))
            return hr;
        if (fence->GetCompletedValue() < target) {
            hr = fence->SetEventOnCompletion(target, fence_event);
            if (FAILED(hr))
                return hr;
            if (WaitForSingleObject(fence_event, INFINITE) != WAIT_OBJECT_0)
                return HRESULT_FROM_WIN32(GetLastError());
        }
        return S_OK;
    }
};

struct PluginTestState {
    unsigned loaded_logs = 0u;
    unsigned frame_logs = 0u;
    unsigned shutdown_logs = 0u;
    unsigned observed_callbacks = 0u;
    unsigned observed_offline_ui = 0u;
    unsigned c_render_callbacks = 0u;
    unsigned cpp_render_callbacks = 0u;
    bool image_drawn = false; // temporary local image smoke test
    bool utf8_image_drawn = false;
    bool font_available = false;
    uint32_t font_id = 0;
    uint32_t font_id_big = 0;
    bool font_deduped = false;
    bool font_reject_dot = false;
    bool font_reject_txt = false;
    int font_push_frame1 = -1;
    int font_push_frame2 = -1;
    float font_w = 0.0f;
    float font_h = 0.0f;
    float font_w_big = 0.0f;
    float font_h_big = 0.0f;
    bool font_drew = false;
    uint32_t canvas_id = 0u;
    bool canvas_updated = false;
    bool canvas_drew_frame1 = false;
    bool canvas_drew_frame2 = false;
    bool canvas_destroyed = false;
    bool canvas_bounds_rejected = false;
    float viewport_w_frame1 = 0.0f;
    float viewport_h_frame1 = 0.0f;
    float viewport_w_frame2 = 0.0f;
    float viewport_h_frame2 = 0.0f;
};

void log_sink(void* ctx, vise_log_level_t, vise_str_view_t message) noexcept
{
    auto& state = *static_cast<PluginTestState*>(ctx);
    const auto text = message.data ? vise::view(message) : std::string_view{};
    if (text == "ui fixture loaded")
        ++state.loaded_logs;
    else if (text == "ui fixture frame")
        ++state.frame_logs;
    else if (text == "ui fixture shutdown")
        ++state.shutdown_logs;
}

void observe_tab(void* ctx, vise_str_view_t tab_name) noexcept
{
    auto& state = *static_cast<PluginTestState*>(ctx);
    ++state.observed_callbacks;
    if (tab_name.data && vise::view(tab_name) == "Offline UI")
        ++state.observed_offline_ui;
}

void c_render_callback(void* user)
{
    auto& state = *static_cast<PluginTestState*>(user);
    ++state.c_render_callbacks;
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    ImGui::Text("C callback frame #%u", state.c_render_callbacks);
#endif
}

int verify_device_healthy(ID3D12Device* device, const char* phase)
{
    const HRESULT removed = device->GetDeviceRemovedReason();
    if (FAILED(removed))
        return fail_hr(phase, removed);

    ComPtr<ID3D12InfoQueue> info_queue;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&info_queue))) && info_queue) {
        const UINT64 count = info_queue->GetNumStoredMessages();
        for (UINT64 i = 0u; i < count; ++i) {
            SIZE_T len = 0u;
            if (FAILED(info_queue->GetMessage(i, nullptr, &len)) || len == 0u)
                continue;
            std::string storage(len, '\0');
            auto* msg = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (SUCCEEDED(info_queue->GetMessage(i, msg, &len))) {
                if (msg->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
                    msg->Severity == D3D12_MESSAGE_SEVERITY_ERROR) {
                    std::fprintf(stderr, "VISE DX12 ImGui overlay tests: D3D12 error (%s): %s\n",
                                 phase, msg->pDescription ? msg->pDescription : "(null)");
                    return 1;
                }
            }
        }
        info_queue->ClearStoredMessages();
    }

    return 0;
}

int run()
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    return fail("VISE_HAS_IMGUI_OVERLAY is not enabled");
#else
    const std::filesystem::path plugin_path(ui_fixture_path);
    if (!plugin_path.is_absolute() || !std::filesystem::is_regular_file(plugin_path))
        return fail("ui-fixture path is missing or not absolute");

    g_msg_counts = {};

    HiddenWindow window;
    if (const int rc = window.create(); rc != 0)
        return rc;

    WarpDx12Fixture dx12;
    if (const int rc = dx12.initialize(window.hwnd); rc != 0)
        return rc;

    PluginTestState state{};
    OfflineModule module(plugin_path);
    Core core(log_sink, &state, true);
    if (!core.overlay_enabled())
        return fail("overlay-enabled core did not report overlay capability");

    Core::Plugin session(core);
    const auto diag = vise::offline::start_offline_plugin(module, session);
    if (diag.error != PluginLoadError::none || diag.status != VISE_OK) {
        std::fprintf(stderr, "VISE DX12 ImGui overlay tests: plugin start failed: %s\n",
                     diag.message.c_str());
        return 1;
    }

    if (state.loaded_logs != 1u || core.ui_count() != 1u)
        return fail("expected 1 ui fixture load log and 1 UI registration");

    Dx12ImGuiOverlay overlay;
    if (overlay.installed() || overlay.visible())
        return fail("new Dx12ImGuiOverlay should start uninstalled and hidden");

    Dx12OverlayStatus initial_status{};
    initial_status.vise_version = "0.1.0";
    initial_status.matched_build = "1.0.2.1";
    initial_status.tick_count = 42u;
    initial_status.active_plugins = 1u;
    initial_status.verified_natives = 37u;
    overlay.set_status(initial_status);
    overlay.set_core(&core, observe_tab, &state);
    overlay.set_render_callback(&c_render_callback, &state);
    const auto asset_root = std::filesystem::temp_directory_path() /
                            L"vise-dx12-font-assets";
    {
        std::error_code ec;
        std::filesystem::remove_all(asset_root, ec);
        std::filesystem::create_directories(asset_root / "fonts", ec);
        if (ec)
            return fail("could not create the font asset root");
        std::filesystem::copy_file(
            std::filesystem::path(VISE_IMAGE_TEST_ROOT) / "vise-menu-preview.png",
            asset_root / "vise-menu-preview.png",
            std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
            return fail("could not stage the preview image");
        const wchar_t* font_candidates[] = {
            L"C:\\Windows\\Fonts\\segoeui.ttf",
            L"C:\\Windows\\Fonts\\arial.ttf",
        };
        for (const wchar_t* candidate : font_candidates) {
            if (!std::filesystem::is_regular_file(candidate, ec) || ec)
                continue;
            std::filesystem::copy_file(candidate, asset_root / "fonts" / "custom.ttf",
                                       std::filesystem::copy_options::overwrite_existing, ec);
            if (ec)
                break;
            std::ofstream note(asset_root / "fonts" / "note.txt", std::ios::binary | std::ios::trunc);
            note << "not a font";
            state.font_available = !!note;
            break;
        }
    }
    overlay.set_asset_root(asset_root);
    // Non-ASCII file name: path bytes arrive as UTF-8 and must resolve as such.
    const std::filesystem::path utf8_asset =
        asset_root / std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(kUtf8Image)));
    {
        std::error_code ec;
        std::filesystem::copy_file(asset_root / "vise-menu-preview.png", utf8_asset,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
            return fail("could not stage the UTF-8 image fixture");
    }
    overlay.set_render_fn([&state, &overlay]() {
        ++state.cpp_render_callbacks;
        ImGui::Separator();
        ImGui::Text("C++ callback frame #%u", state.cpp_render_callbacks);
        (void)ImGui::Button("Test Action");
        if (!state.image_drawn)
            state.image_drawn = overlay.draw_image_texture("vise-menu-preview.png", 0.0f, 0.0f,
                                                           32.0f, 32.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        if (state.image_drawn && !state.utf8_image_drawn)
            state.utf8_image_drawn = overlay.draw_image_texture(kUtf8Image, 0.0f, 32.0f,
                                                                32.0f, 32.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        if (state.font_available) {
            if (state.font_id == 0u)
                state.font_id = overlay.load_font("fonts/custom.ttf", 18.0f);
            if (state.font_id_big == 0u)
                state.font_id_big = overlay.load_font("fonts/custom.ttf", 36.0f);
            state.font_deduped = overlay.load_font("fonts/custom.ttf", 18.0f) == state.font_id &&
                                 state.font_id != 0u;
            state.font_reject_dot = overlay.load_font("../custom.ttf", 18.0f) == 0u;
            state.font_reject_txt = overlay.load_font("fonts/note.txt", 18.0f) == 0u;
            const int pushed = overlay.push_font(state.font_id);
            if (state.cpp_render_callbacks == 1u)
                state.font_push_frame1 = pushed;
            else if (state.cpp_render_callbacks == 2u)
                state.font_push_frame2 = pushed;
            if (pushed != 0)
                overlay.pop_font();
            float w = 0.0f;
            float h = 0.0f;
            float w_big = 0.0f;
            float h_big = 0.0f;
            overlay.measure_text("Ag", state.font_id, &w, &h);
            overlay.measure_text("Ag", state.font_id_big, &w_big, &h_big);
            if (state.cpp_render_callbacks == 2u) {
                state.font_w = w;
                state.font_h = h;
                state.font_w_big = w_big;
                state.font_h_big = h_big;
            }
            overlay.draw_text_ex(8.0f, 80.0f, "Font", 1.0f, 1.0f, 1.0f, 1.0f, state.font_id);
            state.font_drew = true;
        }
        // Live RGBA8 canvas + clip rect + rect outline + viewport_size smoke test
        float vw = 0.0f;
        float vh = 0.0f;
        overlay.get_viewport_size(&vw, &vh);
        if (state.cpp_render_callbacks == 1u) {
            state.viewport_w_frame1 = vw;
            state.viewport_h_frame1 = vh;
            state.canvas_bounds_rejected =
                overlay.create_canvas(0u, 32u) == 0u &&
                overlay.create_canvas(2048u, 32u) == 0u;
            state.canvas_id = overlay.create_canvas(32u, 32u);
            std::vector<uint8_t> pixels(32u * 32u * 4u, 0xCCu);
            state.canvas_updated = state.canvas_id != 0u &&
                overlay.update_canvas(state.canvas_id, pixels.data(), pixels.size(), 0u);
            overlay.push_clip_rect(10.0f, 10.0f, 120.0f, 120.0f);
            overlay.draw_rect_outline(10.0f, 10.0f, 120.0f, 120.0f, 1.0f, 0.2f, 0.6f, 1.0f, 6.0f, 2.0f);
            state.canvas_drew_frame1 =
                overlay.draw_canvas(state.canvas_id, 16.0f, 16.0f, 64.0f, 64.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            overlay.pop_clip_rect();
        } else if (state.cpp_render_callbacks == 2u) {
            state.viewport_w_frame2 = vw;
            state.viewport_h_frame2 = vh;
            std::vector<uint8_t> pixels(32u * 32u * 4u, 0x55u);
            (void)overlay.update_canvas(state.canvas_id, pixels.data(), pixels.size(), 32u * 4u);
            state.canvas_drew_frame2 =
                overlay.draw_canvas(state.canvas_id, 20.0f, 20.0f, 80.0f, 80.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        } else if (state.cpp_render_callbacks == 3u && state.canvas_id != 0u) {
            overlay.destroy_canvas(state.canvas_id);
            state.canvas_destroyed =
                !overlay.draw_canvas(state.canvas_id, 20.0f, 20.0f, 80.0f, 80.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            state.canvas_id = 0u;
        }
    });

    // Install via probe_dx12_vtables auto-discovery (does not receive swap_chain
    // or command_queue directly).
    HRESULT hr = overlay.install(/*prefer_warp=*/true);
    if (FAILED(hr))
        return fail_hr("Dx12ImGuiOverlay::install(true)", hr);
    if (!overlay.installed())
        return fail("overlay reported not installed after install()");
    if (overlay.stats().imgui_initialized)
        return fail("ImGui should not initialize before Present + ExecuteCommandLists");

    // Present before any ExecuteCommandLists: must NOT initialize ImGui yet.
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (before ExecuteCommandLists)", hr);
    {
        const Dx12ImGuiStats s = overlay.stats();
        if (s.present_calls != 1u || s.imgui_initialized || s.frames_rendered != 0u)
            return fail("overlay initialized prematurely before command queue observation");
    }

    // Submit a command list on the WARP direct queue so ExecuteCommandLists hook
    // observes the ID3D12CommandQueue*.
    hr = dx12.submit_noop_list();
    if (FAILED(hr))
        return fail_hr("submit_noop_list", hr);
    if (overlay.stats().execute_lists_calls == 0u)
        return fail("ExecuteCommandLists hook did not observe command queue submission");

    // First Present after command queue observation (still hidden): lazily
    // initializes ImGui Win32 + DX12 + WndProc subclass, renders 0 overlay frames.
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (lazy init while hidden)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "lazy init"); rc != 0)
        return rc;

    {
        const Dx12ImGuiStats s = overlay.stats();
        if (!s.imgui_initialized || !s.wndproc_hooked || s.visible ||
            s.frames_rendered != 0u || s.width != kInitialWidth ||
            s.height != kInitialHeight || s.buffer_count != kBufferCount ||
            FAILED(s.last_hr)) {
            return fail("unexpected stats after lazy ImGui initialization");
        }
        if (overlay.window() != window.hwnd)
            return fail("overlay captured unexpected HWND");
    }

    // While hidden, regular keys must pass straight through to the game WndProc.
    (void)SendMessageW(window.hwnd, WM_KEYDOWN, 'A', 0);
    if (g_msg_counts.keydown_a != 1u)
        return fail("WM_KEYDOWN('A') did not pass through while overlay was hidden");

    // Press VK_INSERT to show overlay; verify it toggles visible and is consumed.
    (void)SendMessageW(window.hwnd, WM_KEYDOWN, VK_INSERT, 0);
    if (!overlay.visible() || g_msg_counts.keydown_insert != 0u)
        return fail("VK_INSERT did not toggle overlay visible or leaked to original WndProc");

    // Repeated VK_INSERT (auto-repeat bit 30 set) must NOT toggle visibility.
    (void)SendMessageW(window.hwnd, WM_KEYDOWN, VK_INSERT, static_cast<LPARAM>(1) << 30);
    if (!overlay.visible())
        return fail("auto-repeated VK_INSERT unexpectedly toggled visibility");

    // Frame 1 (visible, pre-resize).
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (visible frame 1)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "frame 1"); rc != 0)
        return rc;

    {
        const Dx12ImGuiStats s = overlay.stats();
        if (s.frames_rendered != 1u || FAILED(s.last_hr) ||
            state.c_render_callbacks != 1u || state.cpp_render_callbacks != 1u ||
            state.observed_offline_ui != 1u || state.frame_logs != 1u || !state.image_drawn ||
            !state.utf8_image_drawn) {
            std::fprintf(stderr,
                         "frame1: frames=%llu last_hr=0x%08lX c=%u cpp=%u offline=%u logs=%u image=%d utf8=%d\n",
                         static_cast<unsigned long long>(s.frames_rendered),
                         static_cast<unsigned long>(s.last_hr),
                         state.c_render_callbacks, state.cpp_render_callbacks,
                         state.observed_offline_ui, state.frame_logs,
                         state.image_drawn ? 1 : 0, state.utf8_image_drawn ? 1 : 0);
            return fail("unexpected counts after visible ImGui frame 1 or draw_image failed");
        }
        if (state.font_available &&
            (state.font_id == 0u || !state.font_deduped || !state.font_reject_dot ||
             !state.font_reject_txt || state.font_push_frame1 != 0)) {
            std::fprintf(stderr,
                         "font frame1: id=%u big=%u dedupe=%d dot=%d txt=%d push=%d\n",
                         state.font_id, state.font_id_big, state.font_deduped ? 1 : 0,
                         state.font_reject_dot ? 1 : 0, state.font_reject_txt ? 1 : 0,
                         state.font_push_frame1);
            return fail("custom font load, dedupe, or rejection failed on frame 1");
        }
        if (!state.canvas_bounds_rejected || state.canvas_id == 0u || !state.canvas_updated ||
            !state.canvas_drew_frame1 ||
            state.viewport_w_frame1 != static_cast<float>(kInitialWidth) ||
            state.viewport_h_frame1 != static_cast<float>(kInitialHeight)) {
            return fail("live canvas creation/update/draw or viewport_size failed on frame 1");
        }
    }
    {
        std::error_code ec;
        std::filesystem::remove(utf8_asset, ec);
    }

    // ResizeBuffers (640x360 -> 800x450): detour releases per-buffer RTVs first.
    hr = dx12.wait_for_gpu();
    if (FAILED(hr))
        return fail_hr("wait_for_gpu before ResizeBuffers", hr);

    hr = dx12.swap_chain->ResizeBuffers(
        kBufferCount, kResizedWidth, kResizedHeight, DXGI_FORMAT_R8G8B8A8_UNORM, 0u);
    if (FAILED(hr))
        return fail_hr("IDXGISwapChain3::ResizeBuffers (hooked)", hr);
    if (overlay.stats().resize_count != 1u)
        return fail("ResizeBuffers detour did not record resize");

    // Frame 2 (visible, post-resize): lazily recreates RTVs and renders at 800x450.
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (visible frame 2 post-resize)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "frame 2 post-resize"); rc != 0)
        return rc;

    {
        const Dx12ImGuiStats s = overlay.stats();
        if (s.frames_rendered != 2u || s.width != kResizedWidth ||
            s.height != kResizedHeight || s.buffer_count != kBufferCount ||
            FAILED(s.last_hr) ||
            state.c_render_callbacks != 2u || state.cpp_render_callbacks != 2u ||
            state.observed_offline_ui != 2u || state.frame_logs != 2u) {
            return fail("unexpected counts or dimensions after post-resize ImGui frame 2");
        }
        if (state.font_available &&
            (state.font_push_frame2 != 1 || state.font_w <= 0.0f || state.font_h <= 0.0f ||
             state.font_w_big <= state.font_w || state.font_h_big <= state.font_h ||
             !state.font_drew)) {
            std::fprintf(stderr,
                         "font frame2: push=%d w=%f h=%f wbig=%f hbig=%f drew=%d\n",
                         state.font_push_frame2, state.font_w, state.font_h,
                         state.font_w_big, state.font_h_big, state.font_drew ? 1 : 0);
            return fail("custom font was not ready on frame 2");
        }
        if (!state.canvas_drew_frame2 ||
            state.viewport_w_frame2 != static_cast<float>(kInitialWidth) ||
            state.viewport_h_frame2 != static_cast<float>(kInitialHeight)) {
            return fail("live canvas or viewport_size failed on post-resize frame 2");
        }
    }

    // Press VK_F2 to hide overlay; verify Present while hidden does not render.
    (void)SendMessageW(window.hwnd, WM_KEYDOWN, VK_F2, 0);
    if (overlay.visible() || g_msg_counts.keydown_f2 != 0u)
        return fail("VK_F2 did not hide overlay or leaked to original WndProc");

    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (hidden between frames 2 and 3)", hr);
    if (overlay.stats().frames_rendered != 2u || state.c_render_callbacks != 2u)
        return fail("overlay rendered while hidden after VK_F2");

    // Toggle visible again and render Frame 3.
    overlay.toggle_visible();
    if (!overlay.visible())
        return fail("toggle_visible() failed to show overlay");

    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (visible frame 3)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "frame 3"); rc != 0)
        return rc;

    {
        const Dx12ImGuiStats s = overlay.stats();
        if (s.frames_rendered != 3u || FAILED(s.last_hr) ||
            state.c_render_callbacks != 3u || state.cpp_render_callbacks != 3u ||
            state.observed_offline_ui != 3u || state.frame_logs != 3u ||
            !state.canvas_destroyed) {
            return fail("unexpected counts or canvas destroy state after visible ImGui frame 3");
        }
    }

    // Clean teardown + idempotent second uninstall.
    overlay.uninstall();
    overlay.uninstall();

    if (overlay.installed() || overlay.stats().imgui_initialized || overlay.stats().wndproc_hooked)
        return fail("overlay did not fully tear down after uninstall()");

    const LONG_PTR restored_proc = GetWindowLongPtrW(window.hwnd, GWLP_WNDPROC);
    if (restored_proc != reinterpret_cast<LONG_PTR>(&test_window_proc))
        return fail("original HWND WndProc was not restored on uninstall()");

    // Verify post-uninstall Present runs cleanly without invoking overlay.
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (post-uninstall)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "post-uninstall"); rc != 0)
        return rc;
    if (state.c_render_callbacks != 3u || state.cpp_render_callbacks != 3u)
        return fail("overlay callbacks ran after uninstall()");

    session.stop();
    if (state.shutdown_logs != 1u || core.ui_count() != 0u)
        return fail("unexpected plugin shutdown state");

    {
        std::error_code ec;
        std::filesystem::remove_all(asset_root, ec);
    }
    std::printf("VISE DX12 ImGui overlay tests (WARP): vtable discovery + ExecuteCommandLists queue capture, "
                "lazy ImGui init, VK_INSERT/VK_F2 WndProc toggle, ResizeBuffers (640x360 -> 800x450), "
                "3 rendered ImGui frames, and clean teardown passed\n");
    return 0;
#endif
}

} // namespace

int main()
{
    try {
        return run();
    } catch (const std::exception& error) {
        return fail(error.what());
    }
}
