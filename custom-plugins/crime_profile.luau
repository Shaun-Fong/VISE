-- VISE 自定义插件：犯罪侧写锁定（story character temperament lock）
--
-- 作用：把露西亚 / 杰森的“犯罪侧写”档位锁定在 5 档中的任意一档。
-- 参考旧版 scripthook-vi 的 cheat_crime 模块（事件 + 回读 + 兜底的闭环），
-- 但全部走 VISE 1.0.2.1 的原生调用，不写内存。
--
-- 安装：把本文件复制到游戏目录的 scripts/ 下（vise-luau 会自动加载，
--       改完保存即热重载）。菜单入口：F4 → 扩展与自定义菜单 → 犯罪侧写。
--
-- 注意：
--   * 仅供单人模式使用；联机环境下脚本也会运行，风险自负。
--   * 原生调用全部在 vise.on_tick 里执行（VISE 要求脚本 tick 线程）。
--   * 转换是“慢流程”：每一步 1.5 秒、最多 6 步，失败会自动停止锁定。
--
-- 参考示例：scripts/examples/photo_mode_director.luau（menu_bridge + on_tick 结构）。

local MenuBridge = require("menu_bridge")

-- ---------------------------------------------------------------------------
-- 1. 常量：原生名、档位、角色 key
-- ---------------------------------------------------------------------------

local NATIVE_GET_LEVEL = "PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_LEVEL"
local NATIVE_SET_VALUE = "PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_VALUE"
local NATIVE_GET_CONDITION = "PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_CONDITION"
local NATIVE_SET_CONDITION = "PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_CONDITION"
local NATIVE_ADD_EVENT = "PLAYER::_ADD_STORY_CHARACTER_TEMPERAMENT_EVENT"

-- 事件参数里的实体句柄按 ABI 是 16 字节原始字符串；全 0 表示空实体。
local NULL_HANDLE = string.rep("\0", 16)

-- 游戏枚举 -> 档位索引（1 = 最轻，5 = 最重）。6（无记录）没有映射。
local TIER_BY_ENUM: { [number]: number } = {
    [7] = 1,
    [5] = 2,
    [4] = 3,
    [2] = 4,
    [1] = 5,
    [0] = 5,
    [-1] = 5,
}

-- 档位表：enum 是游戏枚举，score 是 SET_VALUE 兜底时写入的分数。
local TIERS = {
    { index = 1, enum = 7, score = 0.0, label = "1 级 专业 (Professional)" },
    { index = 2, enum = 5, score = -26.0, label = "2 级 老练 (Hardened)" },
    { index = 3, enum = 4, score = -56.0, label = "3 级 暴力 (Violent)" },
    { index = 4, enum = 2, score = -85.0, label = "4 级 精神病态 (Psycho)" },
    { index = 5, enum = 0, score = -1000.0, label = "5 级 无可救药 (Irredeemable)" },
}

local CHAR_LIST = {
    { id = "lucia", key = 0x2FE5AF54, name = "露西亚" },
    { id = "jason", key = 0x257E5BAC, name = "杰森" },
}

local ACTION_LIGHTER = 0xA03E7082
local ACTION_FROM_VIOLENT = 0x6D9937B9
local ACTION_SEVERE = 0x5BF31C91

local STEP_WAIT_S = 1.5
local MAX_STEPS = 6
local RECHECK_S = 5.0
local STATUS_POLL_S = 1.0
local MENU_SYNC_S = 0.25

-- ---------------------------------------------------------------------------
-- 2. 原生调用封装（全部只允许在 tick 线程里调用）
-- ---------------------------------------------------------------------------

local function call_native(name: string, sig: string, ...: any): (boolean, any)
    return pcall(vise.native.call, name, sig, ...)
end

local function clamp(v: number, lo: number, hi: number): number
    if v < lo then
        return lo
    end
    if v > hi then
        return hi
    end
    return v
end

local function read_level(key: number): number?
    local ok, value = call_native(NATIVE_GET_LEVEL, "u32->i32", key)
    if not ok or type(value) ~= "number" then
        return nil
    end
    return value
end

local function write_value(key: number, score: number): boolean
    local ok = call_native(NATIVE_SET_VALUE, "u32,f32->", key, score)
    return ok
end

local function fire_event(key: number, action: number): boolean
    local ok = call_native(NATIVE_ADD_EVENT, "i32,i32,h->", key, action, NULL_HANDLE)
    return ok
end

local function tier_of_enum(level: number): number?
    return TIER_BY_ENUM[level]
