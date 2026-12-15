// player_state.hpp — 玩家状态底层支持库（header-only，C++20）
//
// 目标：把所有“角色当前在干什么”的判定收在一处，供其他 .asi 插件 / 工具复用。
// 只读，不写游戏内存：全部通过 host API 调 1.0.2.1 的已逆向原生。
//
// 用法（在 tick 线程里，每秒 2 次即可）：
//
//   #include "player_state.hpp"
//   vise_ps::Reader reader(host);          // host = vise_host_api_v1*
//   vise_ps::PlayerState st;
//   if (reader.poll(st)) {
//       log("%s", st.describe().c_str());
//   }
//
// 约定：
//   * 所有原生必须在脚本 tick 线程调用，不能在菜单/HUD 渲染回调里调用。
//   * poll() 失败时 state.valid = false，last_error() 给出原因（中文）。
//   * 标志位是稳定的位掩码，新增状态只加位，不改旧位的含义。
//   * 原生返回 0（还没生成玩家 / 加载中）时 valid = false，但不算错误。

#pragma once

#include <vise.hpp>

#include <cstdint>
#include <cstdio>
#include <string>

namespace vise_ps {

// 载具大类。None = 不在载具里；Unknown = 在载具里但类号不认识。
enum class VehicleKind : std::uint8_t {
    None = 0,
    Ground = 1,
    Aircraft = 2,
    Boat = 3,
    Unknown = 4,
    Bicycle = 5, // 脚踏自行车（摩托 / 电动车仍算 Ground）
};

const char* vehicle_kind_name(VehicleKind kind) noexcept;

// 玩家状态位。位值固定，方便外部持久化 / 跨插件传递。
enum PFlag : std::uint32_t {
    kOnFoot = 1u << 0,             // 步行（不在任何载具里）
    kInVehicle = 1u << 1,          // 在载具里
    kSprint = 1u << 2,             // 冲刺
    kJump = 1u << 3,               // 跳跃中
    kFall = 1u << 4,               // 下落中
    kClimb = 1u << 5,              // 攀爬中
    kSwim = 1u << 6,               // 游泳
    kDive = 1u << 7,               // 跳水 / 下潜动作
    kUnderwater = 1u << 8,         // 在水下
    kParachute = 1u << 9,          // 跳伞自由落体
    kRagdoll = 1u << 10,           // 布娃娃
    kDead = 1u << 11,              // 死亡 / 濒死
    kIncapacitated = 1u << 12,     // 倒地失能
    kArmed = 1u << 13,             // 持枪
    kAiming = 1u << 14,            // 瞄准（PED::_IS_PED_AIMING）
    kTargeting = 1u << 15,         // 锁定目标
    kCombat = 1u << 16,            // 战斗中
    kMelee = 1u << 17,             // 近战
    kActionMode = 1u << 18,        // 潜行 / 动作模式（PED::_GET_PED_MODE，非 0 = 潜行）
    kEnteringCover = 1u << 19,     // 正在进入掩体
    kAimingFromCover = 1u << 20,   // 在掩体里瞄准
    kCarrying = 1u << 21,          // 手里搬着东西
    kJumpingOutOfVehicle = 1u << 22, // 跳车
    kSittingInVehicle = 1u << 23,  // 坐在载具座位上
};

constexpr std::uint32_t kFlagCount = 24u;

// GTA6 1.0.2.1 的实体参数是 16 字节（两个 qword），不是 32 位脚本句柄。
// 原生实现里都是 `vmovups xmm0,[args]` 一次拷 16 字节再解析，所以必须原样传回两个 qword。
struct Entity {
    std::uint64_t lo = 0;
    std::uint64_t hi = 0;

