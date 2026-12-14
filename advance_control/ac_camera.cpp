// 相机：关闭自动回正 + 原生 1:1 鼠标瞄准（look_pull）。
#include "ac_common.hpp"// ---------------------------------------------------------------------------
// 相机：关闭自动回正（步行 / 驾驶）
//
// 游戏 1.0.2.1 的 0x00B69900（文档里的 auto_centre_update，签名
// void(void* ac, uint8_t flag)）只有一个调用点 0x007C5EE1，位于玩家相机
// update（0x0420A0E0）→ 0x007C5C40 → 0x007C5DC0 这条链上，紧挨着
// look_pull(0x00E4E3D0)。入口处先把 *[ac+0xD8]、*[ac+0xE0] 写进
// *[ac+0xE8] 和 [ac+0xF0]，再按 flag 分支：
//   flag == 0：跑弹簧阻尼积分（0x00B69A10 / 0x00B69E10）——回正就发生在这里；
//   flag != 0：把四个弹簧（+0x48/+0x64/+0x80/+0x9C）置零并把 +0x178 清 0。
//
// 同一个函数既服务步行相机也服务地面 / 飞机 / 船载具相机，detour 按
// vehicle_kind 选对应的开关：命中开关时，调用原函数后把朝向/俯仰按回调用前的
// 值，并清掉四个弹簧的速度与目标，相机就停在鼠标离开的位置。
// vehicle_kind 由 tick 线程每 0.25 秒从 ECS 内存读一次，detour 只读原子变量。
//
// 注意：+0xE8 是“输出向量”的指针（4 个 float），不是内联数组；回写必须写
// 指针目标，否则会把指针覆盖成两个 float 的位模式，原函数下一帧直接崩
// （0xC0000005 @ +0xB6992E）。这个函数在相机的自旋锁内被调用（每帧），
// detour 里只做原子读写。
// ---------------------------------------------------------------------------

constexpr std::uintptr_t kCamHeadingPtrOff = 0xD8;
constexpr std::uintptr_t kCamPitchPtrOff = 0xE0;
constexpr std::uintptr_t kCamOutputOff = 0xE8;
constexpr std::uintptr_t kCamOut4Off = 0xF0;
constexpr std::uintptr_t kCamResetOff = 0x178;
constexpr std::uintptr_t kCamSpringOffsets[4] = {0x48, 0x64, 0x80, 0x9C};
// 每个弹簧 0x1C 字节：+0x00 当前值，+0x04 速度，+0x10 目标值，+0x18 比例。
constexpr std::uintptr_t kCamSpringCurrent = 0x00;
constexpr std::uintptr_t kCamSpringVelocity = 0x04;
constexpr std::uintptr_t kCamSpringTarget = 0x10;
constexpr std::uintptr_t kCamSpringScale = 0x18;

AutoCentreFn g_real_auto_centre = nullptr;
void* g_cam_target = nullptr;
bool g_cam_hooked = false;
std::atomic<unsigned long long> g_camera_last_ms{0};
std::atomic<std::uintptr_t> g_game_base{0};

float read_cam_float(const std::uint8_t* base, std::uintptr_t pointer_off, bool* ok) {
    const auto* pointer = *reinterpret_cast<const float* const*>(base + pointer_off);
    if (pointer == nullptr) {
        *ok = false;
        return 0.0f;
    }
    *ok = true;
    return *pointer;
}

// 把 0x1C 字节的阻尼弹簧整体放回静止：当前值 / 目标值都等于 value，速度 0，
// 比例 1.0。只清速度是不够的——车辆跟随相机每帧都会按“目标值”把弹簧重新
// 积分回自动回正的角度（larp/vodka 的 hold_auto_center 就是四个弹簧全写）。
void reset_spring(std::uint8_t* spring, float value) {
    *reinterpret_cast<float*>(spring + kCamSpringCurrent) = value;
    *reinterpret_cast<float*>(spring + kCamSpringVelocity) = 0.0f;
    *reinterpret_cast<float*>(spring + kCamSpringTarget) = value;
    *reinterpret_cast<float*>(spring + kCamSpringScale) = 1.0f;
}

