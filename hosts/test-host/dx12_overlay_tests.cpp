#ifndef _WIN32
#  error "dx12_overlay_tests.cpp is Windows-only"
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

#include <vise/dx12_overlay_host.hpp>
#include <vise/offline_core.hpp>
#include <vise.hpp>

#include <vise/offline_plugin.hpp>
#include "dx12_overlay_test_config.hpp"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string_view>

namespace {

using Microsoft::WRL::ComPtr;
using vise::core::Dx12FrameStats;
using vise::core::Dx12OverlayHost;
using vise::offline::Core;
using vise::offline::PluginLoadError;

constexpr UINT kInitialWidth = 640;
constexpr UINT kInitialHeight = 360;
constexpr UINT kResizedWidth = 800;
constexpr UINT kResizedHeight = 450;
constexpr UINT kBufferCount = 2;
constexpr wchar_t kWindowClassName[] = L"ViseDx12OverlayTestWindowClass";
constexpr wchar_t kWindowTitle[] = L"VISE DX12 Overlay Test";

int fail(const char* message)
{
    std::fprintf(stderr, "VISE DX12 overlay tests: %s\n", message);
    return 1;
}

int fail_hr(const char* step, HRESULT hr)
{
    std::fprintf(stderr, "VISE DX12 overlay tests: %s failed (HRESULT 0x%08lX)\n",
                 step, static_cast<unsigned long>(hr));
    return 1;
}

int fail_win32(const char* step, DWORD error)
{
    std::fprintf(stderr, "VISE DX12 overlay tests: %s failed (Win32 error %lu)\n",
                 step, static_cast<unsigned long>(error));
    return 1;
}

struct TestState {
    unsigned loaded_logs = 0;
    unsigned frame_logs = 0;
    unsigned shutdown_logs = 0;
    unsigned observed_callbacks = 0;
    unsigned observed_offline_ui = 0;
};

void log_sink(void* ctx, vise_log_level_t, vise_str_view_t message) noexcept
{
    auto& state = *static_cast<TestState*>(ctx);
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
    auto& state = *static_cast<TestState*>(ctx);
    ++state.observed_callbacks;
    if (tab_name.data && vise::view(tab_name) == "Offline UI")
        ++state.observed_offline_ui;
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

struct HiddenWindow {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    bool class_registered = false;

    ~HiddenWindow()
    {
        if (hwnd) {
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
        wc.lpfnWndProc = window_proc;
        wc.hInstance = instance;
        wc.lpszClassName = kWindowClassName;

        if (!RegisterClassExW(&wc))
            return fail_win32("RegisterClassExW", GetLastError());
        class_registered = true;

        const DWORD style = WS_OVERLAPPEDWINDOW;
        RECT rect{0, 0, static_cast<LONG>(kInitialWidth), static_cast<LONG>(kInitialHeight)};
        if (!AdjustWindowRect(&rect, style, FALSE))
            return fail_win32("AdjustWindowRect", GetLastError());

        hwnd = CreateWindowExW(
            0,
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
        if (!hwnd)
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
    bool using_warp = false;

    ~WarpDx12Fixture()
    {
        swap_chain.Reset();
        command_queue.Reset();
        device.Reset();
        adapter.Reset();
        factory.Reset();
    }

    HRESULT create_warp_device()
    {
        ComPtr<IDXGIAdapter1> warp_adapter;
        HRESULT hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&warp_adapter));
        if (FAILED(hr))
            return hr;
        ComPtr<ID3D12Device> warp_device;
        hr = D3D12CreateDevice(warp_adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                               IID_PPV_ARGS(&warp_device));
        if (FAILED(hr))
            return hr;
        adapter = warp_adapter;
        device = warp_device;
        using_warp = true;
        return S_OK;
    }

    HRESULT create_hardware_device()
    {
        HRESULT last_hr = DXGI_ERROR_NOT_FOUND;
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter1> candidate;
            const HRESULT enum_hr = factory->EnumAdapters1(index, &candidate);
            if (enum_hr == DXGI_ERROR_NOT_FOUND)
                break;
            if (FAILED(enum_hr))
                return enum_hr;

            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(candidate->GetDesc1(&desc)))
                continue;
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
                continue;

            ComPtr<ID3D12Device> hw_device;
            const HRESULT create_hr = D3D12CreateDevice(
                candidate.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&hw_device));
            if (SUCCEEDED(create_hr)) {
                adapter = candidate;
                device = hw_device;
                using_warp = false;
                return S_OK;
            }
            last_hr = create_hr;
        }
        return last_hr;
    }

