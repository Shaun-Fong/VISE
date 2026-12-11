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
#include "dx12_fixture_config.hpp"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>

namespace {

using Microsoft::WRL::ComPtr;
using vise::core::Dx12OverlayHost;
using vise::offline::Core;
using vise::offline::PluginLoadError;

constexpr UINT kBufferCount = 2;
constexpr UINT kWindowWidth = 640;
constexpr UINT kWindowHeight = 360;
constexpr wchar_t kWindowClassName[] = L"ViseDx12FixtureWindowClass";
constexpr wchar_t kWindowTitle[] = L"VISE DX12 Fixture";

int fail(const char* message)
{
    std::fprintf(stderr, "VISE DX12 fixture: %s\n", message);
    return 1;
}

int fail_hr(const char* step, HRESULT hr)
{
    std::fprintf(stderr, "VISE DX12 fixture: %s failed (HRESULT 0x%08lX)\n",
                 step, static_cast<unsigned long>(hr));
    return 1;
}

int fail_win32(const char* step, DWORD error)
{
    std::fprintf(stderr, "VISE DX12 fixture: %s failed (Win32 error %lu)\n",
                 step, static_cast<unsigned long>(error));
    return 1;
}

struct Options {
    bool headless = false;
    bool has_frame_limit = false;
    bool show_help = false;
    uint32_t frame_limit = 0;
    std::filesystem::path plugin_path = std::filesystem::path(default_ui_fixture);
};

bool parse_positive_uint32(std::string_view text, uint32_t& out) noexcept
{
    if (text.empty())
        return false;
    uint64_t value = 0;
    for (const char ch : text) {
        if (ch < '0' || ch > '9')
            return false;
        value = value * 10u + static_cast<uint64_t>(ch - '0');
        if (value > std::numeric_limits<uint32_t>::max())
            return false;
    }
    if (value == 0)
        return false;
    out = static_cast<uint32_t>(value);
    return true;
}

bool parse_args(int argc, char** argv, Options& options)
{
    bool has_custom_plugin = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--headless") {
            options.headless = true;
        } else if (arg == "--frames") {
            if (i + 1 >= argc) {
                fail("--frames requires a positive integer argument");
                return false;
            }
            uint32_t parsed = 0;
            if (!parse_positive_uint32(argv[++i], parsed)) {
                fail("--frames expects a positive 32-bit integer");
                return false;
            }
            options.has_frame_limit = true;
            options.frame_limit = parsed;
        } else if (arg == "--help" || arg == "-h") {
            options.show_help = true;
            return true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "VISE DX12 fixture: unknown option '%s'\n", argv[i]);
            return false;
        } else {
            if (has_custom_plugin) {
                fail("at most one plugin path may be provided");
                return false;
            }
            options.plugin_path = std::filesystem::path(argv[i]);
            has_custom_plugin = true;
        }
    }
    return true;
}

void print_usage()
{
    std::puts("Usage: vise_dx12_fixture [--headless] [--frames <N>] [<absolute-plugin-path>]");
}

struct FixtureState {
    unsigned loaded_logs = 0;
    unsigned frame_logs = 0;
    unsigned shutdown_logs = 0;
    unsigned observed_callbacks = 0;
    unsigned observed_offline_ui = 0;
};

