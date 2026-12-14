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

- `vise_ps::Reader(host)` / `bind(host)` / `poll(st)` / `last_error()`；`poll` 返回 `false` 时 `st.valid = false`，原因在中文错误串里。
- `vise_ps::Entity { std::uint64_t lo, hi; }`：**1.0.2.1 的实体参数是 16 字节（两个 qword），不是 32 位脚本句柄**。反汇编里每个吃实体的原生都是 `vmovups xmm0,[args]` 一次拷 16 字节再解析（`PLAYER_PED_ID` 也返回 16 字节），所以库内部按两个 qword 原样收发；只传 32 位会让第二个 qword 变成 0 / 残留值，谓词结果全是错的（之前“角色明明活着却显示死亡”就是这个原因）。
- `vise_ps::PlayerState`：`ped`、`vehicle`（`Entity`，`valid()` 判断有没有）、`vehicle_class`（`GET_VEHICLE_CLASS` 原值）、`vehicle_kind`（`Ground` / `Aircraft` / `Boat` / `Unknown` / `None`）、`flags`（稳定的位掩码）、`interaction`（当前交互 / 拾取目标，`Entity`）、`describe()`（中文一行）。
- 位掩码 `vise_ps::PFlag`：步行、在载具、冲刺、跳跃、下落、攀爬、游泳、下潜、水下、跳伞、布娃娃、死亡、失能、持枪、瞄准、锁定、战斗、近战、潜行（动作模式）、进掩体、掩体瞄准、搬运、跳车、坐姿。新增状态只加位，不改旧位。

当前覆盖的状态与依据（`site/data/natives-index.json`）：

| 状态 | 原生 |
| --- | --- |
| 步行 / 载具 | `PLAYER_PED_ID` → `GET_VEHICLE_PED_IS_USING` / `IS_PED_IN_ANY_VEHICLE` / `IS_PED_SITTING_IN_ANY_VEHICLE` |
| 载具大类 | `GET_VEHICLE_CLASS`（14 = 船，15 = 直升机，16 = 飞机，其余按地面） |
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

图标屏蔽跟随【开启高级控制】，不再单独放开关：启动器（如 vodka）在游戏镜像里把“影片地址构建函数”的指针槽（`1.0.2.1`：`0x0062F3388`）换成自己的 detour，游戏加载按键提示影片（`platform_xbsx.input_icons.*`）时把影片换成自己重画的键帽 / PS 图标。本插件在入口接管同一个槽：打开【开启高级控制】后直接调用镜像里的原构建函数（`+0x001A30040`），启动器完全收不到请求，游戏加载原版影片，手柄提示回到 Xbox 图标；关闭开关则继续调用接管前的那个函数，启动器功能照旧。这里**不能**“链到启动器再改答案”——启动器的 `getDefinition` 钩子会在它的 `serve` 里把图标类的 `EXPORTED` 位置位，之后即使把地址换成原影片，图标类仍会被重定向到只存在于它副本里的 `platform_live.*` 类，图标反而全丢。启动器后装钩子覆盖指针槽时，插件每秒检查一次并重新接管；插件卸载时把槽恢复成接管前的值。如果跑的不是 1.0.2.1、或 `+0x001A30040` 的 12 字节 prologue 不匹配，插件会跳过接管并在 `vise.log` 说明，不会影响其他功能。

菜单里还有一个【图标替换测试（全换成测试图片）】开关，用来验证“不重启能不能动态换图标”。它和【开启高级控制】（图标屏蔽跟随它）配合：插件在影片 detour 里解析 `SymbolClass`，为每个 `platform_xbsx.input_icons.Main_Button_*` 图标追加两套类——`vise_test.*`（内容换成测试图片的色块拼图）和 `vise_orig.*`（原版美术的副本：优先从插件截获、落盘的 `advance_control-original-icons.gfx`——也就是游戏自己加载的那份原版图标影片——里按类名找该图标的定义来克隆；没有这份文件时退回从当前影片克隆）。同时给 `ApplicationDomain.getDefinition`（`1.0.2.1`：`0x0058F2B90`，prologue `56 57 53 48 83 EC 60`）挂 detour：屏蔽打开时，测试开返回 `vise_test.*`、测试关返回 `vise_orig.*`；屏蔽关则不重定向。这样已经加载进内存的界面，在开关切换后**之后新建**的按键提示会立刻变，不依赖游戏重新加载影片。接力方式见上面那段：入口已是启动器的 5 字节 `E9` 时解析目标、在附近分配中转页接力；其它形态退化为降级模式（不重定向，只剩加载时改写）。日志会打 `图标测试: 启动器已钩过 getDefinition，改为接力它的跳转（目标 +0x…，中转页 …）`。

