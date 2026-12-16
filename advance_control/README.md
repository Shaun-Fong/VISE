# advance_control.asi — 高级控制

游戏版本：**1.0.2.1**（GTA VI 的 x64 Windows 构建）。本目录（仓库根目录的 `advance_control/`）是插件的全部自有源码：

| 文件 | 说明 |
|---|---|
| `advance_control.cpp` | 插件入口、`on_tick`、配置/热重载、日志（约 900 行） |
| `ac_common.hpp` | 跨模块共享的类型、全局与只读工具（路径/PE/读取） |
| `ac_input.cpp` | 输入屏蔽：键盘/鼠标/XInput/GameInput/DirectInput 钩子与按键映射注入 |
| `ac_menu.cpp` | 菜单注册/注销、开关回调 |
| `ac_icon.cpp` | 图标影片接管、按 `icon\<键名>` 替换图标、原片缓存 |
| `ac_phone.cpp` | 手机 UI 状态追踪（phone home 注册/注销钩子） |
| `ac_gameui.cpp` | VISE GameUI 桥定位、玩家状态变化 toast |
| `ac_game_menu.cpp` | 读取 HUD Screen Table，判定 ShopMenu/PauseMenu 可见性（0.17.11 游戏菜单显式信号） |
| `ac_gfx.cpp` | GFX 字节层：tag 解析、克隆原版字符、TEST/色块拼图、PNG 解码 |
| `ac_camera.cpp` | 相机自动回正、原生 1:1 鼠标瞄准（`look_pull`） |
| `ac_state.cpp` | 玩家/载具 ECS 状态 |
| `ac_util.cpp` | 路径、日志、ini、只读内存读取等基础件 |
| `keymap.cpp` / `keymap.hpp` | keymap.ini 解析、十一状态切表、诊断输出 |
| `advance_abc.hpp` | AS3 `DoABC` 生成器（`getDefinition` 能查到的空类；与启动器 vodka 的 `abc.rs` 逐字节对齐） |
| `icon\<键名>.png` | 按键图标素材（键名见 2.6，如 `W.png`、`Space.png`、`Mouse1.png`），运行时从 `advance_control\icon\` 读 |
| `README.md` | 本文件 |

共享依赖仍在 `custom-plugins/` 下：`../custom-plugins/player_state.hpp`（玩家状态）、`../custom-plugins/third_party/minhook/`（x64 API 钩子，BSD-2-Clause）、`../sdk/include`（VISE 插件 ABI）。构建脚本仍是 `custom-plugins/CMakeLists.txt` 里的 `advance_control_asi` 目标，只是源文件路径指向本目录。

构建产物固定写到 `custom-plugins/advance_control.asi`（`*.asi` 被 git 忽略）。

---

## 1. 功能

菜单在 **F4 → 扩展与自定义菜单 → 高级控制**：5 个开关 + 1 个热重载动作。玩家状态变化改用 GameUI toast 提示（0.17.10）。

| 菜单项 | ini 键 | 默认 | 作用 |
|---|---|---|---|
| 开启高级控制 | `enabled` | 关 | 屏蔽非白名单调用方的键盘 / 鼠标 / 手柄读取；**同时启用按键图标替换**（0.17.0 起没有单独的图标开关） |
| 关闭步行摄像机自动回正 | `camera_walk_disable` | 开 | 见下 |
| 关闭地面载具摄像机自动回正 | `camera_ground_disable` | 开 | 见下 |
| 关闭飞机摄像机自动回正 | `camera_air_disable` | 开 | 见下 |
| 关闭船/潜艇摄像机自动回正 | `camera_boat_disable` | 开 | 见下 |
| 热重载按键绑定（keymap.ini） | — | — | 立即重读 `keymap.ini`（平时也每秒自动检查） |

紧急关闭：**Ctrl+Alt+Shift+F12**。开关状态写回 `.asi` 同目录的 `advance_control.ini`。

### 图标怎么换（0.17.0）

| 高级控制 | 新加载的图标影片 | 已经画在屏幕上的提示 |
|---|---|---|
| 关 | 启动器影片，一字不改直接接力 | 启动器美术 |
| 开 | 游戏原版影片 + 按 `advance_control\icon\` 里的图**原地替换**图标 | 等界面重新加载图标影片（例如退出设置再进）才换 |

- 一个按钮绑了多个键时，只用**第一条**绑定去找图（`X = R, F` → `R.png`）。
- 没放图的按钮保持原版 Xbox 图标，不会变白。
- 支持 `.png` / `.jpg` / `.jpeg` / `.bmp`，最长边超过 256 会等比缩小。

---

## 2. 工作原理

### 2.1 输入屏蔽

挂钩 `user32` 的 `GetAsyncKeyState` / `GetKeyState` / `GetKeyboardState` / `GetRawInputData` / `GetRawInputBuffer`，以及 `xinput1_4.dll` 的 `XInputGetState` / 序号 100（`XInputGetStateEx`）/ `XInputGetKeystroke`（`xinput9_1_0.dll` 加载了也挂）。

按**调用方模块**放行：`_ReturnAddress()` + `GetModuleHandleExW(FROM_ADDRESS)`，白名单是 `vise-menu.asi`、`vise_core.dll`、`advance_control.asi`，所以菜单、热键、日志不受影响。

手柄被屏蔽时返回“已连接但全中立”（`ERROR_SUCCESS` + 全 0 状态、包序号递增）——启动器靠包序号判断“有没有新状态”，直接返回断开反而会被忽略。

### 2.2 相机自动回正

在 `0x00B69900`（`auto_centre_update`）返回后，把朝向 / 俯仰按回调用前的值、输出向量写成 `{heading, pitch, 0, 0}`，并复位四个回正弹簧（每个 0x1C 字节：`+0x00` 当前值、`+0x04` 速度、`+0x10` 目标值、`+0x18` 比例）。只清速度不够：载具跟随相机每帧按“目标值”重新积分，必须把目标也写成当前角度。

上下文（步行 / 地面 / 飞机 / 船）由 tick 线程每 0.25 秒从 ECS 读一次：`LOCAL_PLAYER` → `CPed*` → `+0x9C` 实体句柄 → 0x47 号组件 `flags & 0x20` / `+0x898` 载具指针（兜底 0x46 号组件），再读 `CVehicle+0x20 → CVehicleModelInfo*` 的 `+0x1DC` 模型类型位掩码：`0x62` 飞机/直升机、`0x0E00` 船/潜艇、其余地面载具。detour 只读原子变量（调用点持相机自旋锁，不能调原生）。

坑：`+0xE8` 是“输出向量”的**指针**（入口 `mov rax,[rsi+0xE8]; vmovaps [rax],xmm0`），回写必须写指针目标；`+0xF0` 才是内联的 4 个 float 副本。把 `+0xE8` 当内联数组写会把指针覆盖成 float 位模式，下一帧直接 `0xC0000005`。

### 2.3 图标屏蔽（指针槽）

启动器（vodka / larp / Victory 的 Scaleform 路线）在游戏镜像里把“影片地址构建函数”的指针槽（`0x0062F3388`）换成自己的 detour；游戏加载按键提示影片（`platform_xbsx.input_icons.*`）时启动器把影片换成自己重画的键帽 / PS 图标。

插件在入口接管同一个槽：

- 高级控制关 → 原样接力接管前的那个函数，启动器美术照旧，插件一个字节都不动；
- 高级控制开 → 也接力接管前的那个函数（启动器可能把真正的取影片函数藏在自己的钩子后面，绕过它就等于绕过整条取影片链路），拿到影片字节后按 2.4 把有图的按键图标就地换掉。`+0x001A30040`（12 字节 prologue `41 57 41 56 56 57 53 48 83 EC 40 48`）只在槽里没有可接力函数时兜底。

只在打开时改写，所以关着时启动器的 `getDefinition` 重定向完全不受影响。0.17.0 曾把 `getDefinition` 钩子（`vise_test.*` 重定向）停掉，只剩原地替换；**0.17.3 把它重新装回来**（跟着【高级控制】开关装卸），因为启动菜单等界面里的图标实例大多是影片建好之后才创建的，原地替换改不到它们，而 0.16.x 能显示正是靠这条链路。两条链路现在同时开着：重定向管新实例，原地替换管已经缓存住的实例。0.17.6 起重定向按**当前 keymap 状态**选变体类（`vise_test.input_icons.Main_Button_<N>_<键名>`，同一按钮在不同状态下显示各自的绑定键）。

启动器后装钩子覆盖指针槽时，插件每秒检查一次并重新接管；卸载时把槽恢复成接管前的值。找不到 1.0.2.1 或 prologue 不匹配会跳过接管并在 `vise.log` 说明。

**0.17.4：指针槽里原来那个函数本身也钩住。** 游戏如果在模块初始化时就把槽里的函数指针读走缓存了（或启动器后来重写槽），只改槽值追不上缓存指针，取影片 detour 一次都进不去（0.17.3 的日志就是 `req=0 other=0`、启动菜单全是原版）。现在装钩子时把槽里原来的函数（启动器构建函数 / 镜像构建函数）也用 MinHook 钩住：成功则 `icon:` 行的 `pre=1`，链式调用走跳板避免自己调自己；detour 用线程局部标志防重入。游戏缓存了指针、直接调原来的函数，也会进我们的改写链路。

### 2.4 按键图标替换（0.17.0）

`kind 0`（存储刚把影片读进内存）：先把答案里的原片截获下来（见 2.5），答案原样交回（换长度会让存储越界，实测图标变白）。
`kind 3`（按名字加载图标影片）：用截获的原片构建改写变体，交回 `memory:$<新地址>,<长度>,0:darner:…`。

改写规则：

1. 在 GFX 里定位第一个 `DefineShape3` / `DefineSprite`，新字符定义插在 `FileAttributes` / `Metadata` / 背景色之后（插到最前会把必须是第一个 tag 的 `FileAttributes` 挤掉，整片失效）；
2. 遍历影片里的 `platform_xbsx.input_icons.Main_Button_<N>`（0.17.12 起同时读取 `SymbolClass` 与 `ExportAssets`，多张表全部合并、按图标名去重并取有 shape/sprite 定义的 id；LB/RB 等基础类只在导出表里）：`N` 是游戏 `input_icons.gfx` 自己的编号（**不是 XInput 顺序**，与 `core/src/kit_atlas.cpp` 的按钮表一致：`A=30 B=31 X=32 Y=33 LB=34 LT=35 RB=36 RT=37 Menu=38 View=39`，`L3=16 R3=25`，十字 `4/5/6/7`；其余编号是组合方向 / 双摇杆图标，没有对应的单个按钮，保持原版）；按键名的取法（0.17.6 起）：按每个 keymap 状态（沿 `[state]` 回退链）解析这个按钮在该状态的第一个绑定键，去 `advance_control\icon\<键名>.png` 找图；每个有图的 `(按钮, 键)` 生成一个变体类 `vise_test.input_icons.Main_Button_<N>_<键名>`。手机/菜单/载具/步行等统一按 `ac_keymap::state()` 的当前映射状态解析（0.17.17 起图标不再像之前那样单独按 phone UI 打开、`world_ready` 或 `g_menu_open` 提前切表，避免图标已显示 `[phone]`、按键还是 150ms 前采到的步行表）；手机状态的规则见下文 2.6：手机 UI 打开、拿出手机（0.17.16 起用 `PED::IS_PED_RUNNING_MOBILE_PHONE_TASK`，0.17.17 起加入 `_IS_CELL_CAM_ACTIVE_FOR_PED` 手机相机，0.17.18 起加入“手持/搬运实体模型 == 手机模型”的手机道具信号），仍复用 `[phone]`、不新增映射状态；启动主菜单阶段 keymap 状态由 `init()` 设为 `Menu`。某状态没绑定或没图就跳过该状态，那个状态显示原版图标；
3. 图片按 32×32 网格采样、每通道量化到 5 位、同色矩形贪心合并（色块超过 255 个就跳过这个图标），画成一张 `DefineShape3` + 只含一个子对象的 `DefineSprite`（多子对象精灵、`DefineBitsLossless2` 位图填充实测画不出来 / 会崩）；
4. **原地替换 + 类重定向双保险**：原地替换把原图标 sprite 的定义换成我们的（类名、导出表、字符 id 都不动，已缓存实例也会变；用构建时的有效状态那一份），同时保留 `vise_test..._<键名>` 变体类并重定向 `getDefinition`，让影片建好之后才创建的实例按当前状态拿到对应的图；原地替换只在“构建时的有效状态”有这个按钮的图时做，菜单里未绑定的按钮保持原版定义。
5. 日志里 `图标: 已挂钩 getDefinition（+0x58F2B90）` 或 `启动器已钩过 getDefinition，改为接力它的跳转` 说明重定向装上了；诊断行的 `redirect=1` 同理。

日志里能看到每个图标的映射结果：`按键图标: platform_xbsx.input_icons.Main_Button_32 (on_foot) -> 按钮 X -> 键 R -> icon\R.png 32x32`；没图时是 `按键图标: platform_xbsx.input_icons.Main_Button_32 (on_foot) -> 按钮 X -> 键 R，但 …\advance_control\icon\ 里没有 R.png（保持原版图标）`。

**为什么图标一点没变**：0.17.0 起“没有图 = 保持原版”，插进去的图才会被画（以前那张统一的测试图已经不做了）。所以换上新版 `.asi` 后，`advance_control\icon\` 里必须真的放图。诊断文件 `advance_control\advance_control-keymap.txt` 里专门留了以下几组行，一眼能看出卡在哪：

- `icon: hook=1 ready=1 redirect=1 …`：`hook=1` 才说明接管了影片地址槽（`=0` 就是钩子没装上，看 `vise.log` 里 `图标: …跳过图标接管` 的原因）；`ready=1` 是影片改写器自检通过；`redirect=1` 是 `getDefinition` 重定向已装上；
- `icon_keys[menu]: X=E(有) A=Space(缺) …`（0.17.6 起方括号里是当前有效状态；启动主菜单阶段通常是 `menu`）：每个手柄按钮在这个状态下取的是**哪个键**的图、这个文件在不在——`(缺)` 的地方照名字往 `icon\` 里补 `<键名>.png` 就行（没绑定的按钮显示 `(无绑定)`）；
- `icon_class: platform_xbsx.input_icons.Main_Button_30, …`：影片里**真实的**符号类名（不同版本 / 不同启动器前缀可能不一样，这里能直接看出来）；
- `icon_map: …Main_Button_32 (on_foot) -> 按钮 X -> 键 R -> icon\R.png 32x32`：游戏真的来要影片以后，一个图标类一行地记着映射结果（没来的话这几行就不出现；组合图标会写“编号没有对应的手柄按钮”；括号里是解析用的状态）。
- `icon_flow:`（0.17.19）：按 keymap 状态累计图标流程计数，只列非零状态——`req`（按名请求 `input_icons` 影片，kind 3）、`build`（按该状态新建改写影片变体，kind 0/3 都计）、`getdef`（开启高级控制时，游戏查询 `platform_xbsx.input_icons.Main_Button_*` 类的次数）、`hit`/`miss`（该类查询命中/落空改写变体）；行尾 `getdef_all/hit_all/miss_all` 是全部类查询与替代类命中/落空累计。计数从进程启动累计、不随诊断分块清零，用相邻两块的差值看变化。
- `icon_event:`（0.17.19）：最近 8 条图标流程事件，格式 `HH:MM:SS.mmm req/build/getdef(状态) 影片名或类名`（`build` 详情为 `kind0` / `kind3`），用来核对图标影片请求、按状态建变体、`getDefinition` 类查询分别发生在哪次状态切换前后。`icon_keys` 只是当前状态的配置，不代表游戏已经缓存并画在屏幕上的旧影片。

### 2.5 原版美术的截获

启动器接管后画面上用的是启动器美术，想还原游戏原版只能靠游戏自己加载的那份影片。插件在 `kind 0` 的答案上做一次尝试：

- 尾串不含 `darner`（那是启动器自己的副本），长度 4 KB–512 KB，能按 GFX 解析且至少有一个图标类；
- 存成 `advance_control\advance_control-original-icons.gfx`（0.17.13 起；旧版曾误写到 `.asi` 同目录，旧位置的文件不再读取、可手动删除；已存在就不覆盖；启动时读回来，失败打日志）；
- 建 `vise_orig.*` 时先在它里面按类名找定义克隆，找不到（或没有文件）才退回从当前影片克隆该图标自己的定义。

所以第一次以高级控制启动后，`advance_control\` 目录里会出现 `advance_control-original-icons.gfx`；它是改写变体的源片，启动时读回来复用（不再生成 `vise_orig.*` 类）。

### 2.6 按键映射（keymap.ini）

键盘 → Xbox 手柄的重映射，和输入屏蔽共用同一批钩子：

- 只在**高级控制打开**时生效：屏蔽把其它启动器/键盘输入挡掉，XInput 给游戏的是这张表合成的按键——所以“屏蔽打开 = 用本 mod 的映射”。高级控制关闭时喂中立状态，不干预原生键盘/手柄。钩子始终装着，读真实按键状态给映射用。
- **可以不重启就开关**（0.12.5 起默认 `virtual_pad=1`）：映射表加载后，0 号槽从游戏启动第一帧起就报“已连接的标准手柄”，所以游戏初始化输入时一定绑得上；之后菜单里开关高级控制立刻生效（开会喂映射表、关会喂中立）。把 ini 里 `virtual_pad=0` 可退回旧行为：只有高级控制打开时才伪造已连接，此时**必须启动前就打开高级控制**，否则游戏不会重新识别手柄。
- 每帧在 tick 线程跑 `ac_keymap::update()`：按当前状态表把按键状态打包成按钮位 / 扳机 / 摇杆（`std::atomic`），XInput detour 直接用这一帧**替换**返回给游戏的手柄状态；屏蔽打开时 0 号槽报“已连接的标准手柄”（`XInputGetCapabilities` 也一起伪造），其它槽报未连接，真实手柄读不到。白名单调用方（菜单 / 启动器 / 本插件）始终读真实状态。
- 摇杆 Y 方向以**本作实测**为准：**正值 = 上（前进 / 抬头）**、负值 = 下（后退 / 低头）。0.12.2 曾按部分 XInput 文档改成“负=上”，结果 W 变成往回走；0.12.4 改回正值向上。左右方向不变（X 正 = 右）。
- 状态每 0.15 秒从 `player_state.hpp` 完整采一次；0.17.20 起 `on_tick()` 每帧另做一次只读手机信号的快速探测（`phone_ui_open()` 或 `PlayerState::Reader::poll_phone()`），发现手机状态与当前 `ac_keymap::state()` 不一致就立即完整采样并切表，把手机打开时图标查询早于状态切换的窗口从最多 0.15 秒缩到一帧：`phone（手机拿在手上：UI 打开、拿出手机；0.17.7 起最高；0.17.16 起用 IS_PED_RUNNING_MOBILE_PHONE_TASK，0.17.17 起加 _IS_CELL_CAM_ACTIVE_FOR_PED 手机相机，0.17.18 起加“手持/搬运实体模型 == 手机模型”的手机道具信号；直接复用 [phone]） > menu（游戏菜单，0.17.11 起读 HUD 屏幕表） > radio（0.17.21：按住 DpadLeft 打开电台操作/电台菜单；仅从 on_foot / vehicle_land / vehicle_air / swimming / parachute 进入） > parachute(伞 1..2) > swimming > bicycle > vehicle_air > vehicle_land > aiming > melee > on_foot`；坐载具时瞄准 / 近战不单独算状态。电台状态按 DpadLeft 的按下/松开边沿即时切换；`DpadLeft` 始终沿用进入前基态，`View`/`Menu` 在电台状态始终不映射，其余按钮在 `[radio]` 表留空时沿用基态。0.17.23 起，暂停/商店菜单屏幕（HUD Screen Table 的 `PauseMenu`/`ShopMenu`）的可见性也在 `on_tick()` 每帧快检：屏幕出现/隐藏，或 F4 菜单遮住/露出它时，立即完整采样并切表，不再等 0.15 秒轮询；这是为了设置菜单等页面的按键图标在刚打开时不会按进入菜单前的状态生成。0.17.25 起同帧还读取游戏 Out-of-Play（非玩法）暂停/前端标志（`read_guarded`：`0x09848C01` front end active、`0x0ABBE2E0` user pause、`0x0ABBE2E1` menu pause、`0x07446278` system pause、`0x07453ED0` extra pause、`[0x09E24DF8]+0x14` modal；均相对游戏镜像基址，任一非零即菜单显式信号），地图/暂停界面不必等 HUD `PauseMenu` 可见或相机停滞。
- **电台状态与 VISE 菜单组合键**（0.17.22）：VISE 菜单默认用 RB+DpadLeft（备用 LB+DpadRight）开关手柄呼出菜单，而电台状态本来就要一直按住 DpadLeft，切电台的 RB 又常是键盘映射；如果不处理，按一次切台就会误呼出菜单，状态被抢到 `[menu]`，`[radio]` 里的摇杆等配置也会跟着失效。现在在 `ac_keymap::state()==Radio` 且 `g_rt.menu_visible==false` 时，只对菜单模块（`vise-menu.asi`）的肩键读取做过滤：`vise_xinput_get_raw_state` / 白名单放行的 `XInputGetState` 清掉 `0x0100|0x0200` 两位，`SDL_GetGamepadButton` 对 SDL 肩键枚举 9/10 返回 false；游戏本体读到的 LB/RB 不受影响。`g_rt.menu_visible` 0.17.22 起每帧刷新，F4 打开菜单后下一次 tick 置真，菜单内的肩键导航照常；SDL3 晚加载时每 tick 重试挂钩，所以插件启动时 SDL3 还没加载也能装上。诊断新增 `radio_guard:` 行（`raw`/`sdl` 是否挂上、`blocks` 拦下的肩键读取次数）。
- **菜单状态**（0.14.0，0.17.11 增强）：主菜单 / 暂停菜单和游戏内是两张不同的表。0.17.11 起另直接读取游戏自己的 HUD Screen Table，判断 `ShopMenu`（`0x4CE02008`） / `PauseMenu`（`0x01C46AD2`）是否可见（`1.0.2.1`：manager 指针 `base+0x0999ABD8`，manager `+0x20` 是 16 字节 entry 数组、`+0x28` 是 u16 数量，entry 的 hash / component 指针在 `+0x0` / `+0x8`；component 需满足 `vtable+0x28 == base+0x04DF8430`、`+0x3A == 2`、`+0x38 == 0`、`(vis&2) || !(vis&1)`）；全部用 `read_guarded` 只读、不调用游戏函数，任一屏幕可见就作为 `[menu]` 的显式信号，`[phone]` 仍优先。旧的光标可见（`CURSORINFO` + `GetForegroundWindow` + `GetWindowRect`/`PtInRect`）、相机更新停滞 >700ms、ECS 读不到玩家仍保留作后备。启动器把鼠标左键当成手柄 A 的行为在【高级控制】打开时被挡掉，用户可以在 `[menu]` 里把 A 绑到回车（`A = Enter`）用键盘确认。`[menu]` 没有状态回退：不写这一段，菜单里的按钮都不映射；摇杆方向留空仍用全局 `[sticks]` 兜底，写 `none` 关闭。F4 的 VISE 菜单不算游戏菜单。诊断 `gmenu:` 行给出 `open/show/inside/fg_ours/state_ok/cam_stall/cam_idle/cursor_menu/hud_shop/hud_pause`。0.17.23 起，`on_tick()` 每帧先用 `game_menu_screen_mask()` 比较 `PauseMenu`/`ShopMenu` 的可见性（F4 的 VISE 菜单打开时排除），在屏幕出现/隐藏的那一帧立即 `poll_keymap_state()`，不等 0.15 秒轮询；光标 / 相机 / ECS 兜底仍按原节奏。0.17.25 起，`game_menu_out_of_play_mask()` 每帧读取游戏 Out-of-Play 标志（front end active / user pause / menu pause / system pause / extra pause / modal alert），并入 `probe_menu()` 与 `fast_game_menu_screen_open()`：地图界面不会让 HUD `PauseMenu` 显示，现在地图/暂停标志一出现就在同一帧切 `[menu]`；诊断 `gmenu:` 行新增 `oop=0x..` 便于实机核对是哪个标志触发。F4 的 VISE 菜单打开时仍排除游戏菜单。
- **手机状态**（0.16.0 新增，0.17.7 重做，0.17.16 改用手机任务原生，0.17.17 加入手机相机，0.17.18 加入手机道具模型匹配）：手机 UI 打开或手机拿在手上时切到 `[phone]`，且优先级高于菜单检测和 `!state_ok` 回退。0.17.7 起改用 UI 信号：直接监听游戏把 phone home 对象注册/注销的 `_REGISTER_OBJECT`（RVA `0x044CCEE0`）/`_DATABINDING_UNREGISTER_OBJECT`（RVA `0x044CE460`），name `0x5AF9E133` 且 class type `0x910D6A0F` 时置“手机打开”，注销同一对象时清掉；插件用 MinHook 套在 core 已有的 E9 钩子外面，两边自然串联，卸载不会破坏 core 的 GameUI 功能。但该 UI 信号在关闭手机界面时即清零，**不表示手机已经收起**。0.17.16 起主判据改为 `PED::IS_PED_RUNNING_MOBILE_PHONE_TASK`（1.0.2.1：hash `0x7D0DA88AD501AD08`，签名 `h,b->b`，第二参数传 `FALSE`；与同版本 Kerosene 的“手机是否拿出”判断一致），从拿出手机到收起持续为真——取消锁定、关闭手机界面后仍为真，实机此时 `ps:` 可能只剩 `步行 搬运`；0.17.17 起再加入 `MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED`（1.0.2.1：hash `0xE2EB7E2EB1B8BA6C`，签名 `h->b`，手机相机任务激活时为真），手机相机 / AI爽窥期间即使手机任务暂时读不到也保持 `[phone]`。它和旧的 `phone_active`、`phone_state > 0` 以及 0.17.18 新增的 `phone_prop_held` 一起构成 `PlayerState::phone_in_use()`；手机模式 `_GET_PLAYER_MOBILE_PHONE_MODE` 与同一手机任务传 `TRUE` 的宽松结果只写诊断，不参与判定。0.17.18 起，`phone_prop_held` 由 `MOBILE::_GET_MOBILE_PHONE_MODEL_FOR_PED` 返回的手机模型与 `GET_ENTITY_MODEL(_GET_CURRENTLY_HELD_ENTITY / _GET_FIRST_ENTITY_PED_IS_CARRYING)` 的实体模型比较得到（1.0.2.1 hash：`0xC9C4698B309482AE` / `0x4B9A8E71926063E3` / `0xB0D3D66927F932D5` / `0x6DEF2C9A2589560C`），任一匹配即保持 `[phone]`；它不依赖瞄准标志。诊断 `phone:` 行给出 `hooks/mh/ui/home/calls`；`ps:` 行在任一手机信号或搬运时显示 `手机任务=1 手机相机=0 手机=0(状态9) 手机模式=0 手机道具=0 手机模型=0x… 手持模型=0x… 搬运模型=0x…`（`手机任务` 是上述原生，`手机相机` 是 cell cam，`手机`/状态是旧两个原生，`手机模式` 仅诊断，后三者是 64 位模型哈希），宽松结果与 `手机任务` 不一致时再显示 `任务宽松=1`；没有手机信号且不在搬运时没有这段。手机界面的“返回 / 收起手机”是手柄 B，模板里默认 `B = Backspace`；`[phone]` 里没写的键沿用 `[on_foot]`，写了的逐键覆盖，要禁用就写 `none`。0.17.14~0.17.17 曾用 `kTargeting` / `PlayerState::phone_lock_mode()`（步行 + 锁定 + 搬运）推测手机；0.17.18 起全部移除，普通搬运 + 瞄准不再算手机，也不会因为切到 `[phone]` 后 LT 从 Mouse2 变成别的键而制造 150ms 级往返。`poll_keymap_state()` 只要 `phone_table_active()`（即 `phone_in_use()`）成立就按 `[phone]` 处理并压过 `[menu]`，不依赖 phone home 钩子的 `ui` 是否置位，也不新增映射状态或模板段。退出键和图标都按 `[phone]` 表解析，不会再出现图标 Backspace、实际却按步行表 LCtrl 的情况。0.17.20 起 `on_tick()` 每帧调用 `fast_phone_active()`：手机 UI 钩子打开时直接为真，否则只执行 `Reader::poll_phone()` 的手机信号读取；结果与当前 `ac_keymap::state() == Phone` 不一致时立即调用完整 `poll_keymap_state()` 并写状态切换诊断。其它完整状态仍每 0.15 秒采一次；0.17.23 起暂停/商店菜单屏幕的边缘另做每帧快检（见上）。
- 文件名：优先 `advance_control\keymap.ini`（0.17.0 起的统一数据目录），其次 `.asi` 同目录的 `keymap.ini` / `advance_control-keymap.ini`。启动时一个都没找到的话，tick 每秒重试一次（不会刷日志），后放进去的文件不用重启游戏就能生效。
- 格式是 `[sticks]` + 十一个状态段 + `按钮 = 键1, 键2`（状态段里还能写 `LSUp` / `LSDown` / `LSLeft` / `LSRight` / `RSUp` / `RSDown` / `RSLeft` / `RSRight`）；解析器容忍 BOM、注释（`;` / `#` / `//`）、大小写、段名下划线；未知按钮 / 键名会让整份文件**加载失败并保留上一份**（避免手滑清空绑定），未知段只告警。
- 状态表是**逐键覆盖**（0.15.0）：当前状态表里写了的按钮就用它，`= none` 表示这个状态显式不映射，留空就沿回退链沿用上一张表的绑定。回退链：`[aiming]`、`[melee]` → `[on_foot]`；`[bicycle]` → `[vehicle_land]`；`[swimming]`、`[parachute]`、`[phone]` → `[on_foot]`；`[radio]` 不固定回退，按进入前的基态逐键继承（`DpadLeft` 始终继承基态，`View`/`Menu` 在电台状态始终不映射；0.17.21 起）；`[menu]` 不回退（菜单里没写的键就是没有）。这样 `[melee]` 只写 `X = Mouse1` 时，蹲下 / 手电 / 地图仍然沿用 `[on_foot]`，不会因为按了一下近战就整片失灵。状态段里的摇杆方向（0.17.8 起）也按同一条回退链逐方向覆盖；回退链里都没写的方向，最后用全局 `[sticks]` 兜底，写 `= none` 会连全局兜底一起关掉（例如 `[vehicle_land]` 里 `LSUp = Up`、`LSDown = none`，可以避免全局 W/S 同时触发左摇杆和油门/倒车）。诊断 `sticks:` 行按当前状态解析并标注 `(继承)` / `(全局 [sticks])`。
- **电台摇杆键优先**（0.17.24）：`[radio]` 状态里，当前解析出的八个摇杆方向（包括继承与全局 `[sticks]` 兜底）占用的键，不再触发任何按钮映射中的同名键（一个按钮写多个键时只屏蔽被占用的那个）；`DpadLeft` 是按住保持电台的键，始终沿用基态并保留，不受此屏蔽，`View`/`Menu` 原本就不映射。这样 `[radio]` 把 W/S 写成 `RSUp/RSDown`、而基态的 `[vehicle_land]` 本来就把 W/S 当 `RT/LT`（油门/倒车）时，按住 DpadLeft 开电台后按 W/S 只推右摇杆，不会同时压扳机。若确实需要同时按扳机，把 `[radio]` 的摇杆方向换成别的键。诊断 `bind:` 会在被占用的键后标 `(摇杆占用)`，`stat:` 不统计被屏蔽的按钮，`first_key_for_button_in_state()` / `icon_keys` 跳过被占用的键；其它状态没有这条规则。
- `[mouse]`（0.12.6）：`RightStick=1` 打开“鼠标移动 → 右摇杆”。每帧把 raw input 的 `lLastX/lLastY` 乘上 `Sensitivity`（百分比，100 ≈ 20 像素/帧打满）变成右摇杆偏转，累计转角和鼠标总位移成正比；`InvertY=1` 反转上下。和键盘摇杆同时按着时取幅度大的一侧。鼠标按键仍写在状态表里（`Mouse1`-`Mouse5`）。
- `[analog]`（0.12.6）：`LT=1`/`RT=1` 把对应扳机从“按下=255”改成按住后按 `RampMs` 从 0 压到 255、松开按 `ReleaseMs` 回位（默认 250/120 毫秒），适合油门/刹车半边；没打开的扳机保持数字量。
- **鼠标左右键屏蔽**（0.13.2/0.13.3）：游戏的鼠标读数走 `GameInput.dll`（`game_scarlett_master.exe` 静态导入它，唯一导入项是 `GameInputCreate`），XInput 钩子和 raw input 屏蔽都拦不到鼠标键。插件自己调一次 `GameInputCreate`，把鼠标/键盘/手柄三种读数的 vtable 指针**直接改掉**（比改函数体稳，`.rdata` 里的指针用 `VirtualProtect` 就能写）：**【高级控制】打开时 `GetMouseState` 的 `buttons` 直接清零**（光标位置与滚轮保留），鼠标左/右键不再触发游戏动作，只有状态表里绑定的 `Mouse1`-`Mouse5` 生效；关闭时原样透传。若游戏把鼠标键塞进 GameInput 键盘读数（`VK_LBUTTON` 等），`GetKeyState` 也会把这些条目剔掉。同时统计 `GetRawReport`（游戏自己解析 HID 报文）与 `IGameInput::GetCurrentReading` 按 kind 的调用次数，用来判断有没有绕路；`dinput8.dll` 也挂了 `DirectInput8Create` 计数器。挂不上时不报错，只重试；诊断文件 `gameinput:` 行能看是否接管成功。
- **原生 1:1 瞄准**（0.13.0，0.13.5 加固）：`[mouse]` 里 `NativeAim=1` 打开。不再把鼠标折成右摇杆，而是 hook 游戏每帧的视角函数 `look_pull`（RVA `0x00E4E3D0`，签名 `(LookInputBlock*, int mode)`，prologue `41 57 41 56 56 57 55 53`，与 `docs/architecture/gta6-scarlett-ecs-reference.md:573` 一致）。函数填完本帧的 heading/pitch 后，后处理按**同一个相机缩放**（`+0x30`/`+0x34`）把 `鼠标计数 × 灵敏度` 加进 `+0x00`/`+0x04`，并写 `+0x8c = 1.0f`（这一帧有视线输入）——转角只由鼠标物理位移决定，不再有摇杆的 ±32767 量化、死区和加速度曲线，和 vodka 的 `mouselook.rs` 同一套机制（它用改返回地址的汇编桩；本作签名只有两个寄存器参数，直接用 MinHook 普通 detour，函数返回后再改）。灵敏度水平/垂直分开：`AimSensitivityX`（左右）、`AimSensitivityY`（上下），默认都是 `0.0015` 弧度/计数（vodka 同款），只要不小于 `0.0001` 就行，**没有上限**（想多快就填多大）；旧写法 `AimSensitivity` 仍可用（同时设置两侧）；`InvertY` 同时作用于垂直方向。只在【高级控制】打开（输入屏蔽）时注入，且 `RightStick` 与 `NativeAim` 不要同时开（会把鼠标算两次）。挂不上时（镜像版本不符 / 游戏还没加载）每 3 秒重试，日志 `瞄准: 找不到 1.0.2.1 的 look_pull…` 或 `瞄准: 已挂钩 look_pull @ …`。
- **0.13.5 的崩溃修复**：游戏本体不一定就是进程主模块（vodka 把游戏装进 `cache\images\larp-image-<build>.dll`）。旧版按“进程里 prologue 匹配的任意 PE 镜像”找 `look_pull`，找不到就全进程按 24 字节特征码兜底——那次命中 9 处，挂到了别的函数上，一动鼠标就崩。现在改为：先用相机那份的 `auto_centre` prologue 认出**游戏镜像模块**，再在 `base + 0xE4E3D0` 校验 `look_pull` 的 prologue；对不上就只在这个镜像的可执行区里找特征码，**必须唯一命中且前一个字节是对齐填充**（`CC`/`90`/`00`），否则这次直接不挂并写日志（“挂错函数会崩游戏，所以这次不挂”），最多尝试 3 次。诊断文件新增 `game:` 行：游戏镜像基址、`base+0xE4E3D0` 处的 4 字节、是否已挂、来源（1=RVA 直挂 / 2=特征码）、调用/注入计数。
- **0.13.6 的 E9 跟随与备用通路**：整合包（vodka）会把游戏镜像里的 `look_pull` 原地改成 `E9 jmp rel32`（诊断里 `look_bytes=E9…`）。直接挂 E9 会让 MinHook 的相对跳转在 trampoline 里算错地址，所以 0.13.6 改成：读到 `0xE9` 就解出目标地址，目标处 prologue 匹配才挂目标（来源 `src=3`，日志“跟到 0x…，prologue 匹配，挂目标”）；不匹配就写日志并**改走备用通路**——屏蔽时把 `GetRawInputData`/`GetRawInputBuffer` 里的鼠标位移**原样放行**（只清 `usButtonFlags`/`usButtonData`，按键和滚轮照旧屏蔽），让游戏自己的视角计算吃这段位移，效果同样是 1:1，只是速度按游戏内鼠标灵敏度算（本插件的 `AimSensitivityX/Y` 只在 `look_pull` 钩子真正挂上时生效）。备用通路期间诊断 `input:` 行的 `raw_pass=` 会增长，`native_active` 也会置 1（`[mouse] RightStick` 自动让路，避免双份）。
- 键名支持 A-Z、0-9、F21-F24（**F1-F20 预留给其它操作，不让绑定，也不被输入屏蔽拦截**）、Space/Enter/Tab/Esc/方向键、`Shift`/`Ctrl`/`Alt`（不分左右）、`LShift`/`RShift`/`LCtrl`/`RCtrl`/`LAlt`/`RAlt`（左右分开，也认 `Left Shift`/`Right Control` 这种带空格的写法）、`Mouse1`-`Mouse5`、`WheelUp`/`WheelDown`（滚轮由 raw input 钩子累计后每帧取走）。
- 热重载：tick 每秒比较文件时间（`GetFileAttributesExW` 的 `ftLastWriteTime`），变化就重读；菜单【热重载按键绑定】调 `force_reload()`；成功后日志 `按键映射: 已加载 keymap.ini，共 N 条绑定`。
- 状态切换日志 `按键映射: 状态表 → …`，同一状态 2 秒内不重复；0.17.17 起每次状态切换都会写一份完整的 keymap 诊断（不受这 2 秒的日志节流），解析告警随加载日志一起打；0.17.20 起每帧手机快检触发的切换同样立即写；0.17.21 起 DpadLeft 按下/松开触发的电台状态切换也立即写；0.17.23 起菜单屏幕边缘和 F4 菜单遮住/露出触发的切换同样立即写。
- **状态 toast（0.17.10，0.17.14 加映射状态前缀，0.17.17 起替换旧 toast）**：tick 采样在算出当前映射状态后，把玩家状态文字（与原先菜单只读状态行同源的 `compact_player_state`，例如 `步行 冲刺 瞄准`）和该状态的 keymap.ini 段名（`ac_keymap::state_key()`：`on_foot` / `menu` / `phone` 等，越界为 `unknown`）拼成 `[<段名>] 状态：<文字>`（例如 `[on_foot] 状态：步行 冲刺`、`[phone] 状态：步行 锁定 搬运`、`[phone] 状态：步行 搬运`），映射状态或文字任一变化都调用 VISE GameUI 的 toast（`vise_gameui_api_v1.notice_show`，kind = TOAST）；0.17.17 起发送新 toast 后用 `notice_cancel` 取消上一条状态 toast，快速切换时屏幕上只保留当前状态，不会残留旧映射状态。插件不依赖 Luau，也不修改 core：启动时在当前 `vise_core.dll` 的可读数据节里定位已初始化的 `vise_gameui_api_v1` 表并校验（`size`/`version`/`available`/`ctx` 以及 `status`/`notice_show`/`notice_cancel`/`hud_show`/`hud_poll` 都在 core 可执行节内）；找不到时不弹 toast，只在 `debug=1` 时记一条日志。第一次有效采样只建立基线，不弹提示；文字变化才发送，文本按 UTF-8 截到 255 字节（前缀也计入截断）。诊断 `gameui:` 行给出 `api/available/toasts/fails`。
- 0.17.22 起诊断文件另有 `radio_guard:` 行：`raw=1` 表示挂上了 VISE 的 `vise_xinput_get_raw_state` 导出，`sdl=1` 表示挂上了 `SDL_GetGamepadButton`，`blocks=` 是菜单读到肩键并被清掉/拦下的次数；只在电台状态且菜单未打开时增长。
- 诊断文件（仅当 `advance_control.ini` 里 `debug=1` 时写）：`advance_control\advance_control-keymap.txt`（UTF-8 带 BOM，记事本能直接打开；**有变化才写**，不刷屏——开关、状态切换、按键按下/松开、计数第一次变化各留一块），每块以 `[时:分:秒.毫秒] 原因 block=… loaded=… calls=… applied=…` 开头，包含 `block=`（屏蔽是否打开）、`loaded=`、`calls=`（游戏在屏蔽中读手柄的次数）、`applied=`（真正叠上映射的次数），以及当前状态 / 生效的表 / 合成出的按钮与摇杆 / 每条绑定按键的 `(1)`、`(0)`。0.12.2 起另有 `xinput:`（`state`/`state_ex`/`caps` 各自被调用多少次）、`caller:`（屏蔽中是谁在读手柄，按模块名归类）与 `modules:`（`GameInput`/`dinput8`/`xinput1_3` 等是否加载）；0.12.3 再加 `input:`（游戏侧读键盘 `kb`、原始输入 `raw_kbd/raw_mouse/raw_hid/raw_buf` 各多少次——全 0 说明它根本不走这些 API）和 `mods:`（进程里名字带 input/hid/sdl/steam/x360 的模块清单）——用来判断游戏到底走哪条输入路径；0.13.3 起 `gameinput:` 行给出 `hooked=`（是否接管）、`read_m/read_p/read_k`（游戏请求鼠标/手柄/键盘读数的次数）、`mouse=`（真正读鼠标状态次数）、`zeroed=`（被清掉按键的帧数）、`key=`/`trimmed=`（键盘读数与被剔掉鼠标键的次数）、`raw=`（游戏自己解析 HID 报文的次数）、`dinput=`（`DirectInput8Create` 调用次数）——`read_m`/`mouse` 都不涨、`raw` 涨，说明游戏绕过了 `GetMouseState`，要另找路径。0.13.4 起还有 `exe:` 行（主模块路径、基址、`pe=` 是否 PE 映像、`look=preset/mismatch` 与 RVA `0x00E4E3D0` 处的 8 字节），`native:` 行加 `src=`（1=RVA 直挂、2=特征码兜底、3=跟随 E9 跳转）与 `mh=`（最近一次 `MH_CreateHook` 返回值，非 0 即失败原因）；0.13.6 起 `game:` 行尾加 `jump=`（E9 跳转目标，0=没有），`input:` 行加 `raw_pass=`（备用通路放行的鼠标位移次数）。0.13.7 起 `gameinput:` 行再加 `dinput_state=`/`dinput_zero=`（DirectInput 设备读状态次数 / 被清掉按键的次数）与 `msg=`/`msg_drop=`（`PeekMessage` 调用次数 / 被丢掉的鼠标按键消息条数）——这两组数就是判断左右键到底从哪条路径进来的依据。文件超过 1 MB 会自动清空重写。 0.14.8 起每次合成结果后还有一行 `stat:`，记每个按钮“按下边缘次数(按下帧数)”（例如 `X=5(37)`），按几次就应该是几次；边缘数明显偏少说明采样丢了。0.16.0 起首行后面多一行 `ps:`：角色状态一行；任一手机信号或搬运时显示 `手机任务=1 手机相机=0 手机=0(状态N) 手机模式=N 手机道具=0 手机模型=0x… 手持模型=0x… 搬运模型=0x…`，`手机任务` 是 `PED::IS_PED_RUNNING_MOBILE_PHONE_TASK`（第二参数 FALSE，拿着手机，锁定/未锁定都为 1），`手机相机` 是 `MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED`（0.17.17 起），`手机`/状态是旧的两个手机原生，`手机模式` 是 `MOBILE::_GET_PLAYER_MOBILE_PHONE_MODE`（仅诊断），`手机道具`/三个模型字段是 0.17.18 的模型匹配诊断；同一手机任务传 TRUE 的宽松结果只在与 FALSE 不一致时显示为 `任务宽松=1`。0.17.7 起另有 `phone:` 行（`hooks/mh/ui/home/calls`）确认 phone home UI 钩子；0.17.10 起另有 `gameui:` 行（`api/available/toasts/fails`），确认状态 toast 的 GameUI 桥定位和发送计数。输入屏蔽会保留 F1–F20 的键盘/原始输入，键位解析也不再允许绑定 F1–F20。

