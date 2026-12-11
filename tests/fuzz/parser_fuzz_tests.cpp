// VISE Adversarial Parser Fuzz & Property-Testing Security Suite
//
// Zero-dependency C++20 fuzzing and invariant-checking harness covering VISE's
// untrusted-input parsers and core utilities across core and first-party plugins:
//   1. core_config        (vise::core::parse_core_config)
//   2. pattern_scanner    (vise::core::parse_pattern, scan_pattern, scan_all_patterns,
//                          resolve_rip_relative)
//   3. code_locator       (vise::core::check_locator, locate_code, executable_code_ranges)
//   4. profile            (vise::core::parse_profile_json, inspect_pe_header,
//                          is_json_schema_document)
//   5. native_registry    (vise::core::parse_native_map_json)
//   6. vise-vfs config    (vise_vfs::parse_config_text)
//   7. vise-vfs paths     (vise_vfs::normalize_vfs_path, relative_disk_path_to_vfs_key)
//   8. vise-menu settings (vise_menu::MenuSettingsStore::parse_json, is_safe_settings_path)
//   9. vise-menu vehicles (vise_menu::VehicleFavoritesStore::parse_json, serialize_json)
//  10. vise-menu spots    (vise_menu::SavedLocationStore::parse_json, serialize_json)
//  11. vise-mnk config    (vise_mnk::parse_config_text, serialize_mnk_config)
//  12. joaat & registry   (vise::core::joaat, NativeCallContext, NativeRegistry)
//  13. task_flags_cache   (vise::core::ProgramTaskFlagsCache)
//  14. fault_report_fmt   (vise::core::format_fault_report_into, format_fault_report,
//                          fault_code_name, fault_exception_name)
//  15. profile_match      (vise::core::match_profile, is_profile_schema_filename,
//                          is_native_map_filename)
//  16. ui_key & locators  (vise::core::game_ui_picture_key, *_from_located adapters)
//
// Build modes:
//   - Default / CTest: deterministic 16,000+ iteration PRNG/mutation smoke driver
//                      registered as `vise.offline.parser_fuzz_smoke`.
//   - -DVISE_LIBFUZZER: exposes `LLVMFuzzerTestOneInput` for coverage-guided libFuzzer.

#include <vise/code_locator.hpp>
#include <vise/core_config.hpp>
#include <vise/fault_guard.hpp>
#include <vise/game_ui_runtime.hpp>
#include <vise/hud_hint.hpp>
#include <vise/interaction_text.hpp>
#include <vise/native_registry.hpp>
#include <vise/objective_text.hpp>
#include <vise/outfit_collections.hpp>
#include <vise/pattern_scanner.hpp>
#include <vise/profile.hpp>
#include <vise/program_task_cache.hpp>
#include <vise/text_labels.hpp>
#include <vise/text_messages.hpp>
#include <vise/vehicle_create.hpp>

#include "menu_settings.hpp"
#include "mnk_config.hpp"
#include "saved_locations.hpp"
#include "vehicle_favorites.hpp"
#include "vfs_config.hpp"
#include "vfs_index.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// windows.h (via profile/PE headers) aliases exception_code to _exception_code.
#ifdef exception_code
#  undef exception_code
#endif

