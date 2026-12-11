// VISE Luau, Guarded Memory, Overlay Asset & Font Adversarial Fuzz Suite
//
// Zero-dependency C++20 fuzzing and invariant-checking harness covering VISE's
// recently landed Luau, memory-read, font/image/audio asset validation, and
// native-MnK runner probe subsystems:
//   1. guarded_read_c_string     (vise::luau::read_c_string + PROT_NONE guard pages)
//   2. guarded_read_bytes        (vise::luau::read_bytes + overflow & guard pages)
//   3. luau_native_signature     (vise::luau::parse_signature, str/buf invariants)
//   4. luau_u64_i64_address      (vise::luau::parse_u64_string, parse_i64_string,
//                                 parse_hex_u64, format_hex_u64 round-trip)
//   5. overlay_sfnt_font_header  (vise::core::inspect_sfnt_font_header,
//                                 normalize_font_size_px, validate_font_file_size)
//   6. overlay_image_footprint   (vise::core::validate_image_copy_footprint,
//                                 has_allowed_extension)
//   7. overlay_asset_path_sandbox(vise::core::resolve_contained_asset_path + symlinks)
//   8. mnk_native_runner_probe   (vise_mnk::detect_native_mnk_runner_reason,
//                                 should_auto_standby_for_native_runner, parse_config_text)
//
// Build modes:
//   - Default / CTest: deterministic 12,800 iteration PRNG/mutation smoke driver
//                      registered as `vise.offline.luau_font_fuzz_smoke`.
//   - -DVISE_LIBFUZZER: exposes `LLVMFuzzerTestOneInput` for coverage-guided libFuzzer.

#include <vise/overlay_asset_validation.hpp>

#include "guarded_read.hpp"
#include "mnk_config.hpp"
#include "native_marshal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

[[noreturn]] void fail_invariant(const char* target,
                                 const char* invariant,
                                 std::string_view sample)
{
    std::fprintf(stderr,
                 "[VISE-LUAU-FUZZ FAIL] target=%s invariant=\"%s\" input_len=%zu prefix=\"",
                 target,
                 invariant,
                 sample.size());
    const std::size_t preview = std::min<std::size_t>(sample.size(), 96u);
    for (std::size_t i = 0u; i < preview; ++i) {
        const unsigned char c = static_cast<unsigned char>(sample[i]);
        if (c >= 0x20u && c <= 0x7Eu && c != '"' && c != '\\') {
            std::fputc(static_cast<int>(c), stderr);
        } else {
            std::fprintf(stderr, "\\x%02X", static_cast<unsigned>(c));
        }
    }
    std::fprintf(stderr, "\"\n");
    std::fflush(stderr);
    std::abort();
}

