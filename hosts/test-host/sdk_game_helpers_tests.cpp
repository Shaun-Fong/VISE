/*
 * Offline unit tests for VISE's header-only C++20 High-Level Modding SDK
 * (sdk/include/vise_game.hpp).
 *
 * Pure portable C++20: zero <Windows.h> dependency, zero runtime DLLs.
 * Verifies:
 *  - Compile-time (constexpr) joaat32 & model_hash64 test vectors and case folding
 *  - AlignedVec3 16-byte alignment & round-trip conversions
 *  - NativeInvoker argument/return marshaling, pointer out-params, overflow & failure paths
 *  - Every Player / Entity / Vehicle / World / Camera / Weapon wrapper's exact
 *    1.0.2.1 native hash, pushed cell count, argument slots, and return decoding
 */

#include <vise_game.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string_view>
#include <vector>

namespace {

using namespace vise::game;

// --- Compile-time (constexpr) hash & alignment verification ---

static_assert(joaat32("") == 0x00000000u);
static_assert(joaat32("a") == 0xCA2E9442u);
static_assert(joaat32("A") == joaat32("a"));
static_assert(joaat32("player") == 0x6F0783F5u);
static_assert(joaat32("PLAYER") == joaat32("player"));
static_assert(joaat32("adder") == 0xB779A091u);
static_assert(joaat32("extrasunny") == 0x97AA0A79u);
static_assert(joaat32("EXTRASUNNY") == joaat32("extrasunny"));
static_assert(joaat32("sunny") == 0x614A1F91u);
static_assert(joaat32("clear") == 0x36A83D84u);
static_assert(joaat32("rain") == 0x54A69840u);
static_assert(joaat32("thunder") == 0xB677829Fu);
static_assert(joaat32("hurricane") == 0x320D0951u);

static_assert(model_hash64("") == 0x0000000000000000ULL);
static_assert(model_hash64("a") == 0x85555565F6597889ULL);
static_assert(model_hash64("A") == model_hash64("a"));
static_assert(model_hash64("banshee") == 0x4892BE1F9E76DE37ULL);
static_assert(model_hash64("BANSHEE") == model_hash64("banshee"));
static_assert(model_hash64("tempesta") == 0xC5DFEB180225A12AULL);
static_assert(model_hash64("TeMpEsTa") == model_hash64("tempesta"));
static_assert(model_hash64("reclaimerclassic") == 0x272CFEA2B47C0A26ULL);
static_assert(model_hash64("RECLAIMERCLASSIC") == model_hash64("reclaimerclassic"));
static_assert(model_hash64("trailergooseneck") == 0x524EE43F28963650ULL);
static_assert(model_hash64("0123456789abcdefX") == 0x849F9ADA4D23D493ULL);
static_assert(model_hash64("The quick brown fox jumps over the lazy dog") == 0xBCE4E9FEE2AD86B3ULL);
static_assert(model_hash64("THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG") ==
              model_hash64("The quick brown fox jumps over the lazy dog"));
static_assert(model_hash64("a_c_alligator_01") == 0xE16499EB1B7A6734ULL);
static_assert(model_hash64("veh\\tempesta") == model_hash64("VEH/TEMPESTA"));

static_assert(alignof(AlignedVec3) == 16u);
static_assert(sizeof(AlignedVec3) == 16u);
static_assert(AlignedVec3::from_vec3({1.5f, -2.5f, 3.25f}).to_vec3().y == -2.5f);

// --- Wave 2 compile-time hash & enum verification ---

static_assert(Protagonist::kPersCharJason == 0x072B3FF4u);
static_assert(Protagonist::kPersCharJason == joaat32("player_jason"));
static_assert(Protagonist::kPersCharLucia == 0xD058819Fu);
static_assert(Protagonist::kPersCharLucia == joaat32("player_lucia"));

static_assert(Vehicle::kModNitrousBasic == joaat32("NITROUS_BOOST_BASIC"));
static_assert(Vehicle::kModTrackerBasic == joaat32("BASIC_TRACKER"));
static_assert(Vehicle::kModTrackerAdvanced == joaat32("ADVANCED_TRACKER"));
static_assert(Vehicle::kModTrackerMilitary == joaat32("MILITARY_TRACKER"));
static_assert(Vehicle::kModSlotBoost == joaat32("BOOST"));
static_assert(Vehicle::kModSlotTracker == joaat32("TRACKER"));
static_assert(Vehicle::kModSlotChassis == joaat32("CHASSIS"));
static_assert(Vehicle::kModSlotUtility == joaat32("UTILITY"));
static_assert(Vehicle::kModSlotPropsetExterior == joaat32("PROPSET_EXTERIOR"));
static_assert(Vehicle::kModSlotPropsetInterior == joaat32("PROPSET_INTERIOR"));
static_assert(Vehicle::kModSlotInteriorPropset == joaat32("INTERIOR_PROPSET"));
static_assert(Vehicle::kModSlotInterior == joaat32("INTERIOR"));
static_assert(Vehicle::kModSlotInteriorAccessories == joaat32("INTERIOR_ACCESSORIES"));
static_assert(Vehicle::kModSlotCargo == joaat32("CARGO"));
static_assert(Vehicle::kModSlotRoof == joaat32("ROOF"));
static_assert(Vehicle::kModSlotConvertibleRoof == joaat32("CONVERTIBLE_ROOF"));
static_assert(Vehicle::kModSlotPaint1Colour == joaat32("PAINT1_COLOUR"));
static_assert(Vehicle::kModSlotPaint2Colour == joaat32("PAINT2_COLOUR"));
static_assert(Vehicle::kModSlotPaint3Colour == joaat32("PAINT3_COLOUR"));

static_assert(static_cast<int32_t>(ExplosionTag::DontCare) == -1);
static_assert(static_cast<int32_t>(ExplosionTag::Grenade) == 0);
static_assert(static_cast<int32_t>(ExplosionTag::StickyBomb) == 1);
static_assert(static_cast<int32_t>(ExplosionTag::Molotov) == 2);
static_assert(static_cast<int32_t>(ExplosionTag::SmokeGrenade) == 13);
static_assert(static_cast<int32_t>(ExplosionTag::Rocket) == 38);
static_assert(static_cast<int32_t>(ExplosionTag::TankShell) == 40);
static_assert(static_cast<int32_t>(ExplosionTag::Flashbang) == 53);
static_assert(static_cast<int32_t>(ExplosionTag::ProximityMine) == 54);
static_assert(static_cast<int32_t>(ExplosionTag::BreachingCharge) == 58);
static_assert(static_cast<int32_t>(ExplosionTag::CarElectric) == 61);
static_assert(static_cast<int32_t>(ExplosionTag::DirWaterHydrantLow) == 63);
static_assert(!Fire::is_valid_explosion_tag(-2));
static_assert(Fire::is_valid_explosion_tag(-1));
static_assert(Fire::is_valid_explosion_tag(67));
static_assert(!Fire::is_valid_explosion_tag(68));

static_assert(Audio::kRadioOff == 0x077E9145u);
static_assert(Audio::kRadioOff == joaat32("OFF"));
static_assert(Audio::kRadioGenreAll == joaat32("Radio_Genre_All"));
static_assert(Audio::kRadioGenreOff == joaat32("Radio_Genre_Off"));
static_assert(Audio::kRadioGenreUnspecified == joaat32("Radio_Genre_Unspecified"));

static_assert(Object::kModelConstructionLift == model_hash64("Prop_Am_CS_Construction_Lift_01a_Anim"));
static_assert(Object::kModelDiggerBatchLod == model_hash64("digger_batchlod"));
static_assert(Object::kModelBulldozerBatchLod == model_hash64("bulldozer_batchlod"));
static_assert(Object::kModelDumpBatchLod == model_hash64("dump_batchlod"));
static_assert(static_cast<int32_t>(DispatchType::Invalid) == 0 && static_cast<int32_t>(DispatchType::PoliceRoadBlock) == 7);
static_assert(static_cast<int32_t>(DispatchType::OnFoot) == 10 && static_cast<int32_t>(DispatchType::PoliceDogs) == 11);
static_assert(static_cast<int32_t>(DispatchType::Unknown12) == 12 && static_cast<int32_t>(DispatchType::PolicePlane) == 13);
static_assert(!Law::is_valid_dispatch_type(-1) && Law::is_valid_dispatch_type(0) && Law::is_valid_dispatch_type(13) && !Law::is_valid_dispatch_type(14));
static_assert(Path::pack_vec2_cell(1.0f, -2.0f) == (static_cast<uint64_t>(0x3F800000u) | (static_cast<uint64_t>(0xC0000000u) << 32u)));
static_assert(detail::pack_f32_pair(1.0f, -2.0f) == Path::pack_vec2_cell(1.0f, -2.0f));
static_assert(Ragdoll::kTypeScript == joaat32("script"));
static_assert(Ragdoll::kTypeRelax == joaat32("relax"));
static_assert(Ragdoll::kTypeExplosion == joaat32("explosion"));
static_assert(Ragdoll::kBlockingFlagsMask == 0x001FFFFFu);
static_assert(sizeof(RagdollParams) == 0x80u);
static_assert(Object::kModelCraneBatchLod == model_hash64("crane_batchlod"));

static_assert(Graphics::kPostFxNightVision == 0xBA6F5E18u);
static_assert(Graphics::kPostFxThermalVision == 0x26B87DACu);
static_assert(Graphics::kPostFxCamPushInNeutral == joaat32("CamPushInNeutral"));
static_assert(Graphics::kPostFxUiPauseTransition == joaat32("UI_PauseTransition"));
static_assert(Graphics::kPostFxPlayerImpactFall == joaat32("PlayerImpactFall"));
static_assert(Graphics::kPostFxSwitchHudIn == joaat32("SwitchHUDIn"));
static_assert(Graphics::kPostFxHudPauseMenu == joaat32("HUD_PauseMenu"));

// --- Wave 3 compile-time Camera / Map / Streaming verification ---

static_assert(Camera::kCamDefaultAnimated == 0x397ED48Cu);
static_assert(Camera::kCamDefaultAnimated == joaat32("DEFAULT_ANIMATED_CAMERA"));
static_assert(Camera::kShakeDrunk == 0x38208C89u);
static_assert(Camera::kShakeDrunk == joaat32("DRUNK_SHAKE"));
static_assert(Camera::kShakeHand == 0xEC6AA82Du);
static_assert(Camera::kShakeHand == joaat32("HAND_SHAKE"));
static_assert(Camera::kMinFovDeg == 1.0f);
static_assert(Camera::kMaxFovDeg == 130.0f);

static_assert(Map::kColorWhite == 0x41DD2EAFu);
static_assert(Map::kColorWhite == joaat32("COLOR_WHITE"));
static_assert(Map::kColorYellow == 0x96085F9Cu);
static_assert(Map::kColorYellow == joaat32("COLOR_YELLOW"));
static_assert(Map::kColorRed == 0x333FC632u);
static_assert(Map::kColorRed == joaat32("COLOR_RED"));
static_assert(Map::kBlipStyleDebugPink == 0x9A7FB0BFu);
static_assert(Map::kBlipStyleDebugPink == joaat32("BLIP_STYLE_DEBUG_PINK"));
static_assert(Map::kBlipStyleNorth == 0xA41C8E01u);
static_assert(Map::kBlipStyleNorth == joaat32("BLIP_STYLE_NORTH"));
static_assert(Map::kBlipCompassNorth == 0xE6BBF69Du);
static_assert(Map::kBlipCompassNorth == joaat32("BLIP_COMPASS_NORTH"));
static_assert(Map::kBlipCompassSouth == 0xD2A0A319u);
static_assert(Map::kBlipCompassSouth == joaat32("BLIP_COMPASS_SOUTH"));
static_assert(Map::kBlipCompassEast == 0xB1974EAEu);
static_assert(Map::kBlipCompassEast == joaat32("BLIP_COMPASS_EAST"));
static_assert(Map::kBlipCompassWest == 0x490F931Eu);
static_assert(Map::kBlipCompassWest == joaat32("BLIP_COMPASS_WEST"));

static_assert(kMaxWantedLevel == 6);
static_assert(Player::kMaxWantedLevel == 6);
static_assert(Ped::kArmourZoneCount == 6);
static_assert(World::kMinSafeTimeScale > 0.0f);
static_assert(World::kMaxSafeTimeScale == 1.0f);

// --- Wave 4 compile-time Vehicle physics & controls constants ---

static_assert(Vehicle::kLightsOff == 1);
static_assert(Vehicle::kLightsOn == 2);
static_assert(Vehicle::kDoorLockNone == 0);
static_assert(Vehicle::kDoorLockUnlocked == 1);
static_assert(Vehicle::kDoorLockLocked == 2);
static_assert(Vehicle::kDoorLockPartially == 11);
static_assert(Vehicle::kMaxDoorLockStatus == 20);
static_assert(Vehicle::kScriptDoorCount == 6);
static_assert(Vehicle::kScriptWindowCount == 12);
static_assert(Vehicle::kScriptTyreCount == 8);
static_assert(Vehicle::kMinTopSpeedModPct == -99.0f);
static_assert(Vehicle::kMaxTopSpeedModPct == 100.0f);

// --- Wave 5 compile-time Inventory, Weapons & Combat constants ---

static_assert(Weapon::kDefaultLongarmCarryLimit == 2u);
static_assert(Weapon::kDefaultShortarmCarryLimit == 2u);
static_assert(Weapon::kDefaultClass1CarryLimit == 1u);
static_assert(Weapon::kMinLongarmCarryLimit == 1u);
static_assert(Weapon::kMaxLongarmCarryLimit == 50u);
static_assert(Weapon::kMinDamageType == 0);
static_assert(Weapon::kMaxDamageType == 18);
static_assert(Weapon::kDamageTypeCount == 19);

static_assert(Inventory::kCurrencyCash == 0x7C407083u);
static_assert(Inventory::kCurrencyCash == joaat32("CURRENCY_CASH"));
static_assert(Inventory::kPathsetWallet == 0x96F2DE61u);
static_assert(Inventory::kPathsetWallet == joaat32("PATHSET_PLAYER_CURRENCY"));
static_assert(Inventory::kPathsetBank == 0x545AA73Au);
static_assert(Inventory::kPathsetBank == joaat32("PATHSET_PLAYER_CURRENCY_BANK"));
static_assert(Inventory::kPathsetStash == 0xA1768710u);
static_assert(Inventory::kPathsetStash == joaat32("PATHSET_PLAYER_CURRENCY_STASH"));
static_assert(Inventory::kSlotNone == 0xA1212100u);
static_assert(Inventory::kSlotNone == joaat32("SLOTID_NONE"));
static_assert(Inventory::kSlotTool == 0xC4DE1C03u);
static_assert(Inventory::kSlotTool == joaat32("SLOTID_TOOL"));

// --- Wave 6 compile-time Weather, Clock & Water constants ---

static_assert(World::kWeatherThunder == 0xB677829Fu);
static_assert(World::kWeatherThunder == joaat32("THUNDER"));
static_assert(World::kWeatherHail == 0x75A9E268u);
static_assert(World::kWeatherHail == joaat32("HAIL"));
static_assert(World::kWeatherRain == 0x54A69840u);
static_assert(World::kWeatherRain == joaat32("RAIN"));
static_assert(World::kWeatherSnow == 0xEFB6EFF6u);
static_assert(World::kWeatherSnow == joaat32("SNOW"));
static_assert(World::kWeatherFog == 0xD61BDE01u);
static_assert(World::kWeatherFog == joaat32("FOG"));
static_assert(World::kWeatherSun == 0x47AE791Au);
static_assert(World::kWeatherSun == joaat32("SUN"));
static_assert(World::kWeatherWind == 0x35369828u);
static_assert(World::kWeatherWind == joaat32("WIND"));

static_assert(World::kDefaultMsPerGameMinute == 5000);
static_assert(Clock::kDefaultMsPerGameMinute == 5000);

static_assert(Water::kBeaufortAuto == -1);
static_assert(Water::kBeaufortMin == -1);
static_assert(Water::kBeaufortCalm == 0);
static_assert(Water::kBeaufortHurricane == 12);
static_assert(Water::kBeaufortMax == 12);
static_assert(Water::kDefaultCalmedWaveScaler == 1.0f);
static_assert(Water::kDefaultWaterHeightOffset == 0.0f);

// --- Wave 7 compile-time Ped Config Flags & Combat Attributes constants ---

static_assert(PedConfigFlag::kMinFlag == 0);
static_assert(PedConfigFlag::kMaxFlag == 1115);
static_assert(PedConfigFlag::kCount == 1116);
static_assert(PedConfigFlag::kDisableExitThroughWindscreen == 6);
static_assert(PedConfigFlag::kKeepRelationshipGroupAfterCleanUp == 31);
static_assert(PedConfigFlag::kPreventAutoShuffleToDriversSeat == 51);
static_assert(PedConfigFlag::kDisableExplosionReactions == 59);
static_assert(PedConfigFlag::kNoCriticalHits == 209);
static_assert(PedConfigFlag::kDrownsInWater == 211);
static_assert(PedConfigFlag::kNeverLeavesGroup == 222);
static_assert(PedConfigFlag::kInfiniteStamina == 540);
static_assert(PedConfigFlag::kDisablePlayerLockon == 724);
static_assert(!PedConfigFlag::is_valid(-1));
static_assert(PedConfigFlag::is_valid(0));
static_assert(PedConfigFlag::is_valid(1115));
static_assert(!PedConfigFlag::is_valid(1116));

// --- Wave 8 compile-time AcquaintanceType, Relationship & Population constants ---

static_assert(static_cast<int32_t>(AcquaintanceType::None) == 0);
static_assert(static_cast<int32_t>(AcquaintanceType::Respect) == 1);
static_assert(static_cast<int32_t>(AcquaintanceType::Like) == 2);
static_assert(static_cast<int32_t>(AcquaintanceType::Ignore) == 3);
static_assert(static_cast<int32_t>(AcquaintanceType::Dislike) == 4);
static_assert(static_cast<int32_t>(AcquaintanceType::Hate) == 5);

static_assert(Ped::kRelPlayer == 0x6F0783F5u);
static_assert(Ped::kRelPlayer == joaat32("PLAYER"));
static_assert(Ped::kRelCop == 0xA49E591Cu);
static_assert(Ped::kRelCop == joaat32("COP"));
static_assert(Ped::kRelMilitary == 0xAD7B8C13u);
static_assert(Ped::kRelMilitary == joaat32("MILITARY"));
static_assert(Ped::kRelLaw == 0x11CA4541u);
static_assert(Ped::kRelLaw == joaat32("LAW"));
static_assert(Ped::kRelCompanion == 0x880E50D5u);
static_assert(Ped::kRelCompanion == joaat32("COMPANION"));
static_assert(Ped::kRelNoRelationship == 0x252FF97Du);

static_assert(Population::kDefaultDensityMultiplier == 1.0f);
static_assert(Population::kDefaultChaosMultiplier == 3.0f);
static_assert(Population::kMaxScenarioPedDensity == 1.0f);

static_assert(CombatAttribute::kMinAttribute == 0);
static_assert(CombatAttribute::kMaxAttribute == 162);
static_assert(CombatAttribute::kCount == 163);
static_assert(CombatAttribute::kAlwaysFight == 7);
static_assert(CombatAttribute::kAlwaysFlee == 8);
static_assert(CombatAttribute::kPerfectAccuracy == 79);
static_assert(CombatAttribute::kUseCover == 102);
static_assert(CombatAttribute::kUseInfiniteClips == 107);
static_assert(CombatAttribute::kUseInfiniteClips == 0x6B);
static_assert(!CombatAttribute::is_valid(-1));
static_assert(CombatAttribute::is_valid(0));
static_assert(CombatAttribute::is_valid(162));
static_assert(!CombatAttribute::is_valid(163));

// --- Wave 9 compile-time Zones constants & display info alignment ---

static_assert(Zones::kZoneWorld == 0x9099ABE4u);
static_assert(Zones::kZoneWorld == joaat32("WORLD"));
static_assert(Zones::kWaterOcean == 0x7E8E05BFu);
static_assert(Zones::kWaterOcean == joaat32("OCEAN"));
static_assert(Zones::kWaterRiver == 0xBA8B3109u);
static_assert(Zones::kWaterRiver == joaat32("RIVER"));
static_assert(Zones::kWaterPool == 0xDA956BABu);
static_assert(Zones::kWaterPool == joaat32("POOL"));
static_assert(sizeof(Zones::LocationZoneDisplayInfo) == 32u);
static_assert(alignof(Zones::LocationZoneDisplayInfo) == 32u);

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

bool approx(float a, float b, float eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

uint64_t pack_f32(float v) noexcept
{
    return static_cast<uint64_t>(std::bit_cast<uint32_t>(v));
}

void write_return_vec3(vise_native_ctx_v1* ctx, vise::Vec3 v) noexcept
{
    const uint32_t bx = std::bit_cast<uint32_t>(v.x);
    const uint32_t by = std::bit_cast<uint32_t>(v.y);
    const uint32_t bz = std::bit_cast<uint32_t>(v.z);
    ctx->returns[0] = static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u);
    ctx->returns[1] = static_cast<uint64_t>(bz);
    ctx->return_count = 2u;
}

void write_return_handle(vise_native_ctx_v1* ctx, vise::NativeHandle h) noexcept
{
    ctx->returns[0] = h.lo;
    ctx->returns[1] = h.hi;
    ctx->return_count = 2u;
}

void write_return_u64(vise_native_ctx_v1* ctx, uint64_t v) noexcept
{
    ctx->returns[0] = v;
    ctx->return_count = 1u;
}

void write_return_f32(vise_native_ctx_v1* ctx, float v) noexcept
{
    write_return_u64(ctx, pack_f32(v));
}

struct RecordedCall {
    uint64_t hash = 0u;
    uint32_t arg_count = 0u;
    std::array<uint64_t, VISE_NATIVE_MAX_ARGS> args{};
};

struct MockHostState {
    bool natives_available = true;
    vise_status_t next_status = VISE_OK;
    bool return_invalid_get_player_ped = false;
    bool waypoint_active = true;
    bool ground_probe_ok = true;
    bool water_probe_ok = true;
    int32_t shape_handle = 77;
    int32_t shape_status = 2;
    int32_t shape_did_hit = 1;
    bool weapon_out_ok = true;
    bool ped_config_flag_result = true;
    bool entity_dead_result = true;
    bool blip_exists_result = true;
    bool blip_scale_result = true;

    vise::NativeHandle ped_handle{0x1111222233334444ULL, 0x5555666677778888ULL};
    vise::NativeHandle fallback_ped_handle{0xAAAABBBBCCCCDDDDULL, 0x123456789ABCDEF0ULL};
    vise::NativeHandle veh_handle{0x0F0E0D0C0B0A0908ULL, 0x0706050403020100ULL};
    vise::NativeHandle seat_ped_handle{0x2222333344445555ULL, 0x6666777788889999ULL};
    vise::NativeHandle partner_ped_handle{0x3333444455556666ULL, 0x777788889999AAAAULL};
    vise::NativeHandle perschar_handle{0x4444555566667777ULL, 0x88889999AAAABBBBULL};
    vise::NativeHandle obj_handle{0x5555666677778888ULL, 0x9999AAAABBBBCCCCULL};
    vise::NativeHandle ped_group_handle{0x6666777788889999ULL, 0xAAAABBBBCCCCDDDDULL};
    vise::NativeHandle thread_guid_handle{0x777788889999AAAAULL, 0xBBBBCCCCDDDDEEEEULL};
    vise::NativeHandle propset_handle{0x88889999AAAABBBBULL, 0xCCCCDDDDEEEEFFFFULL};

    std::vector<RecordedCall> calls;

    void clear() { calls.clear(); }

    static vise_status_t VISE_CALL query_capability(void* ctx, vise_str_view_t name,
                                                    int32_t* out_present)
    {
        auto* self = static_cast<MockHostState*>(ctx);
        if (!out_present)
            return VISE_ERR_INVALID_ARG;
        const std::string_view sv(name.data, name.len);
        if (sv == "natives") {
            *out_present = self->natives_available ? 1 : 0;
        } else {
            *out_present = 0;
        }
        return VISE_OK;
    }