namespace {

[[noreturn]] void fail_invariant(const char* target,
                                 const char* invariant,
                                 std::string_view sample)
{
    std::fprintf(stderr,
                 "[VISE-FUZZ FAIL] target=%s invariant=\"%s\" input_len=%zu prefix=\"",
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

// Fuzz bytes as a path, one code unit per byte. The narrow path constructor
// decodes with the system code page instead, and throws on bytes that code page
// has no character for.
std::filesystem::path path_from_bytes(std::string_view bytes)
{
    std::u16string units;
    units.reserve(bytes.size());
    for (const char byte : bytes) {
        units.push_back(static_cast<unsigned char>(byte));
    }
    return std::filesystem::path(units);
}

bool contains_control_chars(std::string_view sv) noexcept
{
    for (const char ch : sv) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20u || c == 0x7Fu) {
            return true;
        }
    }
    return false;
}

bool has_parent_segment(std::string_view sv) noexcept
{
    std::size_t pos = 0u;
    while (pos <= sv.size()) {
        std::size_t sep = sv.find_first_of("/\\", pos);
        if (sep == std::string_view::npos) {
            sep = sv.size();
        }
        if (sv.substr(pos, sep - pos) == "..") {
            return true;
        }
        if (sep == sv.size()) {
            break;
        }
        pos = sep + 1u;
    }
    return false;
}

std::string_view as_string_view(std::span<const uint8_t> bytes) noexcept
{
    return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::span<const std::byte> as_byte_span(std::span<const uint8_t> bytes) noexcept
{
    return std::span<const std::byte>(reinterpret_cast<const std::byte*>(bytes.data()),
                                      bytes.size());
}

uint32_t read_u32_le(std::span<const uint8_t> bytes, std::size_t offset) noexcept
{
    if (offset + 4u > bytes.size()) {
        return 0u;
    }
    return static_cast<uint32_t>(bytes[offset]) |
           (static_cast<uint32_t>(bytes[offset + 1u]) << 8u) |
           (static_cast<uint32_t>(bytes[offset + 2u]) << 16u) |
           (static_cast<uint32_t>(bytes[offset + 3u]) << 24u);
}

uint64_t read_u64_le(std::span<const uint8_t> bytes, std::size_t offset) noexcept
{
    return static_cast<uint64_t>(read_u32_le(bytes, offset)) |
           (static_cast<uint64_t>(read_u32_le(bytes, offset + 4u)) << 32u);
}

bool equals_ignore_ascii_case(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0u; i < a.size(); ++i) {
        auto lower = [](char c) noexcept -> char {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        };
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

void verify_pattern_scan_invariants(std::span<const std::byte> region,
                                    const vise::core::Pattern& pat,
                                    std::string_view sample)
{
    const auto first_hit = vise::core::scan_pattern(region, pat, 0u);
    if (first_hit.has_value()) {
        VISE_FUZZ_ASSERT("pattern_scanner", *first_hit + pat.length <= region.size(), sample);
        for (std::size_t i = 0u; i < pat.length; ++i) {
            if (!pat.bytes[i].wildcard) {
                const uint8_t actual = std::to_integer<uint8_t>(region[*first_hit + i]);
                VISE_FUZZ_ASSERT("pattern_scanner", actual == pat.bytes[i].value, sample);
            }
        }
    }

    // Exercise scan_all_patterns with empty output span, small span, and 16-entry span.
    const std::size_t count_empty =
        vise::core::scan_all_patterns(region, pat, std::span<std::size_t>{});
    std::array<std::size_t, 2u> small_offsets{};
    const std::size_t count_small = vise::core::scan_all_patterns(region, pat, small_offsets);
    std::array<std::size_t, 16u> offsets{};
    const std::size_t count = vise::core::scan_all_patterns(region, pat, offsets);

    VISE_FUZZ_ASSERT("pattern_scanner", count == count_empty && count == count_small, sample);
    if (first_hit.has_value()) {
        VISE_FUZZ_ASSERT("pattern_scanner", count >= 1u && offsets[0] == *first_hit, sample);
        VISE_FUZZ_ASSERT("pattern_scanner", small_offsets[0] == *first_hit, sample);
    } else {
        VISE_FUZZ_ASSERT("pattern_scanner", count == 0u, sample);
    }

    const std::size_t recorded = std::min<std::size_t>(count, offsets.size());
    for (std::size_t k = 0u; k < recorded; ++k) {
        VISE_FUZZ_ASSERT("pattern_scanner", offsets[k] + pat.length <= region.size(), sample);
        if (k > 0u) {
            VISE_FUZZ_ASSERT("pattern_scanner", offsets[k] > offsets[k - 1u], sample);
        }
        for (std::size_t i = 0u; i < pat.length; ++i) {
            if (!pat.bytes[i].wildcard) {
                const uint8_t actual = std::to_integer<uint8_t>(region[offsets[k] + i]);
                VISE_FUZZ_ASSERT("pattern_scanner", actual == pat.bytes[i].value, sample);
            }
        }
    }

    // Out-of-bounds start_offset must always return nullopt.
    VISE_FUZZ_ASSERT(
        "pattern_scanner",
        !vise::core::scan_pattern(region, pat, region.size() + 1u).has_value(),
        sample);
    VISE_FUZZ_ASSERT(
        "pattern_scanner",
        !vise::core::scan_pattern(region, pat, std::numeric_limits<std::size_t>::max()).has_value(),
        sample);
}

// ---------------------------------------------------------------------------
// 1. core_config (vise::core::parse_core_config)
// ---------------------------------------------------------------------------
void fuzz_core_config(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    const auto res = vise::core::parse_core_config(text);

    if (text.size() > 256u * 1024u) {
        VISE_FUZZ_ASSERT("core_config", !res.ok, text);
        return;
    }
    if (text.find('\0') != std::string_view::npos) {
        VISE_FUZZ_ASSERT("core_config", !res.ok, text);
        return;
    }

    if (res.ok) {
        VISE_FUZZ_ASSERT("core_config",
                         res.config.tick_hz >= 1u && res.config.tick_hz <= 240u,
                         text);
        VISE_FUZZ_ASSERT("core_config",
                         res.config.poll_interval_ms >= 5u && res.config.poll_interval_ms <= 1000u,
                         text);
        for (const std::string& dir :
             {res.config.profiles_dir, res.config.plugins_dir, res.config.scripts_dir}) {
            VISE_FUZZ_ASSERT("core_config", !dir.empty(), text);
            VISE_FUZZ_ASSERT("core_config", !contains_control_chars(dir), text);
            VISE_FUZZ_ASSERT("core_config", !has_parent_segment(dir), text);
            VISE_FUZZ_ASSERT("core_config", dir.front() != '/' && dir.front() != '\\', text);
            VISE_FUZZ_ASSERT("core_config", dir.find(':') == std::string::npos, text);
        }
    } else {
        VISE_FUZZ_ASSERT("core_config", !res.error.empty(), text);
    }
}

// ---------------------------------------------------------------------------
// 2. pattern_scanner (parse_pattern, scan_pattern, scan_all_patterns, resolve_rip_relative)
// ---------------------------------------------------------------------------
void fuzz_pattern_scanner(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    const auto parsed = vise::core::parse_pattern(text);

    if (parsed.error == vise::core::PatternError::none) {
        VISE_FUZZ_ASSERT("pattern_scanner",
                         parsed.pattern.length >= 1u &&
                             parsed.pattern.length <= vise::core::max_pattern_bytes,
                         text);
        bool has_concrete = false;
        for (std::size_t i = 0u; i < parsed.pattern.length; ++i) {
            if (!parsed.pattern.bytes[i].wildcard) {
                has_concrete = true;
                break;
            }
        }
        VISE_FUZZ_ASSERT("pattern_scanner", has_concrete, text);
        verify_pattern_scan_invariants(as_byte_span(bytes), parsed.pattern, text);
    } else {
        VISE_FUZZ_ASSERT("pattern_scanner", parsed.pattern.length == 0u, text);
        VISE_FUZZ_ASSERT("pattern_scanner", parsed.error_offset <= text.size(), text);
    }

    // Split input into a binary haystack + a synthesized byte-mask pattern so
    // concrete hits, overlapping hits, and wildcards are heavily exercised.
    if (bytes.size() >= 6u) {
        const std::size_t pat_len = 1u + (static_cast<std::size_t>(bytes[0]) % 8u);
        const std::size_t region_off = std::min<std::size_t>(2u, bytes.size());
        const auto region = as_byte_span(bytes.subspan(region_off));
        if (!region.empty()) {
            vise::core::Pattern synth{};
            synth.length = std::min<std::size_t>(pat_len, region.size());
            const uint8_t mask_bits = bytes[1];
            const std::size_t base = static_cast<std::size_t>(bytes[0]) % region.size();
            for (std::size_t i = 0u; i < synth.length; ++i) {
                const bool wild = ((mask_bits >> (i & 7u)) & 1u) != 0u;
                synth.bytes[i].wildcard = wild;
                synth.bytes[i].value =
                    wild ? 0u : std::to_integer<uint8_t>(region[(base + i) % region.size()]);
            }
            verify_pattern_scan_invariants(region, synth, text);
        }
    }

    // Exercise resolve_rip_relative with attacker-controlled offsets & displacements,
    // plus overflow-boundary arguments.
    if (bytes.size() >= 4u) {
        const auto region = as_byte_span(bytes);
        const std::size_t instr_off = bytes[0] % (bytes.size() + 4u);
        const std::size_t disp_off = bytes[1] % 16u;
        const std::size_t instr_len = bytes[2] % 20u;
        const auto resolved =
            vise::core::resolve_rip_relative(region, instr_off, disp_off, instr_len);
        if (resolved.has_value()) {
            VISE_FUZZ_ASSERT("pattern_scanner", *resolved <= region.size(), text);
        }

        constexpr std::size_t kMaxSz = std::numeric_limits<std::size_t>::max();
        VISE_FUZZ_ASSERT("pattern_scanner",
                         !vise::core::resolve_rip_relative(region, kMaxSz, 0u, 4u).has_value(),
                         text);
        VISE_FUZZ_ASSERT("pattern_scanner",
                         !vise::core::resolve_rip_relative(region, 0u, kMaxSz, 4u).has_value(),
                         text);
        VISE_FUZZ_ASSERT("pattern_scanner",
                         !vise::core::resolve_rip_relative(region, 0u, 0u, kMaxSz).has_value(),
                         text);
    }
}

// ---------------------------------------------------------------------------
// 3. code_locator (check_locator, locate_code, executable_code_ranges)
// ---------------------------------------------------------------------------
void fuzz_code_locator(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    const auto raw_bytes = as_byte_span(bytes);

    // 3a. PE section table parser (executable_code_ranges).
    const uint32_t image_size =
        bytes.size() >= 4u ? read_u32_le(bytes, 0u) : static_cast<uint32_t>(bytes.size());
    const auto ranges = vise::core::executable_code_ranges(raw_bytes, image_size);
    for (const auto& r : ranges) {
        VISE_FUZZ_ASSERT("code_locator", r.size > 0u, text);
        VISE_FUZZ_ASSERT("code_locator",
                         static_cast<uint64_t>(r.rva) + static_cast<uint64_t>(r.size) <=
                             static_cast<uint64_t>(image_size),
                         text);
    }

    // Also test with realistic image_size == raw_bytes.size() so valid PE headers parse deeply.
    const uint32_t exact_size = static_cast<uint32_t>(
        std::min<std::size_t>(raw_bytes.size(), std::numeric_limits<uint32_t>::max()));
    const auto exact_ranges = vise::core::executable_code_ranges(raw_bytes, exact_size);
    for (const auto& r : exact_ranges) {
        VISE_FUZZ_ASSERT("code_locator", r.size > 0u, text);
        VISE_FUZZ_ASSERT("code_locator",
                         static_cast<uint64_t>(r.rva) + static_cast<uint64_t>(r.size) <=
                             static_cast<uint64_t>(exact_size),
                         text);
    }

    // 3b. LocatorStep validation & execution with fuzzed patterns, refs, and offsets.
    const std::size_t split = bytes.size() / 2u;
    const std::string_view scan_str = text.substr(0u, std::min<std::size_t>(split, 128u));
    const std::string_view expect_str =
        text.substr(split, std::min<std::size_t>(bytes.size() - split, 64u));

    std::vector<vise::core::LocatorStep> steps;
    vise::core::LocatorStep s1{};
    s1.name = "anchor";
    s1.scan = std::string(scan_str);
    if (!bytes.empty() && (bytes[0] & 1u) != 0u) {
        s1.expect = std::string(expect_str);
    }
    steps.push_back(std::move(s1));

    if (bytes.size() >= 3u) {
        vise::core::LocatorStep s2{};
        s2.name = "target";
        if ((bytes[1] & 2u) != 0u) {
            // Exercise scan + rel32 back-reference to anchor.
            s2.scan = std::string(expect_str);
            s2.refs[0] = vise::core::LocatorRef{static_cast<uint32_t>(bytes[2]), "anchor"};
        } else {
            s2.from = "anchor";
            if ((bytes[1] & 1u) != 0u) {
                s2.rel32 = static_cast<uint32_t>(bytes[2]) + 1u;
            } else {
                s2.offset = static_cast<uint32_t>(bytes[2]) + 1u;
            }
        }
        steps.push_back(std::move(s2));
    }

    const std::string check_err = vise::core::check_locator(steps);

    std::array<vise::core::CodeRange, 2u> code_ranges{{
        vise::core::CodeRange{0u, static_cast<uint32_t>(raw_bytes.size())},
        vise::core::CodeRange{
            bytes.size() >= 4u ? static_cast<uint32_t>(bytes[3]) : 0u,
            bytes.size() >= 5u ? static_cast<uint32_t>(bytes[4]) : 0u,
        },
    }};
    vise::core::LocatorImage img{};
    img.image = raw_bytes;
    img.code = code_ranges;

    const auto located = vise::core::locate_code(steps, img);
    if (!check_err.empty()) {
        VISE_FUZZ_ASSERT("code_locator", !located.ok, text);
    }
    if (located.ok) {
        VISE_FUZZ_ASSERT("code_locator", located.error.empty(), text);
        VISE_FUZZ_ASSERT("code_locator", located.found.size() == steps.size(), text);
        for (const auto& entry : located.found) {
            VISE_FUZZ_ASSERT("code_locator", entry.rva < raw_bytes.size(), text);
        }
    }
}

// ---------------------------------------------------------------------------
// 4. profile (parse_profile_json, inspect_pe_header, is_json_schema_document)
// ---------------------------------------------------------------------------
void fuzz_profile(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    const auto parsed = vise::core::parse_profile_json(text);
    if (parsed.error == vise::core::ProfileError::none) {
        VISE_FUZZ_ASSERT("profile", !parsed.profile.schema.empty(), text);
        VISE_FUZZ_ASSERT("profile", !parsed.profile.build.empty(), text);
    }

    (void)vise::core::is_json_schema_document(text);

    const auto pe = vise::core::inspect_pe_header(as_byte_span(bytes));
    if (pe.has_value()) {
        // inspect_pe_header does not compute SHA-256 and preserves the raw SizeOfImage field
        // (which may be 0 in a mutated header); verify determinism and bounded section parsing.
        VISE_FUZZ_ASSERT("profile", pe->sha256.empty(), text);
        const auto pe2 = vise::core::inspect_pe_header(as_byte_span(bytes));
        VISE_FUZZ_ASSERT("profile",
                         pe2.has_value() && pe2->machine == pe->machine &&
                             pe2->image_size == pe->image_size &&
                             pe2->coff_timestamp == pe->coff_timestamp,
                         text);
        if (parsed.error == vise::core::ProfileError::none) {
            const auto m = vise::core::match_profile(parsed.profile, *pe);
            VISE_FUZZ_ASSERT("profile", m.integration_verified == parsed.profile.integration_verified, text);
        }
    }
}

// ---------------------------------------------------------------------------
// 5. native_registry (parse_native_map_json)
// ---------------------------------------------------------------------------
void fuzz_native_map(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    const auto parsed = vise::core::parse_native_map_json(text);
    if (parsed.error == vise::core::NativeMapError::none) {
        vise::core::NativeRegistry reg;
        const auto dummy = [](void*, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            return VISE_OK;
        };
        for (const auto& entry : parsed.entries) {
            VISE_FUZZ_ASSERT("native_map", entry.rva != 0u, text);
            VISE_FUZZ_ASSERT("native_map", !entry.name.empty(), text);
            if (entry.hash != 0u) {
                if (const auto ikey = entry.interface_key(); ikey.has_value()) {
                    (void)reg.register_interface_method(*ikey, dummy, nullptr, entry.hash, entry.name);
                } else {
                    (void)reg.register_native(entry.hash, dummy, nullptr, entry.name);
                }
            }
        }
        reg.clear();
        VISE_FUZZ_ASSERT("native_map", reg.count() == 0u, text);
    }
}

// ---------------------------------------------------------------------------
// 6. vise-vfs config (vise_vfs::parse_config_text)
// ---------------------------------------------------------------------------
void fuzz_vfs_config(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    const vise_vfs::VfsConfig cfg = vise_vfs::parse_config_text(text);

    VISE_FUZZ_ASSERT("vfs_config", cfg.max_files >= 16u && cfg.max_files <= 524288u, text);
    VISE_FUZZ_ASSERT("vfs_config", !cfg.mods_dir.empty(), text);
    VISE_FUZZ_ASSERT("vfs_config", !cfg.stream_dir.empty(), text);
    VISE_FUZZ_ASSERT("vfs_config", !contains_control_chars(cfg.mods_dir), text);
    VISE_FUZZ_ASSERT("vfs_config", !contains_control_chars(cfg.stream_dir), text);
}

// ---------------------------------------------------------------------------
// 7. vise-vfs path normalization (normalize_vfs_path, relative_disk_path_to_vfs_key)
// ---------------------------------------------------------------------------
void fuzz_vfs_paths(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    std::string normalized;
    const bool ok = vise_vfs::normalize_vfs_path(text, normalized);

    if (!ok) {
        VISE_FUZZ_ASSERT("vfs_paths", normalized.empty(), text);
    } else {
        VISE_FUZZ_ASSERT("vfs_paths", !normalized.empty(), text);
        VISE_FUZZ_ASSERT("vfs_paths", !contains_control_chars(normalized), text);
        VISE_FUZZ_ASSERT("vfs_paths", normalized.find('\\') == std::string::npos, text);
        VISE_FUZZ_ASSERT("vfs_paths", normalized.find("//") == std::string::npos, text);
        VISE_FUZZ_ASSERT("vfs_paths", !has_parent_segment(normalized), text);

        const std::size_t colon = normalized.find(':');
        VISE_FUZZ_ASSERT("vfs_paths",
                         colon != std::string::npos && colon >= 1u && colon <= 64u,
                         text);
        VISE_FUZZ_ASSERT("vfs_paths",
                         normalized.find(':', colon + 1u) == std::string::npos,
                         text);
        VISE_FUZZ_ASSERT("vfs_paths",
                         colon + 2u <= normalized.size() && normalized[colon + 1u] == '/',
                         text);

        // Canonical output must contain no uppercase ASCII.
        for (const char ch : normalized) {
            VISE_FUZZ_ASSERT("vfs_paths", !(ch >= 'A' && ch <= 'Z'), text);
        }

        // Idempotence property: normalizing an already-normalized key is a fixed point.
        std::string normalized_again;
        const bool ok2 = vise_vfs::normalize_vfs_path(normalized, normalized_again);
        VISE_FUZZ_ASSERT("vfs_paths", ok2 && normalized_again == normalized, text);
    }

    // Exercise relative_disk_path_to_vfs_key on NUL-free path inputs.
    if (text.find('\0') == std::string_view::npos && text.size() <= 512u) {
        std::string rel_key;
        std::string mount;
        const std::filesystem::path p = path_from_bytes(text);
        const bool rok = vise_vfs::relative_disk_path_to_vfs_key(p, rel_key, &mount);
        if (rok) {
            VISE_FUZZ_ASSERT("vfs_paths", !rel_key.empty() && !mount.empty(), text);
            VISE_FUZZ_ASSERT("vfs_paths", !has_parent_segment(rel_key), text);
            VISE_FUZZ_ASSERT("vfs_paths", !contains_control_chars(rel_key), text);
        } else {
            VISE_FUZZ_ASSERT("vfs_paths", rel_key.empty(), text);
        }
    }
}

// ---------------------------------------------------------------------------
// 8. vise-menu settings (MenuSettingsStore::parse_json, is_safe_settings_path)
// ---------------------------------------------------------------------------
void fuzz_menu_settings(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);

    vise_menu::MenuProfileData profile{};
    if (vise_menu::MenuSettingsStore::parse_json(text, profile)) {
        VISE_FUZZ_ASSERT("menu_settings",
                         profile.ui.theme >= 0 &&
                             profile.ui.theme < static_cast<int>(vise_menu::ThemeId::Count),
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         std::isfinite(profile.ui.width) &&
                             profile.ui.width >= 0.18f && profile.ui.width <= 0.30f,
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         std::isfinite(profile.ui.pos_x) &&
                             profile.ui.pos_x >= 0.01f && profile.ui.pos_x <= 0.75f,
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         std::isfinite(profile.ui.pos_y) &&
                             profile.ui.pos_y >= 0.01f && profile.ui.pos_y <= 0.40f,
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         std::isfinite(profile.prefs.fast_run_mult) &&
                             profile.prefs.fast_run_mult >= 1.0f &&
                             profile.prefs.fast_run_mult <= 3.0f,
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         std::isfinite(profile.prefs.boost_speed) &&
                             profile.prefs.boost_speed >= 30.0f &&
                             profile.prefs.boost_speed <= 150.0f,
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         profile.prefs.longarm_carry_limit >= 2 &&
                             profile.prefs.longarm_carry_limit <= 50,
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         std::isfinite(profile.prefs.noclip_speed) &&
                             profile.prefs.noclip_speed >= 5.0f &&
                             profile.prefs.noclip_speed <= 150.0f,
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         std::isfinite(profile.prefs.freecam_speed) &&
                             profile.prefs.freecam_speed >= 5.0f &&
                             profile.prefs.freecam_speed <= 150.0f,
                         text);
        VISE_FUZZ_ASSERT("menu_settings",
                         profile.bookmarks.size() <= vise_menu::kMaxCustomBookmarks,
                         text);
        for (const auto& bm : profile.bookmarks) {
            VISE_FUZZ_ASSERT("menu_settings", !bm.name.empty() && bm.name.size() <= 96u, text);
            VISE_FUZZ_ASSERT("menu_settings", !contains_control_chars(bm.name), text);
        }
    }

    // Exercise path traversal guard with fuzzed NUL-free paths.
    if (text.find('\0') == std::string_view::npos && text.size() <= 256u) {
        const std::filesystem::path candidate = path_from_bytes(text);
        const bool safe = vise_menu::menu_settings_detail::is_safe_settings_path(candidate);
        if (safe) {
            for (const auto& part : candidate) {
                VISE_FUZZ_ASSERT("menu_settings_path", part != "..", text);
            }
            VISE_FUZZ_ASSERT("menu_settings_path",
                             !candidate.filename().empty() &&
                                 candidate.filename() != "." &&
                                 candidate.filename() != "..",
                             text);
        }
    }
}

// ---------------------------------------------------------------------------
// 9. vise-menu vehicle favorites (VehicleFavoritesStore::parse_json + round-trip)
// ---------------------------------------------------------------------------
void fuzz_vehicle_favorites(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    vise_menu::VehicleFavoritesStore store;
    if (store.parse_json(text)) {
        VISE_FUZZ_ASSERT("vehicle_favorites",
                         store.favorites().size() <= vise_menu::VehicleFavoritesStore::kMaxFavorites,
                         text);
        VISE_FUZZ_ASSERT("vehicle_favorites",
                         store.presets().size() <= vise_menu::VehicleFavoritesStore::kMaxPresets,
                         text);
        VISE_FUZZ_ASSERT("vehicle_favorites",
                         store.recent_spawns().size() <=
                             vise_menu::VehicleFavoritesStore::kMaxRecentSpawns,
                         text);
        for (const auto& pr : store.presets()) {
            VISE_FUZZ_ASSERT("vehicle_favorites", !pr.model.empty(), text);
            VISE_FUZZ_ASSERT("vehicle_favorites",
                             std::isfinite(pr.top_speed_mult) &&
                                 pr.top_speed_mult >= 1.0f && pr.top_speed_mult <= 5.0f,
                             text);
            VISE_FUZZ_ASSERT("vehicle_favorites",
                             pr.lights_mode >= 0 && pr.lights_mode <= 3,
                             text);
        }

        // Round-trip stability: serialized JSON must re-parse cleanly.
        // Note: parse_json retains raw control bytes (e.g. NUL) in model strings while
        // escape_json_str strips bytes < 0x20, so exact count parity holds for printable entries.
        const std::string serialized = store.serialize_json();
        vise_menu::VehicleFavoritesStore round_trip;
        VISE_FUZZ_ASSERT("vehicle_favorites", round_trip.parse_json(serialized), text);
        const bool any_ctrl_fav = std::any_of(
            store.favorites().begin(), store.favorites().end(),
            [](const std::string& f) { return contains_control_chars(f); });
        const bool any_ctrl_preset = std::any_of(
            store.presets().begin(), store.presets().end(),
            [](const vise_menu::VehiclePreset& pr) { return contains_control_chars(pr.model); });
        const bool any_ctrl_recent = std::any_of(
            store.recent_spawns().begin(), store.recent_spawns().end(),
            [](const vise_menu::RecentVehicleEntry& r) { return contains_control_chars(r.model); });
        if (!any_ctrl_fav) {
            VISE_FUZZ_ASSERT("vehicle_favorites",
                             round_trip.favorites().size() == store.favorites().size(),
                             text);
        }
        if (!any_ctrl_preset) {
            VISE_FUZZ_ASSERT("vehicle_favorites",
                             round_trip.presets().size() == store.presets().size(),
                             text);
        }
        if (!any_ctrl_recent) {
            VISE_FUZZ_ASSERT("vehicle_favorites",
                             round_trip.recent_spawns().size() == store.recent_spawns().size(),
                             text);
        }
    }
}

// ---------------------------------------------------------------------------
// 10. vise-menu saved locations (SavedLocationStore::parse_json + round-trip)
// ---------------------------------------------------------------------------
void fuzz_saved_locations(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    vise_menu::SavedLocationStore store;
    if (store.parse_json(text)) {
        VISE_FUZZ_ASSERT("saved_locations",
                         store.size() <= vise_menu::SavedLocationStore::kMaxLocations,
                         text);
        for (const auto& loc : store.locations()) {
            VISE_FUZZ_ASSERT("saved_locations", !loc.name.empty() && !loc.zone_name.empty(), text);
            VISE_FUZZ_ASSERT("saved_locations",
                             !contains_control_chars(loc.name) &&
                                 !contains_control_chars(loc.zone_name),
                             text);
            VISE_FUZZ_ASSERT("saved_locations",
                             std::isfinite(loc.x) && loc.x >= -50000.0f && loc.x <= 50000.0f,
                             text);
            VISE_FUZZ_ASSERT("saved_locations",
                             std::isfinite(loc.y) && loc.y >= -50000.0f && loc.y <= 50000.0f,
                             text);
            VISE_FUZZ_ASSERT("saved_locations",
                             std::isfinite(loc.z) && loc.z >= -50000.0f && loc.z <= 50000.0f,
                             text);
            VISE_FUZZ_ASSERT("saved_locations",
                             std::isfinite(loc.heading_deg) &&
                                 loc.heading_deg >= 0.0f && loc.heading_deg < 360.0f,
                             text);
        }

        const std::string serialized = store.serialize_json();
        vise_menu::SavedLocationStore round_trip;
        VISE_FUZZ_ASSERT("saved_locations", round_trip.parse_json(serialized), text);
        VISE_FUZZ_ASSERT("saved_locations", round_trip.size() == store.size(), text);
    }
}

// ---------------------------------------------------------------------------
// 11. vise-mnk config (parse_config_text + serialize_mnk_config round-trip)
// ---------------------------------------------------------------------------
void fuzz_mnk_config(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    const vise_mnk::MnkConfig cfg = vise_mnk::parse_config_text(text);

    auto check_bounds = [&](const vise_mnk::MnkConfig& c) {
        VISE_FUZZ_ASSERT("mnk_config",
                         std::isfinite(c.sensitivity) &&
                             c.sensitivity >= vise_mnk::kSensitivityMin &&
                             c.sensitivity <= vise_mnk::kSensitivityMax,
                         text);
        VISE_FUZZ_ASSERT("mnk_config",
                         std::isfinite(c.aim_sens_mult) &&
                             c.aim_sens_mult >= vise_mnk::kAimSensMultMin &&
                             c.aim_sens_mult <= vise_mnk::kAimSensMultMax,
                         text);
        VISE_FUZZ_ASSERT("mnk_config",
                         std::isfinite(c.deadzone_comp) &&
                             c.deadzone_comp >= vise_mnk::kDeadzoneCompMin &&
                             c.deadzone_comp <= vise_mnk::kDeadzoneCompMax,
                         text);
        VISE_FUZZ_ASSERT("mnk_config",
                         std::isfinite(c.mouse_smoothing) &&
                             c.mouse_smoothing >= vise_mnk::kMouseSmoothingMin &&
                             c.mouse_smoothing <= vise_mnk::kMouseSmoothingMax,
                         text);
        VISE_FUZZ_ASSERT("mnk_config",
                         std::isfinite(c.walk_scale) &&
                             c.walk_scale >= vise_mnk::kWalkScaleMin &&
                             c.walk_scale <= vise_mnk::kWalkScaleMax,
                         text);
    };

    check_bounds(cfg);

    // Round-trip property: serialize -> parse preserves booleans and stays within 2-decimal precision.
    const std::string serialized = vise_mnk::serialize_mnk_config(cfg);
    const vise_mnk::MnkConfig rt = vise_mnk::parse_config_text(serialized);
    check_bounds(rt);
    VISE_FUZZ_ASSERT("mnk_config", rt.enabled == cfg.enabled, text);
    VISE_FUZZ_ASSERT("mnk_config", rt.mouse_look_on_start == cfg.mouse_look_on_start, text);
    VISE_FUZZ_ASSERT("mnk_config", rt.invert_y == cfg.invert_y, text);
    VISE_FUZZ_ASSERT("mnk_config", rt.mouse_wheel_enabled == cfg.mouse_wheel_enabled, text);
    VISE_FUZZ_ASSERT("mnk_config", std::fabs(rt.sensitivity - cfg.sensitivity) <= 0.015f, text);
    VISE_FUZZ_ASSERT("mnk_config", std::fabs(rt.aim_sens_mult - cfg.aim_sens_mult) <= 0.015f, text);
    VISE_FUZZ_ASSERT("mnk_config", std::fabs(rt.deadzone_comp - cfg.deadzone_comp) <= 0.015f, text);
    VISE_FUZZ_ASSERT("mnk_config",
                     std::fabs(rt.mouse_smoothing - cfg.mouse_smoothing) <= 0.015f,
                     text);
    VISE_FUZZ_ASSERT("mnk_config", std::fabs(rt.walk_scale - cfg.walk_scale) <= 0.015f, text);
}

// ---------------------------------------------------------------------------
// 12. joaat, NativeCallContext & NativeRegistry state machine
// ---------------------------------------------------------------------------
void fuzz_joaat_and_native_registry(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);

    // 12a. JOAAT determinism and ASCII case-insensitivity invariant.
    const uint32_t h1 = vise::core::joaat(text);
    const uint32_t h2 = vise::core::joaat(text);
    VISE_FUZZ_ASSERT("joaat", h1 == h2, text);
    if (text.empty()) {
        VISE_FUZZ_ASSERT("joaat", h1 == 0u, text);
    }

    const std::size_t case_len = std::min<std::size_t>(text.size(), 256u);
    std::string lower_copy(text.substr(0u, case_len));
    std::string upper_copy(text.substr(0u, case_len));
    for (std::size_t i = 0u; i < case_len; ++i) {
        const char c = lower_copy[i];
        if (c >= 'A' && c <= 'Z') {
            lower_copy[i] = static_cast<char>(c - 'A' + 'a');
        } else if (c >= 'a' && c <= 'z') {
            upper_copy[i] = static_cast<char>(c - 'a' + 'A');
        }
    }
    const uint32_t h_sub = vise::core::joaat(text.substr(0u, case_len));
    VISE_FUZZ_ASSERT("joaat", vise::core::joaat(lower_copy) == h_sub, text);
    VISE_FUZZ_ASSERT("joaat", vise::core::joaat(upper_copy) == h_sub, text);

    // 12b. NativeCallContext push / read / capacity / reset invariants.
    vise::core::NativeCallContext ctx{};
    std::size_t pushed = 0u;
    for (std::size_t i = 0u; i < bytes.size() && i < 40u; ++i) {
        const uint8_t b = bytes[i];
        bool ok = false;
        switch (b & 3u) {
        case 0u:
            ok = ctx.push_u64(static_cast<uint64_t>(b) * 0x0101010101010101ull);
            break;
        case 1u:
            ok = ctx.push_i32(static_cast<int32_t>(static_cast<int8_t>(b)));
            break;
        case 2u:
            ok = ctx.push_f32(static_cast<float>(b) * 0.25f);
            break;
        default:
            ok = ctx.push_i64(-static_cast<int64_t>(b));
            break;
        }
        if (pushed < vise::core::NativeCallContext::max_native_args) {
            VISE_FUZZ_ASSERT("native_ctx", ok, text);
            ++pushed;
        } else {
            VISE_FUZZ_ASSERT("native_ctx", !ok, text);
        }
    }
    VISE_FUZZ_ASSERT("native_ctx", ctx.arg_count == pushed, text);
    VISE_FUZZ_ASSERT("native_ctx",
                     ctx.arg_u64(vise::core::NativeCallContext::max_native_args) == 0u,
                     text);
    VISE_FUZZ_ASSERT("native_ctx",
                     ctx.arg_f32(vise::core::NativeCallContext::max_native_args) == 0.0f,
                     text);
    VISE_FUZZ_ASSERT("native_ctx",
                     !ctx.set_return_u64(1u, vise::core::NativeCallContext::max_native_returns),
                     text);
    ctx.reset();
    VISE_FUZZ_ASSERT("native_ctx", ctx.arg_count == 0u && ctx.return_count == 0u, text);

    // 12c. NativeRegistry fuzzed register/invoke/find/unregister state machine.
    vise::core::NativeRegistry reg;
    const auto handler = [](void* user, vise::core::NativeCallContext& call_ctx) noexcept -> vise_status_t {
        if (user != nullptr) {
            *static_cast<uint32_t*>(user) += 1u;
        }
        (void)call_ctx.set_return_u64(0xCAFEBABEull);
        return VISE_OK;
    };
    uint32_t calls = 0u;
    const std::size_t ops = std::min<std::size_t>(bytes.size() / 4u, 24u);
    for (std::size_t op = 0u; op < ops; ++op) {
        const uint8_t kind = bytes[op * 4u] & 7u;
        const uint64_t hash = static_cast<uint64_t>(bytes[op * 4u + 1u] & 0x0Fu);
        const vise::core::InterfaceMethodKey ikey{
            static_cast<uint32_t>(bytes[op * 4u + 2u] & 0x07u),
            static_cast<uint32_t>(bytes[op * 4u + 3u] & 0x07u),
        };
        const std::string name = "N_" + std::to_string(hash);

        switch (kind) {
        case 0u:
        case 1u: {
            const bool existed = reg.contains(hash);
            const vise_status_t st = reg.register_native(hash, handler, &calls, name);
            if (hash == 0u) {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_ERR_INVALID_ARG, text);
            } else if (existed) {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_ERR_ALREADY_REGISTERED, text);
            } else {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_OK && reg.contains(hash), text);
                VISE_FUZZ_ASSERT("native_registry",
                                 reg.find_hash_by_name(name) == hash,
                                 text);
            }
            break;
        }
        case 2u: {
            const bool existed_iface = reg.contains_interface(ikey);
            const bool existed_hash = (hash != 0u) && reg.contains(hash);
            const vise_status_t st =
                reg.register_interface_method(ikey, handler, &calls, hash, {});
            if (ikey.type_id == 0u) {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_ERR_INVALID_ARG, text);
            } else if (existed_iface || existed_hash) {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_ERR_ALREADY_REGISTERED, text);
            } else {
                VISE_FUZZ_ASSERT("native_registry",
                                 st == VISE_OK && reg.contains_interface(ikey),
                                 text);
            }
            break;
        }
        case 3u: {
            const uint32_t before = calls;
            ctx.reset();
            const vise_status_t st = reg.invoke(hash, ctx);
            if (reg.contains(hash)) {
                VISE_FUZZ_ASSERT("native_registry",
                                 st == VISE_OK && calls == before + 1u &&
                                     ctx.return_u64() == 0xCAFEBABEull,
                                 text);
            } else {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_ERR_NOT_FOUND, text);
            }
            break;
        }
        case 4u: {
            const uint32_t before = calls;
            ctx.reset();
            const vise_status_t st = reg.invoke_interface(ikey, ctx);
            if (reg.contains_interface(ikey)) {
                VISE_FUZZ_ASSERT("native_registry",
                                 st == VISE_OK && calls == before + 1u,
                                 text);
            } else {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_ERR_NOT_FOUND, text);
            }
            break;
        }
        case 5u: {
            const bool existed = reg.contains(hash);
            const vise_status_t st = reg.unregister_native(hash);
            if (existed) {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_OK && !reg.contains(hash), text);
            } else {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_ERR_NOT_FOUND, text);
            }
            break;
        }
        case 6u: {
            const bool existed = reg.contains_interface(ikey);
            const vise_status_t st = reg.unregister_interface_method(ikey);
            if (existed) {
                VISE_FUZZ_ASSERT("native_registry",
                                 st == VISE_OK && !reg.contains_interface(ikey),
                                 text);
            } else {
                VISE_FUZZ_ASSERT("native_registry", st == VISE_ERR_NOT_FOUND, text);
            }
            break;
        }
        default: {
            reg.clear();
            VISE_FUZZ_ASSERT("native_registry", reg.count() == 0u, text);
            break;
        }
        }
    }
}