另外带四个相机开关【关闭步行摄像机自动回正】【关闭地面载具摄像机自动回正】【关闭飞机摄像机自动回正】【关闭船/潜艇摄像机自动回正】，**默认全开**（也就是默认关掉回正）：在 `0x00B69900`（文档里的 `auto_centre_update`）返回后，把朝向 / 俯仰按回调用前的值、输出向量写成 `{朝向, 俯仰, 0, 0}`，并把四个回正弹簧整体复位（`+0x48`/`+0x64` 置 0，`+0x80` 置朝向、`+0x9C` 置俯仰；每个 0x1C 字节弹簧的 `+0x00` 当前值、`+0x04` 速度、`+0x10` 目标值、`+0x18` 比例分别写 `value / 0 / value / 1.0`），最后 `+0x178` 置 0。**只清速度是不够的**：载具跟随相机每帧都会按弹簧的“目标值”重新积分，所以必须连目标值一起写成当前角度（larp / vodka `hold_auto_center` 的做法）。四个开关共用一个钩子，detour 每帧按上下文选对应开关；上下文由 tick 线程每 0.25 秒从 ECS 内存读一次：`LOCAL_PLAYER` → 本地 `CPed*` → `+0x9C` 实体句柄 → 0x47 号组件 `flags & 0x20` / `+0x898` 载具指针（兜底 0x46 号组件 `+0xDB2` bit0 / `+0xDA0`），再读 `CVehicle+0x20 → CVehicleModelInfo*` 的 `+0x1DC` 模型类型位掩码：`0x62` 判为飞机/直升机，`0x0E00` 判为船/潜艇，其余是地面载具（和 vodka `classify_driver_seat` 一致）。ECS 读不到时才退回 `PLAYER_PED_ID` + `IS_PED_IN_ANY_VEHICLE`（这台机器上的原生即使坐在车里也返回步行，所以只作兜底；兜底路径分不出飞机/船，一律按地面载具）。detour 只读原子变量（调用点持相机自旋锁，不能调原生）。第一次判定成功会打 `相机: 步行/载具判定改用 ECS 内存（LOCAL_PLAYER + 模型类型）` 和 `相机: ECS 诊断 player=… handle=… comp47=… flags=… veh=… model_type=0x… -> 飞机`，上下文切换时打 `相机: 上下文 = 飞机（换开关后立即生效）`，`debug=1` 时每 2 秒打 `相机: 最近 2 秒按住 步行 N / 地面载具 N / 飞机 N / 船 N（开关 …，上下文=…）`。注意 `+0xE8` 是“输出向量”的**指针**（原函数入口 `mov rax,[rsi+0xE8]; vmovaps [rax],xmm0`），回写必须写指针目标，`+0xF0` 才是内联的 4 个 float 副本——把 `+0xE8` 当内联数组写会把指针覆盖成两个 float 的位模式，下一帧直接 0xC0000005。

紧急关闭：**Ctrl+Alt+Shift+F12**，或重新打开菜单把开关关掉。开关状态写入 `.asi` 同目录的 `advance_control.ini`（`enabled` / `debug` / `icon_block` / `icon_test` / `icon_test_inplace` / `icon_test_keep_original` / `icon_test_image` / `icon_test_cell` / `camera_walk_disable` / `camera_ground_disable` / `camera_air_disable` / `camera_boat_disable`）。

`icon_block` 保留为兼容键，但**跟随** `enabled`：启动时先读 `enabled`，再用它覆盖 `icon_block`，所以单独改 `icon_block` 不再生效；想一进游戏就看到原版图标，让高级控制在启动时打开（`enabled=1`）即可，游戏第一次加载图标影片就会拿到原版。`icon_test=1` 是【图标替换测试】的启动默认值，**必须配合图标屏蔽**：屏蔽关着时插件拒绝打开测试（菜单里点了也弹回），启动时 ini 里 `icon_test=1` + `icon_block=0` 会按关闭处理并写日志。`icon_test_image` 控制测试图片的呈现方式：`3`（默认）= 色块拼图（把图缩成 16×16 色块、用纯色矩形画出来，只用已验证的纯色填充）；`4` = 整格一个洋红色块、`5` = 四象限四色（这两档只用来二分“形状 / 精灵哪一步没画出来”）；`2` / `1` / `0` 是旧的位图实验档（`DefineBitsLossless2` 会让这版 Scaleform 崩溃），已弃用，只留作对照。所有图标统一尺寸（全影片取格子最大边长、等比居中），不再提供摆放参数。

