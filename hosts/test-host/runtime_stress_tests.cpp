/*
 * VISE Runtime Hardening & Portability Stress Tests.
 *
 * Cross-platform C++20 CTest suite (Windows + Linux, zero <Windows.h> dependency)
 * covering:
 *  1. Synthetic split /proc/self/maps PE64 segment layouts, VMA-straddling code
 *     prologues, malformed/NUL-corrupted lines, kernel special mappings, and
 *     500-VMA fragmented near-RIP gap search.
 *  2. Repeated plugin fault quarantine & recovery across 24 consecutive hardware
 *     fault cycles (read AV, write AV, int divide-by-zero), multi-slot cleanup,
 *     sibling plugin survival, and nested invoke_guarded frames.
 *  3. vise.ini edge-case parsing (UTF-8 BOM, CRLF, long comment lines, duplicate
 *     keys, embedded NUL bytes, oversized >256 KiB input, empty values, out-of-range
 *     integers, and path traversal rejection).
 *  4. Native invoker / ABI 1.1 boundary invariants (32-byte-aligned 128-byte AVX2
 *     return buffer canaries, 32-arg marshaling, and stale return-slot zeroing).
 */

#include <vise/core_config.hpp>
#include <vise/fault_guard.hpp>
#include <vise/native_registry.hpp>
#include <vise/offline_core.hpp>
#include <vise/profile.hpp>
#include <vise.hpp>

#include "linux_inline_hook.hpp"
#include "linux_pdata_scanner.hpp"
#include "proc_maps_parser.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef exception_code
#  undef exception_code
#endif

#if defined(_MSC_VER)
#  define VISE_STRESS_NOINLINE __declspec(noinline)
#  define VISE_STRESS_NO_UBSAN
#elif defined(__GNUC__) && !defined(__clang__)
#  define VISE_STRESS_NOINLINE __attribute__((noinline, noipa))
#  define VISE_STRESS_NO_UBSAN __attribute__((no_sanitize("undefined")))
#else
#  define VISE_STRESS_NOINLINE __attribute__((noinline))
#  define VISE_STRESS_NO_UBSAN __attribute__((no_sanitize("undefined")))
#endif

namespace {

using vise::core::CoreConfig;
using vise::core::FaultReport;
using vise::core::NativeCallContext;
using vise::core::NativeRegistry;
using vise::core::invoke_guarded;
using vise::core::parse_core_config;
using vise::offline::Core;

#define CHECK(...)                                                                           \
    do {                                                                                     \
        if (!(__VA_ARGS__)) {                                                                \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __func__, __LINE__, #__VA_ARGS__);   \
            return false;                                                                    \
        }                                                                                    \
    } while (false)

template <typename T>
void write_le(std::vector<uint8_t>& buf, std::size_t offset, T value)
{
    if (offset + sizeof(T) <= buf.size())
        std::memcpy(buf.data() + offset, &value, sizeof(T));
}

std::vector<uint8_t> build_synthetic_pe64(uint32_t image_size,
                                          uint32_t coff_timestamp,
                                          uint32_t pdata_rva,
                                          uint32_t pdata_size)
{
    std::vector<uint8_t> img(image_size, 0u);
    write_le<uint16_t>(img, 0u, vise::linux_preload::pe_dos_signature);
    write_le<int32_t>(img, 60u, 0x80);

    constexpr std::size_t nt_off = 0x80u;
    write_le<uint32_t>(img, nt_off, vise::linux_preload::pe_nt_signature);

    constexpr std::size_t coff_off = nt_off + 4u;
    write_le<uint16_t>(img, coff_off + 0u, 0x8664u);
    write_le<uint16_t>(img, coff_off + 2u, 4u);
    write_le<uint32_t>(img, coff_off + 4u, coff_timestamp);
    write_le<uint16_t>(img, coff_off + 16u, 240u);

    constexpr std::size_t opt_off = coff_off + 20u;
    write_le<uint16_t>(img, opt_off + 0u, vise::linux_preload::pe_optional_hdr64_magic);
    write_le<uint32_t>(img, opt_off + 56u, image_size);
    write_le<uint32_t>(img, opt_off + 108u, 16u);

    constexpr std::size_t exc_off = opt_off + 112u + 3u * 8u;
    write_le<uint32_t>(img, exc_off + 0u, pdata_rva);
    write_le<uint32_t>(img, exc_off + 4u, pdata_size);
    return img;
}

struct SyntheticMemorySpace {
    struct Region {
        uint64_t base = 0u;
        const uint8_t* data = nullptr;
        std::size_t size = 0u;
    };