// ---------------------------------------------------------------------------
// 13. ProgramTaskFlagsCache (ring cache + non-poisoning + in-place update)
// ---------------------------------------------------------------------------
void fuzz_program_task_cache(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);
    vise::core::ProgramTaskFlagsCache<8u> cache{};

    // Track last successfully cached (prog -> (range_count, flags)) for in-place invariants.
    std::unordered_map<uintptr_t, std::pair<uint32_t, uint8_t>> last_seen;

    const std::size_t ops = std::min<std::size_t>(bytes.size() / 4u, 64u);
    for (std::size_t i = 0u; i < ops; ++i) {
        const uint8_t b0 = bytes[i * 4u];
        const uint8_t b1 = bytes[i * 4u + 1u];
        const uint8_t b2 = bytes[i * 4u + 2u];
        const uint8_t b3 = bytes[i * 4u + 3u];

        if (b0 == 0xFFu) {
            cache.clear();
            last_seen.clear();
            VISE_FUZZ_ASSERT("program_task_cache", cache.cursor == 0u, text);
            continue;
        }

        // Small address/range space so hits, in-place replacements, and evictions all occur.
        const uintptr_t prog = static_cast<uintptr_t>(b0 & 0x0Fu) * 0x1000u;
        const uint32_t range_count = static_cast<uint32_t>(b1 & 0x07u);
        const bool fault = (b2 & 1u) != 0u;
        const uint8_t scanned_flags = b3;

        int scan_calls = 0;
        const std::size_t cursor_before = cache.cursor;
        const uint8_t got = cache.lookup_or_scan(
            prog,
            range_count,
            [&](uintptr_t p, uint32_t rc) noexcept -> std::optional<uint8_t> {
                VISE_FUZZ_ASSERT("program_task_cache", p == prog && rc == range_count, text);
                ++scan_calls;
                if (fault) {
                    return std::nullopt;
                }
                return scanned_flags;
            });

        if (prog == 0u || range_count == 0u) {
            VISE_FUZZ_ASSERT("program_task_cache", got == 0u && scan_calls == 0, text);
            VISE_FUZZ_ASSERT("program_task_cache", cache.cursor == cursor_before, text);
        } else if (scan_calls == 0) {
            // Cache hit: must match previously cached (prog, range_count).
            const auto it = last_seen.find(prog);
            VISE_FUZZ_ASSERT("program_task_cache",
                             it != last_seen.end() && it->second.first == range_count &&
                                 it->second.second == got,
                             text);
        } else {
            VISE_FUZZ_ASSERT("program_task_cache", scan_calls == 1, text);
            if (fault) {
                // Faulting scan must return 0 and not advance cursor.
                VISE_FUZZ_ASSERT("program_task_cache",
                                 got == 0u && cache.cursor == cursor_before,
                                 text);
            } else {
                VISE_FUZZ_ASSERT("program_task_cache", got == scanned_flags, text);
                last_seen[prog] = {range_count, scanned_flags};
                // No duplicate entries for the same `prog` may exist in the ring.
                std::size_t prog_slots = 0u;
                for (const auto& entry : cache.entries) {
                    if (entry.program == prog) {
                        ++prog_slots;
                        VISE_FUZZ_ASSERT("program_task_cache",
                                         entry.range_count == range_count &&
                                             entry.flags == scanned_flags,
                                         text);
                    }
                }
                VISE_FUZZ_ASSERT("program_task_cache", prog_slots == 1u, text);
            }
        }
        VISE_FUZZ_ASSERT("program_task_cache", cache.cursor < cache.entries.size(), text);
    }
}

