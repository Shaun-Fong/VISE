// 玩家状态：ECS 内存判定载具类型 / 动作状态，供相机与按键映射使用。
#include "ac_common.hpp"// ---------------------------------------------------------------------------
// 步行 / 载具上下文判定（ECS 内存，照抄 larp / vodka `vehicle.rs` 的 seat()）
//
// 原生 PLAYER_PED_ID + IS_PED_IN_ANY_VEHICLE 在这台机器上一直返回“步行”，
// 所以改成直接读游戏内存：LOCAL_PLAYER 全局拿到本地 CPed 指针（+0x9C 是
// 实体句柄），再从 ECS 组件表里取 CPed 的 0x47 号组件（flags & 0x20 表示在
// 载具里，+0x898 是 CVehicle*），取不到再看 0x46 号组件（+0xDB2 bit0，
// +0xDA0 是 CVehicle*）。偏移全部来自 1.0.2.1。
//
// 拿到 CVehicle* 后再读模型类型，区分地面 / 飞机 / 船（vodka 的
// classify_driver_seat）：CVehicle+0x20 -> CVehicleModelInfo*，+0x99 & 0x07
// 必须等于 5（载具模型），+0x1DC 是模型类型位掩码。
// ---------------------------------------------------------------------------
constexpr std::uintptr_t kLocalPlayerGlobal = 0x0AB56E38;  // u64 CPed*
constexpr std::uintptr_t kPedCompStrideGlobal = 0x0ABBEECC; // u32
constexpr std::uintptr_t kPedCompMapGlobal = 0x0ABBEED8;    // u64
constexpr std::uintptr_t kPedCompPoolsGlobal = 0x0ABBEEE8;  // u64
constexpr std::uint32_t kInvalidHandleIdx = 0x0001FFFFu;
constexpr std::uintptr_t kPedCompVehicleId = 0x47;
constexpr std::uintptr_t kPedCompVehicleAltId = 0x46;
constexpr std::uint32_t kPedInVehicleBit = 0x20u;
constexpr std::uint8_t kEntityTypePed = 3;
constexpr std::uint8_t kEntityTypeVehicle = 2;

constexpr std::uintptr_t kVehicleModelInfoOff = 0x20;
constexpr std::uintptr_t kModelInfoTypeOff = 0x99;
constexpr std::uintptr_t kModelInfoVehicleTypeOff = 0x1DC;
constexpr std::uint8_t kModelInfoVehicleTag = 5;
constexpr std::uint8_t kModelInfoTagMask = 0x07;
constexpr std::uint32_t kVehicleTypeAircraftMask = 0x62u;  // bit 1/5/6：飞机、直升机
constexpr std::uint32_t kVehicleTypeBoatMask = 0x0E00u;    // bit 9/10/11：船、潜艇

bool find_ped_component(const std::uint8_t* base, std::uint32_t ped_handle,
                        std::uintptr_t comp_id, const std::uint8_t*& comp) {
    if ((ped_handle & 0x003E0000u) != 0x00060000u) {
        return false;
    }
    std::uint32_t stride = 0;
    std::uint64_t map = 0;
    std::uint64_t pools = 0;
    if (!read_mem(base + kPedCompStrideGlobal, stride) || stride == 0 || stride > 0x400) {
        return false;
    }
    if (!read_mem(base + kPedCompMapGlobal, map) || !read_mem(base + kPedCompPoolsGlobal, pools)) {
        return false;
    }
    const std::uint32_t index = ped_handle & kInvalidHandleIdx;
    if (index >= 0x10000u) {
        return false;
    }
    std::uint16_t slot = 0;
    const auto slot_address = map + (static_cast<std::uint64_t>(index) * stride + comp_id) * 2u;
    if (!read_mem(reinterpret_cast<const void*>(slot_address), slot) || slot == 0xFFFFu) {
        return false;
    }
    std::uint64_t pool_base = 0;
    std::uint64_t element_size = 0;
    if (!read_mem(reinterpret_cast<const void*>(pools + comp_id * 16u), pool_base) ||
        !read_mem(reinterpret_cast<const void*>(pools + comp_id * 16u + 8u), element_size)) {
        return false;
    }
    if (element_size == 0 || element_size > 0x40000u) {
        return false;
    }
    comp = reinterpret_cast<const std::uint8_t*>(pool_base + static_cast<std::uint64_t>(slot) * element_size);
    return true;
}