    int initialize(HWND hwnd)
    {
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr))
            return fail_hr("CreateDXGIFactory1", hr);

        hr = create_warp_device();
        if (FAILED(hr))
            hr = create_hardware_device();
        if (FAILED(hr))
            return fail_hr("D3D12CreateDevice", hr);

        D3D12_COMMAND_QUEUE_DESC queue_desc{};
        queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        queue_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        queue_desc.NodeMask = 0;
        hr = device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&command_queue));
        if (FAILED(hr))
            return fail_hr("ID3D12Device::CreateCommandQueue", hr);

        DXGI_SWAP_CHAIN_DESC1 swap_desc{};
        swap_desc.Width = kInitialWidth;
        swap_desc.Height = kInitialHeight;
        swap_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        swap_desc.Stereo = FALSE;
        swap_desc.SampleDesc.Count = 1;
        swap_desc.SampleDesc.Quality = 0;
        swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swap_desc.BufferCount = kBufferCount;
        swap_desc.Scaling = DXGI_SCALING_STRETCH;
        swap_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        swap_desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
        swap_desc.Flags = 0;

        ComPtr<IDXGISwapChain1> swap_chain1;
        hr = factory->CreateSwapChainForHwnd(
            command_queue.Get(),
            hwnd,
            &swap_desc,
            nullptr,
            nullptr,
            &swap_chain1);
        if (FAILED(hr))
            return fail_hr("IDXGIFactory4::CreateSwapChainForHwnd", hr);

        hr = factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        if (FAILED(hr))
            return fail_hr("IDXGIFactory4::MakeWindowAssociation", hr);

        hr = swap_chain1.As(&swap_chain);
        if (FAILED(hr))
            return fail_hr("IDXGISwapChain1::As(IDXGISwapChain3)", hr);

        return 0;
    }
};