    std::vector<Region> regions;

    static bool read(uint64_t address,
                     std::byte* out,
                     std::size_t length,
                     void* user) noexcept
    {
        if (!out || !user || length == 0u)
            return false;
        const auto* space = static_cast<const SyntheticMemorySpace*>(user);
        for (const auto& region : space->regions) {
            if (address >= region.base &&
                address < region.base + region.size &&
                length <= (region.base + region.size) - address) {
                const auto offset = static_cast<std::size_t>(address - region.base);
                std::memcpy(out, region.data + offset, length);
                return true;
            }
        }
        return false;
    }
};

// -----------------------------------------------------------------------------
// 1. Split /proc/self/maps PE64 segment layouts & malformed lines stress test
// -----------------------------------------------------------------------------

bool test_proc_maps_split_pe64_and_malformed_stress()
{
    // Embedded NUL byte in line must be rejected cleanly.
    std::string nul_line("0000000140000000-0000000140001000 r-xp 00000000 00:00 0 /bin/ok");
    nul_line[10] = '\0';
    CHECK(!vise::linux_preload::parse_proc_maps_line(nul_line).has_value());

    std::string nul_in_path("0000000140000000-0000000140001000 r-xp 00000000 00:00 0 /bin/a");
    nul_in_path.push_back('\0');
    nul_in_path.append("b");
    CHECK(!vise::linux_preload::parse_proc_maps_line(nul_in_path).has_value());

    // Build a 500+ VMA /proc/self/maps fixture with decoys, kernel special mappings,
    // malformed lines, and a multi-segment split PE64 image whose script_tick prologue
    // straddles the boundary between two adjacent r-xp .text VMAs (0x140004FF8..0x140005008).
    constexpr uint32_t image_size = 0x10000u;
    constexpr uint32_t timestamp = 0x6AF783D4u;
    constexpr uint32_t straddle_rva = 0x4FF8u;
    const std::vector<uint8_t> prologue = {
        0x41u, 0x57u, 0x41u, 0x56u, 0x41u, 0x55u, 0x41u, 0x54u,
        0x56u, 0x57u, 0x55u, 0x53u, 0x48u, 0x83u, 0xECu, 0x28u,
    };

    auto pe_bytes = build_synthetic_pe64(image_size, timestamp, 0x8000u, 24u);
    std::memcpy(pe_bytes.data() + straddle_rva, prologue.data(), prologue.size());

    vise::core::Profile profile{};
    profile.build = "1.0.2.1";
    profile.executable = "game_scarlett_master.exe";
    profile.pe_image_size = image_size;
    profile.coff_timestamp = timestamp;
    profile.script_tick = vise::core::ScriptTickHook{
        straddle_rva,
        prologue,
        static_cast<uint32_t>(prologue.size()),
    };

    std::ostringstream oss;
    SyntheticMemorySpace mem{};

    // Kernel special mappings containing exact PE bytes must be skipped.
    oss << "0000000010000000-0000000010010000 r-xp 00000000 00:00 0 [uprobes]\n";
    oss << "0000000010020000-0000000010030000 r-xp 00000000 00:00 0 [vectors]\n";
    oss << "0000000010040000-0000000010050000 r-xp 00000000 00:00 0 [vvar_vclock]\n";
    mem.regions.push_back({0x10000000ULL, pe_bytes.data(), pe_bytes.size()});
    mem.regions.push_back({0x10020000ULL, pe_bytes.data(), pe_bytes.size()});
    mem.regions.push_back({0x10040000ULL, pe_bytes.data(), pe_bytes.size()});

    // 480 fragmented rw-p staging/heap VMAs + periodic malformed lines.
    for (uint64_t i = 0u; i < 480u; ++i) {
        const uint64_t base = 0x20000000ULL + i * 0x20000ULL;
        const uint64_t end = base + 0x10000ULL;
        char line_buf[128]{};
        std::snprintf(line_buf, sizeof(line_buf), "%016llx-%016llx rw-p 00000000 00:00 0\n",
                      static_cast<unsigned long long>(base),
                      static_cast<unsigned long long>(end));
        oss << line_buf;
        if ((i % 40u) == 0u) {
            mem.regions.push_back({base, pe_bytes.data(), pe_bytes.size()});
            oss << "corrupted line with no range\n";
            oss << "zzzz-ffff r-xp 00000000 00:00 0 /bad\n";
        }
    }

    // Real multi-segment split PE64 image at 0x140000000:
    //   0x140000000-0x140001000 r--p (header)
    //   0x140001000-0x140002000 ---p (guard)
    //   0x140002000-0x140005000 r-xp (.text part 1)
    //   0x140005000-0x140008000 r-xp (.text part 2; prologue straddles 0x140004FF8..0x140005008)
    //   0x140008000-0x14000A000 r--p (.rdata/.pdata)
    //   0x14000A000-0x140010000 rw-p (.data)
    constexpr uint64_t real_base = 0x0000000140000000ULL;
    oss << "0000000140000000-0000000140001000 r--p 00000000 00:00 0\r\n"
        << "0000000140001000-0000000140002000 ---p 00001000 00:00 0\r\n"
        << "0000000140002000-0000000140005000 r-xp 00002000 00:00 0\r\n"
        << "0000000140005000-0000000140008000 r-xp 00005000 00:00 0\r\n"
        << "0000000140008000-000000014000a000 r--p 00008000 00:00 0\r\n"
        << "000000014000a000-0000000140010000 rw-p 0000a000 00:00 0\r\n";
    mem.regions.push_back({real_base, pe_bytes.data(), pe_bytes.size()});

    const auto maps = vise::linux_preload::parse_proc_maps(oss.str());
    CHECK(maps.size() == 3u + 480u + 6u);

    const auto match = vise::linux_preload::find_mapped_pe_in_maps(
        maps, profile, &SyntheticMemorySpace::read, &mem);
    CHECK(match.has_value());
    CHECK(static_cast<uint64_t>(match->base_address) == real_base);
    CHECK(match->identity.image_size == image_size);
    CHECK(match->identity.coff_timestamp == timestamp);

    // Near-RIP gap finder across the fragmented 489-VMA map.
    const auto gap = vise::linux_preload::find_near_rip_gap(
        maps, real_base + straddle_rva, 4096u, 4096u);
    CHECK(gap.has_value());
    if (gap.has_value()) {
        CHECK((*gap % 4096u) == 0u);
        std::array<uint8_t, 5> rel{};
        CHECK(vise::linux_preload::encode_rel32_jmp(real_base + straddle_rva, *gap, rel));
        for (const auto& entry : maps)
            CHECK(!entry.contains(*gap, 4096u));
    }

    return true;
}

// -----------------------------------------------------------------------------
// 2. Repeated fault quarantine & recovery stress test
// -----------------------------------------------------------------------------

#if (defined(_WIN32) && defined(_MSC_VER)) || defined(__linux__)

enum class FaultMode {
    read_av,
    write_av,
    div_zero,
};

struct FaultStressState {
    FaultMode mode = FaultMode::read_av;
    uint32_t primary_entries = 0u;
    uint32_t secondary_leaks = 0u;
    uint32_t ui_leaks = 0u;
    uint32_t unexpected_shutdowns = 0u;
    uint32_t healthy_ticks = 0u;
    uint32_t healthy_ui_calls = 0u;
    uint32_t error_logs = 0u;
};

FaultStressState* g_stress_state = nullptr;

VISE_STRESS_NOINLINE VISE_STRESS_NO_UBSAN void trigger_fault_mode(FaultMode mode)
{
    if (mode == FaultMode::read_av) {
        const volatile std::uintptr_t addr = 0x40u;
        const auto* ptr = reinterpret_cast<const volatile int*>(addr);
        const int v = *ptr;
        (void)v;
    } else if (mode == FaultMode::write_av) {
        const volatile std::uintptr_t addr = 0x80u;
        auto* ptr = reinterpret_cast<volatile int*>(addr);
        *ptr = 0x1234;
    } else {
        volatile int num = 42;
        volatile int den = 0;
        volatile int res = num / den;
        (void)res;
    }
}

void VISE_CALL stress_fault_primary_tick(void* user, double)
{
    auto* state = static_cast<FaultStressState*>(user);
    ++state->primary_entries;
    trigger_fault_mode(state->mode);
}

void VISE_CALL stress_fault_secondary_tick(void* user, double)
{
    auto* state = static_cast<FaultStressState*>(user);
    ++state->secondary_leaks;
}

void VISE_CALL stress_fault_ui(void* user)
{
    auto* state = static_cast<FaultStressState*>(user);
    ++state->ui_leaks;
}

void VISE_CALL stress_fault_shutdown(const vise_host_api_v1*)
{
    if (g_stress_state)
        ++g_stress_state->unexpected_shutdowns;
}

vise_status_t VISE_CALL stress_fault_plugin_init(const vise_host_api_v1* host,
                                                 vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;
    if (const auto st = vise::fill_info(info, "stress-fault-plugin", "0.3.0", "VISE");
        st != VISE_OK)
        return st;

    vise_handle_t h1{};
    vise_handle_t h2{};
    vise_handle_t hui{};
    if (const auto st = api.register_tick(stress_fault_primary_tick, g_stress_state, &h1);
        st != VISE_OK)
        return st;
    if (const auto st = api.register_tick(stress_fault_secondary_tick, g_stress_state, &h2);
        st != VISE_OK)
        return st;
    return api.register_ui("StressFaultTab", stress_fault_ui, g_stress_state, &hui);
}

void VISE_CALL stress_healthy_tick(void* user, double)
{
    auto* state = static_cast<FaultStressState*>(user);
    ++state->healthy_ticks;
}

void VISE_CALL stress_healthy_ui(void* user)
{
    auto* state = static_cast<FaultStressState*>(user);
    ++state->healthy_ui_calls;
}

vise_status_t VISE_CALL stress_healthy_plugin_init(const vise_host_api_v1* host,
                                                   vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;
    if (const auto st = vise::fill_info(info, "stress-healthy-plugin", "0.3.0", "VISE");
        st != VISE_OK)
        return st;

    vise_handle_t ht{};
    vise_handle_t hui{};
    if (const auto st = api.register_tick(stress_healthy_tick, g_stress_state, &ht);
        st != VISE_OK)
        return st;
    return api.register_ui("StressHealthyTab", stress_healthy_ui, g_stress_state, &hui);
}

void stress_log_sink(void* ctx, vise_log_level_t level, vise_str_view_t) noexcept
{
    auto* state = static_cast<FaultStressState*>(ctx);
    if (state && level == VISE_LOG_ERROR)
        ++state->error_logs;
}

struct NestedGuardState {
    FaultReport inner_report{};
    bool after_inner_reached = false;
};

void nested_inner_fault(void*)
{
    trigger_fault_mode(FaultMode::read_av);
}

void nested_outer_fn(void* user)
{
    auto* state = static_cast<NestedGuardState*>(user);
    state->inner_report = invoke_guarded(nested_inner_fault, nullptr);
    state->after_inner_reached = true;
}

bool test_repeated_fault_quarantine_and_recovery()
{
    FaultStressState state{};
    g_stress_state = &state;

    Core core(&stress_log_sink, &state, /*enable_overlay=*/true);
    Core::Plugin healthy(core);
    Core::Plugin faulty(core);

    CHECK(healthy.start(stress_healthy_plugin_init, nullptr) == VISE_OK);
    CHECK(core.ui_count() == 1u);

    constexpr uint32_t cycles = 24u;
    const FaultMode modes[3] = {FaultMode::read_av, FaultMode::write_av, FaultMode::div_zero};

    for (uint32_t i = 0u; i < cycles; ++i) {
        state.mode = modes[i % 3u];
        CHECK(faulty.start(stress_fault_plugin_init, stress_fault_shutdown) == VISE_OK);
        CHECK(!faulty.faulted());
        CHECK(core.ui_count() == 2u);

        // First dispatch triggers fault on primary tick -> immediate quarantine.
        // Secondary tick must NOT run; healthy sibling tick MUST run.
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(faulty.faulted());
        CHECK(faulty.info() == nullptr);
        CHECK(core.ui_count() == 1u);

        const uint32_t expected_code =
            (state.mode == FaultMode::div_zero) ? 0xC0000094u : 0xC0000005u;
        CHECK(faulty.last_fault().exception_code == expected_code);
        CHECK(faulty.last_fault().fault_ip != 0u);

        // Follow-up tick and UI dispatch must only invoke healthy sibling.
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(core.dispatch_ui() == VISE_OK);

        // Stopping an already-quarantined plugin must remain a no-op.
        faulty.stop();
    }

    CHECK(state.primary_entries == cycles);
    CHECK(state.secondary_leaks == 0u);
    CHECK(state.ui_leaks == 0u);
    CHECK(state.unexpected_shutdowns == 0u);
    CHECK(state.healthy_ticks == cycles * 2u);
    CHECK(state.healthy_ui_calls == cycles);
    CHECK(state.error_logs == cycles);
    CHECK(!healthy.faulted());

    // Nested invoke_guarded: inner fault must unwind cleanly back to outer frame.
    NestedGuardState nested{};
    const FaultReport outer_report = invoke_guarded(nested_outer_fn, &nested);
    CHECK(!outer_report.faulted);
    CHECK(nested.after_inner_reached);
    CHECK(nested.inner_report.faulted);
    CHECK(nested.inner_report.exception_code == 0xC0000005u);

    healthy.stop();
    g_stress_state = nullptr;
    return true;
}

#endif // Windows MSVC or Linux

// -----------------------------------------------------------------------------
// 3. vise.ini edge-case parsing stress test
// -----------------------------------------------------------------------------

bool test_vise_ini_edge_cases()
{
    // UTF-8 BOM + CRLF + tabs + inline comments + long comment line + duplicate keys (last wins).
    std::string ini;
    ini.append("\xEF\xBB\xBF");
    ini.append("# ");
    ini.append(4096u, 'x');
    ini.append("\r\n");
    ini.append("  [  VISE  ]  ; section comment\r\n");
    ini.append("tick_hz = 30 # initial\r\n");
    ini.append("tick_hz = 00000144 ; leading zeros, overrides previous\r\n");
    ini.append("\tpoll_interval_ms\t=\t5\t# min bound\r\n");
    ini.append("log_level = TrAcE\r\n");
    ini.append("enable_luau_watch = 1\r\n");
    ini.append("enable_overlay = true\r\n");
    ini.append("profiles_dir = sub/profiles\r\n");
    ini.append("plugins_dir = sub/plugins\r\n");
    ini.append("scripts_dir = sub/scripts\r\n");

    const auto ok = parse_core_config(ini);
    CHECK(ok.ok);
    CHECK(ok.config.tick_hz == 144u);
    CHECK(ok.config.poll_interval_ms == 5u);
    CHECK(ok.config.min_log_level == VISE_LOG_TRACE);
    CHECK(ok.config.enable_luau_watch);
    CHECK(ok.config.enable_overlay);
    CHECK(ok.config.profiles_dir == "sub/profiles");
    CHECK(ok.config.plugins_dir == "sub/plugins");
    CHECK(ok.config.scripts_dir == "sub/scripts");

    // Embedded NUL byte anywhere (even inside a comment) must be rejected.
    std::string nul_in_comment = "tick_hz = 60 # comment ";
    nul_in_comment.push_back('\0');
    nul_in_comment.append("tail\n");
    const auto nul_res = parse_core_config(nul_in_comment);
    CHECK(!nul_res.ok);
    CHECK(!nul_res.error.empty());

    // Oversized in-memory config (> 256 KiB) must be rejected cleanly.
    std::string oversized(300u * 1024u, ' ');
    const auto oversized_res = parse_core_config(oversized);
    CHECK(!oversized_res.ok);
    CHECK(!oversized_res.error.empty());

    // Out-of-range integers, empty values, malformed sections, and traversal paths.
    for (std::string_view bad : {
             "tick_hz = 0\r\n",
             "tick_hz = 241\r\n",
             "tick_hz = 4294967295\r\n",
             "tick_hz = 99999999999999999999\r\n",
             "tick_hz =   # empty before comment\r\n",
             "poll_interval_ms = 4\r\n",
             "poll_interval_ms = 1001\r\n",
             "[vise] [extra]\r\n",
             "[]\r\n",
             "profiles_dir = a/../../b\r\n",
             "plugins_dir = /absolute/path\r\n",
             "scripts_dir = C:\\Windows\\System32\r\n",
         }) {
        const auto res = parse_core_config(bad);
        CHECK(!res.ok);
        CHECK(!res.error.empty());
        CHECK(res.config.tick_hz == 60u);
    }

    return true;
}

// -----------------------------------------------------------------------------
// 4. Native invoker / ABI 1.1 boundary invariants
// -----------------------------------------------------------------------------

struct Avx2ScratchFixture {
    static constexpr std::size_t kScratchQwords = 16u;
    static constexpr uint64_t kCanary = 0xC0FFEE123456789AULL;