    static vise_status_t VISE_CALL invoke_native(void* ctx, uint64_t native_hash,
                                                 vise_native_ctx_v1* call_ctx)
    {
        auto* self = static_cast<MockHostState*>(ctx);
        if (!call_ctx || call_ctx->size < sizeof(vise_native_ctx_v1))
            return VISE_ERR_INVALID_ARG;

        RecordedCall rec{};
        rec.hash = native_hash;
        rec.arg_count = call_ctx->arg_count;
        for (uint32_t i = 0u; i < call_ctx->arg_count && i < VISE_NATIVE_MAX_ARGS; ++i)
            rec.args[i] = call_ctx->args[i];
        self->calls.push_back(rec);

        if (self->next_status != VISE_OK)
            return self->next_status;

        using namespace vise::natives;
        switch (native_hash) {
        case PLAYER::PLAYER_ID:
            write_return_u64(call_ctx, 3u);
            break;
        case PLAYER::GET_PLAYER_PED:
            if (self->return_invalid_get_player_ped) {
                write_return_handle(call_ctx, {});
            } else {
                write_return_handle(call_ctx, self->ped_handle);
            }
            break;
        case PLAYER::PLAYER_PED_ID:
            write_return_handle(call_ctx, self->fallback_ped_handle);
            break;
        case PLAYER::GET_PLAYER_WANTED_LEVEL:
            write_return_u64(call_ctx, 4u);
            break;
        case PLAYER::IS_PLAYER_WANTED_LEVEL_GREATER:
            write_return_u64(call_ctx, 1u);
            break;
        case PLAYER::GET_MAX_WANTED_LEVEL:
            write_return_u64(call_ctx, 6u);
            break;
        case PED::GET_PED_MAX_HEALTH:
            write_return_u64(call_ctx, 250u);
            break;
        case PED::GET_PED_CONFIG_FLAG:
            write_return_u64(call_ctx, self->ped_config_flag_result ? 1u : 0u);
            break;
        case PED::_GET_PED_TOTAL_ARMOUR:
            write_return_f32(call_ctx, 420.5f);
            break;
        case PED::GET_VEHICLE_PED_IS_USING:
            write_return_handle(call_ctx, self->veh_handle);
            break;
        case PED::IS_PED_SHOOTING:
            write_return_u64(call_ctx, 1u);
            break;
        case PED::GET_PED_GROUP_INDEX:
            write_return_handle(call_ctx, self->ped_group_handle);
            break;
        case PED::ADD_RELATIONSHIP_GROUP:
            if (call_ctx->arg_count == 2u && call_ctx->args[1] != 0u) {
                *reinterpret_cast<uint32_t*>(static_cast<std::uintptr_t>(call_ctx->args[1])) =
                    static_cast<uint32_t>(call_ctx->args[0]);
            }
            write_return_u64(call_ctx, 1u);
            break;
        case PED::DELETE_PED:
            if (call_ctx->arg_count == 1u && call_ctx->args[0] != 0u) {
                const auto ptr_addr = static_cast<std::uintptr_t>(call_ctx->args[0]);
                if ((ptr_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                auto* h = reinterpret_cast<vise::NativeHandle*>(ptr_addr);
                *h = {}; // Simulates vmovups xmmword ptr [rsi], xmm0 zeroing 16 bytes
            }
            call_ctx->return_count = 0u;
            break;
        case ENTITY::DOES_ENTITY_EXIST:
            write_return_u64(call_ctx, 1u);
            break;
        case ENTITY::IS_ENTITY_DEAD:
            write_return_u64(call_ctx, self->entity_dead_result ? 1u : 0u);
            break;
        case ENTITY::DELETE_ENTITY:
            if (call_ctx->arg_count == 1u && call_ctx->args[0] != 0u) {
                const auto ptr_addr = static_cast<std::uintptr_t>(call_ctx->args[0]);
                if ((ptr_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                auto* h = reinterpret_cast<vise::NativeHandle*>(ptr_addr);
                *h = {}; // Simulates vmovups xmmword ptr [rsi], xmm0 zeroing 16 bytes
            }
            call_ctx->return_count = 0u;
            break;
        case ENTITY::GET_ENTITY_COORDS:
            write_return_vec3(call_ctx, {-2275.5f, -5708.25f, 4.5f});
            break;
        case ENTITY::GET_ENTITY_HEADING:
            write_return_f32(call_ctx, kPi * 0.5f); // 90 deg in radians
            break;
        case ENTITY::GET_ENTITY_ROTATION:
            write_return_vec3(call_ctx, {0.1f, 0.2f, 0.3f});
            break;
        case ENTITY::GET_ENTITY_FORWARD_VECTOR:
            write_return_vec3(call_ctx, {0.0f, 1.0f, 0.0f});
            break;
        case ENTITY::GET_ENTITY_SPEED:
            write_return_f32(call_ctx, 32.5f);
            break;
        case ENTITY::GET_ENTITY_SPEED_VECTOR:
            write_return_vec3(call_ctx, {10.0f, 20.0f, -1.5f});
            break;
        case ENTITY::GET_ENTITY_VELOCITY:
            write_return_vec3(call_ctx, {-3.5f, 4.25f, 1.0f});
            break;
        case ENTITY::GET_ENTITY_MODEL:
            write_return_u64(call_ctx, model_hash64("tempesta"));
            break;
        case ENTITY::GET_ENTITY_HEALTH:
            write_return_u64(call_ctx, 185u);
            break;
        case ENTITY::GET_ENTITY_MAX_HEALTH:
            write_return_u64(call_ctx, 300u);
            break;
        case VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY:
            write_return_u64(call_ctx, 1u);
            break;
        case VEHICLE::IS_VEHICLE_ON_ALL_WHEELS:
            write_return_u64(call_ctx, 1u);
            break;
        case VEHICLE::GET_LAST_PED_IN_VEHICLE_SEAT:
            write_return_handle(call_ctx, self->seat_ped_handle);
            break;
        case VEHICLE::GET_VEHICLE_ENGINE_HEALTH:
            write_return_f32(call_ctx, 0.875f);
            break;
        case VEHICLE::GET_VEHICLE_BODY_HEALTH:
            write_return_f32(call_ctx, 0.75f);
            break;
        case VEHICLE::GET_VEHICLE_PETROL_TANK_HEALTH:
            write_return_f32(call_ctx, 0.95f);
            break;
        case VEHICLE::_HAS_NITROUS:
        case VEHICLE::IS_NITROUS_ACTIVE:
            write_return_u64(call_ctx, 1u);
            break;
        case VEHICLE::_GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL:
            if (call_ctx->arg_count == 4u && call_ctx->args[2] != 0u && call_ctx->args[3] != 0u) {
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[2])) = 65.0f;
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[3])) = 48.75f;
            }
            call_ctx->return_count = 0u;
            break;
        case VEHICLE::GET_VEHICLE_DOOR_LOCK_STATUS:
            write_return_u64(call_ctx, 11u);
            break;
        case WEAPON::IS_WEAPON_VALID:
            write_return_u64(call_ctx, 1u);
            break;
        case WEAPON::HAS_PED_GOT_WEAPON:
            write_return_u64(call_ctx, 1u);
            break;
        case WEAPON::GET_CURRENT_PED_WEAPON:
            if (call_ctx->arg_count >= 3u && call_ctx->args[2] != 0u) {
                auto* out = reinterpret_cast<uint32_t*>(static_cast<std::uintptr_t>(call_ctx->args[2]));
                *out = 0x63701876u;
            }
            write_return_u64(call_ctx, self->weapon_out_ok ? 1u : 0u);
            break;
        case WEAPON::_REFILL_AMMO_IN_CURRENT_PED_WEAPON:
        case WEAPON::_GET_PED_UNLIMITED_AMMO_ALL_WEAPONS:
        case WEAPON::_GET_PED_UNLIMITED_AMMO_CLIP:
        case INVENTORY::_SET_LONGARM_CARRY_LIMIT:
        case INVENTORY::_RESET_LONGARM_CARRY_LIMIT:
            write_return_u64(call_ctx, 1u);
            break;
        case INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED:
            write_return_u64(call_ctx, 0xC0000003u); // Jason protagonist inventory ID
            break;
        case INVENTORY::_INVENTORY_GET_CHARACTER_INVENTORY_ID:
            write_return_u64(call_ctx, 0xC0000002u); // Lucia protagonist inventory ID
            break;
        case INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET: {
            const uint32_t pathset =
                call_ctx->arg_count >= 3u ? static_cast<uint32_t>(call_ctx->args[2]) : 0u;
            if (pathset == Inventory::kPathsetWallet) {
                write_return_u64(call_ctx, 25000ULL);
            } else if (pathset == Inventory::kPathsetBank) {
                write_return_u64(call_ctx, 5000000000ULL); // > 32-bit int64_t balance
            } else if (pathset == Inventory::kPathsetStash) {
                write_return_u64(call_ctx, 750000ULL);
            } else {
                write_return_u64(call_ctx, 42ULL);
            }
            break;
        }
        case CAMERA::GET_GAMEPLAY_CAM_COORD:
            write_return_vec3(call_ctx, {100.0f, 200.0f, 30.0f});
            break;
        case CAMERA::GET_GAMEPLAY_CAM_ROT:
            write_return_vec3(call_ctx, {0.0f, 0.0f, kPi * 0.5f}); // yaw = +90 deg -> forward = (-1, 0, 0)
            break;
        case CAMERA::GET_GAMEPLAY_CAM_FOV:
            write_return_f32(call_ctx, 55.0f);
            break;
        case CAMERA::CREATE_CAMERA:
            write_return_u64(call_ctx, 0x00001201u); // 4B i32 cam handle
            break;
        case CAMERA::CREATE_CAMERA_WITH_PARAMS:
            write_return_u64(call_ctx, 0x00001202u); // 4B i32 cam handle
            break;
        case CAMERA::DOES_CAM_EXIST:
            write_return_u64(call_ctx, 1u);
            break;
        case CAMERA::GET_CAM_COORD:
            write_return_vec3(call_ctx, {10.0f, 20.0f, 30.0f});
            break;
        case CAMERA::GET_CAM_ROT:
            write_return_vec3(call_ctx, {0.25f, 0.0f, -0.5f});
            break;
        case CAMERA::GET_CAM_FOV:
            write_return_f32(call_ctx, 62.5f);
            break;
        case CLOCK::GET_CLOCK_HOURS:
            write_return_u64(call_ctx, 18u);
            break;
        case CLOCK::GET_CLOCK_MINUTES:
            write_return_u64(call_ctx, 30u);
            break;
        case CLOCK::GET_CLOCK_SECONDS:
            write_return_u64(call_ctx, 45u);
            break;
        case CLOCK::_IS_CLOCK_PAUSED:
            write_return_u64(call_ctx, 1u);
            break;
        case CLOCK::_IS_NIGHT_TIME:
            write_return_u64(call_ctx, 1u);
            break;
        case CLOCK::GET_MILLISECONDS_PER_GAME_MINUTE:
            write_return_u64(call_ctx, 5000u);
            break;
        case CLOCK::_GET_SKY_TIME_OF_DAY:
            write_return_f32(call_ctx, 0.85f);
            break;
        case CLOCK::_GET_SUNRISE_TIME:
            write_return_f32(call_ctx, 6.25f);
            break;
        case CLOCK::_GET_SUNSET_TIME:
            write_return_f32(call_ctx, 19.5f);
            break;
        case MISC::_GET_WEATHER_TYPE_FROZEN:
            write_return_u64(call_ctx, 1u);
            break;
        case MISC::GET_WIND_SPEED:
            write_return_f32(call_ctx, 14.5f);
            break;
        case WATER::GET_WATER_HEIGHT:
            if (call_ctx->arg_count == 3u && call_ctx->args[2] != 0u) {
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[2])) = 2.75f;
            }
            write_return_u64(call_ctx, self->water_probe_ok ? 1u : 0u);
            break;
        case WATER::GET_WATER_HEIGHT_NO_WAVES:
            if (call_ctx->arg_count == 3u && call_ctx->args[2] != 0u) {
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[2])) = 1.5f;
            }
            write_return_u64(call_ctx, self->water_probe_ok ? 1u : 0u);
            break;
        case MISC::GET_CURR_WEATHER_STATE:
            if (call_ctx->arg_count == 3u) {
                *reinterpret_cast<uint32_t*>(static_cast<std::uintptr_t>(call_ctx->args[0])) =
                    joaat32("extrasunny");
                *reinterpret_cast<uint32_t*>(static_cast<std::uintptr_t>(call_ctx->args[1])) =
                    joaat32("clouds");
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[2])) = 0.25f;
            }
            call_ctx->return_count = 0u;
            break;
        case MAP::IS_WAYPOINT_ACTIVE:
            write_return_u64(call_ctx, self->waypoint_active ? 1u : 0u);
            break;
        case MAP::_GET_WAYPOINT_COORDS:
            write_return_vec3(call_ctx, {-3066.5f, -3686.25f, 2.25f});
            break;
        case MAP::BLIP_ADD_FOR_COORDS:
            write_return_u64(call_ctx, 0x00100042u); // 4B i32 blip handle
            break;
        case MAP::BLIP_ADD_FOR_ENTITY:
            write_return_u64(call_ctx, 0x00100077u); // 4B i32 blip handle
            break;
        case MAP::DOES_BLIP_EXIST:
            write_return_u64(call_ctx, self->blip_exists_result ? 1u : 0u);
            break;
        case MAP::REMOVE_BLIP:
            if (call_ctx->arg_count == 1u && call_ctx->args[0] != 0u) {
                auto* blip_ptr = reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[0]));
                *blip_ptr = 0; // Simulates mov dword ptr [rsi], 0 zeroing 4 bytes
            }
            call_ctx->return_count = 0u;
            break;
        case HUD::SET_BLIP_SCALE:
            write_return_u64(call_ctx, self->blip_scale_result ? 1u : 0u);
            break;
        case MISC::_GET_SCRIPT_TIME_SCALE:
            write_return_f32(call_ctx, 0.5f);
            break;
        case MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD:
            if (call_ctx->arg_count == 4u) {
                const auto normal_addr = static_cast<std::uintptr_t>(call_ctx->args[3]);
                if (normal_addr != 0u && (normal_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[2])) = 12.75f;
                if (normal_addr != 0u) {
                    auto* out_n = reinterpret_cast<AlignedVec3*>(normal_addr);
                    *out_n = {0.0f, 0.0f, 1.0f, 0.0f};
                }
            }
            write_return_u64(call_ctx, self->ground_probe_ok ? 1u : 0u);
            break;
        case SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE:
            write_return_u64(call_ctx, static_cast<uint64_t>(static_cast<uint32_t>(self->shape_handle)));
            break;
        case SHAPETEST::GET_SHAPE_TEST_RESULT:
            if (call_ctx->arg_count == 6u) {
                const auto coords_addr = static_cast<std::uintptr_t>(call_ctx->args[2]);
                const auto normal_addr = static_cast<std::uintptr_t>(call_ctx->args[3]);
                if ((coords_addr % 16u) != 0u || (normal_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[1])) =
                    self->shape_did_hit;
                *reinterpret_cast<AlignedVec3*>(coords_addr) = {11.0f, 22.0f, 33.0f, 0.0f};
                *reinterpret_cast<AlignedVec3*>(normal_addr) = {0.0f, 1.0f, 0.0f, 0.0f};
                *reinterpret_cast<vise::NativeHandle*>(static_cast<std::uintptr_t>(call_ctx->args[4])) =
                    self->veh_handle;
            }
            write_return_u64(call_ctx, static_cast<uint64_t>(static_cast<uint32_t>(self->shape_status)));
            break;
        case STREAMING::IS_MODEL_VALID:
        case STREAMING::IS_MODEL_A_VEHICLE:
        case STREAMING::HAS_MODEL_LOADED:
        case STREAMING::LOAD_SCENE_START_SPHERE:
        case STREAMING::IS_LOAD_SCENE_ACTIVE:
        case STREAMING::IS_LOAD_SCENE_LOADED:
        case STREAMING::_IS_FOCUS_SET:
            write_return_u64(call_ctx, 1u);
            break;
        case STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS:
            write_return_u64(call_ctx, 0u);
            break;
        // --- Wave 2 mock handlers ---
        case PLAYER::_GET_PLAYER_CHARACTER_HASH:
            write_return_u64(call_ctx, Protagonist::kPersCharJason);
            break;
        case PLAYER::_GET_PARTNER_PLAYER_CHARACTER_HASH:
            write_return_u64(call_ctx, Protagonist::kPersCharLucia);
            break;
        case PLAYER::_GET_PARTNER_PED:
            write_return_handle(call_ctx, self->partner_ped_handle);
            break;
        case PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE:
            write_return_u64(call_ctx, 0u);
            break;
        case PLAYER::_IS_PROTAGONIST_PED_READY_FOR_SWITCH:
        case PLAYER::_CHANGE_PLAYER_TO_PED:
        case PERSCHAR::_IS_PERSISTENT_CHARACTER_ENTITY_READY:
            write_return_u64(call_ctx, 1u);
            break;
        case PERSCHAR::_QUERY_PERSCHAR_INDEX_FROM_HASH:
            write_return_handle(call_ctx, self->perschar_handle);
            break;
        case PERSCHAR::_GET_PERSCHAR_PED_INDEX:
            write_return_handle(call_ctx, self->partner_ped_handle);
            break;
        case PLAYER::_CHANGE_PLAYER_PERSCHAR_ASYNC:
            write_return_u64(call_ctx, 0x1122334455667788ULL);
            break;
        case VEHICLE::_IS_MOD_INSTALLED_ON_VEHICLE:
        case VEHICLE::_GET_VEHICLE_MOD_FLAG:
            write_return_u64(call_ctx, 1u);
            break;
        case VEHICLE::_GET_CURRENT_MOD_ITEM_IN_SLOT_ON_VEHICLE:
            write_return_u64(call_ctx, Vehicle::kModNitrousBasic);
            break;
        case FIRE::IS_EXPLOSION_IN_SPHERE:
            write_return_u64(call_ctx, 1u);
            break;
        case AUDIO::_SKIP_RADIO_STATION_FORWARD:
        case AUDIO::_CHANGE_ENTITY_RADIO_STATION:
        case AUDIO::_GET_LOCAL_PLAYER_RADIO_IS_ON:
        case AUDIO::_TURN_PLAYER_RADIO_ON:
        case AUDIO::_TURN_ENTITY_RADIO_ON:
        case AUDIO::_TURN_ENTITY_RADIO_OFF:
            write_return_u64(call_ctx, 1u);
            break;
        case AUDIO::_GET_PLAYER_RADIO_STATION_HASH:
            write_return_u64(call_ctx, 0x12345678u);
            break;
        case AUDIO::GET_PLAYER_RADIO_STATION_GENRE:
            write_return_u64(call_ctx, Audio::kRadioGenreUnspecified);
            break;
        case AUDIO::_GET_ENTITY_RADIO_STATION:
            write_return_u64(call_ctx, 0x87654321u);
            break;
        case AUDIO::GET_NUM_UNLOCKED_RADIO_STATIONS:
            write_return_u64(call_ctx, 12u);
            break;
        case AUDIO::GET_RADIO_STATION_NAME:
            write_return_u64(call_ctx, Audio::kRadioOff);
            break;
        case OBJECT::CREATE_OBJECT:
            write_return_u64(call_ctx, 0x00ABCDEF12345678ULL);
            break;
        case OBJECT::CREATE_OBJECT_NO_OFFSET:
            write_return_u64(call_ctx, 0x00FEDCBA87654321ULL);
            break;
        case OBJECT::DELETE_OBJECT:
            if (call_ctx->arg_count == 1u && call_ctx->args[0] != 0u) {
                const auto ptr_addr = static_cast<std::uintptr_t>(call_ctx->args[0]);
                if ((ptr_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                auto* h = reinterpret_cast<vise::NativeHandle*>(ptr_addr);
                *h = {}; // Simulates vmovups [rcx], xmm0 zeroing 16 bytes
            }
            call_ctx->return_count = 0u;
            break;
        case OBJECT::PLACE_OBJECT_ON_GROUND_PROPERLY:
            write_return_u64(call_ctx, 1u);
            break;
        case GRAPHICS::_IS_ANIMPOSTFX_STACKHASH_PLAYING:
        case GRAPHICS::GET_USINGNIGHTVISION:
            write_return_u64(call_ctx, 1u);
            break;
        // --- Wave 9 Pathfind & Zones mock handlers ---
        case PATH::GET_CLOSEST_VEHICLE_NODE_WITH_HEADING:
            if (call_ctx->arg_count == 5u) {
                const auto out_pos_addr = static_cast<std::uintptr_t>(call_ctx->args[2]);
                if (out_pos_addr == 0u || (out_pos_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(out_pos_addr) = {120.5f, -340.25f, 8.0f, 0.0f};
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[3])) =
                    kPi * 0.5f; // 90 deg in radians
            }
            write_return_u64(call_ctx, 1u);
            break;
        case PATH::GET_SAFE_COORD_FOR_PED:
            if (call_ctx->arg_count == 5u) {
                const auto out_pos_addr = static_cast<std::uintptr_t>(call_ctx->args[3]);
                if (out_pos_addr == 0u || (out_pos_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(out_pos_addr) = {125.0f, -335.0f, 9.25f, 0.0f};
            }
            write_return_u64(call_ctx, 1u);
            break;
        case PATH::GET_STREET_NAME_AT_COORD:
            if (call_ctx->arg_count == 4u) {
                *reinterpret_cast<uint32_t*>(static_cast<std::uintptr_t>(call_ctx->args[2])) =
                    0x11223344u;
                *reinterpret_cast<uint32_t*>(static_cast<std::uintptr_t>(call_ctx->args[3])) =
                    0x55667788u;
            }
            call_ctx->return_count = 0u;
            break;
        case PATH::IS_VEHICLE_NODE_ID_VALID: {
            const uint32_t id = call_ctx->arg_count >= 1u ? static_cast<uint32_t>(call_ctx->args[0]) : 0xFFFFu;
            write_return_u64(call_ctx, (id & 0xFFFFu) != 0xFFFFu ? 1u : 0u);
            break;
        }
        case PATH::GET_VEHICLE_NODE_POSITION:
            if (call_ctx->arg_count == 2u) {
                const auto out_pos_addr = static_cast<std::uintptr_t>(call_ctx->args[1]);
                if (out_pos_addr == 0u || (out_pos_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(out_pos_addr) = {500.0f, 600.0f, 15.5f, 0.0f};
            }
            call_ctx->return_count = 0u;
            break;
        case PATH::GET_SPAWN_COORDS_FOR_VEHICLE_NODE:
            if (call_ctx->arg_count == 5u) {
                const auto out_pos_addr = static_cast<std::uintptr_t>(call_ctx->args[3]);
                if (out_pos_addr == 0u || (out_pos_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(out_pos_addr) = {510.0f, 610.0f, 16.0f, 0.0f};
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[4])) =
                    180.0f; // DEGREES!
            }
            call_ctx->return_count = 0u;
            break;
        case PATH::GET_RANDOM_VEHICLE_NODE:
            if (call_ctx->arg_count == 8u) {
                if (call_ctx->args[3] != 0u || call_ctx->args[5] != 0u)
                    return VISE_ERR_INVALID_ARG;
                const auto out_pos_addr = static_cast<std::uintptr_t>(call_ctx->args[6]);
                if (out_pos_addr == 0u || (out_pos_addr % 16u) != 0u)
                    return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(out_pos_addr) = {-100.0f, 200.0f, 5.0f, 0.0f};
                *reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[7])) =
                    0x00030012;
            }
            write_return_u64(call_ctx, 1u);
            break;
        case PATH::_GET_ROAD_NODE_SPEED_LIMIT: {
            const bool mph = call_ctx->arg_count >= 2u && call_ctx->args[1] != 0u;
            write_return_f32(call_ctx, mph ? 45.0f : 20.1168f);
            break;
        }
        case PATH::IS_POINT_ON_ROAD:
        case PATH::_IS_POINT_NEAR_ROAD:
        case PATH::_IS_ROAD_NODE_REGION_LOADED:
        case PATH::IS_NAVMESH_LOADED_IN_AREA:
        case PATH::ARE_ALL_NAVMESH_REGIONS_LOADED:
            write_return_u64(call_ctx, 1u);
            break;
        case PATH::GET_APPROX_HEIGHT_FOR_POINT:
            write_return_f32(call_ctx, 18.25f);
            break;
        case PATH::GET_APPROX_FLOOR_FOR_POINT:
            write_return_f32(call_ctx, 14.5f);
            break;
        case PATH::_FIND_CLOSEST_NAVMESH_POINT:
            write_return_vec3(call_ctx, {42.0f, 84.0f, 3.5f});
            break;
        case MAP::_GET_ALL_ZONES_OF_TYPE_AT_COORD:
            if (call_ctx->arg_count == 4u && call_ctx->args[3] != 0u) {
                auto* arr = reinterpret_cast<uint64_t*>(static_cast<std::uintptr_t>(call_ctx->args[3]));
                if (arr[0] >= 2u) {
                    arr[1] = static_cast<uint64_t>(Zones::kZoneWorld);
                    arr[2] = static_cast<uint64_t>(Zones::kWaterOcean);
                }
            }
            call_ctx->return_count = 0u;
            break;
        case MISC::_TRY_GET_LOCATION_ZONE_CATEGORY:
            if (call_ctx->arg_count == 2u && call_ctx->args[1] != 0u) {
                *reinterpret_cast<uint8_t*>(static_cast<std::uintptr_t>(call_ctx->args[1])) = 7u;
            }
            write_return_u64(call_ctx, 1u);
            break;
        case MISC::_TRY_GET_LOCATION_ZONE_FLAGS:
            if (call_ctx->arg_count == 2u && call_ctx->args[1] != 0u) {
                *reinterpret_cast<uint8_t*>(static_cast<std::uintptr_t>(call_ctx->args[1])) = 0xE5u; // upper bits masked to 0x25
            }
            write_return_u64(call_ctx, 1u);
            break;
        case MISC::_TRY_GET_LOCATION_ZONE_DISPLAY_INFO:
            if (call_ctx->arg_count == 3u && call_ctx->args[2] != 0u) {
                auto* dst = reinterpret_cast<uint8_t*>(static_cast<std::uintptr_t>(call_ctx->args[2]));
                for (uint8_t i = 0u; i < 32u; ++i)
                    dst[i] = static_cast<uint8_t>(0xA0u + i);
            }
            write_return_u64(call_ctx, 1u);
            break;
        case LAW::GET_WANTED_SCORE: write_return_u64(call_ctx, 420u); break;
        case LAW::_GET_NUM_LAW_PURSUERS: write_return_u64(call_ctx, 5u); break;
        case LAW::_GET_WANTED_INCIDENT_FOR_PED: write_return_u64(call_ctx, 77u); break;
        case LAW::_GET_EVASION_STATE_FOR_PED: write_return_u64(call_ctx, 3u); break;
        case LAW::_GET_THREAT_STATE_OF_PED: write_return_u64(call_ctx, 2u); break;
        case LAW::_GET_TIME_SINCE_LAST_SEEN_BY_LAW: write_return_f32(call_ctx, 12.5f); break;
        case LAW::NUM_CRIMES_SUPPRESSED: write_return_u64(call_ctx, 4u); break;
        case LAW::ARE_WITNESSES_ACTIVE:
        case LAW::IS_LAW_INCIDENT_ACTIVE:
        case LAW::_REQUEST_POLICE_SPAWN_AT_COORDS:
        case PATH::_DOES_ROAD_NODE_HAVE_FLAG:
        case INTERIOR::IS_COLLISION_MARKED_OUTSIDE:
        case INTERIOR::IS_VALID_INTERIOR:
        case INTERIOR::IS_INTERIOR_READY:
        case INTERIOR::IS_INTERIOR_ENTITY_SET_ACTIVE:
        case INTERIOR::_IS_INTERIOR_ENTITY_SET_DISABLED:
        case INTERIOR::_IS_INTERIOR_ENTITY_SET_VALID:
            write_return_u64(call_ctx, 1u);
            break;
        case PATH::GET_NTH_CLOSEST_VEHICLE_NODE_ID_WITH_HEADING:
            if (call_ctx->arg_count == 6u) {
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[3])) = kPi * 0.25f;
                *reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[4])) = 4;
            }
            write_return_u64(call_ctx, 0x00040021u);
            break;
        case PATH::_GET_POSITION_BY_SIDE_OF_ROAD_USING_HEADING:
            if (call_ctx->arg_count == 5u) {
                const auto p_addr = static_cast<std::uintptr_t>(call_ctx->args[3]);
                if (p_addr == 0u || (p_addr % 16u) != 0u) return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(p_addr) = {15.0f, -25.0f, 3.0f, 0.0f};
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[4])) = 90.0f;
            }
            write_return_u64(call_ctx, 1u);
            break;
        case PATH::_GET_RANDOM_WATER_NODE:
            if (call_ctx->arg_count == 8u) {
                if (call_ctx->args[3] != 0u || call_ctx->args[5] != 0u) return VISE_ERR_INVALID_ARG;
                const auto p_addr = static_cast<std::uintptr_t>(call_ctx->args[6]);
                if (p_addr == 0u || (p_addr % 16u) != 0u) return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(p_addr) = {-300.0f, 400.0f, 0.0f, 0.0f};
                *reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[7])) = 0x00050033;
            }
            write_return_u64(call_ctx, 1u);
            break;
        case PATH::GET_CLOSEST_ROAD:
            if (call_ctx->arg_count == 9u) {
                if (call_ctx->args[2] != 0u || call_ctx->args[3] != 0u) return VISE_ERR_INVALID_ARG;
                const auto s_addr = static_cast<std::uintptr_t>(call_ctx->args[4]);
                const auto e_addr = static_cast<std::uintptr_t>(call_ctx->args[5]);
                if (s_addr == 0u || (s_addr % 16u) != 0u || e_addr == 0u || (e_addr % 16u) != 0u) return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(s_addr) = {10.0f, 20.0f, 5.0f, 0.0f};
                *reinterpret_cast<AlignedVec3*>(e_addr) = {30.0f, 40.0f, 5.0f, 0.0f};
                *reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[6])) = 2;
                *reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[7])) = 3;
                *reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[8])) = 12.5f;
            }
            write_return_u64(call_ctx, 1u);
            break;
        case INTERIOR::GET_INTERIOR_AT_COORDS: write_return_u64(call_ctx, 2048u); break;
        case INTERIOR::GET_INTERIOR_AT_COORDS_WITH_TYPE: write_return_u64(call_ctx, 2049u); break;
        case INTERIOR::_GET_INTERIOR_BY_NAME_HASH: write_return_u64(call_ctx, 2050u); break;
        case INTERIOR::GET_INTERIOR_FROM_ENTITY: write_return_u64(call_ctx, 2051u); break;
        case INTERIOR::GET_INTERIOR_FROM_PRIMARY_VIEW: write_return_u64(call_ctx, 2052u); break;
        case INTERIOR::GET_INTERIOR_FROM_COLLISION: write_return_u64(call_ctx, 2053u); break;
        case INTERIOR::GET_ROOM_KEY_FROM_ENTITY: write_return_u64(call_ctx, 0xCAFE1234u); break;
        case INTERIOR::GET_ROOM_KEY_FOR_GAME_VIEWPORT: write_return_u64(call_ctx, 0x12345678u); break;
        case INTERIOR::GET_INTERIOR_LOCATION_AND_NAMEHASH:
            if (call_ctx->arg_count == 3u) {
                const auto p_addr = static_cast<std::uintptr_t>(call_ctx->args[1]);
                if (p_addr == 0u || (p_addr % 16u) != 0u) return VISE_ERR_INVALID_ARG;
                *reinterpret_cast<AlignedVec3*>(p_addr) = {100.0f, -200.0f, 30.0f, 0.0f};
                *reinterpret_cast<uint64_t*>(static_cast<std::uintptr_t>(call_ctx->args[2])) = 0xAABBCCDDEEFF0011ULL;
            }
            call_ctx->return_count = 0u;
            break;
        case SCRIPT::DOES_SCRIPT_EXIST:
        case SCRIPT::DOES_SCRIPT_WITH_NAME_HASH_EXIST:
        case SCRIPT::HAS_SCRIPT_WITH_NAME_HASH_LOADED:
        case SCRIPT::IS_THREAD_ACTIVE:
        case SCRIPT::IS_THREAD_EXIT_REQUESTED:
        case PERSCHAR::_IS_PERSISTENT_CHARACTER_VALID:
        case PROPSET::_REQUEST_PROP_SET_2:
        case PROPSET::_HAS_PROP_SET_LOADED_2:
        case PROPSET::_ARE_VEHICLE_PROP_SETS_LOADED:
            write_return_u64(call_ctx, 1u);
            break;
        case SCRIPT::_REQUEST_SCRIPT_WITH_NAME_HASH_ASYNC:
            write_return_u64(call_ctx, 0xA1B2C3D4E5F60718ULL);
            break;
        case SCRIPT::GET_ID_OF_THIS_THREAD:
            write_return_u64(call_ctx, 101u);
            break;
        case SCRIPT::GET_HASH_OF_THIS_SCRIPT_NAME:
            write_return_u64(call_ctx, 0x13579BDFu);
            break;
        case SCRIPT::GET_NAME_OF_SCRIPT_WITH_THIS_ID:
            write_return_u64(call_ctx, 0x2468ACE0u);
            break;
        case SCRIPT::SCRIPT_THREAD_ITERATOR_GET_NEXT_THREAD_ID:
            write_return_u64(call_ctx, 202u);
            break;
        case SCRIPT::_GET_SCRIPT_THREAD_GUID:
            write_return_handle(call_ctx, self->thread_guid_handle);
            break;
        case SCRIPT::_FIND_SCRIPT_HANDLER_THREAD:
            write_return_u64(call_ctx, 303u);
            break;
        case PERSCHAR::_CREATE_PERSISTENT_CHARACTER:
        case PERSCHAR::_GET_PERSCHAR_INDEX_FROM_PED_INDEX:
            write_return_handle(call_ctx, self->perschar_handle);
            break;
        case PERSCHAR::_GET_PERSCHAR_INFO_HASH:
            write_return_u64(call_ctx, 0xDEADBEEFu);
            break;
        case PERSCHAR::_GET_PERSCHAR_MODEL_NAME:
            write_return_u64(call_ctx, 0x0123456789ABCDEFULL);
            break;
        case PERSCHAR::_GET_PERSCHAR_NAME:
            write_return_u64(call_ctx, 0xFEEDFACEu);
            break;
        case PERSCHAR::_GET_PERSCHAR_TYPE:
            write_return_u64(call_ctx, 7u);
            break;
        case PERSCHAR::_FORCE_SPAWN_PERSCHAR:
            write_return_handle(call_ctx, self->partner_ped_handle);
            break;
        case PERSCHAR::_FORCE_SPAWN_PERSCHAR_ASYNC:
            write_return_u64(call_ctx, 0x9988776655443322ULL);
            break;
        case PROPSET::_GET_NUM_VEHICLE_PROP_SETS:
            write_return_u64(call_ctx, 8u);
            break;
        case PROPSET::_GET_VEHICLE_PROP_SET:
            write_return_handle(call_ctx, self->propset_handle);
            break;
        case PROPSET::_GET_ENTITIES_FROM_PROP_SET:
            write_return_u64(call_ctx, 12u);
            break;
        case ANIMSCENE::_IS_CUTSCENE_PLAYING:
        case ANIMSCENE::_CAN_CREATE_ANIM_SCENE:
        case ANIMSCENE::IS_ENTITY_PLAYING_ANIM_SCENE:
        case ANIMSCENE::_IS_ANIM_SCENE_REGISTERED:
        case HUD::SET_BLIP_SCALE_2D:
        case GRAPHICS::ANIMPOSTFX_IS_PRELOADING_BY_STACKHASH:
            write_return_u64(call_ctx, 1u);
            break;
        case ANIMSCENE::CREATE_ANIM_SCENE:
            write_return_u64(call_ctx, 0x1122334455667788ULL);
            break;
        case ANIMSCENE::TAKE_OWNERSHIP_OF_ANIM_SCENE:
            write_return_u64(call_ctx, 0x2233445566778899ULL);
            break;
        case ANIMSCENE::_FIND_SCENE_FOR_ENTITY:
            write_return_u64(call_ctx, 0x33445566778899AAULL);
            break;
        case ANIMSCENE::_SET_BREAKOUT_ARCHETYPE:
            write_return_u64(call_ctx, 42u);
            break;
        case HUD::GET_HUD_SCREEN_POSITION_FROM_WORLD_POSITION:
            if (call_ctx->arg_count >= 4u) {
                auto* out_x = reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[2]));
                auto* out_y = reinterpret_cast<float*>(static_cast<std::uintptr_t>(call_ctx->args[3]));
                if (out_x) *out_x = 0.42f;
                if (out_y) *out_y = 0.68f;
            }
            write_return_u64(call_ctx, 0u);
            break;
        case HUD::_GET_COLOR_FROM_NAME:
            if (call_ctx->arg_count >= 5u) {
                auto* out_r = reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[1]));
                auto* out_g = reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[2]));
                auto* out_b = reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[3]));
                auto* out_a = reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(call_ctx->args[4]));
                if (out_r) *out_r = 255;
                if (out_g) *out_g = 128;
                if (out_b) *out_b = 64;
                if (out_a) *out_a = 200;
            }
            call_ctx->return_count = 0u;
            break;
        case GRAPHICS::GET_TIMECYCLE_MODIFIER_INDEX:
            write_return_u64(call_ctx, 9u);
            break;
        case GRAPHICS::_ANIMPOSTFX_GET_STACKHASH:
            write_return_u64(call_ctx, 0xCAFE1234u);
            break;
        case AUDIO::_IS_ANY_SCRIPTED_CONVERSATION_ONGOING:
        case AUDIO::_IS_ANY_SCRIPTED_CONVERSATION_PLAYING:
        case AUDIO::_QUEUE_LAW_REPORT_VEHICLE_ON_STREET:
        case AUDIO::_IS_SCRIPTED_CAR_RADIO_OVERRIDE_ACTIVE:
        case PED::IS_PED_RAGDOLL:
        case PED::_REQUEST_RAGDOLL_FOR_PED:
        case PED::_IS_RAGDOLL_TIMER_ACTIVE_FOR_PED:
            write_return_u64(call_ctx, 1u);
            break;
        case MISC::_TELEMETRY_EVENT_CREATE:
            write_return_u64(call_ctx, 701u);
            break;
        case MISC::_TELEMETRY_CONTEXT_GET_SCRIPT_FLAGS:
            write_return_u64(call_ctx, 0x5Au);
            break;
        case MISC::_TELEMETRY_CREATE_UNIQUE_ID:
            write_return_u64(call_ctx, 0x9988776655443322ULL);
            break;
        default:
            // Generic test hash used by test_native_invoker
            if (native_hash == 0xCAFEBABE12345678ULL) {
                write_return_u64(call_ctx, 0xFEDCBA9876543210ULL);
            } else if (native_hash == 0xCAFEBABE00000001ULL) {
                write_return_u64(call_ctx, static_cast<uint64_t>(static_cast<uint32_t>(-42)));
            } else {
                call_ctx->return_count = 0u;
            }
            break;
        }
        return VISE_OK;
    }

    vise_host_api_v1 api() noexcept
    {
        vise_host_api_v1 table{};
        table.size = sizeof(vise_host_api_v1);
        table.abi_major = VISE_ABI_MAJOR;
        table.abi_minor = VISE_ABI_MINOR;
        table.ctx = this;
        table.query_capability = &MockHostState::query_capability;
        table.invoke_native = &MockHostState::invoke_native;
        return table;
    }
};