    bool valid() const noexcept { return (lo | hi) != 0u; }
    bool operator==(const Entity& other) const noexcept {
        return lo == other.lo && hi == other.hi;
    }
};

struct PlayerState {
    bool valid = false;                 // 本轮读到玩家
    Entity ped;                         // PLAYER_PED_ID（128 位实体 id）
    Entity vehicle;                     // 当前使用的载具（invalid = 没有）
    int vehicle_class = -1;             // GET_VEHICLE_CLASS 原始值（eVehicleClass）
    std::uint64_t vehicle_model = 0u;   // GET_ENTITY_MODEL(载具) 原始 64 位模型哈希
    bool is_bicycle = false;            // VEHICLE::IS_THIS_MODEL_A_BICYCLE
    bool is_motorcycle = false;         // VEHICLE::IS_THIS_MODEL_A_BIKE
    int parachute_state = -1;           // GET_PED_PARACHUTE_STATE 原始值
    bool phone_active = false;          // MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE（举起手机的瞬间为 1）
    int phone_state = -1;               // MOBILE::_GET_MOBILE_PHONE_STATE_FOR_PED 原始值（手机界面开着时实测为 9）
    bool phone_task_running = false;    // PED::IS_PED_RUNNING_MOBILE_PHONE_TASK（第二参数 FALSE）
    bool phone_task_loose = false;      // 同一原生第二参数 TRUE，仅作诊断（检查更宽松）
    bool phone_cam_active = false;      // MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED（0.17.17：手机相机激活）
    int phone_mode = -1;                // MOBILE::_GET_PLAYER_MOBILE_PHONE_MODE（0.17.17，仅作诊断）
    std::uint64_t phone_model = 0u;     // MOBILE::_GET_MOBILE_PHONE_MODEL_FOR_PED
    std::uint64_t held_model = 0u;      // GET_ENTITY_MODEL(_GET_CURRENTLY_HELD_ENTITY)
    std::uint64_t carried_model = 0u;   // GET_ENTITY_MODEL(_GET_FIRST_ENTITY_PED_IS_CARRYING)
    bool phone_prop_held = false;       // 手持/搬运实体模型 == 手机模型（0.17.18：真正的手机道具）
    VehicleKind vehicle_kind = VehicleKind::None;
    std::uint32_t flags = 0u;           // PFlag 位掩码
    Entity interaction;                 // 当前可交互 / 拾取目标（invalid = 没有）

    bool has(PFlag flag) const noexcept {
        return (flags & static_cast<std::uint32_t>(flag)) != 0u;
    }
    bool on_foot() const noexcept { return has(kOnFoot); }
    bool in_vehicle() const noexcept { return has(kInVehicle); }

    // 正在用手机：手机拿在手里时游戏自己吃输入，键位表要换成 [phone]。
    // _IS_PED_MOBILE_PHONE_ACTIVE 只在举起手机那一瞬为 1；
    // _GET_MOBILE_PHONE_STATE_FOR_PED 只在手机界面打开时为 9（收起后回 0/-1）；
    // 0.17.16 起主判据是 PED::IS_PED_RUNNING_MOBILE_PHONE_TASK：从拿出手机到收起持续为 1，
    // 取消锁定、关闭手机界面后仍为 1（实机这时 ps 可能只剩 步行 + 搬运）。
    // 0.17.17 起把 _IS_CELL_CAM_ACTIVE_FOR_PED 也算进来：手机相机 / AI爽窥激活时即使
    // 手机任务暂时读不到，仍按手机处理；手机模式只用于诊断，暂不参与判定。
    // 0.17.18 起再加入真正的手机道具：当前手持/搬运实体的模型 == 手机模型。
    // 这是独立于瞄准输入的持久信号；不再用泛化的 锁定 + 搬运 推测手机。
    bool phone_in_use() const noexcept {
        return phone_task_running || phone_cam_active || phone_prop_held || phone_active ||
               phone_state > 0;
    }

    // 玩家状态是否要求 [phone] 键位表。手机 UI 打开由 ac_phone 的 phone_ui_open() 另行处理。
    // advance_control 的两处手机判断和单元测试都只调用这一个入口。
    bool phone_table_active() const noexcept {
        return phone_in_use();
    }

    // 中文一行描述，例如：
    // "步行 | 冲刺 瞄准 | 交互=0x1234"
    std::string describe() const;
};

// 读取器。一个实例持有一份 host 指针和一个错误串，可长期复用。
class Reader {
public:
    Reader() noexcept = default;
    explicit Reader(const vise_host_api_v1* host) noexcept : host_(host) {}