图标影片是**在 UI 加载时读进内存**的，读进来之后通常留在内存里给各个界面复用。所以能不能「游戏里随时换」取决于游戏会不会重新请求这个影片：插件会把每次影片地址请求按名字分类打印到 `vise.log`，可以直接看出来。

- 第一次出现 `图标: 图标影片请求示例 kind=0 name=platform_xbsx.input_icons`（或 `kind=3`）说明图标影片被请求过；
- 之后每个汇总窗口打印 `图标: 本窗口影片请求 图标=N 其它=M（屏蔽=开/关，直通原版图标=K）`。`N` 增长就代表游戏又加载了一次图标影片，**这次加载之后新建的界面**就会用当前开关对应的版本（开 = 原版 Xbox 图标，关 = 启动器重画）。

想验证动态切换：进游戏 → 打开【开启高级控制】→ 打开暂停菜单 / 地图 / 重新触发一次按键提示（或换一次输入设备）→ 看日志里 `N` 有没有增长、图标有没有变。`N` 一直是 0 说明这类界面不会重新加载影片，只能重启游戏，或者等后续做“强制重载 / 双外观影片”的方案。

要稳的 A/B，还是两次启动：

1. `enabled=0` 启动 → 正常进到有按键提示的界面，记住图标是启动器重画的（键帽 / PS 图标）；
2. 关游戏，`enabled=1` 重启 → 同样进到那个界面，图标应该是原版 Xbox 图标。

接管成功时 `vise.log` 一定有 `图标: 检测到启动器图标钩子 …已接管指针槽`（或 `指针槽原值是游戏镜像内的原函数`）。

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
3. 第一次加载默认：输入屏蔽关闭、图标屏蔽关闭、图标测试关闭、四个相机开关都打开；打开输入屏蔽后立即生效，`vise.log` 里出现 `输入钩子已安装（键鼠 5/5，手柄 3/4）` 和 `高级控制已开启` 即成功。

### 菜单

```
高级控制
  开启高级控制
  图标替换测试（全换成测试图片）
  关闭步行摄像机自动回正
  关闭地面载具摄像机自动回正
  关闭飞机摄像机自动回正
  关闭船/潜艇摄像机自动回正
  热重载按键绑定（keymap.ini）
  状态：步行 冲刺 瞄准
```

