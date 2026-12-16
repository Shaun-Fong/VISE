# custom-plugins

自用 / 实验性插件目录。**不参与主仓库构建，也不会被打进 runner 包**，产物需要手动复制到游戏的 `plugins/`（或 `scripts/`）下使用。

## player_state.hpp — 玩家状态底层支持库（header-only）

给其他 `.asi` / 工具复用的一套只读状态判定，全部走 1.0.2.1 已逆向原生，不写游戏内存。

```cpp
#include "player_state.hpp"

vise_ps::Reader reader(host);      // host = vise_host_api_v1*，在 VISE_PLUGIN_ENTRY 里拿
vise_ps::PlayerState st;
if (reader.poll(st)) {             // 只能在 tick 线程调用
    vise::Host(host).log(VISE_LOG_INFO, st.describe().c_str());
}
```

接口约定：

- `vise_ps::Reader(host)` / `bind(host)` / `poll(st)` / `last_error()`；`poll` 返回 `false` 时 `st.valid = false`，原因在中文错误串里。0.17.20 起另有 `poll_phone(st)`：只读手机相关信号并返回是否成功，供 `advance_control` 每帧快速切换手机状态，不读载具/瞄准/交互等其它原生。
- `vise_ps::Entity { std::uint64_t lo, hi; }`：**1.0.2.1 的实体参数是 16 字节（两个 qword），不是 32 位脚本句柄**。反汇编里每个吃实体的原生都是 `vmovups xmm0,[args]` 一次拷 16 字节再解析（`PLAYER_PED_ID` 也返回 16 字节），所以库内部按两个 qword 原样收发；只传 32 位会让第二个 qword 变成 0 / 残留值，谓词结果全是错的（之前“角色明明活着却显示死亡”就是这个原因）。
- `vise_ps::PlayerState`：`ped`、`vehicle`（`Entity`，`valid()` 判断有没有）、`vehicle_class`（`GET_VEHICLE_CLASS` 原值，eVehicleClass）、`vehicle_model`（`GET_ENTITY_MODEL` 的 64 位模型哈希）、`vehicle_kind`（`Ground` / `Aircraft` / `Boat` / `Unknown` / `None`）、`flags`（稳定的位掩码）、`interaction`（当前交互 / 拾取目标，`Entity`）、`describe()`（中文一行）。
- 手机字段：`phone_active`（`_IS_PED_MOBILE_PHONE_ACTIVE`，举起瞬间）、`phone_state`（`_GET_MOBILE_PHONE_STATE_FOR_PED`，界面打开时实测 9）、`phone_task_running`（`PED::IS_PED_RUNNING_MOBILE_PHONE_TASK`，第二参数 FALSE，手机拿在手上，锁定/未锁定都为真；0.17.16 起）、`phone_task_loose`（同一原生第二参数 TRUE 的宽松结果，仅诊断；0.17.17 起）、`phone_cam_active`（`MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED`，手机相机激活；0.17.17 起）、`phone_mode`（`MOBILE::_GET_PLAYER_MOBILE_PHONE_MODE`，0..2，仅诊断；0.17.17 起）、`phone_prop_held`（0.17.18 起；手持或搬运实体模型 == 手机模型）、`phone_model`（`MOBILE::_GET_MOBILE_PHONE_MODEL_FOR_PED`）、`held_model`（`GET_ENTITY_MODEL(_GET_CURRENTLY_HELD_ENTITY)`）、`carried_model`（`GET_ENTITY_MODEL(_GET_FIRST_ENTITY_PED_IS_CARRYING)`，后三个是 64 位模型哈希，只用于得到 `phone_prop_held`）；`phone_in_use()` 为 phone_task_running / phone_cam_active / phone_prop_held / phone_active / phone_state > 0 取或，phone_mode、phone_task_loose 与三个原始模型字段不参与判定；`phone_table_active()` 直接返回 `phone_in_use()`；旧的 `phone_lock_mode()`（步行 + 锁定 + 搬运）0.17.18 已移除。0.17.20 起完整 `poll` 与快速 `poll_phone` 共用手机字段读取逻辑；调用方仍每 0.15 秒调用完整 `poll` 来更新载具/瞄准/菜单等全部状态和诊断字符串，`poll_phone` 只供每帧手机预判。
- 位掩码 `vise_ps::PFlag`：步行、在载具、冲刺、跳跃、下落、攀爬、游泳、下潜、水下、跳伞、布娃娃、死亡、失能、持枪、瞄准、锁定、战斗、近战、潜行（动作模式）、进掩体、掩体瞄准、搬运、跳车、坐姿。新增状态只加位，不改旧位。

当前覆盖的状态与依据（`site/data/natives-index.json`）：

| 状态 | 原生 |
| --- | --- |
| 步行 / 载具 | `PLAYER_PED_ID` → `GET_VEHICLE_PED_IS_USING` / `IS_PED_IN_ANY_VEHICLE` / `IS_PED_SITTING_IN_ANY_VEHICLE` |
| 载具大类 | `GET_VEHICLE_CLASS`（eVehicleClass：14 = 船，15 = 直升机，16 = 飞机，其余按地面）；0.17.15 起飞机/直升机另用 64 位模型哈希调 `IS_THIS_MODEL_A_PLANE` / `IS_THIS_MODEL_A_HELI` 判断，战斗机等 eVehicleClass=MILITARY/新类也归 `Aircraft`，谓词失败时仍回退类号 |
| 手机 | `MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE`、`MOBILE::_GET_MOBILE_PHONE_STATE_FOR_PED`、`PED::IS_PED_RUNNING_MOBILE_PHONE_TASK`（0.17.16 起；第二参数 `FALSE`）、`MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED`（0.17.17 起，参与状态判定）、`MOBILE::_GET_PLAYER_MOBILE_PHONE_MODE`（0.17.17 起，仅诊断；同一手机任务的 TRUE 宽松结果也仅诊断）、`MOBILE::_GET_MOBILE_PHONE_MODEL_FOR_PED` + `PED::_GET_CURRENTLY_HELD_ENTITY` / `PED::_GET_FIRST_ENTITY_PED_IS_CARRYING` + `ENTITY::GET_ENTITY_MODEL`（0.17.18 起，手机道具模型匹配，参与状态判定） |
| 冲刺 / 跳跃 / 下落 / 攀爬 | `TASK::IS_PED_SPRINTING`、`PED::IS_PED_JUMPING`、`PED::IS_PED_FALLING`、`PED::IS_PED_CLIMBING` |
| 游泳 / 下潜 / 水下 | `PED::IS_PED_SWIMMING`、`PED::IS_PED_DIVING`、`PED::IS_PED_SWIMMING_UNDER_WATER` |
| 跳伞 / 布娃娃 / 死亡 / 失能 | `PED::IS_PED_IN_PARACHUTE_FREE_FALL`、`PED::IS_PED_RAGDOLL`、`PED::IS_PED_DEAD_OR_DYING`、`PED::IS_PED_INCAPACITATED` |
| 持枪 / 瞄准 / 锁定 / 战斗 / 近战 | `PED::IS_PED_ARMED`、`PED::_IS_PED_AIMING`、`PED::_IS_PED_TARGETTING_ANYTHING`、`PED::IS_PED_IN_COMBAT`、`PED::IS_PED_IN_MELEE_COMBAT` |
| 潜行 / 进掩体 / 掩体瞄准 | `PED::IS_PED_USING_ACTION_MODE`、`PED::IS_PED_GOING_INTO_COVER`、`PED::IS_PED_AIMING_FROM_COVER` |
| 搬运 / 跳车 | `ENTITY::_GET_IS_CARRYING_SOMETHING`、`PED::IS_PED_JUMPING_OUT_OF_VEHICLE` |
| 交互 / 拾取目标 | `ENTITY::_GET_ENTITY_PED_IS_INTERACTING_WITH` |

