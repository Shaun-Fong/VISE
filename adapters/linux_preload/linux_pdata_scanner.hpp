#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace vise::linux_preload {

inline constexpr uint16_t pe_dos_signature = 0x5A4Du;
inline constexpr uint32_t pe_nt_signature = 0x00004550u;
inline constexpr uint16_t pe_optional_hdr64_magic = 0x020Bu;
inline constexpr uint32_t pe_directory_entry_exception = 3u;

struct PeRuntimeFunction {
    uint32_t begin_address = 0;
    uint32_t end_address = 0;
    uint32_t unwind_data = 0;
};

static_assert(sizeof(PeRuntimeFunction) == 12u);

struct PdataDirectoryInfo {
    uint32_t exception_rva = 0;
    uint32_t exception_size = 0;
    uint32_t image_size = 0;
};

struct DiscoveredNative {
    uint64_t hash = 0;
    uint32_t rva = 0;
};

// Portable PE64 header parser (zero <Windows.h> dependency) that extracts the
// IMAGE_DIRECTORY_ENTRY_EXCEPTION (.pdata) RVA, size, and OptionalHeader.SizeOfImage.
// Accepts either a PE header slice (e.g. first 4096 bytes) or a full mapped image.
std::optional<PdataDirectoryInfo> parse_pe64_pdata_directory(
    std::span<const uint8_t> image_bytes) noexcept;

// Inspects a GTA VI native handler stub starting at `entry` inside [image_begin, image_end):
//   1. Locates `cmp dword ptr [rcx+10h], 0` (83 79 10 00) within the first 64 bytes.
//   2. Follows `js short` (78 rel8) or `js near` (0F 88 rel32) to the hash-registration block.
//   3. Extracts `mov r64, imm64` (48/49 B8..BF <u64>) within 24 bytes of the branch target.
// When `expected_hash != 0`, succeeds only if the extracted hash equals `expected_hash`.
// When `expected_hash == 0`, succeeds for any non-zero extracted 64-bit hash.
bool extract_gta6_native_hash_from_stub(const uint8_t* entry,
                                        const uint8_t* image_begin,
                                        const uint8_t* image_end,
                                        uint64_t expected_hash,
                                        uint64_t& out_hash,
                                        const uint8_t* function_end = nullptr) noexcept;

// Span + RVA convenience overload of extract_gta6_native_hash_from_stub.
bool extract_gta6_native_hash_from_stub(std::span<const uint8_t> image_bytes,
                                        uint32_t entry_rva,
                                        uint64_t expected_hash,
                                        uint64_t& out_hash) noexcept;

// Walks the PE64 .pdata RUNTIME_FUNCTION table inside `image_bytes` and returns
// every native handler whose stub embeds a valid 64-bit GTA VI native hash.
std::vector<DiscoveredNative> scan_pdata_natives(std::span<const uint8_t> image_bytes);

} // namespace vise::linux_preload