int run()
{
    const std::filesystem::path plugin_path(ui_fixture_path);
    if (!plugin_path.is_absolute() || !std::filesystem::is_regular_file(plugin_path))
        return fail("ui-fixture path is missing or not absolute");

    HiddenWindow window;
    if (const int rc = window.create(); rc != 0)
        return rc;

    WarpDx12Fixture dx12;
    if (const int rc = dx12.initialize(window.hwnd); rc != 0)
        return rc;

    Dx12OverlayHost overlay;
    if (overlay.attached())
        return fail("new Dx12OverlayHost should start detached");

    if (overlay.attach(nullptr, nullptr) != E_INVALIDARG || overlay.attached())
        return fail("attach(nullptr, nullptr) should fail with E_INVALIDARG");

    HRESULT hr = overlay.attach(dx12.swap_chain.Get(), dx12.command_queue.Get());
    if (FAILED(hr))
        return fail_hr("Dx12OverlayHost::attach", hr);
    if (!overlay.attached())
        return fail("Dx12OverlayHost::attached() returned false after attach");

    {
        const Dx12FrameStats s = overlay.stats();
        if (s.width != kInitialWidth || s.height != kInitialHeight ||
            s.buffer_count != kBufferCount || s.resize_count != 0 ||
            s.frames_presented != 0 || FAILED(s.last_hr)) {
            return fail("unexpected initial Dx12FrameStats after attach");
        }
    }

    TestState state{};
    OfflineModule module(plugin_path);
    Core core(log_sink, &state, true);
    if (!core.overlay_enabled())
        return fail("overlay-enabled core did not report overlay capability");

    Core::Plugin session(core);
    const auto diag = vise::offline::start_offline_plugin(module, session);
    if (diag.error != PluginLoadError::none || diag.status != VISE_OK) {
        std::fprintf(stderr, "VISE DX12 overlay tests: plugin start failed: %s\n",
                     diag.message.c_str());
        return 1;
    }

    if (state.loaded_logs != 1 || core.ui_count() != 1)
        return fail("expected 1 ui fixture load log and 1 UI registration");

    const float clear_color[4] = {0.10f, 0.14f, 0.20f, 1.0f};
    for (unsigned frame = 0; frame < 2u; ++frame) {
        hr = overlay.render_frame(core, clear_color, true, observe_tab, &state);
        if (FAILED(hr))
            return fail_hr("render_frame (pre-resize)", hr);
        hr = dx12.swap_chain->Present(0, 0);
        if (FAILED(hr))
            return fail_hr("Present (pre-resize)", hr);
    }

    if (state.observed_callbacks != 2 ||
        state.observed_offline_ui != 2 ||
        state.frame_logs != 2 ||
        overlay.stats().frames_presented != 2) {
        return fail("unexpected counts after 2 pre-resize frames");
    }

    // Exercise live ResizeBuffers lifecycle.
    overlay.before_resize();
    if (overlay.render_frame(core, nullptr, false, observe_tab, &state) != E_UNEXPECTED)
        return fail("render_frame should reject calls while resize is pending");
    if (state.observed_callbacks != 2 || state.frame_logs != 2)
        return fail("rejected render_frame during resize must not dispatch UI");

    hr = dx12.swap_chain->ResizeBuffers(
        kBufferCount, kResizedWidth, kResizedHeight, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    if (FAILED(hr))
        return fail_hr("IDXGISwapChain3::ResizeBuffers", hr);

    hr = overlay.after_resize();
    if (FAILED(hr))
        return fail_hr("Dx12OverlayHost::after_resize", hr);

    {
        const Dx12FrameStats s = overlay.stats();
        if (s.width != kResizedWidth || s.height != kResizedHeight ||
            s.buffer_count != kBufferCount || s.resize_count != 1 ||
            FAILED(s.last_hr)) {
            std::fprintf(stderr,
                         "VISE DX12 overlay tests: unexpected post-resize stats "
                         "(%ux%u, buffers=%u, resizes=%u, hr=0x%08lX)\n",
                         s.width, s.height, s.buffer_count, s.resize_count,
                         static_cast<unsigned long>(s.last_hr));
            return 1;
        }
    }

    // Render 2 more frames with clear_target=false (live-game overlay compositing).
    for (unsigned frame = 0; frame < 2u; ++frame) {
        const float* color_arg = (frame == 0u) ? nullptr : clear_color;
        hr = overlay.render_frame(core, color_arg, false, observe_tab, &state);
        if (FAILED(hr))
            return fail_hr("render_frame (post-resize compositing)", hr);
        hr = dx12.swap_chain->Present(0, 0);
        if (FAILED(hr))
            return fail_hr("Present (post-resize compositing)", hr);
    }

    if (state.observed_callbacks != 4 ||
        state.observed_offline_ui != 4 ||
        state.frame_logs != 4 ||
        overlay.stats().frames_presented != 4) {
        return fail("unexpected counts after 2 post-resize compositing frames");
    }

    // Stop plugin cleanly and verify 1 post-shutdown frame dispatches 0 extra callbacks.
    session.stop();
    if (state.shutdown_logs != 1 || core.ui_count() != 0)
        return fail("unexpected plugin shutdown state");

    hr = overlay.render_frame(core, nullptr, false, observe_tab, &state);
    if (FAILED(hr))
        return fail_hr("render_frame (post-shutdown)", hr);
    hr = dx12.swap_chain->Present(0, 0);
    if (FAILED(hr))
        return fail_hr("Present (post-shutdown)", hr);

    if (state.observed_callbacks != 4 ||
        state.observed_offline_ui != 4 ||
        state.frame_logs != 4 ||
        overlay.stats().frames_presented != 5) {
        return fail("UI callback fired on post-shutdown frame");
    }

    hr = overlay.wait_for_gpu();
    if (FAILED(hr))
        return fail_hr("Dx12OverlayHost::wait_for_gpu", hr);

    // Detach idempotency check.
    overlay.detach();
    if (overlay.attached())
        return fail("overlay still reported attached after first detach");
    overlay.detach();
    if (overlay.attached())
        return fail("overlay still reported attached after second detach");

    std::printf("VISE DX12 overlay tests (%s): attach, 2 clear frames, live ResizeBuffers (640x360 -> 800x450), "
                "2 compositing frames, post-shutdown frame, and idempotent detach passed\n",
                dx12.using_warp ? "WARP" : "hardware");
    return 0;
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