void VISE_CALL detour_auto_centre(void* ac, std::uint8_t flag) {
    g_camera_last_ms.store(GetTickCount64(), std::memory_order_relaxed);
    if (g_real_auto_centre == nullptr) {
        return;
    }
    // flag != 0 是“重置”路径（0x140B699A2：四个弹簧清零 + 0x178），游戏自己
    // 已经复位，不需要也不应该再按住；步行 / 驾驶的自动回正都走 flag == 0。
    if (ac == nullptr || (flag & 0xFFu) != 0u) {
        g_real_auto_centre(ac, flag);
        return;
    }

    auto* base = static_cast<std::uint8_t*>(ac);
    bool has_heading = false;
    bool has_pitch = false;
    const float heading = read_cam_float(base, kCamHeadingPtrOff, &has_heading);
    const float pitch = read_cam_float(base, kCamPitchPtrOff, &has_pitch);
    auto* heading_ptr = *reinterpret_cast<float**>(base + kCamHeadingPtrOff);
    auto* pitch_ptr = *reinterpret_cast<float**>(base + kCamPitchPtrOff);
    // +0xE8 是“输出向量”的指针（4 个 float），+0xF0 是同一份数据的内联副本：
    // 原函数入口就是 `mov rax,[rsi+0xE8]; vmovaps [rax],xmm0`。所以回写必须写
    // 指针目标，不能把 +0xE8 本身当内联数组——否则会把指针覆盖成两个 float 的
    // 位模式，原函数随后 `vmovaps [rax]` 直接崩掉（0xC0000005）。
    float* output = *reinterpret_cast<float**>(base + kCamOutputOff);

    const int kind = g_rt.vehicle_kind.load(std::memory_order_relaxed);
    const int camera_kind = (kind >= 0 && kind < kKindCount) ? kind : kKindWalking;
    const bool disable = camera_flag(camera_kind)->load(std::memory_order_relaxed);

    g_real_auto_centre(ac, flag);

    if (!disable || !has_heading || !has_pitch || output == nullptr) {
        return;
    }

    // 步行相机靠 +0xD8/+0xE0 指回的角度驱动，所以这两个也按住（这是 0.2.3
    // 之前验证过能关掉步行回正的写法）；驾驶相机则靠下面四个弹簧，弹簧要连
    // 当前值 / 目标值一起复位，否则跟随相机会每帧把角度积分回自动回正。
    if (heading_ptr != nullptr) {
        *heading_ptr = heading;
    }
    if (pitch_ptr != nullptr) {
        *pitch_ptr = pitch;
    }
    const float out[4] = {heading, pitch, 0.0f, 0.0f};
    std::memcpy(output, out, sizeof(out));
    std::memcpy(base + kCamOut4Off, out, sizeof(out));
    // 前两个弹簧是输出向量的两路（0），后两个是朝向 / 俯仰。顺序和
    // larp/vodka `hold_auto_center` 一致。
    reset_spring(base + kCamSpringOffsets[0], 0.0f);
    reset_spring(base + kCamSpringOffsets[1], 0.0f);
    reset_spring(base + kCamSpringOffsets[2], heading);
    reset_spring(base + kCamSpringOffsets[3], pitch);
    *reinterpret_cast<float*>(base + kCamResetOff) = 0.0f;

    g_rt.camera_holds[camera_kind].fetch_add(1, std::memory_order_relaxed);
}

// 运行器（larp/victory 等）进程里，游戏镜像不一定在模块列表里：VISE core
// 自己也是用 VirtualQuery 扫“映射镜像”（MZ + SizeOfImage + COFF 时间戳）来找
// 游戏基址的（core/src/process_scanner.cpp: find_mapped_pe_for_profile）。
// 这里照做：先枚举已加载模块（快路径），再扫进程地址空间里的映射 PE。

