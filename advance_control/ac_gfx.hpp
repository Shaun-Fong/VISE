#pragma once

// 图标影片改写引擎（ac_gfx.cpp）：纯 GFX 字节层——解析 tag 流、克隆原版字符、
// 生成 TEST 字母 / 色块拼图的形状与精灵、把测试类塞进 SymbolClass，以及测试图
// 的 PNG 解码。这里不碰菜单、钩子和运行时开关。

#include "ac_common.hpp"

// ---------------------------------------------------------------------------
// 常量：GFX tag 与图标类名
// ---------------------------------------------------------------------------

constexpr std::uintptr_t kStringAssignRva = 0x000EBBA60;   // UiString 赋值函数
constexpr std::uintptr_t kGetDefinitionRva = 0x0058F2B90;  // ApplicationDomain.getDefinition
constexpr std::uint8_t kGetDefinitionEntry[] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x60};
constexpr char kIconClassPrefix[] = "platform_xbsx.input_icons.Main_Button_";
constexpr char kTestClassPrefix[] = "vise_test.input_icons.Main_Button_";
constexpr char kOrigClassPrefix[] = "vise_orig.input_icons.Main_Button_";
constexpr std::uint8_t kTestFill[4] = {0x39, 0xFF, 0x14, 0xFF};  // 亮绿色，便于肉眼确认
constexpr std::size_t kMaxMovieBytes = 16u * 1024u * 1024u;

constexpr std::uint16_t kTagEnd = 0;
constexpr std::uint16_t kTagShowFrame = 1;
constexpr std::uint16_t kTagDefineShape3 = 32;
constexpr std::uint16_t kTagDefineBitsLossless2 = 36;
constexpr std::uint16_t kTagDefineSprite = 39;
constexpr std::uint16_t kTagExportAssets = 56;
constexpr std::uint16_t kTagSymbolClass = 76;
constexpr std::uint16_t kTagDoAbc = 82;
constexpr std::uint16_t kTagLong = 0x3F;

// ---------------------------------------------------------------------------
// 类型
// ---------------------------------------------------------------------------

struct GfxTag {
    std::uint16_t code = 0;
    std::size_t start = 0;
    std::size_t body = 0;
    std::size_t end = 0;
};

struct GfxClass {
    std::uint16_t id = 0;
    std::string name;
};

struct MosaicQuad {
    std::int32_t x0 = 0;
    std::int32_t y0 = 0;
    std::int32_t x1 = 0;
    std::int32_t y1 = 0;
    std::uint8_t rgba[4] = {0, 0, 0, 0};
};

struct IconTestMovie {
    std::uintptr_t source = 0;
    std::size_t source_len = 0;
    std::vector<std::uint8_t> bytes;
    // 改写前的原始字节：关掉测试开关后要把原版交回去，否则存储会一直沿用改写过的副本。
    std::vector<std::uint8_t> original;
    std::vector<std::string> class_names;
    std::size_t replaced = 0;
    std::size_t added = 0;
    // 这份副本的“原地替换”用的是哪个 keymap 状态下的图标（缓存按状态区分）。
    int keymap_state = 0;
    std::string error;
    bool ok = false;
    // 这份副本是否把原图标字符原地换成了 TEST：开关打开时加载交回的就是这一版，
    // 这样缓存了原始类的界面（设置页）也会显示 TEST。
    bool inplace = false;
};

constexpr std::size_t kIconArtMinBytes = 4096;
constexpr std::size_t kIconArtMaxBytes = 512 * 1024;
extern std::mutex g_icon_art_mutex;
extern std::vector<std::uint8_t> g_icon_art;

// trace（定义在 ac_icon.cpp，按需写到 .asi 同目录的 trace 文件）
void trace_stage(const char* stage);
void trace_fmt(const char* format, ...);
void trace_value(const char* tag, int index, const void* out);

// ---------------------------------------------------------------------------
// 接口
// ---------------------------------------------------------------------------

// 图标图片的来源：给定影片里的类名（如 platform_xbsx.input_icons.Main_Button_30）
// 和一个 keymap 状态，返回该状态下这个按钮要画的图片（*key_out 填键名，用于变体类名）；
// 返回 nullptr 表示这个状态下没有可用的图，该状态保持原版美术。
using IconImageFor =
    std::function<const TestImage*(const std::string&, int state, std::string* key_out)>;

// 按 (图标类名, 键名) 生成我们在影片里追加的变体类名，例如
// vise_test.input_icons.Main_Button_30_Enter。ac_icon 的重定向也用它算同一个名字。
std::string gfx_icon_variant_class(const std::string& class_name, const std::string& key);

// primary_state 决定原地替换用哪个状态的图（启动主菜单没有 tick，传 Menu）。
bool gfx_augment_icon_movie(std::vector<std::uint8_t> input, IconTestMovie& out,
                            const IconImageFor& image_for, int primary_state = 0);
bool gfx_load_image_file(const std::wstring& path, TestImage& out);
// 诊断：把影片里见过的符号类名记下来（去重，最多 40 个），供诊断文件输出。
// 图标类前缀在不同版本 / 启动器上不一定都是 platform_xbsx.*，记下真名才能定位。
void note_gfx_class_name(const std::string& name);
std::string gfx_class_names_seen();
bool gfx_self_test();

bool icon_art_is_movie(const std::vector<std::uint8_t>& bytes, std::size_t& icons,
                       std::vector<GfxTag>* tags_out, std::vector<GfxClass>* classes_out);
void capture_icon_art(const std::vector<std::uint8_t>& bytes, const char* stage);
void load_icon_art_file();
bool icon_art_find(const std::vector<GfxClass>& classes, const std::string& name,
                   std::uint16_t& id);