`player_state_probe.asi` 是这套库的实机校验器：F4 → 扩展与自定义菜单 → 玩家状态，勾选「每秒打印状态」后每 0.5 秒写一行 `玩家状态: … | ped=0x<lo><hi>` 到 `vise.log`；「打印一次」立即输出；「诊断原始值」打印 `PLAYER_PED_ID` 的两个 qword、`ENTITY_HEALTH` 以及几个谓词的原始返回，用来确认实体 id 是否被正确解析（血量应是正常数值而不是 0 / 垃圾）。配合 larp 的透视面板逐项对照即可校准（尤其是潜行、掩体、交互目标这几项）。

构建：`cmake --build build-zhc/custom-plugins --config Release --target player_state_probe_asi`，产物直接落在本目录。

## advance_control.asi — 高级控制（输入屏蔽，实验）

打开菜单里的【高级控制】开关后，在游戏进程内挂钩键鼠与手柄读取：

- 启动器（larp、Victory 等）的键鼠映射、鼠标镜头读不到输入；
- 游戏自己的键盘、鼠标（Raw Input）和手柄（XInput）输入全部失效；
- VISE 菜单（`vise-menu.asi`）、`vise_core.dll` 和本插件自己的读取按**调用方模块**放行，所以 F4 热键、菜单导航和调试日志都正常。

图标替换跟随【开启高级控制】，没有单独的开关（早期的【屏蔽启动器按键图标】、0.17.0 之前的【图标替换测试】都已退役）：启动器（如 vodka）在游戏镜像里把“影片地址构建函数”的指针槽（`1.0.2.1`：`0x0062F3388`）换成自己的 detour，游戏加载按键提示影片（`platform_xbsx.input_icons.*`）时把影片换成自己重画的键帽 / PS 图标。本插件在入口接管同一个槽：**高级控制关** → 原样接力启动器，一个字节都不动；**高级控制开** → 接力启动器（或镜像 `+0x001A30040` 兜底）拿到影片字节后改写，按**当前有效状态**（0.17.17 起就是 `ac_keymap::state()`，与输入绑定同源，不再单独按 phone UI/world_ready/g_menu_open 提前判断；手机拿在手上（手机 UI 打开、拿出手机；0.17.16 起用 IS_PED_RUNNING_MOBILE_PHONE_TASK，0.17.17 起加 _IS_CELL_CAM_ACTIVE_FOR_PED，0.17.18 起加“手持/搬运实体模型 == 手机模型”的手机道具信号） → `[phone]`，启动主菜单/菜单打开 → `[menu]`，游戏内按 keymap 状态）取按钮绑定的键名，读 `advance_control\icon\<键名>.png` 就地替换并生成 `vise_test..._<键>` 变体类（重定向按状态选类），没放图或该状态没绑定的按钮保持原版 Xbox 图标。**已经画在屏幕上的提示不会自己重画**，要等界面重新加载图标影片（比如退出设置再进）。0.17.4 起还会把槽里原来那个函数本身也 MinHook 住（游戏提前缓存了函数指针时也能拦住）；启动器后装钩子覆盖指针槽时插件每秒检查一次并重新接管；卸载时把槽恢复成接管前的值并摘钩。不是 `1.0.2.1` 或 prologue 不匹配时跳过接管并在 `vise.log` 说明，不影响输入屏蔽。

另外带四个相机开关【关闭步行摄像机自动回正】【关闭地面载具摄像机自动回正】【关闭飞机摄像机自动回正】【关闭船/潜艇摄像机自动回正】，**默认全开**（也就是默认关掉回正）：在 `0x00B69900`（文档里的 `auto_centre_update`）返回后，把朝向 / 俯仰按回调用前的值、输出向量写成 `{朝向, 俯仰, 0, 0}`，并把四个回正弹簧整体复位（`+0x48`/`+0x64` 置 0，`+0x80` 置朝向、`+0x9C` 置俯仰；每个 0x1C 字节弹簧的 `+0x00` 当前值、`+0x04` 速度、`+0x10` 目标值、`+0x18` 比例分别写 `value / 0 / value / 1.0`），最后 `+0x178` 置 0。**只清速度是不够的**：载具跟随相机每帧都会按弹簧的“目标值”重新积分，所以必须连目标值一起写成当前角度（larp / vodka `hold_auto_center` 的做法）。四个开关共用一个钩子，detour 每帧按上下文选对应开关；上下文由 tick 线程每 0.25 秒从 ECS 内存读一次：`LOCAL_PLAYER` → 本地 `CPed*` → `+0x9C` 实体句柄 → 0x47 号组件 `flags & 0x20` / `+0x898` 载具指针（兜底 0x46 号组件 `+0xDB2` bit0 / `+0xDA0`），再读 `CVehicle+0x20 → CVehicleModelInfo*` 的 `+0x1DC` 模型类型位掩码：`0x62` 判为飞机/直升机，`0x0E00` 判为船/潜艇，其余是地面载具（和 vodka `classify_driver_seat` 一致）。ECS 读不到时才退回 `PLAYER_PED_ID` + `IS_PED_IN_ANY_VEHICLE`（这台机器上的原生即使坐在车里也返回步行，所以只作兜底；兜底路径分不出飞机/船，一律按地面载具）。detour 只读原子变量（调用点持相机自旋锁，不能调原生）。第一次判定成功会打 `相机: 步行/载具判定改用 ECS 内存（LOCAL_PLAYER + 模型类型）` 和 `相机: ECS 诊断 player=… handle=… comp47=… flags=… veh=… model_type=0x… -> 飞机`，上下文切换时打 `相机: 上下文 = 飞机（换开关后立即生效）`，`debug=1` 时每 2 秒打 `相机: 最近 2 秒按住 步行 N / 地面载具 N / 飞机 N / 船 N（开关 …，上下文=…）`。注意 `+0xE8` 是“输出向量”的**指针**（原函数入口 `mov rax,[rsi+0xE8]; vmovaps [rax],xmm0`），回写必须写指针目标，`+0xF0` 才是内联的 4 个 float 副本——把 `+0xE8` 当内联数组写会把指针覆盖成两个 float 的位模式，下一帧直接 0xC0000005。