bool test_runtime_hashes_and_alignment()
{
    // Verify runtime evaluation matches compile-time values for all tail lengths (0..15)
    for (std::size_t len = 0u; len <= 33u; ++len) {
        std::array<char, 34> lo{};
        std::array<char, 34> hi{};
        for (std::size_t i = 0u; i < len; ++i) {
            lo[i] = static_cast<char>('a' + (i % 26u));
            hi[i] = static_cast<char>('A' + (i % 26u));
        }
        const std::string_view sv_lo(lo.data(), len);
        const std::string_view sv_hi(hi.data(), len);
        CHECK(joaat32(sv_lo) == joaat32(sv_hi));
        CHECK(model_hash64(sv_lo) == model_hash64(sv_hi));
    }

    // Stack-allocated AlignedVec3 must be 16-byte aligned for vmovaps
    AlignedVec3 a{};
    AlignedVec3 b = AlignedVec3::from_vec3({1.0f, 2.0f, 3.0f});
    CHECK((reinterpret_cast<std::uintptr_t>(&a) % 16u) == 0u);
    CHECK((reinterpret_cast<std::uintptr_t>(&b) % 16u) == 0u);
    CHECK(b.x == 1.0f && b.y == 2.0f && b.z == 3.0f && b.w == 0.0f);
    const auto v = b.to_vec3();
    CHECK(v.x == 1.0f && v.y == 2.0f && v.z == 3.0f);

    // Angle conversions & forward vector math
    CHECK(approx(deg_to_rad(180.0f), kPi));
    CHECK(approx(rad_to_deg(kPi * 0.5f), 90.0f));
    const auto fwd_north = rot_rad_to_forward({0.0f, 0.0f, 0.0f});
    CHECK(approx(fwd_north.x, 0.0f) && approx(fwd_north.y, 1.0f) && approx(fwd_north.z, 0.0f));
    const auto fwd_west = rot_rad_to_forward({0.0f, 0.0f, kPi * 0.5f});
    CHECK(approx(fwd_west.x, -1.0f) && approx(fwd_west.y, 0.0f) && approx(fwd_west.z, 0.0f));
    const auto fwd_up = rot_rad_to_forward({kPi * 0.5f, 0.0f, 0.0f});
    CHECK(approx(fwd_up.x, 0.0f) && approx(fwd_up.y, 0.0f) && approx(fwd_up.z, 1.0f));
    return true;
}

bool test_native_invoker()
{
    // Unbound / offline invoker must safely no-op without crashing
    NativeInvoker unbound{};
    CHECK(!unbound.ready());
    CHECK(!unbound.invoke_void(vise::natives::MISC::FORCE_LIGHTNING_FLASH));
    CHECK(!unbound.try_call<int32_t>(vise::natives::CLOCK::GET_CLOCK_HOURS).has_value());
    CHECK(unbound.call<int32_t>(vise::natives::CLOCK::GET_CLOCK_HOURS) == 0);

    MockHostState mock{};
    mock.natives_available = false;
    const auto api = mock.api();
    NativeInvoker inv(&api);
    CHECK(!inv.ready());
    CHECK(!inv.try_call<int32_t>(vise::natives::CLOCK::GET_CLOCK_HOURS).has_value());
    CHECK(mock.calls.empty());

    // Enable natives and verify full type marshaling
    mock.natives_available = true;
    CHECK(inv.ready());

    int32_t dummy = 99;
    const vise::NativeHandle h{0x11u, 0x22u};
    const vise::Vec3 v{1.5f, -2.5f, 3.5f};
    const auto r64 = inv.try_call<uint64_t>(
        0xCAFEBABE12345678ULL,
        h, v, true, -7, static_cast<uint32_t>(42u), 1.25f,
        static_cast<int64_t>(-123456789LL), static_cast<uint64_t>(0x9988776655443322ULL),
        &dummy);
    CHECK(r64.has_value() && *r64 == 0xFEDCBA9876543210ULL);
    CHECK(mock.calls.size() == 1u);
    const auto& c = mock.calls[0];
    CHECK(c.hash == 0xCAFEBABE12345678ULL);
    CHECK(c.arg_count == 11u); // handle(2) + vec3(2) + bool + i32 + u32 + f32 + i64 + u64 + ptr
    CHECK(c.args[0] == 0x11u);
    CHECK(c.args[1] == 0x22u);
    CHECK(c.args[4] == 1u);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(c.args[5])) == -7);
    CHECK(c.args[6] == 42u);
    CHECK(c.args[7] == pack_f32(1.25f));
    CHECK(static_cast<int64_t>(c.args[8]) == -123456789LL);
    CHECK(c.args[9] == 0x9988776655443322ULL);
    CHECK(c.args[10] == static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(&dummy)));

    // Signed i32 return decoding
    const auto ri32 = inv.try_call<int32_t>(0xCAFEBABE00000001ULL);
    CHECK(ri32.has_value() && *ri32 == -42);

    // Non-OK status returns nullopt
    mock.next_status = VISE_ERR_UNAVAILABLE;
    CHECK(!inv.try_call<int32_t>(0xCAFEBABE00000001ULL).has_value());
    CHECK(!inv.invoke_void(vise::natives::MISC::FORCE_LIGHTNING_FLASH));
    mock.next_status = VISE_OK;
    return true;
}

bool test_entity_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Entity ent(&api, mock.ped_handle);
    CHECK(ent.valid());
    CHECK(static_cast<bool>(ent));

    CHECK(ent.exists());
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::DOES_ENTITY_EXIST);
    CHECK(mock.calls.back().arg_count == 2u);

    const auto pos = ent.coords();
    CHECK(approx(pos.x, -2275.5f) && approx(pos.y, -5708.25f) && approx(pos.z, 4.5f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_COORDS);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 1u); // alive = true default

    CHECK(ent.set_coords({1.0f, 2.0f, 3.0f}));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_COORDS_NO_OFFSET);
    CHECK(mock.calls.back().arg_count == 8u);

    CHECK(ent.set_coords_and_heading({4.0f, 5.0f, 6.0f}, 1.5f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET);
    CHECK(mock.calls.back().arg_count == 8u);
    CHECK(mock.calls.back().args[4] == pack_f32(1.5f));

    // Heading in BOTH radians and degrees!
    const float h_rad = ent.heading_rad();
    CHECK(approx(h_rad, kPi * 0.5f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_HEADING);
    CHECK(mock.calls.back().arg_count == 2u);

    const float h_deg = ent.heading_deg();
    CHECK(approx(h_deg, 90.0f));

    CHECK(ent.set_heading_rad(1.25f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_HEADING);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(1.25f));

    CHECK(ent.set_heading_deg(180.0f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_HEADING);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(approx(std::bit_cast<float>(static_cast<uint32_t>(mock.calls.back().args[2])), kPi));

    // Teleport keeping heading queries GET_ENTITY_HEADING then invokes _SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET
    mock.clear();
    CHECK(ent.teleport({7.0f, 8.0f, 9.0f}));
    CHECK(mock.calls.size() == 2u);
    CHECK(mock.calls[0].hash == vise::natives::ENTITY::GET_ENTITY_HEADING);
    CHECK(mock.calls[1].hash == vise::natives::ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET);
    CHECK(mock.calls[1].arg_count == 8u);

    const auto rot = ent.rotation_rad();
    CHECK(approx(rot.x, 0.1f) && approx(rot.y, 0.2f) && approx(rot.z, 0.3f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_ROTATION);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(ent.set_rotation_rad({0.1f, 0.2f, 0.3f}));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_ROTATION);
    CHECK(mock.calls.back().arg_count == 6u);

    const auto fwd = ent.forward();
    CHECK(approx(fwd.y, 1.0f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_FORWARD_VECTOR);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(approx(ent.speed(), 32.5f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_SPEED);
    CHECK(mock.calls.back().arg_count == 2u);

    const auto sv = ent.speed_vector(true);
    CHECK(approx(sv.x, 10.0f) && approx(sv.y, 20.0f) && approx(sv.z, -1.5f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_SPEED_VECTOR);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 1u);

    const auto vel = ent.get_velocity();
    CHECK(approx(vel.x, -3.5f) && approx(vel.y, 4.25f) && approx(vel.z, 1.0f));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_VELOCITY);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[2])) == -1);

    const auto bone_vel = ent.get_velocity(5);
    CHECK(approx(bone_vel.x, -3.5f));
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[2])) == 5);

    CHECK(ent.set_velocity({1.0f, 2.0f, 3.0f}));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_VELOCITY);
    CHECK(mock.calls.back().arg_count == 4u);

    CHECK(ent.model_hash() == model_hash64("tempesta"));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_MODEL);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(ent.health() == 185);
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_HEALTH);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(ent.max_health() == 300);
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::GET_ENTITY_MAX_HEALTH);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(ent.set_max_health(250));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_MAX_HEALTH);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 250u);

    // Exact 7-cell layout for ENTITY::SET_ENTITY_HEALTH (0x742054EA53D89812)
    CHECK(ent.set_health(200, mock.partner_ped_handle, true, false));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_HEALTH);
    CHECK(mock.calls.back().arg_count == 7u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 200u);
    CHECK(mock.calls.back().args[3] == mock.partner_ped_handle.lo);
    CHECK(mock.calls.back().args[4] == mock.partner_ped_handle.hi);
    CHECK(mock.calls.back().args[5] == 1u); // respect_invincible
    CHECK(mock.calls.back().args[6] == 0u); // p4

    // Negative health / max_health must be rejected cleanly
    mock.clear();
    CHECK(!ent.set_health(-10));
    CHECK(!ent.set_max_health(-1));
    CHECK(mock.calls.empty());

    CHECK(ent.set_invincible(true));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_INVINCIBLE);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(ent.set_visible(false));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_VISIBLE);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(ent.set_alpha(128));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_ALPHA);
    CHECK(mock.calls.back().arg_count == 4u);

    CHECK(ent.reset_alpha());
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::RESET_ENTITY_ALPHA);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(ent.set_has_gravity(false));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_HAS_GRAVITY);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(ent.set_frozen(true));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::FREEZE_ENTITY_POSITION);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(ent.set_collision_disabled(false, true));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_COMPLETELY_DISABLE_COLLISION);
    CHECK(mock.calls.back().arg_count == 4u);

    CHECK(ent.delete_deferred());
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::_DELETE_ENTITY_DEFERRED);
    CHECK(mock.calls.back().arg_count == 2u);
    return true;
}

bool test_player_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const auto player = Player::local(&api);

    CHECK(player.index() == 0);
    CHECK(player.id() == 3);
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::PLAYER_ID);
    CHECK(mock.calls.back().arg_count == 0u);

    // GET_PLAYER_PED(0) returns primary ped handle
    mock.clear();
    const auto p = player.ped();
    CHECK(handles_equal(p.handle(), mock.ped_handle));
    CHECK(mock.calls.size() == 1u);
    CHECK(mock.calls[0].hash == vise::natives::PLAYER::GET_PLAYER_PED);
    CHECK(mock.calls[0].arg_count == 1u);
    CHECK(mock.calls[0].args[0] == 0u);

    // Fallback to PLAYER_PED_ID when GET_PLAYER_PED(0) returns invalid
    mock.clear();
    mock.return_invalid_get_player_ped = true;
    const auto fallback = player.ped();
    CHECK(handles_equal(fallback.handle(), mock.fallback_ped_handle));
    CHECK(mock.calls.size() == 2u);
    CHECK(mock.calls[0].hash == vise::natives::PLAYER::GET_PLAYER_PED);
    CHECK(mock.calls[1].hash == vise::natives::PLAYER::PLAYER_PED_ID);
    CHECK(mock.calls[1].arg_count == 0u);
    mock.return_invalid_get_player_ped = false;

    // set_invincible calls BOTH ENTITY::SET_ENTITY_INVINCIBLE and PLAYER::SET_PLAYER_INVINCIBLE
    mock.clear();
    CHECK(player.set_invincible(true));
    CHECK(mock.calls.size() == 3u);
    CHECK(mock.calls[0].hash == vise::natives::PLAYER::GET_PLAYER_PED);
    CHECK(mock.calls[1].hash == vise::natives::ENTITY::SET_ENTITY_INVINCIBLE);
    CHECK(mock.calls[1].arg_count == 3u);
    CHECK(mock.calls[1].args[2] == 1u);
    CHECK(mock.calls[2].hash == vise::natives::PLAYER::SET_PLAYER_INVINCIBLE);
    CHECK(mock.calls[2].arg_count == 2u);
    CHECK(mock.calls[2].args[0] == 0u);
    CHECK(mock.calls[2].args[1] == 1u);

    // Police/everyone ignore & wanted level natives MUST pass 16B Ped NativeHandle!
    CHECK(player.set_police_ignore(true));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::SET_POLICE_IGNORE_PLAYER);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(player.set_everyone_ignore(true));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::SET_EVERYONE_IGNORE_PLAYER);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(player.get_wanted_level() == 4);
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::GET_PLAYER_WANTED_LEVEL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);

    CHECK(player.wanted_level() == 4);
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::GET_PLAYER_WANTED_LEVEL);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(player.is_wanted_level_greater(2));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::IS_PLAYER_WANTED_LEVEL_GREATER);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 2u);

    CHECK(player.set_wanted_level(6));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::SET_PLAYER_WANTED_LEVEL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 6u);

    // Clamping to [0, kMaxWantedLevel] (0..6)
    CHECK(player.set_wanted_level(99));
    CHECK(mock.calls.back().args[2] == static_cast<uint64_t>(Player::kMaxWantedLevel));
    CHECK(player.set_wanted_level(-5));
    CHECK(mock.calls.back().args[2] == 0u);

    CHECK(player.clear_wanted_level());
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::CLEAR_PLAYER_WANTED_LEVEL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);

    CHECK(player.set_max_wanted_level(0));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::SET_MAX_WANTED_LEVEL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0u);

    CHECK(player.set_max_wanted_level(10));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::SET_MAX_WANTED_LEVEL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 6u);

    CHECK(player.max_wanted_level() == 6);
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::GET_MAX_WANTED_LEVEL);
    CHECK(mock.calls.back().arg_count == 0u);

    mock.clear();
    CHECK(player.heal());
    CHECK(mock.calls.size() == 3u);
    CHECK(mock.calls[1].hash == vise::natives::PED::GET_PED_MAX_HEALTH);
    CHECK(mock.calls[1].arg_count == 2u);
    CHECK(mock.calls[2].hash == vise::natives::ENTITY::SET_ENTITY_HEALTH);
    CHECK(mock.calls[2].arg_count == 7u);
    CHECK(mock.calls[2].args[2] == 250u);

    CHECK(player.set_can_ragdoll(false));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CAN_RAGDOLL);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(player.set_move_rate(1.5f));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_MOVE_RATE_OVERRIDE);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(player.restore_stamina(1.0f));
    CHECK(mock.calls.back().hash == vise::natives::PED::_RESTORE_PED_STAMINA);
    CHECK(mock.calls.back().arg_count == 3u);

    // Wave 5 persistent Player cheat flags (CPlayerInfo+0x10A bits 0 & 1)
    CHECK(player.set_explosive_ammo_cheat(true));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_SET_EXPLOSIVE_AMMO_CHEAT);
    CHECK(mock.calls.back().hash == 0xFC2FB742A0E6A6F3ULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 0u);
    CHECK(mock.calls.back().args[1] == 1u);

    CHECK(Player::set_explosive_ammo_cheat(NativeInvoker(&api), 2u, false));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_SET_EXPLOSIVE_AMMO_CHEAT);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 2u);
    CHECK(mock.calls.back().args[1] == 0u);

    CHECK(player.set_fire_ammo_cheat(true));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_SET_FORCE_PLAYER_CHEAT_FLAG);
    CHECK(mock.calls.back().hash == 0x080FFE81EDA3499EULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 0u);
    CHECK(mock.calls.back().args[1] == 1u);

    CHECK(Player::set_fire_ammo_cheat(NativeInvoker(&api), 1u, false));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_SET_FORCE_PLAYER_CHEAT_FLAG);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 1u);
    CHECK(mock.calls.back().args[1] == 0u);

    // Out-of-range player index rejected cleanly for u8 playerIdx cheat natives
    mock.clear();
    CHECK(!Player(&api, -1).set_explosive_ammo_cheat(true));
    CHECK(!Player(&api, 256).set_fire_ammo_cheat(true));
    CHECK(mock.calls.empty());

    CHECK(player.is_shooting());
    CHECK(mock.calls.back().hash == vise::natives::PED::IS_PED_SHOOTING);
    CHECK(mock.calls.back().arg_count == 2u);

    const auto veh = player.current_vehicle(false);
    CHECK(handles_equal(veh.handle(), mock.veh_handle));
    CHECK(mock.calls.back().hash == vise::natives::PED::GET_VEHICLE_PED_IS_USING);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(player.warp_into_vehicle(veh, -1));
    CHECK(mock.calls.back().hash == vise::natives::TASK::TASK_WARP_PED_INTO_VEHICLE);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[4])) == -1);
    return true;
}

bool test_vehicle_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Vehicle veh(&api, mock.veh_handle);

    CHECK(veh.repair());
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_FIXED);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(veh.wash());
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_DIRT_LEVEL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));

    // Normalized [0.0f..1.0f] dirt clamping (rejects GTA V 0..15 overflow by clamping to 1.0f)
    CHECK(veh.set_dirt_level(0.45f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_DIRT_LEVEL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(0.45f));
    CHECK(veh.set_dirt_level(15.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(Vehicle::set_dirt_level(NativeInvoker(&api), mock.veh_handle, -2.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));

    CHECK(veh.set_tyres_can_burst(false));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_TYRES_CAN_BURST);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(veh.set_tyre_bulletproof(0, true));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_VEHICLE_TYRE_BULLETPROOF);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 0u);
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(veh.set_tyre_fixed(5));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_TYRE_FIXED);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 5u);

    // Exact 5-cell layout for SET_VEHICLE_ON_GROUND_PROPERLY (0xFE1F80AD8D9CCCDA)
    CHECK(veh.set_on_ground_properly());
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY);
    CHECK(mock.calls.back().hash == 0xFE1F80AD8D9CCCDAULL);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.hi);
    CHECK(mock.calls.back().args[2] == 1u); // default p1 = true
    CHECK(mock.calls.back().args[3] == 0u); // default p2 = 0
    CHECK(mock.calls.back().args[4] == 0u); // default p3 = false

    CHECK(Vehicle::set_on_ground_properly(NativeInvoker(&api), mock.veh_handle, false, 3, true));
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[2] == 0u);
    CHECK(mock.calls.back().args[3] == 3u);
    CHECK(mock.calls.back().args[4] == 1u);

    CHECK(veh.is_on_all_wheels());
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::IS_VEHICLE_ON_ALL_WHEELS);
    CHECK(mock.calls.back().arg_count == 2u);

    // Exact 4-cell layout for SET_VEHICLE_FORWARD_SPEED (0x60ED09180606D50B) with +0x18 BOOL
    CHECK(veh.set_forward_speed(45.0f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_FORWARD_SPEED);
    CHECK(mock.calls.back().hash == 0x60ED09180606D50BULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.hi);
    CHECK(mock.calls.back().args[2] == pack_f32(45.0f));
    CHECK(mock.calls.back().args[3] == 0u); // default p2 = false

    CHECK(Vehicle::set_forward_speed(NativeInvoker(&api), mock.veh_handle, 60.0f, true));
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == pack_f32(60.0f));
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(veh.set_engine_on(true, true, false));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_ENGINE_ON);
    CHECK(mock.calls.back().arg_count == 5u);

    // Normalized [0.0f..1.0f] engine/body/petrol-tank health setters & getters
    CHECK(veh.set_engine_health(0.75f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_ENGINE_HEALTH);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(0.75f));
    CHECK(veh.set_engine_health(1000.0f)); // GTA V scale clamped safely to 1.0f
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(Vehicle::set_engine_health(NativeInvoker(&api), mock.veh_handle, -4000.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));
    CHECK(approx(veh.engine_health(), 0.875f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::GET_VEHICLE_ENGINE_HEALTH);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(veh.set_body_health(0.5f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_BODY_HEALTH);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(0.5f));
    CHECK(veh.set_body_health(1000.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(Vehicle::set_body_health(NativeInvoker(&api), mock.veh_handle, -1.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));
    CHECK(approx(veh.body_health(), 0.75f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::GET_VEHICLE_BODY_HEALTH);

    CHECK(veh.set_petrol_tank_health(0.8f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_PETROL_TANK_HEALTH);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(0.8f));
    CHECK(veh.set_petrol_tank_health(1000.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(Vehicle::set_petrol_tank_health(NativeInvoker(&api), mock.veh_handle, -0.5f));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));
    CHECK(approx(veh.petrol_tank_health(), 0.95f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::GET_VEHICLE_PETROL_TANK_HEALTH);

    // SET_VEHICLE_LIGHTS: ONLY 1 (Off) and 2 (On) accepted; 0 and >=3 rejected
    CHECK(veh.set_lights(Vehicle::kLightsOff));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_LIGHTS);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 1u);
    CHECK(Vehicle::set_lights(NativeInvoker(&api), mock.veh_handle, Vehicle::kLightsOn));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_LIGHTS);
    CHECK(mock.calls.back().args[2] == 2u);

    CHECK(veh.set_all_lights_on(true));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_VEHICLE_ALL_LIGHTS_ON);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(veh.set_fullbeam(true));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_FULLBEAM);
    CHECK(mock.calls.back().arg_count == 3u);

    // Expanded 0..20 door lock states & live _SET_VEHICLE_DOORS_LOCKED_FOR_PED
    CHECK(veh.set_doors_locked(2));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_DOORS_LOCKED);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 2u);
    CHECK(veh.set_doors_locked(20));
    CHECK(mock.calls.back().args[2] == 20u);
    CHECK(veh.door_lock_status() == 11);
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::GET_VEHICLE_DOOR_LOCK_STATUS);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(veh.set_individual_door_locked(5, 2));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_INDIVIDUAL_DOORS_LOCKED);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 5u);
    CHECK(mock.calls.back().args[3] == 2u);

    CHECK(veh.set_doors_locked_for_ped(mock.ped_handle, true));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_VEHICLE_DOORS_LOCKED_FOR_PED);
    CHECK(mock.calls.back().hash == 0x88EA2F09E464074EULL);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.hi);
    CHECK(mock.calls.back().args[2] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[3] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[4] == 1u);

    CHECK(veh.set_gravity(true));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_GRAVITY);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(veh.modify_top_speed(1.5f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::MODIFY_VEHICLE_TOP_SPEED);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(1.5f));
    CHECK(veh.modify_top_speed(250.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(100.0f));
    CHECK(veh.modify_top_speed(-150.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(-99.0f));

    // Verified 1.0.2.1 Nitrous & Multi-Tank Fuel APIs (CVehicleECS_C12)
    CHECK(veh.has_nitrous());
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_HAS_NITROUS);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(veh.is_nitrous_active());
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::IS_NITROUS_ACTIVE);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(veh.override_nitrous_capacity(2.5f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_OVERRIDE_NITROUS_CAPACITY);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(2.5f));

    CHECK(veh.set_nitrous_level(1.0f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_NITROUS_LEVEL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(veh.set_nitrous_level(5.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(veh.set_nitrous_level(-0.5f));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));

    const auto fuel = veh.petrol_capacity_and_level();
    CHECK(fuel.has_value());
    CHECK(approx(fuel->capacity, 65.0f) && approx(fuel->level, 48.75f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL);
    CHECK(mock.calls.back().arg_count == 4u);

    CHECK(veh.set_petrol_level_fraction(0.6f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_PETROL_LEVEL_FRACTION);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(0.6f));
    CHECK(veh.set_petrol_level_fraction(2.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));

    CHECK(veh.set_min_petrol_level_fraction(0.25f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_MIN_PETROL_LEVEL_FRACTION);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == pack_f32(0.25f));

    CHECK(veh.set_infinite_fuel(true));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_MIN_PETROL_LEVEL_FRACTION);
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(veh.set_infinite_fuel(false));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));

    CHECK(veh.warp_ped_into(mock.ped_handle, -1));
    CHECK(mock.calls.back().hash == vise::natives::TASK::TASK_WARP_PED_INTO_VEHICLE);
    CHECK(mock.calls.back().arg_count == 5u);

    const auto driver = veh.ped_in_seat(-1);
    CHECK(handles_equal(driver, mock.seat_ped_handle));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::GET_LAST_PED_IN_VEHICLE_SEAT);
    CHECK(mock.calls.back().arg_count == 3u);

    // Wave 2 Vehicle Mod Shop helpers
    CHECK(veh.add_mod_item(Vehicle::kModNitrousBasic));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE);
    CHECK(mock.calls.back().arg_count == 4u); // Vehicle(2) + u32 modHash + BOOL p2
    CHECK(mock.calls.back().args[0] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.hi);
    CHECK(mock.calls.back().args[2] == Vehicle::kModNitrousBasic);
    CHECK(mock.calls.back().args[3] == 0u);

    CHECK(veh.add_mod_item("BASIC_TRACKER", true));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == Vehicle::kModTrackerBasic);
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(Vehicle::add_mod_item(NativeInvoker(&api), mock.veh_handle, Vehicle::kModTrackerMilitary));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == Vehicle::kModTrackerMilitary);

    CHECK(veh.remove_mod_item(Vehicle::kModTrackerAdvanced));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_REMOVE_MOD_ITEM_FROM_VEHICLE);
    CHECK(mock.calls.back().arg_count == 3u); // Vehicle(2) + u32 modHash
    CHECK(mock.calls.back().args[2] == Vehicle::kModTrackerAdvanced);

    CHECK(Vehicle::remove_mod_item(NativeInvoker(&api), mock.veh_handle, Vehicle::kModNitrousBasic));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_REMOVE_MOD_ITEM_FROM_VEHICLE);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(veh.set_mod_kit(1));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_MOD_KIT);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(Vehicle::set_mod_kit(NativeInvoker(&api), mock.veh_handle, -1));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_MOD_KIT);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[2])) == -1);

    CHECK(veh.is_mod_installed(Vehicle::kModNitrousBasic));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_IS_MOD_INSTALLED_ON_VEHICLE);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(veh.current_mod_in_slot(Vehicle::kModSlotBoost) == Vehicle::kModNitrousBasic);
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_GET_CURRENT_MOD_ITEM_IN_SLOT_ON_VEHICLE);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == Vehicle::kModSlotBoost);

    CHECK(veh.get_mod_flag(Vehicle::kModSlotRoof));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_GET_VEHICLE_MOD_FLAG);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == Vehicle::kModSlotRoof);

    // Zero mod hash / invalid lights / out-of-range lock / NaN / invalid handle must fail cleanly
    mock.clear();
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    CHECK(!veh.add_mod_item(0u));
    CHECK(!veh.remove_mod_item(0u));
    CHECK(!Vehicle(&api, {}).set_mod_kit(1));
    CHECK(!veh.set_lights(0));
    CHECK(!veh.set_lights(-1));
    CHECK(!veh.set_lights(3));
    CHECK(!veh.set_lights(4));
    CHECK(!veh.set_doors_locked(-1));
    CHECK(!veh.set_doors_locked(21));
    CHECK(!veh.set_individual_door_locked(-1, 2));
    CHECK(!veh.set_individual_door_locked(6, 2));
    CHECK(!veh.set_doors_locked_for_ped({}, true));
    CHECK(!veh.set_tyre_bulletproof(-1, true));
    CHECK(!veh.set_tyre_bulletproof(8, true));
    CHECK(!veh.set_tyre_fixed(8));
    CHECK(!veh.set_dirt_level(kNan));
    CHECK(!veh.set_engine_health(kNan));
    CHECK(!veh.set_body_health(kNan));
    CHECK(!veh.set_petrol_tank_health(kNan));
    CHECK(!veh.set_forward_speed(kNan));
    CHECK(!veh.override_nitrous_capacity(-1.0f));
    CHECK(!veh.override_nitrous_capacity(kNan));
    CHECK(!veh.set_nitrous_level(kNan));
    CHECK(!veh.set_petrol_level_fraction(kNan));
    CHECK(!veh.set_min_petrol_level_fraction(kNan));
    CHECK(mock.calls.empty());
    return true;
}

bool test_camera_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Camera cam(&api);

    const auto cpos = cam.coords();
    CHECK(approx(cpos.x, 100.0f) && approx(cpos.y, 200.0f) && approx(cpos.z, 30.0f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::GET_GAMEPLAY_CAM_COORD);
    CHECK(mock.calls.back().arg_count == 0u);

    const auto rot_rad = cam.cam_rot_rad();
    CHECK(approx(rot_rad.z, kPi * 0.5f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::GET_GAMEPLAY_CAM_ROT);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 2u);

    const auto rot_deg = cam.cam_rot_deg();
    CHECK(approx(rot_deg.z, 90.0f));

    const auto fwd = cam.cam_forward();
    CHECK(approx(fwd.x, -1.0f) && approx(fwd.y, 0.0f) && approx(fwd.z, 0.0f));

    CHECK(approx(cam.fov(), 55.0f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::GET_GAMEPLAY_CAM_FOV);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(cam.set_shake_amplitude(0.5f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE);
    CHECK(mock.calls.back().arg_count == 1u);

    // Wave 3 scripted Camera ABI verification
    // CAMERA::CREATE_CAMERA (0x15B993B9A8320786, 2 cells -> 4B i32 handle)
    const int32_t h1 = cam.create_camera();
    CHECK(h1 == 0x00001201);
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::CREATE_CAMERA);
    CHECK(mock.calls.back().hash == 0x15B993B9A8320786ULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == Camera::kCamDefaultAnimated);
    CHECK(mock.calls.back().args[1] == 1u);

    const int32_t h_named = cam.create_camera("DEFAULT_ANIMATED_CAMERA", false);
    CHECK(h_named == 0x00001201);
    CHECK(mock.calls.back().args[0] == Camera::kCamDefaultAnimated);
    CHECK(mock.calls.back().args[1] == 0u);

    // CAMERA::CREATE_CAMERA_WITH_PARAMS (0xD81D29F467466460, 8 cells -> 4B i32 handle)
    const vise::Vec3 pos{12.5f, -34.25f, 5.75f};
    const vise::Vec3 rot{0.15f, 0.0f, 1.5707963f};
    const uint64_t expected_pos_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.y)) << 32u);
    const uint64_t expected_pos_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.z));
    const uint64_t expected_rot_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(rot.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(rot.y)) << 32u);
    const uint64_t expected_rot_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(rot.z));

    const int32_t h2 = cam.create_camera_with_params(Camera::kCamDefaultAnimated, pos, rot, 75.0f, true, 2);
    CHECK(h2 == 0x00001202);
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::CREATE_CAMERA_WITH_PARAMS);
    CHECK(mock.calls.back().arg_count == 8u);
    CHECK(mock.calls.back().args[0] == Camera::kCamDefaultAnimated);
    CHECK(mock.calls.back().args[1] == expected_pos_xy);
    CHECK(mock.calls.back().args[2] == expected_pos_z);
    CHECK(mock.calls.back().args[3] == expected_rot_xy);
    CHECK(mock.calls.back().args[4] == expected_rot_z);
    CHECK(mock.calls.back().args[5] == pack_f32(75.0f));
    CHECK(mock.calls.back().args[6] == 1u);
    CHECK(mock.calls.back().args[7] == 2u);

    CHECK(cam.does_cam_exist(h1));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::DOES_CAM_EXIST);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(h1));

    CHECK(cam.set_active(h1, true));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_CAM_ACTIVE);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(h1));
    CHECK(mock.calls.back().args[1] == 1u);

    // Exact 4-cell layout for CAMERA::SET_CAM_COORD (0x611B6219061182BE) with +0x18 BOOL!
    CHECK(cam.set_coord(h1, pos));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_CAM_COORD);
    CHECK(mock.calls.back().hash == 0x611B6219061182BEULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(h1));
    CHECK(mock.calls.back().args[1] == expected_pos_xy);
    CHECK(mock.calls.back().args[2] == expected_pos_z);
    CHECK(mock.calls.back().args[3] == 1u); // default p2 = true

    CHECK(cam.set_coord(h1, pos, false));
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[3] == 0u);

    // Exact 5-cell layout for CAMERA::SET_CAM_ROT (0xF52878E69C20597E) with RADIANS & +0x20 BOOL!
    CHECK(cam.set_rot(h1, rot));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_CAM_ROT);
    CHECK(mock.calls.back().hash == 0xF52878E69C20597EULL);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(h1));
    CHECK(mock.calls.back().args[1] == expected_rot_xy);
    CHECK(mock.calls.back().args[2] == expected_rot_z);
    CHECK(mock.calls.back().args[3] == 2u); // default rot_order = 2 (YXZ)
    CHECK(mock.calls.back().args[4] == 1u); // default p3 = true

    CHECK(cam.set_rot(h1, rot, 0, false));
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[3] == 0u);
    CHECK(mock.calls.back().args[4] == 0u);

    // Exact 2-cell layout for CAMERA::SET_CAM_FOV (0x77262BD6D89991A6) clamped [1.0f, 130.0f] deg!
    CHECK(cam.set_fov(h1, 65.0f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_CAM_FOV);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(h1));
    CHECK(mock.calls.back().args[1] == pack_f32(65.0f));

    CHECK(cam.set_fov(h1, -10.0f));
    CHECK(mock.calls.back().args[1] == pack_f32(1.0f));

    CHECK(cam.set_fov(h1, 180.0f));
    CHECK(mock.calls.back().args[1] == pack_f32(130.0f));

    // Script camera getters
    const auto gpos = cam.get_coord(h1);
    CHECK(approx(gpos.x, 10.0f) && approx(gpos.y, 20.0f) && approx(gpos.z, 30.0f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::GET_CAM_COORD);
    CHECK(mock.calls.back().arg_count == 1u);

    const auto grot = cam.get_rot_rad(h1, 2);
    CHECK(approx(grot.x, 0.25f) && approx(grot.z, -0.5f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::GET_CAM_ROT);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(approx(cam.get_fov(h1), 62.5f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::GET_CAM_FOV);
    CHECK(mock.calls.back().arg_count == 1u);

    // Exact 6-cell layout for CAMERA::RENDER_SCRIPT_CAMS (0x1B6BD1B0CCD7EE98)
    CHECK(cam.render_script_cams(true, true, 250, true, false, 0));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::RENDER_SCRIPT_CAMS);
    CHECK(mock.calls.back().arg_count == 6u);
    CHECK(mock.calls.back().args[0] == 1u);
    CHECK(mock.calls.back().args[1] == 1u);
    CHECK(mock.calls.back().args[2] == 250u);
    CHECK(mock.calls.back().args[3] == 1u);
    CHECK(mock.calls.back().args[4] == 0u);
    CHECK(mock.calls.back().args[5] == 0u);

    // Exact 2-cell layout for CAMERA::DESTROY_CAM (0x2802AEBAB1981F49)
    CHECK(cam.destroy_cam(h1));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::DESTROY_CAM);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(h1));
    CHECK(mock.calls.back().args[1] == 0u);

    CHECK(cam.destroy_cam(h2, true));
    CHECK(mock.calls.back().args[1] == 1u);

    // JOAAT32 camera shakes
    CHECK(cam.shake_gameplay(Camera::kShakeDrunk, 0.75f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SHAKE_GAMEPLAY_CAM);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == Camera::kShakeDrunk);
    CHECK(mock.calls.back().args[1] == pack_f32(0.75f));

    CHECK(cam.shake_cam(h1, Camera::kShakeHand, 0.5f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SHAKE_CAM);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(h1));
    CHECK(mock.calls.back().args[1] == Camera::kShakeHand);
    CHECK(mock.calls.back().args[2] == pack_f32(0.5f));

    // Safety guards reject zero cam handle / zero hash / invalid rot_order / NaN
    mock.clear();
    CHECK(cam.create_camera(0u) == 0);
    CHECK(!cam.does_cam_exist(0));
    CHECK(!cam.set_active(0, true));
    CHECK(!cam.set_coord(0, pos));
    CHECK(!cam.set_coord(h1, {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f}));
    CHECK(!cam.set_rot(0, rot));
    CHECK(!cam.set_rot(h1, rot, 6));
    CHECK(!cam.set_fov(0, 50.0f));
    CHECK(!cam.set_fov(h1, std::numeric_limits<float>::quiet_NaN()));
    CHECK(!cam.destroy_cam(0));
    CHECK(!cam.shake_gameplay(0u, 1.0f));
    CHECK(mock.calls.empty());
    return true;
}