#define VISE_FUZZ_ASSERT(target, cond, sample) \
    do {                                       \
        if (!(cond)) {                         \
            fail_invariant((target), #cond, (sample)); \
        }                                      \
    } while (false)

std::string_view as_string_view(std::span<const uint8_t> bytes) noexcept
{
    return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

uint32_t load_le32(std::span<const uint8_t> bytes, std::size_t off) noexcept
{
    if (off + 4u > bytes.size())
        return 0u;
    uint32_t v = 0u;
    std::memcpy(&v, bytes.data() + off, sizeof(v));
    return v;
}

uint64_t load_le64(std::span<const uint8_t> bytes, std::size_t off) noexcept
{
    if (off + 8u > bytes.size())
        return 0u;
    uint64_t v = 0u;
    std::memcpy(&v, bytes.data() + off, sizeof(v));
    return v;
}

float load_f32(std::span<const uint8_t> bytes, std::size_t off) noexcept
{
    if (off + 4u > bytes.size())
        return 0.0f;
    float v = 0.0f;
    std::memcpy(&v, bytes.data() + off, sizeof(v));
    return v;
}

// Two-page mapping: page 0 is RW readable, page 1 is PROT_NONE guard page.
struct GuardedPagePair {
    uint8_t* base = nullptr;
    std::size_t page_size = 4096u;

    GuardedPagePair() noexcept
    {
#if defined(__linux__)
        const long ps = sysconf(_SC_PAGESIZE);
        if (ps > 0)
            page_size = static_cast<std::size_t>(ps);
        void* p = mmap(nullptr, page_size * 2u, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            if (mprotect(static_cast<uint8_t*>(p) + page_size, page_size, PROT_NONE) == 0) {
                base = static_cast<uint8_t*>(p);
            } else {
                munmap(p, page_size * 2u);
            }
        }
#endif
    }

    ~GuardedPagePair() noexcept
    {
#if defined(__linux__)
        if (base != nullptr) {
            munmap(base, page_size * 2u);
            base = nullptr;
        }
#endif
    }

    GuardedPagePair(const GuardedPagePair&) = delete;
    GuardedPagePair& operator=(const GuardedPagePair&) = delete;
};

GuardedPagePair& shared_guard_pages()
{
    static GuardedPagePair pages;
    return pages;
}

struct AssetSandboxFixture {
    std::filesystem::path root;
    std::filesystem::path outside_file;
    bool ready = false;

    AssetSandboxFixture()
    {
        std::error_code ec;
        const auto tmp = std::filesystem::temp_directory_path(ec);
        if (ec || tmp.empty())
            return;
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path base =
            tmp / ("vise-luau-font-fuzz-" + std::to_string(nonce));
        root = base / "assets";
        outside_file = base / "secret.ttf";

        std::filesystem::create_directories(root / "fonts", ec);
        if (ec)
            return;
        std::filesystem::create_directories(root / "img", ec);
        std::filesystem::create_directories(root / "sfx", ec);

        {
            std::ofstream f(root / "fonts" / "demo.ttf", std::ios::binary);
            f << "dummy-ttf";
        }
        {
            std::ofstream f(root / "fonts" / "demo.otf", std::ios::binary);
            f << "dummy-otf";
        }
        {
            std::ofstream f(root / "img" / "hud.png", std::ios::binary);
            f << "dummy-png";
        }
        {
            std::ofstream f(root / "sfx" / "click.wav", std::ios::binary);
            f << "RIFF";
        }
        {
            std::ofstream f(outside_file, std::ios::binary);
            f << "outside-secret";
        }

        std::error_code sym_ec;
        std::filesystem::create_symlink(outside_file, root / "fonts" / "escape.ttf", sym_ec);
        ready = true;
    }

    ~AssetSandboxFixture()
    {
        if (!root.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(root.parent_path(), ec);
        }
    }

    AssetSandboxFixture(const AssetSandboxFixture&) = delete;
    AssetSandboxFixture& operator=(const AssetSandboxFixture&) = delete;
};

AssetSandboxFixture& shared_asset_sandbox()
{
    static AssetSandboxFixture fixture;
    return fixture;
}

// -----------------------------------------------------------------------------
// Target 1: vise::luau::read_c_string
// -----------------------------------------------------------------------------
void fuzz_guarded_read_c_string(std::span<const uint8_t> bytes)
{
    const std::string_view sv = as_string_view(bytes);
    std::array<char, 256u> out{};

    // Mode 0: direct valid buffer (with or without embedded NUL).
    if (!bytes.empty()) {
        const std::size_t cap = std::min<std::size_t>(out.size(), bytes.size());
        const auto addr = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(bytes.data()));
        const vise::luau::CStringRead r = vise::luau::read_c_string(addr, out.data(), cap);
        const void* nul = std::memchr(bytes.data(), 0, cap);
        const std::size_t expected =
            nul ? static_cast<std::size_t>(static_cast<const uint8_t*>(nul) - bytes.data()) : cap;
        VISE_FUZZ_ASSERT("read_c_string", r.ok && r.length == expected, sv);
        if (r.length > 0u) {
            VISE_FUZZ_ASSERT("read_c_string",
                             std::memcmp(out.data(), bytes.data(), r.length) == 0,
                             sv);
        }
    }

    // Mode 1: fuzz arbitrary address values (unmapped / low / high / kernel).
    const uint64_t raw_addr = load_le64(bytes, 0u);
    const std::size_t raw_cap = bytes.empty() ? 0u : (bytes[0] % out.size());
    const vise::luau::CStringRead probe = vise::luau::read_c_string(raw_addr, out.data(), raw_cap);
    VISE_FUZZ_ASSERT("read_c_string", probe.length <= raw_cap, sv);
    if (!probe.ok) {
        VISE_FUZZ_ASSERT("read_c_string", probe.length == 0u, sv);
    }

    // Mode 2: page-boundary straddling into PROT_NONE guard page.
    auto& pages = shared_guard_pages();
    if (pages.base != nullptr) {
        const std::size_t tail = bytes.empty() ? 1u : (1u + (bytes[0] % 64u));
        uint8_t* start = pages.base + pages.page_size - tail;
        for (std::size_t i = 0u; i < tail; ++i) {
            const uint8_t b = i < bytes.size() ? bytes[i] : static_cast<uint8_t>('A');
            start[i] = (b == 0u) ? static_cast<uint8_t>('X') : b;
        }
        const auto addr = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(start));
        // Without NUL before guard page, asking for tail + 16 must fail cleanly.
        const vise::luau::CStringRead fail_r =
            vise::luau::read_c_string(addr, out.data(), std::min<std::size_t>(tail + 16u, out.size()));
        VISE_FUZZ_ASSERT("read_c_string_guard", !fail_r.ok && fail_r.length == 0u, sv);

        // Place NUL on the very last readable byte before the guard page: must succeed!
        start[tail - 1u] = 0u;
        const vise::luau::CStringRead ok_r =
            vise::luau::read_c_string(addr, out.data(), std::min<std::size_t>(tail + 16u, out.size()));
        VISE_FUZZ_ASSERT("read_c_string_guard", ok_r.ok && ok_r.length == tail - 1u, sv);
    }
}

