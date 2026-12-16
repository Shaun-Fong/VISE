// HUD Screen Table（GTA VI 1.0.2.1）与 Out-of-Play 标志里的游戏内菜单可见性。
//
// 原来的 [menu] 判定只看系统光标是否可见、ECS 是否读到玩家、相机是否停止更新。
// 改装车等游戏内自绘界面可能把系统光标藏起来，同时相机仍在更新，于是同一场景会
// 时而判成菜单、时而判成普通状态。这里直接读取游戏自己判断暂停/商店菜单用的 HUD
// Screen Table，复刻它的可见性条件，作为 [menu] 的显式条件。
//
// 0.17.25 起还会读取游戏 Out-of-Play 暂停/前端标志（地址来自
// docs/architecture/gta6-scarlett-ecs-reference.md）：打开地图/暂停等界面时这些标志
// 会立即非零，不必等 HUD PauseMenu 可见或相机停滞 >700ms；全部 read_guarded 只读。
//
// 反汇编（base 0x140000000，GTA VI 1.0.2.1）：
//   0x144EC8B50        return [0x14999ABD8];           // manager，全局指针
//   manager + 0x20     16 字节 entry 数组
//   manager + 0x28     u16 entry 数量
//   entry + 0x0        u32 screen hash；entry + 0x8  component 指针
//   0x1400E87B0(table, count, hash)  查 entry 并尾调 0x145229570(component)
//   0x145229570        vtable+0x28 == base+0x04DF8430 时用 component+0x18 作子对象
//   0x1452295A0        可见性：sub+0x22==2、sub+0x20==0，且 (vis&2)||!(vis&1)，vis=sub+0x1C
//   0x1427899B0        PauseMenu 或 ShopMenu 任一可见即返回 true（游戏自己的判断）
//
// 这里只做只读内存读取（read_guarded），不调用游戏函数；任一步失败都按不可见处理。
// 对非通用 vtable 的 component，游戏会用虚函数取子对象；这里调用不了游戏函数，直接跳过。

#include "ac_common.hpp"

#include <atomic>
#include <cstdint>

