// VISE GameUI 原生桥（toast）与玩家状态文字变化播报。
//
// VISE 的原生插件 host API 没有 GameUI 入口；GameUI 的 C 表只交给 vise-luau。
// 这里不修改 core，也不挂钩任何函数：core 在加载插件前已经用
// make_game_ui_api(g_game_ui) 填好全局表，我们在 vise_core.dll 的数据区里找到
// 这张已初始化的 vise_gameui_api_v1 表，再在 script tick 线程调用它的
// notice_show(toast)。这样插件热重载、晚加载都不依赖 core 里保存的函数指针。

#include "ac_common.hpp"

#include <vise/game_ui.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

constexpr int kMaxImageSections = 96;
constexpr std::size_t kPageSize = 4096;
constexpr std::size_t kMaxToastBytes = 255;

struct SectionRange {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::uint32_t characteristics = 0;
};

struct CoreImage {
    std::uint8_t* base = nullptr;
    std::uint64_t end = 0;
    SectionRange sections[kMaxImageSections]{};
    int section_count = 0;
};

std::atomic<const vise_gameui_api_v1*> g_gameui_api{nullptr};
std::atomic<unsigned long long> g_gameui_toasts{0};
std::atomic<unsigned long long> g_gameui_failures{0};
std::atomic<bool> g_gameui_scan_logged{false};
std::atomic<bool> g_gameui_send_failure_logged{false};

// 只在 script tick 线程读写（poll_keymap_state -> gameui_note_state_text）。
std::string g_last_state_text;
bool g_state_text_seen = false;
// 上一条状态 toast 的 message id：发送新状态前取消它，避免快速切换时旧状态还挂在屏幕上。
std::uint32_t g_last_toast_id = 0;