bool test_weapon_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Weapon wpn(&api);

    CHECK(wpn.is_valid(0x63701876u));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::IS_WEAPON_VALID);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0x63701876u);

    CHECK(wpn.ped_has(mock.ped_handle, 0x63701876u));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::HAS_PED_GOT_WEAPON);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[2] == 0x63701876u);

    const auto cur = wpn.current_weapon(mock.ped_handle);
    CHECK(cur.has_value() && *cur == 0x63701876u);
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::GET_CURRENT_PED_WEAPON);
    CHECK(mock.calls.back().arg_count == 5u);

    CHECK(wpn.equip(mock.ped_handle, 0x63701876u));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::SET_CURRENT_PED_WEAPON);
    CHECK(mock.calls.back().arg_count == 8u);
    CHECK(mock.calls.back().args[2] == 0x63701876u);
    CHECK(mock.calls.back().args[3] == 1u);
    CHECK(mock.calls.back().args[7] == 4u);

    CHECK(wpn.refill_current_ammo(mock.ped_handle));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::_REFILL_AMMO_IN_CURRENT_PED_WEAPON);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(wpn.set_infinite_ammo_all(mock.ped_handle, true));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::_SET_PED_INFINITE_AMMO_ALL);
    CHECK(mock.calls.back().hash == 0xB97496400434A90CULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(Weapon::set_infinite_ammo_all(NativeInvoker(&api), mock.ped_handle, false));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::_SET_PED_INFINITE_AMMO_ALL);
    CHECK(mock.calls.back().args[2] == 0u);

    CHECK(wpn.is_infinite_ammo_all(mock.ped_handle));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::_GET_PED_UNLIMITED_AMMO_ALL_WEAPONS);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(wpn.set_infinite_ammo_clip(mock.ped_handle, true));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::_SET_PED_INFINITE_AMMO_CLIP);
    CHECK(mock.calls.back().hash == 0x494358BE0455E1F9ULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(Weapon::set_infinite_ammo_clip(NativeInvoker(&api), mock.ped_handle, false));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::_SET_PED_INFINITE_AMMO_CLIP);
    CHECK(mock.calls.back().args[2] == 0u);

    CHECK(wpn.is_infinite_ammo_clip(mock.ped_handle));
    CHECK(mock.calls.back().hash == vise::natives::WEAPON::_GET_PED_UNLIMITED_AMMO_CLIP);
    CHECK(mock.calls.back().arg_count == 2u);

    // Longarm carry limit (clamped [1..50]; protagonist IDs like 0xC0000003 have bit 31 set)
    const auto jason_inv_id = static_cast<int32_t>(0xC0000003u);
    CHECK(wpn.set_longarm_carry_limit(jason_inv_id, 12));
    CHECK(mock.calls.back().hash == vise::natives::INVENTORY::_SET_LONGARM_CARRY_LIMIT);
    CHECK(mock.calls.back().hash == 0x8534B36C6846E0EFULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(static_cast<uint32_t>(mock.calls.back().args[0]) == 0xC0000003u);
    CHECK(mock.calls.back().args[1] == 12u);

    // Clamp low (< 1 -> 1) and high (> 50 -> 50)
    CHECK(wpn.set_longarm_carry_limit(jason_inv_id, 0));
    CHECK(mock.calls.back().args[1] == 1u);
    CHECK(wpn.set_longarm_carry_limit(jason_inv_id, -10));
    CHECK(mock.calls.back().args[1] == 1u);
    CHECK(wpn.set_longarm_carry_limit(jason_inv_id, 68));
    CHECK(mock.calls.back().args[1] == 50u);
    CHECK(Weapon::set_longarm_carry_limit(NativeInvoker(&api), jason_inv_id, 999));
    CHECK(mock.calls.back().args[1] == 50u);

    // Ped overload resolves _INVENTORY_GET_INVENTORY_ID_FROM_PED then sets limit
    mock.clear();
    CHECK(wpn.set_longarm_carry_limit(mock.ped_handle, 8));
    CHECK(mock.calls.size() == 2u);
    CHECK(mock.calls[0].hash == vise::natives::INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED);
    CHECK(mock.calls[0].arg_count == 2u);
    CHECK(mock.calls[1].hash == vise::natives::INVENTORY::_SET_LONGARM_CARRY_LIMIT);
    CHECK(mock.calls[1].arg_count == 2u);
    CHECK(static_cast<uint32_t>(mock.calls[1].args[0]) == 0xC0000003u);
    CHECK(mock.calls[1].args[1] == 8u);

    CHECK(wpn.reset_longarm_carry_limit(jason_inv_id));
    CHECK(mock.calls.back().hash == vise::natives::INVENTORY::_RESET_LONGARM_CARRY_LIMIT);
    CHECK(mock.calls.back().hash == 0xE099B0504524EC04ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(static_cast<uint32_t>(mock.calls.back().args[0]) == 0xC0000003u);

    // Outgoing damage multiplier: loops 0..18 via PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE
    // and NEVER touches incoming-only PED::_SET_TOTAL_PED_DAMAGE_MODIFIER!
    mock.clear();
    CHECK(wpn.set_outgoing_damage_multiplier(mock.ped_handle, 100.0f));
    CHECK(mock.calls.size() == 19u);
    for (std::size_t dt = 0u; dt < 19u; ++dt) {
        CHECK(mock.calls[dt].hash == vise::natives::PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE);
        CHECK(mock.calls[dt].hash == 0x382010F8E2E729CBULL);
        CHECK(mock.calls[dt].hash != vise::natives::PED::_SET_TOTAL_PED_DAMAGE_MODIFIER);
        CHECK(mock.calls[dt].arg_count == 4u);
        CHECK(mock.calls[dt].args[0] == mock.ped_handle.lo);
        CHECK(mock.calls[dt].args[1] == mock.ped_handle.hi);
        CHECK(mock.calls[dt].args[2] == static_cast<uint64_t>(dt));
        CHECK(mock.calls[dt].args[3] == pack_f32(100.0f));
    }

    // Negative multiplier clamps safely to 0.0f; single-type setter works for 0..18
    mock.clear();
    CHECK(Weapon::set_outgoing_damage_multiplier(NativeInvoker(&api), mock.ped_handle, -5.0f));
    CHECK(mock.calls.size() == 19u);
    CHECK(mock.calls[0].args[3] == pack_f32(0.0f));

    CHECK(wpn.set_outgoing_damage_multiplier_for_type(mock.ped_handle, 2, 25.0f));
    CHECK(mock.calls.back().hash == vise::natives::PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 2u);
    CHECK(mock.calls.back().args[3] == pack_f32(25.0f));

    // Safety guards: invalid ped, invalid inventory ID (0 / -1), out-of-range damageType, NaN/Inf
    mock.clear();
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    CHECK(!wpn.set_infinite_ammo_all({}, true));
    CHECK(!wpn.set_infinite_ammo_clip({}, true));
    CHECK(!wpn.set_longarm_carry_limit(0, 10));
    CHECK(!wpn.set_longarm_carry_limit(-1, 10));
    CHECK(!wpn.set_longarm_carry_limit(vise::NativeHandle{}, 10));
    CHECK(!wpn.reset_longarm_carry_limit(0));
    CHECK(!wpn.reset_longarm_carry_limit(-1));
    CHECK(!wpn.set_outgoing_damage_multiplier({}, 10.0f));
    CHECK(!wpn.set_outgoing_damage_multiplier(mock.ped_handle, kNan));
    CHECK(!wpn.set_outgoing_damage_multiplier(mock.ped_handle, kInf));
    CHECK(!wpn.set_outgoing_damage_multiplier_for_type(mock.ped_handle, -1, 2.0f));
    CHECK(!wpn.set_outgoing_damage_multiplier_for_type(mock.ped_handle, 19, 2.0f));
    CHECK(mock.calls.empty());
    return true;
}

bool test_world_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const World world(&api);

    // Clock
    const auto t = world.clock_time();
    CHECK(t.hours == 18 && t.minutes == 30 && t.seconds == 45);
    CHECK(mock.calls.size() == 3u);
    CHECK(mock.calls[0].hash == vise::natives::CLOCK::GET_CLOCK_HOURS && mock.calls[0].arg_count == 0u);
    CHECK(mock.calls[1].hash == vise::natives::CLOCK::GET_CLOCK_MINUTES && mock.calls[1].arg_count == 0u);
    CHECK(mock.calls[2].hash == vise::natives::CLOCK::GET_CLOCK_SECONDS && mock.calls[2].arg_count == 0u);

    CHECK(world.set_clock_time(20, 15, 0, true));
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::SET_CLOCK_TIME);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == 20u && mock.calls.back().args[1] == 15u &&
          mock.calls.back().args[2] == 0u && mock.calls.back().args[3] == 1u);

    CHECK(world.pause_clock(true));
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::PAUSE_CLOCK);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 1u);

    CHECK(world.is_clock_paused());
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::_IS_CLOCK_PAUSED);
    CHECK(mock.calls.back().arg_count == 0u);

    // Weather
    const auto ws = world.weather_state();
    CHECK(ws.has_value());
    CHECK(ws->prev_hash == joaat32("extrasunny"));
    CHECK(ws->next_hash == joaat32("clouds"));
    CHECK(approx(ws->blend, 0.25f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::GET_CURR_WEATHER_STATE);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(world.set_weather("extrasunny", true));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_CURR_WEATHER_STATE);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == joaat32("extrasunny"));
    CHECK(mock.calls.back().args[1] == joaat32("extrasunny"));
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(world.force_lightning());
    CHECK(mock.calls.back().hash == vise::natives::MISC::FORCE_LIGHTNING_FLASH);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(world.set_rain(0.75f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_RAIN);
    CHECK(mock.calls.back().arg_count == 1u);

    CHECK(world.set_wind_speed(12.0f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_WIND_SPEED);
    CHECK(mock.calls.back().arg_count == 1u);

    CHECK(world.set_time_scale(0.5f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_TIME_SCALE);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(0.5f));

    // Safe range clamp: 0.0f avoids g_TimeScaleLocked trap; >1.0f clamps to 1.0f
    CHECK(world.set_time_scale(0.0f));
    CHECK(mock.calls.back().args[0] == pack_f32(World::kMinSafeTimeScale));
    CHECK(world.set_time_scale(-2.0f));
    CHECK(mock.calls.back().args[0] == pack_f32(World::kMinSafeTimeScale));
    CHECK(world.set_time_scale(3.0f));
    CHECK(mock.calls.back().args[0] == pack_f32(World::kMaxSafeTimeScale));

    // Explicit force=true bypasses clamp
    CHECK(world.set_time_scale(0.0f, true));
    CHECK(mock.calls.back().args[0] == pack_f32(0.0f));

    // Non-finite scale rejected cleanly
    mock.clear();
    CHECK(!world.set_time_scale(std::numeric_limits<float>::quiet_NaN()));
    CHECK(!world.set_time_scale(std::numeric_limits<float>::infinity(), true));
    CHECK(mock.calls.empty());

    CHECK(approx(world.script_time_scale(), 0.5f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::_GET_SCRIPT_TIME_SCALE);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(world.clear_area({10.0f, 20.0f, 30.0f}, 50.0f, 0u));
    CHECK(mock.calls.back().hash == vise::natives::MISC::CLEAR_AREA);
    CHECK(mock.calls.back().arg_count == 4u);

    // Waypoint
    const auto wp = world.waypoint_coords();
    CHECK(wp.has_value() && approx(wp->x, -3066.5f) && approx(wp->y, -3686.25f));
    CHECK(mock.calls.back().hash == vise::natives::MAP::_GET_WAYPOINT_COORDS);
    CHECK(mock.calls.back().arg_count == 0u);

    mock.waypoint_active = false;
    CHECK(!world.waypoint_coords().has_value());
    mock.waypoint_active = true;

    // Ground probe (verifies BOTH nullptr outNormal AND 16-byte aligned AlignedVec3!)
    const auto gz_only = world.get_ground_z({-2275.5f, -5708.25f, 100.0f});
    CHECK(gz_only.has_value() && approx(*gz_only, 12.75f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[3] == 0u); // nullptr for outNormal

    vise::Vec3 out_normal{};
    const auto gz_with_n = world.get_ground_z({-2275.5f, -5708.25f, 100.0f}, &out_normal);
    CHECK(gz_with_n.has_value() && approx(*gz_with_n, 12.75f));
    CHECK(approx(out_normal.z, 1.0f));
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[3] != 0u && (mock.calls.back().args[3] % 16u) == 0u);

    const auto ground = world.ground_z_and_normal({-2275.5f, -5708.25f, 100.0f});
    CHECK(ground.has_value());
    CHECK(approx(ground->z, 12.75f));
    CHECK(approx(ground->normal.z, 1.0f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[3] != 0u && (mock.calls.back().args[3] % 16u) == 0u);

    // Non-finite probe coords rejected cleanly
    mock.clear();
    CHECK(!world.get_ground_z({std::numeric_limits<float>::quiet_NaN(), 0.0f, 10.0f}).has_value());
    CHECK(mock.calls.empty());

    // Raycast (verifies 8-cell probe + 6-cell result + 16-byte aligned AlignedVec3 out-pointers!)
    mock.clear();
    const auto ray = world.raycast({0.0f, 0.0f, 10.0f}, {0.0f, 50.0f, 10.0f});
    CHECK(ray.has_value() && ray->hit);
    CHECK(approx(ray->coords.x, 11.0f) && approx(ray->coords.y, 22.0f) && approx(ray->coords.z, 33.0f));
    CHECK(approx(ray->normal.y, 1.0f));
    CHECK(handles_equal(ray->entity, mock.veh_handle));
    CHECK(mock.calls.size() == 2u);
    CHECK(mock.calls[0].hash ==
          vise::natives::SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE);
    CHECK(mock.calls[0].arg_count == 8u);
    CHECK(mock.calls[1].hash == vise::natives::SHAPETEST::GET_SHAPE_TEST_RESULT);
    CHECK(mock.calls[1].arg_count == 6u);

    // 64-bit model streaming helpers
    CHECK(world.is_model_valid("tempesta"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::IS_MODEL_VALID);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == model_hash64("tempesta"));

    CHECK(world.is_model_vehicle("tempesta"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::IS_MODEL_A_VEHICLE);
    CHECK(mock.calls.back().arg_count == 1u);

    CHECK(world.request_model("tempesta"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::REQUEST_MODEL);
    CHECK(mock.calls.back().arg_count == 1u);

    CHECK(world.has_model_loaded("tempesta"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::HAS_MODEL_LOADED);
    CHECK(mock.calls.back().arg_count == 1u);

    CHECK(world.release_model("tempesta"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED);
    CHECK(mock.calls.back().arg_count == 1u);
    return true;
}

bool test_protagonist_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Protagonist prot(&api);

    CHECK(prot.get_character_hash() == Protagonist::kPersCharJason);
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_GET_PLAYER_CHARACTER_HASH);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0u);

    CHECK(prot.is_jason());
    CHECK(!prot.is_lucia());

    CHECK(prot.get_partner_character_hash() == Protagonist::kPersCharLucia);
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_GET_PARTNER_PLAYER_CHARACTER_HASH);
    CHECK(mock.calls.back().arg_count == 0u);

    const auto partner = prot.get_partner_ped();
    CHECK(handles_equal(partner, mock.partner_ped_handle));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_GET_PARTNER_PED);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(!prot.is_swap_active());
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(prot.is_ped_ready_for_switch(mock.partner_ped_handle));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_IS_PROTAGONIST_PED_READY_FOR_SWITCH);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == mock.partner_ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.partner_ped_handle.hi);

    // Exact 5 logical args / 6 cells ABI for PLAYER::_CHANGE_PLAYER_TO_PED (0x0AB768C90340657C)
    CHECK(prot.change_player_to_ped(0u, mock.partner_ped_handle, true, false, true));
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_CHANGE_PLAYER_TO_PED);
    CHECK(mock.calls.back().arg_count == 6u);
    CHECK(mock.calls.back().args[0] == 0u);
    CHECK(mock.calls.back().args[1] == mock.partner_ped_handle.lo);
    CHECK(mock.calls.back().args[2] == mock.partner_ped_handle.hi);
    CHECK(mock.calls.back().args[3] == 1u); // keep_tasks
    CHECK(mock.calls.back().args[4] == 0u); // p3
    CHECK(mock.calls.back().args[5] == 1u); // p4

    // PersChar companions & async path safety guard (bit 30 / -1 MUST be rejected!)
    CHECK(prot.is_perschar_ready(Protagonist::kPersCharLucia));
    CHECK(mock.calls.back().hash == vise::natives::PERSCHAR::_IS_PERSISTENT_CHARACTER_ENTITY_READY);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == Protagonist::kPersCharLucia);

    const auto pc = prot.query_perschar(Protagonist::kPersCharLucia);
    CHECK(handles_equal(pc, mock.perschar_handle));
    CHECK(mock.calls.back().hash == vise::natives::PERSCHAR::_QUERY_PERSCHAR_INDEX_FROM_HASH);
    CHECK(mock.calls.back().arg_count == 1u);

    const auto pc_ped = prot.get_perschar_ped(pc);
    CHECK(handles_equal(pc_ped, mock.partner_ped_handle));
    CHECK(mock.calls.back().hash == vise::natives::PERSCHAR::_GET_PERSCHAR_PED_INDEX);
    CHECK(mock.calls.back().arg_count == 2u);

    const uint64_t async_h = prot.change_player_perschar_async(Protagonist::kPersCharLucia);
    CHECK(async_h == 0x1122334455667788ULL);
    CHECK(mock.calls.back().hash == vise::natives::PLAYER::_CHANGE_PLAYER_PERSCHAR_ASYNC);
    CHECK(mock.calls.back().arg_count == 6u);
    CHECK(mock.calls.back().args[0] == Protagonist::kPersCharLucia);
    CHECK(mock.calls.back().args[5] == 0u); // scriptResourceId == 0

    // Crash guard: -1 (bit 30 set) and invalid handles must NOT invoke the native
    mock.clear();
    CHECK(prot.change_player_perschar_async(Protagonist::kPersCharLucia, false, false, false, 0u, -1) == 0u);
    CHECK(!prot.change_player_to_ped(0u, {}));
    CHECK(!prot.is_ped_ready_for_switch({}));
    CHECK(mock.calls.empty());
    return true;
}

bool test_fire_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Fire fire(&api);

    // Exact 7-cell layout for FIRE::ADD_EXPLOSION (0x6256DACF8290A709):
    //   cell[0..1]: packed 16B Vec3
    //   cell[2]:    i32 explosionTag
    //   cell[3]:    f32 damageScale
    //   cell[4]:    BOOL audible
    //   cell[5]:    BOOL invisible
    //   cell[6]:    f32 camShake (NO 9th arg!)
    const vise::Vec3 pos{12.5f, -34.25f, 5.75f};
    CHECK(fire.add_explosion(pos, ExplosionTag::Rocket, 1.5f, true, false, 0.75f));
    const auto& c = mock.calls.back();
    CHECK(c.hash == vise::natives::FIRE::ADD_EXPLOSION);
    CHECK(c.arg_count == 7u);
    const uint64_t expected_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.y)) << 32u);
    const uint64_t expected_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.z));
    CHECK(c.args[0] == expected_xy);
    CHECK(c.args[1] == expected_z);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(c.args[2])) == 38); // Rocket = 38 in 1.0.2.1!
    CHECK(c.args[3] == pack_f32(1.5f));
    CHECK(c.args[4] == 1u);
    CHECK(c.args[5] == 0u);
    CHECK(c.args[6] == pack_f32(0.75f));

    // Verify ADD_EXPLOSION_WITH_USER_VFX (8 cells)
    CHECK(fire.add_explosion_with_user_vfx(pos, ExplosionTag::Flashbang, 0xAABBCCDDu, 0.5f, true, true, 0.25f));
    CHECK(mock.calls.back().hash == vise::natives::FIRE::ADD_EXPLOSION_WITH_USER_VFX);
    CHECK(mock.calls.back().arg_count == 8u);
    CHECK(mock.calls.back().args[2] == 53u); // Flashbang = 53
    CHECK(mock.calls.back().args[3] == 0xAABBCCDDu);
    CHECK(mock.calls.back().args[4] == pack_f32(0.5f));
    CHECK(mock.calls.back().args[5] == 1u);
    CHECK(mock.calls.back().args[6] == 1u);
    CHECK(mock.calls.back().args[7] == pack_f32(0.25f));

    // Verify ADD_OWNED_EXPLOSION (9 cells)
    CHECK(fire.add_owned_explosion(mock.ped_handle, pos, ExplosionTag::BreachingCharge, 2.0f, true, false, 1.0f));
    CHECK(mock.calls.back().hash == vise::natives::FIRE::ADD_OWNED_EXPLOSION);
    CHECK(mock.calls.back().arg_count == 9u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == expected_xy);
    CHECK(mock.calls.back().args[3] == expected_z);
    CHECK(mock.calls.back().args[4] == 58u); // BreachingCharge = 58
    CHECK(mock.calls.back().args[5] == pack_f32(2.0f));
    CHECK(mock.calls.back().args[8] == pack_f32(1.0f));

    // Verify IS_EXPLOSION_IN_SPHERE (4 cells)
    CHECK(fire.is_explosion_in_sphere(ExplosionTag::DontCare, pos, 25.0f));
    CHECK(mock.calls.back().hash == vise::natives::FIRE::IS_EXPLOSION_IN_SPHERE);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[0])) == -1);
    CHECK(mock.calls.back().args[1] == expected_xy);
    CHECK(mock.calls.back().args[2] == expected_z);
    CHECK(mock.calls.back().args[3] == pack_f32(25.0f));

    // Invalid owner rejected cleanly
    mock.clear();
    CHECK(!fire.add_owned_explosion({}, pos, ExplosionTag::Grenade));
    CHECK(mock.calls.empty());
    return true;
}

bool test_audio_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Audio audio(&api);

    CHECK(audio.skip_radio_forward());
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::SKIP_RADIO_FORWARD);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(audio.skip_radio_station_forward(0x12345678u, 60.0f));
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_SKIP_RADIO_STATION_FORWARD);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 0x12345678u);
    CHECK(mock.calls.back().args[1] == pack_f32(60.0f));

    // AUDIO::_CHANGE_ENTITY_RADIO_STATION (5 cells: Entity(2) + u32 stationHash + BOOL p2 + BOOL p3)
    CHECK(audio.change_entity_radio_station(mock.veh_handle, Audio::kRadioOff));
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_CHANGE_ENTITY_RADIO_STATION);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.hi);
    CHECK(mock.calls.back().args[2] == Audio::kRadioOff);
    CHECK(mock.calls.back().args[3] == 1u);
    CHECK(mock.calls.back().args[4] == 0u);

    CHECK(audio.change_entity_radio_station(mock.veh_handle, "OFF", false, true));
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_CHANGE_ENTITY_RADIO_STATION);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[2] == Audio::kRadioOff);
    CHECK(mock.calls.back().args[3] == 0u);
    CHECK(mock.calls.back().args[4] == 1u);

    CHECK(audio.get_player_radio_station_hash() == 0x12345678u);
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_GET_PLAYER_RADIO_STATION_HASH);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(audio.get_player_radio_station_genre() == Audio::kRadioGenreUnspecified);
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::GET_PLAYER_RADIO_STATION_GENRE);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(audio.get_entity_radio_station(mock.veh_handle) == 0x87654321u);
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_GET_ENTITY_RADIO_STATION);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(audio.get_num_unlocked_radio_stations() == 12);
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::GET_NUM_UNLOCKED_RADIO_STATIONS);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(audio.get_radio_station_hash(0) == Audio::kRadioOff);
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::GET_RADIO_STATION_NAME);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0u);

    CHECK(audio.is_local_player_radio_on());
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_GET_LOCAL_PLAYER_RADIO_IS_ON);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(audio.turn_player_radio_on(true));
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_TURN_PLAYER_RADIO_ON);
    CHECK(mock.calls.back().arg_count == 1u);

    CHECK(audio.turn_player_radio_off(false));
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_TURN_PLAYER_RADIO_OFF);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0u);

    CHECK(audio.turn_entity_radio_on(mock.veh_handle, true));
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_TURN_ENTITY_RADIO_ON);
    CHECK(mock.calls.back().arg_count == 3u);

    CHECK(audio.turn_entity_radio_off(mock.veh_handle, true));
    CHECK(mock.calls.back().hash == vise::natives::AUDIO::_TURN_ENTITY_RADIO_OFF);
    CHECK(mock.calls.back().arg_count == 3u);

    // Invalid entity / zero station hash rejected cleanly
    mock.clear();
    CHECK(!audio.change_entity_radio_station({}, Audio::kRadioOff));
    CHECK(!audio.change_entity_radio_station(mock.veh_handle, 0u));
    CHECK(mock.calls.empty());
    return true;
}

bool test_object_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Object obj_api(&api);

    // Exact 10-cell ABI for OBJECT::CREATE_OBJECT (0x62D7F2A8EC299D67)
    // CRITICAL: cell[5] (+0x28) MUST be auto-filled with 0ULL!
    const vise::Vec3 pos{100.5f, -200.25f, 15.0f};
    const uint64_t expected_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.y)) << 32u);
    const uint64_t expected_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(pos.z));

    const uint64_t created = obj_api.create_object(
        Object::kModelConstructionLift, pos, true, false, true, true, false);
    CHECK(created == 0x00ABCDEF12345678ULL);
    const auto& c = mock.calls.back();
    CHECK(c.hash == vise::natives::OBJECT::CREATE_OBJECT);
    CHECK(c.arg_count == 10u);
    CHECK(c.args[0] == Object::kModelConstructionLift); // +0x00 u64 MM3-64
    CHECK(c.args[1] == expected_xy);                    // +0x08 Vec3.xy
    CHECK(c.args[2] == expected_z);                     // +0x10 Vec3.z
    CHECK(c.args[3] == 1u);                             // +0x18 is_network
    CHECK(c.args[4] == 0u);                             // +0x20 script_host_obj
    CHECK(c.args[5] == 0u);                             // +0x28 MANDATORY UNREAD PADDING == 0!
    CHECK(c.args[6] == 1u);                             // +0x30 dynamic / force_to_be_object
    CHECK(c.args[7] == 1u);                             // +0x38 p6 flags
    CHECK(c.args[8] == 0u);                             // +0x40 owner_or_callback_handle
    CHECK(c.args[9] == 0u);                             // +0x48 script_resource_id

    // String overload hashes via MM3-64
    const uint64_t created_str = obj_api.create_object(
        "digger_batchlod", pos, false, false, true);
    CHECK(created_str == 0x00ABCDEF12345678ULL);
    CHECK(mock.calls.back().args[0] == Object::kModelDiggerBatchLod);
    CHECK(mock.calls.back().arg_count == 10u);
    CHECK(mock.calls.back().args[5] == 0u);

    // Exact 11-cell ABI for OBJECT::CREATE_OBJECT_NO_OFFSET (0xB5D931480F975EE7)
    const uint64_t created_no_off = obj_api.create_object_no_offset(
        Object::kModelCraneBatchLod, pos, false, true, true, true, 7u, 0u, 0);
    CHECK(created_no_off == 0x00FEDCBA87654321ULL);
    const auto& c2 = mock.calls.back();
    CHECK(c2.hash == vise::natives::OBJECT::CREATE_OBJECT_NO_OFFSET);
    CHECK(c2.arg_count == 11u);
    CHECK(c2.args[0] == Object::kModelCraneBatchLod);
    CHECK(c2.args[3] == 0u);  // is_network
    CHECK(c2.args[4] == 1u);  // script_host_obj
    CHECK(c2.args[5] == 0u);  // +0x28 MANDATORY UNREAD PADDING == 0!
    CHECK(c2.args[6] == 1u);  // dynamic
    CHECK(c2.args[7] == 1u);  // force_to_be_object
    CHECK(c2.args[8] == 7u);  // flags
    CHECK(c2.args[9] == 0u);  // owner_handle
    CHECK(c2.args[10] == 0u); // script_res_id

    // OBJECT::DELETE_OBJECT passes a 16-byte aligned 16B handle pointer and clears caller handle
    vise::NativeHandle h = mock.obj_handle;
    CHECK(h.valid());
    CHECK(obj_api.delete_object(h));
    CHECK(!h.valid());
    CHECK(h.lo == 0u && h.hi == 0u);
    CHECK(mock.calls.back().hash == vise::natives::OBJECT::DELETE_OBJECT);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK((mock.calls.back().args[0] % 16u) == 0u);

    // PLACE_OBJECT_ON_GROUND_PROPERLY (4 cells)
    CHECK(obj_api.place_on_ground_properly(mock.obj_handle, true, false));
    CHECK(mock.calls.back().hash == vise::natives::OBJECT::PLACE_OBJECT_ON_GROUND_PROPERLY);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 1u);
    CHECK(mock.calls.back().args[3] == 0u);

    // Safety guards: zero model, bit-30 script_res_id (-1), invalid handle
    mock.clear();
    CHECK(obj_api.create_object(0u, pos, false, false, true) == 0u);
    CHECK(obj_api.create_object_no_offset(Object::kModelCraneBatchLod, pos, false, false, true, true, 0u, 0u, -1) == 0u);
    vise::NativeHandle empty{};
    CHECK(!obj_api.delete_object(empty));
    CHECK(mock.calls.empty());
    return true;
}