bool is_readable_protection(DWORD protect) {
    switch (protect & 0xFFu) {
        case PAGE_READONLY:
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return true;
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// 原生 1:1 鼠标瞄准（look_pull，RVA 0x00E4E3D0）
//
// 游戏每帧调 look_pull，把本帧要转的弧度填进 LookInputBlock：+0x00 朝向、
// +0x04 俯仰、+0x30/+0x34 相机缩放（函数内部先乘 +0x20/+0x30 的缩放）。
// 返回之后按同一个缩放比例补上「鼠标计数 × 灵敏度」，效果就等于原生鼠标：
// 转角只由鼠标位移决定，不经过摇杆的量化（±32767）、死区与加速度曲线。
//
// 挂钩用 MinHook 的普通 detour：入口转给我们 → 调原函数（trampoline）→
// 函数正常跑完 → 再改 block。look_pull 的签名是 (LookInputBlock*, int)，
// 只有两个寄存器参数，不需要 vodka 那套改返回地址的汇编桩。
// 偏移与 prologue 见 docs/architecture/gta6-scarlett-ecs-reference.md:573-574。
// ---------------------------------------------------------------------------

using LookPullFn = void(__fastcall*)(void* block, int mode, void* a3, void* a4);

// look_pull 开头 24 字节（prologue + 栈帧 + 两个 vmovups）：RVA 对不上时按它全进程找。
constexpr std::uint8_t kLookPullSignature[24] = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x58,
    0xC5, 0x78, 0x29, 0x44, 0x24, 0x40, 0xC5, 0xF8, 0x29, 0x7C, 0x24, 0x30};
constexpr std::uintptr_t kLookHeadingOff = 0x00;
constexpr std::uintptr_t kLookPitchOff = 0x04;
constexpr std::uintptr_t kLookZoomXOff = 0x30;
constexpr std::uintptr_t kLookZoomYOff = 0x34;
constexpr std::uintptr_t kLookMagnitudeOff = 0x8C;

LookPullFn g_real_look_pull = nullptr;
void* g_look_target = nullptr;
std::atomic<bool> g_look_hooked{false};
std::atomic<std::uintptr_t> g_look_jump{0};  // base+RVA 处若是 E9，这里是它跳去的地址（0=没有）
std::atomic<int> g_look_src{0};          // 0=未挂 1=RVA 直挂 2=特征码兜底 3=E9 跳转跟随
std::atomic<int> g_look_mh_status{0};    // 最近一次 MH_CreateHook 的返回值
std::atomic<std::uint64_t> g_look_calls{0};
std::atomic<std::uint64_t> g_look_applied{0};
std::atomic<int> g_aim_dx{0};
std::atomic<int> g_aim_dy{0};
std::atomic<int> g_look_attempts{0};

void __fastcall detour_look_pull(void* block, int mode, void* a3, void* a4);

// 通用版：在进程里找 image_size 足够大、且 rva 处 prologue 匹配的 PE 镜像。
std::uint8_t* find_game_image_for(std::uintptr_t rva, const std::uint8_t* prologue,
                                  std::size_t prologue_size, bool* exact_out,
                                  PeIdentity* identity_out) {
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const auto min_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress);
    const auto max_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress);
    std::uintptr_t address = min_address;
    std::uint8_t* fallback = nullptr;
    PeIdentity fallback_identity{};
    MEMORY_BASIC_INFORMATION mbi{};
    while (address < max_address) {
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            break;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_size = static_cast<std::uintptr_t>(mbi.RegionSize);
        if (region_size == 0) {
            break;
        }
        if (mbi.State == MEM_COMMIT && region_size >= 0x1000u &&
            is_readable_protection(mbi.Protect) &&
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0) {
            auto* candidate = reinterpret_cast<std::uint8_t*>(region_base);
            PeIdentity identity{};
            if (read_pe_identity(candidate, &identity) && identity.image_size > rva + 0x2000u) {
                std::uint8_t bytes[16]{};
                const std::size_t want = prologue_size < sizeof(bytes) ? prologue_size : sizeof(bytes);
                if (read_guarded(candidate + rva, bytes, want) &&
                    std::memcmp(bytes, prologue, want) == 0) {
                    if (identity.image_size == kGameImageSize &&
                        identity.timestamp == kGameTimestamp) {
                        *exact_out = true;
                        *identity_out = identity;
                        return candidate;
                    }
                    if (fallback == nullptr || identity.image_size > fallback_identity.image_size) {
                        fallback = candidate;
                        fallback_identity = identity;
                    }
                }
            }
        }
        if (region_base > max_address - region_size) {
            break;
        }
        const std::uintptr_t next_address = region_base + region_size;
        if (next_address <= address) {
            break;
        }
        address = next_address;
    }
    if (fallback != nullptr) {
        *exact_out = false;
        *identity_out = fallback_identity;
    }
    return fallback;
}