// -----------------------------------------------------------------------------
// Target 2: vise::luau::read_bytes
// -----------------------------------------------------------------------------
void fuzz_guarded_read_bytes(std::span<const uint8_t> bytes)
{
    const std::string_view sv = as_string_view(bytes);
    std::array<uint8_t, 256u> out{};

    if (!bytes.empty()) {
        const std::size_t n = std::min<std::size_t>(out.size(), bytes.size());
        const auto addr = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(bytes.data()));
        const bool ok = vise::luau::read_bytes(addr, out.data(), n);
        VISE_FUZZ_ASSERT("read_bytes", ok, sv);
        VISE_FUZZ_ASSERT("read_bytes", std::memcmp(out.data(), bytes.data(), n) == 0, sv);
    }

    // Zero-size and null-output must always return false.
    VISE_FUZZ_ASSERT("read_bytes", !vise::luau::read_bytes(0x10000u, out.data(), 0u), sv);
    VISE_FUZZ_ASSERT("read_bytes", !vise::luau::read_bytes(0x10000u, nullptr, 4u), sv);

    // Arbitrary address + size boundary checks (including near highest_address).
    const uint64_t raw_addr = load_le64(bytes, 0u);
    const std::size_t raw_size = bytes.size() >= 9u ? (bytes[8] % out.size()) : 0u;
    (void)vise::luau::read_bytes(raw_addr, out.data(), raw_size);

    auto& pages = shared_guard_pages();
    if (pages.base != nullptr) {
        const std::size_t tail = bytes.empty() ? 1u : (1u + (bytes[0] % 64u));
        uint8_t* start = pages.base + pages.page_size - tail;
        for (std::size_t i = 0u; i < tail; ++i) {
            start[i] = i < bytes.size() ? bytes[i] : static_cast<uint8_t>(i & 0xFFu);
        }
        const auto addr = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(start));
        VISE_FUZZ_ASSERT("read_bytes_guard", vise::luau::read_bytes(addr, out.data(), tail), sv);
        VISE_FUZZ_ASSERT("read_bytes_guard", std::memcmp(out.data(), start, tail) == 0, sv);
        VISE_FUZZ_ASSERT("read_bytes_guard",
                         !vise::luau::read_bytes(addr, out.data(), tail + 1u),
                         sv);
    }
}

