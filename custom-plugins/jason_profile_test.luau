--!strict
-- 犯罪侧写锁定菜单（杰森 / 露西亚各一组：锁定开关 + 等级 -1 / +1）
-- 用法：复制到 <Runner>/bin/scripts/ 下，F4 → 扩展与自定义菜单 → 犯罪侧写
--
-- lock  = ADD_EVENT 事件逐档转换，6 步内没到位就兜底 SET_VALUE，然后读回校验
-- 等级  = 只改“目标档位”，锁定开启后会立刻按新目标重新转换
--
-- 说明：自定义菜单 ABI 只有 action / toggle 两种行，没有真正的分组标题，
--       所以“杰森犯罪侧写 / 露西亚犯罪侧写”用不执行任何操作的动作行充当标题。
--       Irredeemable（无可救药）已从可选档位里移除；读到时仍能识别并往轻的方向转。
local ui = require("game_ui")
local MenuBridge = require("menu_bridge")

local NATIVE_GET_LEVEL = "PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_LEVEL"
local NATIVE_SET_VALUE = "PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_VALUE"
local NATIVE_GET_CONDITION = "PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_CONDITION"
local NATIVE_SET_CONDITION = "PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_CONDITION"
local NATIVE_ADD_EVENT = "PLAYER::_ADD_STORY_CHARACTER_TEMPERAMENT_EVENT"

-- 转换事件方向：SEVERE = 往更重，LIGHTER = 往更轻（从 Violent 出发用 FROM_VIOLENT）。
local EVENT_SEVERE = 0x5BF31C91
local EVENT_LIGHTER = 0xA03E7082
local EVENT_FROM_VIOLENT = 0x6D9937B9
local NULL_HANDLE = string.rep("\0", 16)

local STEP_INTERVAL = 1.5   -- 两次转换事件之间等多久
local MAX_EVENT_STEPS = 6   -- 事件转换最多试几步，之后兜底写分数
local RECHECK_INTERVAL = 1.0 -- 锁定状态下多久复查一次

-- 游戏枚举 -> 档位索引（1 = 最轻，5 = 最重）。6（无记录）没有映射。
-- 索引 5 只用于识别“当前比可选档位更重”，不会出现在选档里。
local TIER_BY_ENUM: { [number]: number } = {
    [7] = 1,
    [5] = 2,
    [4] = 3,
    [2] = 4,
    [1] = 5,
    [0] = 5,
    [-1] = 5,
}

local RANK_LABELS = {
    "1 级 专业 (Professional)",
    "2 级 老练 (Hardened)",
    "3 级 暴力 (Violent)",
    "4 级 精神病态 (Psycho)",
    [5] = "无可救药 (Irredeemable，不可选)",
}

-- 可选档位表：score 是 SET_VALUE 写入的分数。
local TIERS = {
    { index = 1, score = 0.0 },
    { index = 2, score = -26.0 },
    { index = 3, score = -56.0 },
    { index = 4, score = -85.0 },
}

-- 角色 key：Jason = 0x257E5BAC，Lucia = 0x2FE5AF54
local CHARS = {
    { id = "jason", name = "杰森", key = 0x257E5BAC, target = 3 },
    { id = "lucia", name = "露西亚", key = 0x2FE5AF54, target = 3 },
}

-- ---------------------------------------------------------------------------
-- 1. 日志 / 原生调用（原生只能在 tick 线程里调）
-- ---------------------------------------------------------------------------

local function log(msg: string)
    vise.log("[犯罪侧写] " .. msg)
end

local function toast(msg: string)
    log(msg)
    -- notice(kind, title, body)：文本要放 body，放 title 只会显示标题
    ui.notice("toast", "", msg)
end

local function call(name: string, sig: string, ...: any): (boolean, any)
    return pcall(vise.native.call, name, sig, ...)
end