- `开启高级控制`：开关；打开后所有非白名单调用方的键盘 / 鼠标 / 手柄读取都被屏蔽，关闭立即恢复；开关状态会记住（`advance_control.ini`）。**打开高级控制的同时也会屏蔽启动器的按键图标**（原来单独的【屏蔽启动器按键图标】开关已移除，代码里的 `icon_block` 变量保留，只是跟随本开关）：游戏加载按键提示影片时插件直接调用镜像里的原构建函数（`+0x001A30040`），启动器收不到请求，**之后加载**的影片都是原版（Xbox 图标）；关闭时影片请求原样交给启动器，图标由启动器渲染。插件对启动器交回的影片始终追加不可见的两套类（`vise_test.*` / `vise_orig.*`），所以开关切换后已加载界面还能通过 `getDefinition` 换。**已经画在屏幕上的提示不会自己重画**；想一进游戏就是原版，把 ini 的 `icon_block` 设成 `1`。屏蔽关着时 `getDefinition` **不做任何重定向**（两个开关都关时界面必须保持启动器美术），屏蔽打开时才重定向：测试关 → `vise_orig.*`，测试开 → `vise_test.*`；这份原版美术来自插件截获的游戏原版图标影片（kind 0 答案，尾串是 `0:str:` 的那种，存成 `.asi` 同目录的 `advance_control-original-icons.gfx`，之后每次启动直接读它），没有这份文件时退回从启动器影片克隆的同一份美术。打开 / 关闭日志 `图标: 已屏蔽启动器的按键图标…` / `图标: 已恢复启动器的按键图标`；每次有图标影片请求会打 `图标: 图标影片请求示例 kind=… name=…`（前几条），之后每个窗口汇总 `图标: 本窗口影片请求 图标=N 其它=M（屏蔽=…，直通原版图标=K）`。找不到 1.0.2.1 的镜像或 prologue 不匹配时不会影响输入屏蔽本身，图标部分自动跳过。
- `关闭步行摄像机自动回正` / `关闭地面载具摄像机自动回正` / `关闭飞机摄像机自动回正` / `关闭船/潜艇摄像机自动回正`：开关，默认全开；步行、地面、飞机、船四类互不影响，按 ECS 判定的上下文各走各的。打开时无法装钩子（不是 1.0.2.1、prologue 不匹配）会在 `vise.log` 说明原因并自动弹回关闭。
- `图标替换测试（全换成测试图片）`：**要配合【开启高级控制】**（图标屏蔽跟随它），高级控制关着时菜单里点了也会被拒绝。打开后按键图标显示测试图片：设置页等**之后加载**的图标影片拿到原地替换变体（原图标字符定义直接换成 TEST），已经加载的界面靠 `getDefinition` 重定向到 `vise_test.*`，之后新建的提示立刻变。关掉后：之后加载的影片走游戏原版（原版美术），已加载界面新建的提示重定向回 `vise_orig.*`（游戏原版图标影片里的美术，见 `advance_control-original-icons.gfx`）。**已经画在屏幕上的提示**要等界面重新加载图标影片（关掉再打开对应界面）才会跟着变。图片来源：`.asi` 同目录的 `advance_control-test-icon.png`（也支持 `.jpg` / `.bmp`，最长边超过 256 会自动缩小），没有这个文件就用内置的 64×64 四色图案；换图后重启游戏生效。所有图标统一尺寸：取整部影片里图标格子的最大边长，图片等比放进格子、居中。启动时改写器先跑一次合成影片自检（`图标测试: 改写器自检通过（…）` / `图标测试: 改写器自检失败 —— 原因`）；`0x0058F2B90` 入口是启动器的 `E9` 时自动接力（满功能），其它形态进入降级模式（不重定向，只有之后重新加载的界面会显示测试图片）。测试类不只挂在 `SymbolClass` 上，还会追加 `DoABC` 的 AS3 类定义（空类、继承影片自带的 `mx.core.SpriteAsset`；生成器与 vodka 的 `abc.rs` 逐字节对齐，`build-zhc/ac-e2e/abctest.cpp` 做离线比对），`getDefinition` 才查得到、`alt-hit` 才会命中。`icon_test_inplace=1` 表示强制所有加载都用原地替换变体。排查用的 `advance_control-trace.txt` 只在 `debug=1` 或本开关打开时写。
- `热重载按键绑定（keymap.ini）`：动作行，点一下立即重读 `.asi` 同目录的 `keymap.ini`（或 `advance_control-keymap.ini`，再退回 `keymap.template.ini`）并打印 “按键映射: 已加载 keymap.ini，共 N 条绑定”；平时改完文件存盘，插件也会每秒检查一次文件时间自动重载，不用重启游戏。
- 最后一行 `状态：…`：只读显示（点击无反应），直接复用 `player_state.hpp`，每 0.5 秒在 tick 线程采样一次（`状态：步行/载具·地面 冲刺 瞄准 潜行 …`，最多显示 6 个状态位 + 载具类别）。ext ABI 1.1 没有 `set_label`，文字变化时只能 `unregister_item` + `register_action` 重新注册；行数少的小页面 vise-menu 每帧重建，所以下一帧就能看到新文字，行顺序保持在最后。
- 菜单里不再放「重新安装钩子」「紧急关闭」两行：钩子安装失败时打开开关会自动重试；紧急恢复用热键 **Ctrl+Alt+Shift+F12**（仍然有效）。

### 按键映射（0.12.0，keymap.ini）

把 `keymap.template.ini` 复制到 `.asi` 同目录并改名 `keymap.ini` 或 `advance_control-keymap.ini` 即可（模板里每个格子都有用户自己的注释）；两个名字都没有时插件会直接读 `keymap.template.ini`。映射只在**高级控制打开**时生效：屏蔽会把其它启动器/键盘输入挡掉，XInput 交给游戏的是这张表合成的按键，所以“屏蔽打开 = 强制用本 mod 的映射”；高级控制关闭时完全不干预，走原生键盘/手柄（钩子仍装着，只用来读真实按键状态，F4 菜单照常）。左值固定是 Xbox 手柄键，右值是键盘 / 鼠标键，**逗号分隔表示多个键都映射到同一个手柄键**（例如 `A = Space, Enter`），留空或 `none` 表示该状态下这个键不映射。