bool test_graphics_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Graphics gfx(&api);

    CHECK(gfx.animpostfx_play(Graphics::kPostFxNightVision));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == Graphics::kPostFxNightVision);

    CHECK(gfx.animpostfx_play("CamPushInNeutral"));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == Graphics::kPostFxCamPushInNeutral);

    CHECK(gfx.animpostfx_play_timed(Graphics::kPostFxPlayerImpactFall, 500));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH_TIMED);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == Graphics::kPostFxPlayerImpactFall);
    CHECK(mock.calls.back().args[1] == 500u);

    CHECK(gfx.animpostfx_stop(Graphics::kPostFxThermalVision));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::_STOP_ANIMPOSTFX_STACKHASH);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == Graphics::kPostFxThermalVision);

    CHECK(gfx.animpostfx_stop_all());
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::ANIMPOSTFX_STOP_ALL);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(gfx.animpostfx_is_playing(Graphics::kPostFxHudPauseMenu));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::_IS_ANIMPOSTFX_STACKHASH_PLAYING);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == Graphics::kPostFxHudPauseMenu);

    CHECK(gfx.animpostfx_force_finish(Graphics::kPostFxSwitchHudIn));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::_FORCE_FINISH_ANIMPOSTFX_STACKHASH);
    CHECK(mock.calls.back().arg_count == 1u);

    CHECK(gfx.set_timecycle_modifier(0x18DB9076u));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::_SET_TIMECYCLE_MODIFIER_BY_HASH);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0x18DB9076u);

    CHECK(gfx.set_timecycle_modifier_strength(0.85f));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::SET_TIMECYCLE_MODIFIER_STRENGTH);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(0.85f));

    CHECK(gfx.set_transition_timecycle_modifier("uw_tc_mod", 2.5f));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::SET_TRANSITION_TIMECYCLE_MODIFIER);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == joaat32("uw_tc_mod"));
    CHECK(mock.calls.back().args[1] == pack_f32(2.5f));

    CHECK(gfx.transition_out_of_timecycle_modifier(1.25f));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::SET_TRANSITION_OUT_OF_TIMECYCLE_MODIFIER);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(1.25f));

    CHECK(gfx.clear_timecycle_modifier());
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::CLEAR_TIMECYCLE_MODIFIER);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(gfx.set_nightvision(true));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::SET_NIGHTVISION);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 1u);

    CHECK(gfx.is_using_nightvision());
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::GET_USINGNIGHTVISION);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(gfx.set_thermal_vision(true));
    CHECK(mock.calls.back().hash == vise::natives::GRAPHICS::_SET_THERMAL_VISION_ACTIVE);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 1u);

    // Zero hashes rejected cleanly
    mock.clear();
    CHECK(!gfx.animpostfx_play(0u));
    CHECK(!gfx.animpostfx_stop(0u));
    CHECK(!gfx.set_timecycle_modifier(0u));
    CHECK(mock.calls.empty());
    return true;
}

bool test_ped_and_task_wrappers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Ped ped(&api, mock.ped_handle);

    // Real 6-zone body armour: PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART (5 cells)
    CHECK(ped.set_armour_zone(2, 75.0f, true));
    CHECK(mock.calls.back().hash == vise::natives::PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == pack_f32(75.0f));
    CHECK(mock.calls.back().args[3] == 2u);
    CHECK(mock.calls.back().args[4] == 1u);

    // Negative armour value clamps to 0.0f
    CHECK(ped.set_armour_zone(0, -15.0f, false));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));

    // PED::_SET_PED_ARMOUR_ZONE_HEALTH (4 cells)
    CHECK(ped.set_armour_zone_health(3, 50.0f));
    CHECK(mock.calls.back().hash == vise::natives::PED::_SET_PED_ARMOUR_ZONE_HEALTH);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == pack_f32(50.0f));
    CHECK(mock.calls.back().args[3] == 3u);

    // set_armour_all_zones writes all 6 zones (0..5) and NEVER invokes PED::SET_PED_ARMOUR
    mock.clear();
    CHECK(ped.set_armour_all_zones(100.0f));
    CHECK(mock.calls.size() == 6u);
    for (std::size_t z = 0u; z < 6u; ++z) {
        CHECK(mock.calls[z].hash == vise::natives::PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART);
        CHECK(mock.calls[z].hash != vise::natives::PED::SET_PED_ARMOUR);
        CHECK(mock.calls[z].arg_count == 5u);
        CHECK(mock.calls[z].args[0] == mock.ped_handle.lo);
        CHECK(mock.calls[z].args[1] == mock.ped_handle.hi);
        CHECK(mock.calls[z].args[2] == pack_f32(100.0f));
        CHECK(mock.calls[z].args[3] == static_cast<uint64_t>(z));
        CHECK(mock.calls[z].args[4] == 0u);
    }

    // PED::_GET_PED_TOTAL_ARMOUR (2 cells, float return)
    CHECK(approx(ped.get_total_armour(), 420.5f));
    CHECK(mock.calls.back().hash == vise::natives::PED::_GET_PED_TOTAL_ARMOUR);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);

    // Static overloads on Ped
    const NativeInvoker inv(&api);
    CHECK(Ped::set_armour_zone(inv, mock.ped_handle, 5, 40.0f));
    CHECK(mock.calls.back().hash == vise::natives::PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART);
    CHECK(mock.calls.back().args[3] == 5u);
    CHECK(Ped::set_armour_zone_health(inv, mock.ped_handle, 1, 25.0f));
    CHECK(mock.calls.back().hash == vise::natives::PED::_SET_PED_ARMOUR_ZONE_HEALTH);
    CHECK(Ped::set_armour_all_zones(inv, mock.ped_handle, 80.0f));
    CHECK(approx(Ped::get_total_armour(inv, mock.ped_handle), 420.5f));

    // Additional Ped helpers
    CHECK(ped.ped_max_health() == 250);
    CHECK(mock.calls.back().hash == vise::natives::PED::GET_PED_MAX_HEALTH);
    CHECK(mock.calls.back().arg_count == 2u);

    CHECK(ped.set_ped_max_health(300));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_MAX_HEALTH);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 300u);

    CHECK(ped.set_can_ragdoll(false));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CAN_RAGDOLL);
    CHECK(mock.calls.back().hash == 0xA95AB1D54ED7C88FULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 0u);

    CHECK(Ped::set_can_ragdoll(inv, mock.ped_handle, true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CAN_RAGDOLL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(ped.set_can_ragdoll_from_player_impact(false));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT);
    CHECK(mock.calls.back().hash == 0x16F545DA2066C11AULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 0u);

    CHECK(Ped::set_can_ragdoll_from_player_impact(inv, mock.ped_handle, true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 1u);

    // Wave 7: ePedScriptConfigFlags (0..1115) — exact 4-cell SET & 3-cell GET ABI
    CHECK(ped.set_config_flag(PedConfigFlag::kDisableExitThroughWindscreen, true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().hash == 0x40BE3B9CE6EC01B3ULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 6u);
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(Ped::set_config_flag(inv, mock.ped_handle, PedConfigFlag::kPreventAutoShuffleToDriversSeat, true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 51u);
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(ped.set_config_flag(PedConfigFlag::kDisableExplosionReactions, true));
    CHECK(mock.calls.back().args[2] == 59u);
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(ped.set_config_flag(PedConfigFlag::kDisablePlayerLockon, true));
    CHECK(mock.calls.back().args[2] == 724u);
    CHECK(mock.calls.back().args[3] == 1u);

    // Boundary flag IDs 0 and 1115 accepted
    CHECK(ped.set_config_flag(PedConfigFlag::kMinFlag, false));
    CHECK(mock.calls.back().args[2] == 0u);
    CHECK(ped.set_config_flag(PedConfigFlag::kMaxFlag, true));
    CHECK(mock.calls.back().args[2] == 1115u);

    // GET_PED_CONFIG_FLAG: exact 3-cell ABI (3rd GTA V arg removed!)
    mock.ped_config_flag_result = true;
    CHECK(ped.get_config_flag(PedConfigFlag::kInfiniteStamina));
    CHECK(mock.calls.back().hash == vise::natives::PED::GET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().hash == 0x376D4AEC811ACEE7ULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 540u);

    mock.ped_config_flag_result = false;
    CHECK(!Ped::get_config_flag(inv, mock.ped_handle, PedConfigFlag::kNoCriticalHits));
    CHECK(mock.calls.back().hash == vise::natives::PED::GET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 209u);
    mock.ped_config_flag_result = true;

    // Convenience wrappers: seatbelt, infinite stamina, no critical hits, never drown (inverted!)
    CHECK(ped.set_seatbelt(true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == static_cast<uint64_t>(PedConfigFlag::kDisableExitThroughWindscreen));
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(Ped::set_seatbelt(inv, mock.ped_handle, false));
    CHECK(mock.calls.back().args[2] == 6u);
    CHECK(mock.calls.back().args[3] == 0u);

    CHECK(ped.set_infinite_stamina(true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == static_cast<uint64_t>(PedConfigFlag::kInfiniteStamina));
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(Ped::set_infinite_stamina(inv, mock.ped_handle, false));
    CHECK(mock.calls.back().args[2] == 540u);
    CHECK(mock.calls.back().args[3] == 0u);

    CHECK(ped.set_no_critical_hits(true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == static_cast<uint64_t>(PedConfigFlag::kNoCriticalHits));
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(Ped::set_no_critical_hits(inv, mock.ped_handle, false));
    CHECK(mock.calls.back().args[2] == 209u);
    CHECK(mock.calls.back().args[3] == 0u);

    CHECK(ped.set_never_drown(true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == static_cast<uint64_t>(PedConfigFlag::kDrownsInWater));
    CHECK(mock.calls.back().args[3] == 0u); // Inverted: false = never drown

    CHECK(Ped::set_never_drown(inv, mock.ped_handle, false));
    CHECK(mock.calls.back().args[2] == 211u);
    CHECK(mock.calls.back().args[3] == 1u); // Restores default drowning

    // eCombatAttributes (0..162): exact 4-cell PED::SET_PED_COMBAT_ATTRIBUTES ABI
    CHECK(ped.set_combat_attribute(CombatAttribute::kUseInfiniteClips, true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES);
    CHECK(mock.calls.back().hash == 0xF86A1FE660886B8CULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 107u);
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(Ped::set_combat_attribute(inv, mock.ped_handle, CombatAttribute::kPerfectAccuracy, false));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 79u);
    CHECK(mock.calls.back().args[3] == 0u);

    // Boundary combat attributes 0 and 162 accepted
    CHECK(ped.set_combat_attribute(CombatAttribute::kMinAttribute, false));
    CHECK(mock.calls.back().args[2] == 0u);
    CHECK(ped.set_combat_attribute(CombatAttribute::kMaxAttribute, true));
    CHECK(mock.calls.back().args[2] == 162u);

    CHECK(ped.set_gravity(false));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_GRAVITY);
    CHECK(mock.calls.back().arg_count == 3u);

    // Invalid zone / flag / combat attribute / NaN / invalid handle guards
    mock.clear();
    CHECK(!ped.set_armour_zone(-1, 50.0f));
    CHECK(!ped.set_armour_zone(6, 50.0f));
    CHECK(!ped.set_armour_zone(0, std::numeric_limits<float>::quiet_NaN()));
    CHECK(!ped.set_armour_zone_health(6, 50.0f));
    CHECK(!ped.set_armour_all_zones(std::numeric_limits<float>::infinity()));
    CHECK(!ped.set_config_flag(-1, true));
    CHECK(!ped.set_config_flag(1116, true));
    CHECK(!ped.get_config_flag(-1));
    CHECK(!ped.get_config_flag(1116));
    CHECK(!ped.set_combat_attribute(-1, true));
    CHECK(!ped.set_combat_attribute(163, true));
    CHECK(!Ped(&api, {}).set_armour_all_zones(100.0f));
    CHECK(approx(Ped(&api, {}).get_total_armour(), 0.0f));
    CHECK(!Ped(&api, {}).set_config_flag(PedConfigFlag::kInfiniteStamina, true));
    CHECK(!Ped(&api, {}).get_config_flag(PedConfigFlag::kInfiniteStamina));
    CHECK(!Ped(&api, {}).set_combat_attribute(CombatAttribute::kUseInfiniteClips, true));
    CHECK(!Ped(&api, {}).set_can_ragdoll(false));
    CHECK(!Ped(&api, {}).set_can_ragdoll_from_player_impact(false));
    CHECK(!Ped(&api, {}).set_seatbelt(true));
    CHECK(!Ped(&api, {}).set_infinite_stamina(true));
    CHECK(!Ped(&api, {}).set_no_critical_hits(true));
    CHECK(!Ped(&api, {}).set_never_drown(true));
    CHECK(mock.calls.empty());

    // Task helpers: exact 4-cell CLEAR_PED_TASKS_IMMEDIATELY & 3-cell CLEAR_PED_TASKS
    const Task task(&api);
    CHECK(task.clear_ped_tasks_immediately(mock.ped_handle, true, false));
    CHECK(mock.calls.back().hash == vise::natives::TASK::CLEAR_PED_TASKS_IMMEDIATELY);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 1u);
    CHECK(mock.calls.back().args[3] == 0u);

    CHECK(Task::clear_ped_tasks_immediately(inv, mock.ped_handle, false, true));
    CHECK(mock.calls.back().hash == vise::natives::TASK::CLEAR_PED_TASKS_IMMEDIATELY);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 0u);
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(task.clear_ped_tasks(mock.ped_handle, true));
    CHECK(mock.calls.back().hash == vise::natives::TASK::CLEAR_PED_TASKS);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(task.warp_ped_into_vehicle(mock.ped_handle, mock.veh_handle, -2));
    CHECK(mock.calls.back().hash == vise::natives::TASK::TASK_WARP_PED_INTO_VEHICLE);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[4])) == -2);

    CHECK(task.leave_any_vehicle(mock.ped_handle, 100, 16));
    CHECK(mock.calls.back().hash == vise::natives::TASK::TASK_LEAVE_ANY_VEHICLE);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 100u);
    CHECK(mock.calls.back().args[3] == 16u);

    // Invalid ped handle rejected cleanly
    mock.clear();
    CHECK(!task.clear_ped_tasks_immediately({}));
    CHECK(!task.clear_ped_tasks({}));
    CHECK(!task.warp_ped_into_vehicle({}, mock.veh_handle));
    CHECK(!task.leave_any_vehicle({}));
    CHECK(mock.calls.empty());
    return true;
}

bool test_map_and_streaming_wrappers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Map map(&api);
    const Streaming streaming(&api);

    // --- Map / Waypoint / Minimap ABI verification ---
    CHECK(map.is_waypoint_active());
    CHECK(mock.calls.back().hash == vise::natives::MAP::IS_WAYPOINT_ACTIVE);
    CHECK(mock.calls.back().hash == 0x3954A11BDFD4E440ULL);
    CHECK(mock.calls.back().arg_count == 0u);

    const auto wp = map.get_waypoint_coords();
    CHECK(wp.has_value() && approx(wp->x, -3066.5f) && approx(wp->y, -3686.25f) && approx(wp->z, 2.25f));
    CHECK(mock.calls.back().hash == vise::natives::MAP::_GET_WAYPOINT_COORDS);
    CHECK(mock.calls.back().hash == 0x3C0878C4D64CF2F8ULL);
    CHECK(mock.calls.back().arg_count == 0u);

    mock.waypoint_active = false;
    CHECK(!map.get_waypoint_coords().has_value());
    mock.waypoint_active = true;

    // CRITICAL ABI: HUD::_SET_NEW_WAYPOINT_AT_COORD (0x43D5F41AED047FF0) MUST push
    // 3 UNPACKED f32 cells (+0x00 x, +0x08 y, +0x10 z) + i32 (+0x18) — NEVER packed Vec3!
    CHECK(map.set_new_waypoint_at_coord(-1102.25f, 789.5f, 5.75f, 1));
    CHECK(mock.calls.back().hash == vise::natives::HUD::_SET_NEW_WAYPOINT_AT_COORD);
    CHECK(mock.calls.back().hash == 0x43D5F41AED047FF0ULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == pack_f32(-1102.25f));
    CHECK(mock.calls.back().args[1] == pack_f32(789.5f));
    CHECK(mock.calls.back().args[2] == pack_f32(5.75f));
    CHECK(mock.calls.back().args[3] == 1u);

    // Vec3 overload MUST also unpack into 4 separate cells
    CHECK(map.set_new_waypoint_at_coord(vise::Vec3{10.5f, -20.25f, 3.5f}));
    CHECK(mock.calls.back().hash == vise::natives::HUD::_SET_NEW_WAYPOINT_AT_COORD);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == pack_f32(10.5f));
    CHECK(mock.calls.back().args[1] == pack_f32(-20.25f));
    CHECK(mock.calls.back().args[2] == pack_f32(3.5f));
    CHECK(mock.calls.back().args[3] == 0u);

    CHECK(map.set_waypoint_off());
    CHECK(mock.calls.back().hash == vise::natives::MAP::SET_WAYPOINT_OFF);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(map.clear_gps_player_waypoint());
    CHECK(mock.calls.back().hash == vise::natives::MAP::CLEAR_GPS_PLAYER_WAYPOINT);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(map.set_show_minimap_override(false));
    CHECK(mock.calls.back().hash == vise::natives::MAP::_SET_SHOW_MINIMAP_OVERRIDE);
    CHECK(mock.calls.back().hash == 0xA1EA197B49682366ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0u);

    CHECK(map.set_show_minimap_override(true));
    CHECK(mock.calls.back().args[0] == 1u);

    // Non-finite waypoint coords rejected cleanly
    mock.clear();
    CHECK(!map.set_new_waypoint_at_coord(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f));
    CHECK(mock.calls.empty());

    // --- Streaming Load-Scene / Focus / PlayerSwitch ABI verification ---
    const vise::Vec3 dest{-2275.5f, -5708.25f, 4.5f};
    const vise::Vec3 vel{1.0f, -2.0f, 0.5f};
    const uint64_t expected_dest_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(dest.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(dest.y)) << 32u);
    const uint64_t expected_dest_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(dest.z));
    const uint64_t expected_vel_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(vel.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(vel.y)) << 32u);
    const uint64_t expected_vel_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(vel.z));

    // Exact 4-cell layout for STREAMING::LOAD_SCENE_START_SPHERE (0x40D0E830AEC0755A)
    CHECK(streaming.load_scene_start_sphere(dest, 60.0f, 0));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::LOAD_SCENE_START_SPHERE);
    CHECK(mock.calls.back().hash == 0x40D0E830AEC0755AULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == expected_dest_xy);
    CHECK(mock.calls.back().args[1] == expected_dest_z);
    CHECK(mock.calls.back().args[2] == pack_f32(60.0f));
    CHECK(mock.calls.back().args[3] == 0u);

    CHECK(streaming.is_load_scene_active());
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::IS_LOAD_SCENE_ACTIVE);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(streaming.is_load_scene_loaded());
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::IS_LOAD_SCENE_LOADED);
    CHECK(mock.calls.back().hash == 0xA3F8F868F6F608E4ULL);
    CHECK(mock.calls.back().arg_count == 0u);

    // MUST invoke STREAMING::LOAD_SCENE_STOP (0x63C1863CA574FEE6) — NEVER NEW_LOAD_SCENE_STOP!
    CHECK(streaming.load_scene_stop());
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::LOAD_SCENE_STOP);
    CHECK(mock.calls.back().hash == 0x63C1863CA574FEE6ULL);
    CHECK(mock.calls.back().hash != vise::natives::STREAMING::NEW_LOAD_SCENE_STOP);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(!streaming.is_player_switch_in_progress());
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS);
    CHECK(mock.calls.back().hash == 0xAD6886E212DF34E0ULL);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(streaming.request_collision_at_coord(dest));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::REQUEST_COLLISION_AT_COORD);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == expected_dest_xy);
    CHECK(mock.calls.back().args[1] == expected_dest_z);

    CHECK(streaming.set_focus_pos_and_vel(dest, vel));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::SET_FOCUS_POS_AND_VEL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == expected_dest_xy);
    CHECK(mock.calls.back().args[1] == expected_dest_z);
    CHECK(mock.calls.back().args[2] == expected_vel_xy);
    CHECK(mock.calls.back().args[3] == expected_vel_z);

    CHECK(streaming.set_focus_entity(mock.ped_handle));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::SET_FOCUS_ENTITY);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);

    CHECK(streaming.is_focus_set());
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::_IS_FOCUS_SET);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(streaming.clear_focus());
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::CLEAR_FOCUS);
    CHECK(mock.calls.back().arg_count == 0u);

    // 64-bit MM3-64 model streaming helpers on Streaming
    CHECK(streaming.is_model_valid("banshee"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::IS_MODEL_VALID);
    CHECK(mock.calls.back().args[0] == model_hash64("banshee"));

    CHECK(streaming.request_model("banshee"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::REQUEST_MODEL);
    CHECK(mock.calls.back().args[0] == model_hash64("banshee"));

    CHECK(streaming.has_model_loaded("banshee"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::HAS_MODEL_LOADED);

    CHECK(streaming.release_model("banshee"));
    CHECK(mock.calls.back().hash == vise::natives::STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED);

    // Safety guards: invalid radius / NaN / invalid entity
    mock.clear();
    CHECK(!streaming.load_scene_start_sphere(dest, 0.0f));
    CHECK(!streaming.load_scene_start_sphere(dest, -5.0f));
    CHECK(!streaming.load_scene_start_sphere({std::numeric_limits<float>::infinity(), 0.0f, 0.0f}, 60.0f));
    CHECK(!streaming.set_focus_entity({}));
    CHECK(mock.calls.empty());
    return true;
}

bool test_inventory_wrapper()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Inventory inv(&api);

    // Resolve protagonist inventory ID from ped (0xC0000003) and by char index (0xC0000002)
    const int32_t jason_id = inv.get_inventory_id_from_ped(mock.ped_handle);
    CHECK(static_cast<uint32_t>(jason_id) == 0xC0000003u);
    CHECK(mock.calls.back().hash == vise::natives::INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED);
    CHECK(mock.calls.back().hash == 0x5C09919CEC2DCB5DULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);

    const int32_t lucia_id = inv.get_character_inventory_id(0);
    CHECK(static_cast<uint32_t>(lucia_id) == 0xC0000002u);
    CHECK(mock.calls.back().hash == vise::natives::INVENTORY::_INVENTORY_GET_CHARACTER_INVENTORY_ID);
    CHECK(mock.calls.back().hash == 0x1D700EA3D8997483ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0u);

    // Exact 3-cell layout & 64-bit int64_t return for _INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET
    CHECK(inv.get_wallet_cash(jason_id) == 25000LL);
    CHECK(mock.calls.back().hash == vise::natives::INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET);
    CHECK(mock.calls.back().hash == 0xF130826A5222E183ULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(static_cast<uint32_t>(mock.calls.back().args[0]) == 0xC0000003u);
    CHECK(mock.calls.back().args[1] == Inventory::kCurrencyCash);
    CHECK(mock.calls.back().args[2] == Inventory::kPathsetWallet);

    // Full 64-bit balance (> UINT32_MAX) for bank pathset
    CHECK(inv.get_bank_cash(jason_id) == 5000000000LL);
    CHECK(mock.calls.back().args[1] == Inventory::kCurrencyCash);
    CHECK(mock.calls.back().args[2] == Inventory::kPathsetBank);

    CHECK(inv.get_stash_cash(lucia_id) == 750000LL);
    CHECK(static_cast<uint32_t>(mock.calls.back().args[0]) == 0xC0000002u);
    CHECK(mock.calls.back().args[1] == Inventory::kCurrencyCash);
    CHECK(mock.calls.back().args[2] == Inventory::kPathsetStash);

    // Static overload with custom pathset
    CHECK(Inventory::get_item_quantity_in_pathset(NativeInvoker(&api), jason_id,
                                                  Inventory::kCurrencyCash, 0x3CC9BCDCu) == 42LL);
    CHECK(mock.calls.back().hash == vise::natives::INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 0x3CC9BCDCu);

    // Delegated carry limit helpers on Inventory
    CHECK(inv.set_longarm_carry_limit(jason_id, 100));
    CHECK(mock.calls.back().hash == vise::natives::INVENTORY::_SET_LONGARM_CARRY_LIMIT);
    CHECK(mock.calls.back().args[1] == 50u);

    CHECK(inv.reset_longarm_carry_limit(jason_id));
    CHECK(mock.calls.back().hash == vise::natives::INVENTORY::_RESET_LONGARM_CARRY_LIMIT);

    // Safety guards: invalid ped / invalid inv_id (0 or -1) / zero item or pathset hash
    mock.clear();
    CHECK(inv.get_inventory_id_from_ped({}) == -1);
    CHECK(inv.get_item_quantity_in_pathset(0, Inventory::kCurrencyCash, Inventory::kPathsetWallet) == 0LL);
    CHECK(inv.get_item_quantity_in_pathset(-1, Inventory::kCurrencyCash, Inventory::kPathsetWallet) == 0LL);
    CHECK(inv.get_item_quantity_in_pathset(jason_id, 0u, Inventory::kPathsetWallet) == 0LL);
    CHECK(inv.get_item_quantity_in_pathset(jason_id, Inventory::kCurrencyCash, 0u) == 0LL);
    CHECK(mock.calls.empty());
    return true;
}

bool test_clock_weather_and_water_wrappers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const Clock clock(&api);
    const World world(&api);
    const Water water(&api);

    // --- Clock wrapper: 4-cell SET_CLOCK_TIME (+0x18 BOOL) & _IS_NIGHT_TIME ---
    const auto ct = clock.time();
    CHECK(ct.hours == 18 && ct.minutes == 30 && ct.seconds == 45);
    CHECK(clock.set_time(21, 45, 10));
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::SET_CLOCK_TIME);
    CHECK(mock.calls.back().hash == 0x04D21127C5AD3A60ULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == 21u);
    CHECK(mock.calls.back().args[1] == 45u);
    CHECK(mock.calls.back().args[2] == 10u);
    CHECK(mock.calls.back().args[3] == 0u); // skip_time_event defaults to false

    CHECK(clock.set_clock_time(6, 0, 0, true));
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::SET_CLOCK_TIME);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[3] == 1u);

    CHECK(clock.is_night_time());
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::_IS_NIGHT_TIME);
    CHECK(mock.calls.back().hash == 0xB7F7404E9EBEE732ULL);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(world.is_night_time());
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::_IS_NIGHT_TIME);

    CHECK(clock.ms_per_game_minute() == 5000);
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::GET_MILLISECONDS_PER_GAME_MINUTE);
    CHECK(clock.set_ms_per_game_minute(2000u));
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::_SET_MILLISECONDS_PER_GAME_MINUTE);
    CHECK(mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 2000u);
    CHECK(clock.reset_ms_per_game_minute());
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::_RESET_MILLISECONDS_PER_GAME_MINUTE);
    CHECK(clock.advance_to(8, 15, 0));
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::ADVANCE_CLOCK_TIME_TO);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(clock.add_time(1, 30, 0));
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::ADD_TO_CLOCK_TIME);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(clock.pause(true));
    CHECK(mock.calls.back().hash == vise::natives::CLOCK::PAUSE_CLOCK);
    CHECK(clock.is_paused());
    CHECK(approx(clock.sky_time_of_day(), 0.85f));
    CHECK(approx(clock.sunrise_time(), 6.25f));
    CHECK(approx(clock.sunset_time(), 19.5f));

    // --- World weather: 4-cell SET_CURR_WEATHER_STATE, 7-cell SET_WEATHER_TYPE, wetness & wind ---
    CHECK(world.set_curr_weather_state(World::kWeatherRain, World::kWeatherThunder, 0.75f, true));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_CURR_WEATHER_STATE);
    CHECK(mock.calls.back().hash == 0x5E2192A205C1C357ULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == World::kWeatherRain);
    CHECK(mock.calls.back().args[1] == World::kWeatherThunder);
    CHECK(mock.calls.back().args[2] == pack_f32(0.75f));
    CHECK(mock.calls.back().args[3] == 1u);

    // Blend clamped to [0.0f, 1.0f]; non-finite rejected
    CHECK(world.set_curr_weather_state(World::kWeatherSun, World::kWeatherFog, 2.5f, false));
    CHECK(mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(mock.calls.back().args[3] == 0u);
    CHECK(world.set_curr_weather_state(World::kWeatherSun, World::kWeatherFog, -0.5f, false));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));

    CHECK(world.set_weather_type(World::kWeatherHail, false, true, true, 12.5f, false, true));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_WEATHER_TYPE);
    CHECK(mock.calls.back().hash == 0x01F6A4A5A6E8B0E5ULL);
    CHECK(mock.calls.back().arg_count == 7u);
    CHECK(mock.calls.back().args[0] == World::kWeatherHail);
    CHECK(mock.calls.back().args[1] == 0u);
    CHECK(mock.calls.back().args[2] == 1u);
    CHECK(mock.calls.back().args[3] == 1u);
    CHECK(mock.calls.back().args[4] == pack_f32(12.5f));
    CHECK(mock.calls.back().args[5] == 0u);
    CHECK(mock.calls.back().args[6] == 1u);

    CHECK(world.set_weather_type("THUNDER"));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_WEATHER_TYPE);
    CHECK(mock.calls.back().arg_count == 7u);
    CHECK(mock.calls.back().args[0] == World::kWeatherThunder);

    CHECK(world.clear_override_weather());
    CHECK(mock.calls.back().hash == vise::natives::MISC::CLEAR_OVERRIDE_WEATHER);
    CHECK(world.clear_weather_persist());
    CHECK(mock.calls.back().hash == vise::natives::MISC::CLEAR_WEATHER_TYPE_PERSIST);
    CHECK(world.set_weather_frozen(true));
    CHECK(mock.calls.back().hash == vise::natives::MISC::_SET_WEATHER_TYPE_FROZEN);
    CHECK(world.is_weather_frozen());
    CHECK(mock.calls.back().hash == vise::natives::MISC::_GET_WEATHER_TYPE_FROZEN);

    // Surface wetness override uses misnamed MISC::SET_WIND_DIRECTION (0xA0A82DD5D52BBF6E)
    CHECK(world.set_surface_wetness_override(0.8f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_WIND_DIRECTION);
    CHECK(mock.calls.back().hash == 0xA0A82DD5D52BBF6EULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(0.8f));

    CHECK(world.clear_surface_wetness_override());
    CHECK(mock.calls.back().hash == vise::natives::MISC::_CLEAR_WIND_DIRECTION);
    CHECK(mock.calls.back().hash == 0xA117AF47CF2C2E11ULL);
    CHECK(mock.calls.back().arg_count == 0u);

    CHECK(world.set_puddle_level_override(0.6f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::_SET_PUDDLE_LEVEL_OVERRIDE);
    CHECK(mock.calls.back().args[0] == pack_f32(0.6f));
    CHECK(world.clear_puddle_level_override());
    CHECK(mock.calls.back().hash == vise::natives::MISC::_CLEAR_PUDDLE_LEVEL_OVERRIDE);
    CHECK(world.remove_wetness());
    CHECK(mock.calls.back().hash == vise::natives::MISC::_REMOVE_WETNESS);

    // Wind speed minimum floor (+ negative clears override)
    CHECK(world.set_wind_speed(18.5f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_WIND_SPEED);
    CHECK(mock.calls.back().args[0] == pack_f32(18.5f));
    CHECK(world.set_wind_speed(-1.0f));
    CHECK(mock.calls.back().args[0] == pack_f32(-1.0f));
    CHECK(approx(world.wind_speed(), 14.5f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::GET_WIND_SPEED);

    // --- Water wrapper: Beaufort [-1..12], global flood offset, calmed scaler > 0, packed Vec3 probes ---
    CHECK(water.override_ocean_beaufort_scale(12, true));
    CHECK(mock.calls.back().hash == vise::natives::WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE);
    CHECK(mock.calls.back().hash == 0x077EC09603F21411ULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[0])) == 12);
    CHECK(mock.calls.back().args[1] == 1u);

    // Clamping Beaufort out-of-range values to [-1..12]
    CHECK(water.override_ocean_beaufort_scale(99, false));
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[0])) == 12);
    CHECK(mock.calls.back().args[1] == 0u);

    CHECK(water.override_ocean_beaufort_scale(-50, true));
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[0])) == -1);
    CHECK(mock.calls.back().args[1] == 1u);

    CHECK(water.clear_ocean_beaufort_override());
    CHECK(mock.calls.back().hash == vise::natives::WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[0])) == -1);
    CHECK(mock.calls.back().args[1] == 0u);

    CHECK(Water::override_ocean_beaufort_scale(NativeInvoker(&api), 6, true));
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(mock.calls.back().args[0])) == 6);

    // Global flood / drain offset
    CHECK(water.set_global_water_height_offset(25.5f));
    CHECK(mock.calls.back().hash == vise::natives::WATER::_SET_GLOBAL_WATER_HEIGHT_OFFSET);
    CHECK(mock.calls.back().hash == 0x0E6AB09603F21411ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(25.5f));

    CHECK(water.reset_global_water_height_offset());
    CHECK(mock.calls.back().args[0] == pack_f32(0.0f));

    // Calmed wave height scaler (> 0.0f strictly required)
    CHECK(water.set_calmed_wave_height_scaler(2.5f));
    CHECK(mock.calls.back().hash == vise::natives::WATER::SET_CALMED_WAVE_HEIGHT_SCALER);
    CHECK(mock.calls.back().hash == 0x72311B09CC69CACFULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(2.5f));

    CHECK(water.reset_calmed_wave_height_scaler());
    CHECK(mock.calls.back().args[0] == pack_f32(1.0f));

    // Packed 16-byte Vec3 (2 cells) + f32* (1 cell) = 3 cells total for GET_WATER_HEIGHT*
    const vise::Vec3 probe{12.5f, -34.25f, 5.0f};
    const uint64_t expected_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(probe.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(probe.y)) << 32u);
    const uint64_t expected_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(probe.z));

    const auto wh = water.get_water_height(probe);
    CHECK(wh.has_value() && approx(*wh, 2.75f));
    CHECK(mock.calls.back().hash == vise::natives::WATER::GET_WATER_HEIGHT);
    CHECK(mock.calls.back().hash == 0xD77EC09603574DC0ULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == expected_xy);
    CHECK(mock.calls.back().args[1] == expected_z);
    CHECK(mock.calls.back().args[2] != 0u);

    const auto wh_calm = water.get_water_height_no_waves(probe);
    CHECK(wh_calm.has_value() && approx(*wh_calm, 1.5f));
    CHECK(mock.calls.back().hash == vise::natives::WATER::GET_WATER_HEIGHT_NO_WAVES);
    CHECK(mock.calls.back().hash == 0x5D9D3FC0230C96F5ULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == expected_xy);
    CHECK(mock.calls.back().args[1] == expected_z);
    CHECK(mock.calls.back().args[2] != 0u);

    mock.water_probe_ok = false;
    CHECK(!water.get_water_height(probe).has_value());
    CHECK(!water.get_water_height_no_waves(probe).has_value());
    mock.water_probe_ok = true;

    CHECK(water.reset_water_grid_centre());
    CHECK(mock.calls.back().hash == vise::natives::WATER::_RESET_WATER_GRID_CENTRE);
    CHECK(water.clear_water_effect_areas());
    CHECK(mock.calls.back().hash == vise::natives::WATER::_CLEAR_WATER_EFFECT_AREAS);

    // Safety guards: non-finite / out-of-domain inputs rejected cleanly with zero native calls
    mock.clear();
    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const float inf_f = std::numeric_limits<float>::infinity();
    CHECK(!world.set_curr_weather_state(World::kWeatherRain, World::kWeatherThunder, nan_f, true));
    CHECK(!world.set_weather_type(World::kWeatherRain, true, true, true, -1.0f));
    CHECK(!world.set_weather_type(World::kWeatherRain, true, true, true, nan_f));
    CHECK(!world.set_surface_wetness_override(nan_f));
    CHECK(!world.set_puddle_level_override(inf_f));
    CHECK(!world.set_wind_speed(nan_f));
    CHECK(!water.set_global_water_height_offset(nan_f));
    CHECK(!water.set_global_water_height_offset(inf_f));
    CHECK(!water.set_calmed_wave_height_scaler(0.0f));
    CHECK(!water.set_calmed_wave_height_scaler(-0.5f));
    CHECK(!water.set_calmed_wave_height_scaler(nan_f));
    CHECK(!water.get_water_height({nan_f, 0.0f, 0.0f}).has_value());
    CHECK(!water.get_water_height_no_waves({0.0f, inf_f, 0.0f}).has_value());
    CHECK(mock.calls.empty());
    return true;
}