    void bind(const vise_host_api_v1* host) noexcept { host_ = host; }
    bool bound() const noexcept { return host_ != nullptr; }

    // 读一次状态。成功返回 true；没读到玩家 / 原生不可用返回 false。
    bool poll(PlayerState& out) noexcept;

    // 只读手机相关字段，供每个脚本 tick 快速判断要不要切换 [phone] 表。
    // 不读取载具、瞄准/搬运等其它状态；不写诊断字段（手机模式、宽松任务）。
    // 原生必须在脚本 tick 线程调用，不能在 getDefinition / 渲染回调里调。
    bool poll_phone(PlayerState& out) noexcept;

    // 最近一次失败原因（中文），没有失败时返回空串。
    const char* last_error() const noexcept { return error_; }

private:
    const vise_host_api_v1* host_ = nullptr;
    const char* error_ = "";

    bool fail(const char* reason) noexcept {
        error_ = reason;
        return false;
    }
};

inline const char* vehicle_kind_name(VehicleKind kind) noexcept {
    switch (kind) {
    case VehicleKind::None: return "无";
    case VehicleKind::Ground: return "地面";
    case VehicleKind::Aircraft: return "飞机";
    case VehicleKind::Boat: return "船";
    case VehicleKind::Bicycle: return "自行车";
    default: return "未知";
    }
}

namespace detail {

// 1.0.2.1 已逆向原生哈希（profiles/natives.1.0.2.1.json）。
inline constexpr std::uint64_t kNPlayerPedId = 0x6471F11FF69D8A77ull;
inline constexpr std::uint64_t kNGetVehiclePedIsUsing = 0xE5D157829F6B52FEull;
inline constexpr std::uint64_t kNGetVehicleClass = 0xB9A1D69F41F0839Eull;
inline constexpr std::uint64_t kNGetEntityModel = 0x6DEF2C9A2589560Cull;
inline constexpr std::uint64_t kNIsThisModelABicycle = 0xD7CA5AE9D45F5198ull;
inline constexpr std::uint64_t kNIsThisModelABike = 0xDEDA33888CCE42E0ull;
inline constexpr std::uint64_t kNIsPedInAnyVehicle = 0xE2DA35F466854298ull;
inline constexpr std::uint64_t kNIsPedSittingInAnyVehicle = 0x124601077D955A79ull;
inline constexpr std::uint64_t kNIsPedSprinting = 0xD3F03E97A81BA832ull;
inline constexpr std::uint64_t kNIsPedJumping = 0xFF5F4068312543A6ull;
inline constexpr std::uint64_t kNIsPedFalling = 0x0E3B205C046D5EFDull;
inline constexpr std::uint64_t kNIsPedClimbing = 0xB74019DCAC1734B0ull;
inline constexpr std::uint64_t kNIsPedSwimming = 0xED6A4B3D621CD89Cull;
inline constexpr std::uint64_t kNIsPedDiving = 0x901064EEAAD847DBull;
inline constexpr std::uint64_t kNIsPedSwimmingUnderWater = 0xAC66D0CB3FDB7965ull;
inline constexpr std::uint64_t kNGetPedParachuteState = 0x833686498630267Dull;
inline constexpr std::uint64_t kNIsPedInParachuteFreeFall = 0xF0E3EDFF82317425ull;
inline constexpr std::uint64_t kNIsPedRagdoll = 0xA7E3A4AAB81B1688ull;
inline constexpr std::uint64_t kNIsPedDeadOrDying = 0x7736AFC7CCE82124ull;
inline constexpr std::uint64_t kNIsPedIncapacitated = 0x2BFDD4D201674F42ull;
inline constexpr std::uint64_t kNIsPedArmed = 0xF5C1568E3496F097ull;
inline constexpr std::uint64_t kNIsPedAiming = 0x4A3021953243129Dull;
inline constexpr std::uint64_t kNIsPedTargettingAnything = 0x15E6BC7F1F299128ull;
inline constexpr std::uint64_t kNIsPedInCombat = 0x9959D871B7A60E03ull;
inline constexpr std::uint64_t kNIsPedInMeleeCombat = 0xE152AEA6B1DF64D3ull;
inline constexpr std::uint64_t kNIsPedUsingActionMode = 0x2F7A08BAFF18CB97ull;
// 1.0.2.1 的 IS_PED_USING_ACTION_MODE 对玩家恒为 false，改用 PED::_GET_PED_MODE：
// 实测站立/蹲下会给出不同值（0 = 普通，非 0 = 潜行/动作模式）。
inline constexpr std::uint64_t kNPedMode = 0xC70D608404473FE8ull;
inline constexpr std::uint64_t kNIsPedGoingIntoCover = 0xC81A652A609A243Aull;
inline constexpr std::uint64_t kNIsPedAimingFromCover = 0x95CCFF1AC6674ED8ull;
inline constexpr std::uint64_t kNIsPedJumpingOutOfVehicle = 0xDFBB49C9BCC22001ull;
inline constexpr std::uint64_t kNGetIsCarryingSomething = 0xC422CF44DBFC497Full;
inline constexpr std::uint64_t kNGetEntityPedIsInteractingWith = 0x060CE1CFB5EC3AE0ull;
// 手机：_IS_PED_MOBILE_PHONE_ACTIVE 只在举起手机那一瞬为真，
// _GET_MOBILE_PHONE_STATE_FOR_PED 在手机界面开着时为 9（收起后回 0 / -1）。
// 0.17.16：IS_PED_RUNNING_MOBILE_PHONE_TASK 才表示手机拿在手上（取消锁定 / 关闭界面仍为真），
// 1.0.2.1 签名 h,b->b；第二参数名未公开，同版本 Kerosene 传 FALSE。
inline constexpr std::uint64_t kNIsPedMobilePhoneActive = 0x7030AF245D52AA90ull;
inline constexpr std::uint64_t kNGetMobilePhoneStateForPed = 0xA0567FFC02A30D36ull;
inline constexpr std::uint64_t kNIsPedRunningMobilePhoneTask = 0x7D0DA88AD501AD08ull;
// 0.17.17：1.0.2.1 vi-natives 研究确认的签名（Ped -> BOOL / int）。
// _IS_CELL_CAM_ACTIVE_FOR_PED：手机相机任务激活时为真（手机拿在手里看相机时用）。
// _GET_PLAYER_MOBILE_PHONE_MODE：手机组件 +0x90 的模式，脚本使用 0..2；只做诊断。
inline constexpr std::uint64_t kNIsCellCamActiveForPed = 0xE2EB7E2EB1B8BA6Cull;
inline constexpr std::uint64_t kNGetPlayerMobilePhoneMode = 0xEE08AEB317290C94ull;
// 0.17.18：区分“手里拿着手机”和“手里拿着别的东西 + 瞄准锁定”。
// _GET_MOBILE_PHONE_MODEL_FOR_PED 返回手机模型哈希（qword）；
// _GET_CURRENTLY_HELD_ENTITY / _GET_FIRST_ENTITY_PED_IS_CARRYING 返回 16 字节实体。
// 两者都拿 GET_ENTITY_MODEL 后与手机模型比较；模型不匹配不算手机。
inline constexpr std::uint64_t kNGetMobilePhoneModelForPed = 0xC9C4698B309482AEull;
inline constexpr std::uint64_t kNGetCurrentlyHeldEntity = 0x4B9A8E71926063E3ull;
inline constexpr std::uint64_t kNGetFirstEntityPedIsCarrying = 0xB0D3D66927F932D5ull;
// 1.0.2.1 的模型谓词（u64 模型哈希 -> BOOL）；名称以 profiles/natives.1.0.2.1.json
// 和 scripts/sync-vi-natives.py 的二进制校验修正为准，不要用旧截图里的错名。
inline constexpr std::uint64_t kNIsThisModelAPlane = 0x535078529427C5E3ull;
inline constexpr std::uint64_t kNIsThisModelAHeli = 0x6241EB3F464A92E9ull;

inline constexpr int kVehicleClassMotorcycle = 8; // GTA 类号：摩托
inline constexpr int kVehicleClassBicycle = 13;    // GTA 类号：脚踏自行车
inline constexpr int kVehicleClassBoat = 14;
inline constexpr int kVehicleClassHelicopter = 15;
inline constexpr int kVehicleClassPlane = 16;

// GET_VEHICLE_CLASS 给的是 eVehicleClass（站点/资产分类，0..29），不是车型大类。
// 战斗机等会落在 MILITARY / 新类里，所以 0.17.15 起用完整模型哈希走飞机谓词补充判断；
// 模型谓词调用失败时仍退回 eVehicleClass 的旧映射。
inline bool phone_model_matches(std::uint64_t entity_model,
                                std::uint64_t phone_model) noexcept {
    return entity_model != 0u && phone_model != 0u && entity_model == phone_model;
}

// 手机相关的 BOOL 原生：实体后按 extra 追加参数（0=无，1=BOOL false，3=BOOL true）。
inline int phone_bool_native(const vise::Host& api, const Entity& ped, std::uint64_t hash,
                             int extra) noexcept {
    vise::NativeCall call;
    call.push_u64(ped.lo);
    call.push_u64(ped.hi);
    if (extra == 1) {
        call.push_bool(false);
    } else if (extra == 3) {
        call.push_bool(true);
    }
    if (api.invoke_native(hash, call) != VISE_OK) {
        return -1;
    }
    return call.return_bool(0) ? 1 : 0;
}

// 读取手机判定所需字段。diagnostics=true 时同时读“手机模式”和宽松手机任务，
// 这两个字段只用于诊断，不参与 phone_in_use()。
inline void read_phone_fields(const vise::Host& api, const Entity& ped, PlayerState& out,
                              bool diagnostics) noexcept {
    out.phone_active = phone_bool_native(api, ped, kNIsPedMobilePhoneActive, 0) == 1;

    {
        vise::NativeCall call;
        call.push_u64(ped.lo);
        call.push_u64(ped.hi);
        if (api.invoke_native(kNGetMobilePhoneStateForPed, call) == VISE_OK) {
            out.phone_state = call.return_i32(0);
        }
    }

    out.phone_task_running = phone_bool_native(api, ped, kNIsPedRunningMobilePhoneTask, 1) == 1;
    out.phone_cam_active = phone_bool_native(api, ped, kNIsCellCamActiveForPed, 0) == 1;

    if (diagnostics) {
        out.phone_task_loose =
            phone_bool_native(api, ped, kNIsPedRunningMobilePhoneTask, 3) == 1;
        vise::NativeCall mode_call;
        mode_call.push_u64(ped.lo);
        mode_call.push_u64(ped.hi);
        if (api.invoke_native(kNGetPlayerMobilePhoneMode, mode_call) == VISE_OK) {
            out.phone_mode = mode_call.return_i32(0);
        }
    }

    // 只有当前手持/搬运的实体模型确实是手机模型，才把“拿着手机”当成独立信号。
    {
        vise::NativeCall model_call;
        model_call.push_u64(ped.lo);
        model_call.push_u64(ped.hi);
        if (api.invoke_native(kNGetMobilePhoneModelForPed, model_call) == VISE_OK) {
            out.phone_model = model_call.return_u64(0);
        }
    }
    auto entity_model = [&api, &ped](std::uint64_t entity_native) -> std::uint64_t {
        vise::NativeCall entity_call;
        entity_call.push_u64(ped.lo);
        entity_call.push_u64(ped.hi);
        if (api.invoke_native(entity_native, entity_call) != VISE_OK) {
            return 0u;
        }
        Entity item;
        item.lo = entity_call.return_u64(0);
        item.hi = entity_call.return_u64(1);
        if (!item.valid()) {
            return 0u;
        }
        vise::NativeCall model_call;
        model_call.push_u64(item.lo);
        model_call.push_u64(item.hi);
        if (api.invoke_native(kNGetEntityModel, model_call) != VISE_OK) {
            return 0u;
        }
        return model_call.return_u64(0);
    };
    out.held_model = entity_model(kNGetCurrentlyHeldEntity);
    out.carried_model = entity_model(kNGetFirstEntityPedIsCarrying);
    out.phone_prop_held = phone_model_matches(out.held_model, out.phone_model) ||
                          phone_model_matches(out.carried_model, out.phone_model);
}

inline VehicleKind classify_vehicle_kind(int vehicle_class, bool model_is_plane,
                                         bool model_is_heli) noexcept {
    if (model_is_plane || model_is_heli) {
        return VehicleKind::Aircraft;
    }
    if (vehicle_class == kVehicleClassHelicopter || vehicle_class == kVehicleClassPlane) {
        return VehicleKind::Aircraft;
    }
    if (vehicle_class == kVehicleClassBoat) {
        return VehicleKind::Boat;
    }
    if (vehicle_class == kVehicleClassBicycle) {
        return VehicleKind::Bicycle;
    }
    if (vehicle_class >= 0) {
        return VehicleKind::Ground;
    }
    return VehicleKind::Unknown;
}

} // namespace detail

inline std::string PlayerState::describe() const {
    if (!valid) {
        return "状态: 无效（没读到玩家）";
    }
    std::string out = "状态: ";
    out += vehicle.valid() ? "载具" : "步行";

    static const struct {
        PFlag flag;
        const char* name;
    } kNames[] = {
        {kSprint, "冲刺"},       {kJump, "跳跃"},        {kFall, "下落"},
        {kClimb, "攀爬"},        {kSwim, "游泳"},        {kDive, "下潜"},
        {kUnderwater, "水下"},   {kParachute, "跳伞"},   {kRagdoll, "布娃娃"},
        {kDead, "死亡"},         {kIncapacitated, "失能"}, {kArmed, "持枪"},
        {kAiming, "瞄准"},       {kTargeting, "锁定"},   {kCombat, "战斗"},
        {kMelee, "近战"},        {kActionMode, "潜行"},  {kEnteringCover, "进掩体"},
        {kAimingFromCover, "掩体瞄准"}, {kCarrying, "搬运"}, {kJumpingOutOfVehicle, "跳车"},
        {kSittingInVehicle, "坐姿"},
    };

    bool first = true;
    for (const auto& entry : kNames) {
        if (has(entry.flag)) {
            out += first ? " | " : " ";
            out += entry.name;
            first = false;
        }
    }

    if (phone_task_running || phone_task_loose || phone_cam_active || phone_active ||
        phone_state > 0 || phone_mode > 0 || phone_prop_held || has(kCarrying)) {
        char buf[384]{};
        std::snprintf(buf, sizeof(buf),
                      " | 手机任务=%d 手机相机=%d 手机=%d(状态%d) 手机模式=%d 手机道具=%d"
                      " 手机模型=0x%016llX 手持模型=0x%016llX 搬运模型=0x%016llX",
                      phone_task_running ? 1 : 0, phone_cam_active ? 1 : 0,
                      phone_active ? 1 : 0, phone_state, phone_mode,
                      phone_prop_held ? 1 : 0,
                      static_cast<unsigned long long>(phone_model),
                      static_cast<unsigned long long>(held_model),
                      static_cast<unsigned long long>(carried_model));
        out += buf;
        if (phone_task_loose != phone_task_running) {
            std::snprintf(buf, sizeof(buf), " 任务宽松=%d", phone_task_loose ? 1 : 0);
            out += buf;
        }
    }
    if (vehicle.valid()) {
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), " | 载具类=%d(%s)", vehicle_class,
                      vehicle_kind_name(vehicle_kind));
        out += buf;
    }
    if (interaction.valid()) {
        char buf[48]{};
        std::snprintf(buf, sizeof(buf), " | 交互=0x%016llX%016llX",
                      static_cast<unsigned long long>(interaction.lo),
                      static_cast<unsigned long long>(interaction.hi));
        out += buf;
    }
    return out;
}