// 兜底：RVA/prologue 对不上时，直接在进程的 MEM_IMAGE 区里按字节序列找函数开头。
// 只认可读、已提交、非 GUARD 的镜像区（.text/.rdata），找到多处时只记第一处。
std::uint8_t* find_code_pattern(const std::uint8_t* pattern, std::size_t size,
                                std::size_t* hits_out) {
    if (hits_out != nullptr) {
        *hits_out = 0;
    }
    if (pattern == nullptr || size < 8) {
        return nullptr;
    }
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const auto min_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress);
    const auto max_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress);
    std::uintptr_t address = min_address;
    std::uint8_t* first = nullptr;
    std::size_t hits = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    while (address < max_address) {
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            break;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_size = static_cast<std::uintptr_t>(mbi.RegionSize);
        if (region_size == 0) {
            break;
        }
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_IMAGE && region_size > size &&
            is_readable_protection(mbi.Protect) &&
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0) {
            const auto* begin = reinterpret_cast<const std::uint8_t*>(region_base);
            const auto* end = begin + region_size - size;
            for (const std::uint8_t* cursor = begin; cursor <= end; ++cursor) {
                if (cursor[0] != pattern[0]) {
                    continue;
                }
                if (std::memcmp(cursor, pattern, size) == 0) {
                    ++hits;
                    if (first == nullptr) {
                        first = const_cast<std::uint8_t*>(cursor);
                    }
                    if (hits >= 8) {
                        break;
                    }
                }
            }
        }
        if (region_base > max_address - region_size) {
            break;
        }
        const std::uintptr_t next_address = region_base + region_size;
        if (next_address <= address) {
            break;
        }
        address = next_address;
    }
    if (hits_out != nullptr) {
        *hits_out = hits;
    }
    return first;
}

void feed_native_mouse(int dx, int dy) {
    // 没挂上 look_pull 之前不累计，避免长时间游玩把计数堆到溢出。
    if (!g_look_hooked.load(std::memory_order_relaxed)) {
        return;
    }
    if (dx != 0) {
        g_aim_dx.fetch_add(dx, std::memory_order_relaxed);
    }
    if (dy != 0) {
        g_aim_dy.fetch_add(dy, std::memory_order_relaxed);
    }
}

