#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifndef CHECK
#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)
#endif

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#  define VISE_TEST_WIN64 1
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>

namespace hook_test {

struct CodePage {
    static constexpr std::size_t size = 4096u;
    uint8_t* bytes = nullptr;

    ~CodePage()
    {
        if (bytes != nullptr)
            (void)VirtualFree(bytes, 0, MEM_RELEASE);
    }

    bool allocate(void* address = nullptr)
    {
        bytes = static_cast<uint8_t*>(VirtualAlloc(address, 2u * size, MEM_COMMIT | MEM_RESERVE,
                                                   PAGE_EXECUTE_READWRITE));
        return bytes != nullptr;
    }

    bool protect(std::size_t offset, std::size_t count, DWORD protection) const
    {
        DWORD previous = 0;
        return VirtualProtect(bytes + offset, count, protection, &previous) != 0 &&
               FlushInstructionCache(GetCurrentProcess(), bytes + offset, count) != 0;
    }
};

inline bool write_code_byte(uint8_t* address, uint8_t value)
{
    DWORD previous = 0;
    CHECK(VirtualProtect(address, 1u, PAGE_EXECUTE_READWRITE, &previous) != 0);
    *address = value;
    DWORD ignored = 0;
    CHECK(VirtualProtect(address, 1u, previous, &ignored) != 0);
    CHECK(FlushInstructionCache(GetCurrentProcess(), address, 1u) != 0);
    return true;
}

inline DWORD WINAPI parked_thread(void*)
{
    return 0;
}

struct ParkedThread {
    HANDLE handle = nullptr;

    ~ParkedThread()
    {
        if (handle != nullptr) {
            (void)TerminateThread(handle, 0); // created suspended and never run
            (void)WaitForSingleObject(handle, INFINITE);
            (void)CloseHandle(handle);
        }
    }

    bool park_at(uint8_t* address)
    {
        handle = CreateThread(nullptr, 0, &parked_thread, nullptr, CREATE_SUSPENDED, nullptr);
        CHECK(handle != nullptr);
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        CHECK(GetThreadContext(handle, &context) != 0);
        context.Rip = reinterpret_cast<DWORD64>(address);
        CHECK(SetThreadContext(handle, &context) != 0);
        return true;
    }
};

template <typename Fn>
inline void* fn_ptr_to_void(Fn fn) noexcept
{
    void* out = nullptr;
    static_assert(sizeof(Fn) == sizeof(void*));
    std::memcpy(&out, &fn, sizeof(out));
    return out;
}

template <typename Fn>
inline Fn void_to_fn_ptr(void* ptr) noexcept
{
    Fn out = nullptr;
    static_assert(sizeof(Fn) == sizeof(void*));
    std::memcpy(&out, &ptr, sizeof(out));
    return out;
}

// Replaces an imported function pointer in this executable's IAT for the
// lifetime of the guard, so tests can inject Win32 API failures without
// adding test seams to production code.
struct IatOverride {
    using VirtualProtectFn = BOOL(WINAPI*)(LPVOID, SIZE_T, DWORD, PDWORD);

    std::array<void**, 4> slots{};
    std::array<void*, 4> originals{};
    std::size_t count = 0;
    VirtualProtectFn real_virtual_protect = nullptr;

    ~IatOverride()
    {
        restore();
    }

    template <typename Fn>
    bool install(const char* import_name, Fn replacement, Fn& out_original)
    {
        auto* const base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        if (base == nullptr)
            return false;
        const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return false;
        const auto* const nt =
            reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return false;
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (dir.VirtualAddress == 0u || dir.Size == 0u)
            return false;

        HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
        if (kernel32 == nullptr)
            return false;
        const auto vp_proc = GetProcAddress(kernel32, "VirtualProtect");
        if (vp_proc == nullptr)
            return false;
        std::memcpy(&real_virtual_protect, &vp_proc, sizeof(real_virtual_protect));

        void* const replacement_ptr = fn_ptr_to_void(replacement);
        const auto* desc =
            reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
        for (; desc->Name != 0u; ++desc) {
            if (desc->OriginalFirstThunk == 0u || desc->FirstThunk == 0u)
                continue;
            const auto* ilt =
                reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + desc->OriginalFirstThunk);
            auto* iat = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);
            for (; ilt->u1.AddressOfData != 0u; ++ilt, ++iat) {
                if (IMAGE_SNAP_BY_ORDINAL64(ilt->u1.Ordinal))
                    continue;
                const auto* by_name =
                    reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + ilt->u1.AddressOfData);
                if (std::strcmp(by_name->Name, import_name) != 0)
                    continue;
                if (count == slots.size()) {
                    restore();
                    return false;
                }
                void** target_slot = reinterpret_cast<void**>(&iat->u1.Function);
                void* saved = *target_slot;
                DWORD old_prot = 0;
                if (!real_virtual_protect(target_slot, sizeof(void*), PAGE_READWRITE, &old_prot)) {
                    restore();
                    return false;
                }
                *target_slot = replacement_ptr;
                DWORD ignored = 0;
                (void)real_virtual_protect(target_slot, sizeof(void*), old_prot, &ignored);
                slots[count] = target_slot;
                originals[count] = saved;
                ++count;
            }
        }
        if (count == 0u)
            return false;
        out_original = void_to_fn_ptr<Fn>(originals[0]);
        return true;
    }

    void restore() noexcept
    {
        if (real_virtual_protect == nullptr)
            return;
        for (std::size_t i = 0; i < count; ++i) {
            DWORD old_prot = 0;
            if (real_virtual_protect(slots[i], sizeof(void*), PAGE_READWRITE, &old_prot)) {
                *slots[i] = originals[i];
                DWORD ignored = 0;
                (void)real_virtual_protect(slots[i], sizeof(void*), old_prot, &ignored);
            }
        }
        count = 0;
    }
};

} // namespace hook_test

#else
#  define VISE_TEST_WIN64 0
#endif