紧急关闭：**Ctrl+Alt+Shift+F12**，或重新打开菜单把开关关掉。开关状态写入 `.asi` 同目录的 `advance_control.ini`（`enabled` / `debug` / `icon_block` / `camera_walk_disable` / `camera_ground_disable` / `camera_air_disable` / `camera_boat_disable`）。`icon_block` 是兼容键、**跟随** `enabled`，单独改它不生效；`icon_test` / `icon_test_inplace` / `icon_test_keep_original` / `icon_test_image` / `icon_test_cell` 这五个键 0.17.0 起不再读取（留着也不会生效）。`debug` 默认 0（没写也是 0），只有明确写 `debug=1` 才输出日志并写诊断 txt / trace / 输入影片 dump。

0.17.0 起插件生成的文件统一放进 `.asi` 同目录的 `advance_control\` 文件夹：`keymap.ini`（按键映射）、`icon\<键名>.png`（按键图标）、`advance_control-keymap.txt`（仅 `debug=1` 的诊断）、`advance_control-original-icons.gfx`（原版图标功能缓存，始终保留）、`advance_control-input_icons*.gfx`（仅 `debug=1` 的影片 dump）、`advance_control-trace.txt`（仅 `debug=1` 的 trace）。

图标影片是**在 UI 加载时读进内存**的，之后通常留在内存里给各界面复用；插件只改写“之后重新加载”的那一份。`vise.log` 里 `图标: 图标影片请求示例 kind=… name=…` 和 `图标: 本窗口影片请求 图标=N 其它=M` 能看出游戏有没有重新请求。每个按钮的映射结果会写成 `按键图标: platform_xbsx.input_icons.Main_Button_3 (on_foot) -> 按钮 X -> 键 R -> icon\R.png 32x32`，没图时是 `… (on_foot) -> 按钮 X -> 键 R，但 …\advance_control\icon\ 里没有 R.png（保持原版图标）`。`debug=1` 时诊断文件 `advance_control\advance_control-keymap.txt` 里还有六组行可以一眼定位：`icon: hook=…`（有没有接管指针槽）、`icon_keys[menu]: X=E(有) A=Space(缺) …`（方括号是当前有效状态，每个按钮要的是哪个键的图、在不在）、`icon_class: …`（影片里真实的图标类名）、`icon_map: …`（游戏真的来要影片以后每个图标类的映射结果，带状态）。要稳的 A/B：`enabled=0` 启动看启动器美术，`enabled=1` 重启看换成你的图。接管成功一定有 `图标: 检测到启动器图标钩子 …已接管指针槽`。0.17.10 起诊断文件还新增 `gameui:` 行（状态 toast 的 GameUI 桥定位/发送计数）。0.17.19 起新增 `icon_flow:`（按 keymap 状态累计 `req`/`build`/`getdef`/`hit`/`miss` 以及 `getdef_all`/`hit_all`/`miss_all`）和 `icon_event:`（最近 8 条带本地时间的图标流程事件），用于核对图标请求、按状态新建变体和 `getDefinition` 类查询分别发生在哪个状态；`icon_keys` 只是当前状态的配置，游戏已经缓存并画在屏幕上的旧影片不会因此改变。

| 文件 | 说明 |
|---|---|
| `../advance_control/` | 仓库根目录：高级控制插件的全部源码（`advance_control.cpp`、`advance_abc.hpp`、测试图片、专门说明见 `advance_control/README.md`） |
| `third_party/minhook/` | MinHook（BSD-2-Clause，x64 API 钩子） |
| `advance_control.asi` | 构建产物（x64） |

### 构建

```powershell
cmake -S custom-plugins -B build-zhc/custom-plugins -G "Visual Studio 18 2026" -A x64
cmake --build build-zhc/custom-plugins --config Release
```

产物会直接写到 `custom-plugins/advance_control.asi`（同一条命令也会重建 `crime_profile.asi`）。

### 安装

1. 把 `custom-plugins/advance_control.asi` 复制到游戏的 `plugins/` 目录；
2. 启动游戏，按 **F4** → **扩展与自定义菜单 → 高级控制**；
3. 第一次加载默认：输入屏蔽关闭、四个相机开关都打开；打开输入屏蔽后立即生效（图标替换同时启用），`vise.log` 里出现 `输入钩子已安装（键鼠 5/5，手柄 3/4）` 和 `高级控制已开启` 即成功。

### 菜单

```
高级控制
  开启高级控制
  关闭步行摄像机自动回正
  关闭地面载具摄像机自动回正
  关闭飞机摄像机自动回正
  关闭船/潜艇摄像机自动回正
  热重载按键绑定（keymap.ini）