bool test_population_and_ped_groups_wrappers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const NativeInvoker inv(&api);
    const Population pop(&api);
    const Ped ped(&api, mock.ped_handle);

    // --- Population: persistent caps, per-frame traffic & ped density, Ghost Town, Chaos, Clear Area ---
    CHECK(pop.set_vehicle_density_cap(3.0f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP);
    CHECK(mock.calls.back().hash == 0x5500241FDEFFE663ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(3.0f));

    CHECK(Population::set_vehicle_density_cap(inv, 1.0f));
    CHECK(mock.calls.back().args[0] == pack_f32(1.0f));

    CHECK(pop.set_vehicle_density_this_frame(2.5f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls.back().hash == 0x03D84ECC9F9C8B14ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(2.5f));

    CHECK(pop.set_random_vehicle_density_this_frame(1.75f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls.back().hash == 0x6F1E15F3E06E2BBBULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(1.75f));

    CHECK(pop.set_parked_vehicle_density_this_frame(0.5f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls.back().hash == 0xC729E2B501205689ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(0.5f));

    CHECK(pop.set_vehicle_density_on_roads_this_frame(3.0f));
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_ON_ROADS_THIS_FRAME);
    CHECK(mock.calls.back().hash == 0x48E24B3273B0167DULL);
    CHECK(mock.calls.back().args[0] == pack_f32(3.0f));

    // PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME is unclamped (both 0.0f and 3.0f pass directly)
    CHECK(pop.set_ped_density_this_frame(3.0f));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls.back().hash == 0x20E10293D13ADD21ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(3.0f));

    // PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME is vminss reduction-only -> clamped [0..1]
    CHECK(pop.set_scenario_ped_density_this_frame(3.5f));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls.back().hash == 0x5E3FC76785AA9EBCULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == pack_f32(1.0f));

    CHECK(pop.set_scenario_ped_density_this_frame(-0.25f));
    CHECK(mock.calls.back().args[0] == pack_f32(0.0f));

    CHECK(pop.set_scenario_ped_density_this_frame(0.4f));
    CHECK(mock.calls.back().args[0] == pack_f32(0.4f));

    CHECK(pop.set_wandering_ped_density_this_frame(2.0f));
    CHECK(mock.calls.back().hash == vise::natives::PED::_SET_WANDERING_PED_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls.back().args[0] == pack_f32(1.0f));

    // Ghost Town Mode (0x traffic + 0x peds)
    mock.clear();
    CHECK(pop.apply_ghost_town_this_frame());
    CHECK(mock.calls.size() == 5u);
    CHECK(mock.calls[0].hash == vise::natives::VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls[0].args[0] == pack_f32(0.0f));
    CHECK(mock.calls[1].hash == vise::natives::VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_ON_ROADS_THIS_FRAME);
    CHECK(mock.calls[1].args[0] == pack_f32(0.0f));
    CHECK(mock.calls[2].hash == vise::natives::PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls[2].args[0] == pack_f32(0.0f));
    CHECK(mock.calls[3].hash == vise::natives::PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls[3].args[0] == pack_f32(0.0f));
    CHECK(mock.calls[4].hash == vise::natives::PED::_SET_WANDERING_PED_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls[4].args[0] == pack_f32(0.0f));

    // Chaos Traffic (default 3.0x): MUST raise persistent cap via _SET_VEHICLE_DENSITY_MULTIPLIER_CAP!
    mock.clear();
    CHECK(pop.apply_chaos_traffic_this_frame());
    CHECK(mock.calls.size() == 4u);
    CHECK(mock.calls[0].hash == vise::natives::VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP);
    CHECK(mock.calls[0].args[0] == pack_f32(3.0f));
    CHECK(mock.calls[1].hash == vise::natives::VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls[1].args[0] == pack_f32(3.0f));
    CHECK(mock.calls[2].hash == vise::natives::VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_ON_ROADS_THIS_FRAME);
    CHECK(mock.calls[2].args[0] == pack_f32(3.0f));
    CHECK(mock.calls[3].hash == vise::natives::PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME);
    CHECK(mock.calls[3].args[0] == pack_f32(3.0f));

    CHECK(Population::apply_chaos_traffic_this_frame(inv, 4.5f));
    CHECK(mock.calls[mock.calls.size() - 4u].args[0] == pack_f32(4.5f));

    // One-shot population sweeps & fills
    CHECK(pop.clear_ambient_vehicle_population());
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::_CLEAR_AMBIENT_VEHICLE_POPULATION);
    CHECK(mock.calls.back().arg_count == 0u);
    CHECK(pop.clear_all_ped_population(true, false, true));
    CHECK(mock.calls.back().hash == vise::natives::PED::_CLEAR_ALL_PED_POPULATION);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == 1u && mock.calls.back().args[1] == 0u && mock.calls.back().args[2] == 1u);
    CHECK(pop.instantly_fill_vehicle_population());
    CHECK(mock.calls.back().hash == vise::natives::VEHICLE::INSTANTLY_FILL_VEHICLE_POPULATION);
    CHECK(pop.instantly_fill_ped_population());
    CHECK(mock.calls.back().hash == vise::natives::PED::INSTANTLY_FILL_PED_POPULATION);

    // Exact 4-cell MISC::CLEAR_AREA (0x15882A4EC477D569)
    const vise::Vec3 area_pos{-1050.5f, -2400.25f, 14.0f};
    const uint64_t area_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(area_pos.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(area_pos.y)) << 32u);
    const uint64_t area_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(area_pos.z));
    CHECK(pop.clear_area(area_pos, 100.0f, 0x0000000100000007ULL));
    CHECK(mock.calls.back().hash == vise::natives::MISC::CLEAR_AREA);
    CHECK(mock.calls.back().hash == 0x15882A4EC477D569ULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == area_xy);
    CHECK(mock.calls.back().args[1] == area_z);
    CHECK(mock.calls.back().args[2] == pack_f32(100.0f));
    CHECK(mock.calls.back().args[3] == 0x0000000100000007ULL);

    CHECK(Population::clear_area(inv, area_pos, 50.0f));
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[3] == 0u);

    // --- Ped: PCF_NeverLeavesGroup, 16B PedGroup, 5-cell Leader, Member, u32 RelGroups, 16B Delete ---
    CHECK(ped.set_never_leaves_group(true));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_CONFIG_FLAG);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == 222u);
    CHECK(mock.calls.back().args[3] == 1u);

    // PED::GET_PED_GROUP_INDEX (16B PedGroup scrGuid — NEVER PLAYER::GET_PLAYER_GROUP!)
    const auto grp = ped.get_ped_group_index(mock.ped_handle);
    CHECK(handles_equal(grp, mock.ped_group_handle));
    CHECK(mock.calls.back().hash == vise::natives::PED::GET_PED_GROUP_INDEX);
    CHECK(mock.calls.back().hash == 0x4B18598A0E9D1ECCULL);
    CHECK(mock.calls.back().hash != vise::natives::PLAYER::GET_PLAYER_GROUP);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);

    CHECK(handles_equal(Ped::get_ped_group_index(inv, mock.ped_handle), mock.ped_group_handle));

    // Exact 5-cell PED::SET_PED_AS_GROUP_LEADER (+0x20 BOOL bForceReplaceLeader)
    CHECK(ped.set_as_group_leader(mock.ped_handle, grp));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_AS_GROUP_LEADER);
    CHECK(mock.calls.back().hash == 0xAB9A0431D587E69FULL);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == mock.ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.ped_handle.hi);
    CHECK(mock.calls.back().args[2] == grp.lo);
    CHECK(mock.calls.back().args[3] == grp.hi);
    CHECK(mock.calls.back().args[4] == 1u); // force_replace defaults to true

    CHECK(Ped::set_as_group_leader(inv, mock.ped_handle, grp, false));
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[4] == 0u);

    // Exact 4-cell PED::SET_PED_AS_GROUP_MEMBER
    CHECK(ped.set_as_group_member(mock.partner_ped_handle, grp));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_PED_AS_GROUP_MEMBER);
    CHECK(mock.calls.back().hash == 0x9A24CE4A60CB7F01ULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == mock.partner_ped_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.partner_ped_handle.hi);
    CHECK(mock.calls.back().args[2] == grp.lo);
    CHECK(mock.calls.back().args[3] == grp.hi);

    // Exact 2-cell PED::ADD_RELATIONSHIP_GROUP (u32 JOAAT32 + u32* outHash)
    uint32_t out_rel_hash = 0u;
    const uint32_t custom_rel = joaat32("VISE_BODYGUARDS");
    CHECK(ped.add_relationship_group(custom_rel, &out_rel_hash));
    CHECK(out_rel_hash == custom_rel);
    CHECK(mock.calls.back().hash == vise::natives::PED::ADD_RELATIONSHIP_GROUP);
    CHECK(mock.calls.back().hash == 0xD6A6DBC9C781CF9AULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == custom_rel);
    CHECK(mock.calls.back().args[1] == static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(&out_rel_hash)));

    CHECK(ped.add_relationship_group("VISE_ALLY_SQUAD"));
    CHECK(mock.calls.back().args[0] == joaat32("VISE_ALLY_SQUAD"));
    CHECK(mock.calls.back().args[1] != 0u);

    // Exact 3-cell PED::SET_RELATIONSHIP_BETWEEN_GROUPS (AcquaintanceType 0..5)
    CHECK(ped.set_relationship_between_groups(AcquaintanceType::Respect, custom_rel, Ped::kRelPlayer));
    CHECK(mock.calls.back().hash == vise::natives::PED::SET_RELATIONSHIP_BETWEEN_GROUPS);
    CHECK(mock.calls.back().hash == 0xC8A5C85240DA1476ULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == 1u); // Respect = 1 (NOT 0!)
    CHECK(mock.calls.back().args[1] == custom_rel);
    CHECK(mock.calls.back().args[2] == Ped::kRelPlayer);

    CHECK(Ped::set_relationship_between_groups(inv, AcquaintanceType::None, Ped::kRelCop, Ped::kRelLaw));
    CHECK(mock.calls.back().args[0] == 0u); // None = 0 resets relationship
    CHECK(mock.calls.back().args[1] == Ped::kRelCop);
    CHECK(mock.calls.back().args[2] == Ped::kRelLaw);

    // 16-byte aligned PED::DELETE_PED zeroing (direct & with mission-entity ownership claim)
    vise::NativeHandle to_delete = mock.partner_ped_handle;
    CHECK(ped.delete_ped(to_delete));
    CHECK(!to_delete.valid());
    CHECK(to_delete.lo == 0u && to_delete.hi == 0u);
    CHECK(mock.calls.back().hash == vise::natives::PED::DELETE_PED);
    CHECK(mock.calls.back().hash == 0x066C9A3A33F10EBFULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK((mock.calls.back().args[0] % 16u) == 0u);

    mock.clear();
    vise::NativeHandle ambient_ped = mock.seat_ped_handle;
    CHECK(Ped::delete_ped(inv, ambient_ped, true));
    CHECK(!ambient_ped.valid());
    CHECK(mock.calls.size() == 2u);
    CHECK(mock.calls[0].hash == vise::natives::ENTITY::SET_ENTITY_AS_MISSION_ENTITY);
    CHECK(mock.calls[0].arg_count == 4u);
    CHECK(mock.calls[0].args[2] == 1u && mock.calls[0].args[3] == 1u);
    CHECK(mock.calls[1].hash == vise::natives::PED::DELETE_PED);
    CHECK((mock.calls[1].args[0] % 16u) == 0u);

    // Safety guards: invalid inputs rejected with zero native calls
    mock.clear();
    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const float inf_f = std::numeric_limits<float>::infinity();
    CHECK(!pop.set_vehicle_density_cap(-1.0f));
    CHECK(!pop.set_vehicle_density_cap(nan_f));
    CHECK(!pop.set_vehicle_density_this_frame(-0.1f));
    CHECK(!pop.set_random_vehicle_density_this_frame(inf_f));
    CHECK(!pop.set_parked_vehicle_density_this_frame(-2.0f));
    CHECK(!pop.set_ped_density_this_frame(-0.5f));
    CHECK(!pop.set_scenario_ped_density_this_frame(nan_f));
    CHECK(!pop.apply_chaos_traffic_this_frame(-1.0f));
    CHECK(!pop.apply_chaos_traffic_this_frame(nan_f));
    CHECK(!pop.clear_area({nan_f, 0.0f, 0.0f}, 100.0f));
    CHECK(!pop.clear_area(area_pos, 0.0f));
    CHECK(!pop.clear_area(area_pos, -10.0f));
    CHECK(!ped.get_ped_group_index({}).valid());
    CHECK(!ped.set_as_group_leader({}, grp));
    CHECK(!ped.set_as_group_leader(mock.ped_handle, {}));
    CHECK(!ped.set_as_group_member({}, grp));
    CHECK(!ped.set_as_group_member(mock.ped_handle, {}));
    CHECK(!ped.add_relationship_group(0u));
    CHECK(!ped.set_relationship_between_groups(AcquaintanceType::Hate, 0u, Ped::kRelPlayer));
    CHECK(!ped.set_relationship_between_groups(AcquaintanceType::Hate, Ped::kRelNoRelationship, Ped::kRelPlayer));
    CHECK(!ped.set_relationship_between_groups(static_cast<AcquaintanceType>(6), Ped::kRelCop, Ped::kRelPlayer));
    vise::NativeHandle empty_ped{};
    CHECK(!ped.delete_ped(empty_ped));
    CHECK(mock.calls.empty());
    return true;
}

bool test_pathfind_and_zones_wrappers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const NativeInvoker inv(&api);
    const Pathfind pf(inv);
    const Zones zones(inv);

    const vise::Vec3 probe{100.0f, -350.0f, 10.0f};

    // 5-cell PATH::GET_CLOSEST_VEHICLE_NODE_WITH_HEADING (alignas(16) outPos, RADIANS heading)
    const auto node = pf.closest_vehicle_node(probe, 3);
    CHECK(node.has_value());
    CHECK(approx(node->pos.x, 120.5f) && approx(node->pos.y, -340.25f) && approx(node->pos.z, 8.0f));
    CHECK(approx(node->heading_rad, kPi * 0.5f));
    CHECK(approx(node->heading_deg(), 90.0f));
    CHECK(mock.calls.back().hash == vise::natives::PATH::GET_CLOSEST_VEHICLE_NODE_WITH_HEADING);
    CHECK(mock.calls.back().hash == 0x34DBCCABDC3002B3ULL);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK((mock.calls.back().args[2] % 16u) == 0u);
    CHECK(mock.calls.back().args[4] == 3u);

    // Static overload
    const auto node_static = Pathfind::closest_vehicle_node(inv, probe);
    CHECK(node_static.has_value());
    CHECK(mock.calls.back().args[4] == 1u);

    // 5-cell PATH::GET_SAFE_COORD_FOR_PED
    const auto safe = pf.safe_ped_coord(probe, true, 16);
    CHECK(safe.has_value());
    CHECK(approx(safe->x, 125.0f) && approx(safe->y, -335.0f) && approx(safe->z, 9.25f));
    CHECK(mock.calls.back().hash == vise::natives::PATH::GET_SAFE_COORD_FOR_PED);
    CHECK(mock.calls.back().hash == 0x75BE663549E37178ULL);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[2] == 1u);
    CHECK((mock.calls.back().args[3] % 16u) == 0u);
    CHECK(mock.calls.back().args[4] == 16u);

    // 4-cell PATH::GET_STREET_NAME_AT_COORD
    const auto street = pf.street_name_at(probe);
    CHECK(street.has_value());
    CHECK(street->street_hash == 0x11223344u);
    CHECK(street->crossing_hash == 0x55667788u);
    CHECK(mock.calls.back().hash == vise::natives::PATH::GET_STREET_NAME_AT_COORD);
    CHECK(mock.calls.back().arg_count == 4u);

    // Node validity, position (vmovaps alignas(16)), spawn coords (DEGREES!), speed limit
    CHECK(pf.is_vehicle_node_id_valid(0x00030012));
    CHECK(!pf.is_vehicle_node_id_valid(0x0000FFFF));

    const auto node_pos = pf.vehicle_node_position(0x00030012);
    CHECK(node_pos.has_value());
    CHECK(approx(node_pos->x, 500.0f) && approx(node_pos->y, 600.0f) && approx(node_pos->z, 15.5f));
    CHECK(mock.calls.back().hash == vise::natives::PATH::GET_VEHICLE_NODE_POSITION);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK((mock.calls.back().args[1] % 16u) == 0u);

    const auto spawn = pf.spawn_coords_for_vehicle_node(0x00030012, probe);
    CHECK(spawn.has_value());
    CHECK(approx(spawn->pos.x, 510.0f) && approx(spawn->heading_deg, 180.0f));
    CHECK(approx(spawn->heading_rad(), kPi));
    CHECK(mock.calls.back().hash == vise::natives::PATH::GET_SPAWN_COORDS_FOR_VEHICLE_NODE);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK((mock.calls.back().args[3] % 16u) == 0u);

    // 8-cell skipped-cell PATH::GET_RANDOM_VEHICLE_NODE
    const auto rnd = pf.random_vehicle_node(probe, 150.0f, true);
    CHECK(rnd.has_value());
    CHECK(rnd->node_id == 0x00030012);
    CHECK(approx(rnd->pos.x, -100.0f) && approx(rnd->pos.y, 200.0f) && approx(rnd->pos.z, 5.0f));
    CHECK(mock.calls.back().hash == vise::natives::PATH::GET_RANDOM_VEHICLE_NODE);
    CHECK(mock.calls.back().arg_count == 8u);
    CHECK(mock.calls.back().args[3] == 0u); // skipped cell +0x18
    CHECK(mock.calls.back().args[4] == 1u); // avoid_dead_ends
    CHECK(mock.calls.back().args[5] == 0u); // skipped cell +0x28

    // Road speed limit (m/s & MPH)
    const auto spd_ms = pf.road_node_speed_limit(0x00030012, false);
    CHECK(spd_ms.has_value() && approx(*spd_ms, 20.1168f));
    const auto spd_mph = pf.road_node_speed_limit(0x00030012, true);
    CHECK(spd_mph.has_value() && approx(*spd_mph, 45.0f));

    // 2-cell PATH::IS_POINT_ON_ROAD & 3-cell _IS_POINT_NEAR_ROAD
    CHECK(pf.is_point_on_road(probe));
    CHECK(mock.calls.back().hash == vise::natives::PATH::IS_POINT_ON_ROAD);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(pf.is_point_near_road(probe, true));
    CHECK(mock.calls.back().hash == vise::natives::PATH::_IS_POINT_NEAR_ROAD);
    CHECK(mock.calls.back().arg_count == 3u);

    // 1-cell PACKED-2D PATH::_IS_ROAD_NODE_REGION_LOADED
    CHECK(pf.is_road_node_region_loaded(123.5f, -456.25f));
    CHECK(mock.calls.back().hash == vise::natives::PATH::_IS_ROAD_NODE_REGION_LOADED);
    CHECK(mock.calls.back().arg_count == 1u);
    const uint64_t expected_packed_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(123.5f)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(-456.25f)) << 32u);
    CHECK(mock.calls.back().args[0] == expected_packed_xy);

    // 2-cell UNPACKED-f32 PATH::GET_APPROX_HEIGHT_FOR_POINT & GET_APPROX_FLOOR_FOR_POINT
    CHECK(approx(pf.approx_height_for_point(10.0f, 20.0f), 18.25f));
    CHECK(mock.calls.back().hash == vise::natives::PATH::GET_APPROX_HEIGHT_FOR_POINT);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == pack_f32(10.0f));
    CHECK(mock.calls.back().args[1] == pack_f32(20.0f));

    CHECK(approx(pf.approx_floor_for_point(10.0f, 20.0f), 14.5f));
    CHECK(mock.calls.back().hash == vise::natives::PATH::GET_APPROX_FLOOR_FOR_POINT);
    CHECK(mock.calls.back().arg_count == 2u);

    // Navmesh helpers
    const auto nav_pt = pf.closest_navmesh_point(probe, 30.0f, 2);
    CHECK(nav_pt.has_value() && approx(nav_pt->x, 42.0f) && approx(nav_pt->y, 84.0f));
    CHECK(pf.is_navmesh_loaded_in_area({0.0f, 0.0f, 0.0f}, {50.0f, 50.0f, 50.0f}));
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(pf.are_all_navmesh_regions_loaded());
    CHECK(mock.calls.back().arg_count == 0u);

    // Zones (MAP:: + MISC:: replacing removed ZONE::)
    const auto zone_hash = zones.zone_name_at(probe);
    CHECK(zone_hash.has_value() && *zone_hash == Zones::kZoneWorld);
    CHECK(mock.calls.back().hash == vise::natives::MAP::_GET_ALL_ZONES_OF_TYPE_AT_COORD);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[2] == Zones::kZoneWorld);

    CHECK(Zones::zone_name_at(inv, probe, Zones::kWaterOcean).has_value());
    CHECK(zones.set_current_map_zone("WORLD"));
    CHECK(mock.calls.back().hash == vise::natives::MAP::_SET_CURRENT_MAP_ZONE);
    CHECK(mock.calls.back().args[0] == Zones::kZoneWorld);
    CHECK(zones.reset_minimap_current_zone());
    CHECK(mock.calls.back().hash == vise::natives::MAP::_RESET_MINIMAP_CURRENT_ZONE);
    CHECK(mock.calls.back().arg_count == 0u);
    CHECK(zones.set_pausemap_zone_override_active(true));
    CHECK(mock.calls.back().hash == vise::natives::MAP::_SET_PAUSEMAP_ZONE_OVERRIDE_ACTIVE);
    CHECK(mock.calls.back().args[0] == 1u);

    const auto cat = zones.try_get_location_zone_category(Zones::kZoneWorld);
    CHECK(cat.has_value() && *cat == 7u);
    CHECK(mock.calls.back().hash == vise::natives::MISC::_TRY_GET_LOCATION_ZONE_CATEGORY);
    CHECK(mock.calls.back().arg_count == 2u);

    const auto flags = zones.try_get_location_zone_flags(Zones::kZoneWorld);
    CHECK(flags.has_value() && *flags == 0x25u); // 6-bit mask applied to 0xE5
    CHECK(mock.calls.back().hash == vise::natives::MISC::_TRY_GET_LOCATION_ZONE_FLAGS);

    const auto info = zones.try_get_location_zone_display_info(Zones::kZoneWorld, 1u);
    CHECK(info.has_value());
    CHECK(info->bytes[0] == 0xA0u && info->bytes[31] == 0xBFu);
    CHECK(mock.calls.back().hash == vise::natives::MISC::_TRY_GET_LOCATION_ZONE_DISPLAY_INFO);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[1] == 1u);

    // Safety guards: invalid inputs rejected with zero native calls
    mock.clear();
    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    CHECK(!pf.closest_vehicle_node({nan_f, 0.0f, 0.0f}).has_value());
    CHECK(!pf.safe_ped_coord({0.0f, nan_f, 0.0f}).has_value());
    CHECK(!pf.vehicle_node_position(0x0000FFFF).has_value());
    CHECK(!pf.spawn_coords_for_vehicle_node(0, probe).has_value());
    CHECK(!pf.random_vehicle_node(probe, 0.0f).has_value());
    CHECK(!pf.is_road_node_region_loaded(nan_f, 0.0f));
    CHECK(!zones.zone_name_at(probe, 0u).has_value());
    CHECK(!zones.set_current_map_zone(0u));
    CHECK(!zones.try_get_location_zone_category(0u).has_value());
    CHECK(!zones.try_get_location_zone_flags(0u).has_value());
    CHECK(!zones.try_get_location_zone_display_info(0u).has_value());
    CHECK(mock.calls.empty());
    return true;
}

bool test_freecam_and_timescale_helpers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const NativeInvoker inv(&api);
    const Camera cam(inv);
    const World world(inv);

    // Camera ergonomic aliases & detach_cam
    const int32_t c = cam.create_cam("DEFAULT_ANIMATED_CAMERA", true);
    CHECK(c == 0x00001201);
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::CREATE_CAMERA);
    CHECK(mock.calls.back().args[0] == Camera::kCamDefaultAnimated);

    CHECK(cam.set_cam_coord(c, {1.0f, 2.0f, 3.0f}));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_CAM_COORD);
    CHECK(mock.calls.back().arg_count == 4u);

    CHECK(cam.set_cam_rot(c, {0.1f, 0.0f, 0.5f}));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_CAM_ROT);
    CHECK(mock.calls.back().arg_count == 5u);

    CHECK(cam.set_cam_rot_deg(c, {0.0f, 0.0f, 90.0f}));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_CAM_ROT);
    CHECK(mock.calls.back().arg_count == 5u);

    CHECK(cam.set_cam_fov(c, 75.0f));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::SET_CAM_FOV);
    CHECK(mock.calls.back().args[1] == pack_f32(75.0f));

    const auto rot_deg = cam.get_rot_deg(c);
    CHECK(approx(rot_deg.x, rad_to_deg(0.25f)) && approx(rot_deg.z, rad_to_deg(-0.5f)));

    CHECK(cam.detach_cam(c));
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::DETACH_CAM);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(!cam.detach_cam(0));

    // Freecam lifecycle (begin_from_gameplay -> update -> end)
    mock.clear();
    Freecam fc(inv);
    CHECK(!fc.active());
    CHECK(fc.begin_from_gameplay());
    CHECK(fc.active() && fc.handle() == 0x00001201);
    CHECK(fc.update({50.0f, 60.0f, 70.0f}, {0.0f, 0.0f, 1.0f}, 65.0f));
    CHECK(fc.set_rot_deg({0.0f, 0.0f, 45.0f}));
    CHECK(fc.end(true, 250));
    CHECK(!fc.active() && fc.handle() == 0);
    CHECK(mock.calls.back().hash == vise::natives::CAMERA::DESTROY_CAM);
    CHECK(!fc.end()); // already ended

    // World time-scale ergonomics
    CHECK(world.set_slow_motion(0.25f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_TIME_SCALE);
    CHECK(mock.calls.back().args[0] == pack_f32(0.25f));

    CHECK(world.reset_time_scale());
    CHECK(mock.calls.back().hash == vise::natives::MISC::SET_TIME_SCALE);
    CHECK(mock.calls.back().args[0] == pack_f32(1.0f));

    CHECK(world.reset_time_scale_effects());
    CHECK(mock.calls.back().hash == vise::natives::MISC::_RESET_TIME_SCALE_EFFECTS);
    CHECK(mock.calls.back().arg_count == 0u);
    return true;
}