end

-- ---------------------------------------------------------------------------
-- 3. 持久化状态
-- ---------------------------------------------------------------------------

local function load_bool(key: string, fallback: boolean): boolean
    local v = vise.storage.get(key)
    return if type(v) == "boolean" then v else fallback
end

local function load_int(key: string, fallback: number, lo: number, hi: number): number
    local v = vise.storage.get(key)
    if type(v) == "number" and v == v then
        return math.floor(clamp(v, lo, hi))
    end
    return fallback
end

-- 运行时状态（不持久化 busy/steps 这类进行中的转换）。
local state: { [string]: any } = {}
for _, ch in ipairs(CHAR_LIST) do
    local enabled = load_bool("lock." .. ch.id, false)
    local target = load_int("target." .. ch.id, 3, 1, #TIERS)
    state[ch.id] = {
        enabled = enabled,
        target = target,
        level = nil, -- 最近一次读到的游戏枚举
        mapped = nil, -- 档位索引
        busy = false,
        steps = 0,
        due = 0.0,
        prev_mapped = nil,
        stall = 0,
        flipped = false,
        reset_sent = false,
        fallback = false,
        reported = false,
        started_target = nil,
    }
end

local now_s = 0.0
local toast_text: string? = nil
local toast_until = 0.0
local hud_lines: { string } = {}

local function show_toast(message: string, duration_s: number?)
    toast_text = message
    toast_until = now_s + (duration_s or 2.5)
    vise.log("[犯罪侧写] " .. message)
end

local function tier_label(index: number): string
    local tier = TIERS[index]
    return if tier ~= nil then tier.label else "未知"
end

-- ---------------------------------------------------------------------------
-- 4. vise-menu 自定义菜单
-- ---------------------------------------------------------------------------

local bridge = MenuBridge.new()
local page = bridge:add_menu(
    "crime_profile",
    "犯罪侧写",
    "锁定露西亚/杰森的犯罪侧写档位（story character temperament）。仅供单人模式；参考 PS5 菜单的事件+回读流程。"
)

-- 热重载：menu_bridge 的共享页面按 id 只保留第一次注册的页面，重载后把
-- 旧页面替换成新页面，否则菜单会沿用旧标签和旧开关状态。
for i, shared_page in ipairs(bridge._shared) do
    if shared_page.id == page.id and shared_page ~= page then
        bridge._shared[i] = page
    end
end

local function status_label(ch: { [string]: any }): string
    local st = state[ch.id]
    local text = ch.name .. "："
    if st.mapped ~= nil then
        text = text .. tier_label(st.mapped) .. string.format("（枚举 %d）", st.level)
    elseif st.level ~= nil then
        text = text .. string.format("未知枚举 %d", st.level)
    else
        text = text .. "尚未读取"
    end
    if st.enabled then
        text = text .. " · 锁定中"
        if st.busy and st.steps > 0 then
            text = text .. string.format(" %d/%d", st.steps, MAX_STEPS)
        end
    end
    return text
end

local function sync_menu()
    for _, ch in ipairs(CHAR_LIST) do
        local st = state[ch.id]
        page:set_toggle(ch.id .. "_lock", st.enabled == true)
        page:set_label(ch.id .. "_status", status_label(ch))
    end
end

local function reset_attempt(st: { [string]: any })
    st.busy = true
    st.steps = 0
    st.prev_mapped = nil
    st.stall = 0
    st.flipped = false
    st.reset_sent = false
    st.fallback = false
    st.reported = false
    st.started_target = st.target
    st.due = now_s
end

local function set_lock(ch: { [string]: any }, enabled: boolean)
    local st = state[ch.id]
    if enabled then
        if st.target == nil then
            st.target = 3
        end
        st.enabled = true
        vise.storage.set("lock." .. ch.id, true)
        reset_attempt(st)
        show_toast(ch.name .. "：开始锁定为 " .. tier_label(st.target))
    else
        st.enabled = false
        st.busy = false
        vise.storage.set("lock." .. ch.id, false)
        show_toast(ch.name .. "：已解除锁定")
    end
    sync_menu()
end

local function set_target(ch: { [string]: any }, tier_index: number)
    local st = state[ch.id]
    st.target = clamp(math.floor(tier_index), 1, #TIERS)
    vise.storage.set("target." .. ch.id, st.target)
    if not st.enabled then
        set_lock(ch, true)
    else
        reset_attempt(st)
        show_toast(ch.name .. "：目标改为 " .. tier_label(st.target))
        sync_menu()
    end
end

local function refresh_status()
    if not vise.native.available() then
        return
    end
    for _, ch in ipairs(CHAR_LIST) do
        local st = state[ch.id]
        local level = read_level(ch.key)
        if level ~= nil then
            st.level = level
            st.mapped = tier_of_enum(level)
        end
    end
    sync_menu()
end

for _, ch in ipairs(CHAR_LIST) do
    page:add_action(
        ch.id .. "_status",
        ch.name .. "：读取中…",
        "读取游戏内当前犯罪侧写档位；点击刷新。",
        function()
            refresh_status()
        end
    )
    page:add_toggle(
        ch.id .. "_lock",
        "锁定" .. ch.name .. "侧写",
        "开启后持续把该角色的犯罪侧写锁定在所选档位；关闭即停止。",
        state[ch.id].enabled == true,
        function(on: boolean)
            set_lock(ch, on)
        end
    )
    for _, tier in ipairs(TIERS) do
        page:add_action(
            ch.id .. "_tier_" .. tier.index,
            "设为 " .. tier.label,
            string.format("把目标档位设为 %s（枚举 %d，兜底分数 %.0f）。", tier.label, tier.enum, tier.score),
            function()
                set_target(ch, tier.index)
            end
        )
    end
    page:add_action(
        ch.id .. "_clear",
        "解除" .. ch.name .. "锁定",
        "立即停止该角色的侧写锁定（不影响游戏内当前档位）。",
        function()
            set_lock(ch, false)
        end
    )
end

page:add_action("refresh_all", "刷新两侧写状态", "重新读取露西亚和杰森的当前档位。", function()
    refresh_status()
end)
page:add_action("clear_all", "解除全部锁定", "停止所有角色的侧写锁定。", function()
    for _, ch in ipairs(CHAR_LIST) do
        if state[ch.id].enabled then
            set_lock(ch, false)
        end
    end
end)

sync_menu()
bridge:sync(true)

-- ---------------------------------------------------------------------------
-- 5. 侧写转换状态机（参考 cheat_crime 的闭环流程）
-- ---------------------------------------------------------------------------

local function step_character(ch: { [string]: any }, st: { [string]: any })
    if not st.enabled or st.target == nil then
        return
    end
    if not st.busy or now_s < st.due then
        return
    end

    local level = read_level(ch.key)
    if level == nil then
        st.enabled = false
        st.busy = false
        show_toast(ch.name .. "：读取侧写失败，已停止锁定")
        return
    end
    st.level = level
    st.mapped = tier_of_enum(level)

    -- 已到位：每 5 秒复查一次，游戏剧情/区域切换把档位改掉时自动再拉回来。
    if st.mapped ~= nil and st.mapped == st.target then
        if not st.reported then
            st.reported = true
            show_toast(ch.name .. "：已锁定为 " .. tier_label(st.target))
        end
        st.steps = 0
        st.fallback = false
        st.busy = true
        st.due = now_s + RECHECK_S
        return
    end

    st.reported = false

    -- 未知枚举（例如 6 = 无记录）：不要瞎写，直接停。
    if st.mapped == nil then
        st.enabled = false
        st.busy = false
        show_toast(ch.name .. string.format("：未知侧写枚举 %d，已停止锁定", level))
        return
    end

    -- 6 步还没到位，或者已经兜底过一次：写分数 → 回读；仍不对就放弃。
    if st.steps >= MAX_STEPS or st.fallback then
        if not st.fallback then
            if not write_value(ch.key, TIERS[st.target].score) then
                st.enabled = false
                st.busy = false
                show_toast(ch.name .. "：写入分数失败，已停止锁定")
                return
            end
            st.fallback = true
            st.due = now_s + STEP_WAIT_S
            return
        end
        st.enabled = false
        st.busy = false
        show_toast(ch.name .. "：游戏没有接受该档位，已停止锁定")
        return
    end

    -- 停滞检测：连续两步没有朝目标方向推进，就把事件方向翻转一次。
    if st.steps > 0 and st.prev_mapped ~= nil then
        local progressed
        if st.target > st.prev_mapped then
            progressed = st.mapped > st.prev_mapped
        else
            progressed = st.mapped < st.prev_mapped
        end
        st.stall = if progressed then 0 else st.stall + 1
        if st.stall >= 2 and not st.flipped then
            st.flipped = true
            st.stall = 0
            vise.log("[犯罪侧写] " .. ch.name .. "：事件方向无效，翻转一次")
        end
    end
    st.prev_mapped = st.mapped

    -- 转换条件值 3 时只重置一次，避免每一步都把游戏拉回基础档。
    if not st.reset_sent then
        local ok, condition = call_native(NATIVE_GET_CONDITION, "i32->i32", ch.key)
        if ok and condition == 3 then
            call_native(NATIVE_SET_CONDITION, "i32,i32->", ch.key, 0)
            st.reset_sent = true
        end
    end

    local heavier = st.target > st.mapped
    if st.flipped then
        heavier = not heavier
    end
    local action
    if heavier then
        action = ACTION_SEVERE
    elseif level == 4 then
        action = ACTION_FROM_VIOLENT
    else
        action = ACTION_LIGHTER
    end

    if not fire_event(ch.key, action) then
        st.enabled = false
        st.busy = false
        show_toast(ch.name .. "：转换事件调用失败，已停止锁定")
        return
    end
    st.steps += 1
    st.due = now_s + STEP_WAIT_S
    if st.steps == 1 then
        show_toast(ch.name .. "：转换中…", 2.0)
    end
end

-- ---------------------------------------------------------------------------
-- 6. HUD 状态条（只在有锁定时显示；渲染线程只读状态，不调原生）
-- ---------------------------------------------------------------------------

vise.ui.on_hud(function()
    if #hud_lines == 0 then
        return
    end
    local x, y, w = 24.0, 24.0, 420.0
    local h = 12.0 + #hud_lines * 20.0
    vise.ui.draw_rect(x, y, w, h, 0.06, 0.05, 0.10, 0.84, 6.0)
    vise.ui.draw_rect(x, y, 3.0, h, 0.95, 0.55, 0.25, 0.96, 1.5)
    local line_y = y + 9.0
    for _, line in ipairs(hud_lines) do
        vise.ui.draw_text(x + 12.0, line_y, line, 0.95, 0.95, 0.98, 1.0)
        line_y += 20.0
    end
end)

-- ---------------------------------------------------------------------------
-- 7. 主 tick 循环（所有原生调用都在这里）
-- ---------------------------------------------------------------------------

local status_poll_accum = 0.0
local menu_sync_accum = 0.0

vise.on_tick(function(dt: number)
    local safe_dt = if dt > 0.0 and dt < 0.25 then dt else (1.0 / 60.0)
    now_s += safe_dt

    -- 处理自定义菜单的点击/开关。
    bridge:poll()
    menu_sync_accum += safe_dt
    if bridge:is_dirty() and menu_sync_accum >= MENU_SYNC_S then
        menu_sync_accum = 0.0
        bridge:sync(false)
    end

    if not vise.native.available() then
        hud_lines = {}
        return
    end

    -- 状态栏：2 Hz 读取一次档位。
    status_poll_accum += safe_dt
    if status_poll_accum >= STATUS_POLL_S then
        status_poll_accum = 0.0
        refresh_status()
    end

    -- 两个角色各自步进一次状态机。
    for _, ch in ipairs(CHAR_LIST) do
        step_character(ch, state[ch.id])
    end

    -- 构建 HUD 行（只在有锁定时显示）。
    local lines: { string } = {}
    for _, ch in ipairs(CHAR_LIST) do
        local st = state[ch.id]
        if st.enabled then
            local text = ch.name .. "：" .. tier_label(st.target)
            if st.busy and st.steps > 0 and not st.fallback then
                text = text .. string.format("（转换 %d/%d）", st.steps, MAX_STEPS)
            elseif st.fallback then
                text = text .. "（兜底写入，回读中）"
            else
                text = text .. "（锁定中）"
            end
            table.insert(lines, text)
        end
    end
    if toast_text ~= nil and now_s < toast_until then
        table.insert(lines, toast_text)
    end
    hud_lines = lines
end)

-- ---------------------------------------------------------------------------
-- 8. 启动日志
-- ---------------------------------------------------------------------------

sync_menu()
bridge:sync(true)

-- 上次退出时还在锁定的角色，启动时重新进入转换流程。
for _, ch in ipairs(CHAR_LIST) do
    local st = state[ch.id]
    if st.enabled then
        reset_attempt(st)
        st.due = now_s + 2.0 -- 刚加载时等两秒，避开读档/加载画面
    end
end

if vise.native.available() then
    refresh_status()
    vise.log("[犯罪侧写] 已就绪：F4 → 扩展与自定义菜单 → 犯罪侧写")
else
    vise.log("[犯罪侧写] 当前为离线环境，原生不可用；功能将在游戏内启用")
end