// ---------------------------------------------------------------------------
// 14. fault_guard formatting (format_fault_report_into, format_fault_report)
// ---------------------------------------------------------------------------
void fuzz_fault_report_format(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);

    vise::core::FaultReport report{};
    if (!bytes.empty()) {
        report.faulted = (bytes[0] & 1u) != 0u;
        report.has_access_info = (bytes[0] & 2u) != 0u;
        report.access_type = static_cast<uint32_t>((bytes[0] >> 2u) & 0x0Fu);
    }
    report.exception_code = read_u32_le(bytes, 1u);
    report.exception_address = read_u64_le(bytes, 5u);
    report.fault_ip = read_u64_le(bytes, 13u);
    report.fault_addr = read_u64_le(bytes, 21u);
    report.module_base = read_u64_le(bytes, 29u);
    report.module_rva = read_u64_le(bytes, 37u);

    // Populate module_name directly from bytes (including intentionally non-NUL-terminated).
    if (bytes.size() > 45u) {
        const std::size_t copy_len =
            std::min<std::size_t>(bytes.size() - 45u, report.module_name.size());
        std::memcpy(report.module_name.data(), bytes.data() + 45u, copy_len);
    }

    const char* code_name = vise::core::fault_code_name(report.exception_code);
    const char* exc_name = vise::core::fault_exception_name(report.exception_code);
    VISE_FUZZ_ASSERT("fault_report_fmt", code_name != nullptr && code_name[0] != '\0', text);
    VISE_FUZZ_ASSERT("fault_report_fmt", exc_name != nullptr && exc_name[0] != '\0', text);

    // Null buffer / zero capacity must return 0 safely.
    VISE_FUZZ_ASSERT("fault_report_fmt",
                     vise::core::format_fault_report_into(report, nullptr, 64u) == 0u,
                     text);
    char single_byte = static_cast<char>(0xA5);
    VISE_FUZZ_ASSERT("fault_report_fmt",
                     vise::core::format_fault_report_into(report, &single_byte, 0u) == 0u &&
                         single_byte == static_cast<char>(0xA5),
                     text);

    // Verify bounded formatting & canary preservation across small and large capacities.
    constexpr std::array<std::size_t, 6u> kCaps = {{1u, 2u, 7u, 16u, 64u, 512u}};
    std::string full_from_into;
    for (const std::size_t cap : kCaps) {
        constexpr char kCanary = static_cast<char>(0x5A);
        std::vector<char> buf(cap + 8u, kCanary);
        const std::size_t written = vise::core::format_fault_report_into(report, buf.data(), cap);
        VISE_FUZZ_ASSERT("fault_report_fmt", written < cap, text);
        VISE_FUZZ_ASSERT("fault_report_fmt", buf[written] == '\0', text);
        for (std::size_t j = cap; j < buf.size(); ++j) {
            VISE_FUZZ_ASSERT("fault_report_fmt", buf[j] == kCanary, text);
        }
        if (cap == 512u) {
            full_from_into.assign(buf.data(), written);
        }
    }

    const std::string formatted = vise::core::format_fault_report(report);
    VISE_FUZZ_ASSERT("fault_report_fmt", !formatted.empty(), text);
    VISE_FUZZ_ASSERT("fault_report_fmt", formatted == full_from_into, text);
}