bool test_blips_safe_entity_and_ground_z_helpers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const NativeInvoker inv(&api);
    const Map map(inv);
    const World world(inv);

    // --- 1. Minimap Blips (4-byte i32 handles, JOAAT32 styles & sprites) ---
    const vise::Vec3 blip_pos{150.25f, -420.5f, 18.75f};
    const uint64_t expected_pos_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(blip_pos.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(blip_pos.y)) << 32u);
    const uint64_t expected_pos_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(blip_pos.z));

    // MAP::BLIP_ADD_FOR_COORDS (0x09692FFDAAB262AC, 3 cells -> i32)
    const int32_t coord_blip = map.add_blip_for_coords(Map::kBlipStyleDebugPink, blip_pos);
    CHECK(coord_blip == 0x00100042);
    CHECK(mock.calls.back().hash == vise::natives::MAP::BLIP_ADD_FOR_COORDS);
    CHECK(mock.calls.back().hash == 0x09692FFDAAB262ACULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == Map::kBlipStyleDebugPink);
    CHECK(mock.calls.back().args[1] == expected_pos_xy);
    CHECK(mock.calls.back().args[2] == expected_pos_z);

    // String overload & static overload
    CHECK(map.add_blip_for_coords("BLIP_STYLE_NORTH", blip_pos) == 0x00100042);
    CHECK(mock.calls.back().args[0] == Map::kBlipStyleNorth);
    CHECK(Map::add_blip_for_coords(inv, Map::kBlipStyleDebugPink, blip_pos) == 0x00100042);

    // MAP::BLIP_ADD_FOR_ENTITY (0x2591839EDC08B3D0, 8 cells -> i32)
    const vise::Vec3 blip_offset{0.0f, 0.0f, 2.5f};
    const uint64_t expected_off_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(blip_offset.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(blip_offset.y)) << 32u);
    const uint64_t expected_off_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(blip_offset.z));

    const int32_t ent_blip =
        map.add_blip_for_entity(Map::kBlipStyleDebugPink, mock.veh_handle, 1, 2, blip_offset, true);
    CHECK(ent_blip == 0x00100077);
    CHECK(mock.calls.back().hash == vise::natives::MAP::BLIP_ADD_FOR_ENTITY);
    CHECK(mock.calls.back().hash == 0x2591839EDC08B3D0ULL);
    CHECK(mock.calls.back().arg_count == 8u);
    CHECK(mock.calls.back().args[0] == Map::kBlipStyleDebugPink);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[2] == mock.veh_handle.hi);
    CHECK(mock.calls.back().args[3] == 1u);
    CHECK(mock.calls.back().args[4] == 2u);
    CHECK(mock.calls.back().args[5] == expected_off_xy);
    CHECK(mock.calls.back().args[6] == expected_off_z);
    CHECK(mock.calls.back().args[7] == 1u);

    // Defaulted entity blip arguments & string/static overloads
    CHECK(map.add_blip_for_entity("BLIP_STYLE_DEBUG_PINK", mock.ped_handle) == 0x00100077);
    CHECK(mock.calls.back().arg_count == 8u);
    CHECK(mock.calls.back().args[3] == 0u);
    CHECK(mock.calls.back().args[4] == 0u);
    CHECK(mock.calls.back().args[5] == 0u);
    CHECK(mock.calls.back().args[6] == 0u);
    CHECK(mock.calls.back().args[7] == 0u);
    CHECK(Map::add_blip_for_entity(inv, Map::kBlipStyleNorth, mock.ped_handle) == 0x00100077);

    // MAP::DOES_BLIP_EXIST (0xBF7F4C4E327D05E8, 1 cell -> BOOL)
    mock.blip_exists_result = true;
    CHECK(map.does_blip_exist(coord_blip));
    CHECK(mock.calls.back().hash == vise::natives::MAP::DOES_BLIP_EXIST);
    CHECK(mock.calls.back().hash == 0xBF7F4C4E327D05E8ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(static_cast<uint32_t>(coord_blip)));

    mock.blip_exists_result = false;
    CHECK(!Map::does_blip_exist(inv, coord_blip));
    mock.blip_exists_result = true;

    // MAP::SET_BLIP_SPRITE (0xF812ADA38B08B2CD, 3 cells: i32, u32, BOOL updateLabel)
    CHECK(map.set_blip_sprite(coord_blip, Map::kBlipCompassNorth, true));
    CHECK(mock.calls.back().hash == vise::natives::MAP::SET_BLIP_SPRITE);
    CHECK(mock.calls.back().hash == 0xF812ADA38B08B2CDULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(static_cast<uint32_t>(coord_blip)));
    CHECK(mock.calls.back().args[1] == Map::kBlipCompassNorth);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(map.set_blip_sprite(coord_blip, "BLIP_COMPASS_SOUTH", false));
    CHECK(mock.calls.back().args[1] == Map::kBlipCompassSouth);
    CHECK(mock.calls.back().args[2] == 0u);

    CHECK(Map::set_blip_sprite(inv, coord_blip, Map::kBlipCompassEast));
    CHECK(mock.calls.back().args[1] == Map::kBlipCompassEast);
    CHECK(mock.calls.back().args[2] == 1u);

    // HUD::SET_BLIP_SCALE (0x84D05DA82C78BBE9, 2 cells: i32, f32 -> BOOL)
    mock.blip_scale_result = true;
    CHECK(map.set_blip_scale(coord_blip, 1.35f));
    CHECK(mock.calls.back().hash == vise::natives::HUD::SET_BLIP_SCALE);
    CHECK(mock.calls.back().hash == 0x84D05DA82C78BBE9ULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == static_cast<uint64_t>(static_cast<uint32_t>(coord_blip)));
    CHECK(mock.calls.back().args[1] == pack_f32(1.35f));

    mock.blip_scale_result = false;
    CHECK(!Map::set_blip_scale(inv, coord_blip, 0.75f));
    mock.blip_scale_result = true;

    // MAP::REMOVE_BLIP (0xB8555AB50D3C3625, 1 cell: 4-byte i32* out-ref zeroing)
    struct BlipGuard {
        uint32_t guard_before = 0xDEADBEEFu;
        int32_t blip = 0x00100042;
        uint32_t guard_after = 0xCAFEBABEu;
    } guard{};
    CHECK(map.remove_blip(guard.blip));
    CHECK(guard.blip == 0);
    CHECK(guard.guard_before == 0xDEADBEEFu);
    CHECK(guard.guard_after == 0xCAFEBABEu);
    CHECK(mock.calls.back().hash == vise::natives::MAP::REMOVE_BLIP);
    CHECK(mock.calls.back().hash == 0xB8555AB50D3C3625ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] != 0u);

    int32_t ptr_blip = ent_blip;
    CHECK(Map::remove_blip(inv, &ptr_blip));
    CHECK(ptr_blip == 0);

    // --- 2. Safe Entity Control & Cleanup ---
    Entity ent(inv, mock.veh_handle);

    // ENTITY::SET_ENTITY_COLLISION (0xF6BAC47309907DF6, 5-cell safe native)
    CHECK(ent.set_entity_collision(false, true, false));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_COLLISION);
    CHECK(mock.calls.back().hash == 0xF6BAC47309907DF6ULL);
    CHECK(mock.calls.back().hash != vise::natives::ENTITY::SET_ENTITY_COMPLETELY_DISABLE_COLLISION);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.hi);
    CHECK(mock.calls.back().args[2] == 0u);
    CHECK(mock.calls.back().args[3] == 1u);
    CHECK(mock.calls.back().args[4] == 0u);

    CHECK(Entity::set_entity_collision(inv, mock.veh_handle, true, false, true));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::SET_ENTITY_COLLISION);
    CHECK(mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[2] == 1u);
    CHECK(mock.calls.back().args[3] == 0u);
    CHECK(mock.calls.back().args[4] == 1u);

    // ENTITY::FREEZE_ENTITY_POSITION (0x294E68AB82610485, 3 cells)
    CHECK(ent.freeze_entity_position(true));
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::FREEZE_ENTITY_POSITION);
    CHECK(mock.calls.back().hash == 0x294E68AB82610485ULL);
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.hi);
    CHECK(mock.calls.back().args[2] == 1u);

    CHECK(Entity::freeze_entity_position(inv, mock.veh_handle, false));
    CHECK(mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == 0u);

    // ENTITY::IS_ENTITY_DEAD (0x18AFB44582A4E077, 2 cells -> BOOL)
    mock.entity_dead_result = true;
    CHECK(ent.is_entity_dead());
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::IS_ENTITY_DEAD);
    CHECK(mock.calls.back().hash == 0x18AFB44582A4E077ULL);
    CHECK(mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == mock.veh_handle.lo);
    CHECK(mock.calls.back().args[1] == mock.veh_handle.hi);

    mock.entity_dead_result = false;
    CHECK(!Entity::is_entity_dead(inv, mock.veh_handle));
    mock.entity_dead_result = true;

    // ENTITY::DELETE_ENTITY (0x42E65B68B32C7387, 1 cell, 16B-aligned NativeHandle* zeroing)
    CHECK(ent.delete_entity_safe());
    CHECK(!ent.valid());
    CHECK(ent.handle().lo == 0u && ent.handle().hi == 0u);
    CHECK(mock.calls.back().hash == vise::natives::ENTITY::DELETE_ENTITY);
    CHECK(mock.calls.back().hash == 0x42E65B68B32C7387ULL);
    CHECK(mock.calls.back().arg_count == 1u);
    CHECK((mock.calls.back().args[0] % 16u) == 0u);

    // Static delete_entity_safe with mission-entity ownership claim
    mock.clear();
    vise::NativeHandle to_delete = mock.obj_handle;
    CHECK(Entity::delete_entity_safe(inv, to_delete, true));
    CHECK(!to_delete.valid());
    CHECK(to_delete.lo == 0u && to_delete.hi == 0u);
    CHECK(mock.calls.size() == 2u);
    CHECK(mock.calls[0].hash == vise::natives::ENTITY::SET_ENTITY_AS_MISSION_ENTITY);
    CHECK(mock.calls[0].arg_count == 4u);
    CHECK(mock.calls[0].args[0] == mock.obj_handle.lo);
    CHECK(mock.calls[0].args[1] == mock.obj_handle.hi);
    CHECK(mock.calls[0].args[2] == 1u && mock.calls[0].args[3] == 1u);
    CHECK(mock.calls[1].hash == vise::natives::ENTITY::DELETE_ENTITY);
    CHECK(mock.calls[1].arg_count == 1u);
    CHECK((mock.calls[1].args[0] % 16u) == 0u);

    // --- 3. Ground Z Probe (MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD, 16B-aligned out-normal) ---
    const vise::Vec3 probe{12.5f, -34.25f, 250.0f};
    const uint64_t expected_probe_xy =
        static_cast<uint64_t>(std::bit_cast<uint32_t>(probe.x)) |
        (static_cast<uint64_t>(std::bit_cast<uint32_t>(probe.y)) << 32u);
    const uint64_t expected_probe_z = static_cast<uint64_t>(std::bit_cast<uint32_t>(probe.z));

    const auto hit = world.get_ground_z_and_normal(probe);
    CHECK(hit.has_value());
    CHECK(approx(hit->z, 12.75f));
    CHECK(approx(hit->normal.x, 0.0f) && approx(hit->normal.y, 0.0f) && approx(hit->normal.z, 1.0f));
    CHECK(mock.calls.back().hash == vise::natives::MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD);
    CHECK(mock.calls.back().hash == 0x9CE61954D5D63565ULL);
    CHECK(mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == expected_probe_xy);
    CHECK(mock.calls.back().args[1] == expected_probe_z);
    CHECK(mock.calls.back().args[2] != 0u);
    CHECK(mock.calls.back().args[3] != 0u && (mock.calls.back().args[3] % 16u) == 0u);

    float out_z = 0.0f;
    vise::Vec3 out_normal{};
    CHECK(World::get_ground_z_and_normal(inv, probe, out_z, out_normal));
    CHECK(approx(out_z, 12.75f));
    CHECK(approx(out_normal.z, 1.0f));
    CHECK((mock.calls.back().args[3] % 16u) == 0u);

    mock.ground_probe_ok = false;
    CHECK(!world.get_ground_z_and_normal(probe).has_value());
    CHECK(!World::get_ground_z_and_normal(inv, probe, out_z, out_normal));
    mock.ground_probe_ok = true;

    // --- 4. Safety guards: invalid inputs rejected with zero native calls ---
    mock.clear();
    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const float inf_f = std::numeric_limits<float>::infinity();
    CHECK(map.add_blip_for_coords(0u, blip_pos) == 0);
    CHECK(map.add_blip_for_coords(Map::kBlipStyleDebugPink, {nan_f, 0.0f, 0.0f}) == 0);
    CHECK(map.add_blip_for_entity(0u, mock.veh_handle) == 0);
    CHECK(map.add_blip_for_entity(Map::kBlipStyleDebugPink, {}) == 0);
    CHECK(map.add_blip_for_entity(Map::kBlipStyleDebugPink, mock.veh_handle, 0, 0, {0.0f, inf_f, 0.0f}) == 0);
    CHECK(!map.does_blip_exist(0));
    int32_t zero_blip = 0;
    CHECK(!map.remove_blip(zero_blip));
    CHECK(!map.remove_blip(static_cast<int32_t*>(nullptr)));
    CHECK(!map.set_blip_sprite(0, Map::kBlipCompassNorth));
    CHECK(!map.set_blip_sprite(coord_blip, 0u));
    CHECK(!map.set_blip_scale(0, 1.0f));
    CHECK(!map.set_blip_scale(coord_blip, 0.0f));
    CHECK(!map.set_blip_scale(coord_blip, -1.0f));
    CHECK(!map.set_blip_scale(coord_blip, nan_f));
    CHECK(!Entity::set_entity_collision(inv, {}, true));
    CHECK(!Entity::freeze_entity_position(inv, {}, true));
    CHECK(!Entity::is_entity_dead(inv, {}));
    vise::NativeHandle empty_ent{};
    CHECK(!Entity::delete_entity_safe(inv, empty_ent));
    CHECK(!world.get_ground_z_and_normal({nan_f, 0.0f, 0.0f}).has_value());
    CHECK(mock.calls.empty());
    return true;
}

bool test_wave9_law_path_interior_wrappers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const NativeInvoker inv(&api);
    const Law law(inv);
    const Path path(inv);
    const Interior interior(inv);
    const auto ped = mock.ped_handle;
    const vise::Vec3 probe{100.0f, -350.0f, 10.0f};
    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const float inf_f = std::numeric_limits<float>::infinity();

    // --- Law: wanted score/pursuers, incident dispatch, toggles, dispatch spawn ---
    CHECK(law.wanted_score(ped) == 420 && mock.calls.back().hash == 0xB7E09B7422A029FEULL && mock.calls.back().arg_count == 2u);
    CHECK(law.num_law_pursuers(ped) == 5u && mock.calls.back().hash == 0x6CD3654A4EA32D06ULL && mock.calls.back().arg_count == 2u);
    CHECK(law.wanted_incident_for_ped(ped, 1, true) == 77 && mock.calls.back().arg_count == 4u && mock.calls.back().args[2] == 1u);
    CHECK(law.evasion_state_for_ped(ped) == 3 && law.threat_state_of_ped(ped) == 2 && approx(law.time_since_last_seen_by_law(ped), 12.5f));
    CHECK(law.are_witnesses_active(ped) && law.is_law_incident_active(ped, 0, true));
    CHECK(law.set_dispatch_cops_for_incident(77, false) && mock.calls.back().hash == 0x7042B9CCAD69C9ECULL && mock.calls.back().args[0] == 77u);
    CHECK(law.set_wanted_suppressed(true) && mock.calls.back().hash == vise::natives::LAW::_SET_WANTED_SUPPRESSED && mock.calls.back().arg_count == 1u);
    CHECK(law.set_wanted_level_difficulty(ped, 0.75f) && mock.calls.back().arg_count == 3u && mock.calls.back().args[2] == pack_f32(0.75f));
    const uint32_t crime = joaat32("CRIME_MURDER");
    CHECK(law.suppress_crime_this_frame(ped, crime, 8, 1, 2) && mock.calls.back().arg_count == 6u && mock.calls.back().args[3] == 8u);
    CHECK(law.num_crimes_suppressed(ped, crime) == 4 && mock.calls.back().arg_count == 3u);
    CHECK(law.set_all_law_ignore_ped(ped, true) && mock.calls.back().hash == 0x3DB4761858FD0535ULL && mock.calls.back().arg_count == 3u);
    CHECK(law.set_all_police_ignore_ped(ped, true) && law.set_ambient_law_ignore_ped(ped, true) && law.set_law_ignore_ped(ped, true));
    CHECK(law.set_force_law_ignore_ped(ped, true) && law.set_can_law_arrest_ped(ped, false) && law.set_all_peds_ignore_ped_crimes(ped, true));
    CHECK(law.suppress_witnesses_for_ped(ped, true) && mock.calls.back().hash == 0xB59B3DEC8EFBB72BULL && mock.calls.back().arg_count == 3u);
    CHECK(law.suppress_witness_reports_for_ped(ped, true) && law.suppress_law_detection_for_ped(ped, true) && law.suppress_law_reactions_to_ped(ped, true));
    CHECK(law.request_police_spawn_at_coords({10.0f, 20.0f, 3.0f}, {15.0f, 25.0f, 3.0f}, DispatchType::PoliceDogs, ped, 0, true));
    CHECK(mock.calls.back().hash == vise::natives::LAW::_REQUEST_POLICE_SPAWN_AT_COORDS && mock.calls.back().arg_count == 9u && mock.calls.back().args[4] == 11u);

    // --- Path: mixed rad/deg helpers, alignas(16), skipped cells, packed-2D ---
    const auto n_rad = path.closest_vehicle_node_rad(probe, 2);
    CHECK(n_rad && approx(n_rad->heading_rad, kPi * 0.5f) && mock.calls.back().arg_count == 5u && (mock.calls.back().args[2] % 16u) == 0u);
    const auto n_deg = path.closest_vehicle_node_deg(probe, 2);
    CHECK(n_deg && approx(n_deg->heading_deg, 90.0f));
    const auto nth_deg = path.nth_closest_vehicle_node_id_deg(probe, 2, 1);
    CHECK(nth_deg && nth_deg->node_id == 0x00040021 && nth_deg->num_lanes == 4 && approx(nth_deg->heading_deg, 45.0f) && mock.calls.back().arg_count == 6u);
    const auto sp_rad = path.spawn_coords_for_vehicle_node_rad(0x00030012, probe);
    CHECK(sp_rad && approx(sp_rad->heading_rad, kPi) && mock.calls.back().arg_count == 5u && (mock.calls.back().args[3] % 16u) == 0u);
    const auto side_deg = path.position_by_side_of_road_deg(probe, 180.0f);
    CHECK(side_deg && approx(side_deg->pos.x, 15.0f) && approx(side_deg->heading_deg, 90.0f));
    CHECK(mock.calls.back().hash == 0xDDEDEFC91E014B73ULL && mock.calls.back().arg_count == 5u && mock.calls.back().args[2] == pack_f32(deg_to_rad(180.0f)));
    const auto side_rad = path.position_by_side_of_road_rad(probe, kPi * 0.5f);
    CHECK(side_rad && approx(side_rad->heading_rad, kPi * 0.5f) && mock.calls.back().args[2] == pack_f32(kPi * 0.5f));
    const auto rveh = path.random_vehicle_node(probe, 100.0f, true);
    CHECK(rveh && rveh->node_id == 0x00030012 && mock.calls.back().arg_count == 8u && mock.calls.back().args[3] == 0u && mock.calls.back().args[5] == 0u);
    const auto rwat = path.random_water_node(probe, 200.0f, false);
    CHECK(rwat && rwat->node_id == 0x00050033 && mock.calls.back().hash == 0xA0F855F83DB2884BULL && mock.calls.back().arg_count == 8u);
    const auto road = path.closest_road(probe);
    CHECK(road && approx(road->start.x, 10.0f) && approx(road->end.y, 40.0f) && road->lanes_a == 2 && road->lanes_b == 3 && approx(road->width, 12.5f));
    CHECK(mock.calls.back().hash == 0x5A8F016DECD0AD44ULL && mock.calls.back().arg_count == 9u && mock.calls.back().args[2] == 0u && mock.calls.back().args[3] == 0u);
    CHECK((mock.calls.back().args[4] % 16u) == 0u && (mock.calls.back().args[5] % 16u) == 0u);
    CHECK(path.is_road_node_region_loaded(-50.5f, 75.25f) && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == Path::pack_vec2_cell(-50.5f, 75.25f));
    CHECK(path.does_road_node_have_flag(0x00030012, 24) && path.road_node_speed_limit(0x00030012, true).has_value());

    // --- Interior: handle queries, model_hash64 MLO helpers, JOAAT32 entity sets ---
    CHECK(interior.at_coords(probe) == 2048 && mock.calls.back().arg_count == 2u);
    CHECK(interior.at_coords_with_type(probe, "v_club_mlo") == 2049 && mock.calls.back().arg_count == 3u && mock.calls.back().args[2] == model_hash64("v_club_mlo"));
    CHECK(interior.by_name("v_club_mlo") == 2050 && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == model_hash64("v_club_mlo"));
    const auto loc = interior.location_and_name_hash(2048);
    CHECK(loc && approx(loc->pos.x, 100.0f) && loc->mlo_name_hash64 == 0xAABBCCDDEEFF0011ULL && (mock.calls.back().args[1] % 16u) == 0u);
    CHECK(interior.from_entity(ped) == 2051 && interior.from_primary_view() == 2052 && interior.from_collision(probe) == 2053);
    CHECK(interior.is_collision_marked_outside(probe) && interior.is_valid(2048) && interior.is_ready(2048) && interior.pin_in_memory(2048) && interior.unpin(2048) && interior.set_disabled(2048, true));
    const uint32_t es_hash = joaat32("club_vip_set");
    CHECK(interior.activate_entity_set(2048, "club_vip_set", 1, true) && mock.calls.back().hash == 0xEE3128C6E8B2F554ULL && mock.calls.back().arg_count == 4u && mock.calls.back().args[1] == es_hash);
    CHECK(interior.deactivate_entity_set(2048, "club_vip_set", true) && mock.calls.back().hash == 0xF85AE000CC47E5D3ULL && mock.calls.back().arg_count == 3u && mock.calls.back().args[1] == es_hash);
    CHECK(interior.is_entity_set_active(2048, "club_vip_set") && interior.is_entity_set_disabled(2048, es_hash) && interior.is_entity_set_valid(2048, es_hash));
    CHECK(interior.clear_entity_set_disabled(2048, es_hash) && mock.calls.back().hash == 0x7A3440DE25F038B4ULL && mock.calls.back().arg_count == 2u);
    CHECK(interior.force_room_for_entity(ped, 2048) && mock.calls.back().arg_count == 3u && interior.clear_room_for_entity(ped) && interior.retain_entity(ped, 2048));
    CHECK(interior.room_key_from_entity(ped) == 0xCAFE1234u && interior.room_key_for_game_viewport() == 0x12345678);

    // --- Invalid / non-finite argument rejection (zero native calls) ---
    mock.clear();
    CHECK(law.wanted_score({}) == -1 && law.num_law_pursuers({}) == 0u && law.wanted_incident_for_ped(ped, -1) == -1);
    CHECK(!law.set_dispatch_cops_for_incident(-1, true) && !law.set_wanted_level_difficulty(ped, -0.1f) && !law.set_wanted_level_difficulty(ped, 1.1f) && !law.set_wanted_level_difficulty(ped, nan_f));
    CHECK(!law.suppress_crime_this_frame(ped, crime, 9, 0) && !law.suppress_crime_this_frame(ped, crime, 3, 4));
    CHECK(!law.set_all_law_ignore_ped({}, true) && !law.suppress_witnesses_for_ped({}, true));
    CHECK(!law.request_police_spawn_at_coords({nan_f, 0.0f, 0.0f}, probe, DispatchType::PolicePlane, ped) && !law.request_police_spawn_at_coords(probe, probe, DispatchType::Invalid, ped));
    CHECK(!path.closest_vehicle_node_rad({nan_f, 0.0f, 0.0f}) && !path.nth_closest_vehicle_node_id_rad(probe, 0) && !path.spawn_coords_for_vehicle_node_deg(0, probe));
    CHECK(!path.position_by_side_of_road_rad(probe, nan_f) && !path.position_by_side_of_road_deg(probe, inf_f) && !path.random_vehicle_node(probe, -1.0f) && !path.random_water_node(probe, 0.0f));
    CHECK(!path.closest_road({0.0f, nan_f, 0.0f}) && !path.is_road_node_region_loaded(nan_f, 1.0f) && !path.does_road_node_have_flag(0x00030012, 25));
    CHECK(interior.at_coords({nan_f, 0.0f, 0.0f}) == 0 && interior.at_coords_with_type(probe, uint64_t{0u}) == 0 && interior.by_name_hash(0u) == 0);
    CHECK(!interior.location_and_name_hash(0) && interior.from_entity({}) == 0 && !interior.activate_entity_set(0, es_hash) && !interior.activate_entity_set(2048, uint32_t{0u}) && !interior.force_room_for_entity({}, 2048));
    CHECK(mock.calls.empty());
    return true;
}


bool test_wave10_script_perschar_propset_wrappers()
{
    MockHostState mock{};
    const auto api = mock.api();
    const NativeInvoker inv(&api);
    const Script script(inv);
    const PersChar perschar(inv);
    const PropSet propset(inv);
    const auto ped = mock.ped_handle;
    const auto veh = mock.veh_handle;
    const auto pc = mock.perschar_handle;
    const auto ps = mock.propset_handle;
    const auto same_handle = [](vise::NativeHandle a, vise::NativeHandle b) noexcept {
        return a.lo == b.lo && a.hi == b.hi;
    };

    // --- 1. Script (`SCRIPT::`, 20 binary-verified 1.0.2.1 natives) ---
    const uint32_t scr_hash = joaat32("freemode_script");
    CHECK(script.does_script_exist("freemode_script"));
    CHECK(mock.calls.back().hash == vise::natives::SCRIPT::DOES_SCRIPT_EXIST);
    CHECK(mock.calls.back().hash == 0xA30F4C78C1697E9DULL);
    CHECK(mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == scr_hash);

    CHECK(script.does_script_with_name_hash_exist("freemode_script"));
    CHECK(mock.calls.back().hash == 0x609D7D7B5CB1768BULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == scr_hash);

    CHECK(script.has_script_loaded("freemode_script"));
    CHECK(mock.calls.back().hash == 0xBB37C9E0E033A2A5ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == scr_hash);

    CHECK(script.request_script_async("freemode_script", 0x55AAULL, 42) == 0xA1B2C3D4E5F60718ULL);
    CHECK(mock.calls.back().hash == 0xC1D326E309B1F532ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == scr_hash && mock.calls.back().args[1] == 0x55AAULL && mock.calls.back().args[2] == 42u);

    CHECK(script.set_script_as_no_longer_needed("freemode_script"));
    CHECK(mock.calls.back().hash == 0x9837C9E1AF8DC5EAULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == scr_hash);

    CHECK(script.this_thread_id() == 101);
    CHECK(mock.calls.back().hash == 0x9410969FAAADA3CBULL && mock.calls.back().arg_count == 0u);

    CHECK(script.is_thread_active(101, true));
    CHECK(mock.calls.back().hash == 0x27059BE8B91651C9ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 101u && mock.calls.back().args[1] == 1u);

    CHECK(script.terminate_thread(101));
    CHECK(mock.calls.back().hash == 0xBF15E5AD7812AD51ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 101u);

    CHECK(script.is_thread_exit_requested());
    CHECK(mock.calls.back().hash == 0x1CF8044161B109EAULL && mock.calls.back().arg_count == 0u);

    CHECK(script.request_thread_exit(101));
    CHECK(mock.calls.back().hash == 0xA8529B93821B9BCEULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 101u);

    CHECK(script.this_script_name_hash() == 0x13579BDFu);
    CHECK(mock.calls.back().hash == 0xA3D9B69F43D36D80ULL && mock.calls.back().arg_count == 0u);

    CHECK(script.script_name_hash_for_thread(101) == 0x2468ACE0u);
    CHECK(mock.calls.back().hash == 0xCA4D7C2F8DB34762ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 101u);

    CHECK(script.reset_thread_iterator());
    CHECK(mock.calls.back().hash == 0x232797B2C6C7D147ULL && mock.calls.back().arg_count == 0u);

    CHECK(script.next_thread_id() == 202);
    CHECK(mock.calls.back().hash == 0x817C8283C31C04E9ULL && mock.calls.back().arg_count == 0u);

    const auto tguid = script.thread_guid(101);
    CHECK(same_handle(tguid, mock.thread_guid_handle));
    CHECK(mock.calls.back().hash == 0x6FBAC3921B05138FULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 101u);

    CHECK(script.set_thread_priority(101, uint8_t{3u}));
    CHECK(mock.calls.back().hash == 0x8CABC09D884F1D98ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 101u && mock.calls.back().args[1] == 3u);

    CHECK(script.set_global_block_accessible(0x10u));
    CHECK(mock.calls.back().hash == 0x052867662CC3A791ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 0x10u);

    CHECK(script.set_no_loading_screen(true));
    CHECK(mock.calls.back().hash == 0x55FC706AA347CEA9ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 1u);

    CHECK(script.shutdown_loading_screen());
    CHECK(mock.calls.back().hash == 0x7779252003E86281ULL && mock.calls.back().arg_count == 0u);

    const uint32_t handler_hash = joaat32("mission_handler");
    CHECK(script.find_script_handler_thread("mission_handler") == 303);
    CHECK(mock.calls.back().hash == 0x8EF2A9CC2B86553BULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == handler_hash);

    // --- 2. PersChar (`PERSCHAR::`, 14 binary-verified 1.0.2.1 natives) ---
    const uint32_t pc_hash = joaat32("p_jason");
    const uint64_t mod_hash64 = model_hash64("p_m_jason");
    const uint32_t outfit_hash = joaat32("outfit_beach_01");

    CHECK(same_handle(perschar.create("p_jason"), pc));
    CHECK(mock.calls.back().hash == 0x9A7C26AEB0891C98ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == pc_hash);

    CHECK(same_handle(perschar.query_from_name("p_jason"), pc));
    CHECK(mock.calls.back().hash == 0xCFF4391AEED220A9ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == pc_hash);

    CHECK(same_handle(perschar.from_ped(ped), pc));
    CHECK(mock.calls.back().hash == 0xC2AFEF69CD5E1C47ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi);

    CHECK(same_handle(perschar.ped_handle(pc), mock.partner_ped_handle));
    CHECK(mock.calls.back().hash == 0x9351E011CE38F58EULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == pc.lo && mock.calls.back().args[1] == pc.hi);

    CHECK(perschar.info_hash(pc) == 0xDEADBEEFu);
    CHECK(mock.calls.back().hash == 0xE14D40F7F7B2B95DULL && mock.calls.back().arg_count == 2u);

    CHECK(perschar.model_hash("p_jason") == 0x0123456789ABCDEFULL);
    CHECK(mock.calls.back().hash == 0x39FE8C2E5FF208F9ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == pc_hash);

    CHECK(perschar.name_hash("p_jason") == 0xFEEDFACEu);
    CHECK(mock.calls.back().hash == 0x45651669594B90BAULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == pc_hash);

    CHECK(perschar.type("p_jason") == 7u);
    CHECK(mock.calls.back().hash == 0x383FE10E9DA2DA5CULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == pc_hash);

    CHECK(perschar.is_valid(pc));
    CHECK(mock.calls.back().hash == 0x6ECCAA0C7FF20C03ULL && mock.calls.back().arg_count == 2u);

    CHECK(perschar.is_entity_ready("p_jason"));
    CHECK(mock.calls.back().hash == 0xCD0642905E055F22ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == pc_hash);

    CHECK(same_handle(perschar.force_spawn(pc), mock.partner_ped_handle));
    CHECK(mock.calls.back().hash == 0x88668B8DF3523C56ULL && mock.calls.back().arg_count == 2u);

    CHECK(perschar.force_spawn_async(pc, 0xCAFEULL, 9) == 0x9988776655443322ULL);
    CHECK(mock.calls.back().hash == 0x6938061DC7C7076CULL && mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == pc.lo && mock.calls.back().args[1] == pc.hi && mock.calls.back().args[2] == 0xCAFEULL && mock.calls.back().args[3] == 9u);

    CHECK(perschar.set_model("p_jason", "p_m_jason"));
    CHECK(mock.calls.back().hash == 0xB5A5A173743AAAFCULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == pc_hash && mock.calls.back().args[1] == mod_hash64);

    CHECK(perschar.set_outfit("p_jason", "outfit_beach_01"));
    CHECK(mock.calls.back().hash == 0x12E2F421D207632DULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == pc_hash && mock.calls.back().args[1] == outfit_hash);

    // --- 3. PropSet (`PROPSET::`, 9 binary-verified 1.0.2.1 natives) ---
    const uint32_t ps_hash = joaat32("pg_veh_luggage_01");

    CHECK(propset.request("pg_veh_luggage_01"));
    CHECK(mock.calls.back().hash == 0xA70C535418D0A6E6ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == ps_hash);

    CHECK(propset.has_loaded("pg_veh_luggage_01"));
    CHECK(mock.calls.back().hash == 0xB29582692F6F5410ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == ps_hash);

    CHECK(propset.modify_objects("pg_veh_luggage_01"));
    CHECK(mock.calls.back().hash == 0x91076E7ED67819C1ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == ps_hash);

    CHECK(propset.add_for_vehicle(veh, "pg_veh_luggage_01"));
    CHECK(mock.calls.back().hash == 0x65D1A91527F0506EULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == veh.lo && mock.calls.back().args[1] == veh.hi && mock.calls.back().args[2] == ps_hash);

    CHECK(propset.are_vehicle_prop_sets_loaded(veh));
    CHECK(mock.calls.back().hash == 0xBEC8F63383D6598DULL && mock.calls.back().arg_count == 2u);

    CHECK(propset.num_vehicle_prop_sets(veh) == 8);
    CHECK(mock.calls.back().hash == 0xA95B3C2418E398C3ULL && mock.calls.back().arg_count == 2u);

    CHECK(same_handle(propset.vehicle_prop_set(veh, 7), ps));
    CHECK(mock.calls.back().hash == 0x9FD7FC1A31D53290ULL && mock.calls.back().arg_count == 3u && mock.calls.back().args[2] == 7u);

    CHECK(propset.delete_prop_set(ps, true));
    CHECK(mock.calls.back().hash == 0xAA26284BA753E8C5ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == ps.lo && mock.calls.back().args[1] == ps.hi && mock.calls.back().args[2] == 1u);

    CHECK(propset.entities_from_prop_set(ps, 5, 0xFF00ULL, true, false) == 12);
    CHECK(mock.calls.back().hash == 0x9F01F96A8C7D8E49ULL && mock.calls.back().arg_count == 6u);
    CHECK(mock.calls.back().args[0] == ps.lo && mock.calls.back().args[1] == ps.hi);
    CHECK(mock.calls.back().args[2] == 5u && mock.calls.back().args[3] == 0xFF00ULL && mock.calls.back().args[4] == 1u && mock.calls.back().args[5] == 0u);

    // --- 4. Invalid-input guards (zero native calls) ---
    mock.clear();
    CHECK(!script.does_script_exist(uint32_t{0u}) && !script.does_script_exist(""));
    CHECK(!script.does_script_with_name_hash_exist(uint32_t{0u}) && !script.has_script_loaded(uint32_t{0u}));
    CHECK(script.request_script_async(uint32_t{0u}) == 0u && script.request_script_async(scr_hash, 0u, -1) == 0u);
    CHECK(!script.set_script_as_no_longer_needed(uint32_t{0u}));
    CHECK(!script.is_thread_active(0) && !script.is_thread_active(-5));
    CHECK(!script.terminate_thread(0) && !script.request_thread_exit(0));
    CHECK(script.script_name_hash_for_thread(0) == 0u && !script.thread_guid(0).valid());
    CHECK(!script.set_thread_priority(0, 1u) && !script.set_global_block_accessible(0u));
    CHECK(script.find_script_handler_thread(uint32_t{0u}) == 0);

    CHECK(!perschar.create(uint32_t{0u}).valid() && !perschar.query_from_hash(0u).valid());
    CHECK(!perschar.from_ped({}).valid() && !perschar.ped_handle({}).valid());
    CHECK(perschar.info_hash({}) == 0u && perschar.model_hash(uint32_t{0u}) == 0u);
    CHECK(perschar.name_hash(uint32_t{0u}) == 0u && perschar.type(uint32_t{0u}) == 0u);
    CHECK(!perschar.is_valid({}) && !perschar.is_entity_ready(uint32_t{0u}));
    CHECK(!perschar.force_spawn({}).valid() && perschar.force_spawn_async({}) == 0u && perschar.force_spawn_async(pc, 0u, -1) == 0u);
    CHECK(!perschar.set_model(uint32_t{0u}, mod_hash64) && !perschar.set_model(pc_hash, uint64_t{0u}));
    CHECK(!perschar.set_outfit(uint32_t{0u}, outfit_hash) && !perschar.set_outfit(pc_hash, uint32_t{0u}));

    CHECK(!propset.request(uint32_t{0u}) && !propset.has_loaded(uint32_t{0u}) && !propset.modify_objects(uint32_t{0u}));
    CHECK(!propset.add_for_vehicle({}, ps_hash) && !propset.add_for_vehicle(veh, uint32_t{0u}));
    CHECK(!propset.are_vehicle_prop_sets_loaded({}) && propset.num_vehicle_prop_sets({}) == 0);
    CHECK(!propset.vehicle_prop_set({}, 0).valid() && !propset.vehicle_prop_set(veh, -1).valid() && !propset.vehicle_prop_set(veh, 8).valid());
    CHECK(!propset.delete_prop_set({}) && propset.entities_from_prop_set({}, 0) == 0 && propset.entities_from_prop_set(ps, -1) == 0);
    CHECK(mock.calls.empty());
    return true;
}