- 十个状态各一张**完整**表：`[on_foot] [aiming] [melee] [vehicle_land] [vehicle_air] [bicycle] [swimming] [parachute] [menu] [phone]`；`[vehicle_land]` 同时管汽车、摩托、船、潜水艇。状态按 ECS（载具类别 / 座位 / 游泳 / 伞 / 瞄准 / 近战）判定，多个条件同时满足时优先级 `menu（光标可见）> phone（手机拿在手上）> parachute > swimming > bicycle > vehicle_air > vehicle_land > aiming > melee > on_foot`；坐在载具里时瞄准 / 近战不单独算状态，仍用载具那张表。`[menu]`（0.14.0）覆盖启动器主菜单和游戏内暂停菜单，检测判据是“系统光标可见 + 前台窗口属于本进程 + 光标在窗口矩形内”——启动器把鼠标左键当成手柄 A，屏蔽打开后点鼠标不会进游戏，可以在 `[menu]` 里写 `A = Enter` 用键盘确认。某段没写时按模板注释回退：`[aiming]`/`[melee]`/`[swimming]`/`[parachute]` 用 `[on_foot]`，`[bicycle]`/`[vehicle_water]` 用 `[vehicle_land]`；`[phone]` 用 `[on_foot]`；`[menu]` 不回退。
- **生效时机**：0.12.5 起默认 `virtual_pad=1` —— 映射表加载后，插件从游戏启动第一帧就把 0 号手柄报成“已连接”，游戏初始化输入时一定绑得上，所以**【开启高级控制】可以进游戏后再开关**（开着喂映射表、关掉喂中立状态），不用重启；关掉时其它键盘/手柄输入完全透传。若 ini 里 `virtual_pad=0`，则退回旧行为：必须带着高级控制已打开进游戏（`enabled=1`），中途再开不生效。摇杆 Y 方向按本作实测是**正值 = 上（前进 / 抬头）**、负值 = 下。
- 左右摇杆是单独一组 `[sticks]`（`LSUp/LSDown/LSLeft/LSRight/RSUp/RSDown/RSLeft/RSRight`），不分状态、所有状态共用；摇杆按下（`LS`/`RS` 键）仍写在状态表里。键盘是数字量，按下即满偏（±32767）、松开回中；`LT`/`RT` 按下即满值 255。
- `[mouse]`（0.12.6）：`RightStick=1` 时鼠标位移驱动右摇杆，`Sensitivity` 百分比调灵敏度（100 ≈ 20 像素/帧打满），`InvertY=1` 反转上下；鼠标按键仍写在状态表（`Mouse1`-`Mouse5`）。`[analog]`（0.12.6）：`LT=1`/`RT=1` 让扳机按住后按 `RampMs`（默认 250 ms）渐压到 255、松开按 `ReleaseMs` 回位，适合油门/刹车。**原生 1:1 瞄准**（0.13.0）：`NativeAim=1` 时 hook 游戏每帧的 `look_pull`（`0x00E4E3D0`），函数返回后按相机缩放把 `鼠标计数 × AimSensitivity`（默认 0.0015 弧度/计数）加进 heading/pitch，绕开摇杆量化与死区；0.13.1 起水平/垂直分开（`AimSensitivityX`/`AimSensitivityY`）；只在高级控制打开时注入，`RightStick` 与 `NativeAim` 不要同时开。**鼠标左右键**（0.13.2/0.13.3）：游戏的鼠标读数走 `GameInput.dll`（exe 静态导入 `GameInputCreate`），XInput 与 raw input 钩子都拦不到鼠标键，所以插件自己取鼠标/键盘/手柄三种读数、直写它们的 vtable 指针——高级控制打开时把 `GetMouseState` 的 `buttons` 清零（光标位置/滚轮保留），左/右键不再触发游戏动作，只有状态表里绑定的 `Mouse1`-`Mouse5` 生效；`GetKeyState` 里混入的 `VK_LBUTTON` 类条目也会剔除。同时统计 `GetRawReport`、`GetCurrentReading` 与 `DirectInput8Create`，用来确认游戏有没有绕路。
- 键名不区分大小写：`A-Z 0-9`、`F1-F24`、`Space Enter Tab Esc Backspace Delete Insert Home End PageUp PageDown Up Down Left Right Shift Ctrl Alt CapsLock`、左右分开的 `LShift RShift LCtrl RCtrl LAlt RAlt`（也认 `Left Shift` 这种带空格的写法）、`Mouse1-Mouse5`（左/右/中/4/5）、`WheelUp`/`WheelDown`（滚轮，raw input 钩子累计）。`;` 或 `//` 之后是注释。
- **热重载**：改完存盘自动生效（插件每秒比较文件时间）；菜单里的【热重载按键绑定】可以立刻重读。启动时一个候选文件都没找到的话，插件每秒重试一次（不刷日志），后放进去的 `keymap.ini` 不用重启游戏。文件有拼写错误时**保留上一份映射**，并在日志里写 `按键映射: keymap.ini 有错，保留上一份；第 N 行：未知按键 XXX；`。
- 日志：启动时 `按键映射: 已加载 keymap.ini，共 N 条绑定`；状态切换 `按键映射: 状态表 → 地面载具`（2 秒内不重复刷）；找不到文件写 `按键映射: 读不到 …`（插件目录里没有 `keymap.ini` 时映射保持关闭，其余功能不受影响）。
- 诊断文件：`.asi` 同目录的 `advance_control-keymap.txt`（UTF-8 带 BOM，记事本能直接打开；有变化才写一块——开关、状态切换、按键按下/松开、计数第一次变化，不按固定间隔刷屏；`block=1` 表示屏蔽打开、`calls=` 是游戏读手柄次数、`applied=` 是真正叠上映射的次数，后面是 `state=`、`table=`、`pad:` 合成结果和每条绑定按键的 `(1)/(0)`；0.12.2 起还有 `xinput:` 的 `state/state_ex/caps` 计数、`caller:` 谁在读手柄、`modules:` 是否加载了 GameInput/dinput8；0.12.3 再加 `input:` 游戏侧读键盘/原始输入次数与 `mods:` 输入相关模块清单，0.13.3 的 `gameinput:` 行给出是否接管 `GetMouseState` 以及游戏读鼠标/原始报文的次数）；超过 1 MB 自动清空。
- 注入方式：高级控制（屏蔽）打开时，`XInputGetState` / `XInputGetStateEx` / `XInputGetCapabilities` 直接返回按 keymap 合成的状态——0 号槽报“已连接的标准手柄”，其它槽报未连接，真实手柄与其它启动器的输入都读不到；高级控制关闭时完全透传，不做任何叠加。白名单调用方（`vise-menu.asi` / `vise_core.dll` / 本插件）始终读真实状态。