---

## 3. `advance_control.ini`

```ini
enabled=1              ; 输入屏蔽 + 按键图标替换
debug=0                ; 1=输出全部日志/诊断/trace/gfx dump；0（默认，没写也算0）=不输出
icon_block=1           ; 兼容键：启动时被 enabled 覆盖
virtual_pad=1          ; 1=映射表加载后手柄常驻（可中途开关高级控制）；0=启动前必须打开
camera_walk_disable=1
camera_ground_disable=1
camera_air_disable=1
camera_boat_disable=1
```

0.17.0 起，插件生成的所有文件都在 `.asi` 同目录的 `advance_control\` 文件夹里（没有就自动创建）：

| 文件 | 内容 |
|---|---|
| `advance_control\keymap.ini` | 按键映射（见 2.6） |
| `advance_control\icon\<键名>.png` | 按键图标素材 |
| `advance_control\advance_control-keymap.txt` | 按键映射诊断（仅 `debug=1` 时写，有变化才写） |
| `advance_control\advance_control-original-icons.gfx` | 截获的游戏原版图标影片（还原用的功能缓存，始终保留） |
| `advance_control\advance_control-input_icons*.gfx` | 改写变体 dump（仅 `debug=1` 时写，排查用） |
| `advance_control\advance_control-trace.txt` | 仅 `debug=1` 时的分步 trace |

旧的 `advance_control.ini` 仍在 `.asi` 同目录；`keymap.ini` 也还认 `.asi` 同目录那一份（方便升级），但优先用数据文件夹里的。

`debug=0`（默认，没写也是 0）时插件不向宿主输出任何日志，也不写诊断 txt、trace 和输入影片 dump；只停止产生新文件，旧文件不会自动删除。只有明确写 `debug=1` 才全部打开。`advance_control-original-icons.gfx` 是还原原版图标用的功能缓存，不受 `debug` 影响。

---

## 4. 日志与 trace

以下 `vise.log` 和 trace、gfx dump 只在 `advance_control.ini` 的 `debug=1` 时产生；`debug=0`（默认，配置缺失也算 0）时完全静默。

`vise.log` 里主要标记：

- 接管：`图标: 检测到启动器图标钩子 …已接管指针槽` / `图标: 指针槽原值是游戏镜像内的原函数`；
- 请求：`图标: 图标影片请求示例 kind=… name=…`，每窗口汇总 `图标: 本窗口影片请求 图标=N 其它=M（屏蔽=…，直通原版图标=K）`；
- 替换：`图标: 改写器自检通过（…）`、`图标: 已改写图标影片 … -> … 字节…`、`按键图标: …Main_Button_3 -> 按钮 X -> 键 R -> icon\R.png 32x32`；
- 没图：`按键图标: …Main_Button_3 -> 按钮 X -> 键 R，但 …\icon\ 里没有 R.png（保持原版图标）`；
- 美术：`aug:art captured/saved/using …`；
- 游戏UI：`游戏UI: 已定位 VISE GameUI 桥…` / `游戏UI: 找不到 VISE GameUI 桥…` / `游戏UI: toast 发送失败…`（后两者各只记一次）。

`advance_control-trace.txt`（仅 `debug=1` 时写）里的关键序列：

```
req kind=3 named=1 name=platform_xbsx.input_icons
serve:enter / serve:icon_enter / serve:answer_ok / serve:parsed addr=… len=…
serve:augment_ok 8687 -> 9890 inplace
aug:icons 38
aug:quads 29 / aug:sprite 703 children=1 body=15 like=1
aug:rebuilt 84336 swaps=38 replaced_bytes=…
aug:art captured 28148 icons=38 via kind0
```

`getdef[n] alt-hit` 表示重定向命中（对象在 `+0x10` 非 0），`getdef[n] alt` 全 0 表示该类不在当前 VM 的影片里；`getdef[n] orig` 表示没有重定向、用原名解析。

---

## 5. 构建与测试

```powershell
# 构建（cmake 不在 PATH 时用 VS 自带的）
cmake --build build-zhc\custom-plugins --config Release --target advance_control_asi