```

- `开启高级控制`：开关；打开后所有非白名单调用方的键盘 / 鼠标 / 手柄读取都被屏蔽，关闭立即恢复；开关状态会记住（`advance_control.ini`）。**同时启用按键图标替换**：游戏加载 `platform_xbsx.input_icons.*` 时插件接力启动器拿到影片字节，按当前有效状态（0.17.17 起就是 `ac_keymap::state()`，与输入绑定同源；手机拿在手上（手机 UI 打开、拿出手机；0.17.16 起用 IS_PED_RUNNING_MOBILE_PHONE_TASK，0.17.17 起加 _IS_CELL_CAM_ACTIVE_FOR_PED，0.17.18 起加“手持/搬运实体模型 == 手机模型”的手机道具信号） → `[phone]`，启动主菜单/菜单打开 → `[menu]`，游戏内按 keymap 状态）取按钮绑定的键，把图标换成 `advance_control\icon\<键名>.png`（一个按钮在该状态只取第一条绑定，没图或没绑定就保持原版 Xbox 图标）；关闭时影片请求原样交给启动器。日志 `图标: 已屏蔽启动器的按键图标…` / `图标: 已恢复启动器的按键图标`，以及每个图标的 `按键图标: … (<状态>) -> 按钮 X -> 键 R -> icon\R.png`（没放图时是 `… 里没有 R.png（保持原版图标）`）。找不到 `1.0.2.1` 的镜像或 prologue 不匹配时不影响输入屏蔽，图标部分自动跳过。
- `关闭步行摄像机自动回正` / `关闭地面载具摄像机自动回正` / `关闭飞机摄像机自动回正` / `关闭船/潜艇摄像机自动回正`：开关，默认全开；步行、地面、飞机、船四类互不影响，按 ECS 判定的上下文各走各的。打开时无法装钩子（不是 1.0.2.1、prologue 不匹配）会在 `vise.log` 说明原因并自动弹回关闭。
- `热重载按键绑定（keymap.ini）`：动作行，点一下立即重读 `advance_control\keymap.ini`（或 `.asi` 同目录的 `keymap.ini` / `advance_control-keymap.ini`）并打印 “按键映射: 已加载 keymap.ini，共 N 条绑定”；平时改完文件存盘，插件也会每秒检查一次文件时间自动重载，不用重启游戏。
- 状态提示（0.17.10，0.17.14 加映射状态前缀）：菜单里的只读状态行已移除。插件在 tick 线程每 0.15 秒采样玩家状态，在算出当前映射状态后把玩家状态文字（`compact_player_state`，例如 `步行 冲刺 瞄准`，最多 6 个状态位 + 载具类别）和 keymap.ini 段名（`on_foot` / `menu` / `phone` 等；`ac_keymap::state_key()`，越界为 `unknown`）拼成 `[<段名>] 状态：<文字>`（例如 `[on_foot] 状态：步行 冲刺`、`[phone] 状态：步行 锁定 搬运`），映射状态或文字任一变化时用 VISE GameUI 的 toast 提示（与 `GameUI.notice("toast", ...)` 同一个 `vise_gameui_api_v1.notice_show`，kind = TOAST）；第一次采样只作基线；0.17.17 起新状态 toast 发送后取消上一条状态 toast，快速切换时不残留旧状态。插件直接在当前进程的 `vise_core.dll` 数据节里定位并校验已初始化的 GameUI 表，不依赖 Luau、不改 core；找不到时不弹 toast，只在 `debug=1` 时记一条日志；`gameui:` 诊断行给出 `api/available/toasts/fails`。
- 菜单里不再放「重新安装钩子」「紧急关闭」两行：钩子安装失败时打开开关会自动重试；紧急恢复用热键 **Ctrl+Alt+Shift+F12**（仍然有效）。

### 按键映射（0.12.0，keymap.ini）

把 `keymap.template.ini` 复制到 `.asi` 同目录的 `advance_control\` 文件夹并改名 `keymap.ini` 即可（模板里每个格子都有用户自己的注释）；也认 `.asi` 同目录的 `keymap.ini` / `advance_control-keymap.ini`。映射只在**高级控制打开**时生效：屏蔽会把其它启动器/键盘输入挡掉，XInput 交给游戏的是这张表合成的按键，所以“屏蔽打开 = 强制用本 mod 的映射”；高级控制关闭时完全不干预，走原生键盘/手柄（钩子仍装着，只用来读真实按键状态，F4 菜单照常）。左值是 Xbox 手柄键（状态段里还可写摇杆方向 `LSUp` 等），右值是键盘 / 鼠标键，**逗号分隔表示多个键都映射到同一个手柄键**（例如 `A = Space, Enter`）；按钮留空 = 沿用回退表，摇杆方向留空 = 沿回退链最后用 `[sticks]` 兜底，`none` = 该状态下显式不映射。

- 十一个状态各一张**完整**表：`[on_foot] [aiming] [melee] [vehicle_land] [vehicle_air] [bicycle] [swimming] [parachute] [menu] [phone] [radio]`；`[vehicle_land]` 同时管汽车、摩托、船、潜水艇。状态按 ECS（载具类别 / 座位 / 游泳 / 伞 / 瞄准 / 近战）判定，多个条件同时满足时优先级 `phone（手机拿在手上：手机 UI 打开、拿出手机；0.17.16 起用 IS_PED_RUNNING_MOBILE_PHONE_TASK，0.17.17 起加 _IS_CELL_CAM_ACTIVE_FOR_PED，0.17.18 起加“手持/搬运实体模型 == 手机模型”的手机道具信号，沿用 [phone]）> menu（游戏菜单，0.17.11 起读 HUD 屏幕表）> radio（0.17.21：按住 DpadLeft 进入电台操作/电台菜单，仅从 on_foot / vehicle_land / vehicle_air / swimming / parachute 进入）> parachute > swimming > bicycle > vehicle_air > vehicle_land > aiming > melee > on_foot`；坐在载具里时瞄准 / 近战不单独算状态，仍用载具那张表。手机 UI 打开时（0.17.7 起）用 phone home 对象注册/注销钩子判断；0.17.16 起手机拿在手上以 `PED::IS_PED_RUNNING_MOBILE_PHONE_TASK` 为主，取消锁定、关闭界面后仍拿着手机也算，旧的 `phone_active` / `phone_state` 继续保留。0.17.18 起，移除 0.17.14~0.17.17 的 `kTargeting` / `PlayerState::phone_lock_mode()`（步行 + 锁定 + 搬运）推测：它会把普通“搬运 + 瞄准”误判成手机，切到 `[phone]` 后 LT 不再是 Mouse2，锁定消失又切回 on_foot，造成 150ms 级往返。现在 `phone_in_use()` 还包含 `phone_prop_held`：比较 `MOBILE::_GET_MOBILE_PHONE_MODEL_FOR_PED`（1.0.2.1 hash `0xC9C4698B309482AE`）与 `GET_ENTITY_MODEL(_GET_CURRENTLY_HELD_ENTITY)` / `GET_ENTITY_MODEL(_GET_FIRST_ENTITY_PED_IS_CARRYING)` 的模型，任一匹配即保持 `[phone]`，不依赖瞄准标志；原始模型字段只写诊断。0.17.16 起，手机拿在手上改用 `PED::IS_PED_RUNNING_MOBILE_PHONE_TASK`（第二参数 `FALSE`）识别，取消锁定、手机界面关闭后 `phone_ui_open()` 已为 0、`phone_state` 也为 0 时仍为 1；`phone_in_use()` 因而不再只表示“界面开着”。0.17.17 起，手机拿在手上再加入 `MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED`（hash `0xE2EB7E2EB1B8BA6C`，签名 `Ped->BOOL`，手机相机 / AI爽窥激活时为真），`phone_in_use()` 对 phone_task_running、phone_cam_active、phone_prop_held、phone_active、phone_state > 0 取或；`_GET_PLAYER_MOBILE_PHONE_MODE` 与同一手机任务的 TRUE 宽松结果只写诊断。图标有效状态与输入绑定同源，直接取 `ac_keymap::state()`。0.17.20 起 `on_tick()` 每帧用 `fast_phone_active()` 做手机快速探测（`phone_ui_open()` 或只读手机信号的 `Reader::poll_phone()`），与当前映射状态不一致时立即完整采样并切表，不再等 0.15 秒轮询；完整状态仍每 0.15 秒采一次。0.17.23 起暂停/商店菜单屏幕（HUD Screen Table 的 `PauseMenu`/`ShopMenu`）也在 `on_tick()` 每帧做出现/隐藏边缘快检，屏幕状态变化或 F4 菜单遮住/露出时立即完整采样并切表，避免设置菜单等页面的按键图标按进入菜单前的状态生成。`[menu]`（0.14.0，0.17.11 增强）覆盖启动器主菜单、游戏内暂停菜单和商店界面：0.17.11 起另直接读取游戏 HUD Screen Table 的 `ShopMenu`/`PauseMenu` 可见性（GTA VI 1.0.2.1，全部只读校验、不调用游戏函数；读不到则回退旧判据），旧的“系统光标可见 + 前台窗口属于本进程 + 光标在窗口矩形内”及相机停滞 >700ms / ECS 读不到玩家仍作后备。启动器把鼠标左键当成手柄 A，屏蔽打开后点鼠标不会进游戏，可以在 `[menu]` 里写 `A = Enter` 用键盘确认。某段没写时按模板注释回退：`[aiming]`/`[melee]`/`[swimming]`/`[parachute]` 用 `[on_foot]`，`[bicycle]` 用 `[vehicle_land]`；`[phone]` 用 `[on_foot]`；`[menu]` 不回退。0.17.25 起 `on_tick()` 每帧还读取游戏 Out-of-Play 暂停/前端标志（front end active / user pause / menu pause / system pause / extra pause / modal，任一非零即菜单显式信号），地图/暂停界面不用等 HUD Shop/Pause 屏幕可见或相机停滞；诊断 `gmenu:` 行新增 `oop` 掩码。
- **电台状态（0.17.21）**：在 `on_foot` / `vehicle_land` / `vehicle_air` / `swimming` / `parachute` 里按住 DpadLeft（按下边沿）切到第十一张表 `[radio]`，松开退出；该状态没有固定回退表，没写的键沿用进入前基态。`DpadLeft` 始终沿用基态（切进去不改它的键），`View`/`Menu` 在电台状态始终不映射；其余按钮（含 LB/RB 切电台）写进 `[radio]` 即逐键覆盖。这个判断只看 DpadLeft 是否按住，不检测游戏电台界面是否真的可见。0.17.22 起，电台状态且 VISE 菜单未打开时，只对 `vise-menu.asi` 调用方屏蔽 LB/RB 读取（`vise_xinput_get_raw_state` / 放行的 `XInputGetState` 清 `0x0300`，`SDL_GetGamepadButton` 对 SDL 肩键 9/10 返回 false），避免按住 DpadLeft 时按默认的 RB+DpadLeft / LB+DpadRight 切台键误呼出 VISE 菜单；游戏本体读到的 LB/RB 不受影响，F4 打开菜单后下一次 tick 恢复。
- **生效时机**：0.12.5 起默认 `virtual_pad=1` —— 映射表加载后，插件从游戏启动第一帧就把 0 号手柄报成“已连接”，游戏初始化输入时一定绑得上，所以**【开启高级控制】可以进游戏后再开关**（开着喂映射表、关掉喂中立状态），不用重启；关掉时其它键盘/手柄输入完全透传。若 ini 里 `virtual_pad=0`，则退回旧行为：必须带着高级控制已打开进游戏（`enabled=1`），中途再开不生效。摇杆 Y 方向按本作实测是**正值 = 上（前进 / 抬头）**、负值 = 下。
- 左右摇杆有全局 `[sticks]` 兜底（`LSUp/LSDown/LSLeft/LSRight/RSUp/RSDown/RSLeft/RSRight`），每个状态段也能写同名方向来覆盖（0.17.8 起）：留空沿状态回退链继承，链里都没写才用 `[sticks]`；写 `none` 会关闭该方向（不再用全局兜底）。摇杆按下（`LS`/`RS` 键）仍写在状态表里；`RS` 是右摇杆按下（R3），右摇杆四向是 `RSUp`/`RSDown`/`RSLeft`/`RSRight`。`[radio]` 的四向覆盖同样逐方向生效（0.17.22 菜单保护前，误呼出 VISE 菜单会把状态抢到 `[menu]`，自定义右摇杆看起来就像没生效、只剩全局 `[sticks]`）。0.17.24 起电台状态里摇杆方向（含继承与全局 `[sticks]`）占用的键优先：同名键不再触发任何按钮（`DpadLeft` 继续沿用基态保持电台，例外），所以 `[vehicle_land]` 的 W/S 即使同时是 `RT/LT`，在 `[radio]` 写成 `RSUp/RSDown` 后按 W/S 也只推右摇杆；诊断 `bind:` 会在被占用的键后标 `(摇杆占用)`，`stat:`、图标按键跳过它。键盘是数字量，按下即满偏（±32767）、松开回中；`LT`/`RT` 按下即满值 255。
- `[mouse]`（0.12.6）：`RightStick=1` 时鼠标位移驱动右摇杆，`Sensitivity` 百分比调灵敏度（100 ≈ 20 像素/帧打满），`InvertY=1` 反转上下；鼠标按键仍写在状态表（`Mouse1`-`Mouse5`）。`[analog]`（0.12.6）：`LT=1`/`RT=1` 让扳机按住后按 `RampMs`（默认 250 ms）渐压到 255、松开按 `ReleaseMs` 回位，适合油门/刹车。**原生 1:1 瞄准**（0.13.0）：`NativeAim=1` 时 hook 游戏每帧的 `look_pull`（`0x00E4E3D0`），函数返回后按相机缩放把 `鼠标计数 × AimSensitivity`（默认 0.0015 弧度/计数）加进 heading/pitch，绕开摇杆量化与死区；0.13.1 起水平/垂直分开（`AimSensitivityX`/`AimSensitivityY`）；只在高级控制打开时注入，`RightStick` 与 `NativeAim` 不要同时开。**鼠标左右键**（0.13.2/0.13.3）：游戏的鼠标读数走 `GameInput.dll`（exe 静态导入 `GameInputCreate`），XInput 与 raw input 钩子都拦不到鼠标键，所以插件自己取鼠标/键盘/手柄三种读数、直写它们的 vtable 指针——高级控制打开时把 `GetMouseState` 的 `buttons` 清零（光标位置/滚轮保留），左/右键不再触发游戏动作，只有状态表里绑定的 `Mouse1`-`Mouse5` 生效；`GetKeyState` 里混入的 `VK_LBUTTON` 类条目也会剔除。同时统计 `GetRawReport`、`GetCurrentReading` 与 `DirectInput8Create`，用来确认游戏有没有绕路。
- 键名不区分大小写：`A-Z 0-9`、`F21-F24`（**F1-F20 预留给其它操作，不能绑定，也不被输入屏蔽拦截**）、`Space Enter Tab Esc Backspace Delete Insert Home End PageUp PageDown Up Down Left Right Shift Ctrl Alt CapsLock`、左右分开的 `LShift RShift LCtrl RCtrl LAlt RAlt`（也认 `Left Shift` 这种带空格的写法）、`Mouse1-Mouse5`（左/右/中/4/5）、`WheelUp`/`WheelDown`（滚轮，raw input 钩子累计）。`;` 或 `//` 之后是注释。
- **热重载**：改完存盘自动生效（插件每秒比较文件时间）；菜单里的【热重载按键绑定】可以立刻重读。启动时一个候选文件都没找到的话，插件每秒重试一次（不刷日志），后放进去的 `keymap.ini` 不用重启游戏。文件有拼写错误时**保留上一份映射**，并写 `按键映射: keymap.ini 有错，保留上一份；第 N 行：未知按键 XXX；`。
- 日志：启动时 `按键映射: 已加载 keymap.ini，共 N 条绑定`；状态切换 `按键映射: 状态表 → 地面载具`（2 秒内不重复刷）；找不到文件写 `按键映射: 读不到 …`（插件目录里没有 `keymap.ini` 时映射保持关闭，其余功能不受影响）。
- 诊断文件（仅 `debug=1` 时写）：`advance_control\advance_control-keymap.txt`（UTF-8 带 BOM，记事本能直接打开；有变化才写一块——开关、状态切换、按键按下/松开、计数第一次变化，不按固定间隔刷屏；`block=1` 表示屏蔽打开、`calls=` 是游戏读手柄次数、`applied=` 是真正叠上映射的次数，后面是 `state=`、`table=`、`ps:`（玩家状态）、`pad:` 合成结果和每条绑定按键的 `(1)/(0)`；还有 `xinput:` / `caller:` / `modules:` / `input:` / `mods:` / `gameinput:` / `gmenu:` / `stat:` / `padchg:` / `gameui:` / `radio_guard:` / `菜单=` 等诊断行）；超过 1 MB 自动清空。
- 注入方式：高级控制（屏蔽）打开时，`XInputGetState` / `XInputGetStateEx` / `XInputGetCapabilities` 直接返回按 keymap 合成的状态——0 号槽报“已连接的标准手柄”，其它槽报未连接，真实手柄与其它启动器的输入都读不到；高级控制关闭时完全透传，不做任何叠加。白名单调用方（`vise-menu.asi` / `vise_core.dll` / 本插件）始终读真实状态。