bool parse_core_image(CoreImage& out) {
    HMODULE module = GetModuleHandleW(L"vise_core.dll");
    if (module == nullptr) {
        return false;
    }
    const auto* base = reinterpret_cast<const std::uint8_t*>(module);
    IMAGE_DOS_HEADER dos{};
    if (!read_mem(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    if (dos.e_lfanew <= 0 || dos.e_lfanew > 0x100000) {
        return false;
    }
    IMAGE_NT_HEADERS64 nt{};
    if (!read_mem(base + dos.e_lfanew, nt) || nt.Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    if (nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    if (nt.FileHeader.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64)) {
        return false;
    }
    const std::uint32_t image_size = nt.OptionalHeader.SizeOfImage;
    if (image_size == 0) {
        return false;
    }
    const std::uint16_t count = nt.FileHeader.NumberOfSections;
    if (count == 0 || count > kMaxImageSections) {
        return false;
    }
    const std::uint64_t section_table =
        static_cast<std::uint64_t>(dos.e_lfanew) + sizeof(std::uint32_t) +
        sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    out.base = const_cast<std::uint8_t*>(base);
    out.end = reinterpret_cast<std::uint64_t>(base) + image_size;
    out.section_count = 0;
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::uint64_t offset =
            section_table + static_cast<std::uint64_t>(i) * sizeof(IMAGE_SECTION_HEADER);
        if (offset + sizeof(IMAGE_SECTION_HEADER) > image_size) {
            return false;
        }
        IMAGE_SECTION_HEADER section{};
        if (!read_mem(base + offset, section)) {
            return false;
        }
        const std::uint64_t virtual_size = section.Misc.VirtualSize;
        const std::uint64_t raw_size = section.SizeOfRawData;
        std::uint64_t size = virtual_size > raw_size ? virtual_size : raw_size;
        if (size == 0 || section.VirtualAddress >= image_size) {
            continue;
        }
        const std::uint64_t begin =
            reinterpret_cast<std::uint64_t>(base) + section.VirtualAddress;
        if (begin >= out.end) {
            continue;
        }
        if (size > out.end - begin) {
            size = out.end - begin;
        }
        out.sections[out.section_count++] = {begin, begin + size, section.Characteristics};
    }
    return out.section_count > 0;
}

bool address_in_sections(const CoreImage& core, std::uintptr_t address,
                         std::uint32_t required_characteristics) {
    if (address == 0) {
        return false;
    }
    const std::uint64_t value = static_cast<std::uint64_t>(address);
    for (int i = 0; i < core.section_count; ++i) {
        const SectionRange& section = core.sections[i];
        if (value >= section.begin && value < section.end) {
            return (section.characteristics & required_characteristics) ==
                   required_characteristics;
        }
    }
    return false;
}

template <typename Function>
bool function_in_code(const CoreImage& core, Function function) {
    return function != nullptr &&
           address_in_sections(core, reinterpret_cast<std::uintptr_t>(function),
                               IMAGE_SCN_MEM_EXECUTE);
}

bool validate_candidate(const CoreImage& core, std::uintptr_t address) {
    vise_gameui_api_v1 api{};
    if (!read_guarded(reinterpret_cast<const void*>(address), &api, sizeof(api))) {
        return false;
    }
    if (api.size != sizeof(vise_gameui_api_v1) || api.version != VISE_GAMEUI_API_VERSION ||
        api.available > 1u || api.reserved != 0u) {
        return false;
    }
    const std::uint64_t ctx = reinterpret_cast<std::uint64_t>(api.ctx);
    const std::uint64_t base = reinterpret_cast<std::uint64_t>(core.base);
    if (ctx < base || ctx >= core.end) {
        return false;
    }
    return function_in_code(core, api.status) &&
           function_in_code(core, api.notice_show) &&
           function_in_code(core, api.notice_cancel) &&
           function_in_code(core, api.hud_show) &&
           function_in_code(core, api.hud_poll);
}

const vise_gameui_api_v1* scan_core_image(const CoreImage& core, bool writable_only) {
    std::uint8_t page[kPageSize]{};
    for (int i = 0; i < core.section_count; ++i) {
        const SectionRange& section = core.sections[i];
        if ((section.characteristics & IMAGE_SCN_MEM_READ) == 0 ||
            (section.characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) {
            continue;
        }
        if (writable_only && (section.characteristics & IMAGE_SCN_MEM_WRITE) == 0) {
            continue;
        }
        std::uint64_t cursor = (section.begin + 7u) & ~std::uint64_t{7u};
        while (cursor + 8u <= section.end) {
            const std::uint64_t page_end =
                (cursor & ~std::uint64_t{kPageSize - 1u}) + kPageSize;
            const std::uint64_t chunk_end = std::min(section.end, page_end);
            if (chunk_end <= cursor) {
                break;
            }
            const std::size_t chunk = static_cast<std::size_t>(chunk_end - cursor);
            if (read_guarded(reinterpret_cast<const void*>(cursor), page, chunk)) {
                for (std::size_t offset = 0; offset + 8u <= chunk; offset += 8u) {
                    std::uint32_t size = 0;
                    std::uint32_t version = 0;
                    std::memcpy(&size, page + offset, sizeof(size));
                    std::memcpy(&version, page + offset + sizeof(size), sizeof(version));
                    if (size != sizeof(vise_gameui_api_v1) ||
                        version != VISE_GAMEUI_API_VERSION) {
                        continue;
                    }
                    const std::uintptr_t candidate =
                        static_cast<std::uintptr_t>(cursor + offset);
                    if (validate_candidate(core, candidate)) {
                        return reinterpret_cast<const vise_gameui_api_v1*>(candidate);
                    }
                }
            }
            cursor = chunk_end;
        }
    }
    return nullptr;
}

const vise_gameui_api_v1* locate_gameui_api() {
    CoreImage core{};
    if (!parse_core_image(core)) {
        return nullptr;
    }
    // g_game_ui 在 .data（可写）；万一链接器把它放到别的可读数据段，再扫一遍只读段。
    const vise_gameui_api_v1* found = scan_core_image(core, true);
    if (found == nullptr) {
        found = scan_core_image(core, false);
    }
    return found;
}

std::string clip_utf8(const std::string& text) {
    if (text.size() <= kMaxToastBytes) {
        return text;
    }
    std::size_t cut = kMaxToastBytes;
    // text[cut] 是第一个被截掉的字节；若它是续字节，就退到该码点的首字节之前。
    while (cut > 0 &&
           (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    return text.substr(0, cut);
}

bool send_toast(const std::string& raw_text) {
    const vise_gameui_api_v1* api = g_gameui_api.load(std::memory_order_acquire);
    if (api == nullptr || api->notice_show == nullptr) {
        return false;
    }
    const std::string text = clip_utf8(raw_text);
    std::uint32_t message_id = 0;
    const vise_status_t status = api->notice_show(
        api->ctx, VISE_GAMEUI_NOTICE_TOAST, text.c_str(), "", 0, 0.0f, nullptr, 0,
        &message_id);
    if (status == VISE_OK) {
        // 先显示新 toast，再取消上一条状态 toast：映射状态快速切换时屏幕上只保留
        // 当前状态，不会出现“界面还显示 [phone]、实际按键已是 on_foot”的旧提示。
        const std::uint32_t previous = g_last_toast_id;
        g_last_toast_id = message_id;
        if (previous != 0u && previous != message_id && api->notice_cancel != nullptr) {
            api->notice_cancel(api->ctx, previous);
        }
        g_gameui_toasts.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    g_gameui_failures.fetch_add(1, std::memory_order_relaxed);
    if (!g_gameui_send_failure_logged.exchange(true, std::memory_order_relaxed)) {
        log("游戏UI: toast 发送失败（status=%d）", static_cast<int>(status));
    }
    return false;
}

}  // namespace

bool install_gameui_bridge() {
    if (g_gameui_api.load(std::memory_order_acquire) != nullptr) {
        return true;
    }
    const vise_gameui_api_v1* api = locate_gameui_api();
    if (api == nullptr) {
        if (!g_gameui_scan_logged.exchange(true, std::memory_order_relaxed)) {
            log("游戏UI: 找不到 VISE GameUI 桥（状态 toast 不可用；请确认运行的是带 GameUI 的现有 vise_core.dll）");
        }
        return false;
    }
    g_gameui_api.store(api, std::memory_order_release);
    log("游戏UI: 已定位 VISE GameUI 桥（api=0x%llX available=%u），状态变化会显示 toast",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(api)),
        static_cast<unsigned>(api->available));
    return true;
}

void uninstall_gameui_bridge() {
    g_gameui_api.store(nullptr, std::memory_order_release);
    g_last_state_text.clear();
    g_state_text_seen = false;
    g_last_toast_id = 0;
}

void gameui_note_state_text(const char* mapping_key, const std::string& compact_state) {
    // 开头附当前映射状态的 keymap 段名（[on_foot] / [menu] / [phone] …），
    // 一眼看出这次用的是哪张映射表；映射状态或玩家状态文字任一项变化都算新文本。
    std::string text = "[";
    if (mapping_key != nullptr && mapping_key[0] != '\0') {
        text += mapping_key;
    } else {
        text += "unknown";
    }
    text += "] 状态：";
    text += compact_state;
    if (!g_state_text_seen) {
        g_state_text_seen = true;
        g_last_state_text = std::move(text);
        return;
    }
    if (text == g_last_state_text) {
        return;
    }
    g_last_state_text = std::move(text);
    if (g_gameui_api.load(std::memory_order_acquire) == nullptr) {
        return;
    }
    send_toast(g_last_state_text);
}

std::string gameui_diag_text() {
    const vise_gameui_api_v1* api = g_gameui_api.load(std::memory_order_acquire);
    char line[192] = {};
    std::snprintf(line, sizeof(line),
                  "  gameui: api=0x%llX available=%u toasts=%llu fails=%llu\n",
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(api)),
                  api != nullptr ? static_cast<unsigned>(api->available) : 0u,
                  g_gameui_toasts.load(std::memory_order_relaxed),
                  g_gameui_failures.load(std::memory_order_relaxed));
    return line;
}