# 产物
custom-plugins\advance_control.asi
```

```powershell
# 离线宿主：加载 / 装钩子 / 卸载
.\build-zhc\hosts\offline-demo\Release\vise-sdk-host.exe (Resolve-Path custom-plugins\advance_control.asi).Path

# 合成测试（模块模式：输入屏蔽、相机、菜单注册）
.\build-zhc\ac-e2e\camtest.exe custom-plugins\advance_control.asi build-zhc\ac-e2e\fake\vise-menu.asi

# 映射镜像 + 接力 + 真实影片改写
.\build-zhc\ac-e2e\camtest.exe custom-plugins\advance_control.asi build-zhc\ac-e2e\fake\vise-menu.asi `
    --mapped --chain --movie (Resolve-Path custom-plugins\advance_control-input_icons_raw.gfx).Path

# 菜单注册探针
.\build-zhc\ac-e2e\ac_probe.exe custom-plugins\advance_control.asi build-zhc\ac-e2e\fake\vise-menu.asi

# keymap 解析 / 多键 / 状态切换 / 摇杆 / 热重载自测
build-zhc\tmp\build_keymap_test.cmd
build-zhc\tmp\keymap_test.exe
```

测试前设 `$env:AV_SHOW='0'`、`$env:LEGACY_WORKING_MODE='1'`；camtest 两种模式之间要删掉工作目录里的 `advance_control.ini`（模块模式会留下 `camera_walk_disable=0`，导致电影模式的默认值断言失败）。

