#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#  if defined(__GLIBC__)
#    include <link.h>
#  endif
#endif

class OfflineModule {
public:
    explicit OfflineModule(const std::filesystem::path& file, bool shadow = false)
        : path_(file), shadow_(shadow)
    {
        if (path_.empty()) {
            error_message_ = "module path is empty";
            return;
        }
        std::filesystem::path load_path = path_;
        if (!load_path.empty() && !load_path.is_absolute()) {
            std::error_code ec;
            const auto resolved = std::filesystem::absolute(load_path, ec);
            if (!ec && !resolved.empty())
                load_path = resolved;
        }
#ifdef _WIN32
        const auto source_dir = shadow ? load_path.parent_path().parent_path()
                                       : std::filesystem::path{};
        const auto cookie = shadow ? AddDllDirectory(source_dir.c_str()) : nullptr;
        DWORD prior_mode = 0;
        const BOOL restore_error_mode = SetThreadErrorMode(
            GetThreadErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &prior_mode);
        module_ = LoadLibraryExW(load_path.c_str(), nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                 LOAD_LIBRARY_SEARCH_SYSTEM32 |
                                 (cookie ? LOAD_LIBRARY_SEARCH_USER_DIRS : 0));
        const DWORD code = module_ ? ERROR_SUCCESS : GetLastError();
        if (restore_error_mode)
            SetThreadErrorMode(prior_mode, nullptr);
        if (cookie)
            RemoveDllDirectory(cookie);
        if (!module_) {
            error_code_ = static_cast<unsigned long>(code);
            std::array<char, 512> buffer{};
            const DWORD length = FormatMessageA(
                FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr,
                code,
                0,
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                nullptr);
            if (length > 0) {
                std::size_t size = static_cast<std::size_t>(length);
                while (size > 0 && (buffer[size - 1] == '\r' || buffer[size - 1] == '\n' ||
                                    buffer[size - 1] == ' ' || buffer[size - 1] == '\t')) {
                    --size;
                }
                error_message_.assign(buffer.data(), size);
            }
        }
#else
        dlerror();
        module_ = dlopen(load_path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!module_) {
            if (const char* message = dlerror())
                error_message_ = message;
        }
#endif
    }

    ~OfflineModule()
    {
#ifdef _WIN32
        if (module_)
            FreeLibrary(module_);
#else
        if (module_)
            dlclose(module_);
#endif
        if (shadow_) {
            std::error_code ec;
            std::filesystem::remove(path_, ec);
        }
    }

    OfflineModule(const OfflineModule&) = delete;
    OfflineModule& operator=(const OfflineModule&) = delete;

    bool loaded() const noexcept
    {
        return module_ != nullptr;
    }

    explicit operator bool() const noexcept
    {
        return loaded();
    }

    const std::filesystem::path& path() const noexcept
    {
        return path_;
    }

    unsigned long load_error_code() const noexcept
    {
        return error_code_;
    }

    const std::string& load_error_message() const noexcept
    {
        return error_message_;
    }

    template <typename Function>
    Function symbol(const char* name) const noexcept
    {
        if (!module_ || !name || name[0] == '\0')
            return nullptr;
#ifdef _WIN32
        return reinterpret_cast<Function>(
            GetProcAddress(module_, name));
#else
        dlerror();
        void* raw = dlsym(module_, name);
        Function fn = nullptr;
        static_assert(sizeof(Function) == sizeof(void*));
        std::memcpy(&fn, &raw, sizeof(fn));
        return fn;
#endif
    }

    template <typename Function>
    Function own_symbol(const char* name) const noexcept
    {
#if defined(__GLIBC__) && !defined(_WIN32)
        // dlsym also searches dependencies. Their entry points belong to
        // different sessions, even when they are visible through this handle.
        if (!module_ || !name || name[0] == '\0')
            return nullptr;
        void* raw = dlsym(module_, name);
        Dl_info info{};
        void* owner = nullptr;
        link_map* module_map = nullptr;
        if (!raw || !dladdr1(raw, &info, &owner, RTLD_DL_LINKMAP) ||
            dlinfo(module_, RTLD_DI_LINKMAP, &module_map) != 0 || owner != module_map) {
            return nullptr;
        }
        Function fn = nullptr;
        static_assert(sizeof(Function) == sizeof(raw));
        std::memcpy(&fn, &raw, sizeof(fn));
        return fn;
#else
        return symbol<Function>(name);
#endif
    }

private:
    std::filesystem::path path_;
#ifdef _WIN32
    HMODULE module_ = nullptr;
#else
    void* module_ = nullptr;
#endif
    unsigned long error_code_ = 0;
    std::string error_message_;
    bool shadow_;
};