### 实现要点

- 钩子：`user32` 的 `GetAsyncKeyState` / `GetKeyState` / `GetKeyboardState` / `GetRawInputData` / `GetRawInputBuffer`；`xinput1_4.dll` 的 `XInputGetState` / 序号 100（`XInputGetStateEx`）/ `XInputGetKeystroke`，`xinput9_1_0.dll` 若已加载也顺手挂上；
- 屏蔽手柄时返回“已连接但全中立”的状态（`ERROR_SUCCESS` + 全 0），包序号递增——启动器靠包序号判断“有没有新状态”，直接返回断开反而会被忽略；
- 调用方白名单：`_ReturnAddress()` + `GetModuleHandleExW(FROM_ADDRESS)` 判断调用方模块，只放行 `vise-menu.asi`、`vise_core.dll`、`advance_control.asi`；
- MinHook 首次开启时安装钩子，插件卸载时 `MH_DisableHook` → `MH_RemoveHook` → `MH_Uninitialize`；
- 调试日志：`debug=1` 且屏蔽中每 2 秒一条 `屏蔽中 键盘按下=N 手柄=已连接 按键=0x....`；
- 相机钩子：先按 `profiles/1.0.2.1.json` 的 `pe_image_size` / `coff_timestamp` 定位游戏镜像——先枚举已加载模块，找不到再扫进程里的映射 PE（运行器可能手动映射游戏镜像，进程主模块是运行器本身），在镜像 `+0x00B69900` 处校验 7 字节 prologue `56 57 53 48 83 EC 20` 和可读代码后才挂钩；detour 只做浮点回写 + 原子读写（调用点持相机自旋锁），`vehicle_kind`（步行 / 地面 / 飞机 / 船）每 0.25 秒在 tick 线程从 ECS 内存刷新；
- 图标钩子：同样先定位游戏镜像，读 `+0x0062F3388` 的指针槽；原函数优先取槽里指向镜像内的值（进程刚启动、启动器还没挂钩时），否则取 `镜像 + 0x001A30040` 并用 12 字节 prologue `41 57 41 56 56 57 53 48 83 EC 40 48` 校验；`VirtualProtect` 把槽页改成可写后写入 detour，再恢复保护。detour 从 `location`（`+0x00` kind、`+0x08` UiString 名字，文本在块 `+0x0C`）读影片名，**只对名字里带 `input_icons` 的图标影片**按 `g_icon_block` 原子量选择走原函数还是转发启动器，其它影片一律转发；名字读不出来时保持旧行为（一律绕开），避免识别失败让开关失效，屏蔽计数和请求分类都在 tick 线程汇总打印；
- 图标测试：影片 detour 按请求种类和开关分派。**kind 0**（存储刚把影片读进内存）每次都会处理：先尝试把答案里的原版图标影片截获、落盘（见下），然后校验 GFX 头（magic `GFX` 且偏移 4 的长度等于答案长度，不是 GFX 就跳过，实测 kind 3 的地址常指向 `RBF0` 或 zlib 缓冲），把原始字节存进 `g_original_movies`（按“源地址 + 长度”去重），改写一份变体并缓存，答案**原样交回**（存储仍用它自己的缓冲，换长度会越界读到垃圾，实测图标会变白）。**kind 3**（按名字加载）按开关挑来源和变体：屏蔽关 → 接力启动器、交回**纯追加变体**（原字符不动，只追加 `vise_test.*` + `vise_orig.*` 和 `DoABC`）；屏蔽开 + 测试关 → 直接调用游戏原版构建函数、原样透传（原版影片，不改写）；屏蔽开 + 测试开 → 接力启动器、交回**原地替换变体**。变体按“源地址 + 长度 + 是否原地替换”缓存，没有现成的就用 `g_original_movies` 里的原始字节现建，再用 `memory:$<新缓冲地址>,<改写后长度>,0:darner:<原名>` 交回。每个测试图标是**一张色块形状**：把测试图片按 16×16 网格采样、每通道量化到 5 位后合并成同色矩形，每个矩形是这张 `DefineShape3` 里的一条轮廓、每种颜色一个填充样式（记录里字段顺序是 `flags → moveto → 填充索引 → 边`，和能显示的 TEST 字母写法一致），再由一个**只含一个子对象**的 `DefineSprite` 用 `PlaceObject2` 把它摆进去（多子对象精灵、每格一张形状的写法这版 Scaleform 画不出来——实测图标位置全空，已弃用；`DefineBitsLossless2` + `0x41` 位图填充会让游戏崩溃，也弃用）。原版图标：插件在 detour 里对所有 **kind 0** 的 memory 答案做一次尝试——尾串不含 `darner`（那是启动器自己的副本）、长度在 4 KB–512 KB 之间、能按 GFX 解析且至少有一个图标类，就把它存成 `advance_control-original-icons.gfx`（已存在就不覆盖；启动时读回来，失败就忽略并打日志）；建 `vise_orig.*` 时先在它里面按 `platform_xbsx.input_icons.Main_Button_*` 找同名类，找到就克隆那份定义（精灵连放置矩阵一起复制、子形状也克隆、只改角色 id），没有这份文件或找不到对应类时退回从当前影片克隆该图标自己的定义，再包一层新的单子对象精灵。新增的字符定义插在影片里**第一个字符定义之前、`FileAttributes` / `Metadata` / 背景色之后**；不能插到 `FileAttributes` 前面——那样整部影片会失效。`getDefinition` 钩子优先用 MinHook 校验入口 `56 57 53 48 83 EC 60`；入口已是 5 字节 `E9 rel32`（启动器 inline 钩子）时改为接力：解析目标、在入口附近分配中转页写 `mov rax, detour; jmp rax`、把入口改成跳到中转页，卸载时还原这 5 字节并释放中转页。命中 `vise_test.*` / `vise_orig.*` 时按 `Value` 布局（kind 在首 dword 低 5 位、`0xC` 表示对象、对象指针在 `+0x10`）把结果写进 `out` 并返回成功，否则用原名再调原函数。
- 参考实现：`D:\GTA6WorkSpace\scripthook-vi\samples\better_control\better_control.cpp`。

