#include "stream_hook.hpp"

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#  define VISE_VFS_STREAM_WIN64 1
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#else
#  define VISE_VFS_STREAM_WIN64 0
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>

namespace vise_vfs {

const char* stream_hook_result_name(StreamHookInstallResult r) noexcept {
    switch (r) {
        case StreamHookInstallResult::Installed:             return "installed";
        case StreamHookInstallResult::AlreadyInstalled:      return "already_installed";
        case StreamHookInstallResult::GameImageNotFound:     return "game_image_not_found";
        case StreamHookInstallResult::RawStreamerNotReady:   return "raw_streamer_not_ready";
        case StreamHookInstallResult::PrologueMismatch:      return "prologue_mismatch";
        case StreamHookInstallResult::TrampolineAllocFailed: return "trampoline_alloc_failed";
        case StreamHookInstallResult::ProtectFailed:         return "protect_failed";
        case StreamHookInstallResult::UnsupportedPlatform:   return "unsupported_platform";
        default:                                             return "unknown";
    }
}

namespace {

void set_detail_msg(std::string* out_detail, const char* msg) noexcept {
    if (out_detail == nullptr || msg == nullptr) {
        return;
    }
    try {
        *out_detail = msg;
    } catch (...) {
    }
}

#if VISE_VFS_STREAM_WIN64

// Verified GTA VI Xbox Series 1.0.2.1 (game_scarlett_master.exe) fingerprint & RVAs.
constexpr DWORD kScarlettImageSize = 0x0B06D000u;
constexpr DWORD kScarlettTimestamp = 0x6AF783D4u;

constexpr uintptr_t kRvaRawStreamerInstancePtr      = 0x07BC7FC0u; // RawStreamer* global
constexpr uintptr_t kRvaRawStreamerVtable           = 0x0631CDD0u; // RawStreamer primary vtable
constexpr uintptr_t kRvaFiCollectionRegistryPtr     = 0x098D4B30u; // fiCollection registry global ptr
constexpr uintptr_t kRvaGetCollection               = 0x04EFC9F0u; // fiCollection::GetCollection
constexpr uintptr_t kRvaRegisterStreamingFile       = 0x0258E220u; // strPackfileManager::RegisterStreamingFile
constexpr uintptr_t kRvaRegisterStreamingFileResume = 0x0258E230u; // +0x10 (49 89 CE ...)
constexpr uintptr_t kRvaGetStreamingModuleByTypeId  = 0x055AEC90u;
constexpr uintptr_t kRvaMakeStrIndex                = 0x04D9EDB0u;
constexpr uintptr_t kRvaIsLoaded                    = 0x04E51F40u;
constexpr uintptr_t kRvaSetObjectHandle             = 0x05561790u;
constexpr uintptr_t kRvaSetResourceFlag             = 0x055AEC40u;

// RawStreamer / fiCollection shared virtual table byte offsets.
constexpr std::size_t kVtableOffGetEntryIndex   = 0x2A8u;
constexpr std::size_t kVtableOffGetHash32       = 0x2B0u;
constexpr std::size_t kVtableOffGetHash64       = 0x2B8u;
constexpr std::size_t kVtableOffGetFileTypeId   = 0x2C0u;
constexpr std::size_t kVtableOffIsResource      = 0x308u;
constexpr std::size_t kRawStreamerProbeSlots    = 100u; // 0x320 bytes (covers through +0x318)

// strStreamingModule field & vtable byte offsets.
constexpr std::size_t kModOffBaseIndex          = 0x08u;
constexpr std::size_t kModVtableOffFindSlot     = 0x10u;
constexpr std::size_t kModVtableOffUsesHash64   = 0xC8u;
constexpr uint32_t kLookupKindHash32            = 3u;
constexpr uint32_t kLookupKindHash64            = 4u;

// Exact 16-byte position-independent prologue at RVA 0x0258E220 (zero RIP-relative ops):
//   push r15; push r14; push r13; push r12; push rsi; push rdi; push rbp; push rbx; sub rsp, 0x48
constexpr std::array<uint8_t, 16u> kExpectedRegisterPrologue = {
    0x41u, 0x57u, 0x41u, 0x56u, 0x41u, 0x55u, 0x41u, 0x54u,
    0x56u, 0x57u, 0x55u, 0x53u, 0x48u, 0x83u, 0xECu, 0x48u
};

struct StreamingLookupKey {
    uint32_t kind; // 3 = hash32, 4 = hash64
    uint32_t pad;
    uint64_t hash;
};
static_assert(sizeof(StreamingLookupKey) == 16u, "StreamingLookupKey must be 16 bytes");

using GetEntryIndexFn         = uint16_t (*)(void* self, const char* filename);
using GetHash32Fn             = uint32_t (*)(void* self, uint32_t handle);
using GetHash64Fn             = uint64_t (*)(void* self, uint32_t handle);
using GetFileTypeIdFn         = uint32_t (*)(void* self, uint32_t handle);
using IsResourceFn            = uint8_t  (*)(void* self, uint32_t handle);
using GetCollectionFn         = void*    (*)(void* registry, uint32_t handle);
using RegisterStreamingFileFn = uint32_t* (*)(uint32_t* out_str_index, uint32_t handle);
using GetStreamingModuleFn    = void*    (*)(uint32_t type_id);
using ModUsesHash64Fn         = uint8_t  (*)(void* mod);
using ModFindSlotFn           = void     (*)(void* mod, uint32_t* out_local_idx, const StreamingLookupKey* key);
using MakeStrIndexFn          = uint32_t* (*)(uint32_t base_index, uint32_t* out_str_index, uint32_t local_idx);
using IsLoadedFn              = uint8_t  (*)(uint32_t str_index);
using SetObjectHandleFn       = void     (*)(uint32_t* str_index, uint32_t handle);
using SetResourceFlagFn       = void     (*)(uint32_t str_index, uint8_t is_resource);

struct StreamHookState {
    std::atomic<bool> installed{false};
    std::atomic<uint32_t> in_flight{0u};
    uintptr_t game_base = 0u;
    void* patch_addr = nullptr;
    void* trampoline = nullptr;
    std::array<uint8_t, 16u> saved_bytes{};