    alignas(32) std::array<uint64_t, 4> pre{kCanary, kCanary, kCanary, kCanary};
    alignas(32) std::array<uint64_t, kScratchQwords> res{};
    alignas(32) std::array<uint64_t, 4> post{kCanary, kCanary, kCanary, kCanary};

    bool intact() const noexcept
    {
        for (uint64_t v : pre) {
            if (v != kCanary)
                return false;
        }
        for (uint64_t v : post) {
            if (v != kCanary)
                return false;
        }
        return true;
    }
};

static_assert(sizeof(Avx2ScratchFixture::res) == 128u);
static_assert(alignof(Avx2ScratchFixture) >= 32u);

struct AbiStressPluginState {
    const vise_host_api_v1* host = nullptr;
    bool all_checks_passed = false;
};

AbiStressPluginState* g_abi_state = nullptr;

vise_status_t handler_echo_32_args(void*, NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != VISE_NATIVE_MAX_ARGS)
        return VISE_ERR_INVALID_ARG;
    uint64_t checksum = 0u;
    for (uint32_t i = 0u; i < ctx.arg_count; ++i)
        checksum ^= (ctx.args[i] + static_cast<uint64_t>(i) * 0x9E3779B97F4A7C15ULL);
    ctx.set_return_u64(checksum, 0u);
    return VISE_OK;
}