// ---------------------------------------------------------------------------
// 15. profile filename classifiers & match_profile invariants
// ---------------------------------------------------------------------------
void fuzz_profile_match_and_filenames(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);

    if (text.find('\0') == std::string_view::npos && text.size() <= 256u) {
        const std::filesystem::path p = path_from_bytes(text);
        (void)vise::core::is_profile_schema_filename(p);
        (void)vise::core::is_native_map_filename(p);
    }

    // Synthesize a Profile and PeIdentity from raw bytes and verify match_profile precedence.
    vise::core::Profile prof{};
    prof.build = "1.0.2.1";
    prof.pe_image_size = read_u32_le(bytes, 0u);
    prof.coff_timestamp = read_u32_le(bytes, 4u);
    prof.integration_verified = !bytes.empty() && ((bytes[0] & 1u) != 0u);

    vise::core::PeIdentity id{};
    id.machine = 0x8664u;
    id.image_size = (bytes.size() >= 12u && (bytes[8] & 1u) != 0u)
                        ? prof.pe_image_size
                        : read_u32_le(bytes, 8u);
    id.coff_timestamp = (bytes.size() >= 16u && (bytes[12] & 1u) != 0u)
                            ? prof.coff_timestamp
                            : read_u32_le(bytes, 12u);

    if (bytes.size() > 16u) {
        const std::size_t rem = bytes.size() - 16u;
        const std::size_t half = std::min<std::size_t>(rem / 2u, 64u);
        prof.sha256 = std::string(text.substr(16u, half));
        if ((bytes[0] & 2u) != 0u) {
            id.sha256 = prof.sha256;
            // Flip ASCII case on half the characters to exercise case-insensitive SHA-256 compare.
            for (std::size_t i = 0u; i < id.sha256.size(); i += 2u) {
                char& c = id.sha256[i];
                if (c >= 'a' && c <= 'z') {
                    c = static_cast<char>(c - 'a' + 'A');
                } else if (c >= 'A' && c <= 'Z') {
                    c = static_cast<char>(c - 'A' + 'a');
                }
            }
        } else if ((bytes[0] & 4u) != 0u) {
            id.sha256.clear();
        } else {
            id.sha256 = std::string(text.substr(16u + half, std::min<std::size_t>(rem - half, 64u)));
        }
    }

    const auto res = vise::core::match_profile(prof, id);
    VISE_FUZZ_ASSERT("profile_match", res.integration_verified == prof.integration_verified, text);
    VISE_FUZZ_ASSERT("profile_match", !res.message.empty(), text);

    if (id.image_size != prof.pe_image_size) {
        VISE_FUZZ_ASSERT("profile_match",
                         res.status == vise::core::ProfileMatchStatus::image_size_mismatch,
                         text);
    } else if (id.coff_timestamp != prof.coff_timestamp) {
        VISE_FUZZ_ASSERT("profile_match",
                         res.status == vise::core::ProfileMatchStatus::timestamp_mismatch,
                         text);
    } else if (!id.sha256.empty() && !equals_ignore_ascii_case(id.sha256, prof.sha256)) {
        VISE_FUZZ_ASSERT("profile_match",
                         res.status == vise::core::ProfileMatchStatus::sha256_mismatch,
                         text);
    } else {
        VISE_FUZZ_ASSERT("profile_match",
                         res.status == vise::core::ProfileMatchStatus::matched,
                         text);
    }
}