local function read_level(key: number): number?
    local ok, value = call(NATIVE_GET_LEVEL, "u32->i32", key)
    if not ok then
        log("读取失败: " .. tostring(value))
        return nil
    end
    if type(value) ~= "number" then
        log("读取返回类型异常: " .. type(value))
        return nil
    end
    return value
end

local function write_value(key: number, level_index: number): boolean
    local tier = TIERS[level_index]
    if tier == nil then
        return false
    end
    local ok, err = call(NATIVE_SET_VALUE, "u32,f32->", key, tier.score)
    if not ok then
        log("写入失败: " .. tostring(err))
        return false
    end
    return true
end

local function read_condition(key: number): number?
    local ok, value = call(NATIVE_GET_CONDITION, "i32->i32", key)
    if not ok or type(value) ~= "number" then
        return nil
    end
    return value
end

local function fire_event(key: number, action: number): (boolean, string)
    local ok, err = call(NATIVE_ADD_EVENT, "i32,i32,h->", key, action, NULL_HANDLE)
    if not ok then
        local text = tostring(err)
        log("转换事件失败: " .. text)
        -- 去掉 pcall 附带的 "脚本:行号: " 前缀，只留 VISE / 引擎的错误文本
        local clean = string.gsub(text, "^.-:%d+: ", "")
        return false, clean
    end
    return true, ""
end

local function describe(level: number): string
    local mapped = TIER_BY_ENUM[level]
    if mapped == nil then
        return string.format("枚举 %d（未知 / 无记录）", level)
    end
    return string.format("枚举 %d → %s", level, RANK_LABELS[mapped])
end

local function level_label(index: number): string
    return RANK_LABELS[index]
end

-- ---------------------------------------------------------------------------
-- 2. 菜单
-- ---------------------------------------------------------------------------

local bridge = MenuBridge.new()
local page = bridge:add_menu("jason_profile", "犯罪侧写", "杰森 / 露西亚 犯罪侧写锁定（测试）")

local clock = 0.0

local function toggle_id(c: any): string
    return "lock_" .. c.id
end

local function reset_lock_state(c: any)
    c.steps = 0
    c.stall = 0
    c.flipped = false
    c.reset_sent = false
    c.fallback = false
    c.reported = false
end

local function stop_lock(c: any, reason: string?)
    c.locked = false
    reset_lock_state(c)
    page:set_toggle(toggle_id(c), false)
    if reason ~= nil then
        toast(c.name .. "：" .. reason)
    end
end

local function arm_lock(c: any, delay: number)
    reset_lock_state(c)
    c.due = clock + delay
end

-- 条件只在读到 3 时重置一次，避免每次转换都覆盖游戏状态。
local function reset_condition_if_needed(c: any)
    if c.reset_sent then
        return
    end
    local cond = read_condition(c.key)
    if cond == 3 then
        c.reset_sent = true
        local ok = call(NATIVE_SET_CONDITION, "i32,i32->", c.key, 0)
        if not ok then
            log(c.name .. "：条件重置失败")
        end
    end
end