### 实现要点

- 钩子：`user32` 的 `GetAsyncKeyState` / `GetKeyState` / `GetKeyboardState` / `GetRawInputData` / `GetRawInputBuffer`；`xinput1_4.dll` 的 `XInputGetState` / 序号 100（`XInputGetStateEx`）/ `XInputGetKeystroke`，`xinput9_1_0.dll` 若已加载也顺手挂上；0.17.22 起另按需挂 `xinput1_4.dll` 的 raw 导出 `vise_xinput_get_raw_state` 和 `SDL3.dll` 的 `SDL_GetGamepadButton`，只在电台状态且 VISE 菜单未打开时屏蔽菜单调用方的 LB/RB；
- 屏蔽手柄时返回“已连接但全中立”的状态（`ERROR_SUCCESS` + 全 0），包序号递增——启动器靠包序号判断“有没有新状态”，直接返回断开反而会被忽略；
- 调用方白名单：`_ReturnAddress()` + `GetModuleHandleExW(FROM_ADDRESS)` 判断调用方模块，只放行 `vise-menu.asi`、`vise_core.dll`、`advance_control.asi`；
- MinHook 首次开启时安装钩子，插件卸载时 `MH_DisableHook` → `MH_RemoveHook` → `MH_Uninitialize`；SDL3 晚于插件加载时，`on_tick()` 每 tick 调 `ensure_menu_guard_hooks()` 重试挂 `SDL_GetGamepadButton`，成功后不再重复；
- 调试日志：`debug=1` 且屏蔽中每 2 秒一条 `屏蔽中 键盘按下=N 手柄=已连接 按键=0x....`；
- 相机钩子：先按 `profiles/1.0.2.1.json` 的 `pe_image_size` / `coff_timestamp` 定位游戏镜像——先枚举已加载模块，找不到再扫进程里的映射 PE（运行器可能手动映射游戏镜像，进程主模块是运行器本身），在镜像 `+0x00B69900` 处校验 7 字节 prologue `56 57 53 48 83 EC 20` 和可读代码后才挂钩；detour 只做浮点回写 + 原子读写（调用点持相机自旋锁），`vehicle_kind`（步行 / 地面 / 飞机 / 船）每 0.25 秒在 tick 线程从 ECS 内存刷新；
- 图标钩子：同样先定位游戏镜像，读 `+0x0062F3388` 的指针槽；0.17.4 起把槽里原来的函数（启动器构建函数 / 镜像原函数）也用 MinHook 钩住，调用时先经跳板接力再改写；`g_original_movie_address` 优先取槽里指向镜像内的值，否则取 `镜像 + 0x001A30040` 并用 12 字节 prologue `41 57 41 56 56 57 53 48 83 EC 40 48` 校验；`VirtualProtect` 把槽页改成可写后写入 detour，再恢复保护。detour 从 `location`（`+0x00` kind、`+0x08` UiString 名字，文本在块 `+0x0C`）读影片名：**高级控制关**一律接力启动器；**开**时 kind 3 + 名字含 `input_icons` 才改写，其余转发。
- 图标改写：**kind 0**（存储刚把影片读进内存）把答案里的原版影片截获落盘 `advance_control\advance_control-original-icons.gfx`（0.17.13 起；旧版 `.asi` 同目录的旧缓存不再读取、可手动删除；已存在不覆盖），答案**原样交回**（换长度会越界，实测图标变白）。**kind 3** 用截获的原片构建变体：遍历 `SymbolClass` / `ExportAssets` 里的 `platform_xbsx.input_icons.Main_Button_<N>`（0.17.12 起合并两表、按名称去重；LB/RB 等基础类可能只登记在导出表），`N` 按游戏 `input_icons.gfx` 的编号取按钮（`A=30 B=31 X=32 Y=33 LB=34 LT=35 RB=36 RT=37 Menu=38 View=39`，`L3=16 R3=25`，十字 `4/5/6/7`；组合图标保持原版）；0.17.6 起按每个 keymap 状态（沿状态回退链）解析该按钮的绑定键，读 `advance_control\icon\<键名>.png`，把图片按 32×32 网格量化成同色矩形（>255 个色块就跳过这个状态）画成一张 `DefineShape3` + 只含一个子对象的 `DefineSprite`，每个有图的 `(按钮, 键)` 追加一个 `vise_test.input_icons.Main_Button_<N>_<键名>` 变体类并写 `ExportAssets` / `SymbolClass`；`getDefinition` 按当前有效状态（0.17.17 起就是 `ac_keymap::state()`；手机拿在手上（手机 UI 打开、拿出手机；0.17.16 起用 IS_PED_RUNNING_MOBILE_PHONE_TASK，0.17.17 起加 _IS_CELL_CAM_ACTIVE_FOR_PED，0.17.18 起加“手持/搬运实体模型 == 手机模型”的手机道具信号） → `[phone]`，启动主菜单/菜单打开 → `[menu]`，游戏内按 keymap 状态）重定向到对应变体，同时用构建时有效状态那一份**原地替换**原图标 sprite 的定义（类名 / 导出表 / 字符 id 全不动，已缓存实例也能变），再用 `memory:$<新缓冲>,<长度>,0:darner:<原名>` 交回。某状态没图或没绑定就跳过（`getDefinition` 回退 `vise_orig.*` 原版美术）。多子对象精灵、`DefineBitsLossless2` 位图填充实测画不出来 / 会崩，已弃用。新增字符定义插在第一个字符定义之前、`FileAttributes` / `Metadata` / 背景色之后。
- 参考实现：`D:\GTA6WorkSpace\scripthook-vi\samples\better_control\better_control.cpp`。