bool entity_is_type(const std::uint64_t address, std::uint8_t type) {
    std::uint8_t actual = 0;
    return address != 0 &&
           read_mem(reinterpret_cast<const void*>(address + 0x30), actual) && actual == type;
}

// CVehicle* -> 地面 / 飞机 / 船。模型信息读不到时按地面载具处理（最常见），
// 不会因为模型表异常把“正在开车”误判成步行。
int classify_vehicle(std::uint64_t vehicle, std::uint32_t* model_type_out) {
    if (model_type_out != nullptr) {
        *model_type_out = 0;
    }
    if (vehicle == 0) {
        return kKindGround;
    }
    std::uint64_t model_info = 0;
    if (!read_mem(reinterpret_cast<const void*>(vehicle + kVehicleModelInfoOff), model_info) ||
        model_info == 0) {
        return kKindGround;
    }
    const auto* info = reinterpret_cast<const std::uint8_t*>(model_info & ~std::uint64_t{0x0F});
    std::uint8_t tag = 0;
    if (!read_mem(info + kModelInfoTypeOff, tag) ||
        (tag & kModelInfoTagMask) != kModelInfoVehicleTag) {
        return kKindGround;
    }
    std::uint32_t model_type = 0;
    if (!read_mem(info + kModelInfoVehicleTypeOff, model_type)) {
        return kKindGround;
    }
    if (model_type_out != nullptr) {
        *model_type_out = model_type;
    }
    if ((model_type & kVehicleTypeAircraftMask) != 0) {
        return kKindAircraft;
    }
    if ((model_type & kVehicleTypeBoatMask) != 0) {
        return kKindBoat;
    }
    return kKindGround;
}

int ecs_vehicle_kind(const std::uint8_t* base, bool* known, EcsDiag* diag = nullptr) {
    *known = false;
    if (diag != nullptr) {
        *diag = EcsDiag{};
    }
    std::uint64_t player = 0;
    if (base == nullptr || !read_mem(base + kLocalPlayerGlobal, player) || player == 0) {
        return kKindWalking;
    }
    if (diag != nullptr) {
        diag->player = player;
    }
    std::uint8_t type = 0;
    if (!read_mem(reinterpret_cast<const void*>(player + 0x30), type) || type != kEntityTypePed) {
        return kKindWalking;
    }
    std::uint32_t handle = 0;
    if (!read_mem(reinterpret_cast<const void*>(player + 0x9C), handle)) {
        return kKindWalking;
    }
    *known = true;
    if (diag != nullptr) {
        diag->handle = handle;
    }
    const std::uint8_t* comp = nullptr;
    if (find_ped_component(base, handle, kPedCompVehicleId, comp)) {
        std::uint32_t flags = 0;
        std::uint64_t vehicle = 0;
        const bool read_ok = read_mem(comp + 0x10, flags) && read_mem(comp + 0x898, vehicle);
        if (diag != nullptr) {
            diag->comp_found = true;
            diag->comp_vehicle = reinterpret_cast<std::uintptr_t>(comp);
            if (read_ok) {
                diag->flags = flags;
                diag->vehicle = vehicle;
            }
        }
        if (read_ok && (flags & kPedInVehicleBit) != 0 &&
            entity_is_type(vehicle, kEntityTypeVehicle)) {
            return classify_vehicle(vehicle, diag != nullptr ? &diag->model_type : nullptr);
        }
    }
    if (find_ped_component(base, handle, kPedCompVehicleAltId, comp)) {
        std::uint8_t bit = 0;
        std::uint64_t vehicle = 0;
        if (read_mem(comp + 0xDB2, bit) && (bit & 1u) != 0 && read_mem(comp + 0xDA0, vehicle) &&
            entity_is_type(vehicle, kEntityTypeVehicle)) {
            if (diag != nullptr) {
                diag->vehicle = vehicle;
            }
            return classify_vehicle(vehicle, diag != nullptr ? &diag->model_type : nullptr);
        }
    }
    return kKindWalking;
}