// -----------------------------------------------------------------------------
// Target 3: vise::luau::parse_signature
// -----------------------------------------------------------------------------
void fuzz_luau_native_signature(std::span<const uint8_t> bytes)
{
    const std::string_view sv = as_string_view(bytes);
    vise::luau::ParsedSignature sig{};
    const char* err = nullptr;
    const bool ok = vise::luau::parse_signature(sv, sig, err);
    if (ok) {
        VISE_FUZZ_ASSERT("parse_signature", sig.arg_type_count <= VISE_NATIVE_MAX_ARGS, sv);
        VISE_FUZZ_ASSERT("parse_signature", sig.arg_slot_count <= VISE_NATIVE_MAX_ARGS, sv);
        VISE_FUZZ_ASSERT("parse_signature", sig.ret_type_count <= VISE_NATIVE_MAX_RETURNS, sv);
        VISE_FUZZ_ASSERT("parse_signature", sig.ret_slot_count <= VISE_NATIVE_MAX_RETURNS, sv);
        VISE_FUZZ_ASSERT("parse_signature", sig.arg_slot_count >= sig.arg_type_count, sv);
        VISE_FUZZ_ASSERT("parse_signature", sig.ret_slot_count >= sig.ret_type_count, sv);
        for (std::size_t i = 0u; i < sig.ret_type_count; ++i) {
            VISE_FUZZ_ASSERT("parse_signature",
                             sig.rets[i] != vise::luau::NativeSlotType::buffer,
                             sv);
        }
    } else {
        VISE_FUZZ_ASSERT("parse_signature", err != nullptr && err[0] != '\0', sv);
    }
}

// -----------------------------------------------------------------------------
// Target 4: vise::luau::parse_u64_string / parse_i64_string / parse_hex_u64
// -----------------------------------------------------------------------------
void fuzz_luau_u64_i64_address(std::span<const uint8_t> bytes)
{
    const std::string_view sv = as_string_view(bytes);
    uint64_t uval = 0u;
    const bool u_ok = vise::luau::parse_u64_string(sv, uval);
    if (u_ok) {
        std::array<char, 18u> hex{};
        vise::luau::format_hex_u64(uval, hex);
        uint64_t roundtrip = 0u;
        const bool rt_ok =
            vise::luau::parse_hex_u64(std::string_view(hex.data(), hex.size()), roundtrip);
        VISE_FUZZ_ASSERT("u64_roundtrip", rt_ok && roundtrip == uval, sv);
    }

    uint64_t hval = 0u;
    const bool h_ok = vise::luau::parse_hex_u64(sv, hval);
    if (h_ok) {
        VISE_FUZZ_ASSERT("hex_implies_u64", u_ok && hval == uval, sv);
    }

    int64_t ival = 0;
    const bool i_ok = vise::luau::parse_i64_string(sv, ival);
    if (i_ok && !sv.empty() && sv[0] != '-' &&
        !(sv.size() >= 2u && sv[0] == '0' && (sv[1] == 'x' || sv[1] == 'X'))) {
        VISE_FUZZ_ASSERT("i64_nonneg", ival >= 0 && u_ok && static_cast<uint64_t>(ival) == uval, sv);
    }
}

// -----------------------------------------------------------------------------
// Target 5: vise::core::inspect_sfnt_font_header & normalize_font_size_px
// -----------------------------------------------------------------------------
void fuzz_overlay_sfnt_font_header(std::span<const uint8_t> bytes)
{
    const std::string_view sv = as_string_view(bytes);
    const bool valid = vise::core::inspect_sfnt_font_header(bytes);
    if (bytes.size() < 12u) {
        VISE_FUZZ_ASSERT("sfnt_header", !valid, sv);
    }

    const float px = load_f32(bytes, 0u);
    const float norm = vise::core::normalize_font_size_px(px);
    if (norm != 0.0f) {
        VISE_FUZZ_ASSERT("font_size_px",
                         std::isfinite(norm) && norm >= 6.0f && norm <= 128.0f,
                         sv);
        VISE_FUZZ_ASSERT("font_size_px", std::fabs(norm * 2.0f - std::round(norm * 2.0f)) < 1e-4f, sv);
    }

    const uint64_t sz = load_le64(bytes, 0u);
    const bool sz_ok = vise::core::validate_font_file_size(sz);
    VISE_FUZZ_ASSERT("font_file_size",
                     sz_ok == (sz > 0u && sz <= vise::core::kMaxFontFileBytes),
                     sv);
}