vise_status_t handler_single_return(void*, NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(0x1122334455667788ULL, 0u);
    return VISE_OK;
}

void VISE_CALL abi_stress_tick(void* user, double)
{
    auto* state = static_cast<AbiStressPluginState*>(user);
    const auto* host = state->host;
    bool ok = true;

    // 1. 32-arg full-capacity marshaling round-trip.
    {
        vise_native_ctx_v1 call{};
        call.size = sizeof(call);
        call.arg_count = VISE_NATIVE_MAX_ARGS;
        uint64_t expected_checksum = 0u;
        for (uint32_t i = 0u; i < VISE_NATIVE_MAX_ARGS; ++i) {
            const uint64_t val = (static_cast<uint64_t>(i + 1u) << 32u) | (0xA500u + i);
            call.args[i] = val;
            expected_checksum ^= (val + static_cast<uint64_t>(i) * 0x9E3779B97F4A7C15ULL);
        }
        // Pre-poison return slots to verify trailing-slot zeroing.
        for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i)
            call.returns[i] = 0xDEADBEEFDEADBEEFULL;

        const vise_status_t st = host->invoke_native(host->ctx, 0x1001ULL, &call);
        if (st != VISE_OK || call.return_count != 1u || call.returns[0] != expected_checksum)
            ok = false;
        for (uint32_t i = 1u; i < VISE_NATIVE_MAX_RETURNS; ++i) {
            if (call.returns[i] != 0u)
                ok = false;
        }
    }

    // 2. Reusing vise_native_ctx_v1 across a failing call must zero all return slots.
    {
        vise_native_ctx_v1 call{};
        call.size = sizeof(call);
        for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i)
            call.returns[i] = 0xFEEDFACECAFEBABEULL;
        const vise_status_t st = host->invoke_native(host->ctx, 0xDEADBEEF9999ULL, &call);
        if (st != VISE_ERR_NOT_FOUND || call.return_count != 0u)
            ok = false;
        for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i) {
            if (call.returns[i] != 0u)
                ok = false;
        }
    }

    // 3. Interface invoke trailing-slot zeroing & invalid argument rejection.
    {
        vise_native_ctx_v1 call{};
        call.size = sizeof(call);
        for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i)
            call.returns[i] = 0xBBBBBBBBBBBBBBBBULL;
        const vise_status_t st = host->invoke_interface(host->ctx, 0x2001u, 3u, &call);
        if (st != VISE_OK || call.return_count != 1u ||
            call.returns[0] != 0x1122334455667788ULL || call.returns[1] != 0u ||
            call.returns[2] != 0u || call.returns[3] != 0u) {
            ok = false;
        }

        // Invalid flags / arg_count / undersized struct must fail cleanly.
        vise_native_ctx_v1 bad = call;
        bad.arg_count = VISE_NATIVE_MAX_ARGS + 1u;
        if (host->invoke_native(host->ctx, 0x1001ULL, &bad) != VISE_ERR_INVALID_ARG)
            ok = false;

        bad = call;
        bad.flags = 1u;
        if (host->invoke_native(host->ctx, 0x1001ULL, &bad) != VISE_ERR_INVALID_ARG)
            ok = false;

        bad = call;
        bad.size = sizeof(call) - 4u;
        if (host->invoke_native(host->ctx, 0x1001ULL, &bad) != VISE_ERR_INVALID_ARG)
            ok = false;
    }

    state->all_checks_passed = ok;
}