bool read_pe_identity(const std::uint8_t* base, PeIdentity* out) {
    std::uint8_t dos[0x40]{};
    if (!read_guarded(base, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') {
        return false;
    }
    const auto lfanew = *reinterpret_cast<const std::uint32_t*>(dos + 0x3C);
    if (lfanew < 0x40u || lfanew > 0x1000u) {
        return false;
    }
    std::uint8_t nt[0x108]{};  // IMAGE_NT_HEADERS64
    if (!read_guarded(base + lfanew, nt, sizeof(nt)) || nt[0] != 'P' || nt[1] != 'E' ||
        nt[2] != 0 || nt[3] != 0) {
        return false;
    }
    out->timestamp = *reinterpret_cast<const std::uint32_t*>(nt + 8);
    const auto magic = *reinterpret_cast<const std::uint16_t*>(nt + 24);
    if (magic != 0x20Bu && magic != 0x10Bu) {
        return false;
    }
    out->image_size = *reinterpret_cast<const std::uint32_t*>(nt + 24 + 56);
    return out->image_size != 0;
}

// 扫进程里所有映射的 PE，在 +0x00B69900 处找匹配的 prologue；优先
// profiles/1.0.2.1.json 里记录的 image_size + COFF 时间戳完全一致的那个。
std::uint8_t* find_mapped_game_image(bool* exact_out, PeIdentity* identity_out) {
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
            if (read_pe_identity(candidate, &identity) &&
                identity.image_size > kAutoCentreRva + 0x2000u) {
                std::uint8_t bytes[sizeof(kAutoCentrePrologue)]{};
                if (read_guarded(candidate + kAutoCentreRva, bytes, sizeof(bytes)) &&
                    std::memcmp(bytes, kAutoCentrePrologue, sizeof(bytes)) == 0) {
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

std::string compact_player_state(const vise_ps::PlayerState& st) {
    std::string out;
    if (st.in_vehicle()) {
        out = "载具·";
        out += vise_ps::vehicle_kind_name(st.vehicle_kind);
    } else {
        out = "步行";
    }

    static const struct {
        vise_ps::PFlag flag;
        const char* name;
    } kNames[] = {
        {vise_ps::kSprint, "冲刺"},       {vise_ps::kJump, "跳跃"},
        {vise_ps::kFall, "下落"},         {vise_ps::kClimb, "攀爬"},
        {vise_ps::kSwim, "游泳"},         {vise_ps::kDive, "下潜"},
        {vise_ps::kUnderwater, "水下"},   {vise_ps::kParachute, "跳伞"},
        {vise_ps::kRagdoll, "布娃娃"},    {vise_ps::kDead, "死亡"},
        {vise_ps::kIncapacitated, "失能"}, {vise_ps::kArmed, "持枪"},
        {vise_ps::kAiming, "瞄准"},       {vise_ps::kTargeting, "锁定"},
        {vise_ps::kCombat, "战斗"},       {vise_ps::kMelee, "近战"},
        {vise_ps::kActionMode, "潜行"},   {vise_ps::kEnteringCover, "进掩体"},
        {vise_ps::kAimingFromCover, "掩体瞄准"}, {vise_ps::kCarrying, "搬运"},
        {vise_ps::kJumpingOutOfVehicle, "跳车"}, {vise_ps::kSittingInVehicle, "坐姿"},
    };

    int used = 0;
    for (const auto& entry : kNames) {
        if (st.has(entry.flag) && used < 6) {
            out += ' ';
            out += entry.name;
            ++used;
        }
    }
    return out;
}