### 已知边界

- 只覆盖 `user32` + XInput；DirectInput / Windows.Gaming.Input、以及走窗口消息的输入不在范围内；
- 只影响被注入的这个游戏进程；需要 x64；
- 关闭开关后钩子保留为直通（不卸载），再次开启不需要重新挂钩；插件卸载时才真正摘除；
- 相机部分只对 `1.0.2.1` 的 `0x00B69900` 有效；找不到匹配的游戏镜像或 prologue 不匹配会跳过并在 `vise.log` 说明；
- 图标替换只对 `1.0.2.1` 的 `0x0062F3388` / `0x001A30040` 有效；已经加载进内存的图标影片不会自己变，要看游戏有没有重新请求（日志里的 `图标=N`）——不请求就只能重启游戏；0.17.20/0.17.23 起手机状态、暂停/商店菜单屏幕每帧快速探测，但最快也要等主机下一次 tick 调用，如果游戏在同一 tick 内先于插件列出图标类，仍可能有一帧使用上一状态。
- 电台状态（0.17.21）由 DpadLeft 按住触发，不由游戏电台界面可见性触发；如果同一状态里 DpadLeft 还承担非电台功能（例如载具左转向灯），插件在按住它期间也会按电台状态解析按键。
- 0.17.22 的肩键屏蔽只作用于 `vise-menu.asi` 模块的读取：电台状态且菜单未打开时，VISE 菜单看不到 LB/RB，因此默认 RB+DpadLeft（备用 LB+DpadRight）呼出组合在按住 DpadLeft 切台时不会触发；游戏本体、其它模块和 F4 打开的 VISE 菜单仍能正常读取 LB/RB。若核心输入代理尚未加载 `vise_xinput_get_raw_state`，raw XInput 路径不会在初始化后补挂，但 SDL3 路径会每 tick 重试。
- 图标替换与【开启高级控制】绑定，没有单独开关；只改写名字里带 `input_icons` 的影片和 `platform_xbsx.input_icons.Main_Button_*` 类，其它影片 / 类原样返回；图标编号按游戏本位 `A=30 … View=39`（0.17.5 修正，之前误按 XInput 顺序 `1→A`，导致图标全部保持原版）；图标图只认 `advance_control\icon\<键名>.png` / `.jpg` / `.jpeg` / `.bmp`（最长边超过 256 会缩小）；色块取色是近似的；一个按钮多条绑定时只取第一条；0.17.6 起图标按键按当前有效状态解析（0.17.17 起就是 `ac_keymap::state()`；手机拿在手上（手机 UI 打开、拿出手机；0.17.16 起用 IS_PED_RUNNING_MOBILE_PHONE_TASK，0.17.17 起加 _IS_CELL_CAM_ACTIVE_FOR_PED，0.17.18 起加“手持/搬运实体模型 == 手机模型”的手机道具信号） → `[phone]`，启动主菜单 `[menu]`、游戏内按 keymap 状态），一个按钮的不同状态各生成一个变体类，菜单里没绑定的按钮保持原版；kind 3 的答案不是 GFX 影片（`RBF0` 布局、zlib 缓冲等）时直接跳过并透传原答案，不会崩；同一份影片按状态按需缓存改写副本；
- 图标屏蔽只针对“抢同一个指针槽”的启动器（vodka / larp / Victory 的 Scaleform 路线）；如果某个启动器改成直接改流式资源字节（例如 Victory 的 dstorage 重画），指针槽是空的，本插件不会去还原那些字节；
- 如果游戏 / 启动器自己再挂一层输入钩子并且顺序在我们之后，可能绕过本插件（一般不会）；
- 状态 toast 依赖 `vise_core.dll` 中已初始化的 `vise_gameui_api_v1` 表布局；插件会按 `size`/`version`/函数指针校验后才使用，core 后续若改表结构需同步本插件。找不到桥时不显示 toast，仅 `debug=1` 下的一条日志和 `gameui:` 诊断行。

