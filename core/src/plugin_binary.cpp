#include "plugin_binary.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <vector>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#elif defined(__linux__)
#  include <elf.h>
#endif

namespace vise::offline::detail {
namespace {

constexpr char entry_name[] = "vise_plugin_init";

class BinaryFile {
public:
    explicit BinaryFile(const std::filesystem::path& path)
#ifndef _WIN32
        : file_(path, std::ios::binary)
#endif
    {
#ifdef _WIN32
        file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER size{};
        if (file_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(file_, &size))
            return;
        size_ = static_cast<uint64_t>(size.QuadPart);
#else
        if (!file_)
            return;
        file_.seekg(0, std::ios::end);
        const auto size = file_.tellg();
        if (size < 0)
            return;
        size_ = static_cast<uint64_t>(size);
#endif
        open_ = true;
    }

    ~BinaryFile()
    {
#ifdef _WIN32
        if (file_ != INVALID_HANDLE_VALUE)
            CloseHandle(file_);
#endif
    }

    BinaryFile(const BinaryFile&) = delete;
    BinaryFile& operator=(const BinaryFile&) = delete;

    bool open() const noexcept { return open_; }
    uint64_t size() const noexcept { return size_; }

    template<typename T>
    bool read(uint64_t offset, T& value)
    {
        if (offset > size_ || sizeof(T) > size_ - offset)
            return false;
#ifdef _WIN32
        LARGE_INTEGER location{};
        location.QuadPart = static_cast<LONGLONG>(offset);
        constexpr auto bytes = static_cast<DWORD>(sizeof(T));
        DWORD read_count = 0;
        return SetFilePointerEx(file_, location, nullptr, FILE_BEGIN) &&
               ReadFile(file_, &value, bytes, &read_count, nullptr) && read_count == bytes;
#else
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(offset));
        return static_cast<bool>(file_.read(reinterpret_cast<char*>(&value), sizeof(T)));
#endif
    }

private:
#ifdef _WIN32
    HANDLE file_ = INVALID_HANDLE_VALUE;
#else
    std::ifstream file_;
#endif
    uint64_t size_ = 0;
    bool open_ = false;
};

#ifdef _WIN32
PluginBinary inspect(BinaryFile& file)
{
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 pe{};
    if (!file.read(0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        !file.read(static_cast<uint64_t>(dos.e_lfanew), pe) || pe.Signature != IMAGE_NT_SIGNATURE ||
        pe.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        pe.FileHeader.SizeOfOptionalHeader < sizeof(pe.OptionalHeader)) {
        return PluginBinary::invalid;
    }

    if (pe.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
        return PluginBinary::plain;
    const auto exports = pe.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (exports.VirtualAddress == 0)
        return PluginBinary::plain;

    std::vector<IMAGE_SECTION_HEADER> sections(pe.FileHeader.NumberOfSections);
    auto offset = static_cast<uint64_t>(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                  pe.FileHeader.SizeOfOptionalHeader;
    for (auto& section : sections) {
        if (!file.read(offset, section))
            return PluginBinary::invalid;
        offset += sizeof(section);
    }
    const auto read_rva = [&](uint64_t rva, auto& value) {
        if (rva < pe.OptionalHeader.SizeOfHeaders)
            return file.read(rva, value);
        for (const auto& section : sections) {
            if (rva < section.VirtualAddress)
                continue;
            const auto delta = rva - section.VirtualAddress;
            if (delta < section.SizeOfRawData && sizeof(value) <= section.SizeOfRawData - delta)
                return file.read(section.PointerToRawData + delta, value);
        }
        return false;
    };

    IMAGE_EXPORT_DIRECTORY table{};
    if (exports.Size < sizeof(table) || !read_rva(exports.VirtualAddress, table))
        return PluginBinary::invalid;
    // PE export names are sorted lexicographically by the linker.
    uint64_t first = 0;
    uint64_t end = table.NumberOfNames;
    while (first < end) {
        const auto mid = first + (end - first) / 2;
        DWORD name_rva = 0;
        char name[sizeof(entry_name)]{};
        if (!read_rva(table.AddressOfNames + mid * sizeof(name_rva), name_rva) ||
            !read_rva(name_rva, name)) {
            return PluginBinary::invalid;
        }
        const int order = std::strncmp(name, entry_name, sizeof(name));
        if (order == 0)
            return PluginBinary::sdk;
        if (order < 0)
            first = mid + 1;
        else
            end = mid;
    }
    return PluginBinary::plain;
}

#elif defined(__linux__)
PluginBinary inspect(BinaryFile& file)
{
    Elf64_Ehdr elf{};
    if (!file.read(0, elf) || std::memcmp(elf.e_ident, ELFMAG, SELFMAG) != 0 ||
        elf.e_ident[EI_CLASS] != ELFCLASS64 || elf.e_ident[EI_DATA] != ELFDATA2LSB ||
        elf.e_type != ET_DYN || elf.e_phentsize != sizeof(Elf64_Phdr) ||
        elf.e_phoff > file.size() || elf.e_phnum > (file.size() - elf.e_phoff) / sizeof(Elf64_Phdr)) {
        return PluginBinary::invalid;
    }

    // Use the loader's dynamic tables so stripped files without section headers work.
    std::vector<Elf64_Phdr> segments(elf.e_phnum);
    Elf64_Phdr dynamic{};
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (!file.read(elf.e_phoff + i * sizeof(Elf64_Phdr), segments[i]))
            return PluginBinary::invalid;
        if (segments[i].p_type == PT_DYNAMIC)
            dynamic = segments[i];
    }
    const auto to_offset = [&](uint64_t addr) -> std::optional<uint64_t> {
        for (const auto& segment : segments) {
            if (segment.p_type != PT_LOAD || addr < segment.p_vaddr || segment.p_offset > file.size())
                continue;
            const auto delta = addr - segment.p_vaddr;
            if (delta < segment.p_filesz && delta < file.size() - segment.p_offset)
                return segment.p_offset + delta;
        }
        return std::nullopt;
    };

    if (dynamic.p_offset > file.size() || dynamic.p_filesz > file.size() - dynamic.p_offset)
        return PluginBinary::invalid;
    uint64_t symtab = 0, strtab = 0, strsize = 0, sysv_hash = 0, gnu_hash = 0;
    for (uint64_t pos = 0; pos < dynamic.p_filesz / sizeof(Elf64_Dyn); ++pos) {
        Elf64_Dyn entry{};
        if (!file.read(dynamic.p_offset + pos * sizeof(entry), entry))
            return PluginBinary::invalid;
        if (entry.d_tag == DT_NULL)
            break;
        switch (entry.d_tag) {
        case DT_SYMTAB: symtab = entry.d_un.d_ptr; break;
        case DT_STRTAB: strtab = entry.d_un.d_ptr; break;
        case DT_STRSZ: strsize = entry.d_un.d_val; break;
        case DT_HASH: sysv_hash = entry.d_un.d_ptr; break;
        case DT_GNU_HASH: gnu_hash = entry.d_un.d_ptr; break;
        default: break;
        }
    }
    const auto symbols = to_offset(symtab);
    const auto strings = to_offset(strtab);
    if (symtab == 0 || strtab == 0 || !symbols || !strings || strsize > file.size() - *strings)
        return PluginBinary::invalid;

    const auto matches = [&](uint32_t index) {
        Elf64_Sym symbol{};
        char name[sizeof(entry_name)]{};
        if (index >= (file.size() - *symbols) / sizeof(symbol) ||
            !file.read(*symbols + uint64_t{index} * sizeof(symbol), symbol) ||
            symbol.st_shndx == SHN_UNDEF || symbol.st_name >= strsize ||
            sizeof(name) > strsize - symbol.st_name) {
            return false;
        }
        const auto binding = ELF64_ST_BIND(symbol.st_info);
        const auto visibility = ELF64_ST_VISIBILITY(symbol.st_other);
        return (binding == STB_GLOBAL || binding == STB_WEAK) &&
               (visibility == STV_DEFAULT || visibility == STV_PROTECTED) &&
               file.read(*strings + symbol.st_name, name) &&
               std::memcmp(name, entry_name, sizeof(name)) == 0;
    };

    if (gnu_hash != 0) {
        const auto base = to_offset(gnu_hash);
        std::array<uint32_t, 4> header{};
        if (!base || !file.read(*base, header) || header[0] == 0)
            return PluginBinary::invalid;
        const auto [bucket_count, first_symbol, bloom_count, bloom_shift] = header;
        static_cast<void>(bloom_shift);
        const auto buckets = *base + sizeof(header) + uint64_t{bloom_count} * sizeof(Elf64_Addr);
        const auto chains = buckets + uint64_t{bucket_count} * sizeof(uint32_t);
        uint32_t hash = 5381;
        for (const char ch : entry_name) {
            if (ch != '\0')
                hash = hash * 33u + static_cast<unsigned char>(ch);
        }
        uint32_t index = 0;
        if (!file.read(buckets + uint64_t{hash % bucket_count} * sizeof(index), index))
            return PluginBinary::invalid;
        if (index == 0)
            return PluginBinary::plain;
        if (index < first_symbol)
            return PluginBinary::invalid;
        for (; index < std::numeric_limits<uint32_t>::max(); ++index) {
            uint32_t value = 0;
            if (!file.read(chains + uint64_t{index - first_symbol} * sizeof(value), value))
                return PluginBinary::invalid;
            if ((value | 1u) == (hash | 1u) && matches(index))
                return PluginBinary::sdk;
            if ((value & 1u) != 0)
                return PluginBinary::plain;
        }
        return PluginBinary::invalid;
    }

    const auto base = to_offset(sysv_hash);
    std::array<uint32_t, 2> header{};
    if (sysv_hash == 0 || !base || !file.read(*base, header) ||
        header[1] > (file.size() - *symbols) / sizeof(Elf64_Sym)) {
        return PluginBinary::invalid;
    }
    for (uint32_t i = 1; i < header[1]; ++i) {
        if (matches(i))
            return PluginBinary::sdk;
    }
    return PluginBinary::plain;
}
#else
PluginBinary inspect(BinaryFile&)
{
    return PluginBinary::invalid;
}
#endif

} // namespace

PluginBinary inspect_plugin_binary(const std::filesystem::path& path)
{
    BinaryFile file(path);
    return file.open() ? inspect(file) : PluginBinary::unreadable;
}

} // namespace vise::offline::detail