inline bool Reader::poll(PlayerState& out) noexcept {
    out = PlayerState{};
    if (host_ == nullptr) {
        return fail("player_state: host 为空");
    }
    vise::Host api(host_);
    if (!api.has_natives()) {
        return fail("player_state: 原生不可用（不在游戏线程 / 核心未加载）");
    }

    vise::NativeCall call;
    if (api.invoke_native(detail::kNPlayerPedId, call) != VISE_OK) {
        return fail("player_state: PLAYER_PED_ID 调用失败");
    }
    out.ped.lo = call.return_u64(0);
    out.ped.hi = call.return_u64(1);
    if (!out.ped.valid()) {
        return fail("player_state: 玩家还没生成");
    }

    out.valid = true;
    error_ = "";

    auto push_entity = [](vise::NativeCall& c, const Entity& e) {
        c.push_u64(e.lo);
        c.push_u64(e.hi);
    };

    // 实体参数固定占两个 qword，追加参数排在后面：1 = BOOL false，2 = i32 0，3 = BOOL true。
    auto bool_native = [&api, &push_entity, &out](std::uint64_t hash, int extra) -> int {
        vise::NativeCall c;
        push_entity(c, out.ped);
        if (extra == 1) {
            c.push_bool(false);
        } else if (extra == 2) {
            c.push_i32(0);
        } else if (extra == 3) {
            c.push_bool(true);
        }
        if (api.invoke_native(hash, c) != VISE_OK) {
            return -1;
        }
        return c.return_bool(0) ? 1 : 0;
    };

    auto set = [&out, &bool_native](std::uint64_t hash, PFlag flag, int extra = 0) {
        if (bool_native(hash, extra) == 1) {
            out.flags |= static_cast<std::uint32_t>(flag);
        }
    };

    // 1.0.2.1 的 IS_PED_USING_ACTION_MODE 对玩家恒为 false（站立、蹲下都是 0），
    // 所以潜行改用 PED::_GET_PED_MODE：非 0 视为处于潜行/动作模式。

    set(detail::kNIsPedInAnyVehicle, kInVehicle, 1);
    set(detail::kNIsPedSittingInAnyVehicle, kSittingInVehicle);
    set(detail::kNIsPedSprinting, kSprint);
    set(detail::kNIsPedJumping, kJump);
    set(detail::kNIsPedFalling, kFall);
    set(detail::kNIsPedClimbing, kClimb);
    set(detail::kNIsPedSwimming, kSwim);
    set(detail::kNIsPedDiving, kDive);
    set(detail::kNIsPedSwimmingUnderWater, kUnderwater);
    set(detail::kNIsPedInParachuteFreeFall, kParachute);
    set(detail::kNIsPedRagdoll, kRagdoll);
    set(detail::kNIsPedDeadOrDying, kDead, 1);
    set(detail::kNIsPedIncapacitated, kIncapacitated);
    set(detail::kNIsPedArmed, kArmed, 2);
    set(detail::kNIsPedAiming, kAiming);
    set(detail::kNIsPedTargettingAnything, kTargeting);
    set(detail::kNIsPedInCombat, kCombat, 2);
    set(detail::kNIsPedInMeleeCombat, kMelee);
    // 潜行：_GET_PED_MODE 的 1 才当潜行。跳伞时该值是 4（另有原生同时为 1），
    // 用 ==1 避免把跳伞误判成潜行。
    {
        vise::NativeCall c;
        push_entity(c, out.ped);
        if (api.invoke_native(detail::kNPedMode, c) == VISE_OK && c.return_i32(0) == 1) {
            out.flags |= static_cast<std::uint32_t>(kActionMode);
        }
    }
    set(detail::kNIsPedGoingIntoCover, kEnteringCover);
    set(detail::kNIsPedAimingFromCover, kAimingFromCover);
    set(detail::kNIsPedJumpingOutOfVehicle, kJumpingOutOfVehicle);

    if (!out.has(kInVehicle)) {
        out.flags |= static_cast<std::uint32_t>(kOnFoot);
    }

    // 载具实体与类号。
    {
        vise::NativeCall c;
        push_entity(c, out.ped);
        if (api.invoke_native(detail::kNGetVehiclePedIsUsing, c) == VISE_OK) {
            out.vehicle.lo = c.return_u64(0);
            out.vehicle.hi = c.return_u64(1);
        }
    }
    if (out.vehicle.valid()) {
        {
            vise::NativeCall c;
            push_entity(c, out.vehicle);
            if (api.invoke_native(detail::kNGetVehicleClass, c) == VISE_OK) {
                out.vehicle_class = c.return_i32(0);
            }
        }

        // 自行车 / 摩托用类号区分（实测 1.0.2.1：自行车 = 13、摩托 = 8）。
        // IS_THIS_MODEL_A_BICYCLE 对玩家自行车返回 false；模型哈希用于机型判断。
        if (out.vehicle_class == detail::kVehicleClassBicycle) {
            out.is_bicycle = true;
        } else if (out.vehicle_class == detail::kVehicleClassMotorcycle) {
            out.is_motorcycle = true;
        }

        // eVehicleClass 会把战斗机等军用飞机归到 MILITARY/新类，不能靠 15/16 判断。
        // GET_ENTITY_MODEL 在 1.0.2.1 返回 64 位模型哈希，再用模型谓词补充判断。
        bool model_is_plane = false;
        bool model_is_heli = false;
        {
            vise::NativeCall model_call;
            push_entity(model_call, out.vehicle);
            if (api.invoke_native(detail::kNGetEntityModel, model_call) == VISE_OK) {
                out.vehicle_model = model_call.return_u64(0);
                if (out.vehicle_model != 0u) {
                    vise::NativeCall plane_call;
                    plane_call.push_u64(out.vehicle_model);
                    if (api.invoke_native(detail::kNIsThisModelAPlane, plane_call) == VISE_OK) {
                        model_is_plane = plane_call.return_bool(0);
                    }
                    vise::NativeCall heli_call;
                    heli_call.push_u64(out.vehicle_model);
                    if (api.invoke_native(detail::kNIsThisModelAHeli, heli_call) == VISE_OK) {
                        model_is_heli = heli_call.return_bool(0);
                    }
                }
            }
        }
        out.vehicle_kind = detail::classify_vehicle_kind(
            out.vehicle_class, model_is_plane, model_is_heli);
    } else {
        out.vehicle_kind = VehicleKind::None;
    }

    // 降落伞：只靠 FREE_FALL 抓不到开伞后的滑翔，用状态原生补齐。
    // 0 = 没有伞，1 = 自由落体，2 = 正在开伞，3 = 伞已张开。
    {
        vise::NativeCall c;
        push_entity(c, out.ped);
        if (api.invoke_native(detail::kNGetPedParachuteState, c) == VISE_OK) {
            out.parachute_state = c.return_i32(0);
            if (out.parachute_state >= 1 && out.parachute_state <= 2) {
                out.flags |= static_cast<std::uint32_t>(kParachute);
            }
        }
    }

    // 手机：角色把手机拿出来时 UI 打开，键位要换成 [phone]。
    // 0.17.20 起完整轮询和每帧快速轮询共用同一份手机字段读取逻辑。
    detail::read_phone_fields(api, out.ped, out, true);

    // 搬运 / 交互目标。
    if (bool_native(detail::kNGetIsCarryingSomething, 0) == 1) {
        out.flags |= static_cast<std::uint32_t>(kCarrying);
    }
    {
        vise::NativeCall c;
        push_entity(c, out.ped);
        if (api.invoke_native(detail::kNGetEntityPedIsInteractingWith, c) == VISE_OK) {
            out.interaction.lo = c.return_u64(0);
            out.interaction.hi = c.return_u64(1);
        }
    }
    return true;
}

inline bool Reader::poll_phone(PlayerState& out) noexcept {
    out = PlayerState{};
    if (host_ == nullptr) {
        return fail("player_state: host 为空");
    }
    vise::Host api(host_);
    if (!api.has_natives()) {
        return fail("player_state: 原生不可用（不在游戏线程 / 核心未加载）");
    }

    vise::NativeCall call;
    if (api.invoke_native(detail::kNPlayerPedId, call) != VISE_OK) {
        return fail("player_state: PLAYER_PED_ID 调用失败");
    }
    out.ped.lo = call.return_u64(0);
    out.ped.hi = call.return_u64(1);
    if (!out.ped.valid()) {
        return fail("player_state: 玩家还没生成");
    }

    out.valid = true;
    error_ = "";
    detail::read_phone_fields(api, out.ped, out, false);
    return true;
}

} // namespace vise_ps