// -----------------------------------------------------------------------------
// Target 6: vise::core::validate_image_copy_footprint
// -----------------------------------------------------------------------------
void fuzz_overlay_image_footprint(std::span<const uint8_t> bytes)
{
    const std::string_view sv = as_string_view(bytes);
    const uint32_t w = load_le32(bytes, 0u);
    const uint32_t h = load_le32(bytes, 4u);
    const uint32_t pitch = load_le32(bytes, 8u);
    const uint64_t row_size = load_le64(bytes, 12u);
    const uint64_t total_size = load_le64(bytes, 20u);
    const uint64_t offset = load_le64(bytes, 28u);

    uint32_t copy_bytes = 0xDEADBEEFu;
    const bool ok = vise::core::validate_image_copy_footprint(
        w, h, pitch, row_size, total_size, offset, copy_bytes);
    if (ok) {
        VISE_FUZZ_ASSERT("image_footprint", w >= 1u && w <= 4096u && h >= 1u && h <= 4096u, sv);
        VISE_FUZZ_ASSERT("image_footprint", offset == 0u, sv);
        VISE_FUZZ_ASSERT("image_footprint", static_cast<uint64_t>(copy_bytes) == total_size, sv);
        const uint64_t req =
            static_cast<uint64_t>(pitch) * static_cast<uint64_t>(h - 1u) + row_size;
        VISE_FUZZ_ASSERT("image_footprint", req <= copy_bytes, sv);
    } else {
        VISE_FUZZ_ASSERT("image_footprint", copy_bytes == 0u, sv);
    }
}

// -----------------------------------------------------------------------------
// Target 7: vise::core::resolve_contained_asset_path
// -----------------------------------------------------------------------------
void fuzz_overlay_asset_path_sandbox(std::span<const uint8_t> bytes)
{
    const auto& fixture = shared_asset_sandbox();
    if (!fixture.ready)
        return;

    const std::string_view sv = as_string_view(bytes);
    std::filesystem::path target;
    const bool ok = vise::core::resolve_contained_asset_path(fixture.root, sv, target);
    if (ok) {
        VISE_FUZZ_ASSERT("asset_sandbox", sv.find('\0') == std::string_view::npos, sv);
        VISE_FUZZ_ASSERT("asset_sandbox", sv.size() <= vise::core::kMaxAssetRelativePathBytes, sv);
        std::error_code ec;
        const auto canon_root = std::filesystem::weakly_canonical(fixture.root, ec);
        const auto rel = std::filesystem::relative(target, canon_root, ec);
        VISE_FUZZ_ASSERT("asset_sandbox", !ec && !rel.empty() && rel != "." && !rel.is_absolute(), sv);
        for (const auto& part : rel) {
            VISE_FUZZ_ASSERT("asset_sandbox", part != "..", sv);
        }
        VISE_FUZZ_ASSERT("asset_sandbox", target != fixture.outside_file, sv);
    }
}

// -----------------------------------------------------------------------------
// Target 8: vise_mnk native-runner probe & explicit-enabled config parser
// -----------------------------------------------------------------------------
void fuzz_mnk_native_runner_probe(std::span<const uint8_t> bytes)
{
    const std::string_view sv = as_string_view(bytes);
    bool explicit_enabled = false;
    const vise_mnk::MnkConfig cfg = vise_mnk::parse_config_text(sv, &explicit_enabled);
    VISE_FUZZ_ASSERT("mnk_probe", std::isfinite(cfg.sensitivity), sv);

    const bool has_env = !bytes.empty() && ((bytes[0] & 0x01u) != 0u);
    const bool has_ini = !bytes.empty() && ((bytes[0] & 0x02u) != 0u);
    const vise_mnk::NativeMnkRunnerProbe probe{sv, has_env, has_ini};
    const char* reason = nullptr;
    const bool standby =
        vise_mnk::should_auto_standby_for_native_runner(explicit_enabled, probe, &reason);
    if (explicit_enabled) {
        VISE_FUZZ_ASSERT("mnk_probe", !standby, sv);
    }
    if (standby) {
        VISE_FUZZ_ASSERT("mnk_probe", reason != nullptr && reason[0] != '\0', sv);
    }
    if (has_env || has_ini) {
        VISE_FUZZ_ASSERT("mnk_probe", reason != nullptr, sv);
    }
}

using TargetFn = void (*)(std::span<const uint8_t>);

constexpr std::array<TargetFn, 8u> kTargets = {{
    &fuzz_guarded_read_c_string,
    &fuzz_guarded_read_bytes,
    &fuzz_luau_native_signature,
    &fuzz_luau_u64_i64_address,
    &fuzz_overlay_sfnt_font_header,
    &fuzz_overlay_image_footprint,
    &fuzz_overlay_asset_path_sandbox,
    &fuzz_mnk_native_runner_probe,
}};