### 已知边界

- 只覆盖 `user32` + XInput；DirectInput / Windows.Gaming.Input、以及走窗口消息的输入不在范围内；
- 只影响被注入的这个游戏进程；需要 x64；
- 关闭开关后钩子保留为直通（不卸载），再次开启不需要重新挂钩；插件卸载时才真正摘除；
- 相机部分只对 `1.0.2.1` 的 `0x00B69900` 有效；找不到匹配的游戏镜像或 prologue 不匹配会跳过并在 `vise.log` 说明；
- 图标屏蔽只对 `1.0.2.1` 的 `0x0062F3388` / `0x001A30040` 有效；已经加载进内存的图标影片不会自己变，要看游戏有没有重新请求图标影片（日志里的 `图标=N`）——不重新请求就只能重启游戏；动态切换请用【图标替换测试】走 `getDefinition` 那条路；
- 【图标替换测试】**必须配合**【开启高级控制】（图标屏蔽跟随它；高级控制关着时打开会弹回，启动 ini 里测试开也会被强制关）；它只改写名字里带 `input_icons` 的影片、只重定向 `platform_xbsx.input_icons.Main_Button_*` 类，其它影片 / 类原样返回；屏蔽打开时“原版”优先用游戏自己的原版图标影片（插件截获的 `advance_control-original-icons.gfx`），没有这份文件时退回启动器影片克隆出来的美术；`vise_orig.*` 的每个放置（背景 + 图案，含矩阵）和子形状都复制、只分配新 id，用于**已经加载**的启动器影片（切换屏蔽 / 测试后初始菜单里的提示会换成这份克隆，尺寸 / 位置按原定义）；所有图标统一尺寸：全影片取图标格子的最大边长，图片等比居中，格子装不下的部分裁掉（宽高比明显不同的图标会被裁掉上下或左右）；色块取色是近似的（后面做主图片时按图标重新绘制）；图片只认 `.asi` 同目录的 `advance_control-test-icon.png` / `.jpg` / `.bmp`，最长边超过 256 会先缩小，且在插件加载时只读一次；彻底接管失败（入口被改成非 `E9` 的形态）时不是弹回，而是进入降级模式：影片仍会带上测试类，但 `getDefinition` 不重定向；kind 3 的答案指向的不是 GFX 影片（`RBF0` 布局、zlib 缓冲等）时直接跳过并透传原答案，不会崩；**已经画在屏幕上的提示不会自己重画**，要等界面重新加载图标影片（关掉再打开对应界面，比如退出设置再进）；同一份影片会按需缓存纯追加和原地替换两种副本，内存占用会多一份（游戏原版图标影片约 28 KB、启动器交回的那份约 90 KB 级）；
- 图标屏蔽只针对“抢同一个指针槽”的启动器（vodka / larp / Victory 的 Scaleform 路线）；如果某个启动器改成直接改流式资源字节（例如 Victory 的 dstorage 重画），指针槽是空的，本插件不会去还原那些字节；
- 如果游戏 / 启动器自己再挂一层输入钩子并且顺序在我们之后，可能绕过本插件（一般不会）。