`--movie` 段覆盖的六步：高级控制关→交追加变体；高级控制关点测试被拒；高级控制开+测试关→走假原版构建函数；高级控制+测试→kind 0 只缓存、kind 3 交 `memory:$…,<新长度>,0:darner:…`；关测试→回原版构建函数；关高级控制→回追加变体。菜单断言是 `submenus=1 items=8 toggles=6`。

---

## 6. 已知边界

- 只对 `1.0.2.1` 的 `0x0062F3388` / `0x001A30040` / `0x0058F2B90` / `0x00B69900` 有效；版本不匹配时跳过并写日志。
- 图标屏蔽只针对“抢同一个指针槽”的启动器；直接改流式资源字节（如 Victory 的 dstorage 重画）的启动器无法还原。
- 只改写名字里带 `input_icons` 的影片、只重定向 `platform_xbsx.input_icons.Main_Button_*` 类，其它原样返回。
- 已经画在屏幕上的提示不会自己重画；动态切换靠 `getDefinition` 只影响之后新建的提示。
- `kind 3` 答案不是 GFX（`RBF0` / zlib）时跳过并透传，不会崩。
- 游戏原版图标影片约 28 KB、启动器交回的那份约 90 KB 级；`advance_control-original-icons.gfx` 只收 4 KB–512 KB 的影片。历史 dump 里那份 3 MB 的影片是被旧版原地替换反复追加后的产物，不要拿它当原版依据。
- 测试图的颜色是 5 位量化的近似值；真要做动态图片需要另走“按图标重绘”的路线。