void dispatch_fuzz_input(const uint8_t* data, std::size_t size)
{
    if (data == nullptr || size == 0u) {
        const std::span<const uint8_t> empty{};
        for (TargetFn fn : kTargets)
            fn(empty);
        return;
    }
    const std::size_t idx = static_cast<std::size_t>(data[0]) % kTargets.size();
    kTargets[idx](std::span<const uint8_t>(data + 1u, size - 1u));
}

} // namespace

#if defined(VISE_LIBFUZZER)

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, std::size_t size)
{
    dispatch_fuzz_input(data, size);
    return 0;
}

#else

namespace {

struct SplitMix64 {
    uint64_t state;
    explicit SplitMix64(uint64_t seed) noexcept : state(seed) {}

    uint64_t next() noexcept
    {
        uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27u)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31u);
    }

    std::size_t range(std::size_t bound) noexcept
    {
        return bound == 0u ? 0u : static_cast<std::size_t>(next() % bound);
    }
};

void mutate_buffer(std::vector<uint8_t>& buf,
                   const std::vector<std::vector<uint8_t>>& corpus,
                   SplitMix64& rng)
{
    constexpr std::size_t kMaxBuf = 4096u;
    const std::size_t steps = 1u + rng.range(4u);

    for (std::size_t s = 0u; s < steps; ++s) {
        const std::size_t op = rng.range(8u);
        switch (op) {
        case 0u:
            if (!buf.empty())
                buf[rng.range(buf.size())] ^= static_cast<uint8_t>(1u << rng.range(8u));
            break;
        case 1u:
            if (!buf.empty())
                buf[rng.range(buf.size())] = static_cast<uint8_t>(rng.next() & 0xFFu);
            break;
        case 2u:
            if (buf.size() < kMaxBuf)
                buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(rng.range(buf.size() + 1u)),
                           static_cast<uint8_t>(rng.next() & 0xFFu));
            break;
        case 3u:
            if (!buf.empty()) {
                const std::size_t pos = rng.range(buf.size());
                const std::size_t del = 1u + rng.range(std::min<std::size_t>(16u, buf.size() - pos));
                buf.erase(buf.begin() + static_cast<std::ptrdiff_t>(pos),
                          buf.begin() + static_cast<std::ptrdiff_t>(pos + del));
            }
            break;
        case 4u:
            if (!buf.empty() && buf.size() < kMaxBuf) {
                const std::size_t pos = rng.range(buf.size());
                const std::size_t len = 1u + rng.range(std::min<std::size_t>(24u, buf.size() - pos));
                std::vector<uint8_t> chunk(buf.begin() + static_cast<std::ptrdiff_t>(pos),
                                           buf.begin() + static_cast<std::ptrdiff_t>(pos + len));
                const std::size_t dst = rng.range(buf.size() + 1u);
                const std::size_t room = std::min(chunk.size(), kMaxBuf - buf.size());
                buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(dst),
                           chunk.begin(),
                           chunk.begin() + static_cast<std::ptrdiff_t>(room));
            }
            break;
        case 5u: {
            static constexpr std::array<std::string_view, 12u> kTokens = {{
                "->", "str", "buf", "0xFFFFFFFFFFFFFFFF", "-9223372036854775808",
                "../", "..\\", "C:\\", "OTTO", "ttcf", "larp.exe", "enabled=1\n",
            }};
            const std::string_view tok = kTokens[rng.range(kTokens.size())];
            if (buf.size() + tok.size() <= kMaxBuf) {
                const std::size_t pos = rng.range(buf.size() + 1u);
                buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(pos), tok.begin(), tok.end());
            }
            break;
        }
        case 6u:
            if (!corpus.empty() && buf.size() < kMaxBuf) {
                const auto& other = corpus[rng.range(corpus.size())];
                if (!other.empty()) {
                    const std::size_t take = std::min(other.size(), kMaxBuf - buf.size());
                    buf.insert(buf.end(), other.begin(), other.begin() + static_cast<std::ptrdiff_t>(take));
                }
            }
            break;
        default:
            if (!buf.empty())
                buf.resize(rng.range(buf.size() + 1u));
            break;
        }
    }
}