### 校验

```powershell
# 离线宿主：加载、装钩子、卸载（enabled=1 写在 .asi 同目录的 advance_control.ini 里）
.\build-zhc\hosts\offline-demo\Release\vise-sdk-host.exe (Resolve-Path custom-plugins\advance_control.asi).Path
```

本地探针（`build-zhc/ac-e2e/ac_probe.cpp`）用 mock host 加载插件并对比：屏蔽时非白名单调用方拿到 `XInputGetState -> ERROR_SUCCESS` 且包序号递增、`GetRawInputData -> size=0`；关闭时恢复为真实结果。同一探针还驱动 fake vise-menu 校验菜单注册（`submenus=1 items=8 toggles=6`）与状态行：初始标签 `状态：读取中…`，pump 一次 0.6 秒 tick 后变成 `状态：步行 潜行`（mock 只实现 `PLAYER_PED_ID`）。

相机 detour 另有合成测试（`build-zhc/ac-e2e/camtest.cpp`，`camtest.exe`）：默认在宿主模块 `+0x00B69900` 写一段带相同 prologue 的假 `auto_centre_update`；加 `--mapped` 时改用 `VirtualAlloc` 手工造一个不在模块列表里的 PE 镜像（`SizeOfImage`/时间戳与 `1.0.2.1` 一致），专门测“扫映射镜像”这条路；`--mapped --chain` 还会在假镜像的 `0x0058F2B90` 写一条启动器式的 `E9 rel32` 跳转（假 detour 会记录收到的类名），验证接力路径。两种模式都验证：七个开关（输入 + 图标屏蔽 + 图标测试 + 四类相机）注册齐全；输入与四类相机各自关闭 / 恢复，关掉飞机/船不影响地面载具；heading/pitch 被还原、指针 `+0xE8` 不被写坏、弹簧速度清零、朝向 / 俯仰弹簧的当前值和目标值都等于按住的角度、比例 1.0、`+0x178` 清零、第二帧不崩。`--mapped` 模式还会在假镜像里提交 `+0x001A30040`（带 12 字节 prologue 的假原构建函数）和 `+0x0062F3388`（槽里先放“启动器”的函数），验证：插件接管指针槽、开关关闭时转发到启动器函数、开关打开时调用游戏原函数（两边用不同 magic 区分）、再关回来、卸载时槽恢复成接管前的值；图标请求会带上伪造的 `platform_xbsx.input_icons` 名字，覆盖按名字识别那条路径；图标测试开关会跑合成影片改写（`图标测试: 改写器自检通过`）并在打开 / 关闭时正确切换。`--chain` 额外验证：接力后假启动器收到的是 `vise_test.input_icons.Main_Button_*`（只调用一次）、卸载后入口 5 字节还原成 `E9`。再加 `--movie <真实影片.gfx>` 时用真实字节复现内存问题：kind 0 交接请求只改写缓存、不改答案，随后的 kind 3 按名请求必须交回 `memory:$…,<新长度>,0:darner:…` 且地址不是原缓冲；屏蔽关着时交追加变体（记下长度）、点测试被拒、屏蔽开 + 测试关时原样透传游戏原版影片、屏蔽 + 测试时交回原地替换副本（长度≠原片），再关测试 / 关屏蔽回到前面的行为。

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