// ---------------------------------------------------------------------------
// 16. game_ui_picture_key & *_from_located adapters
// ---------------------------------------------------------------------------
void fuzz_game_ui_key_and_locators(std::span<const uint8_t> bytes)
{
    const std::string_view text = as_string_view(bytes);

    // 16a. MurmurHash3 x64-128 picture key determinism across tail lengths.
    const uint64_t k1 = vise::core::game_ui_picture_key(text);
    const uint64_t k2 = vise::core::game_ui_picture_key(text);
    VISE_FUZZ_ASSERT("game_ui_key", k1 == k2, text);
    const std::size_t max_prefix = std::min<std::size_t>(text.size(), 17u);
    for (std::size_t len = 0u; len <= max_prefix; ++len) {
        const uint64_t p1 = vise::core::game_ui_picture_key(text.substr(0u, len));
        const uint64_t p2 = vise::core::game_ui_picture_key(text.substr(0u, len));
        VISE_FUZZ_ASSERT("game_ui_key", p1 == p2, text);
    }

    // 16b. Exercise all *_from_located adapters on fuzzed LocatorResult tables.
    static constexpr std::array<std::string_view, 24u> kStepNames = {{
        "native_lock",
        "lock",
        "unlock",
        "message_manager",
        "allocate",
        "base_init",
        "part_init",
        "set_string",
        "post",
        "vtable",
        "vtable2",
        "prompt_table",
        "prompt_set_text",
        "lookup_label",
        "objective_text",
        "create_vehicle",
        "outfit_table",
        "function",
        "unknown_step",
        "",
        "base",
        "dispatch",
        "pool",
        "head",
    }};

    vise::core::LocatorResult loc{};
    loc.ok = !bytes.empty() && ((bytes[0] & 1u) != 0u);
    const std::size_t count = std::min<std::size_t>(bytes.size() / 5u, 20u);
    loc.found.reserve(count);
    for (std::size_t i = 0u; i < count; ++i) {
        const std::size_t name_idx = bytes[i * 5u] % kStepNames.size();
        const uint32_t rva = read_u32_le(bytes, i * 5u + 1u);
        loc.found.push_back(vise::core::LocatedAddress{kStepNames[name_idx], rva});
    }

    vise::core::HudHintHook hud_out{};
    vise::core::InteractionTextHook interaction_out{};
    vise::core::ObjectiveTextHook objective_out{};
    vise::core::OutfitCollectionsHook outfit_out{};
    vise::core::TextLabelsHook labels_out{};
    vise::core::TextMessagesHook messages_out{};
    vise::core::VehicleCreateHook vehicle_out{};

    const bool hud_ok = vise::core::hud_hint_from_located(loc, hud_out);
    const bool inter_ok = vise::core::interaction_text_from_located(loc, interaction_out);
    const bool obj_ok = vise::core::objective_text_from_located(loc, objective_out);
    const bool outfit_ok = vise::core::outfit_collections_from_located(loc, outfit_out);
    const bool labels_ok = vise::core::text_labels_from_located(loc, labels_out);
    const bool msgs_ok = vise::core::text_messages_from_located(loc, messages_out);
    const bool veh_ok = vise::core::vehicle_create_from_located(loc, vehicle_out);

    if (!loc.ok) {
        VISE_FUZZ_ASSERT("locators",
                         !hud_ok && !inter_ok && !obj_ok && !outfit_ok &&
                             !labels_ok && !msgs_ok && !veh_ok,
                         text);
    }
}

using TargetFn = void (*)(std::span<const uint8_t>);

constexpr std::array<TargetFn, 16u> kTargets = {{
    &fuzz_core_config,
    &fuzz_pattern_scanner,
    &fuzz_code_locator,
    &fuzz_profile,
    &fuzz_native_map,
    &fuzz_vfs_config,
    &fuzz_vfs_paths,
    &fuzz_menu_settings,
    &fuzz_vehicle_favorites,
    &fuzz_saved_locations,
    &fuzz_mnk_config,
    &fuzz_joaat_and_native_registry,
    &fuzz_program_task_cache,
    &fuzz_fault_report_format,
    &fuzz_profile_match_and_filenames,
    &fuzz_game_ui_key_and_locators,
}};

void dispatch_fuzz_input(const uint8_t* data, std::size_t size)
{
    if (data == nullptr || size == 0u) {
        for (TargetFn fn : kTargets) {
            fn(std::span<const uint8_t>{});
        }
        return;
    }
    const std::size_t idx = static_cast<std::size_t>(data[0]) % kTargets.size();
    kTargets[idx](std::span<const uint8_t>(data + 1u, size - 1u));
}

} // namespace

#ifdef VISE_LIBFUZZER

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, std::size_t size)
{
    dispatch_fuzz_input(data, size);
    return 0;
}

#else

namespace {

// Deterministic SplitMix64 PRNG (zero external dependencies, fast, reproducible).
struct SplitMix64 {
    uint64_t state;

    explicit constexpr SplitMix64(uint64_t seed) noexcept : state(seed) {}