std::vector<uint8_t> make_valid_sfnt_seed(uint32_t tag)
{
    // Minimal valid 1-table SFNT: 12-byte offset table + 16-byte record + 4-byte payload = 32 bytes.
    std::vector<uint8_t> d(32u, 0u);
    d[0] = static_cast<uint8_t>((tag >> 24u) & 0xFFu);
    d[1] = static_cast<uint8_t>((tag >> 16u) & 0xFFu);
    d[2] = static_cast<uint8_t>((tag >> 8u) & 0xFFu);
    d[3] = static_cast<uint8_t>(tag & 0xFFu);
    d[5] = 1u; // numTables = 1
    // table tag 'head'
    d[12] = 'h'; d[13] = 'e'; d[14] = 'a'; d[15] = 'd';
    // offset = 28, length = 4
    d[23] = 28u;
    d[27] = 4u;
    return d;
}

std::vector<std::vector<uint8_t>> build_seed_corpus()
{
    std::vector<std::vector<uint8_t>> seeds;
    auto add = [&](std::string_view sv) {
        seeds.emplace_back(reinterpret_cast<const uint8_t*>(sv.data()),
                           reinterpret_cast<const uint8_t*>(sv.data()) + sv.size());
    };

    add("");
    add("->");
    add("str, i32, buf, v3 -> str");
    add("u64, h, f32, b -> u64, str, v3");
    add("str -> buf");
    add("i32,i32,i32,i32,i32,i32,i32,i32,i32,i32,i32,i32,i32,i32,i32,i32,i32 ->");
    add("0x0");
    add("0x00007FFFFFFEFFFF");
    add("0xFFFFFFFFFFFFFFFF");
    add("0x10000000000000000");
    add("18446744073709551615");
    add("18446744073709551616");
    add("-9223372036854775808");
    add("-9223372036854775809");
    add("fonts/demo.ttf");
    add("fonts/escape.ttf");
    add("../secret.ttf");
    add("/etc/passwd");
    add("C:\\Windows\\Fonts\\arial.ttf");
    add("\\\\server\\share\\font.ttf");
    add("larp.exe");
    add("LARP_Client.exe");
    add("[vise-mnk]\nenabled = true\nsensitivity = 1.5\n");

    seeds.push_back(make_valid_sfnt_seed(0x00010000u));
    seeds.push_back(make_valid_sfnt_seed(0x4F54544Fu)); // OTTO
    return seeds;
}