// 函数返回后改 block。只在【高级控制】打开（输入屏蔽）且 [mouse] NativeAim=1 时注入，
// 否则只把计数丢掉，避免关着屏蔽时和游戏自己的鼠标叠加成双倍转向。
void native_aim_apply(void* block) {
    const int dx = g_aim_dx.exchange(0, std::memory_order_relaxed);
    const int dy = g_aim_dy.exchange(0, std::memory_order_relaxed);
    if (!g_look_hooked.load(std::memory_order_acquire) || !blocking() ||
        !ac_keymap::native_aim()) {
        return;
    }
    if (dx == 0 && dy == 0) {
        return;
    }
    const auto address = reinterpret_cast<std::uintptr_t>(block);
    if (address < 0x10000ull || (address & 3u) != 0) {
        return;
    }
    __try {
        auto* bytes = static_cast<std::uint8_t*>(block);
        auto* heading = reinterpret_cast<float*>(bytes + kLookHeadingOff);
        auto* pitch = reinterpret_cast<float*>(bytes + kLookPitchOff);
        float zoom_x = *reinterpret_cast<const float*>(bytes + kLookZoomXOff);
        float zoom_y = *reinterpret_cast<const float*>(bytes + kLookZoomYOff);
        if (!std::isfinite(zoom_x) || zoom_x < 0.02f || zoom_x > 2.0f) {
            zoom_x = 1.0f;
        }
        if (!std::isfinite(zoom_y) || zoom_y < 0.02f || zoom_y > 2.0f) {
            zoom_y = 1.0f;
        }
        const float sensitivity_x = ac_keymap::aim_sensitivity_x();
        const float sensitivity_y = ac_keymap::aim_sensitivity_y();
        const float heading_delta = -static_cast<float>(dx) * sensitivity_x * zoom_x;
        const float pitch_delta =
            (ac_keymap::mouse_invert_y() ? 1.0f : -1.0f) * static_cast<float>(dy) * sensitivity_y * zoom_y;
        const float h = *heading;
        const float p = *pitch;
        *heading = std::isfinite(h) ? h + heading_delta : heading_delta;
        *pitch = std::isfinite(p) ? p + pitch_delta : pitch_delta;
        // +0x8c 是这一帧视线输入的活跃度，相机用它判断要不要读这份输入。
        *reinterpret_cast<float*>(bytes + kLookMagnitudeOff) = 1.0f;
        g_look_applied.fetch_add(1, std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // 指针不像 LookInputBlock：忽略，不要连累游戏。
    }
}

void __fastcall detour_look_pull(void* block, int mode, void* a3, void* a4) {
    if (g_real_look_pull != nullptr) {
        g_real_look_pull(block, mode, a3, a4);
    }
    g_look_calls.fetch_add(1, std::memory_order_relaxed);
    native_aim_apply(block);
}

// 游戏本体不一定就是进程主模块：vodka 这类启动器会把游戏装进
// cache\images\larp-image-<build>.dll。用相机那份的 auto_centre prologue 认它，
// 逐个模块比对 base + kAutoCentreRva，取镜像最大的那个。
std::uint8_t* find_game_image_base(std::size_t* image_size_out) {
    if (image_size_out != nullptr) {
        *image_size_out = 0;
    }
    HANDLE process = GetCurrentProcess();
    HMODULE modules[512]{};
    DWORD needed = 0;
    if (EnumProcessModules(process, modules, sizeof(modules), &needed) == FALSE) {
        return nullptr;
    }
    const DWORD count = needed / static_cast<DWORD>(sizeof(HMODULE));
    std::uint8_t* best = nullptr;
    std::size_t best_size = 0;
    for (DWORD i = 0; i < count && i < 512; ++i) {
        MODULEINFO info{};
        if (GetModuleInformation(process, modules[i], &info, sizeof(info)) == FALSE ||
            info.lpBaseOfDll == nullptr ||
            info.SizeOfImage <= kAutoCentreRva + sizeof(kAutoCentrePrologue)) {
            continue;
        }
        auto* base = static_cast<std::uint8_t*>(info.lpBaseOfDll);
        std::uint8_t bytes[sizeof(kAutoCentrePrologue)]{};
        if (!read_guarded(base + kAutoCentreRva, bytes, sizeof(bytes)) ||
            std::memcmp(bytes, kAutoCentrePrologue, sizeof(bytes)) != 0) {
            continue;
        }
        if (best == nullptr || info.SizeOfImage > best_size) {
            best = base;
            best_size = info.SizeOfImage;
        }
    }
    if (best != nullptr && image_size_out != nullptr) {
        *image_size_out = best_size;
    }
    return best;
}

// 只在游戏镜像自己的可执行区里找函数头，绝不跨进程乱扫：命中多处就放弃，
// 宁可这次不启用原生瞄准，也不能挂错函数把游戏带崩。
std::uint8_t* scan_game_image(std::uint8_t* base, std::size_t image_size,
                              const std::uint8_t* pattern, std::size_t size,
                              std::size_t* hits_out) {
    if (hits_out != nullptr) {
        *hits_out = 0;
    }
    if (base == nullptr || pattern == nullptr || size < 8 || image_size <= size) {
        return nullptr;
    }
    std::uint8_t* first = nullptr;
    std::size_t hits = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    for (std::size_t offset = 0; offset + size < image_size;) {
        if (VirtualQuery(base + offset, &mbi, sizeof(mbi)) != sizeof(mbi)) {
            break;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_size = static_cast<std::uintptr_t>(mbi.RegionSize);
        if (region_size == 0) {
            break;
        }
        if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                                                      PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0 &&
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0) {
            const auto* begin = reinterpret_cast<const std::uint8_t*>(region_base);
            const auto* region_end = begin + region_size - size;
            for (const std::uint8_t* cursor = begin; cursor <= region_end; ++cursor) {
                if (cursor[0] != pattern[0]) {
                    continue;
                }
                if (std::memcmp(cursor, pattern, size) == 0) {
                    ++hits;
                    if (first == nullptr) {
                        first = const_cast<std::uint8_t*>(cursor);
                    }
                    if (hits > 4) {
                        break;
                    }
                }
            }
        }
        const std::uintptr_t next = region_base + region_size;
        if (next <= reinterpret_cast<std::uintptr_t>(base + offset)) {
            break;
        }
        offset = next - reinterpret_cast<std::uintptr_t>(base);
    }
    if (hits_out != nullptr) {
        *hits_out = hits;
    }
    return first;
}

bool install_look_hook() {
    if (g_look_hooked.load(std::memory_order_acquire)) {
        return true;
    }
    if (g_look_attempts.fetch_add(1, std::memory_order_relaxed) >= 3) {
        return false;
    }
    std::size_t image_size = 0;
    std::uint8_t* base = find_game_image_base(&image_size);
    if (base == nullptr) {
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true, std::memory_order_relaxed)) {
            log("瞄准: 没找到游戏镜像（auto_centre prologue 不匹配任何模块），原生 1:1 关闭");
        }
        return false;
    }
    g_game_base.store(reinterpret_cast<std::uintptr_t>(base), std::memory_order_release);
    void* target = nullptr;
    int source = 0;
    std::uint8_t* candidate = base + kLookPullRva;
    std::uint8_t head[sizeof(kLookPullPrologue)]{};
    if (read_guarded(candidate, head, sizeof(head)) &&
        std::memcmp(head, kLookPullPrologue, sizeof(head)) == 0) {
        target = candidate;
        source = 1;
    }
    // 有的整合包（比如 vodka）在游戏镜像里把这个函数原地改成了 E9 jmp rel32。
    // 直接挂 E9 会和对方的钩子打架，所以跟到跳转目标；目标处的 prologue 对得上，
    // 就说明真函数被搬到了那里（重定位/热补丁），挂它即可。
    if (target == nullptr && read_guarded(candidate, head, 1) && head[0] == 0xE9) {
        std::int32_t rel = 0;
        if (read_guarded(candidate + 1, &rel, sizeof(rel))) {
            auto* dest = candidate + 5 + rel;
            g_look_jump.store(reinterpret_cast<std::uintptr_t>(dest), std::memory_order_relaxed);
            std::uint8_t dest_head[sizeof(kLookPullPrologue)]{};
            if (read_guarded(dest, dest_head, sizeof(dest_head)) &&
                std::memcmp(dest_head, kLookPullPrologue, sizeof(dest_head)) == 0) {
                target = dest;
                source = 3;
                log("瞄准: RVA 0x%llX 处被改成了 E9 跳转，跟到 0x%llX，prologue 匹配，挂目标",
                    static_cast<unsigned long long>(kLookPullRva),
                    static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(dest)));
            } else {
                log("瞄准: RVA 0x%llX 处是 E9 跳转，目标 0x%llX 的 prologue 也不匹配"
                    "（%02X %02X %02X %02X），不在那里挂",
                    static_cast<unsigned long long>(kLookPullRva),
                    static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(dest)),
                    dest_head[0], dest_head[1], dest_head[2], dest_head[3]);
            }
        }
    }
    if (target == nullptr) {
        std::size_t hits = 0;
        std::uint8_t* found = scan_game_image(base, image_size, kLookPullSignature,
                                              sizeof(kLookPullSignature), &hits);
        std::uint8_t before = 0xFF;
        const bool aligned =
            found != nullptr && read_guarded(found - 1, &before, 1) &&
            (before == 0xCC || before == 0x90 || before == 0x00);
        if (found != nullptr && hits == 1 && aligned) {
            target = found;
            source = 2;
            log("瞄准: RVA 0x%llX 的 prologue 不匹配，镜像内按 24 字节特征码唯一定位到 "
                "look_pull @ 0x%llX",
                static_cast<unsigned long long>(kLookPullRva),
                static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(found)));
        } else {
            log("瞄准: 原生 1:1 关闭 —— RVA 0x%llX 的 prologue 不匹配，镜像内特征码命中 %zu 处%s；"
                "挂错函数会崩游戏，所以这次不挂",
                static_cast<unsigned long long>(kLookPullRva), hits,
                aligned ? "" : "（最近一处前面不是对齐填充）");
            return false;
        }
    }
    if (!ensure_minhook()) {
        return false;
    }
    const MH_STATUS status = MH_CreateHook(target, reinterpret_cast<void*>(&detour_look_pull),
                                           reinterpret_cast<void**>(&g_real_look_pull));
    g_look_mh_status.store(static_cast<int>(status), std::memory_order_relaxed);
    if (status != MH_OK) {
        log("瞄准: 挂钩 look_pull 失败（MinHook %d）", static_cast<int>(status));
        g_real_look_pull = nullptr;
        return false;
    }
    MH_EnableHook(target);
    g_look_target = target;
    g_look_src.store(source, std::memory_order_relaxed);
    g_look_hooked.store(true, std::memory_order_release);
    log("瞄准: 已挂钩 look_pull @ 0x%llX（游戏镜像 0x%llX + 0x%llX，%s），原生 1:1 可用",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(target)),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(base)),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(target) -
                                        reinterpret_cast<std::uintptr_t>(base)),
        source == 1 ? "prologue 与 1.0.2.1 一致"
                    : (source == 2 ? "特征码唯一定位" : "跟随 E9 跳转"));
    return true;
}