    constexpr uint64_t next() noexcept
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

std::vector<uint8_t> to_bytes(std::string_view sv)
{
    std::vector<uint8_t> out(sv.size());
    for (std::size_t i = 0u; i < sv.size(); ++i) {
        out[i] = static_cast<uint8_t>(static_cast<unsigned char>(sv[i]));
    }
    return out;
}

std::vector<uint8_t> make_valid_minimal_pe64()
{
    // Minimal PE32+ header (DOS + PE signature + COFF + Optional Header + 1 .text section).
    std::vector<uint8_t> pe(0x200u, 0u);
    pe[0] = 'M';
    pe[1] = 'Z';
    pe[0x3C] = 0x40u; // e_lfanew = 0x40

    const std::size_t pe_off = 0x40u;
    pe[pe_off + 0u] = 'P';
    pe[pe_off + 1u] = 'E';
    // Machine = IMAGE_FILE_MACHINE_AMD64 (0x8664)
    pe[pe_off + 4u] = 0x64u;
    pe[pe_off + 5u] = 0x86u;
    // NumberOfSections = 1
    pe[pe_off + 6u] = 0x01u;
    // TimeDateStamp = 0x67001234
    pe[pe_off + 8u] = 0x34u;
    pe[pe_off + 9u] = 0x12u;
    pe[pe_off + 10u] = 0x00u;
    pe[pe_off + 11u] = 0x67u;
    // SizeOfOptionalHeader = 0xF0 (240)
    pe[pe_off + 20u] = 0xF0u;

    const std::size_t opt_off = pe_off + 24u;
    // Magic = PE32+ (0x020B)
    pe[opt_off + 0u] = 0x0Bu;
    pe[opt_off + 1u] = 0x02u;
    // SizeOfImage = 0x00004000
    pe[opt_off + 56u] = 0x00u;
    pe[opt_off + 57u] = 0x40u;

    const std::size_t sec_off = opt_off + 0xF0u;
    // Name = ".text"
    pe[sec_off + 0u] = '.';
    pe[sec_off + 1u] = 't';
    pe[sec_off + 2u] = 'e';
    pe[sec_off + 3u] = 'x';
    pe[sec_off + 4u] = 't';
    // VirtualSize = 0x1000
    pe[sec_off + 8u] = 0x00u;
    pe[sec_off + 9u] = 0x10u;
    // VirtualAddress = 0x1000
    pe[sec_off + 12u] = 0x00u;
    pe[sec_off + 13u] = 0x10u;
    // SizeOfRawData = 0x1000
    pe[sec_off + 16u] = 0x00u;
    pe[sec_off + 17u] = 0x10u;
    // Characteristics = IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE (0x20000020)
    pe[sec_off + 36u] = 0x20u;
    pe[sec_off + 39u] = 0x20u;

    return pe;
}

// Adversarial token dictionary injected during mutations.
constexpr std::array<std::string_view, 40u> kAdversarialTokens = {{
    "../",
    "..\\",
    "/etc/passwd",
    "C:\\Windows\\System32",
    "\\x00",
    "\xEF\xBB\xBF",         // UTF-8 BOM
    "\xC0\xAF",             // overlong UTF-8 '/'
    "\xE0\x80",             // truncated 3-byte UTF-8
    "\xF0\x90\x80",         // truncated 4-byte UTF-8
    "\xFF\xFE",             // UTF-16LE BOM / invalid UTF-8
    "NaN",
    "Infinity",
    "-Infinity",
    "1e308",
    "-1e308",
    "1e39",
    "2147483648",
    "-2147483649",
    "99999999999999999999999",
    "??",
    "?",
    "48 8B 05 ?? ?? ?? ??",
    "common:/",
    "COMMON:\\data//handling.meta",
    "[vise]",
    "[vfs]",
    "[vise-mnk]",
    "{{{{{{{{",
    "[[[[[[[[",
    "\":\"\\",
    "true",
    "false",
    "MZ",
    "PE",
    ".schema.json",
    "natives.json",
    "\"locate\":",
    "\"code_checks\":",
    "\"rel32\":",
    "\"interface_type_id\":",
}};

void mutate_buffer(std::vector<uint8_t>& buf,
                   const std::vector<std::vector<uint8_t>>& corpus,
                   SplitMix64& rng)
{
    constexpr std::size_t kMaxFuzzBuf = 4096u;
    const std::size_t ops = 1u + rng.range(4u);

    for (std::size_t op = 0u; op < ops; ++op) {
        const std::size_t kind = rng.range(10u);
        switch (kind) {
        case 0u: { // Bit flip
            if (!buf.empty()) {
                const std::size_t pos = rng.range(buf.size());
                buf[pos] ^= static_cast<uint8_t>(1u << rng.range(8u));
            }
            break;
        }
        case 1u: { // Byte overwrite with random or interesting byte
            if (!buf.empty()) {
                constexpr std::array<uint8_t, 12u> kInteresting = {{
                    0x00u, 0x01u, 0x0Au, 0x0Du, 0x20u, 0x22u,
                    0x5Cu, 0x7Fu, 0x80u, 0xC0u, 0xFEu, 0xFFu,
                }};
                const std::size_t pos = rng.range(buf.size());
                buf[pos] = (rng.range(2u) == 0u)
                               ? kInteresting[rng.range(kInteresting.size())]
                               : static_cast<uint8_t>(rng.next() & 0xFFu);
            }
            break;
        }
        case 2u: { // Insert NUL byte
            if (buf.size() < kMaxFuzzBuf) {
                const std::size_t pos = rng.range(buf.size() + 1u);
                buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(pos), 0x00u);
            }
            break;
        }
        case 3u: { // Delete slice
            if (buf.size() > 1u) {
                const std::size_t pos = rng.range(buf.size());
                const std::size_t len = 1u + rng.range(std::min<std::size_t>(32u, buf.size() - pos));
                buf.erase(buf.begin() + static_cast<std::ptrdiff_t>(pos),
                          buf.begin() + static_cast<std::ptrdiff_t>(pos + len));
            }
            break;
        }
        case 4u: { // Duplicate slice
            if (!buf.empty() && buf.size() < kMaxFuzzBuf / 2u) {
                const std::size_t pos = rng.range(buf.size());
                const std::size_t len = 1u + rng.range(std::min<std::size_t>(64u, buf.size() - pos));
                std::vector<uint8_t> slice(
                    buf.begin() + static_cast<std::ptrdiff_t>(pos),
                    buf.begin() + static_cast<std::ptrdiff_t>(pos + len));
                const std::size_t dst = rng.range(buf.size() + 1u);
                buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(dst),
                           slice.begin(),
                           slice.end());
            }
            break;
        }
        case 5u: { // Dictionary token injection
            const std::string_view tok = kAdversarialTokens[rng.range(kAdversarialTokens.size())];
            if (buf.size() + tok.size() <= kMaxFuzzBuf) {
                const std::size_t pos = rng.range(buf.size() + 1u);
                buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(pos),
                           reinterpret_cast<const uint8_t*>(tok.data()),
                           reinterpret_cast<const uint8_t*>(tok.data()) + tok.size());
            }
            break;
        }
        case 6u: { // Truncate randomly
            if (!buf.empty()) {
                buf.resize(rng.range(buf.size()));
            }
            break;
        }
        case 7u: { // Crossover / splice with another seed
            if (!corpus.empty()) {
                const auto& other = corpus[rng.range(corpus.size())];
                if (!other.empty() && buf.size() + other.size() <= kMaxFuzzBuf) {
                    const std::size_t cut_a = rng.range(buf.size() + 1u);
                    const std::size_t cut_b = rng.range(other.size());
                    buf.resize(cut_a);
                    buf.insert(buf.end(),
                               other.begin() + static_cast<std::ptrdiff_t>(cut_b),
                               other.end());
                }
            }
            break;
        }
        case 8u: { // Prepend UTF-8 BOM or truncated UTF-8 prefix
            if (buf.size() + 4u <= kMaxFuzzBuf) {
                const std::array<uint8_t, 3u> bom = {{0xEFu, 0xBBu, 0xBFu}};
                buf.insert(buf.begin(), bom.begin(), bom.end());
            }
            break;
        }
        default: { // Arithmetic byte delta
            if (!buf.empty()) {
                const std::size_t pos = rng.range(buf.size());
                const int delta = static_cast<int>(rng.range(17u)) - 8;
                buf[pos] = static_cast<uint8_t>(static_cast<int>(buf[pos]) + delta);
            }
            break;
        }
        }
    }
}