local function lock_tick(c: any)
    if not c.locked or clock < c.due then
        return
    end
    c.due = clock + RECHECK_INTERVAL

    local level = read_level(c.key)
    if level == nil then
        return
    end
    local mapped = TIER_BY_ENUM[level]
    if mapped == nil then
        stop_lock(c, string.format("未知枚举 %d，已停止锁定", level))
        return
    end

    if mapped == c.target then
        if not c.reported then
            c.reported = true
            toast(c.name .. "：已锁定为 " .. level_label(c.target))
        end
        c.steps = 0
        c.stall = 0
        c.flipped = false
        c.fallback = false
        return
    end

    if c.fallback then
        stop_lock(c, "游戏没有接受该档位，已停止锁定")
        return
    end

    reset_condition_if_needed(c)

    -- 方向：目标比当前重就走 SEVERE，否则走轻的方向。
    local heavier = c.target > mapped
    if c.flipped then
        heavier = not heavier
    end
    if mapped == c.last_mapped then
        c.stall += 1
    else
        c.stall = 0
        c.last_mapped = mapped
    end
    if c.stall >= 2 and not c.flipped then
        c.flipped = true
        c.stall = 0
        heavier = not heavier
        toast(c.name .. "：转换方向没有明显效果，翻转一次")
    end

    local action = EVENT_LIGHTER
    if heavier then
        action = EVENT_SEVERE
    elseif mapped == 4 then
        action = EVENT_FROM_VIOLENT
    end

    local sent, event_error = fire_event(c.key, action)
    if not sent then
        -- 事件通道不可用时不直接停锁：先兜底写一次分数，读写通道还能用就继续
        if write_value(c.key, c.target) then
            c.fallback = true
            c.steps = 0
            c.due = clock + STEP_INTERVAL
            toast(c.name .. "：转换事件不可用（" .. string.sub(event_error, 1, 96) .. "），已改为直接写入分数")
            return
        end
        stop_lock(c, "转换事件与写入都失败，已停止锁定")
        return
    end
    c.steps += 1

    if c.steps >= MAX_EVENT_STEPS then
        if write_value(c.key, c.target) then
            c.fallback = true
            c.steps = 0
            c.due = clock + STEP_INTERVAL
            toast(c.name .. "：事件转换未生效，已直接写入分数")
        else
            stop_lock(c, "写入分数失败，已停止锁定")
        end
        return
    end

    c.due = clock + STEP_INTERVAL
end

-- ---------------------------------------------------------------------------
-- 3. 菜单行：每个角色 = 标题 + 锁定开关 + 等级 -1 / +1
-- ---------------------------------------------------------------------------

local function update_labels(c: any)
    page:set_label(toggle_id(c), string.format("锁定侧写（目标 %s）", level_label(c.target)))
    page:set_label("dec_" .. c.id, string.format("等级 -1（当前 %s）", level_label(c.target)))
    page:set_label("inc_" .. c.id, string.format("等级 +1（当前 %s）", level_label(c.target)))
end

local function change_target(c: any, delta: number)
    c.target = c.target + delta
    if c.target < 1 then
        c.target = #TIERS
    elseif c.target > #TIERS then
        c.target = 1
    end
    update_labels(c)
    if c.locked then
        arm_lock(c, 0.2)
        toast(c.name .. "：锁定目标已改为 " .. level_label(c.target))
    end
    bridge:sync(false)
end

for _, c in ipairs(CHARS) do
    -- 标题行：ABI 没有分组控件，用不执行操作的动作行充当
    page:add_action("hdr_" .. c.id, c.name .. "犯罪侧写", "", function() end)

    page:add_toggle(toggle_id(c), "锁定侧写（目标 " .. level_label(c.target) .. "）",
        "开启后持续把侧写维持在目标档：先走 ADD_EVENT，6 步不到位就兜底写分数", false,
        function(on: boolean)
            c.locked = on
            if on then
                arm_lock(c, 0.2)
                toast(c.name .. "：锁定已开启 → " .. level_label(c.target))
            else
                reset_lock_state(c)
                toast(c.name .. "：锁定已关闭")
            end
        end)

    page:add_action("dec_" .. c.id, "等级 -1（当前 " .. level_label(c.target) .. "）",
        "把锁定目标下调一档（1 ↔ 4 循环）", function()
            change_target(c, -1)
        end)

    page:add_action("inc_" .. c.id, "等级 +1（当前 " .. level_label(c.target) .. "）",
        "把锁定目标上调一档（4 ↔ 1 循环）", function()
            change_target(c, 1)
        end)
end

bridge:sync(true)

-- ---------------------------------------------------------------------------
-- 4. 每 tick：收命令、跑两个角色的锁定
-- ---------------------------------------------------------------------------

vise.on_tick(function(dt: number)
    clock += dt
    bridge:poll() -- 收点击 / 开关；回调就在 poll 里同步执行
    bridge:sync(false)

    for _, c in ipairs(CHARS) do
        lock_tick(c)
    end
end)