namespace {

// HUD Screen Table 的地址均相对于游戏主模块基址。
constexpr std::uintptr_t kManagerSlotRva = 0x0999ABD8ull;
constexpr std::uintptr_t kManagerTableOff = 0x20ull;
constexpr std::uintptr_t kManagerCountOff = 0x28ull;
constexpr std::uintptr_t kEntrySize = 16ull;
constexpr std::uintptr_t kEntryComponentOff = 8ull;
constexpr std::uintptr_t kVtableVisibilitySlot = 0x28ull;
constexpr std::uintptr_t kVisibilityThunkRva = 0x04DF8430ull;
constexpr std::uintptr_t kScreenStateOff = 0x3Aull;   // 子对象 +0x22
constexpr std::uintptr_t kScreenWordOff = 0x38ull;    // 子对象 +0x20
constexpr std::uintptr_t kScreenBitsOff = 0x34ull;    // 子对象 +0x1C
constexpr std::uint32_t kHashPauseMenu = 0x01C46AD2u;
constexpr std::uint32_t kHashShopMenu = 0x4CE02008u;
constexpr std::uint32_t kMaxScreens = 4096u;

// Out-of-Play 暂停/前端标志（docs/architecture/gta6-scarlett-ecs-reference.md 的地址，均相对游戏基址）。
constexpr std::uintptr_t kOopFrontEndRva = 0x09848C01ull;
constexpr std::uintptr_t kOopUserPauseRva = 0x0ABBE2E0ull;
constexpr std::uintptr_t kOopMenuPauseRva = 0x0ABBE2E1ull;
constexpr std::uintptr_t kOopSystemPauseRva = 0x07446278ull;
constexpr std::uintptr_t kOopExtraPauseRva = 0x07453ED0ull;
constexpr std::uintptr_t kOopModalPtrRva = 0x09E24DF8ull;
constexpr std::uintptr_t kOopModalStateOff = 0x14ull;

std::atomic<std::uintptr_t> g_screen_base{0};
std::atomic<unsigned long long> g_base_retry_ms{0};

template <typename T>
bool read_value(std::uintptr_t address, T& value) noexcept {
    return read_guarded(reinterpret_cast<const void*>(address), &value, sizeof(value));
}

std::uint8_t* screen_image_base() {
    const auto cached = g_screen_base.load(std::memory_order_acquire);
    if (cached != 0) {
        return reinterpret_cast<std::uint8_t*>(cached);
    }
    std::uintptr_t base = g_game_base.load(std::memory_order_acquire);
    if (base == 0) {
        // 正常路径下相机/图标钩子已经填了 g_game_base；这里只是没开高级控制等情况的兜底。
        const auto now = GetTickCount64();
        if (now < g_base_retry_ms.load(std::memory_order_relaxed)) {
            return nullptr;
        }
        g_base_retry_ms.store(now + 2000ull, std::memory_order_relaxed);
        base = reinterpret_cast<std::uintptr_t>(resolve_game_base_for_icons());
    }
    if (base == 0) {
        return nullptr;
    }
    g_screen_base.store(base, std::memory_order_release);
    return reinterpret_cast<std::uint8_t*>(base);
}

bool screen_component_visible(std::uintptr_t image_base, std::uintptr_t component) {
    if (component == 0) {
        return false;
    }
    std::uint64_t vtable = 0;
    if (!read_value(component, vtable) || vtable == 0) {
        return false;
    }
    std::uint64_t accessor = 0;
    const std::uintptr_t vtable_slot =
        static_cast<std::uintptr_t>(vtable) + kVtableVisibilitySlot;
    if (!read_value(vtable_slot, accessor) ||
        accessor != image_base + kVisibilityThunkRva) {
        return false;
    }
    std::uint8_t state = 0;
    if (!read_value(component + kScreenStateOff, state) || state != 2u) {
        return false;
    }
    std::uint16_t word = 0;
    if (!read_value(component + kScreenWordOff, word) || word != 0u) {
        return false;
    }
    std::uint32_t vis = 0;
    if (!read_value(component + kScreenBitsOff, vis)) {
        return false;
    }
    return (vis & 2u) != 0u || (vis & 1u) == 0u;
}

unsigned read_visible_screens(std::uintptr_t image_base) {
    std::uint64_t manager = 0;
    if (!read_value(image_base + kManagerSlotRva, manager) || manager == 0) {
        return 0;
    }
    std::uint64_t table = 0;
    std::uint16_t count = 0;
    if (!read_value(static_cast<std::uintptr_t>(manager) + kManagerTableOff, table) ||
        !read_value(static_cast<std::uintptr_t>(manager) + kManagerCountOff, count) ||
        table == 0 || count == 0 || count > kMaxScreens) {
        return 0;
    }
    unsigned visible = 0;
    const unsigned both = kGameMenuScreenShop | kGameMenuScreenPause;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uintptr_t entry =
            static_cast<std::uintptr_t>(table) + static_cast<std::uintptr_t>(i) * kEntrySize;
        std::uint32_t hash = 0;
        if (!read_value(entry, hash)) {
            break;
        }
        unsigned bit = 0;
        if (hash == kHashShopMenu) {
            bit = kGameMenuScreenShop;
        } else if (hash == kHashPauseMenu) {
            bit = kGameMenuScreenPause;
        } else {
            continue;
        }
        if ((visible & bit) != 0) {
            continue;
        }
        std::uint64_t component = 0;
        if (!read_value(entry + kEntryComponentOff, component)) {
            continue;
        }
        if (screen_component_visible(image_base, static_cast<std::uintptr_t>(component))) {
            visible |= bit;
            if ((visible & both) == both) {
                break;
            }
        }
    }
    return visible;
}

unsigned read_out_of_play_flags(std::uintptr_t image_base) {
    unsigned mask = 0;
    std::uint8_t byte = 0;
    if (read_value(image_base + kOopFrontEndRva, byte) && byte != 0) {
        mask |= kGameMenuOutOfPlayFrontEnd;
    }
    if (read_value(image_base + kOopUserPauseRva, byte) && byte != 0) {
        mask |= kGameMenuOutOfPlayUserPause;
    }
    if (read_value(image_base + kOopMenuPauseRva, byte) && byte != 0) {
        mask |= kGameMenuOutOfPlayMenuPause;
    }
    if (read_value(image_base + kOopSystemPauseRva, byte) && byte != 0) {
        mask |= kGameMenuOutOfPlaySystemPause;
    }
    std::uint32_t extra = 0;
    if (read_value(image_base + kOopExtraPauseRva, extra) && extra != 0) {
        mask |= kGameMenuOutOfPlayExtraPause;
    }
    std::uint64_t modal_ptr = 0;
    if (read_value(image_base + kOopModalPtrRva, modal_ptr) && modal_ptr != 0) {
        std::uint32_t modal = 0;
        if (read_value(static_cast<std::uintptr_t>(modal_ptr) + kOopModalStateOff, modal) &&
            modal != 0) {
            mask |= kGameMenuOutOfPlayModal;
        }
    }
    return mask;
}

}  // namespace

unsigned game_menu_screen_mask() {
    std::uint8_t* base = screen_image_base();
    if (base == nullptr) {
        return 0;
    }
    return read_visible_screens(reinterpret_cast<std::uintptr_t>(base));
}

unsigned game_menu_out_of_play_mask() {
    std::uint8_t* base = screen_image_base();
    if (base == nullptr) {
        return 0;
    }
    return read_out_of_play_flags(reinterpret_cast<std::uintptr_t>(base));
}