bool test_wave11_animscene_hud_postfx_wrappers()
{
    MockHostState mock{};
    const vise_host_api_v1 api = mock.api();
    const AnimScene anim_scene(&api);
    const Hud hud(&api);
    const PostFx postfx(&api);

    const vise::NativeHandle ent = mock.ped_handle;
    const vise::NativeHandle guid = mock.thread_guid_handle;
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();

    // --- 1. AnimScene (`ANIMSCENE::`, 8 binary-verified 1.0.2.1 natives) ---
    const uint32_t scene_hash = joaat32("script@cutscene@intro_01");
    const uint32_t arch_hash = joaat32("breakout_stand_idle");

    CHECK(anim_scene.is_cutscene_playing());
    CHECK(mock.calls.back().hash == 0x5729033625EDA6F2ULL && mock.calls.back().arg_count == 0u);

    CHECK(anim_scene.create("script@cutscene@intro_01", 0xABCDULL, 7u, true, true) == 0x1122334455667788ULL);
    CHECK(mock.calls.back().hash == 0x6E60C14FB1196778ULL && mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == scene_hash && mock.calls.back().args[1] == 0xABCDULL);
    CHECK(mock.calls.back().args[2] == 7u && mock.calls.back().args[3] == 1u && mock.calls.back().args[4] == 1u);

    CHECK(anim_scene.can_create("script@cutscene@intro_01"));
    CHECK(mock.calls.back().hash == 0xEE566962A01B2640ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == scene_hash);

    CHECK(anim_scene.is_entity_playing(ent, 3u, guid));
    CHECK(mock.calls.back().hash == 0x44F20B4EC549384FULL && mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == ent.lo && mock.calls.back().args[1] == ent.hi);
    CHECK(mock.calls.back().args[2] == 3u && mock.calls.back().args[3] == guid.lo && mock.calls.back().args[4] == guid.hi);

    CHECK(anim_scene.take_ownership(99u) == 0x2233445566778899ULL);
    CHECK(mock.calls.back().hash == 0x873F10C9063A3585ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 99u);

    CHECK(anim_scene.find_scene_for_entity(ent) == 0x33445566778899AAULL);
    CHECK(mock.calls.back().hash == 0x9537FF710F2109A1ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == ent.lo && mock.calls.back().args[1] == ent.hi);

    CHECK(anim_scene.is_registered("script@cutscene@intro_01"));
    CHECK(mock.calls.back().hash == 0x900CAA52D9109732ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == scene_hash);

    CHECK(anim_scene.set_breakout_archetype(ent, "breakout_stand_idle") == 42);
    CHECK(mock.calls.back().hash == 0x9AA2150E664D5D1CULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == ent.lo && mock.calls.back().args[1] == ent.hi && mock.calls.back().args[2] == arch_hash);

    // --- 2. Hud (`HUD::`, 8 binary-verified 1.0.2.1 natives) ---
    const uint32_t color_hash = joaat32("COLOR_YELLOW");

    CHECK(hud.set_blip_scale(17, 1.5f));
    CHECK(mock.calls.back().hash == 0x84D05DA82C78BBE9ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 17u && mock.calls.back().args[1] == pack_f32(1.5f));

    CHECK(hud.set_blip_scale_2d(17, 1.25f, 2.0f));
    CHECK(mock.calls.back().hash == 0xD46FFD61197283D9ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == 17u && mock.calls.back().args[1] == pack_f32(1.25f) && mock.calls.back().args[2] == pack_f32(2.0f));

    CHECK(hud.set_radar_zoom(400));
    CHECK(mock.calls.back().hash == 0x43ACC5F135472E82ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 400u);

    CHECK(hud.set_radar_zoom_to_distance(250.5f));
    CHECK(mock.calls.back().hash == 0xF55FE44ED5868091ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == pack_f32(250.5f));

    const auto screen_pos = hud.screen_position_from_world({10.0f, -20.0f, 30.0f});
    CHECK(screen_pos.has_value());
    CHECK(approx(screen_pos->x, 0.42f) && approx(screen_pos->y, 0.68f) && screen_pos->status == 0);
    CHECK(mock.calls.back().hash == 0x710EF4BD4C637E9DULL && mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == detail::pack_f32_pair(10.0f, -20.0f));
    CHECK(mock.calls.back().args[1] == pack_f32(30.0f));

    const auto rgba = hud.color_from_name("COLOR_YELLOW");
    CHECK(rgba.has_value());
    CHECK(rgba->r == 255 && rgba->g == 128 && rgba->b == 64 && rgba->a == 200);
    CHECK(mock.calls.back().hash == 0x05064E36467E22D2ULL && mock.calls.back().arg_count == 5u && mock.calls.back().args[0] == color_hash);

    CHECK(hud.set_ui_state(2));
    CHECK(mock.calls.back().hash == 0xBCE56FD471D1867CULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 2u);

    CHECK(hud.set_ui_state_colour("COLOR_YELLOW"));
    CHECK(mock.calls.back().hash == 0x971B9E922E84EFBDULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == color_hash);

    // --- 3. PostFx (`GRAPHICS::` Timecycle & AnimPostFX, 14 binary-verified 1.0.2.1 natives) ---
    const uint32_t mod_hash = joaat32("tc_vice_sunset");
    const uint32_t tag_hash = joaat32("tag_camera");
    const uint32_t fx_hash = joaat32("CamPushInNeutral");

    CHECK(postfx.timecycle_modifier_index() == 9);
    CHECK(mock.calls.back().hash == 0x6C1D4C2C58FAC6BDULL && mock.calls.back().arg_count == 0u);

    // Unbound PostFx returns -1 for timecycle_modifier_index() without crashing
    CHECK(PostFx{}.timecycle_modifier_index() == -1);

    // Clamping to [0.0, 1.0]
    CHECK(postfx.set_atmosphere_timecycle_param("tc_vice_sunset", 2, 1.75f));
    CHECK(mock.calls.back().hash == 0x547E6D1C1BBD6D88ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == mod_hash && mock.calls.back().args[1] == 2u && mock.calls.back().args[2] == pack_f32(1.0f));
    CHECK(postfx.set_atmosphere_timecycle_param(mod_hash, 0, -0.5f));
    CHECK(mock.calls.back().args[2] == pack_f32(0.0f));

    CHECK(postfx.stop_all_by_tag("tag_camera"));
    CHECK(mock.calls.back().hash == 0xABE54678528B3DD5ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == tag_hash);

    CHECK(postfx.get_stack_hash("CamPushInNeutral") == 0xCAFE1234u);
    CHECK(mock.calls.back().hash == 0x6E0032647BD3336BULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == fx_hash);

    CHECK(postfx.preload("CamPushInNeutral"));
    CHECK(mock.calls.back().hash == 0xD4042B270C1FC6CDULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == fx_hash);

    CHECK(postfx.is_preloading("CamPushInNeutral"));
    CHECK(mock.calls.back().hash == 0x64792738A6157FF8ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == fx_hash);

    CHECK(postfx.release("CamPushInNeutral"));
    CHECK(mock.calls.back().hash == 0xDF7A164CC7262AF0ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == fx_hash);

    CHECK(postfx.set_strength("CamPushInNeutral", 0.65f));
    CHECK(mock.calls.back().hash == 0xA4D48DB9354B22D2ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == fx_hash && mock.calls.back().args[1] == pack_f32(0.65f));

    CHECK(postfx.set_transition_params("CamPushInNeutral", 0.25f, 0.5f, 1.0f, 2.0f, 0.75f));
    CHECK(mock.calls.back().hash == 0x51E810D95B44FFF6ULL && mock.calls.back().arg_count == 4u);
    CHECK(mock.calls.back().args[0] == fx_hash);
    CHECK(mock.calls.back().args[1] == detail::pack_f32_pair(0.25f, 0.5f));
    CHECK(mock.calls.back().args[2] == detail::pack_f32_pair(1.0f, 2.0f));
    CHECK(mock.calls.back().args[3] == pack_f32(0.75f));

    CHECK(postfx.set_user_potency("CamPushInNeutral", 1, 0.8f));
    CHECK(mock.calls.back().hash == 0xE923AD9F068D0F54ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == fx_hash && mock.calls.back().args[1] == 1u && mock.calls.back().args[2] == pack_f32(0.8f));

    CHECK(postfx.set_position("CamPushInNeutral", {100.0f, 200.0f, 5.0f}, 25.0f, true, false, true, false));
    CHECK(mock.calls.back().hash == 0x8D49840EF45D8215ULL && mock.calls.back().arg_count == 8u);
    CHECK(mock.calls.back().args[0] == fx_hash);
    CHECK(mock.calls.back().args[1] == detail::pack_f32_pair(100.0f, 200.0f));
    CHECK(mock.calls.back().args[2] == pack_f32(5.0f));
    CHECK(mock.calls.back().args[3] == pack_f32(25.0f));
    CHECK(mock.calls.back().args[4] == 1u && mock.calls.back().args[5] == 0u && mock.calls.back().args[6] == 1u && mock.calls.back().args[7] == 0u);

    CHECK(postfx.attach_volume("CamPushInNeutral", 55, 2));
    CHECK(mock.calls.back().hash == 0xBA6669384FF81113ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == fx_hash && mock.calls.back().args[1] == 55u && mock.calls.back().args[2] == 2u);

    CHECK(postfx.set_target_entity("CamPushInNeutral", ent));
    CHECK(mock.calls.back().hash == 0xE2CCA3D98906D13DULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == fx_hash && mock.calls.back().args[1] == ent.lo && mock.calls.back().args[2] == ent.hi);

    CHECK(postfx.suspend_updates(true));
    CHECK(mock.calls.back().hash == 0x36A2FD5E51462329ULL && mock.calls.back().arg_count == 1u && mock.calls.back().args[0] == 1u);

    // --- 4. Invalid-input guards (zero native calls) ---
    mock.clear();
    CHECK(anim_scene.create(uint32_t{0u}) == 0u && anim_scene.create("") == 0u);
    CHECK(!anim_scene.can_create(uint32_t{0u}) && !anim_scene.can_create(""));
    CHECK(!anim_scene.is_entity_playing({}));
    CHECK(anim_scene.take_ownership(0u) == 0u);
    CHECK(anim_scene.find_scene_for_entity({}) == 0u);
    CHECK(!anim_scene.is_registered(uint32_t{0u}) && !anim_scene.is_registered(""));
    CHECK(anim_scene.set_breakout_archetype({}, arch_hash) == 0 && anim_scene.set_breakout_archetype(ent, uint32_t{0u}) == 0);

    CHECK(!hud.set_blip_scale(0, 1.0f) && !hud.set_blip_scale(-1, 1.0f) && !hud.set_blip_scale(1, 0.0f) && !hud.set_blip_scale(1, kNan));
    CHECK(!hud.set_blip_scale_2d(0, 1.0f, 1.0f) && !hud.set_blip_scale_2d(1, 0.0f, 1.0f) && !hud.set_blip_scale_2d(1, 1.0f, -1.0f) && !hud.set_blip_scale_2d(1, kInf, 1.0f));
    CHECK(!hud.set_radar_zoom(-1));
    CHECK(!hud.set_radar_zoom_to_distance(-0.1f) && !hud.set_radar_zoom_to_distance(kNan));
    CHECK(!hud.screen_position_from_world({kNan, 0.0f, 0.0f}).has_value() && !hud.screen_position_from_world({0.0f, kInf, 0.0f}).has_value());
    CHECK(!hud.color_from_name(uint32_t{0u}).has_value() && !hud.color_from_name("").has_value());
    CHECK(!hud.set_ui_state(-1));
    CHECK(!hud.set_ui_state_colour(uint32_t{0u}) && !hud.set_ui_state_colour(""));

    CHECK(!postfx.set_atmosphere_timecycle_param(uint32_t{0u}, 0, 0.5f) && !postfx.set_atmosphere_timecycle_param(mod_hash, -1, 0.5f) && !postfx.set_atmosphere_timecycle_param(mod_hash, 0, kNan));
    CHECK(!postfx.stop_all_by_tag(uint32_t{0u}) && postfx.get_stack_hash(uint32_t{0u}) == 0u);
    CHECK(!postfx.preload(uint32_t{0u}) && !postfx.is_preloading(uint32_t{0u}) && !postfx.release(uint32_t{0u}));
    CHECK(!postfx.set_strength(uint32_t{0u}, 1.0f) && !postfx.set_strength(fx_hash, kNan) && !postfx.set_strength(fx_hash, kInf));
    CHECK(!postfx.set_transition_params(uint32_t{0u}, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f));
    CHECK(!postfx.set_transition_params(fx_hash, kNan, 0.0f, 0.0f, 0.0f, 1.0f));
    CHECK(!postfx.set_transition_params(fx_hash, 0.0f, 0.0f, 0.0f, kInf, 1.0f));
    CHECK(!postfx.set_transition_params(fx_hash, 0.0f, 0.0f, 0.0f, 0.0f, -0.5f));
    CHECK(!postfx.set_user_potency(uint32_t{0u}, 0, 1.0f) && !postfx.set_user_potency(fx_hash, -1, 1.0f) && !postfx.set_user_potency(fx_hash, 0, kNan));
    CHECK(!postfx.set_position(uint32_t{0u}, {0.0f, 0.0f, 0.0f}, 1.0f));
    CHECK(!postfx.set_position(fx_hash, {kNan, 0.0f, 0.0f}, 1.0f) && !postfx.set_position(fx_hash, {0.0f, 0.0f, 0.0f}, -1.0f) && !postfx.set_position(fx_hash, {0.0f, 0.0f, 0.0f}, kInf));
    CHECK(!postfx.attach_volume(uint32_t{0u}, 1, 0) && !postfx.attach_volume(fx_hash, 0, 0) && !postfx.attach_volume(fx_hash, 1, -1));
    CHECK(!postfx.set_target_entity(uint32_t{0u}, ent) && !postfx.set_target_entity(fx_hash, {}));
    CHECK(mock.calls.empty());
    return true;
}


bool test_wave12_audioscene_telemetry_ragdoll_wrappers()
{
    MockHostState mock{};
    const vise_host_api_v1 api = mock.api();
    const AudioScene audio_scene(&api);
    const Telemetry telemetry(&api);
    const Ragdoll ragdoll(&api);

    const vise::NativeHandle ped = mock.ped_handle;
    const vise::NativeHandle veh = mock.veh_handle;
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();

    // --- 1. AudioScene (`AUDIO::`, 9 binary-verified 1.0.2.1 natives) ---
    const uint32_t zone_hash = joaat32("AZ_VICE_BEACH_NIGHT");
    const uint32_t scene_hash = joaat32("CHASE_MIX_SCENE");
    const uint32_t mode_hash = joaat32("SCRIPT_AUDIO_MODE_HEIST");
    const uint32_t report_hash = joaat32("CRIME_STOLEN_VEHICLE");

    CHECK(audio_scene.set_ambient_zone_state("AZ_VICE_BEACH_NIGHT", true, true));
    CHECK(mock.calls.back().hash == 0xAFF7A1B9425F81A6ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == zone_hash && mock.calls.back().args[1] == 1u && mock.calls.back().args[2] == 1u);

    CHECK(audio_scene.start_scene("CHASE_MIX_SCENE", true));
    CHECK(mock.calls.back().hash == 0x3A047146DD236909ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == scene_hash && mock.calls.back().args[1] == 1u);

    CHECK(audio_scene.stop_scene("CHASE_MIX_SCENE"));
    CHECK(mock.calls.back().hash == 0xB73045758BE4BD10ULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == scene_hash);

    CHECK(audio_scene.set_script_audio_mode("SCRIPT_AUDIO_MODE_HEIST"));
    CHECK(mock.calls.back().hash == 0x9AAB62BB8D2F5ADEULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == mode_hash);

    CHECK(audio_scene.is_any_scripted_conversation_ongoing(true));
    CHECK(mock.calls.back().hash == 0xF9B42C6F01A39E88ULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 1u);

    CHECK(audio_scene.is_any_scripted_conversation_playing(false));
    CHECK(mock.calls.back().hash == 0x6BB86CE0A5ECA795ULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0u);

    CHECK(audio_scene.queue_law_report_vehicle_on_street(veh, ped, "CRIME_STOLEN_VEHICLE"));
    CHECK(mock.calls.back().hash == 0x45C3A922203A309EULL && mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == veh.lo && mock.calls.back().args[1] == veh.hi);
    CHECK(mock.calls.back().args[2] == ped.lo && mock.calls.back().args[3] == ped.hi);
    CHECK(mock.calls.back().args[4] == report_hash);

    CHECK(audio_scene.disable_ambient_police_reports());
    CHECK(mock.calls.back().hash == 0x1AED1E50F066E3A8ULL && mock.calls.back().arg_count == 0u);

    CHECK(audio_scene.is_scripted_car_radio_override_active());
    CHECK(mock.calls.back().hash == 0x621221D12B11A7C3ULL && mock.calls.back().arg_count == 0u);

    // --- 2. Telemetry (`MISC::_TELEMETRY_*`, 11 binary-verified 1.0.2.1 natives) ---
    const uint32_t evt_hash = joaat32("MOD_BENCHMARK_EVENT");
    const uint32_t gm_hash = joaat32("STORY_FREEROAM");
    const uint32_t ch_hash = joaat32("CHAPTER_01");
    const uint32_t flg_hash = joaat32("FLAG_SANDBOX_ACTIVE");
    const uint32_t dest_hash = joaat32("FAST_TRAVEL_LEONIDA_KEYS");

    CHECK(telemetry.create_event("MOD_BENCHMARK_EVENT") == 701u);
    CHECK(mock.calls.back().hash == 0x4B199C58F61C802AULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == evt_hash);

    CHECK(telemetry.send_event(701u, true));
    CHECK(mock.calls.back().hash == 0x629D2BBBEED19861ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 701u && mock.calls.back().args[1] == 1u);

    CHECK(telemetry.delete_event(701u));
    CHECK(mock.calls.back().hash == 0x92F2DD116F2B61B8ULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 701u);

    CHECK(telemetry.set_game_mode("STORY_FREEROAM"));
    CHECK(mock.calls.back().hash == 0x823DB679CC044A99ULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == gm_hash);

    CHECK(telemetry.set_chapter("CHAPTER_01"));
    CHECK(mock.calls.back().hash == 0xB925DED879B99E58ULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == ch_hash);

    CHECK(telemetry.complete_chapter("CHAPTER_01"));
    CHECK(mock.calls.back().hash == 0x5CA901F4BD03036EULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == ch_hash);

    CHECK(telemetry.get_script_flags() == 0x5A);
    CHECK(mock.calls.back().hash == 0x2538D1A96F333EA8ULL && mock.calls.back().arg_count == 0u);

    CHECK(telemetry.set_script_flags(0xA5u));
    CHECK(mock.calls.back().hash == 0xF307B174AC56920DULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 0xA5u);

    CHECK(telemetry.set_flag("FLAG_SANDBOX_ACTIVE", true));
    CHECK(mock.calls.back().hash == 0xD6AF14D882D375C4ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == flg_hash && mock.calls.back().args[1] == 1u);

    // Skipped cell +0x00 must be padded with 0, dest hash placed at +0x08
    CHECK(telemetry.fast_travel("FAST_TRAVEL_LEONIDA_KEYS"));
    CHECK(mock.calls.back().hash == 0x316D9E331851B805ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == 0u && mock.calls.back().args[1] == dest_hash);

    CHECK(telemetry.create_unique_id(12) == 0x9988776655443322ULL);
    CHECK(mock.calls.back().hash == 0x7BF16C28C4E2235DULL && mock.calls.back().arg_count == 1u);
    CHECK(mock.calls.back().args[0] == 12u);

    // --- 3. Ragdoll (`PED::*RAGDOLL*`, 10 binary-verified 1.0.2.1 natives) ---
    CHECK(ragdoll.is_ragdoll(ped));
    CHECK(mock.calls.back().hash == 0xA7E3A4AAB81B1688ULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi);

    RagdollParams params{};
    params.type_hash = Ragdoll::kTypeExplosion;
    params.min_time_ms = 500;
    params.max_time_ms = 2000;
    params.script_mode = 2;
    params.bone_or_explosion_param = 7u;
    params.source_entity = veh;
    CHECK(ragdoll.request(ped, params));
    CHECK(mock.calls.back().hash == 0x54B629567F80CD9AULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi);
    const auto* passed_params = reinterpret_cast<const RagdollParams*>(static_cast<std::uintptr_t>(mock.calls.back().args[2]));
    CHECK(passed_params == &params);
    CHECK(passed_params->type_hash == Ragdoll::kTypeExplosion && passed_params->min_time_ms == 500 &&
          passed_params->max_time_ms == 2000 && passed_params->script_mode == 2 &&
          passed_params->bone_or_explosion_param == 7u &&
          passed_params->source_entity.lo == veh.lo && passed_params->source_entity.hi == veh.hi);

    CHECK(ragdoll.request_script(ped, 250, 1000, 1));
    CHECK(mock.calls.back().hash == 0x54B629567F80CD9AULL && mock.calls.back().arg_count == 3u);

    // 21-bit mask clamping (high bits beyond 0x001FFFFF stripped)
    CHECK(ragdoll.set_blocking_flags(ped, 0xFF000005u));
    CHECK(mock.calls.back().hash == 0x988D727BD996A138ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi && mock.calls.back().args[2] == 0x00000005u);

    CHECK(ragdoll.clear_blocking_flags(ped, 0xFFFFFFFFu));
    CHECK(mock.calls.back().hash == 0x302FF5B42792EFE0ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[2] == Ragdoll::kBlockingFlagsMask);

    CHECK(ragdoll.set_disabled(ped, true));
    CHECK(mock.calls.back().hash == 0xAA6EFD3E734DAAC3ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi && mock.calls.back().args[2] == 1u);

    CHECK(ragdoll.set_on_collision(ped, false));
    CHECK(mock.calls.back().hash == 0x12D28EC456982957ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi && mock.calls.back().args[2] == 0u);

    CHECK(ragdoll.set_bone_scale(ped, 11, {1.25f, 0.75f, 2.0f}));
    CHECK(mock.calls.back().hash == 0x703C39E53E856B33ULL && mock.calls.back().arg_count == 5u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi && mock.calls.back().args[2] == 11u);
    CHECK(mock.calls.back().args[3] == detail::pack_f32_pair(1.25f, 0.75f));
    CHECK(mock.calls.back().args[4] == pack_f32(2.0f));

    CHECK(ragdoll.set_suppress_low_lod(ped, true));
    CHECK(mock.calls.back().hash == 0x295DD86469A6A4C9ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi && mock.calls.back().args[2] == 1u);

    CHECK(ragdoll.is_timer_active(ped));
    CHECK(mock.calls.back().hash == 0x65E43BCA5614451FULL && mock.calls.back().arg_count == 2u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi);

    CHECK(ragdoll.set_corpse_friction(ped, 0.85f));
    CHECK(mock.calls.back().hash == 0x8794E410D8CADCC5ULL && mock.calls.back().arg_count == 3u);
    CHECK(mock.calls.back().args[0] == ped.lo && mock.calls.back().args[1] == ped.hi && mock.calls.back().args[2] == pack_f32(0.85f));

    // Unbound wrappers fail safely without crashing
    CHECK(!AudioScene{}.is_scripted_car_radio_override_active());
    CHECK(Telemetry{}.get_script_flags() == 0);
    CHECK(!Ragdoll{}.is_ragdoll(ped));

    // --- 4. Invalid-input guards (zero native calls) ---
    mock.clear();
    CHECK(!audio_scene.set_ambient_zone_state(uint32_t{0u}, true) && !audio_scene.set_ambient_zone_state("", true));
    CHECK(!audio_scene.start_scene(uint32_t{0u}) && !audio_scene.start_scene(""));
    CHECK(!audio_scene.stop_scene(uint32_t{0u}) && !audio_scene.stop_scene(""));
    CHECK(!audio_scene.set_script_audio_mode(uint32_t{0u}) && !audio_scene.set_script_audio_mode(""));
    CHECK(!audio_scene.queue_law_report_vehicle_on_street({}, ped, report_hash));
    CHECK(!audio_scene.queue_law_report_vehicle_on_street(veh, {}, report_hash));
    CHECK(!audio_scene.queue_law_report_vehicle_on_street(veh, ped, uint32_t{0u}));
    CHECK(!audio_scene.queue_law_report_vehicle_on_street(veh, ped, ""));

    CHECK(telemetry.create_event(uint32_t{0u}) == 0u && telemetry.create_event("") == 0u);
    CHECK(!telemetry.send_event(0u) && !telemetry.delete_event(0u));
    CHECK(!telemetry.set_game_mode(uint32_t{0u}) && !telemetry.set_game_mode(""));
    CHECK(!telemetry.set_chapter(uint32_t{0u}) && !telemetry.set_chapter(""));
    CHECK(!telemetry.complete_chapter(uint32_t{0u}) && !telemetry.complete_chapter(""));
    CHECK(!telemetry.set_flag(uint32_t{0u}, true) && !telemetry.set_flag("", true));
    CHECK(!telemetry.fast_travel(uint32_t{0u}) && !telemetry.fast_travel(""));
    CHECK(telemetry.create_unique_id(-1) == 0u);

    CHECK(!ragdoll.is_ragdoll({}));
    RagdollParams bad_type{};
    bad_type.type_hash = 0u;
    CHECK(!ragdoll.request({}, params) && !ragdoll.request(ped, bad_type));
    CHECK(!ragdoll.request_script(ped, -1, 100) && !ragdoll.request_script(ped, 500, 100));
    CHECK(!ragdoll.set_blocking_flags({}, 1u) && !ragdoll.set_blocking_flags(ped, 0u) && !ragdoll.set_blocking_flags(ped, 0xFFE00000u));
    CHECK(!ragdoll.clear_blocking_flags({}, 1u) && !ragdoll.clear_blocking_flags(ped, 0u) && !ragdoll.clear_blocking_flags(ped, 0xFFE00000u));
    CHECK(!ragdoll.set_disabled({}, true) && !ragdoll.set_on_collision({}, true));
    CHECK(!ragdoll.set_bone_scale({}, 0, {1.0f, 1.0f, 1.0f}) && !ragdoll.set_bone_scale(ped, -1, {1.0f, 1.0f, 1.0f}));
    CHECK(!ragdoll.set_bone_scale(ped, 0, {0.0f, 1.0f, 1.0f}) && !ragdoll.set_bone_scale(ped, 0, {1.0f, -1.0f, 1.0f}));
    CHECK(!ragdoll.set_bone_scale(ped, 0, {kNan, 1.0f, 1.0f}) && !ragdoll.set_bone_scale(ped, 0, {1.0f, 1.0f, kInf}));
    CHECK(!ragdoll.set_suppress_low_lod({}, true) && !ragdoll.is_timer_active({}));
    CHECK(!ragdoll.set_corpse_friction({}, 0.5f) && !ragdoll.set_corpse_friction(ped, -0.1f) &&
          !ragdoll.set_corpse_friction(ped, kNan) && !ragdoll.set_corpse_friction(ped, kInf));
    CHECK(mock.calls.empty());
    return true;
}

} // namespace

int main()
{
    if (!test_runtime_hashes_and_alignment())
        return 1;
    if (!test_native_invoker())
        return 1;
    if (!test_entity_wrapper())
        return 1;
    if (!test_player_wrapper())
        return 1;
    if (!test_vehicle_wrapper())
        return 1;
    if (!test_ped_and_task_wrappers())
        return 1;
    if (!test_camera_wrapper())
        return 1;
    if (!test_weapon_wrapper())
        return 1;
    if (!test_world_wrapper())
        return 1;
    if (!test_protagonist_wrapper())
        return 1;
    if (!test_fire_wrapper())
        return 1;
    if (!test_audio_wrapper())
        return 1;
    if (!test_object_wrapper())
        return 1;
    if (!test_graphics_wrapper())
        return 1;
    if (!test_map_and_streaming_wrappers())
        return 1;
    if (!test_inventory_wrapper())
        return 1;
    if (!test_clock_weather_and_water_wrappers())
        return 1;
    if (!test_population_and_ped_groups_wrappers())
        return 1;
    if (!test_pathfind_and_zones_wrappers())
        return 1;
    if (!test_freecam_and_timescale_helpers())
        return 1;
    if (!test_blips_safe_entity_and_ground_z_helpers())
        return 1;
    if (!test_wave9_law_path_interior_wrappers())
        return 1;
    if (!test_wave10_script_perschar_propset_wrappers())
        return 1;
    if (!test_wave11_animscene_hud_postfx_wrappers())
        return 1;
    if (!test_wave12_audioscene_telemetry_ragdoll_wrappers())
        return 1;

    std::printf("vise_sdk_game_helpers_tests: all checks passed\n");
    return 0;
}
