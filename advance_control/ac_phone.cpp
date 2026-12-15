// 手机界面（phone home）追踪：直接监听游戏注册 / 注销 phone home 对象的两个入口。
//
// 为什么要钩这里：PED 上的手机相位原生（_IS_PED_MOBILE_PHONE_ACTIVE、
// _GET_MOBILE_PHONE_STATE_FOR_PED）手机界面开着时也可能回到 0，不能单独用来判断
// [phone]。本文件只负责“手机 UI 是否打开”：游戏脚本把 phone home 对象注册进
// DATABINDING 的那一刻打开（core 的 GameUI 也是这么追踪的）：
// name = 0x5AF9E133、class type = 0x910D6A0F；注销该对象就是关闭。
// 0.17.16 起“手机拿在手上”（含关闭界面/取消锁定）由 PlayerState 里的
// PED::IS_PED_RUNNING_MOBILE_PHONE_TASK 单独判断，不再依赖本文件的 ui 标志。
//
// 与 core 的关系：core 在插件加载之前就已经用 InlineHook 把这两个入口改写成 E9。
// 我们再用 MinHook 套一层：MinHook 会重定位入口处的 E9，于是我们的 trampoline 会
// 先进入 core 的 detour，core 再转回原函数。两边的钩子会自然串联，卸载时入口恢复
// 成 core 的 E9，不会破坏 core 的手机功能。
#include "ac_common.hpp"

#include <cstdint>

namespace {

// 1.0.2.1 的 _REGISTER_OBJECT / _DATABINDING_UNREGISTER_OBJECT。
constexpr std::uintptr_t kPhoneRegisterRva = 0x044CCEE0;
constexpr std::uintptr_t kPhoneUnregisterRva = 0x044CE460;
constexpr std::uint8_t kPhoneRegisterPrologue[5] = {0x56, 0x48, 0x83, 0xEC, 0x30};
constexpr std::uint8_t kPhoneUnregisterPrologue[5] = {0x56, 0x48, 0x83, 0xEC, 0x30};

constexpr std::uint32_t kPhoneNameHome = 0x5AF9E133u;
constexpr std::uint32_t kPhoneClassHome = 0x910D6A0Fu;
constexpr std::size_t kClassTypeOffset = 0x18;

using PhoneCellFn = void(VISE_CALL*)(void*, void*);

PhoneCellFn g_phone_register_original = nullptr;
PhoneCellFn g_phone_unregister_original = nullptr;
std::atomic<bool> g_phone_hooks_installed{false};
std::atomic<int> g_phone_mh_status{0};
std::atomic<bool> g_phone_ui_open{false};
std::atomic<std::uint64_t> g_phone_home{0};
std::atomic<std::uint64_t> g_phone_register_calls{0};
std::atomic<std::uint64_t> g_phone_unregister_calls{0};
std::atomic<bool> g_phone_failure_logged{false};

struct PhoneCellArgs {
    std::uint64_t args[2]{};
};

// cell 的第一个 qword 是脚本参数数组（与 core 的 phone_cell_args 相同）。
bool read_phone_args(void* cell, PhoneCellArgs& out) {
    if (cell == nullptr) {
        return false;
    }
    std::uint64_t array = 0;
    if (!read_guarded(cell, &array, sizeof(array)) || array == 0) {
        return false;
    }
    return read_guarded(reinterpret_cast<const void*>(array), out.args, sizeof(out.args));
}

bool is_home_object(std::uint64_t object) {
    if (object == 0) {
        return false;
    }
    std::uint64_t klass = 0;
    if (!read_guarded(reinterpret_cast<const void*>(object), &klass, sizeof(klass)) ||
        klass == 0) {
        return false;
    }
    std::uint32_t type = 0;
    if (!read_guarded(reinterpret_cast<const void*>(klass + kClassTypeOffset), &type,
                      sizeof(type))) {
        return false;
    }
    return type == kPhoneClassHome;
}

void note_register(void* cell) {
    g_phone_register_calls.fetch_add(1, std::memory_order_relaxed);
    PhoneCellArgs args;
    if (!read_phone_args(cell, args)) {
        return;
    }
    if (static_cast<std::uint32_t>(args.args[0]) != kPhoneNameHome) {
        return;
    }
    if (!is_home_object(args.args[1])) {
        return;
    }
    g_phone_home.store(args.args[1], std::memory_order_release);
    g_phone_ui_open.store(true, std::memory_order_release);
}

void note_unregister(void* cell) {
    g_phone_unregister_calls.fetch_add(1, std::memory_order_relaxed);
    PhoneCellArgs args;
    if (!read_phone_args(cell, args)) {
        return;
    }
    const std::uint64_t home = g_phone_home.load(std::memory_order_acquire);
    if (home == 0 || args.args[0] != home) {
        return;
    }
    g_phone_home.store(0, std::memory_order_release);
    g_phone_ui_open.store(false, std::memory_order_release);
}

void VISE_CALL detour_phone_register(void* cell, void* second) {
    if (g_phone_register_original != nullptr) {
        g_phone_register_original(cell, second);
    }
    note_register(cell);
}

void VISE_CALL detour_phone_unregister(void* cell, void* second) {
    if (g_phone_unregister_original != nullptr) {
        g_phone_unregister_original(cell, second);
    }
    note_unregister(cell);
}

bool entry_looks_hookable(const std::uint8_t* entry, const std::uint8_t prologue[5]) {
    std::uint8_t head[5]{};
    if (!read_guarded(entry, head, sizeof(head))) {
        return false;
    }
    if (head[0] == 0xE9) {
        return true;  // 已被 core 的 InlineHook 改写，MinHook 会重定位这个 E9。
    }
    return std::memcmp(head, prologue, sizeof(head)) == 0;
}

void log_failure_once(const char* reason, int status) {
    if (!g_phone_failure_logged.exchange(true, std::memory_order_relaxed)) {
        log("手机: phone home 钩子安装失败（%s，MinHook=%d），改用原生手机任务状态",
            reason, status);
    }
}

}  // namespace