vise_status_t VISE_CALL abi_stress_plugin_init(const vise_host_api_v1* host,
                                               vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;
    if (const auto st = vise::fill_info(info, "abi-stress-plugin", "0.3.0", "VISE");
        st != VISE_OK)
        return st;
    g_abi_state->host = host;
    vise_handle_t h{};
    return api.register_tick(abi_stress_tick, g_abi_state, &h);
}

bool test_native_invoker_abi_invariants()
{
    // Verify 32-byte alignment and 128-byte capacity across 100 multi-cell struct writes.
    for (uint32_t iter = 0u; iter < 100u; ++iter) {
        Avx2ScratchFixture scratch{};
        const auto addr = reinterpret_cast<std::uintptr_t>(scratch.res.data());
        CHECK((addr % 32u) == 0u);
        for (std::size_t q = 0u; q < Avx2ScratchFixture::kScratchQwords; ++q)
            scratch.res[q] = (static_cast<uint64_t>(iter) << 8u) | static_cast<uint64_t>(q);
        CHECK(scratch.intact());
    }

    // Verify ABI 1.1 native + interface boundary marshaling and stale-slot zeroing.
    NativeRegistry registry{};
    CHECK(registry.register_native(0x1001ULL, &handler_echo_32_args, nullptr, "TEST::ECHO32") ==
          VISE_OK);
    CHECK(registry.register_interface_method({0x2001u, 3u}, &handler_single_return, nullptr, 0u,
                                             "TEST::IFACE") == VISE_OK);

    Core core(nullptr, nullptr, false);
    core.set_native_registry(&registry);

    AbiStressPluginState state{};
    g_abi_state = &state;
    Core::Plugin plugin(core);
    CHECK(plugin.start(abi_stress_plugin_init, nullptr) == VISE_OK);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(state.all_checks_passed);
    plugin.stop();
    g_abi_state = nullptr;
    return true;
}

} // namespace

int main()
{
    if (!test_proc_maps_split_pe64_and_malformed_stress())
        return 1;
#if (defined(_WIN32) && defined(_MSC_VER)) || defined(__linux__)
    if (!test_repeated_fault_quarantine_and_recovery())
        return 1;
#endif
    if (!test_vise_ini_edge_cases())
        return 1;
    if (!test_native_invoker_abi_invariants())
        return 1;

    std::puts("VISE runtime stress tests passed");
    return 0;
}