    RegisterStreamingFileFn original_register = nullptr;
    GetCollectionFn fn_get_collection = nullptr;
    GetStreamingModuleFn fn_get_module = nullptr;
    MakeStrIndexFn fn_make_str_index = nullptr;
    IsLoadedFn fn_is_loaded = nullptr;
    SetObjectHandleFn fn_set_object_handle = nullptr;
    SetResourceFlagFn fn_set_resource_flag = nullptr;

    StreamIndex* index = nullptr;
    StreamLogFn log_fn = nullptr;
    void* log_user = nullptr;
};

StreamHookState g_stream_hook{};

template <typename Fn>
Fn addr_to_fn(uintptr_t addr) noexcept {
    Fn fn = nullptr;
    static_assert(sizeof(Fn) == sizeof(uintptr_t), "Function pointer size mismatch");
    std::memcpy(&fn, &addr, sizeof(fn));
    return fn;
}

template <typename Fn>
Fn vtable_slot_fn(uintptr_t vtable_addr, std::size_t byte_offset) noexcept {
    uintptr_t slot_addr = 0u;
    std::memcpy(&slot_addr, reinterpret_cast<const void*>(vtable_addr + byte_offset), sizeof(slot_addr));
    return addr_to_fn<Fn>(slot_addr);
}

bool is_readable_region(uintptr_t addr, size_t bytes) noexcept {
    if (addr == 0u || bytes == 0u || addr > std::numeric_limits<uintptr_t>::max() - bytes) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) {
        return false;
    }
    const uintptr_t region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (addr + bytes) <= region_end;
}

bool safe_read_bytes(uintptr_t addr, void* dst, size_t len) noexcept {
    if (!is_readable_region(addr, len)) {
        return false;
    }
#if defined(_MSC_VER)
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    std::memcpy(dst, reinterpret_cast<const void*>(addr), len);
    return true;
#endif
}

bool safe_read_ptr(uintptr_t addr, uintptr_t& out) noexcept {
    out = 0u;
    return safe_read_bytes(addr, &out, sizeof(out));
}

bool safe_read_u32(uintptr_t addr, uint32_t& out) noexcept {
    out = 0u;
    return safe_read_bytes(addr, &out, sizeof(out));
}

bool match_scarlett_image_at(uintptr_t base) noexcept {
    IMAGE_DOS_HEADER dos{};
    if (!safe_read_bytes(base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    if (dos.e_lfanew <= 0 || dos.e_lfanew > 0x4000) {
        return false;
    }
    IMAGE_NT_HEADERS64 nt{};
    if (!safe_read_bytes(base + static_cast<uintptr_t>(dos.e_lfanew), &nt, sizeof(nt))) {
        return false;
    }
    if (nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    return nt.OptionalHeader.SizeOfImage == kScarlettImageSize &&
           nt.FileHeader.TimeDateStamp == kScarlettTimestamp;
}

uintptr_t find_scarlett_game_base() noexcept {
    constexpr uintptr_t kDefaultBase = 0x140000000ULL;
    if (match_scarlett_image_at(kDefaultBase)) {
        return kDefaultBase;
    }

    uintptr_t cursor = 0x10000u;
    constexpr uintptr_t kMaxUserAddr = 0x00007FFFFFFF0000ULL;
    while (cursor < kMaxUserAddr) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi))) {
            break;
        }
        const uintptr_t region_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t next = region_base + mbi.RegionSize;
        if (next <= cursor) {
            break;
        }
        if (mbi.State == MEM_COMMIT &&
            reinterpret_cast<uintptr_t>(mbi.AllocationBase) == region_base &&
            (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0u) {
            if (match_scarlett_image_at(region_base)) {
                return region_base;
            }
        }
        cursor = next;
    }
    return 0u;
}

void write_abs_jmp16(uint8_t* dst, uintptr_t target) noexcept {
    // FF 25 00 00 00 00 <u64> 90 90  (16 bytes exact)
    dst[0] = 0xFFu;
    dst[1] = 0x25u;
    dst[2] = 0x00u;
    dst[3] = 0x00u;
    dst[4] = 0x00u;
    dst[5] = 0x00u;
    const uint64_t addr64 = static_cast<uint64_t>(target);
    std::memcpy(dst + 6u, &addr64, sizeof(addr64));
    dst[14] = 0x90u;
    dst[15] = 0x90u;
}

bool read_verified_raw_streamer(uintptr_t game_base,
                                void*& out_instance,
                                uintptr_t& out_vtable) noexcept {
    out_instance = nullptr;
    out_vtable = 0u;
    if (game_base == 0u) {
        return false;
    }

    uintptr_t inst_addr = 0u;
    if (!safe_read_ptr(game_base + kRvaRawStreamerInstancePtr, inst_addr) || inst_addr == 0u) {
        return false;
    }

    uintptr_t observed_vt = 0u;
    const uintptr_t expected_vt = game_base + kRvaRawStreamerVtable;
    if (!safe_read_ptr(inst_addr, observed_vt) || observed_vt != expected_vt) {
        return false;
    }

    std::array<uintptr_t, kRawStreamerProbeSlots> vt_probe{};
    if (!safe_read_bytes(expected_vt, vt_probe.data(), sizeof(vt_probe))) {
        return false;
    }

    out_instance = reinterpret_cast<void*>(inst_addr);
    out_vtable = expected_vt;
    return true;
}

// Pure-POD SEH helpers (no C++ objects with destructors so MSVC __try compiles cleanly).

bool seh_bind_raw_file(void* raw_streamer,
                       uintptr_t raw_vtable,
                       const char* local_utf8_path,
                       uint16_t* out_raw_idx,
                       StreamAssetMeta* out_meta) noexcept {
    *out_raw_idx = kInvalidRawEntryIndex;
    *out_meta = StreamAssetMeta{};
    if (raw_streamer == nullptr || raw_vtable == 0u || local_utf8_path == nullptr) {
        return false;
    }

    auto fn_get_entry_idx = vtable_slot_fn<GetEntryIndexFn>(raw_vtable, kVtableOffGetEntryIndex);
    auto fn_get_hash32    = vtable_slot_fn<GetHash32Fn>(raw_vtable, kVtableOffGetHash32);
    auto fn_get_hash64    = vtable_slot_fn<GetHash64Fn>(raw_vtable, kVtableOffGetHash64);
    auto fn_get_type_id   = vtable_slot_fn<GetFileTypeIdFn>(raw_vtable, kVtableOffGetFileTypeId);
    auto fn_is_resource   = vtable_slot_fn<IsResourceFn>(raw_vtable, kVtableOffIsResource);

    if (fn_get_entry_idx == nullptr || fn_get_hash32 == nullptr ||
        fn_get_hash64 == nullptr || fn_get_type_id == nullptr || fn_is_resource == nullptr) {
        return false;
    }

#if defined(_MSC_VER)
    __try {
#endif
        const uint16_t raw_idx = fn_get_entry_idx(raw_streamer, local_utf8_path);
        *out_raw_idx = raw_idx;
        if (raw_idx == kInvalidRawEntryIndex) {
            return true;
        }
        const uint32_t raw_handle = static_cast<uint32_t>(raw_idx);
        out_meta->file_type_id = fn_get_type_id(raw_streamer, raw_handle);
        if (out_meta->file_type_id >= kInvalidFileTypeId) {
            return true;
        }
        out_meta->hash32 = fn_get_hash32(raw_streamer, raw_handle);
        out_meta->hash64 = fn_get_hash64(raw_streamer, raw_handle);
        out_meta->is_resource = (fn_is_resource(raw_streamer, raw_handle) != 0u);
        return true;
#if defined(_MSC_VER)
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_raw_idx = kInvalidRawEntryIndex;
        *out_meta = StreamAssetMeta{};
        return false;
    }
#endif
}

bool seh_query_collection_asset(GetCollectionFn fn_get_collection,
                                uintptr_t reg_ptr_addr,
                                uint32_t handle,
                                StreamAssetMeta* out_meta) noexcept {
    *out_meta = StreamAssetMeta{};
    if (fn_get_collection == nullptr || reg_ptr_addr == 0u) {
        return false;
    }

    uintptr_t reg_addr = 0u;
    if (!safe_read_ptr(reg_ptr_addr, reg_addr) || reg_addr == 0u) {
        return false;
    }

#if defined(_MSC_VER)
    __try {
#endif
        void* col = fn_get_collection(reinterpret_cast<void*>(reg_addr), handle);
        if (col == nullptr) {
            return false;
        }
        uintptr_t col_vt = 0u;
        std::memcpy(&col_vt, col, sizeof(col_vt));
        if (col_vt == 0u) {
            return false;
        }
        auto fn_get_type_id = vtable_slot_fn<GetFileTypeIdFn>(col_vt, kVtableOffGetFileTypeId);
        auto fn_get_hash32  = vtable_slot_fn<GetHash32Fn>(col_vt, kVtableOffGetHash32);
        auto fn_get_hash64  = vtable_slot_fn<GetHash64Fn>(col_vt, kVtableOffGetHash64);
        if (fn_get_type_id == nullptr || fn_get_hash32 == nullptr || fn_get_hash64 == nullptr) {
            return false;
        }

        const uint32_t type_id = fn_get_type_id(col, handle);
        if (type_id >= kInvalidFileTypeId) {
            return false;
        }
        out_meta->file_type_id = type_id;
        out_meta->hash32 = fn_get_hash32(col, handle);
        out_meta->hash64 = fn_get_hash64(col, handle);
        return true;
#if defined(_MSC_VER)
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_meta = StreamAssetMeta{};
        return false;
    }
#endif
}

bool seh_find_existing_slot(GetStreamingModuleFn fn_get_module,
                            MakeStrIndexFn fn_make_str_index,
                            uint32_t file_type_id,
                            uint32_t hash32,
                            uint64_t hash64,
                            uint32_t* out_local_idx,
                            uint32_t* out_str_index) noexcept {
    *out_local_idx = kInvalidLocalSlot;
    *out_str_index = kInvalidStrIndex;
    if (fn_get_module == nullptr || fn_make_str_index == nullptr) {
        return false;
    }

#if defined(_MSC_VER)
    __try {
#endif
        void* mod = fn_get_module(file_type_id);
        if (mod == nullptr) {
            return false;
        }
        const uintptr_t mod_addr = reinterpret_cast<uintptr_t>(mod);
        uintptr_t mod_vt = 0u;
        uint32_t base_index = 0u;
        if (!safe_read_ptr(mod_addr, mod_vt) || mod_vt == 0u ||
            !safe_read_u32(mod_addr + kModOffBaseIndex, base_index)) {
            return false;
        }

        auto fn_uses_hash64 = vtable_slot_fn<ModUsesHash64Fn>(mod_vt, kModVtableOffUsesHash64);
        auto fn_find_slot   = vtable_slot_fn<ModFindSlotFn>(mod_vt, kModVtableOffFindSlot);
        if (fn_uses_hash64 == nullptr || fn_find_slot == nullptr) {
            return false;
        }

        const uint8_t uses_hash64 = fn_uses_hash64(mod);
        StreamingLookupKey key{};
        if (uses_hash64 != 0u) {
            key.kind = kLookupKindHash64;
            key.pad = 0u;
            key.hash = hash64;
        } else {
            key.kind = kLookupKindHash32;
            key.pad = 0u;
            key.hash = static_cast<uint64_t>(hash32);
        }

        uint32_t local_idx = kInvalidLocalSlot;
        fn_find_slot(mod, &local_idx, &key);
        *out_local_idx = local_idx;

        if (local_idx != kInvalidLocalSlot) {
            uint32_t str_index = kInvalidStrIndex;
            (void)fn_make_str_index(base_index, &str_index, local_idx);
            *out_str_index = str_index;
        }
        return true;
#if defined(_MSC_VER)
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_local_idx = kInvalidLocalSlot;
        *out_str_index = kInvalidStrIndex;
        return false;
    }
#endif
}

bool seh_check_is_loaded(IsLoadedFn fn_is_loaded,
                         uint32_t str_index,
                         bool* out_loaded) noexcept {
    *out_loaded = true; // Fail closed: never risk mutating an asset if check fails
    if (fn_is_loaded == nullptr) {
        return false;
    }
#if defined(_MSC_VER)
    __try {
#endif
        *out_loaded = (fn_is_loaded(str_index) != 0u);
        return true;
#if defined(_MSC_VER)
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_loaded = true;
        return false;
    }
#endif
}

bool seh_register_addon(RegisterStreamingFileFn fn_original_register,
                        uint32_t raw_handle,
                        uint32_t* out_str_index) noexcept {
    *out_str_index = kInvalidStrIndex;
    if (fn_original_register == nullptr) {
        return false;
    }
#if defined(_MSC_VER)
    __try {
#endif
        uint32_t str_idx = kInvalidStrIndex;
        (void)fn_original_register(&str_idx, raw_handle);
        *out_str_index = str_idx;
        return true;
#if defined(_MSC_VER)
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_str_index = kInvalidStrIndex;
        return false;
    }
#endif
}

bool seh_replace_object_handle(SetObjectHandleFn fn_set_handle,
                               SetResourceFlagFn fn_set_resource,
                               uint32_t str_index,
                               uint32_t raw_handle,
                               uint8_t is_resource) noexcept {
    if (fn_set_handle == nullptr || fn_set_resource == nullptr) {
        return false;
    }
#if defined(_MSC_VER)
    __try {
#endif
        uint32_t idx_copy = str_index;
        fn_set_handle(&idx_copy, raw_handle);
        fn_set_resource(str_index, is_resource);
        return true;
#if defined(_MSC_VER)
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#endif
}

void emit_stream_log(StreamLogFn log_fn,
                     void* log_user,
                     StreamEventKind kind,
                     const char* asset_path,
                     const char* detail) noexcept {
    if (log_fn == nullptr) {
        return;
    }
    try {
        log_fn(kind, asset_path, detail, log_user);
    } catch (...) {
    }
}

std::size_t bind_pending_entries_live(StreamIndex* index,
                                      uintptr_t game_base,
                                      StreamLogFn log_fn,
                                      void* log_user,
                                      std::size_t* out_failures = nullptr) noexcept {
    if (out_failures != nullptr) {
        *out_failures = 0u;
    }
    if (index == nullptr || game_base == 0u) {
        return 0u;
    }

    void* raw_streamer = nullptr;
    uintptr_t raw_vtable = 0u;
    if (!read_verified_raw_streamer(game_base, raw_streamer, raw_vtable)) {
        return 0u;
    }

    try {
        uint64_t gen = 0u;
        const auto snapshot = index->snapshot_entries(&gen);
        std::size_t bound_count = 0u;
        std::size_t fail_count = 0u;

        for (std::size_t i = 0u; i < snapshot.size(); ++i) {
            const auto& entry = snapshot[i];
            if (entry.state != StreamEntryState::Pending) {
                continue;
            }

            uint16_t raw_idx = kInvalidRawEntryIndex;
            StreamAssetMeta meta{};
            const bool call_ok = seh_bind_raw_file(
                raw_streamer, raw_vtable, entry.local_utf8_path.c_str(), &raw_idx, &meta);

            if (!call_ok || raw_idx == kInvalidRawEntryIndex ||
                meta.file_type_id >= kInvalidFileTypeId ||
                (meta.hash32 == 0u && meta.hash64 == 0u)) {
                index->mark_entry_state_if_generation(gen, i, StreamEntryState::Failed);
                index->record_bind_failure();
                ++fail_count;
                const char* reason = !call_ok
                                         ? "exception while querying RawStreamer"
                                         : (raw_idx == kInvalidRawEntryIndex
                                                ? "RawStreamer::GetEntryIndex returned 0xFFFF"
                                                : (meta.file_type_id >= kInvalidFileTypeId
                                                       ? "unknown RAGE streaming file type ID (0xFF)"
                                                       : "RawStreamer asset has zero hash32 and hash64"));
                emit_stream_log(log_fn, log_user, StreamEventKind::BindFailed,
                                entry.local_utf8_path.c_str(), reason);
                continue;
            }

            if (index->bind_entry_if_generation(
                    gen, i, raw_idx, meta.file_type_id, meta.hash32, meta.hash64, meta.is_resource)) {
                ++bound_count;
                char detail[128];
                std::snprintf(detail, sizeof(detail),
                              "rawIdx=%u typeId=%u rsc=%u",
                              static_cast<unsigned>(raw_idx),
                              static_cast<unsigned>(meta.file_type_id),
                              meta.is_resource ? 1u : 0u);
                emit_stream_log(log_fn, log_user, StreamEventKind::Bound,
                                entry.local_utf8_path.c_str(), detail);
            }
        }

        if (out_failures != nullptr) {
            *out_failures = fail_count;
        }
        return bound_count;
    } catch (...) {
        return 0u;
    }
}

uint32_t* register_streaming_file_detour(uint32_t* out_str_index, uint32_t handle) {
    struct InFlightGuard {
        std::atomic<uint32_t>& counter;
        explicit InFlightGuard(std::atomic<uint32_t>& c) noexcept : counter(c) {
            counter.fetch_add(1u, std::memory_order_acquire);
        }
        ~InFlightGuard() noexcept {
            counter.fetch_sub(1u, std::memory_order_release);
        }
    };

    InFlightGuard guard(g_stream_hook.in_flight);

    uint32_t effective_handle = handle;
    bool intercepted = false;
    std::size_t matched_entry_idx = 0u;
    uint64_t matched_gen = 0u;
    uint16_t matched_raw_idx = kInvalidRawEntryIndex;
    uint32_t matched_type_id = kInvalidFileTypeId;
    std::string matched_path;

    if (g_stream_hook.installed.load(std::memory_order_acquire) &&
        g_stream_hook.index != nullptr &&
        g_stream_hook.index->enabled() &&
        g_stream_hook.index->has_bound_entries()) {
        g_stream_hook.index->record_register_call();

        // Only intercept packfile handles (collectionId = handle >> 16 != 0).
        if ((handle >> 16u) != 0u) {
            try {
                StreamAssetMeta meta{};
                if (seh_query_collection_asset(
                        g_stream_hook.fn_get_collection,
                        g_stream_hook.game_base + kRvaFiCollectionRegistryPtr,
                        handle,
                        &meta)) {
                    if (g_stream_hook.index->lookup_override(
                            meta.file_type_id,
                            meta.hash32,
                            meta.hash64,
                            &matched_raw_idx,
                            &matched_entry_idx,
                            &matched_path,
                            &matched_gen) &&
                        matched_raw_idx != kInvalidRawEntryIndex) {
                        effective_handle = static_cast<uint32_t>(matched_raw_idx);
                        matched_type_id = meta.file_type_id;
                        intercepted = true;
                        g_stream_hook.index->mark_entry_state_if_generation(
                            matched_gen, matched_entry_idx, StreamEntryState::InterceptedAtMount);
                    }
                }
            } catch (...) {
                effective_handle = handle;
                intercepted = false;
            }
        }
    }

    uint32_t* result = g_stream_hook.original_register(out_str_index, effective_handle);

    if (intercepted && g_stream_hook.index != nullptr) {
        try {
            const uint32_t* idx_ptr = (out_str_index != nullptr) ? out_str_index : result;
            const uint32_t assigned_str_idx =
                (idx_ptr != nullptr) ? *idx_ptr : kInvalidStrIndex;
            g_stream_hook.index->mark_entry_state_if_generation(
                matched_gen, matched_entry_idx, StreamEntryState::InterceptedAtMount, assigned_str_idx);
            g_stream_hook.index->record_mount_intercept();

            char detail[160];
            std::snprintf(detail, sizeof(detail),
                          "mount intercept: rpfHandle=0x%08X -> rawIdx=%u (typeId=%u strIdx=%u)",
                          handle,
                          static_cast<unsigned>(matched_raw_idx),
                          static_cast<unsigned>(matched_type_id),
                          static_cast<unsigned>(assigned_str_idx));
            emit_stream_log(g_stream_hook.log_fn, g_stream_hook.log_user,
                            StreamEventKind::InterceptedAtMount,
                            matched_path.c_str(), detail);
        } catch (...) {
        }
    }

    return result;
}

#endif // VISE_VFS_STREAM_WIN64

} // namespace

StreamHook::~StreamHook() noexcept {
    uninstall();
}

StreamHookInstallResult StreamHook::install(StreamIndex* index,
                                            StreamLogFn log_fn,
                                            void* log_user,
                                            std::string* out_detail) noexcept {
#if !VISE_VFS_STREAM_WIN64
    (void)index;
    (void)log_fn;
    (void)log_user;
    set_detail_msg(out_detail, "Win64 host required for live RAGE9 RawStreamer/RegisterStreamingFile hook");
    return StreamHookInstallResult::UnsupportedPlatform;
#else
    if (g_stream_hook.installed.load(std::memory_order_acquire)) {
        return StreamHookInstallResult::AlreadyInstalled;
    }
    if (index == nullptr) {
        set_detail_msg(out_detail, "StreamIndex pointer is null");
        return StreamHookInstallResult::RawStreamerNotReady;
    }

    const uintptr_t base = find_scarlett_game_base();
    if (base == 0u) {
        set_detail_msg(out_detail, "GTA VI 1.0.2.1 (game_scarlett_master.exe) image not mapped yet");
        return StreamHookInstallResult::GameImageNotFound;
    }

    // Verify RawStreamer::sm_Instance singleton and vtable == base + 0x0631CDD0
    void* raw_streamer = nullptr;
    uintptr_t raw_vtable = 0u;
    if (!read_verified_raw_streamer(base, raw_streamer, raw_vtable)) {
        set_detail_msg(out_detail, "RawStreamer::sm_Instance not initialized yet (vtable 0x0631CDD0 check)");
        return StreamHookInstallResult::RawStreamerNotReady;
    }
    (void)raw_streamer;
    (void)raw_vtable;

    // Verify exact 16-byte position-independent prologue at RVA 0x0258E220
    const uintptr_t target_addr = base + kRvaRegisterStreamingFile;
    std::array<uint8_t, 16u> observed_prologue{};
    if (!safe_read_bytes(target_addr, observed_prologue.data(), observed_prologue.size()) ||
        observed_prologue != kExpectedRegisterPrologue) {
        set_detail_msg(out_detail, "strPackfileManager::RegisterStreamingFile prologue mismatch at RVA 0x0258E220");
        return StreamHookInstallResult::PrologueMismatch;
    }

    // Allocate 64-byte trampoline (RWX -> write 16 orig bytes + abs jmp to +0x10 -> RX)
    constexpr SIZE_T kTrampolineAllocSize = 64u;
    constexpr SIZE_T kTrampolineCodeSize = 32u;
    void* tramp = VirtualAlloc(nullptr, kTrampolineAllocSize,
                               MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (tramp == nullptr) {
        set_detail_msg(out_detail, "VirtualAlloc failed for RegisterStreamingFile trampoline");
        return StreamHookInstallResult::TrampolineAllocFailed;
    }

    auto* tramp_bytes = static_cast<uint8_t*>(tramp);
    std::memcpy(tramp_bytes, observed_prologue.data(), observed_prologue.size());
    write_abs_jmp16(tramp_bytes + 16u, base + kRvaRegisterStreamingFileResume);
    (void)FlushInstructionCache(GetCurrentProcess(), tramp, kTrampolineCodeSize);

    DWORD tramp_old_protect = 0u;
    if (!VirtualProtect(tramp, kTrampolineAllocSize, PAGE_EXECUTE_READ, &tramp_old_protect)) {
        (void)VirtualFree(tramp, 0u, MEM_RELEASE);
        set_detail_msg(out_detail, "VirtualProtect(RX) failed on RegisterStreamingFile trampoline");
        return StreamHookInstallResult::TrampolineAllocFailed;
    }

    g_stream_hook.game_base = base;
    g_stream_hook.patch_addr = reinterpret_cast<void*>(target_addr);
    g_stream_hook.trampoline = tramp;
    g_stream_hook.saved_bytes = observed_prologue;

    g_stream_hook.original_register    = addr_to_fn<RegisterStreamingFileFn>(reinterpret_cast<uintptr_t>(tramp));
    g_stream_hook.fn_get_collection    = addr_to_fn<GetCollectionFn>(base + kRvaGetCollection);
    g_stream_hook.fn_get_module        = addr_to_fn<GetStreamingModuleFn>(base + kRvaGetStreamingModuleByTypeId);
    g_stream_hook.fn_make_str_index    = addr_to_fn<MakeStrIndexFn>(base + kRvaMakeStrIndex);
    g_stream_hook.fn_is_loaded         = addr_to_fn<IsLoadedFn>(base + kRvaIsLoaded);
    g_stream_hook.fn_set_object_handle = addr_to_fn<SetObjectHandleFn>(base + kRvaSetObjectHandle);
    g_stream_hook.fn_set_resource_flag = addr_to_fn<SetResourceFlagFn>(base + kRvaSetResourceFlag);
    g_stream_hook.index = index;
    g_stream_hook.log_fn = log_fn;
    g_stream_hook.log_user = log_user;

    // Pre-bind all scanned mods/stream/ files into RawStreamer before arming the hook
    std::size_t bind_failures = 0u;
    const std::size_t bound_now = bind_pending_entries_live(
        index, base, log_fn, log_user, &bind_failures);

    DWORD old_protect = 0u;
    if (!VirtualProtect(g_stream_hook.patch_addr, g_stream_hook.saved_bytes.size(),
                        PAGE_EXECUTE_READWRITE, &old_protect)) {
        (void)VirtualFree(tramp, 0u, MEM_RELEASE);
        g_stream_hook.trampoline = nullptr;
        g_stream_hook.patch_addr = nullptr;
        g_stream_hook.original_register = nullptr;
        g_stream_hook.index = nullptr;
        g_stream_hook.log_fn = nullptr;
        g_stream_hook.log_user = nullptr;
        g_stream_hook.game_base = 0u;
        set_detail_msg(out_detail, "VirtualProtect(RWX) failed on strPackfileManager::RegisterStreamingFile");
        return StreamHookInstallResult::ProtectFailed;
    }

    uintptr_t detour_addr = 0u;
    auto detour_ptr = &register_streaming_file_detour;
    std::memcpy(&detour_addr, &detour_ptr, sizeof(detour_addr));

    g_stream_hook.installed.store(true, std::memory_order_release);
    write_abs_jmp16(static_cast<uint8_t*>(g_stream_hook.patch_addr), detour_addr);
    (void)FlushInstructionCache(GetCurrentProcess(),
                                g_stream_hook.patch_addr,
                                g_stream_hook.saved_bytes.size());

    DWORD restore_unused = 0u;
    (void)VirtualProtect(g_stream_hook.patch_addr, g_stream_hook.saved_bytes.size(),
                         old_protect, &restore_unused);

    if (out_detail != nullptr) {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "hooked strPackfileManager::RegisterStreamingFile (RVA 0x0258E220); bound %zu stream file(s) (%zu failed)",
                      bound_now, bind_failures);
        set_detail_msg(out_detail, buf);
    }
    return StreamHookInstallResult::Installed;
#endif
}

StreamSyncSummary StreamHook::sync_pending_on_main_thread(StreamIndex* index,
                                                          StreamLogFn log_fn,
                                                          void* log_user) noexcept {
    StreamSyncSummary summary{};
#if !VISE_VFS_STREAM_WIN64
    (void)index;
    (void)log_fn;
    (void)log_user;
    return summary;
#else
    if (!g_stream_hook.installed.load(std::memory_order_acquire) ||
        index == nullptr || !index->enabled()) {
        return summary;
    }

    StreamLogFn active_log_fn = (log_fn != nullptr) ? log_fn : g_stream_hook.log_fn;
    void* active_log_user = (log_fn != nullptr) ? log_user : g_stream_hook.log_user;

    // Step 1: bind any newly scanned Pending entries (e.g. after hot-rescan) into RawStreamer
    std::size_t bind_failures = 0u;
    summary.bound_now = bind_pending_entries_live(
        index, g_stream_hook.game_base, active_log_fn, active_log_user, &bind_failures);
    summary.failures += bind_failures;

    // Step 2: reconcile every BoundToRaw entry safely on the title thread
    try {
        uint64_t gen = 0u;
        const auto snapshot = index->snapshot_entries(&gen);
        for (std::size_t i = 0u; i < snapshot.size(); ++i) {
            const auto& entry = snapshot[i];
            if (entry.state != StreamEntryState::BoundToRaw ||
                entry.raw_entry_idx == kInvalidRawEntryIndex ||
                entry.file_type_id >= kInvalidFileTypeId) {
                continue;
            }

            uint32_t local_idx = kInvalidLocalSlot;
            uint32_t str_index = kInvalidStrIndex;
            if (!seh_find_existing_slot(
                    g_stream_hook.fn_get_module,
                    g_stream_hook.fn_make_str_index,
                    entry.file_type_id,
                    entry.hash32,
                    entry.hash64,
                    &local_idx,
                    &str_index)) {
                // Streaming module not initialized yet; keep BoundToRaw to retry on a later tick
                continue;
            }

            bool loaded = false;
            if (local_idx != kInvalidLocalSlot && str_index != kInvalidStrIndex) {
                if (!seh_check_is_loaded(g_stream_hook.fn_is_loaded, str_index, &loaded)) {
                    // Fail closed if IsLoaded check faulted
                    loaded = true;
                }
            }

            const StreamSyncPlan plan = plan_stream_sync(local_idx, str_index, loaded);

            if (plan.action == StreamSyncAction::RegisterAddon) {
                uint32_t new_str_index = kInvalidStrIndex;
                if (seh_register_addon(g_stream_hook.original_register,
                                       static_cast<uint32_t>(entry.raw_entry_idx),
                                       &new_str_index)) {
                    index->mark_entry_state_if_generation(
                        gen, i, StreamEntryState::RegisteredAddon, new_str_index);
                    index->record_addon_registered();
                    ++summary.addons_registered;

                    char detail[160];
                    std::snprintf(detail, sizeof(detail),
                                  "registered add-on: rawIdx=%u typeId=%u strIdx=%u",
                                  static_cast<unsigned>(entry.raw_entry_idx),
                                  static_cast<unsigned>(entry.file_type_id),
                                  static_cast<unsigned>(new_str_index));
                    emit_stream_log(active_log_fn, active_log_user,
                                    StreamEventKind::RegisteredAddon,
                                    entry.local_utf8_path.c_str(), detail);
                } else {
                    index->mark_entry_state_if_generation(gen, i, StreamEntryState::Failed);
                    ++summary.failures;
                    emit_stream_log(active_log_fn, active_log_user,
                                    StreamEventKind::SyncError,
                                    entry.local_utf8_path.c_str(),
                                    "exception during add-on RegisterStreamingFile");
                }
            } else if (plan.action == StreamSyncAction::ReplaceLate) {
                if (seh_replace_object_handle(g_stream_hook.fn_set_object_handle,
                                              g_stream_hook.fn_set_resource_flag,
                                              plan.str_index,
                                              static_cast<uint32_t>(entry.raw_entry_idx),
                                              entry.is_resource ? 1u : 0u)) {
                    index->mark_entry_state_if_generation(
                        gen, i, StreamEntryState::ReplacedLate, plan.str_index);
                    index->record_late_replacement();
                    ++summary.late_replacements;

                    char detail[160];
                    std::snprintf(detail, sizeof(detail),
                                  "late replacement: strIdx=%u -> rawIdx=%u (typeId=%u rsc=%u)",
                                  static_cast<unsigned>(plan.str_index),
                                  static_cast<unsigned>(entry.raw_entry_idx),
                                  static_cast<unsigned>(entry.file_type_id),
                                  entry.is_resource ? 1u : 0u);
                    emit_stream_log(active_log_fn, active_log_user,
                                    StreamEventKind::ReplacedLate,
                                    entry.local_utf8_path.c_str(), detail);
                } else {
                    index->mark_entry_state_if_generation(gen, i, StreamEntryState::Failed);
                    ++summary.failures;
                    emit_stream_log(active_log_fn, active_log_user,
                                    StreamEventKind::SyncError,
                                    entry.local_utf8_path.c_str(),
                                    "exception during SetObjectHandle/SetResourceFlag");
                }
            } else if (plan.action == StreamSyncAction::SkipLoaded) {
                index->mark_entry_state_if_generation(
                    gen, i, StreamEntryState::SkippedLoaded, plan.str_index);
                index->record_skipped_loaded();
                ++summary.skipped_loaded;

                char detail[160];
                std::snprintf(detail, sizeof(detail),
                              "already loaded in memory (strIdx=%u typeId=%u); skipped safely",
                              static_cast<unsigned>(plan.str_index),
                              static_cast<unsigned>(entry.file_type_id));
                emit_stream_log(active_log_fn, active_log_user,
                                StreamEventKind::SkippedLoaded,
                                entry.local_utf8_path.c_str(), detail);
            }
        }
    } catch (...) {
    }

    return summary;
#endif
}

void StreamHook::uninstall() noexcept {
#if VISE_VFS_STREAM_WIN64
    if (!g_stream_hook.installed.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    if (g_stream_hook.patch_addr != nullptr) {
        DWORD old_protect = 0u;
        if (VirtualProtect(g_stream_hook.patch_addr, g_stream_hook.saved_bytes.size(),
                           PAGE_EXECUTE_READWRITE, &old_protect)) {
            std::memcpy(g_stream_hook.patch_addr,
                        g_stream_hook.saved_bytes.data(),
                        g_stream_hook.saved_bytes.size());
            (void)FlushInstructionCache(GetCurrentProcess(),
                                        g_stream_hook.patch_addr,
                                        g_stream_hook.saved_bytes.size());
            DWORD restore_unused = 0u;
            (void)VirtualProtect(g_stream_hook.patch_addr, g_stream_hook.saved_bytes.size(),
                                 old_protect, &restore_unused);
        }
    }

    // Drain any in-flight RegisterStreamingFile detour calls (bounded wait)
    for (int i = 0; i < 200 && g_stream_hook.in_flight.load(std::memory_order_acquire) > 0u; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const bool drained = (g_stream_hook.in_flight.load(std::memory_order_acquire) == 0u);
    if (g_stream_hook.trampoline != nullptr && drained) {
        (void)VirtualFree(g_stream_hook.trampoline, 0u, MEM_RELEASE);
    }

    g_stream_hook.trampoline = nullptr;
    g_stream_hook.patch_addr = nullptr;
    if (drained) {
        g_stream_hook.original_register = nullptr;
    }
    g_stream_hook.fn_get_collection = nullptr;
    g_stream_hook.fn_get_module = nullptr;
    g_stream_hook.fn_make_str_index = nullptr;
    g_stream_hook.fn_is_loaded = nullptr;
    g_stream_hook.fn_set_object_handle = nullptr;
    g_stream_hook.fn_set_resource_flag = nullptr;
    g_stream_hook.index = nullptr;
    g_stream_hook.log_fn = nullptr;
    g_stream_hook.log_user = nullptr;
    g_stream_hook.game_base = 0u;
#endif
}

bool StreamHook::installed() const noexcept {
#if VISE_VFS_STREAM_WIN64
    return g_stream_hook.installed.load(std::memory_order_acquire);
#else
    return false;
#endif
}

uintptr_t StreamHook::game_image_base() const noexcept {
#if VISE_VFS_STREAM_WIN64
    return g_stream_hook.game_base;
#else
    return 0u;
#endif
}

} // namespace vise_vfs