bool phone_ui_open() {
    return g_phone_ui_open.load(std::memory_order_acquire);
}

bool phone_hooks_active() {
    return g_phone_hooks_installed.load(std::memory_order_acquire);
}

bool install_phone_hooks() {
    if (g_phone_hooks_installed.load(std::memory_order_acquire)) {
        return true;
    }
    std::uint8_t* base = resolve_game_base_for_icons();
    if (base == nullptr) {
        return false;  // 游戏还没映射，tick 会继续重试。
    }
    auto* register_entry = base + kPhoneRegisterRva;
    auto* unregister_entry = base + kPhoneUnregisterRva;
    if (!entry_looks_hookable(register_entry, kPhoneRegisterPrologue) ||
        !entry_looks_hookable(unregister_entry, kPhoneUnregisterPrologue)) {
        log_failure_once("入口字节不匹配", 0);
        return false;
    }
    if (!ensure_minhook()) {
        log_failure_once("MinHook 初始化失败", 0);
        return false;
    }
    MH_STATUS status =
        MH_CreateHook(reinterpret_cast<void*>(register_entry),
                      reinterpret_cast<void*>(&detour_phone_register),
                      reinterpret_cast<void**>(&g_phone_register_original));
    if (status != MH_OK) {
        g_phone_mh_status.store(static_cast<int>(status), std::memory_order_relaxed);
        log_failure_once("钩 register_object 失败", static_cast<int>(status));
        return false;
    }
    status = MH_CreateHook(reinterpret_cast<void*>(unregister_entry),
                           reinterpret_cast<void*>(&detour_phone_unregister),
                           reinterpret_cast<void**>(&g_phone_unregister_original));
    if (status != MH_OK) {
        g_phone_mh_status.store(static_cast<int>(status), std::memory_order_relaxed);
        MH_RemoveHook(reinterpret_cast<void*>(register_entry));
        g_phone_register_original = nullptr;
        log_failure_once("钩 unregister_object 失败", static_cast<int>(status));
        return false;
    }
    status = MH_EnableHook(reinterpret_cast<void*>(register_entry));
    if (status == MH_OK) {
        status = MH_EnableHook(reinterpret_cast<void*>(unregister_entry));
    }
    if (status != MH_OK) {
        g_phone_mh_status.store(static_cast<int>(status), std::memory_order_relaxed);
        MH_DisableHook(reinterpret_cast<void*>(register_entry));
        MH_DisableHook(reinterpret_cast<void*>(unregister_entry));
        MH_RemoveHook(reinterpret_cast<void*>(register_entry));
        MH_RemoveHook(reinterpret_cast<void*>(unregister_entry));
        g_phone_register_original = nullptr;
        g_phone_unregister_original = nullptr;
        log_failure_once("启用钩子失败", static_cast<int>(status));
        return false;
    }
    g_phone_mh_status.store(static_cast<int>(MH_OK), std::memory_order_relaxed);
    g_phone_hooks_installed.store(true, std::memory_order_release);
    log("手机: 已接管 phone home 注册/注销（register=+0x%llX unregister=+0x%llX）",
        static_cast<unsigned long long>(kPhoneRegisterRva),
        static_cast<unsigned long long>(kPhoneUnregisterRva));
    return true;
}

void uninstall_phone_hooks() {
    if (!g_phone_hooks_installed.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    std::uint8_t* base = resolve_game_base_for_icons();
    if (base != nullptr) {
        void* register_entry = base + kPhoneRegisterRva;
        void* unregister_entry = base + kPhoneUnregisterRva;
        MH_DisableHook(register_entry);
        MH_DisableHook(unregister_entry);
        MH_RemoveHook(register_entry);
        MH_RemoveHook(unregister_entry);
    }
    g_phone_register_original = nullptr;
    g_phone_unregister_original = nullptr;
    g_phone_home.store(0, std::memory_order_release);
    g_phone_ui_open.store(false, std::memory_order_release);
}

std::string phone_diag_text() {
    char line[192]{};
    std::snprintf(line, sizeof(line),
                  "  phone: hooks=%d mh=%d ui=%d home=0x%llX calls=%llu/%llu\n",
                  g_phone_hooks_installed.load(std::memory_order_relaxed) ? 1 : 0,
                  g_phone_mh_status.load(std::memory_order_relaxed),
                  g_phone_ui_open.load(std::memory_order_relaxed) ? 1 : 0,
                  static_cast<unsigned long long>(
                      g_phone_home.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(
                      g_phone_register_calls.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(
                      g_phone_unregister_calls.load(std::memory_order_relaxed)));
    return line;
}