std::vector<std::vector<uint8_t>> build_seed_corpus()
{
    std::vector<std::vector<uint8_t>> seeds;
    const auto add = [&](std::string_view sv) { seeds.push_back(to_bytes(sv)); };

    // Empty, BOM-only, NUL-laden, truncated UTF-8
    add("");
    add("\xEF\xBB\xBF");
    add(std::string_view("\x00\x00\x00\x00", 4u));
    add("\xC0\xAF\xE0\x80\xF0\x90\x80\xFF");

    // core_config INI seeds & attacks
    add("[vise]\ntick_hz = 60\npoll_interval_ms = 50\nlog_level = info\n"
        "enable_luau_watch = true\nenable_overlay = false\nstop_game_watchdog = true\n"
        "profiles_dir = profiles\nplugins_dir = plugins\nscripts_dir = scripts\n");
    add("\xEF\xBB\xBF[VISE]\r\ntick_hz=240 # max\r\npoll_interval_ms=5 ; min\r\n");
    add("[vise]\nprofiles_dir = ../outside\n");
    add("[vise]\nplugins_dir = a\\..\\..\\b\n");
    add("[vise]\nscripts_dir = C:\\Windows\\Temp\n");
    add("[vise]\ntick_hz = 9999999999999999999999\n");
    add(std::string_view("[vise]\ntick_hz = 60\x00\n", 20u));

    // Pattern scanner & code locator seeds
    add("48 8B 05 ?? ?? ?? ?? 48 85 C0 74 ?");
    add("?? ?? ?? ?");
    add("48 8B ZZ 00");
    add("4");
    add("0x48 0x8B");

    // Long 257-byte pattern (exceeds max_pattern_bytes = 256)
    {
        std::string long_pat;
        long_pat.reserve(257u * 3u);
        for (std::size_t i = 0u; i < 257u; ++i) {
            long_pat += "90 ";
        }
        add(long_pat);
    }

    // Valid minimal PE32+ header + synthetic malformed PE headers
    seeds.push_back(make_valid_minimal_pe64());
    {
        std::vector<uint8_t> pe(128u, 0u);
        pe[0] = 'M';
        pe[1] = 'Z';
        pe[0x3C] = 0x40u; // e_lfanew = 0x40
        pe[0x40] = 'P';
        pe[0x41] = 'E';
        pe[0x46] = 0xFFu; // section_count = 65535 (truncated)
        pe[0x47] = 0xFFu;
        seeds.push_back(std::move(pe));
    }
    {
        std::vector<uint8_t> pe_ovf(128u, 0u);
        pe_ovf[0] = 'M';
        pe_ovf[1] = 'Z';
        pe_ovf[0x3C] = 0xFFu;
        pe_ovf[0x3D] = 0xFFu;
        pe_ovf[0x3E] = 0xFFu;
        pe_ovf[0x3F] = 0xFFu; // e_lfanew = UINT32_MAX
        seeds.push_back(std::move(pe_ovf));
    }

    // Profile & Native map JSON seeds (including hooks, locate, interface methods, and schemas)
    add(R"({"schema":"vise.profile.v1","build":"1.0.2.1","executable":"game.exe","pe_image_size":16384,"coff_timestamp":"0x67001234","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"})");
    add(R"({"schema":"vise.profile.v1","build":"1.0.2.1","executable":"game.exe","pe_image_size":16384,"coff_timestamp":"0x67001234","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","hooks":{"script_context":{"locate":[{"name":"function","scan":"48 89 5C 24 ??"}]}}})");
    add(R"({"$schema":"https://json-schema.org/draft/2020-12/schema","title":"VISE Profile"})");
    add(R"({"schema":"vise.native_map.v1","build":"1.0.2.1","natives":[{"hash":"0x0123456789ABCDEF","name":"SYSTEM::WAIT","rva":"0x1234"},{"hash":"0xFEDCBA9876543210","name":"IFACE::CALL","rva":"0x2000","interface_type_id":3,"method_slot":7}]})");
    add("profile.schema.json");
    add("build-1.0.2.1.natives.json");

    // Deeply nested JSON / brackets (stack-exhaustion probe)
    {
        std::string deep_obj(512u, '{');
        deep_obj.append(512u, '}');
        add(deep_obj);
        std::string deep_arr(512u, '[');
        deep_arr.append(512u, ']');
        add(deep_arr);
    }

    // vise-vfs config & path seeds
    add("[vfs]\nenabled = true\nmods_dir = \"mods/custom\"\nstream_dir = 'mods/stream'\nmax_files = 99999999999999999\n");
    add("COMMON:\\data\\\\handling.meta");
    add("common:/../etc/passwd");
    add("common:\\a\\b\\..\\..\\secret.txt");
    add("..:/escape/file.rpf");
    add("common:/././.");
    add("common:/a:b/file.meta");
    add(std::string("common:/") + std::string(1100u, 'a'));

    // vise-menu JSON seeds (settings, favorites, saved locations)
    add(R"({"version":1,"ui":{"theme":2,"pos_x":0.1,"pos_y":0.1,"width":0.22,"ui_scale":1.0,"menu_opacity":0.9,"toggle_vk":115},"tuning":{"fast_run_mult":1.5,"boost_speed":80.0,"longarm_carry_limit":4,"noclip_speed":40.0,"freecam_speed":30.0},"bookmarks":[{"name":"Beach","x":100.5,"y":-200.25,"z":15.0,"heading_rad":1.57}]})");
    add(R"({"ui":{"theme":9999,"width":NaN,"pos_x":Infinity,"pos_y":-Infinity},"bookmarks":[{"name":"Bad","x":NaN,"y":Infinity,"z":-Infinity}]})");
    add(R"({"favorites":["adder","ZENTORNO","  "],"presets":[{"name":"Track","model":"adder","top_speed_mult":3.5,"lights_mode":2,"god_mode":true}],"recent":[{"model":"adder","display_name":"Adder"}]})");
    add(R"({"schema_version":1,"locations":[{"name":"Vice Beach","x":123.4,"y":567.8,"z":12.0,"heading_deg":-45.0,"zone_name":"Vice Beach"}]})");
    add(R"({"locations":[{"name":"Extreme","x":999999.0,"y":-999999.0,"z":0.0,"heading_deg":725.5,"zone_name":"\t\n"}]})");

    // vise-mnk config seeds
    add("[vise-mnk]\nenabled = 1\nsensitivity = 2.50\naim_sens_mult = 0.75\ndeadzone_comp = 0.20\nmouse_smoothing = 0.40\nwalk_scale = 0.50\ninvert_y = true\n");
    add("[vise_mnk]\nsensitivity = 9999999999999999999999.99\naim_sens_mult = -9999999999999999999999\ndeadzone_comp = NaN\nmouse_smoothing = Infinity\nwalk_scale = 1e308\n");

    return seeds;
}

void run_targeted_adversarial_vectors()
{
    // Bytes that are not text must reach the path code in any locale. 0xAA has no
    // character in Greek code page 1253; a UTF-8 locale, which Windows also applies
    // to std::filesystem, rejects it on every other machine too.
    {
        std::setlocale(LC_ALL, ".UTF8");
        constexpr std::string_view raw = "common/data/\xAA\x81\xFF.dat";
        const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(raw.data()),
                                             raw.size());
        fuzz_vfs_paths(bytes);
        fuzz_menu_settings(bytes);
        fuzz_profile_match_and_filenames(bytes);
        std::setlocale(LC_ALL, "C");
    }

    // Oversize core_config (> 256 KiB) must be rejected cleanly.
    {
        std::vector<uint8_t> huge(256u * 1024u + 64u, static_cast<uint8_t>(' '));
        fuzz_core_config(huge);
    }

    // Explicit path-traversal checks on core_config and vfs_paths and menu_settings.
    constexpr std::array<std::string_view, 8u> kTraversalPayloads = {{
        "../secret",
        "..\\secret",
        "a/b/../../secret",
        "a\\b/..\\..\\secret",
        "/etc/passwd",
        "C:\\Windows\\System32",
        "valid/..\\escape",
        "..",
    }};
    for (const std::string_view payload : kTraversalPayloads) {
        const std::string ini = "[vise]\nprofiles_dir = " + std::string(payload) + "\n";
        const auto res = vise::core::parse_core_config(ini);
        VISE_FUZZ_ASSERT("core_config_traversal", !res.ok, ini);

        const std::string vfs_raw = "common:/" + std::string(payload);
        std::string vfs_out;
        const bool vfs_ok = vise_vfs::normalize_vfs_path(vfs_raw, vfs_out);
        if (payload.find("..") != std::string_view::npos ||
            payload.find(':') != std::string_view::npos) {
            VISE_FUZZ_ASSERT("vfs_path_traversal", !vfs_ok && vfs_out.empty(), vfs_raw);
        }
    }

    // Verify menu_settings_detail::is_safe_settings_path rejects traversal & empty paths.
    VISE_FUZZ_ASSERT("menu_settings_path",
                     !vise_menu::menu_settings_detail::is_safe_settings_path({}),
                     "");
    VISE_FUZZ_ASSERT("menu_settings_path",
                     !vise_menu::menu_settings_detail::is_safe_settings_path(".."),
                     "..");
    VISE_FUZZ_ASSERT("menu_settings_path",
                     !vise_menu::menu_settings_detail::is_safe_settings_path("a/../b.json"),
                     "a/../b.json");

    // Pattern scanner exact 256-byte max, overlapping matches, and INT32_MIN/INT32_MAX RIP disp.
    {
        std::string max_pat;
        max_pat.reserve(256u * 3u);
        for (std::size_t i = 0u; i < 256u; ++i) {
            max_pat += (i % 2u == 0u) ? "90 " : "?? ";
        }
        const auto ok_256 = vise::core::parse_pattern(max_pat);
        VISE_FUZZ_ASSERT("pattern_scanner_256",
                         ok_256.error == vise::core::PatternError::none &&
                             ok_256.pattern.length == 256u,
                         max_pat);

        // Overlapping hits: "AA AA" in {0xAA, 0xAA, 0xAA, 0xAA} -> 3 overlapping hits at 0, 1, 2.
        const auto ov_pat = vise::core::parse_pattern("AA AA");
        VISE_FUZZ_ASSERT("pattern_scanner_overlap",
                         ov_pat.error == vise::core::PatternError::none,
                         "AA AA");
        const std::array<std::byte, 4u> hay = {
            std::byte{0xAA}, std::byte{0xAA}, std::byte{0xAA}, std::byte{0xAA}};
        std::array<std::size_t, 2u> trunc_out{};
        const std::size_t hits = vise::core::scan_all_patterns(hay, ov_pat.pattern, trunc_out);
        VISE_FUZZ_ASSERT("pattern_scanner_overlap",
                         hits == 3u && trunc_out[0] == 0u && trunc_out[1] == 1u,
                         "AA AA");

        // INT32_MIN (0x80000000) and INT32_MAX (0x7FFFFFFF) displacements must not UB.
        const std::array<std::byte, 8u> int32_min_code = {
            std::byte{0x48}, std::byte{0x8B}, std::byte{0x05},
            std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x80},
            std::byte{0x90}};
        VISE_FUZZ_ASSERT(
            "pattern_scanner_rip_min",
            !vise::core::resolve_rip_relative(int32_min_code, 0u, 3u, 7u).has_value(),
            "int32_min");

        const std::array<std::byte, 8u> int32_max_code = {
            std::byte{0x48}, std::byte{0x8B}, std::byte{0x05},
            std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0x7F},
            std::byte{0x90}};
        VISE_FUZZ_ASSERT(
            "pattern_scanner_rip_max",
            !vise::core::resolve_rip_relative(int32_max_code, 0u, 3u, 7u).has_value(),
            "int32_max");
    }

    // Code locator > locator_max_steps and duplicate step names must be rejected by check_locator.
    {
        std::vector<vise::core::LocatorStep> too_many(vise::core::locator_max_steps + 1u);
        for (std::size_t i = 0u; i < too_many.size(); ++i) {
            too_many[i].name = "s" + std::to_string(i);
            too_many[i].scan = "90 90";
        }
        VISE_FUZZ_ASSERT("code_locator_limit",
                         !vise::core::check_locator(too_many).empty(),
                         "too_many_steps");

        std::vector<vise::core::LocatorStep> dup_names(2u);
        dup_names[0].name = "dup";
        dup_names[0].scan = "90";
        dup_names[1].name = "dup";
        dup_names[1].scan = "90";
        VISE_FUZZ_ASSERT("code_locator_dup",
                         !vise::core::check_locator(dup_names).empty(),
                         "dup_names");
    }

    // Valid minimal PE32+ header must inspect cleanly and produce the .text executable range.
    {
        const auto pe = make_valid_minimal_pe64();
        const auto pe_span = as_byte_span(pe);
        const auto id = vise::core::inspect_pe_header(pe_span);
        VISE_FUZZ_ASSERT("pe_valid",
                         id.has_value() && id->machine == 0x8664u &&
                             id->image_size == 0x4000u && id->coff_timestamp == 0x67001234u,
                         "valid_pe64");
        const auto ranges = vise::core::executable_code_ranges(pe_span, id->image_size);
        VISE_FUZZ_ASSERT("pe_valid",
                         ranges.size() == 1u && ranges[0].rva == 0x1000u &&
                             ranges[0].size == 0x1000u,
                         "valid_pe64_ranges");
    }

    // FaultReport with completely non-NUL-terminated 128-byte module_name must not overread.
    {
        vise::core::FaultReport rep{};
        rep.faulted = true;
        rep.exception_code = 0xC0000005u;
        rep.has_access_info = true;
        rep.access_type = vise::core::fault_access_write;
        rep.fault_ip = 0x7FF600001234ull;
        rep.fault_addr = 0xDEADBEEFull;
        rep.module_rva = 0x1234ull;
        rep.module_name.fill('X');
        std::array<char, 32u> tiny{};
        const std::size_t n =
            vise::core::format_fault_report_into(rep, tiny.data(), tiny.size());
        VISE_FUZZ_ASSERT("fault_report_non_nul",
                         n < tiny.size() && tiny[n] == '\0',
                         "non_nul_module_name");
    }
}

} // namespace

int main(int argc, char** argv)
{
    uint64_t seed = 0x56495345F0222026ull; // "VISE" + 2026
    std::size_t iterations = 16000u;       // 1,000 mutations per target across 16 targets

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--seed" && i + 1 < argc) {
            seed = std::strtoull(argv[++i], nullptr, 0);
        } else if (arg.starts_with("--seed=")) {
            seed = std::strtoull(argv[i] + 7, nullptr, 0);
        } else if (arg == "--iterations" && i + 1 < argc) {
            iterations = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 0));
        } else if (arg.starts_with("--iterations=")) {
            iterations = static_cast<std::size_t>(std::strtoull(argv[i] + 13, nullptr, 0));
        }
    }

    const auto t0 = std::chrono::steady_clock::now();

    run_targeted_adversarial_vectors();

    const auto corpus = build_seed_corpus();

    // Phase 1: Run every seed against every target unmodified.
    for (const auto& seed_bytes : corpus) {
        for (TargetFn fn : kTargets) {
            fn(seed_bytes);
        }
    }

    // Phase 2: Deterministic PRNG mutation loop across all 16 parser & utility targets.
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

    // Phase 3: Exercise the unified libFuzzer-compatible dispatch entrypoint too.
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

    std::printf("vise_parser_fuzz_tests: PASS (seed=0x%016llX, targets=%zu, seeds=%zu, "
                "mutations=%zu, elapsed=%lld ms)\n",
                static_cast<unsigned long long>(seed),
                kTargets.size(),
                corpus.size(),
                iterations,
                static_cast<long long>(elapsed_ms));
    return 0;
}

#endif // VISE_LIBFUZZER
