# 中文界面（Chinese UI）

VISE `v0.3.2-zhc` 起（`v0.4.0-zhc` 继续），`vise-menu` 叠加菜单、`vise-mnk` 与 `vise-vfs`
注册到菜单里的子页，
以及 `scripts/Install-VISE.cmd` 一键安装器都以简体中文显示。菜单模型本身仍保存英文原文，
中文由**显示期词典**替换：`vise_menu::zh::localize()` 查到词条就返回中文，查不到就原样返回
英文，因此任何漏翻的词条都只会回落到英文，不会显示空白或乱码。

## 翻译范围

| 位置 | 说明 |
| --- | --- |
| 菜单页标题、副标题 | 显示时经词典替换；面包屑逐段替换，`MAIN` 保持英文。 |
| 行标签、描述、选择项、数值尾注 | 行标签/描述/选择列表/`right_text` 在绘制前替换，搜索时按英文匹配。 |
| 右键设置页、载具/武器/传送/外观等全部训练器页 | 共 1371 条词条，覆盖 `trainer.cpp` 中所有 `make_*` 行与页面元数据（含 0.4.0 新增的 `Font Size`、`Reload Eligible Plugins`）。 |
| 提示气泡（toast） | `Trainer::notify()` 的静态文案入词典；含运行时数值的文案按前缀规则翻译。 |
| HUD 与外壳文字 | `XYZ`/`HDG`/`TIME`/`FPS`/`NOCLIP`/`BACK`/`FILTER:`/`INPUT` 等外壳字符串。 |
| `vise-mnk` 子页 | `PC 鼠标键盘（vise-mnk）` 及其全部开关、滑杆、状态行。 |
| `vise-vfs` 子页 | `VISE 虚拟文件系统（mods/ 与 stream/）` 及其开关、操作、L1/L2 状态行。 |
| 安装器 | 菜单、`/help`、交互提示、报错与卸载输出全部中文；脚本以 UTF-8 保存并在启动时 `chcp 65001`。 |

不翻译的内容：`vise.log` 日志、`vise.ini`、`vise-menu-settings.json` 等配置键、菜单扩展 ABI 的
导出名、Luau 脚本 API、游戏自带界面与字幕、以及脚本作者通过 `vise.gameui.notice` 自行提供的文案。
上游 0.4.0 新增的 UI Kit（`scripts/lib/ui_kit.luau`）页面文字也由脚本自身提供，仍为英文，不在本词典范围。

## 搜索与键盘

- `/` 或 `Ctrl+F` 仍按**英文原文**匹配，因此习惯英文名的玩家照常输入 `weapon`、`vehicle` 即可命中。
- 过滤逻辑只接受 ASCII 输入（与上游一致），中文界面下筛选框提示为 `筛选: `。
- 面包屑与页面标题的英文原文保持在模型中，自动化测试与 ABI 行为不受影响。

## 字体

中文不能出现在 ImGui 默认字形集里，所以本仓库内置两份子集字体：

- `viseFonts/ViseSans-Regular.ttf`、`viseFonts/ViseSans-Bold.ttf`：Noto Sans SC 400/700 的
  静态实例，按 `plugins/vise-menu/tools/localization/chars.txt`（词典里出现的全部码位，
  **1029 个字符**）加 ASCII 与常用标点子集化，单份约 327 KiB（334,784 / 335,428 字节）；
  许可见 `viseFonts/LICENSE-NotoSansSC.txt`（OFL 1.1）。
- D3D11 叠加层优先从 `viseFonts/`（`vise-menu.asi` 所在目录的上级目录）加载，找不到时回落到
  系统 `segoeui.ttf`/`arial.ttf`；DX12 游戏内叠加层从 `viseFonts/` 资源根加载。
- 加载时把词典码位表传给核心的 `Dx12ImGuiOverlay::set_extra_glyph_codepoints()` /
  `zh::append_glyph_ranges()`，ImGui 字形图集因此包含全部中文；`resolve_display_text()` 对
  字体确实缺失的字形仍会把破折号/引号/省略号降级为 ASCII，汉字则保留原样。
- **字典之外的中文**（Luau 自定义菜单、脚本名、插件直接传入的中文）由系统字体回退覆盖：
  D3D11 与 DX12 叠加层都会把系统里的中文字体（微软雅黑 → 等线 → 黑体 → 宋体）合并进图集，
  正文覆盖完整 CJK 区 `U+4E00–U+9FAF`，粗体覆盖常用 2500 字。内置 `ViseSans` 的字形优先，
  所以拉丁字母与数字的字宽不变；系统没有任何中文字体时退回“只显示词典文字”的旧行为。
  该合并会让首次打开菜单多花约 0.4 秒构建图集（约 32 MB 显存）。
- 安装器会把 `viseFonts/` 复制到运行器目录，并在卸载时通过跟踪清单删除。

## 维护词典

见 [`plugins/vise-menu/tools/localization/README.md`](../plugins/vise-menu/tools/localization/README.md)：
`extract.py` 重新盘点英文原文，`gen.py` 重新生成 `src/localization.{hpp,cpp}`，
`make-fonts.ps1` 在词典新增字后重建字体子集。

插件作者无需依赖本词典：菜单扩展 ABI 注册的标题、描述会原样显示，直接传中文即可。