void log_sink(void* ctx, vise_log_level_t, vise_str_view_t message) noexcept
{
    auto& state = *static_cast<FixtureState*>(ctx);
    const auto text = message.data ? vise::view(message) : std::string_view{};
    if (text == "ui fixture loaded")
        ++state.loaded_logs;
    else if (text == "ui fixture frame")
        ++state.frame_logs;
    else if (text == "ui fixture shutdown")
        ++state.shutdown_logs;
    if (!text.empty())
        std::fwrite(text.data(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
}

void observe_tab(void* ctx, vise_str_view_t tab_name) noexcept
{
    auto& state = *static_cast<FixtureState*>(ctx);
    ++state.observed_callbacks;
    if (tab_name.data && vise::view(tab_name) == "Offline UI")
        ++state.observed_offline_ui;
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

struct FixtureWindow {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    bool class_registered = false;

    ~FixtureWindow()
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
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
        wc.lpszClassName = kWindowClassName;

        if (!RegisterClassExW(&wc))
            return fail_win32("RegisterClassExW", GetLastError());
        class_registered = true;

        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        RECT rect{0, 0, static_cast<LONG>(kWindowWidth), static_cast<LONG>(kWindowHeight)};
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

    void show() const noexcept
    {
        if (hwnd) {
            ShowWindow(hwnd, SW_SHOW);
            UpdateWindow(hwnd);
        }
    }
};

struct Dx12Context {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> command_queue;
    ComPtr<IDXGISwapChain3> swap_chain;
    Dx12OverlayHost overlay;
    bool using_warp = false;

    ~Dx12Context()
    {
        overlay.detach();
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

    int initialize(HWND hwnd, bool prefer_warp)
    {
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr))
            return fail_hr("CreateDXGIFactory1", hr);

        if (prefer_warp) {
            hr = create_warp_device();
            if (FAILED(hr))
                hr = create_hardware_device();
        } else {
            hr = create_hardware_device();
            if (FAILED(hr))
                hr = create_warp_device();
        }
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
        swap_desc.Width = kWindowWidth;
        swap_desc.Height = kWindowHeight;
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

        hr = overlay.attach(swap_chain.Get(), command_queue.Get());
        if (FAILED(hr))
            return fail_hr("Dx12OverlayHost::attach", hr);

        return 0;
    }
};

int render_frame(Dx12Context& dx12, uint32_t frame_index, Core& core, FixtureState& state)
{
    const float phase = static_cast<float>(frame_index % 120u) / 120.0f;
    const float clear_color[4] = {
        0.08f + 0.08f * phase,
        0.12f + 0.10f * (1.0f - phase),
        0.18f + 0.06f * phase,
        1.0f,
    };

    HRESULT hr = dx12.overlay.render_frame(core, clear_color, true, observe_tab, &state);
    if (FAILED(hr))
        return fail_hr("Dx12OverlayHost::render_frame", hr);

    hr = dx12.overlay.present_and_wait(0, 0);
    if (FAILED(hr))
        return fail_hr("Dx12OverlayHost::present_and_wait", hr);

    return 0;
}

int run(const Options& options)
{
    if (!options.plugin_path.is_absolute() || !std::filesystem::is_regular_file(options.plugin_path))
        return fail("expected the absolute path to a trusted plugin file");

    // Window outlives DX12 swap chain; module outlives core and plugin session.
    FixtureWindow window;
    if (const int rc = window.create(); rc != 0)
        return rc;

    Dx12Context dx12;
    if (const int rc = dx12.initialize(window.hwnd, options.headless); rc != 0)
        return rc;

    FixtureState state{};
    OfflineModule module(options.plugin_path);
    Core core(log_sink, &state, true);
    if (!core.overlay_enabled())
        return fail("overlay-enabled core did not expose overlay capability");

    Core::Plugin session(core);
    const auto diag = vise::offline::start_offline_plugin(module, session);
    if (diag.error != PluginLoadError::none || diag.status != VISE_OK) {
        std::fprintf(stderr, "VISE DX12 fixture: plugin start failed: %s\n",
                     diag.message.c_str());
        return 1;
    }

    if (options.headless) {
        const uint32_t target_frames = options.has_frame_limit ? options.frame_limit : 3u;
        if (state.loaded_logs != 1 || core.ui_count() != 1)
            return fail("expected ui fixture load log and 1 registered UI tab after plugin init");

        uint32_t rendered = 0;
        for (uint32_t frame = 0; frame < target_frames; ++frame) {
            if (const int rc = render_frame(dx12, frame, core, state); rc != 0)
                return rc;
            ++rendered;
        }

        if (rendered != target_frames ||
            state.observed_callbacks != target_frames ||
            state.observed_offline_ui != target_frames ||
            state.frame_logs != target_frames) {
            std::fprintf(stderr,
                         "VISE DX12 fixture: unexpected headless UI counts "
                         "(rendered=%u, observed=%u, offline_ui=%u, frame_logs=%u, expected=%u)\n",
                         rendered,
                         state.observed_callbacks,
                         state.observed_offline_ui,
                         state.frame_logs,
                         target_frames);
            return 1;
        }

        session.stop();
        if (state.shutdown_logs != 1 || core.ui_count() != 0) {
            std::fprintf(stderr,
                         "VISE DX12 fixture: unexpected shutdown state "
                         "(shutdown_logs=%u, ui_count=%zu)\n",
                         state.shutdown_logs,
                         core.ui_count());
            return 1;
        }

        if (const int rc = render_frame(dx12, rendered, core, state); rc != 0)
            return rc;
        if (state.observed_callbacks != target_frames ||
            state.observed_offline_ui != target_frames ||
            state.frame_logs != target_frames) {
            return fail("UI callback executed on post-shutdown frame");
        }
        if (dx12.overlay.stats().frames_presented != static_cast<uint64_t>(target_frames) + 1u)
            return fail("unexpected Dx12OverlayHost frame counter after headless run");

        std::printf("VISE DX12 fixture (%s): %u active frames + 1 post-shutdown frame passed\n",
                    dx12.using_warp ? "WARP" : "hardware",
                    rendered);
        return 0;
    }

    window.show();
    uint32_t rendered = 0;
    bool running = true;
    while (running) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running)
            break;

        if (const int rc = render_frame(dx12, rendered, core, state); rc != 0)
            return rc;
        ++rendered;

        if (options.has_frame_limit && rendered >= options.frame_limit)
            break;
    }

    session.stop();
    std::printf("VISE DX12 fixture (%s): rendered %u frames and stopped cleanly\n",
                dx12.using_warp ? "WARP" : "hardware",
                rendered);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    Options options;
    if (!parse_args(argc, argv, options)) {
        print_usage();
        return 1;
    }
    if (options.show_help) {
        print_usage();
        return 0;
    }
    try {
        return run(options);
    } catch (const std::exception& error) {
        return fail(error.what());
    }
}