void run_targeted_adversarial_vectors()
{
    // 1. DX12 CopyPixels footprint regression: 10x10 RGBA has RowPitch=256, row_size=40,
    //    total_size = 256*9 + 40 = 2344 (strictly less than RowPitch*height = 2560!).
    {
        uint32_t copy_bytes = 0u;
        const bool ok = vise::core::validate_image_copy_footprint(
            10u, 10u, 256u, 40u, 2344u, 0u, copy_bytes);
        VISE_FUZZ_ASSERT("image_footprint_exact", ok && copy_bytes == 2344u, "10x10_dx12");

        // Reject if total_size is even 1 byte too small (2343).
        const bool too_small = vise::core::validate_image_copy_footprint(
            10u, 10u, 256u, 40u, 2343u, 0u, copy_bytes);
        VISE_FUZZ_ASSERT("image_footprint_too_small", !too_small && copy_bytes == 0u, "10x10_short");

        // Reject non-zero footprint offset.
        const bool bad_off = vise::core::validate_image_copy_footprint(
            10u, 10u, 256u, 40u, 2560u, 256u, copy_bytes);
        VISE_FUZZ_ASSERT("image_footprint_offset", !bad_off, "offset_nonzero");
    }

    // 2. SFNT integer overflow regression: table offset = 0xFFFFFFF0, length = 0x20.
    {
        auto evil = make_valid_sfnt_seed(0x00010000u);
        VISE_FUZZ_ASSERT("sfnt_valid_seed", vise::core::inspect_sfnt_font_header(evil), "valid_ttf");
        evil[20] = 0xFFu; evil[21] = 0xFFu; evil[22] = 0xFFu; evil[23] = 0xF0u;
        evil[24] = 0x00u; evil[25] = 0x00u; evil[26] = 0x00u; evil[27] = 0x20u;
        VISE_FUZZ_ASSERT("sfnt_u32_overflow", !vise::core::inspect_sfnt_font_header(evil), "u32_wrap");
    }

    // 3. Asset sandbox containment regressions (symlink escape, NUL byte, absolute, drive/UNC).
    {
        const auto& fixture = shared_asset_sandbox();
        VISE_FUZZ_ASSERT("sandbox_ready", fixture.ready, "init");
        std::filesystem::path target;
        VISE_FUZZ_ASSERT("sandbox_valid_ttf",
                         vise::core::resolve_contained_asset_path(fixture.root, "fonts/demo.ttf", target),
                         "fonts/demo.ttf");
        VISE_FUZZ_ASSERT("sandbox_reject_symlink",
                         !vise::core::resolve_contained_asset_path(fixture.root, "fonts/escape.ttf", target),
                         "fonts/escape.ttf");
        VISE_FUZZ_ASSERT("sandbox_reject_dot",
                         !vise::core::resolve_contained_asset_path(fixture.root, ".", target),
                         ".");
        VISE_FUZZ_ASSERT("sandbox_reject_nul",
                         !vise::core::resolve_contained_asset_path(
                             fixture.root, std::string_view("fonts/demo.ttf\0.png", 19u), target),
                         "nul_byte");
        VISE_FUZZ_ASSERT("sandbox_reject_drive",
                         !vise::core::resolve_contained_asset_path(fixture.root, "C:\\Windows\\arial.ttf", target),
                         "drive");
        VISE_FUZZ_ASSERT("sandbox_reject_unc",
                         !vise::core::resolve_contained_asset_path(fixture.root, "\\\\host\\share\\a.ttf", target),
                         "unc");
    }

    // 4. guarded_read highest_address boundary regression.
    {
        std::array<char, 64u> buf{};
        const auto r = vise::luau::read_c_string(0x00FFFFFFFFFFFFF0ull, buf.data(), buf.size());
        VISE_FUZZ_ASSERT("read_c_string_high_va", !r.ok && r.length == 0u, "high_va");
        const bool rb = vise::luau::read_bytes(0x00FFFFFFFFFFFFF0ull, buf.data(), 32u);
        VISE_FUZZ_ASSERT("read_bytes_high_va", !rb, "high_va");
    }
}

} // namespace

int main(int argc, char** argv)
{
    uint64_t seed = 0x564953454C554155ull; // "VISELUAU"
    std::size_t iterations = 12800u;       // 1,600 mutations per target across 8 targets

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--seed" && i + 1 < argc) {
            seed = std::strtoull(argv[++i], nullptr, 0);
        } else if (arg == "--iterations" && i + 1 < argc) {
            iterations = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 0));
        }
    }

    const auto t0 = std::chrono::steady_clock::now();

    run_targeted_adversarial_vectors();

    const auto corpus = build_seed_corpus();

    // Phase 1: Unmodified seed corpus against all 8 targets.
    for (const auto& seed_bytes : corpus) {
        for (TargetFn fn : kTargets)
            fn(seed_bytes);
    }

    // Phase 2: Deterministic PRNG mutation loop across all 8 targets.
    SplitMix64 rng(seed);
    std::vector<uint8_t> buf;
    buf.reserve(4096u);

    for (std::size_t iter = 0u; iter < iterations; ++iter) {
        const auto& base = corpus[rng.range(corpus.size())];
        buf.assign(base.begin(), base.end());
        mutate_buffer(buf, corpus, rng);

        const std::size_t target_idx = iter % kTargets.size();
        kTargets[target_idx](buf);
    }

    // Phase 3: Unified libFuzzer dispatch smoke.
    for (std::size_t i = 0u; i < 256u; ++i) {
        const auto& base = corpus[rng.range(corpus.size())];
        buf.clear();
        buf.push_back(static_cast<uint8_t>(i % kTargets.size()));
        buf.insert(buf.end(), base.begin(), base.end());
        mutate_buffer(buf, corpus, rng);
        dispatch_fuzz_input(buf.data(), buf.size());
    }

    const auto t1 = std::chrono::steady_clock::now();
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    std::printf("vise_luau_font_fuzz_tests: PASS (seed=0x%016llX, targets=%zu, seeds=%zu, "
                "mutations=%zu, elapsed=%lld ms)\n",
                static_cast<unsigned long long>(seed),
                kTargets.size(),
                corpus.size(),
                iterations,
                static_cast<long long>(elapsed_ms));
    return 0;
}

#endif // VISE_LIBFUZZER