---

## 7. 版本历史（图标部分）

| 版本 | 变更 |
|---|---|
| 0.7.x | 名字里带 TEST 的字母形状，验证改写管线可用 |
| 0.10.x | 位图填充（tag 36）实测崩溃；多填充单形状画不出；最终定型“16×16 色块 + 每图标一张多填充形状 + 单子对象精灵” |
| 0.10.11 | 修掉 `serve_cached_movie` 的悬空指针（局部 vector 在赋值后析构，游戏稍后读已释放内存 → 闪退） |
| 0.11.1 | 影片里同时追加 `vise_test.*` 与 `vise_orig.*` 两套类，按开关重定向 |
| 0.11.2 | 原版形状 body 自带旧角色 id，追加前改写 id（否则精灵指向不存在的角色 → 图标空白） |
| 0.11.3 | 发现内嵌的原版美术来自被旧版改写的脏 dump（整片绿 TEST），改成“从当前影片克隆每个图标自己的定义” |
| 0.11.4 | 无条件重定向（为修“关测试后旧界面回不来”），副作用：两个开关都关也显示原版 |
| 0.11.5 | 截获游戏原版图标影片 `advance_control-original-icons.gfx`，`vise_orig` 用它做美术来源 |
| 0.11.6 | 重定向只在 `icon_block` 打开时执行；`kind 0` 始终缓存；屏蔽开+测试关 bypass 回游戏原版构建函数。**当前行为见第 1 节矩阵** |
| 0.12.0 | 添加键盘→Xbox 映射：`keymap.ini`（`[sticks]` + 八个状态表、一键多绑、每秒热重载 + 菜单动作）；`XInputGetState/Ex` detour 叠加映射；移除【屏蔽启动器按键图标】菜单开关（`icon_block` 变量保留，跟随 `enabled`）；新增 `keymap_test.exe` 离线自测 |
| 0.12.1 | 映射改成**只在高级控制（屏蔽）打开时生效**：屏蔽挡掉其它启动器/键盘输入后，XInput 只返回这张表合成的按键；高级控制关闭时完全不干预。顺带让屏蔽期间滚轮仍能喂给映射；新增诊断文件 `advance_control-keymap.txt`（合成结果、调用/叠加计数、每条绑定的按键状态） |
| 0.12.2 | 伪造 `XInputGetCapabilities`（屏蔽时 0 号槽报“已连接的标准手柄”），并补挂 `xinput1_3/9_1_0` 的状态与能力钩子；摇杆 Y 轴按 XInput 约定改成“负=上”；诊断文件加 `caller:`（谁在读手柄）与 `xinput: state/state_ex/caps` 计数、`modules:`（GameInput/dinput8 是否加载） |
| 0.12.3 | 排查“映射合成成功但游戏不动”：诊断文件加 `input:`（游戏侧读键盘 / raw input 各多少次）与 `mods:`（进程输入相关模块清单）；`keymap.ini` 启动时没找到会每秒重试（后放文件不用重启） |
| 0.12.4 | 实机验证映射可用：**游戏只在启动时绑定手柄设备**，必须带 `enabled=1` 进游戏（中途再开高级控制不生效）；摇杆 Y 方向改回“正值 = 上”（0.12.2 的“负=上”导致 W/S 反向） |
| 0.12.5 | 新增 `virtual_pad=1`（默认）：映射表加载后 0 号槽从启动起就报“已连接”，**高级控制可以进游戏后再开关**，不用重启；`XInputGetState/Ex/Capabilities` 在关着时都喂中立/伪造值。设 `virtual_pad=0` 退回 0.12.4 行为 |
| 0.12.6 | 补上剩下的输入：`[mouse]`（鼠标位移 → 右摇杆，灵敏度/反转可调）与 `[analog]`（LT/RT 按住渐压、松开渐回，可调 RampMs/ReleaseMs）；raw input 缓冲路径也会喂鼠标；诊断文件 `cfg:` 行显示这两项 |
| 0.13.0 | 原生 1:1 鼠标瞄准：`[mouse] NativeAim=1` 时 hook `look_pull`（`0x00E4E3D0`），函数返回后按相机缩放把鼠标位移加进 heading/pitch，绕开摇杆量化与死区；`AimSensitivity` 弧度/计数（默认 0.0015）；挂不上每 3 秒重试；诊断文件加 `native:` 行 |
| 0.13.1 | 原生瞄准水平/垂直灵敏度分开（`AimSensitivityX`/`AimSensitivityY`，旧 `AimSensitivity` 同时设置两侧）；键名支持左右修饰键（`LShift`/`RShift`/`LCtrl`/`RCtrl`/`LAlt`/`RAlt`，也认 `Left Shift` 这种带空格写法），`Shift`/`Ctrl`/`Alt` 仍表示不分左右 |
| 0.13.2 | 鼠标左右键屏蔽：游戏的鼠标走 `GameInput.dll`（静态导入 `GameInputCreate`），改为 hook `IGameInputReading::GetMouseState`，【高级控制】打开时 `buttons` 清零（位置/滚轮保留），鼠标键只由 keymap 表决定；`GetKeyState` 里的 `VK_LBUTTON` 类条目也会剔除；诊断文件加 `gameinput:` 行 |
| 0.13.3 | 鼠标屏蔽改为直写 vtable 指针（不再 MinHook 改函数体），鼠标/键盘/手柄三种读数分别接管；补 `GetRawReport` 与 `GetCurrentReading` 计数、`DirectInput8Create` 探针；`gameinput:` 行扩成 `read_m/read_p/read_k/mouse/zeroed/key/trimmed/raw/dinput`；瞄准灵敏度只保留最小值 `0.0001`，取消上限 |
| 0.13.4 | `look_pull` 挂不上时的兜底：RVA 处字节不匹配就按 24 字节特征码全进程扫描；诊断文件新增 `exe:` 行（主模块路径、基址、是否 PE、`look=preset/mismatch` 与该处前 8 字节），`native:` 行加 `src=`（1=RVA 2=特征码）与 `mh=`（MinHook 返回值），`gameinput:` 加 `dll=` |
| 0.13.5 | 崩溃修复：只在“用 `auto_centre` prologue 认出的游戏镜像模块”里找 `look_pull`；特征码必须唯一命中且前一字是对齐填充，否则不挂；`game:` 行给镜像基址与该处 4 字节 |
| 0.13.6 | 整合包把 `look_pull` 改成 `E9 jmp` 时跟随跳转目标（`src=3`）；目标也对不上就改走备用通路：屏蔽中放行鼠标位移、只清按键（`raw_pass=` 计数），让游戏自己的视角计算吃这段位移，同样是 1:1 |
| 0.13.7 | 鼠标左右键的最后两条来路：接管 `IDirectInput8::CreateDevice` 与设备 `GetDeviceState`（屏蔽中把偏移 12 起的按键字节清零），并过滤窗口消息里的 `WM_*BUTTON*`（只丢按键、移动和滚轮照过）；诊断加 `dinput_state`/`dinput_zero`/`msg`/`msg_drop` |
| 0.13.8 | 修 0.13.7 的短路 bug：`any_key = … \|\| install_message_filter()` 让消息过滤器在键鼠钩子成功时根本不会被安装（诊断里 `msg=0` 就是这个原因）；改成先安装再汇总，窗口鼠标按键这轮才真正生效 |
| 0.14.0 | 新增第 9 个状态 `[menu]`（主菜单 / 暂停菜单，光标可见时优先级最高）；菜单检测 = 光标可见 + 前台窗口是本进程 + 光标在窗口内；启动器把鼠标左键当 A 的行为在屏蔽中挡掉后，可用 `A = Enter` 让键盘确认菜单；状态调试后缀显示 `菜单=` |
| 0.14.1 | 菜单检测诊断：诊断文件新增 `menu:` 行，把 `open/show/fg_ours/inside/pos/fg_pid/fg_exe/wnd` 逐项写出来（`fg_exe` 不是本进程就说明菜单在别的进程里）；新增 `hooks:` 行（`ok/failed/msgs`），确认输入钩子和窗口消息过滤器到底装没装上 |
| 0.14.2 | 修“开屏蔽后 F4 打不开菜单”：①菜单模块不再写死 `vise-menu.asi`，按 `.asi`/`.dll`/文件名含 `vise-menu`/导出 `vise_menu_get_ext_v1` 依次识别；②`F4`、`Insert` 永远放行（屏蔽只针对游戏，不能把玩家锁在菜单外），`GetKeyboardState` 整块清零时也保留这两键；③诊断加 `kb=`（键盘 API 调用总数）/`kb_block=`（被挡次数）/`raw_seen=`（原始输入调用总数）/`kb_caller:`（被挡调用点按模块归类）/`hooks: menu_mod=` |
| 0.14.3 | 菜单开着时输入全部放行：每 0.15 s 调一次菜单 ABI 的 `is_menu_open`，写进 `menu_vis=`；屏蔽判断从 `blocking()` 改为 `block_input() = 【高级控制】开着 && 菜单没开`，键盘 / 原始输入 / XInput / GameInput / DInput / 窗口消息全走这一条；效果：开着屏蔽也能在菜单里用键鼠，关掉菜单立刻恢复屏蔽；`[menu]` 状态也优先用这个信号（比光标启发式可靠），`menu_mod=0` 不影响 |
| 0.14.4 | `[menu]` 只针对**游戏自己的菜单**（启动器主菜单 / 游戏内暂停菜单），F4 的 VISE 菜单不算（它开着时不切 `[menu]`）；屏蔽判断回到 0.14.2 的 `blocking()`（F4 / Insert 仍永久豁免），F4 菜单保持原来的控制；前台窗口不是本进程时退回到本进程的可见窗口再判光标是否在里面；诊断 `menu:` 改为 `gmenu:`（`open/show/inside/fg_ours/state_ok`） |
| 0.14.5 | 游戏菜单判据换了：启动器主菜单用自绘光标、系统光标是隐藏的，所以现在靠“ECS 玩家状态读不到（世界还没起来）”或“相机更新停了 >700 ms（暂停/菜单）”判定，光标可见仅作为加分项；对应地相机 detour 里记 `g_camera_last_ms`，诊断 `gmenu:` 多出 `cam_stall/cam_idle/cursor_menu`；F4 菜单仍然不算游戏菜单；`[menu]` 表已包含 Xbox 完整 16 个按键 |
| 0.14.6 | 启动器主菜单不再被屏蔽：屏蔽判断改成 `block_input() = 【高级控制】开着 && 世界已经起来`，`world_ready` 在 ECS 玩家状态第一次读到时锁定为 true；之前一进游戏就屏蔽，启动器菜单靠 `GetAsyncKeyState` 读键又没人读手柄，导致连“进入游戏”都点不了；诊断 `hooks:` 行加 `world=` |
| 0.14.7 | 启动器菜单也挡鼠标键：新增 `block_mouse()`（只看【高级控制】开关，不看 `world_ready`），`GetAsyncKeyState`/`GetKeyState`/`GetKeyboardState`/原始输入/GameInput/DInput/窗口消息里的鼠标键一律清掉，左键不会再替启动器点“开始游戏”；键盘仍等世界加载后才屏蔽，菜单可以用键盘走。LT/RT 跨状态继承：当前表没写 LT/RT 时沿回退链用上一张表的绑定（`[aiming]` 不写 LT 也能按住瞄准），右键=LT 瞄准不会再一按一放地跳，诊断 `bind:` 行标 `(继承)` |
| 0.14.8 | 按键不再受 tick 频率限制：XInput detour 每次读状态时，如果缓存超过 2 ms就当场重采样（游戏实测 200+ 次/秒读手柄，tick 只有几十 Hz，两次 tick 之间的快速点按原来会整段丢掉，表现成“按好几次才响应一次”；摇杆是连续量所以看不出来）；诊断每次合成结果后多一行 `stat:`，记每个按钮的按下边缘次数/按下帧数。 |
| 0.14.9 | 加“到底是谁在抖”的证据：每次合成后的诊断多一行 `padchg:`，记游戏看到的按钮位变化总次数和最近几次变化的间隔（毫秒）。按住一个键不松时 n 只该 +1；n 一直涨、dt 有规律（比如 150ms）就说明是我们这边的状态/屏蔽在闪，而不是游戏把一次按下当成了多次。 |
| 0.15.0 | 状态表改成**逐键覆盖**：本状态写了就用本状态，`= none` 显式不映射，留空沿回退链继承上一张表（原来“写了 `[melee]` 段就等于整张表替换”，没写的按钮整片失效——按 R 打出近战以后蹲下、手电、地图一起失灵，看起来像按键时好时坏）；同时补上模板里早就写着、但解析器不认的 `= none`（以前写它会当成未知按键，整份文件加载失败并保留旧表）；诊断 `bind:` 行对继承来的绑定标 `(继承)`，`[menu]` 仍不回退 |
| 0.16.0 | 新增**手机状态**：角色把手机拿出来（`MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE`）时切到 `[phone]`，优先级在 `menu` 之后、跳伞之前；手机界面里“收起手机”是手柄 B，模板默认 `B = Backspace`。`[phone]` 回退到 `[on_foot]`（没写的键照常用，写了的逐键覆盖，不写这一段也不会整片失灵）。诊断新增 `ps:` 行（角色状态一行，含 `手机=1(状态N)`），菜单状态调试行加 `手机=`；键名解析补上 `Back`（等同 `Backspace`）。 |
| 0.16.1 | 修 `[phone]` 只生效一秒：`MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE` 只在举起手机那一瞬返回 1，界面还开着就回 0，于是手机打开后状态很快掉回 `on_foot`——按 Backspace 没反应、方向键也操作不了手机（那段时间 B 还是 `LCtrl`，所以反而能用 LCtrl 关掉）。改成 `phone_active || phone_state > 0`：`MOBILE::_GET_MOBILE_PHONE_STATE_FOR_PED` 在界面开着期间稳定为 9，收起后回 0 / -1。 |
| 0.17.2 | 量化网格 16×16 → 32×32（两个字符以上的键名才看得清）；仓库里自带一套生成好的键帽图标 `custom-plugins\advance_control\icon\`（92 张，A–Z / 0–9 / F1–F24 / 方向键 / 鼠标 / 滚轮 / 各种功能键），生成器是 `advance_control\tools\gen_key_icons.py`（Pillow，可换字号、颜色、`--opaque`） |
| 0.17.4 | 修“启动菜单里图标替换一次都没发生”：把指针槽里原来那个取影片函数本身也钩住（MinHook，`icon:` 行 `pre=1` 表示成功），游戏在插件接管前缓存了函数指针也能拦住；detour 加重入保护（重入直接走原构建函数 / 跳板）；卸载时摘掉该钩子并用原始槽值还原 |
| 0.17.3 | 修启动菜单图标不替换：①`getDefinition` 重定向（`vise_test.*`）重新装回来并跟【高级控制】开关装卸；②影片地址槽改回接力启动器自己的构建函数（0.17.0 直接调游戏原函数会绕过启动器）；③诊断文件没变化也每 2 秒写一条（以前哈希不变就永远停写，看起来像插件死了）；④`icon:` 行加 `ready=` / `redirect=`。 |
| 0.17.1 | 诊断文件里加 `icon:` / `icon_keys:` / `icon_class:` / `icon_map:` 四组行：接管状态、每个按钮取的是哪个键的图（有/缺）、影片里真实的图标类名、每个图标实际的映射结果；日志里的图标映射从游戏线程搬到 tick 线程（detour 里打日志会和 tick 抢）；诊断文件表头跟着版本走（版本变了就重开一份，不再永远停在装第一版时写的版本号上） |
| 0.17.0 | 图标替换正式上线：去掉【图标替换测试】开关，高级控制一开就接管图标影片；按 `advance_control\icon\<键名>.png` 给每个手柄按钮画对应键盘键的图（一个按钮多绑定时只取第一条），没图的按钮保持原版；只做原地替换，不再生成 `vise_test.*`/`vise_orig.*` 类、也不再安装 `getDefinition` 重定向；截获原片只用于改写；插件生成的文件（keymap.ini、icon\、诊断日志、gfx dump、trace）统一进 `.asi` 同目录的 `advance_control\` 文件夹 |
| 0.17.5 | 修“图标全是原版、一张都没换成图”：`Main_Button_<N>` 的 `N` 一直按 XInput 顺序当成 `1→A … 16→Menu`，但游戏 `input_icons.gfx` 的真实编号是 `A=30 B=31 X=32 Y=33 LB=34 LT=35 RB=36 RT=37 Menu=38 View=39`、`L3=16 R3=25`、十字 `4/5/6/7`（与 `core/src/kit_atlas.cpp` 一致）；0.17.x 按 `icon\<键名>.png` 取图后，真实编号几乎都落到“无对应按钮 / 编号超出范围”而被跳过，于是整片保持原版（0.16.x 的测试模式不看编号、所有图标塞同一张图，所以那时能显示）。编号→按钮映射移进 `keymap.cpp` 的 `icon_index_to_button()` 并加了 16 条单测；组合方向 / 双摇杆图标保持原版 |
| 0.17.6 | 图标样式改为**黑底、白边、白字**，空格/回车/退格/Tab/Shift/CapsLock/PageUp/PageDown/Delete/Home 等改用键盘常见符号（`advance_control\tools\gen_key_icons.py` 同步更新，92 张图标重新生成）；修“启动主菜单图标显示的是 on_foot 的 Space/LCtrl/Tab/Q”：图标取键改为按**有效状态**（启动主菜单 `world_ready=false` 或菜单打开时走 `[menu]`，游戏内按 keymap 当前状态），并在 `first_key_for_button_in_state()` 里按状态回退链解析（`[menu]` 不回退）；改写器为每个有图的 `(按钮, 键)` 生成 `vise_test.input_icons.Main_Button_<N>_<键名>` 变体类，`getDefinition` 按当前有效状态重定向到对应变体，原地替换用构建时有效状态那一份；图标影片缓存按状态区分；诊断改为 `icon_keys[<状态>]:` / `icon_map: … (<状态>) -> …` |
| 0.17.7 | 修 `[phone]` 时好时坏：手机 UI 打开改用 phone home 对象注册/注销信号（`_REGISTER_OBJECT` RVA `0x044CCEE0` / `_DATABINDING_UNREGISTER_OBJECT` RVA `0x044CE460`，name `0x5AF9E133`、class type `0x910D6A0F`），MinHook 套在 core 已有的 E9 钩子外面；手机打开时无条件优先 `[phone]`（压过菜单检测和原生电话任务状态），图标有效状态同源；钩子装不上才退回 `phone_active || phone_state > 0`。F1–F20 改为保留键：不被键盘/原始输入屏蔽拦截，keymap 解析拒绝绑定（F21–F24 仍可绑定）；诊断新增 `phone:` 行 |
| 0.17.8 | 摇杆支持按状态覆盖：十个状态段都能写 `LSUp/LSDown/LSLeft/LSRight/RSUp/RSDown/RSLeft/RSRight`，留空沿状态回退链继承，链走完用全局 `[sticks]` 兜底，`= none` 可关闭全局兜底；解决全局 WASD 左摇杆与载具 W/S 油门/倒车冲突。模板每个状态段都列出 8 个摇杆方向；诊断 `sticks:` 按当前状态解析并标注继承/全局来源 |
| 0.17.9 | 所有日志输出统一由 `advance_control.ini` 的 `debug` 控制：默认 0（没写也是 0），只有明确写 `debug=1` 才向宿主输出日志，并生成诊断文件、trace 和输入影片 dump；`debug=0` 时这些文件不再写入（旧文件不删）。配置加载提前到插件入口最前面，`advance_control-original-icons.gfx` 作为功能缓存始终保留 |
| 0.17.10 | 移除菜单里的只读玩家状态行（`状态：…`），改为玩家状态文字变化时通过 VISE GameUI 发 toast（`vise_gameui_api_v1.notice_show`，kind = TOAST）：插件在当前 `vise_core.dll` 的可读数据节里定位并校验已初始化的 GameUI 表，不依赖 Luau、不修改 core；首次采样只作基线，找不到桥时仅在 `debug=1` 下记一条日志；新增 `gameui:` 诊断行，移除 `state_debug` 配置 |
| 0.17.11 | 修改装车等游戏内界面 `[menu]` 状态时有时无：在原有光标/相机/ECS 判据之外，直接读取 GTA VI 1.0.2.1 HUD Screen Table 的 ShopMenu/PauseMenu 可见性，复刻游戏自己的 vtable/状态/可见位判断并作为显式菜单条件；全部 `read_guarded` 只读、不调用游戏函数，读失败静默回退。诊断 `gmenu:` 加 `hud_shop/hud_pause` |
| 0.17.12 | 修 `[menu]` 等界面里 LB/RB 图标显示成别的键（如 Tab/Q）：游戏 `input_icons.gfx` 的 38 个基础 `Main_Button_N` 类部分只登记在 `ExportAssets`（tag 56），旧改写器只遍历 `SymbolClass`，这些按钮既没有变体也没有原地替换。现在合并读取 `ExportAssets`，图标发现按名称去重并取有 shape/sprite 定义的 id；原版美术捕获链路同步合并；合成自检新增一个仅登记在 `ExportAssets` 的 `Main_Button_34` 并校验其变体被生成 |
| 0.17.13 | 修复原版图标美术缓存路径：此前 `icon_art_path()` 仍把 `advance_control-original-icons.gfx` 写到 `.asi` 同目录，与 0.17.0 统一数据目录的约定不符；现在写入 `advance_control\`，旧位置的缓存不再读取（可手动删除） |
| 0.17.14 | 修“AI爽窥 / 车辆解锁时退出图标显示 Backspace 但实际要按 LCtrl”：拿出手机并锁定目标（`phone_in_use() && kTargeting`）时，即使 phone home 钩子的 `ui` 标志未置位也归入现有 `phone` 状态并优先于 `menu`，直接复用 `[phone]` 表（默认 `B = Backspace`），不新增映射状态或模板段；状态 toast 改为以当前映射状态段名开头（`[on_foot] 状态：…`、`[phone] 状态：…`），映射状态或玩家状态文字变化都会弹；新增 `ac_keymap::state_key()` |
| 0.17.15 | 修“手机锁定 / AI爽窥时映射状态变成 aiming”：该模式下 `phone_in_use()` 可能为 0，新增 `PlayerState::phone_lock_mode()`（步行 + 锁定 + 搬运），在 `keymap_state_for()` 与 `poll_keymap_state()` 中归入现有 `phone` 状态（仍复用 `[phone]`，不新增映射状态）；修“战斗机等飞行载具被判成 `vehicle_land`”：`GET_VEHICLE_CLASS` 返回的是 eVehicleClass（0..29）不是车型，改用 `GET_ENTITY_MODEL` 的 64 位模型哈希 + `IS_THIS_MODEL_A_PLANE` / `IS_THIS_MODEL_A_HELI` 模型谓词判定飞机，保留类号 15/16 兜底 |
| 0.17.16 | 修“取消手机锁定 / 关闭手机界面后手里还拿着手机，状态却掉回 on_foot”：`phone_in_use()` 新增 `PED::IS_PED_RUNNING_MOBILE_PHONE_TASK`（VI 1.0.2.1 hash `0x7D0DA88AD501AD08`，第二参数 `FALSE`），从拿出手机到收起持续为真，取消锁定后 `ps:` 只剩 `步行 搬运` 时也识别为 `phone`；`poll_keymap_state()` 以 `phone_in_use() || phone_lock_mode()` 压过 `[menu]`，仍复用 `[phone]`、不新增映射状态；`ps:` 诊断改为显示 `手机任务=1 手机=0(状态N)` |
| 0.17.17 | 修“手机锁定 / AI爽窥时图标和按键状态来回变、显示 phone 但按键不是 phone 表”：图标有效状态直接取 `ac_keymap::state()`，与输入绑定同源，不再单独按 phone UI/world_ready/g_menu_open 提前切表；`phone_in_use()` 加入 `MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED`（VI 1.0.2.1 hash `0xE2EB7E2EB1B8BA6C`，签名 `Ped->BOOL`，手机相机 / AI爽窥激活时为真）；同一 `IS_PED_RUNNING_MOBILE_PHONE_TASK` 传 `TRUE` 的宽松结果和 `_GET_PLAYER_MOBILE_PHONE_MODE` 只写诊断、不参与判定；`ps:` 增加 `手机相机=… 手机模式=…` 与不一致时的 `任务宽松=…`；每次状态切换都写完整 keymap 诊断（不再被 2 秒日志节流吞掉）；新状态 toast 发送后取消上一条状态 toast |
| 0.17.18 | 修“搬运物品 + 锁定被误判成 AI爽窥，状态和 aiming 每 150ms 来回震荡”：移除 `phone_lock_mode()`（步行 + 锁定 + 搬运）兜底及 `poll_keymap_state()` / `keymap_state_for()` 对它的使用；该兜底会在普通手持物 + 瞄准时切到 `[phone]`，使 LT 从 Mouse2 变成别的键、锁定消失后又切回 on_foot，循环往复。改在 `PlayerState::poll()` 中比较 `MOBILE::_GET_MOBILE_PHONE_MODEL_FOR_PED` 与 `GET_ENTITY_MODEL(_GET_CURRENTLY_HELD_ENTITY / _GET_FIRST_ENTITY_PED_IS_CARRYING)`，模型匹配时置 `phone_prop_held`（不依赖瞄准标志）并加入 `phone_in_use()`；诊断增加 `手机道具=…`、`手机模型=…`、`手持模型=…`、`搬运模型=…`（64 位模型哈希） |
| 0.17.19 | 为“有时掏出手机启动 AI爽窥时只有图标不对、按键映射正常”增加图标流程诊断（不改状态判定和图标选择）：`icon_flow:` 按 keymap 状态累计 `req`（按名请求 `input_icons` 影片）、`build`（新建改写影片变体，kind 0/3 都计）、`getdef`（图标类 `getDefinition` 查询）、`hit`/`miss`（变体命中/落空）以及 `getdef_all/hit_all/miss_all`；`icon_event:` 保留最近 8 条本地时间的 req/build/getdef 事件及详情，用于核对图标请求/类查询发生在哪次状态切换前后。`icon_keys` 只表示当前状态配置，不表示游戏已缓存并画在屏幕上的旧影片 |
| 0.17.20 | 修“AI爽窥启动瞬间只有图标有时按步行表显示”：0.17.19 日志里手机打开后第一批 `getDefinition` 图标类查询比每 0.15 秒的完整状态采样早 14–45ms，同一按钮的图标类查询在切表前后分别按 `on_foot` 和 `phone` 解析。新增 `PlayerState::Reader::poll_phone()` 只读手机任务/相机/道具等手机信号；`on_tick()` 每帧先跑 `fast_phone_active()`，与当前 `ac_keymap::state()==Phone` 不一致就立即完整采样并切表，不再等 0.15 秒轮询，切换诊断照常写。图标 `getDefinition` 钩子仍不调用任何原生 |
| 0.17.21 | 新增第 11 个状态 `radio`（电台操作/电台菜单）：在 `on_foot` / `vehicle_land` / `vehicle_air` / `swimming` / `parachute` 里按住 DpadLeft 时进入（按下边沿进入、松开或基态不再允许时退出，`keymap_state_for()` / `poll_keymap_state()` 增加电台优先级，`on_tick()` 按 DpadLeft 边沿即时切表），`[radio]` 表没写的键沿用进入前基态；`DpadLeft` 始终沿用基态（切进电台后不被改掉），`View`/`Menu` 在电台状态始终不映射；LB/RB 等其余按钮可在 `[radio]` 里逐键覆盖（`= none` 也可用）。触发只依据 DpadLeft 按住状态，不单独检测游戏电台界面是否真的打开。 |
| 0.17.22 | 修“电台状态里按切台键会误呼出 VISE 菜单”：菜单的 RB+DpadLeft / LB+DpadRight 呼出组合与电台一直按住的 DpadLeft 冲突，且切台键（用户是 RB=E）一按就弹菜单，状态被切到 `[menu]`，`[radio]` 的自定义摇杆配置也随之失效。在不修改 VISE 菜单源码的前提下，新增 `advance_control/ac_radio_guard.hpp` 与 `ac_input.cpp` 的菜单肩键过滤：仅当 `ac_keymap::state()==Radio` 且 VISE 菜单未打开时，对菜单模块调用方清掉 `vise_xinput_get_raw_state` / 放行的 `XInputGetState` 结果中的 LB/RB 位（`0x0300`），并让 `SDL_GetGamepadButton` 对 SDL 肩键 9/10 返回 false；游戏和 F4 打开的菜单都不受影响。SDL3 在插件初始化后加载时，`on_tick()` 每 tick 通过 `ensure_menu_guard_hooks()` 重试挂钩。诊断新增 `radio_guard:`（`raw`/`sdl`/`blocks`）。`[radio]` 的 `RSUp/RSDown/RSLeft/RSRight` 逐方向覆盖本身已由 keymap 单测确认；菜单不再抢占状态后，自定义右摇杆不会因状态落到 `[menu]` 而退回全局 `[sticks]`。 |
| 0.17.23 | 修“设置菜单里的 LB/RB 图标仍显示进入菜单前的键（开车时 Tab/Mouse1、步行时 Tab/Q），但实际按键已经是 `[menu]` 的 Q/E”：按键图标按影片构建时的有效状态固定，游戏打开暂停/设置菜单时可能在 0.15 秒完整状态轮询前就请求图标，影片被烤成上一状态。现在 `on_tick()` 每帧用 HUD Screen Table 的 `PauseMenu`/`ShopMenu` 可见性做快速探测（排除 F4 的 VISE 菜单），屏幕出现/隐藏（或 F4 菜单遮住/露出）时立即完整采样并切到 `[menu]` 或回退状态，图标仍只读 `ac_keymap::state()` 与输入同源；相机/光标后备判定仍按 0.15 秒轮询。新增 camtest 假 HUD PauseMenu 的 10ms 快切回归，版本升到 0.17.23。 |
| 0.17.24 | 修“按住映射为 DpadLeft 的键开电台时，`[radio]` 自定义 `RSUp=W`、`RSDown=S` 不生效”：`[vehicle_land]` 本来就把 W/S 映射到 `RT/LT`，`[radio]` 没覆盖这两个按钮，于是按 W/S 会同时触发 RT/LT 和右摇杆；诊断里 0.17.23 电台状态的 `LT/RT` 计数随 W/S 按下增长。现在电台状态下摇杆方向占用的键不再触发同名按钮（`DpadLeft` 始终沿用基态并保留），W/S 只推右摇杆；其它状态不受影响。`bind:` 对被占用的键标 `(摇杆占用)`，`stat:` 不计、`first_key_for_button_in_state()`/图标按键跳过它们；keymap 单测补上继承 RT/LT 冲突、按钮多键与 DpadLeft 例外回归。 |
| 0.17.25 | 修“地图界面时不时切换状态失败”：地图/暂停不一定让 HUD `PauseMenu`/`ShopMenu` 可见，旧版只能等相机停滞 >700ms、光标或 ECS 兜底，常晚于界面请求图标/输入或漏判。每帧 `read_guarded` 读取游戏 Out-of-Play Flags（`0x09848C01` front end active、`0x0ABBE2E0` user pause、`0x0ABBE2E1` menu pause、`0x07446278` system pause、`0x07453ED0` extra pause、`[0x09E24DF8]+0x14` modal），任一非零并入菜单信号；`on_tick()` 在标志变化的那一帧立即完整采样并切 `[menu]`，`probe_menu()` 同步兜底。诊断 `gmenu:` 加 `oop=`；camtest 新增 fake user pause 的 10ms OOP 快切回归，`game_menu_test` 补全部 6 个标志、modal 无效指针与无 base 测试；版本升到 0.17.25。 |