HMODULE find_auto_centre_module(std::uint8_t** target_out) {
    HANDLE process = GetCurrentProcess();
    HMODULE modules[512]{};
    DWORD needed = 0;
    if (EnumProcessModules(process, modules, sizeof(modules), &needed) == FALSE) {
        log("相机: 枚举已加载模块失败（错误码 %lu）", GetLastError());
        return nullptr;
    }
    const DWORD count = needed / static_cast<DWORD>(sizeof(HMODULE));
    HMODULE best = nullptr;
    std::uint8_t* best_target = nullptr;
    std::size_t best_size = 0;
    for (DWORD i = 0; i < count && i < 512; ++i) {
        MODULEINFO info{};
        if (GetModuleInformation(process, modules[i], &info, sizeof(info)) == FALSE ||
            info.lpBaseOfDll == nullptr ||
            info.SizeOfImage <= kAutoCentreRva + sizeof(kAutoCentrePrologue)) {
            continue;
        }
        auto* target = static_cast<std::uint8_t*>(info.lpBaseOfDll) + kAutoCentreRva;
        MEMORY_BASIC_INFORMATION region{};
        if (VirtualQuery(target, &region, sizeof(region)) == 0 || region.State != MEM_COMMIT ||
            region.AllocationBase != info.lpBaseOfDll ||
            (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 ||
            target + sizeof(kAutoCentrePrologue) >
                static_cast<std::uint8_t*>(region.BaseAddress) + region.RegionSize) {
            continue;
        }
        std::uint8_t bytes[sizeof(kAutoCentrePrologue)]{};
        std::memcpy(bytes, target, sizeof(bytes));
        if (std::memcmp(bytes, kAutoCentrePrologue, sizeof(bytes)) != 0) {
            continue;
        }
        if (best == nullptr || info.SizeOfImage > best_size) {
            best = modules[i];
            best_target = target;
            best_size = info.SizeOfImage;
        }
    }
    *target_out = best_target;
    return best;
}

bool install_camera_hook() {
    if (g_cam_hooked) {
        return true;
    }
    std::uint8_t* target = nullptr;
    std::wstring source;
    HMODULE game_module = find_auto_centre_module(&target);
    if (game_module != nullptr && target != nullptr) {
        wchar_t module_path[MAX_PATH]{};
        const DWORD path_len = GetModuleFileNameW(game_module, module_path, MAX_PATH);
        source = path_len > 0 ? module_path : L"<unknown module>";
        log("相机: 在模块 %s 的 +0x00B69900 找到 auto_centre_update",
            utf8_from_wide(source).c_str());
    } else {
        bool exact = false;
        PeIdentity identity{};
        std::uint8_t* image = find_mapped_game_image(&exact, &identity);
        if (image == nullptr) {
            log("相机: 找不到 1.0.2.1 的游戏镜像（模块列表和映射镜像里都没有匹配的 auto_centre_update prologue；不是 1.0.2.1 或游戏还没加载？），跳过相机钩子");
            return false;
        }
        target = image + kAutoCentreRva;
        source = exact ? L"映射镜像（image_size/时间戳与 1.0.2.1 一致）"
                       : L"映射镜像（image_size/时间戳与 1.0.2.1 不同，按 prologue 匹配）";
        log("相机: 在映射镜像 0x%llX（image_size=0x%X timestamp=0x%08X）的 +0x00B69900 找到 auto_centre_update",
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(image)),
            identity.image_size, identity.timestamp);
    }

    if (!ensure_minhook()) {
        return false;
    }
    const MH_STATUS status = MH_CreateHook(target, reinterpret_cast<void*>(&detour_auto_centre),
                                           reinterpret_cast<void**>(&g_real_auto_centre));
    if (status != MH_OK) {
        log("相机: 挂钩 0x00B69900 失败（MinHook %d）", static_cast<int>(status));
        g_real_auto_centre = nullptr;
        return false;
    }
    MH_EnableHook(target);
    g_cam_target = target;
    g_game_base.store(reinterpret_cast<std::uintptr_t>(target) - kAutoCentreRva,
                      std::memory_order_release);
    g_cam_hooked = true;
    log("相机: 已挂钩 auto_centre_update @ 0x%llX（%s + 0x00B69900）",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(target)),
        utf8_from_wide(source).c_str());
    return true;
}

void uninstall_camera_hook() {
    if (!g_cam_hooked) {
        return;
    }
    g_cam_hooked = false;
    if (g_cam_target != nullptr) {
        MH_DisableHook(g_cam_target);
        MH_RemoveHook(g_cam_target);
    }
    g_cam_target = nullptr;
    g_real_auto_centre = nullptr;
    g_game_base.store(0, std::memory_order_release);
}