### 校验

```powershell
# 离线宿主：加载、装钩子、卸载（enabled=1 写在 .asi 同目录的 advance_control.ini 里）
.\build-zhc\hosts\offline-demo\Release\vise-sdk-host.exe (Resolve-Path custom-plugins\advance_control.asi).Path
```

本地探针（`build-zhc/ac-e2e/ac_probe.cpp`）用 mock host 加载插件并对比：屏蔽时非白名单调用方拿到 `XInputGetState -> ERROR_SUCCESS` 且包序号递增、`GetRawInputData -> size=0`；关闭时恢复为真实结果。同一探针还驱动 fake vise-menu 校验菜单注册与开关（0.17.10 起不再有只读状态行）。

相机 / 图标接管另有合成测试（`build-zhc/ac-e2e/camtest.cpp`，`camtest.exe`）：默认在宿主模块 `+0x00B69900` 写一段带相同 prologue 的假 `auto_centre_update`；`--mapped` 时改用 `VirtualAlloc` 手工造一个不在模块列表里的 PE 镜像（`SizeOfImage`/时间戳与 `1.0.2.1` 一致），并在里面提交 `+0x001A30040`（带 12 字节 prologue 的假原构建函数）和 `+0x0062F3388`（槽里先放“启动器”的函数）。两种模式都验证：五个开关（输入 + 四类相机）注册齐全、输入与四类相机各自关闭 / 恢复、heading/pitch 还原、`+0xE8` 不被写坏、弹簧清零、第二帧不崩；插件接管指针槽、开关关闭时转发启动器、开关打开时调用游戏原函数、卸载时槽恢复。`--chain` 在假镜像的 `0x0058F2B90` 写一条启动器式 `E9 rel32`，断言插件**不去碰它**（0.17.0 不再安装 `getDefinition` 钩子）。`--movie <真实影片.gfx>` 用真实字节验证 kind 0 只截获不改答案、kind 3 交回 `memory:$…` 或（没有 keymap 时）原样透传。

---

## crime_profile.asi — 犯罪侧写（原生插件版，推荐）

把杰森（Jason）和露西亚（Lucia）的“犯罪侧写”（游戏内部叫 story character temperament）读出来、写进去，并能持续锁定在任意一档。全部走 VISE 1.0.2.1 的原生调用，不写内存。

**不修改 vise-menu**：只使用现有的扩展 ABI 1.0（`register_submenu` / `register_action` / `register_toggle`），任何 0.3.x 的 `vise-menu.asi` 都能用。

| 文件 | 说明 |
|---|---|
| `crime_profile.cpp` | 插件源码（C++20，SDK 原生插件入口） |
| `CMakeLists.txt` | 独立构建（不依赖主仓库 CMake） |
| `crime_profile.asi` | 构建产物（x64） |

### 构建

```powershell
cmake -S custom-plugins -B build-zhc/custom-plugins -G "Visual Studio 18 2026" -A x64
cmake --build build-zhc/custom-plugins --config Release
```

产物会直接写到 `custom-plugins/crime_profile.asi`。

### 安装

1. 把 `custom-plugins/crime_profile.asi` 复制到游戏的 `plugins/` 目录（和 `vise-menu.asi`、`vise_core.dll` 放一起）；
2. 启动游戏，按 **F4**（或 Insert）打开菜单 → **扩展与自定义菜单 → 犯罪侧写**；
3. 插件加载后会每秒重试注册菜单，即使 `vise-menu` 比它后加载也能挂上；`vise.log` 里出现 `犯罪侧写菜单已注册（vise-menu ABI 1.1）` 即成功。

### 菜单

```
犯罪侧写
  By ShaunFong
  杰森犯罪侧写
    锁定侧写（目标 3 级 暴力 (Violent)）
    等级 -1
    等级 +1
  露西亚犯罪侧写
    锁定侧写（目标 3 级 暴力 (Violent)）
    等级 -1
    等级 +1
```

- `By ShaunFong`、`杰森犯罪侧写`、`露西亚犯罪侧写` 是**空动作行**（点击无反应）——自定义菜单扩展 ABI 只有 `action` / `toggle` 两种行，没有分组标题控件；
- `锁定侧写`：开关；开启后每秒复查一次当前枚举，不对就发转换事件（往更重 / 更轻，连续两步无变化会翻转一次方向），6 步内没到位就兜底写一次分数，再读回校验；成功写日志 `已锁定为 …`，游戏始终不接受则自动关闭锁定；
- `等级 -1` / `等级 +1`：只改目标档位（1 ↔ 4 循环），锁定开启时会立即按新目标重新转换；
- 目标档位可选 1~4 级；`Irredeemable`（无可救药）不在可选范围内，但读到枚举 0 / 1 / -1 时仍识别为“不可选”，往更轻的方向转换；枚举 `6`（无记录）视为读取失败并停止锁定。

### 实现要点

- 五个原生：`_GET_STORY_CHARACTER_TEMPERAMENT_LEVEL` / `_SET_..._VALUE` / `_GET_..._CONDITION` / `_SET_..._CONDITION` / `_ADD_..._EVENT`（哈希见源码）；事件实体引用传 16 字节空句柄 `{0,0}`。
- 原生调用只在 `vise.on_tick` 的 tick 线程执行；菜单回调（渲染线程）只写原子量，状态机在 tick 线程读。
- 档位对照：7 → 1 级专业（分数 0）、5 → 2 级老练（-26）、4 → 3 级暴力（-56）、2 → 4 级精神病态（-85）、0/1/-1 → 比 4 级更重（-1000）。
- **仅供单人模式**：VISE 没有联机守卫，联机环境同样会执行，风险自负。

### 校验

```powershell
# 语法 / 导出 / 生命周期（离线宿主，natives 不可用）
.\build-zhc\hosts\offline-demo\Release\vise-sdk-host.exe (Resolve-Path custom-plugins\crime_profile.asi).Path
```

---

## Luau 版（实验，保留作对照）

`crime_profile.luau` 与 `jason_profile_test.luau` 是走 `menu_bridge` 的脚本版，只能通过 `scripts/` 热重载使用；功能与 `.asi` 版一致，分组同样用不执行任何操作的动作行充当。

### crime_profile.luau — 单页 + 每角色 5 档选择

参考了 `D:\GTA6WorkSpace\scripthook-vi\samples\cheat_crime\cheat_crime.cpp` 的闭环流程，但全部走 VISE 1.0.2.1 的原生调用，不写内存：

- 每步先读档位，已到位就每 5 秒复查；
- 不到位就发“转换事件”，每步等 1.5 秒、最多 6 步；
- 连续两步没推进就翻转一次事件方向；
- 6 步仍未到位则写一次分数兜底，回读仍不对就自动停止锁定。

安装：复制 `crime_profile.luau` 到游戏目录的 `scripts/` 下（必须是直接子文件，`vise-luau` 不递归扫描），并确保有 `vise-luau.asi` 和 `scripts/lib/menu_bridge.luau`；F4 → 扩展与自定义菜单 → 犯罪侧写。

### jason_profile_test.luau — 每角色“锁定 + 等级 -1 / +1”

菜单按角色分成两组，每组只有“锁定开关 + 等级 -1 / +1”三行：

```
杰森犯罪侧写
  锁定侧写（目标 3 级 暴力 (Violent)）
  等级 -1（当前 3 级 暴力 (Violent)）
  等级 +1（当前 3 级 暴力 (Violent)）
露西亚犯罪侧写
  锁定侧写（目标 3 级 暴力 (Violent)）
  等级 -1（当前 3 级 暴力 (Violent)）
  等级 +1（当前 3 级 暴力 (Violent)）
```

- 两个角色的目标档位、锁定状态互相独立；
- 锁定开关的逻辑与 `.asi` 版一致（1 秒复查 / 1.5 秒一步 / 最多 6 步 / 兜底写分数）；
- `等级 -1` / `等级 +1`：只改目标档位（1 ↔ 4 循环），锁定开启时立即按新目标重新转换；
- 锁定状态不做持久化，重启游戏后需要重新打开。

### 校验

```powershell
python scripts/validate-luau-scripts.py custom-plugins --strict --check
```

