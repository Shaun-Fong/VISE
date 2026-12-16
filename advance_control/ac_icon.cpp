// 图标影片：接管启动器的影片地址槽、按绑定键改写 / 缓存 / 服务图标影片。
#include "ac_common.hpp"
#include "ac_gfx.hpp"
#include "keymap.hpp"

#include <unordered_map>


// ---------------------------------------------------------------------------
// 按键图标接管（启动器的 prompts 钩子 + 游戏 getDefinition）
//
// 启动器在游戏镜像里把「影片地址构建函数」的指针槽（1.0.2.1：0x0062F3388）
// 换成自己的 detour。游戏加载按键图标影片（platform_xbsx.input_icons.*）时，
// 启动器把影片换成自己重画的那份，手柄图标因此变成键帽 / PS 图标。
//
// 本插件在游戏镜像出现后接管同一个指针槽（0.17.4 起连槽里原函数本身也 MinHook，
// 防止游戏/启动器早已把槽里的函数指针缓存走）：
//   - 【高级控制】打开 → 仍先接力槽里的函数（启动器可能把真正的构建函数藏在
//     后面），再对返回的图标影片做原地替换，并按 keymap 状态生成/重定向变体类；
//   - 【高级控制】关闭 → 一律原样转发，功能照旧。
// 0.17.3 起同时装 getDefinition 钩子，把 platform_xbsx...Main_Button_N 按当前
// keymap 状态重定向到 vise_test...Main_Button_N_<键名>（该状态没绑定/没图时
// 回退到 vise_orig 原版美术）。
// ---------------------------------------------------------------------------

using MovieAddressFn = void (*)(void* self, void* out, const void* location);

constexpr std::uintptr_t kMovieSlotRva = 0x0062F3388;     // 影片地址构建函数指针槽
constexpr std::uintptr_t kMovieBuilderRva = 0x001A30040;  // 原始构建函数（文件里槽的初值）
constexpr std::uint8_t kMovieBuilderPrologue[12] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57,
                                                    0x53, 0x48, 0x83, 0xEC, 0x40, 0x48};

std::uint8_t* g_icon_base = nullptr;
void** g_icon_slot = nullptr;
MovieAddressFn g_prev_movie_address = nullptr;
MovieAddressFn g_original_movie_address = nullptr;
// 指针槽里原来的那个函数（启动器的钩子）本身也钩住：游戏如果在启动时就把槽里的
// 函数指针读走缓存了，只改槽（变量值）永远追不上缓存指针。
MovieAddressFn g_slot_previous = nullptr;     // 槽里原来的函数（还原用）
MovieAddressFn g_prev_trampoline = nullptr;   // 钩住它之后的跳板（链式调用走这里）
bool g_prev_movie_hooked = false;
void* g_prev_hooked_target = nullptr;         // 被钩住的地址
thread_local bool g_in_movie_detour = false;
bool g_icon_active = false;
bool g_icon_launcher_detected = false;
bool g_icon_install_failed_logged = false;
std::atomic<bool> g_icon_block{false};
std::atomic<std::uint64_t> g_icon_bypass_count{0};
// 请求统计：只有名字里带 input_icons 的影片才算“图标影片”，其余算“其它影片”。
// 这样日志里的次数才能证明游戏到底有没有重新加载图标影片（决定了能否不重启动态切换）。
std::atomic<std::uint64_t> g_icon_request_count{0};
std::atomic<std::uint64_t> g_other_movie_count{0};
// 累计值：上面几个窗口计数每次写日志都会被 exchange(0) 清零，菜单里要的是总数。
std::atomic<unsigned long long> g_icon_request_total{0};
std::atomic<unsigned long long> g_other_movie_total{0};
// getDefinition 重定向是否已装（0.17.3 起重新启用）。
bool g_get_definition_active = false;
IconRequestSample g_icon_samples[kIconNameSamples]{};
std::atomic<int> g_icon_name_sample_count{0};
std::atomic<bool> g_icon_names_logged{false};

// 0.17.19 图标流程诊断：按 keymap 状态统计图标影片请求 / 新建变体 / 图标类查询，
// 并保留最近几条带时间的流程事件。用于排查“状态和映射都对，但屏幕图标偶尔是旧图标”：
// 日志里的 icon_keys 是当前状态的配置，不等于游戏此刻正在画的那份影片。
namespace {
constexpr int kIconFlowEventCapacity = 8;

enum class IconFlowKind : int {
    Request = 0,
    Build = 1,
    GetDef = 2,
};

struct IconFlowEvent {
    char when[16]{};
    int kind = 0;
    int state = -1;
    char detail[64]{};
};

std::mutex g_icon_flow_mutex;
IconFlowEvent g_icon_flow_events[kIconFlowEventCapacity];
int g_icon_flow_count = 0;
int g_icon_flow_next = 0;
std::atomic<unsigned long long> g_icon_movie_req_by_state[ac_keymap::kStateCount]{};
std::atomic<unsigned long long> g_icon_movie_build_by_state[ac_keymap::kStateCount]{};
std::atomic<unsigned long long> g_icon_getdef_by_state[ac_keymap::kStateCount]{};
std::atomic<unsigned long long> g_icon_getdef_hit_by_state[ac_keymap::kStateCount]{};
std::atomic<unsigned long long> g_icon_getdef_miss_by_state[ac_keymap::kStateCount]{};

void icon_flow_bump(std::atomic<unsigned long long>* counters, int state) {
    if (counters == nullptr || state < 0 || state >= ac_keymap::kStateCount) {
        return;
    }
    counters[state].fetch_add(1, std::memory_order_relaxed);
}

void icon_flow_record(IconFlowKind kind, int state, const char* detail) {
    IconFlowEvent event;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::snprintf(event.when, sizeof(event.when), "%02u:%02u:%02u.%03u",
                  static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute),
                  static_cast<unsigned>(now.wSecond), static_cast<unsigned>(now.wMilliseconds));
    event.kind = static_cast<int>(kind);
    event.state = state;
    if (detail != nullptr) {
        std::snprintf(event.detail, sizeof(event.detail), "%s", detail);
    }
    std::lock_guard<std::mutex> lock(g_icon_flow_mutex);
    g_icon_flow_events[g_icon_flow_next] = event;
    g_icon_flow_next = (g_icon_flow_next + 1) % kIconFlowEventCapacity;
    if (g_icon_flow_count < kIconFlowEventCapacity) {
        ++g_icon_flow_count;
    }
}

void icon_flow_record_getdef(int state, const char* name, std::uint32_t len) {
    char detail[64]{};
    if (name != nullptr && len > 0) {
        const std::size_t copy = len < sizeof(detail) - 1 ? len : sizeof(detail) - 1;
        std::memcpy(detail, name, copy);
        detail[copy] = '\0';
    }
    icon_flow_record(IconFlowKind::GetDef, state, detail);
}
}  // namespace

// location 的布局：+0x00 = kind（u32），+0x08 = UiString 名字。
// UiString：指针低 2 位是标志，块地址 = 指针 & ~3，文本在块 + 0x0C。
bool read_movie_name(const void* location, std::uint32_t& kind, char* out, std::size_t capacity) {
    if (location == nullptr || capacity < 2) {
        return false;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(location);
    if (!read_guarded(bytes, &kind, sizeof(kind))) {
        kind = 0xFFFFFFFFu;
    }
    std::uintptr_t raw = 0;
    if (!read_guarded(bytes + 8, &raw, sizeof(raw))) {
        return false;
    }
    const std::uintptr_t block = raw & ~static_cast<std::uintptr_t>(3);
    if (block == 0) {
        return false;
    }
    char buffer[96]{};
    if (!read_guarded(reinterpret_cast<const void*>(block + 12), buffer, sizeof(buffer))) {
        char tiny[16]{};
        if (!read_guarded(reinterpret_cast<const void*>(block + 12), tiny, sizeof(tiny))) {
            return false;
        }
        std::memcpy(buffer, tiny, sizeof(tiny));
    }
    const std::size_t limit = capacity - 1 < sizeof(buffer) ? capacity - 1 : sizeof(buffer) - 1;
    std::size_t length = 0;
    while (length < limit && buffer[length] != '\0') {
        ++length;
    }
    std::memcpy(out, buffer, length);
    out[length] = '\0';
    return true;
}

// ---------------------------------------------------------------------------
// 按键图标影片改写（【图标替换测试】）
//
// 思路（C 方案）：
//   1. 在影片地址构建函数的答案上做文章——如果请求的是图标影片，就把影片
//      字节拷贝出来，解析 GFX tag 流，把每个图标给的 sprite 换成一个显示
//      “TEST” 的新 sprite，并把新字符以 `vise_test.input_icons.Main_Button_<N>`
//      的名字加进 SymbolClass 表；
//   2. 返回我们这份改写后的副本（文本仍是 memory:$<地址>,<长度>,0:<tag>）；
//   3. 钩住 ApplicationDomain.getDefinition，当【图标替换测试】打开时，把
//      图标类名的查询换成上面的测试类名。这样已经缓存的界面根也能立刻切换，
//      不需要重启——也是以后动态图片要用的同一套机制。
// ---------------------------------------------------------------------------

void note_vm_lookup(void* vm, bool hit) {
    if (vm == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(g_vm_stat_mutex);
    const int used = g_vm_stat_count.load(std::memory_order_relaxed);
    for (int i = 0; i < used; ++i) {
        if (g_vm_stats[i].vm == vm) {
            if (hit) {
                ++g_vm_stats[i].hits;
            } else {
                ++g_vm_stats[i].misses;
            }
            return;
        }
    }
    if (used >= static_cast<int>(std::size(g_vm_stats))) {
        return;
    }
    g_vm_stats[used].vm = vm;
    if (hit) {
        ++g_vm_stats[used].hits;
    } else {
        ++g_vm_stats[used].misses;
    }
    g_vm_stat_count.store(used + 1, std::memory_order_relaxed);
}
std::recursive_mutex g_test_mutex;
std::vector<std::unique_ptr<IconTestMovie>> g_test_movies;
// 原始影片字节：kind 3 的答案地址指向的不是 GFX，之后想按当前开关重建另一种变体
// （原地替换 / 纯追加）只能从这里取。每个来源只保存一份。
struct OriginalMovie {
    std::uintptr_t source = 0;
    std::size_t source_len = 0;
    std::vector<std::uint8_t> bytes;
};
std::vector<std::unique_ptr<OriginalMovie>> g_original_movies;
// 最近一次交接（kind 0）看到的图标影片来源：kind 3 按名加载时按这个来源挑变体。
std::uintptr_t g_icon_movie_source = 0;
std::size_t g_icon_movie_source_len = 0;
// kind 0（存储把影片交接进内存）时缓存下来的图标影片改写结果；kind 3 按名加载时直接取用。
IconTestMovie* g_cached_icon_movie = nullptr;
bool g_test_failure_logged = false;
// 影片名 → 失败缓存：字体/贴图这类影片没必要每次加载都重试改写。
std::vector<std::string> g_test_failed_names;
// 见过的影片名。detour 在游戏线程，不能在那里打日志（和 tick 线程抢日志会崩），
// 所以只记下来，由 tick 线程负责输出。
struct MovieNameSeen {
    std::uint32_t kind = 0;
    char name[96]{};
};
MovieNameSeen g_movie_names_seen[32]{};
std::atomic<int> g_movie_name_count{0};
std::atomic<int> g_movie_name_reported{0};

bool test_name_failed(const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    std::lock_guard<std::recursive_mutex> lock(g_test_mutex);
    for (const auto& entry : g_test_failed_names) {
        if (entry == name) {
            return true;
        }
    }
    return false;
}

void mark_test_name_failed(const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(g_test_mutex);
    for (const auto& entry : g_test_failed_names) {
        if (entry == name) {
            return;
        }
    }
    if (g_test_failed_names.size() < 24) {
        g_test_failed_names.emplace_back(name);
    }
}

// 游戏线程只记录，不打日志（日志由 tick 线程统一输出）。
void note_movie_name(const char* name, std::uint32_t kind) {
    if (name == nullptr || name[0] == '\0') {
        return;
    }
    const int count = g_movie_name_count.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i) {
        if (std::strcmp(g_movie_names_seen[i].name, name) == 0) {
            return;
        }
    }
    if (count >= 32) {
        return;
    }
    MovieNameSeen& entry = g_movie_names_seen[count];
    entry.kind = kind;
    std::snprintf(entry.name, sizeof(entry.name), "%s", name);
    g_movie_name_count.store(count + 1, std::memory_order_release);
}

// tick 线程：把新见到的影片名打出来。
void flush_movie_names() {
    const int count = g_movie_name_count.load(std::memory_order_acquire);
    int reported = g_movie_name_reported.load(std::memory_order_relaxed);
    while (reported < count) {
        log("图标: 新影片请求 kind=%u name=%s", g_movie_names_seen[reported].kind,
            g_movie_names_seen[reported].name);
        ++reported;
    }
    g_movie_name_reported.store(reported, std::memory_order_release);
}

using StringAssignFn = void (*)(void* out, const char* text);

// 从 UiString 指针里读文本（文本在块 +12，指针低 2 位是标志）。
bool read_ui_text(std::uintptr_t word, char* out, std::size_t capacity) {
    const std::uintptr_t block = word & ~static_cast<std::uintptr_t>(3);
    if (block == 0 || capacity < 16) {
        return false;
    }
    char buffer[128]{};
    if (!read_guarded(reinterpret_cast<const void*>(block + 12), buffer, sizeof(buffer) - 1)) {
        if (!read_guarded(reinterpret_cast<const void*>(block + 12), buffer, 24)) {
            return false;
        }
    }
    buffer[sizeof(buffer) - 1] = '\0';
    std::size_t length = 0;
    while (length + 1 < sizeof(buffer) && buffer[length] != '\0') {
        ++length;
    }
    if (length >= capacity) {
        length = capacity - 1;
    }
    std::memcpy(out, buffer, length);
    out[length] = '\0';
    return length > 0;
}

bool read_answer_text(void* out, char* text, std::size_t capacity) {
    if (out == nullptr || capacity < 32) {
        return false;
    }
    std::uintptr_t word = 0;
    if (!read_guarded(out, &word, sizeof(word))) {
        return false;
    }
    return read_ui_text(word, text, capacity);
}

// 解析 `memory:$<地址,16位hex>,<长度>,<尾串>`。尾串原样保留：本作的原始答案是
// `memory:$A,28148,0:str:00046(1063841)`，启动器写成 `…,0:darner:<name>`，两者
// 逗号数量不同，所以这里只要求前两段，剩下的整段都当尾串。
bool parse_memory_answer(const char* text, std::uintptr_t& address, std::size_t& length,
                         char* tail_text, std::size_t tail_capacity) {
    if (text == nullptr || std::strncmp(text, "memory:$", 8) != 0) {
        return false;
    }
    const char* at = text + 8;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(at, &end, 16);
    if (end == nullptr || end == at || *end != ',') {
        return false;
    }
    at = end + 1;
    end = nullptr;
    const unsigned long long parsed_length = std::strtoull(at, &end, 10);
    if (end == nullptr || end == at || *end != ',') {
        return false;
    }
    address = static_cast<std::uintptr_t>(parsed);
    length = static_cast<std::size_t>(parsed_length);
    std::size_t used = 0;
    for (const char* c = end + 1; *c != '\0' && used + 1 < tail_capacity; ++c) {
        tail_text[used++] = *c;
    }
    tail_text[used] = '\0';
    return address != 0 && length > 0;
}

// kind 0 交回的是“游戏刚读进内存的那份影片”。看到带图标类的 GFX 就留一份：启动器接管
// 之后画面上用的是启动器美术，想还原游戏原版只能靠这份。
void capture_icon_answer(void* out) {
    char text[256]{};
    if (!read_answer_text(out, text, sizeof(text))) {
        return;
    }
    std::uintptr_t address = 0;
    std::size_t length = 0;
    char tail[48]{};
    if (!parse_memory_answer(text, address, length, tail, sizeof(tail))) {
        return;
    }
    // 启动器交回的影片尾串是 `0:darner:<名字>`；游戏自己读的那份是 `0:str:...`。
    // 只留后者，免得把启动器美术当成原版。
    if (std::strstr(tail, "darner") != nullptr) {
        return;
    }
    if (length < kIconArtMinBytes || length > kIconArtMaxBytes) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        if (!g_icon_art.empty()) {
            return;
        }
    }
    std::vector<std::uint8_t> bytes(length);
    if (!read_guarded(reinterpret_cast<const void*>(address), bytes.data(), bytes.size())) {
        trace_fmt("aug:art read_failed %zu", length);
        return;
    }
    std::size_t icons = 0;
    if (!icon_art_is_movie(bytes, icons, nullptr, nullptr)) {
        trace_fmt("aug:art not_movie %zu tail=%s", length, tail);
        return;
    }
    capture_icon_art(bytes, "kind0");
}

// 把影片字节写到插件旁边，方便离线比对（只在【图标替换测试】打开、第一次改写时写）。
void dump_movie_file(const wchar_t* file_name, const void* data, std::size_t size) {
    if (!g_rt.debug.load(std::memory_order_relaxed) || g_self_module == nullptr ||
        data == nullptr || size == 0) {
        return;
    }
    // 0.17.0 起所有生成的文件都落在 <插件目录>\advance_control\ 里。
    const std::wstring path = data_path(file_name);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr);
    CloseHandle(file);
}

// 崩溃定位用：直接追加写文件，不经过宿主日志（宿主日志有缓冲，崩在缓冲未刷时会丢行）。
void trace_stage(const char* stage) {
    if (!g_trace_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    if (g_self_module == nullptr || stage == nullptr) {
        return;
    }
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_self_module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    const std::wstring path = data_path(L"advance_control-trace.txt");
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, stage, static_cast<DWORD>(std::strlen(stage)), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
}

// 带格式的 trace：getDefinition 的查询名要靠它落到 trace 文件里，
// 宿主日志被缓冲丢掉时也能看到游戏到底查了哪些类名。
void trace_fmt(const char* format, ...) {
    if (!g_trace_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    char buffer[320]{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    trace_stage(buffer);
}

// 把 getDefinition 返回的 Value 前 32 字节打成 4 个 qword，用于比较
// “命中/未命中”时结构体到底长什么样（不同 Scaleform 版本字段偏移可能不同）。
void trace_value(const char* tag, int index, const void* out) {
    if (!g_trace_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    std::uint64_t words[4]{};
    if (!read_guarded(out, words, sizeof(words))) {
        trace_fmt("getdef[%d] %s <unreadable>", index, tag);
        return;
    }
    trace_fmt("getdef[%d] %s %016llX %016llX %016llX %016llX", index, tag,
              static_cast<unsigned long long>(words[0]),
              static_cast<unsigned long long>(words[1]),
              static_cast<unsigned long long>(words[2]),
              static_cast<unsigned long long>(words[3]));
}

// 每次加载都从空文件开始，免得上一轮的行混进来。
void reset_trace_file() {
    if (!g_trace_enabled.load(std::memory_order_relaxed) || g_self_module == nullptr) {
        return;
    }
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_self_module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    const std::wstring path = data_path(L"advance_control-trace.txt");
    DeleteFileW(path.c_str());
}

// 改写器在游戏线程里跑，输入是游戏内存里的影片字节；用 SEH 兜住访问违例，
// 宁可这次不替换，也不要把整个游戏带走。
volatile unsigned long g_augment_fault_code = 0;
volatile void* g_augment_fault_address = nullptr;

int augment_fault_filter(EXCEPTION_POINTERS* info) {
    if (info != nullptr && info->ExceptionRecord != nullptr) {
        g_augment_fault_code = info->ExceptionRecord->ExceptionCode;
        g_augment_fault_address = info->ExceptionRecord->ExceptionAddress;
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

struct AugmentCall {
    std::vector<std::uint8_t>* input = nullptr;
    IconTestMovie* out = nullptr;
    const IconImageFor* image_for = nullptr;
    int primary_state = 0;
};

bool augment_thunk(void* raw) {
    auto* call = static_cast<AugmentCall*>(raw);
    return gfx_augment_icon_movie(std::move(*call->input), *call->out,
                                  call->image_for != nullptr ? *call->image_for
                                                             : IconImageFor{},
                                  call->primary_state);
}

__declspec(noinline) bool augment_guarded(AugmentCall* call) {
    __try {
        return augment_thunk(call);
    } __except (augment_fault_filter(GetExceptionInformation())) {
        return false;
    }
}

// 以下辅助函数都要求调用者持有 g_test_mutex（g_test_mutex 是递归锁，嵌套调用没问题）。
const std::vector<std::uint8_t>* find_original_locked(std::uintptr_t source, std::size_t len) {
    for (const auto& entry : g_original_movies) {
        if (entry->source == source && entry->source_len == len) {
            return &entry->bytes;
        }
    }
    return nullptr;
}

void store_original_locked(std::uintptr_t source, std::size_t len,
                           const std::vector<std::uint8_t>& bytes) {
    if (find_original_locked(source, len) != nullptr) {
        return;
    }
    auto entry = std::make_unique<OriginalMovie>();
    entry->source = source;
    entry->source_len = len;
    entry->bytes = bytes;
    g_original_movies.push_back(std::move(entry));
}

IconTestMovie* find_movie_locked(std::uintptr_t source, std::size_t len, bool inplace,
                                 int state) {
    for (auto& entry : g_test_movies) {
        if (entry->source == source && entry->source_len == len && entry->ok &&
            entry->inplace == inplace && entry->keymap_state == state) {
            return entry.get();
        }
    }
    return nullptr;
}

// ---- 按键图标：按 keymap 里的绑定，从 advance_control\icon 里取对应键盘按键的图片 ----
std::mutex g_art_mutex;
std::unordered_map<std::string, TestImage> g_art_by_key;
unsigned long long g_art_logged = 0;

// 图标类名是 platform_xbsx.input_icons.Main_Button_N，编号与 XInput 顺序无关：
// A=30 B=31 X=32 Y=33 LB=34 LT=35 RB=36 RT=37 Menu=38 View=39，L3=16 R3=25，
// 十字 4/5/6/7。编号→按钮的对照表在 keymap.cpp 的 icon_index_to_button()。
std::wstring wide_from_ascii(const std::string& text) {
    return std::wstring(text.begin(), text.end());
}

// 游戏线程只登记，不打日志；由 tick 线程 flush_icon_probes() 输出并写进诊断文件。
struct ArtProbe {
    std::string class_name;
    std::string key;
    std::string file;
    int button = -1;
    int state = 0;
    bool found = false;
    int width = 0;
    int height = 0;
};
std::mutex g_art_probe_mutex;
std::vector<ArtProbe> g_art_probes;
int g_art_probe_reported = 0;
std::atomic<unsigned long long> g_art_hits{0};
std::atomic<unsigned long long> g_art_misses{0};

void note_art_probe(const std::string& class_name, int state, int button,
                    const std::string& key, bool found, const std::string& file, int width,
                    int height) {
    if (found) {
        g_art_hits.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_art_misses.fetch_add(1, std::memory_order_relaxed);
    }
    std::lock_guard<std::mutex> lock(g_art_probe_mutex);
    for (const ArtProbe& probe : g_art_probes) {
        if (probe.class_name == class_name && probe.state == state) {
            return;
        }
    }
    if (g_art_probes.size() >= 80) {
        return;
    }
    ArtProbe probe;
    probe.class_name = class_name;
    probe.key = key;
    probe.file = file;
    probe.button = button;
    probe.state = state;
    probe.found = found;
    probe.width = width;
    probe.height = height;
    g_art_probes.push_back(std::move(probe));
}

// 图标取哪个状态的键：直接使用 ac_keymap 的当前输入状态，保证“显示的提示”和
// “按键实际用的表”永远同源。0.17.17 之前这里又单独按 phone_ui_open() / g_menu_open()
// 提前判断，手机开关时会出现图标已显示手机、按键还是步行表（poll 每 150ms 才更新）
// 的不一致；现在手机/菜单的优先级都已由 poll_keymap_state() 写进 ac_keymap::state()。
// 手机在 0.17.20、暂停/商店菜单屏幕在 0.17.23 起由 on_tick() 每帧快检后立即调
// poll_keymap_state()，图标仍只读这一份状态，不再自己重复判断。
// 启动阶段 init() 已把 keymap 状态设成 Menu，所以也不再需要 world_ready 特判。
int icon_effective_state() {
    return static_cast<int>(ac_keymap::state());
}

const TestImage* lookup_icon_art(const std::string& class_name, int state,
                                 std::string* key_out) {
    static const char kSuffix[] = "Main_Button_";
    const std::size_t at = class_name.rfind(kSuffix);
    if (at == std::string::npos) {
        return nullptr;
    }
    const std::size_t digits = at + sizeof(kSuffix) - 1;
    if (digits >= class_name.size() || class_name[digits] < '0' || class_name[digits] > '9') {
        return nullptr;
    }
    const int index = std::atoi(class_name.c_str() + digits);
    const int button = ac_keymap::icon_index_to_button(index);
    if (button < 0) {
        note_art_probe(class_name, state, -1, std::string(), false, std::string(), 0, 0);
        return nullptr;
    }
    std::string key;
    if (!ac_keymap::first_key_for_button_in_state(state, button, key) || key.empty()) {
        note_art_probe(class_name, state, button, std::string(), false, std::string(), 0, 0);
        return nullptr;
    }
    if (key_out != nullptr) {
        *key_out = key;
    }
    std::lock_guard<std::mutex> lock(g_art_mutex);
    const auto found = g_art_by_key.find(key);
    if (found != g_art_by_key.end()) {
        return found->second.ok ? &found->second : nullptr;
    }
    TestImage image;
    bool loaded = false;
    std::string used;
    static const wchar_t* kExts[] = {L".png", L".jpg", L".jpeg", L".bmp"};
    for (const wchar_t* ext : kExts) {
        const std::wstring leaf = L"icon\\" + wide_from_ascii(key) + ext;
        const std::wstring path = data_path(leaf.c_str());
        if (gfx_load_image_file(path, image)) {
            loaded = true;
            used = utf8_from_wide(leaf);
            break;
        }
        image = TestImage{};
    }
    if (!loaded) {
        g_art_by_key.emplace(key, TestImage{});
        note_art_probe(class_name, state, button, key, false, std::string(), 0, 0);
        return nullptr;
    }
    const auto inserted = g_art_by_key.emplace(key, std::move(image));
    note_art_probe(class_name, state, button, key, true, used, inserted.first->second.width,
                   inserted.first->second.height);
    return &inserted.first->second;
}

void refresh_icon_art() {
    std::lock_guard<std::mutex> lock(g_art_mutex);
    g_art_by_key.clear();
    g_art_logged = 0;
}

// tick 线程：把游戏线程登记下来的图标映射打到日志里（每个图标类一条）。
void flush_icon_probes() {
    std::vector<ArtProbe> pending;
    {
        std::lock_guard<std::mutex> lock(g_art_probe_mutex);
        while (g_art_probe_reported < static_cast<int>(g_art_probes.size())) {
            pending.push_back(g_art_probes[g_art_probe_reported]);
            ++g_art_probe_reported;
        }
    }
    for (const ArtProbe& probe : pending) {
        const char* state = ac_keymap::state_name(static_cast<ac_keymap::State>(probe.state));
        if (probe.button < 0) {
            log("按键图标: %s (%s) 的编号没有对应的手柄按钮（组合/未知图标），这个图标保持原版",
                probe.class_name.c_str(), state);
            continue;
        }
        const std::string button = ac_keymap::button_name(probe.button);
        if (probe.key.empty()) {
            log("按键图标: %s (%s) -> 按钮 %s，但 keymap 里这个按钮没有绑定键（保持原版图标）",
                probe.class_name.c_str(), state, button.c_str());
            continue;
        }
        if (probe.found) {
            log("按键图标: %s (%s) -> 按钮 %s -> 键 %s -> %s %dx%d", probe.class_name.c_str(),
                state, button.c_str(), probe.key.c_str(), probe.file.c_str(), probe.width,
                probe.height);
        } else {
            log("按键图标: %s (%s) -> 按钮 %s -> 键 %s，但 %s 里没有 %s.png（保持原版图标）",
                probe.class_name.c_str(), state, button.c_str(), probe.key.c_str(),
                utf8_from_wide(icon_dir()).c_str(), probe.key.c_str());
        }
    }
}

void append_icon_state_counts(std::string& out, const char* label,
                              const std::atomic<unsigned long long>* counters) {
    bool any = false;
    for (int i = 0; i < ac_keymap::kStateCount; ++i) {
        const unsigned long long value = counters[i].load(std::memory_order_relaxed);
        if (value == 0) {
            continue;
        }
        if (!any) {
            out += " ";
            out += label;
            out += "[";
            any = true;
        } else {
            out += " ";
        }
        out += ac_keymap::state_name(static_cast<ac_keymap::State>(i));
        out += "=";
        out += std::to_string(value);
    }
    if (any) {
        out += "]";
    }
}

std::string icon_diag_text() {
    std::string out;
    char line[512];
    std::snprintf(line, sizeof(line),
                  "  icon: hook=%d ready=%d redirect=%d base=0x%llX slot=0x%llX orig=0x%llX "
                  "launcher=%d pre=%d bypass=%llu req=%llu other=%llu served=%llu "
                  "art_hit=%llu art_miss=%llu\n",
                  g_icon_active ? 1 : 0,
                  g_test_ready.load(std::memory_order_relaxed) ? 1 : 0,
                  g_get_definition_active ? 1 : 0,
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_icon_base)),
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_icon_slot)),
                  static_cast<unsigned long long>(
                      reinterpret_cast<std::uintptr_t>(g_original_movie_address)),
                  g_icon_launcher_detected ? 1 : 0,
                  g_prev_movie_hooked ? 1 : 0,
                  static_cast<unsigned long long>(
                      g_icon_bypass_count.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(
                      g_icon_request_total.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(
                      g_other_movie_total.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_test_served.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_art_hits.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_art_misses.load(std::memory_order_relaxed)));
    out += line;
    out += "  icon_flow:";
    append_icon_state_counts(out, "req", g_icon_movie_req_by_state);
    append_icon_state_counts(out, "build", g_icon_movie_build_by_state);
    append_icon_state_counts(out, "getdef", g_icon_getdef_by_state);
    append_icon_state_counts(out, "hit", g_icon_getdef_hit_by_state);
    append_icon_state_counts(out, "miss", g_icon_getdef_miss_by_state);
    std::snprintf(line, sizeof(line), " getdef_all=%lld hit_all=%lld miss_all=%lld\n",
                  static_cast<long long>(g_getdef_calls.load(std::memory_order_relaxed)),
                  static_cast<long long>(g_test_redirect_hits.load(std::memory_order_relaxed)),
                  static_cast<long long>(g_test_redirect_misses.load(std::memory_order_relaxed)));
    out += line;
    {
        std::lock_guard<std::mutex> guard(g_icon_flow_mutex);
        if (g_icon_flow_count > 0) {
            out += "  icon_event:";
            const int first = (g_icon_flow_next - g_icon_flow_count + kIconFlowEventCapacity) %
                              kIconFlowEventCapacity;
            for (int i = 0; i < g_icon_flow_count; ++i) {
                const IconFlowEvent& event =
                    g_icon_flow_events[(first + i) % kIconFlowEventCapacity];
                const char* kind = event.kind == static_cast<int>(IconFlowKind::Request)
                                       ? "req"
                                       : (event.kind == static_cast<int>(IconFlowKind::Build)
                                              ? "build"
                                              : "getdef");
                out += " ";
                out += event.when;
                out += " ";
                out += kind;
                out += "(";
                if (event.state >= 0 && event.state < ac_keymap::kStateCount) {
                    out += ac_keymap::state_name(static_cast<ac_keymap::State>(event.state));
                } else {
                    out += "?";
                }
                out += ")";
                if (event.detail[0] != '\0') {
                    out += " ";
                    out += event.detail;
                }
            }
            out += "\n";
        }
    }
    // 每个手柄按钮取的是哪个键的图：缺的就照这张表往 icon 文件夹里放图。
    const int icon_state = icon_effective_state();
    out += "  icon_keys[";
    out += ac_keymap::state_name(static_cast<ac_keymap::State>(icon_state));
    out += "]:";
    static const wchar_t* kExts[] = {L".png", L".jpg", L".jpeg", L".bmp"};
    for (int button = 0; button < ac_keymap::kButtonCount; ++button) {
        const std::string name = ac_keymap::button_name(button);
        std::string key;
        if (!ac_keymap::first_key_for_button_in_state(icon_state, button, key) || key.empty()) {
            out += " ";
            out += name;
            out += "=(无绑定)";
            continue;
        }
        bool have = false;
        for (const wchar_t* ext : kExts) {
            const std::wstring leaf = L"icon\\" + wide_from_ascii(key) + ext;
            const std::wstring path = data_path(leaf.c_str());
            if (!path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                have = true;
                break;
            }
        }
        out += " ";
        out += name;
        out += "=";
        out += key;
        out += have ? "(有)" : "(缺)";
    }
    out += "\n";
    const std::string classes = gfx_class_names_seen();
    if (!classes.empty()) {
        out += "  icon_class: ";
        out += classes;
        out += "\n";
    }
    std::lock_guard<std::mutex> lock(g_art_probe_mutex);
    for (const ArtProbe& probe : g_art_probes) {
        const char* state = ac_keymap::state_name(static_cast<ac_keymap::State>(probe.state));
        if (probe.button < 0) {
            std::snprintf(line, sizeof(line),
                          "  icon_map: %s (%s) 编号没有对应的手柄按钮（组合/未知图标），保持原版\n",
                          probe.class_name.c_str(), state);
        } else if (probe.key.empty()) {
            std::snprintf(line, sizeof(line), "  icon_map: %s (%s) -> 按钮 %s（没有绑定键）\n",
                          probe.class_name.c_str(), state,
                          ac_keymap::button_name(probe.button).c_str());
        } else if (probe.found) {
            std::snprintf(line, sizeof(line),
                          "  icon_map: %s (%s) -> 按钮 %s -> 键 %s -> %s %dx%d\n",
                          probe.class_name.c_str(), state,
                          ac_keymap::button_name(probe.button).c_str(), probe.key.c_str(),
                          probe.file.c_str(), probe.width, probe.height);
        } else {
            std::snprintf(line, sizeof(line),
                          "  icon_map: %s (%s) -> 按钮 %s -> 键 %s（icon 里没有这张图）\n",
                          probe.class_name.c_str(), state,
                          ac_keymap::button_name(probe.button).c_str(), probe.key.c_str());
        }
        out += line;
    }
    return out;
}

IconImageFor g_icon_image_source = [](const std::string& class_name, int state,
                                           std::string* key) {
    return lookup_icon_art(class_name, state, key);
};

// 改写出一种变体并缓存。data 会被 augment_thunk 移动掉，所以调用前必须先存原始字节。
IconTestMovie* build_movie_locked(std::vector<std::uint8_t> data, std::uintptr_t source,
                                  std::size_t len, bool inplace, const char* movie_name,
                                  int state) {
    auto fresh = std::make_unique<IconTestMovie>();
    fresh->source = source;
    fresh->source_len = len;
    fresh->keymap_state = state;
    trace_stage("serve:alloc_ok");
    AugmentCall call{&data, fresh.get(), &g_icon_image_source};
    call.primary_state = state;
    g_augment_fault_code = 0;
    g_augment_fault_address = nullptr;
    const bool augmented = augment_guarded(&call);
    if (!augmented && g_augment_fault_code != 0) {
        const auto fault =
            reinterpret_cast<std::uintptr_t>(const_cast<void*>(g_augment_fault_address));
        const auto self = reinterpret_cast<std::uintptr_t>(g_self_module);
        char marker[160]{};
        std::snprintf(marker, sizeof(marker), "serve:augment_fault code=0x%08lX rva=0x%llX",
                      g_augment_fault_code, static_cast<unsigned long long>(fault - self));
        trace_stage(marker);
        if (!g_test_failure_logged) {
            g_test_failure_logged = true;
            log("图标: 改写影片时发生异常 0x%08lX（模块 +0x%llX），已跳过替换",
                g_augment_fault_code, static_cast<unsigned long long>(fault - self));
        }
        return nullptr;
    }
    if (!augmented) {
        trace_stage("serve:augment_false");
        if (!g_test_failure_logged) {
            g_test_failure_logged = true;
            log("图标: 改写影片失败（%s）—— %s（继续使用原影片）",
                movie_name != nullptr ? movie_name : "?", fresh->error.c_str());
        }
        trace_stage("serve:fail_augment");
        return nullptr;
    }
    {
        char marker[128]{};
        std::snprintf(marker, sizeof(marker), "serve:augment_ok %zu -> %zu%s", len,
                      fresh->bytes.size(), inplace ? " inplace" : "");
        trace_stage(marker);
    }
    log("图标: 已改写图标影片 %zu -> %zu 字节，测试类 %zu 个，原地替换 %zu 个，新增 %zu 个%s",
        len, fresh->bytes.size(), fresh->class_names.size(), fresh->replaced, fresh->added,
        inplace ? "（原地替换，缓存的界面也会变）" : "");
    {
        static bool dumped_original = false;
        if (!dumped_original) {
            dumped_original = true;
            const std::vector<std::uint8_t>* original = find_original_locked(source, len);
            if (original != nullptr) {
                dump_movie_file(L"advance_control-input_icons.gfx", original->data(),
                                original->size());
            }
        }
        // 两个变体各存一份，方便离线对比“原地替换 / 纯追加”的差别。
        dump_movie_file(inplace ? L"advance_control-input_icons-inplace.gfx"
                                : L"advance_control-input_icons-test.gfx",
                        fresh->bytes.data(), fresh->bytes.size());
    }
    g_test_movies.push_back(std::move(fresh));
    IconTestMovie* movie = g_test_movies.back().get();
    g_cached_icon_movie = movie;
    return movie;
}

// 影片请求如果命中图标影片，就把答案换成改写后的副本。
// 副本有两种变体：纯追加（原版类不动，只加测试类）和原地替换（原图标字符本身换成
// 测试图片）。测试关着时用纯追加，视觉仍是原版 / 启动器的图标，但测试类已经在影片里，
// 之后打开测试时已经加载过的影片也能靠 getDefinition 重定向换图标；测试打开时用原地
// 替换，连设置页这类缓存了原始类实例的界面也会变。
void assign_movie_answer(void* out, const std::vector<std::uint8_t>& bytes,
                         const char* movie_name, const char* stage);

void serve_test_movie(void* out, const char* movie_name) {
    // kind 0（movie_name 为空）也必须处理：影片本体只在交接那一刻可读，
    // kind 3 的答案地址指向的不是 GFX 字节；错过交接就没有机会再拿到影片了。
    trace_stage("serve:enter");
    if (!g_test_ready.load(std::memory_order_relaxed) || g_icon_base == nullptr || out == nullptr) {
        trace_stage("serve:not_ready");
        return;
    }
    if (test_name_failed(movie_name)) {
        trace_stage("serve:name_failed");
        return;
    }
    // movie_name 为空表示 kind 0（存储把影片交接进内存）：这时还不知道名字，
    // 只按内容判断（能解析出图标类就缓存改写结果）。
    if (movie_name != nullptr && std::strstr(movie_name, "input_icons") == nullptr) {
        return;
    }
    trace_stage("serve:icon_enter");
    char answer[192]{};
    if (!read_answer_text(out, answer, sizeof(answer))) {
        static bool answer_logged = false;
        if (!answer_logged) {
            answer_logged = true;
            log("图标: 读不到影片答案文本（out=%p）", out);
        }
        return;
    }
    {
        static bool sample_logged = false;
        if (!sample_logged) {
            sample_logged = true;
            log("图标: 影片答案示例：%.80s", answer);
        }
    }
    trace_stage("serve:answer_ok");
    std::uintptr_t source = 0;
    std::size_t source_len = 0;
    char tail_text[48]{};
    if (!parse_memory_answer(answer, source, source_len, tail_text, sizeof(tail_text))) {
        static bool format_logged = false;
        if (!format_logged) {
            format_logged = true;
            log("图标: 影片答案不是 memory:$ 格式：%.120s", answer);
        }
        trace_stage("serve:fail_parse");
        return;
    }
    {
        char marker[160]{};
        std::snprintf(marker, sizeof(marker), "serve:parsed addr=0x%llX len=%zu out=%p",
                      static_cast<unsigned long long>(source), source_len, out);
        trace_stage(marker);
    }
    if (source_len < 16 || source_len > kMaxMovieBytes) {
        static bool length_logged = false;
        if (!length_logged) {
            length_logged = true;
            log("图标: 影片长度异常 %zu 字节（地址 0x%llX）", source_len,
                static_cast<unsigned long long>(source));
        }
        return;
    }
    // 只接受真正的 GFX 影片：magic "GFX" + 偏移 4 的 u32 长度等于 source_len。
    // 实测 kind 3 的答案地址经常指向 RBF0 布局或 zlib 缓冲，必须按内容过滤。
    {
        std::uint8_t head[8]{};
        if (!read_guarded(reinterpret_cast<const void*>(source), head, sizeof(head)) ||
            head[0] != 'G' || head[1] != 'F' || head[2] != 'X') {
            trace_stage("serve:not_gfx");
            static bool not_gfx_logged = false;
            if (!not_gfx_logged) {
                not_gfx_logged = true;
                log("图标: 影片答案指向的不是 GFX 影片（地址 0x%llX，%zu 字节），已跳过",
                    static_cast<unsigned long long>(source), source_len);
            }
            return;
        }
        const std::uint32_t declared = static_cast<std::uint32_t>(head[4]) |
                                       (static_cast<std::uint32_t>(head[5]) << 8) |
                                       (static_cast<std::uint32_t>(head[6]) << 16) |
                                       (static_cast<std::uint32_t>(head[7]) << 24);
        if (declared != source_len) {
            trace_stage("serve:not_gfx");
            return;
        }
    }
    // 0.17.0 起只做原地替换：设置页这类缓存了原始类实例的界面只有改原字符本身才会变，
    // 而纯追加变体实机加载会崩（0.10.8 实测）。
    const bool inplace = true;
    const int state = icon_effective_state();
    IconTestMovie* movie = nullptr;
    bool built = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_test_mutex);
        movie = find_movie_locked(source, source_len, inplace, state);
        if (movie == nullptr) {
            std::vector<std::uint8_t> data;
            const std::vector<std::uint8_t>* original = find_original_locked(source, source_len);
            if (original != nullptr) {
                data = *original;
            } else {
                data.resize(source_len);
                if (!read_guarded(reinterpret_cast<const void*>(source), data.data(),
                                  data.size())) {
                    static bool read_logged = false;
                    if (!read_logged) {
                        read_logged = true;
                        log("图标: 读不到影片字节（地址 0x%llX，%zu 字节）",
                            static_cast<unsigned long long>(source), source_len);
                    }
                    trace_stage("serve:fail_read");
                    return;
                }
                trace_stage("serve:bytes_ok");
                {
                    static bool raw_dumped = false;
                    if (!raw_dumped) {
                        raw_dumped = true;
                        dump_movie_file(L"advance_control-input_icons_raw.gfx", data.data(),
                                        data.size());
                    }
                }
                store_original_locked(source, source_len, data);
            }
            movie = build_movie_locked(std::move(data), source, source_len, inplace, movie_name,
                                       state);
            if (movie == nullptr) {
                mark_test_name_failed(movie_name);
                return;
            }
            built = movie->ok;
        }
    }
    if (built) {
        icon_flow_bump(g_icon_movie_build_by_state, state);
        icon_flow_record(IconFlowKind::Build, state, movie_name != nullptr ? movie_name : "kind0");
    }
    if (movie_name == nullptr) {
        // kind 0 交接：只缓存改写结果，不改答案。实测这个版本的游戏之后确实会发
        // kind 3 的 input_icons.gfx 请求（由 serve_cached_movie 交回副本）；直接把
        // kind 0 的答案换掉会让图标渲染成空白（存储仍然用自己那块缓冲加载）。
        // 屏蔽打开时这份就是游戏原版影片，记下来给 kind 3 当“原版”交回。
        if (g_icon_block.load(std::memory_order_relaxed) && g_icon_movie_source == 0 &&
            movie->ok) {
            g_icon_movie_source = source;
            g_icon_movie_source_len = source_len;
        }
        trace_stage(movie->ok ? "serve:handover_cached" : "serve:handover_noicon");
        return;
    }
    char buffer[200]{};
    std::snprintf(buffer, sizeof(buffer), "memory:$%016llX,%zu,%s",
                  static_cast<unsigned long long>(
                      reinterpret_cast<std::uintptr_t>(movie->bytes.data())),
                  movie->bytes.size(), tail_text[0] != '\0' ? tail_text : "0:vise");
    const std::string text = buffer;
    const auto assign = reinterpret_cast<StringAssignFn>(g_icon_base + kStringAssignRva);
    char* kept = new char[text.size() + 1];
    std::memcpy(kept, text.c_str(), text.size() + 1);
    trace_stage("serve:assign");
    assign(out, kept);
    trace_stage("serve:assigned");
    g_test_served.fetch_add(1, std::memory_order_relaxed);
}

// kind 3：影片按名字加载另一个影片。如果 kind 0 交接时已经缓存了改写结果，直接把它
// 交回去（地址是常驻堆内存，长度是改写后的长度，tag 用 darner —— 用存储自己的 tag 会黑屏）。
// bytes 必须指向常驻内存（IconTestMovie::bytes）：加载器拿到答案字符串后还要去读那块
// 字节，指针一旦随着局部 vector 析构，读到的就是已释放的堆内存（实测会闪退）。
void assign_movie_answer(void* out, const std::vector<std::uint8_t>* bytes,
                         const char* movie_name, const char* stage) {
    if (bytes == nullptr || bytes->empty()) {
        return;
    }
    char buffer[320]{};
    std::snprintf(buffer, sizeof(buffer), "memory:$%016llX,%zu,0:darner:%s",
                  static_cast<unsigned long long>(
                      reinterpret_cast<std::uintptr_t>(bytes->data())),
                  bytes->size(),
                  movie_name != nullptr && movie_name[0] != '\0' ? movie_name : "input_icons.gfx");
    const auto assign = reinterpret_cast<StringAssignFn>(g_icon_base + kStringAssignRva);
    char* kept = new char[std::strlen(buffer) + 1];
    std::memcpy(kept, buffer, std::strlen(buffer) + 1);
    trace_stage(stage);
    assign(out, kept);
    trace_stage("serve:assigned");
    g_test_served.fetch_add(1, std::memory_order_relaxed);
}

// 按名加载（kind 3）：只交回原地替换变体。变体没建过就从 kind 0 存下的原始字节现建一份。
void serve_cached_movie(void* out, const char* movie_name) {
    if (!g_test_ready.load(std::memory_order_relaxed) || g_icon_base == nullptr ||
        out == nullptr) {
        return;
    }
    trace_stage("serve:cached_enter");
    const bool inplace = true;
    const int state = icon_effective_state();
    // 只拿指针：IconTestMovie 由 g_test_movies 里的 unique_ptr 常驻持有，字节在那之后
    // 不再改动，把副本留在局部 vector 里会让加载器读到已释放的内存。
    const std::vector<std::uint8_t>* bytes = nullptr;
    bool built = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_test_mutex);
        IconTestMovie* movie = nullptr;
        if (g_icon_movie_source != 0) {
            movie = find_movie_locked(g_icon_movie_source, g_icon_movie_source_len, inplace,
                                      state);
            if (movie == nullptr) {
                const std::vector<std::uint8_t>* original =
                    find_original_locked(g_icon_movie_source, g_icon_movie_source_len);
                if (original != nullptr) {
                    movie = build_movie_locked(*original, g_icon_movie_source,
                                               g_icon_movie_source_len, inplace, movie_name,
                                               state);
                    built = movie != nullptr && movie->ok;
                }
            }
        }
        if (movie != nullptr) {
            bytes = &movie->bytes;
        }
    }
    if (built) {
        icon_flow_bump(g_icon_movie_build_by_state, state);
        icon_flow_record(IconFlowKind::Build, state, movie_name != nullptr ? movie_name : "kind3");
    }
    if (bytes == nullptr) {
        return;
    }
    assign_movie_answer(out, bytes, movie_name, "serve:cached_assign");
}

// 说明：关掉开关时交回的是“纯追加变体”——原版类原样保留，视觉上就是原版；
// 打开开关时交回“原地替换变体”，缓存了原始类实例的界面（设置页）也会变 TEST。
// 已经画到屏幕上的提示要等界面重新加载影片才会更新。

// ---------------------------------------------------------------------------
// ApplicationDomain.getDefinition 钩子：按开关把图标类重定向到测试类。
// ---------------------------------------------------------------------------

using GetDefinitionFn = void (*)(void* vm, void* domain, void* out, const char* name,
                                 std::uint32_t len);

GetDefinitionFn g_prev_get_definition = nullptr;
void* g_get_definition_target = nullptr;
std::uint8_t g_getdef_chain_saved[5]{};
bool g_getdef_chained = false;
void* g_getdef_relay = nullptr;

// 5 字节 E9 跳转只能覆盖 ±2 GB；插件模块往往离游戏镜像很远。在目标附近找一页
// 空闲地址写中转代码（mov rax, detour; jmp rax），入口只需要跳到这页中转。
void* allocate_relay_near(const void* target) {
    const auto base = reinterpret_cast<std::uintptr_t>(target);
    for (std::uintptr_t delta = 0x10000u; delta < 0x40000000u; delta += 0x10000u) {
        const std::uintptr_t candidates[2] = {base - delta, base + delta};
        for (const std::uintptr_t candidate : candidates) {
            if (candidate < 0x10000u) {
                continue;
            }
            void* page = VirtualAlloc(reinterpret_cast<void*>(candidate), 0x1000,
                                      MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (page != nullptr) {
                return page;
            }
        }
    }
    return nullptr;
}

bool value_is_class(void* out) {
    if (out == nullptr) {
        return false;
    }
    std::uint32_t kind = 0;
    if (!read_guarded(out, &kind, sizeof(kind))) {
        return false;
    }
    if ((kind & 0x1Fu) != 0xCu) {
        return false;
    }
    std::uintptr_t object = 0;
    if (!read_guarded(static_cast<std::uint8_t*>(out) + 16, &object, sizeof(object))) {
        return false;
    }
    return object != 0;
}

std::string icon_variant_class_for_name(const char* name, std::uint32_t len) {
    if (name == nullptr || len <= sizeof(kIconClassPrefix) - 1 ||
        std::memcmp(name, kIconClassPrefix, sizeof(kIconClassPrefix) - 1) != 0) {
        return {};
    }
    const std::string full(name, len);
    static const char kSuffix[] = "Main_Button_";
    const std::size_t at = full.rfind(kSuffix);
    if (at == std::string::npos) {
        return {};
    }
    const std::size_t digits = at + sizeof(kSuffix) - 1;
    if (digits >= full.size() || full[digits] < '0' || full[digits] > '9') {
        return {};
    }
    const int index = std::atoi(full.c_str() + digits);
    const int button = ac_keymap::icon_index_to_button(index);
    if (button < 0) {
        return {};
    }
    std::string key;
    if (!ac_keymap::first_key_for_button_in_state(icon_effective_state(), button, key) ||
        key.empty()) {
        return {};
    }
    return gfx_icon_variant_class(full, key);
}

std::string alt_class_name(const char* name, std::uint32_t len, const char* prefix) {
    const std::size_t base = sizeof(kIconClassPrefix) - 1;
    if (len <= base || std::memcmp(name, kIconClassPrefix, base) != 0) {
        return {};
    }
    for (std::uint32_t i = static_cast<std::uint32_t>(base); i < len; ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return {};
        }
    }
    std::string alternate = prefix;
    alternate.append(name + base, len - base);
    return alternate;
}

void detour_get_definition(void* vm, void* domain, void* out, const char* name, std::uint32_t len) {
    if (g_prev_get_definition == nullptr) {
        return;
    }
    g_getdef_calls.fetch_add(1, std::memory_order_relaxed);
    const std::size_t icon_prefix_len = sizeof(kIconClassPrefix) - 1;
    const bool icon_class_query =
        name != nullptr && len > icon_prefix_len &&
        std::memcmp(name, kIconClassPrefix, icon_prefix_len) == 0;
    const int flow_state = icon_class_query ? icon_effective_state() : -1;
    if (icon_class_query && g_icon_block.load(std::memory_order_relaxed)) {
        icon_flow_bump(g_icon_getdef_by_state, flow_state);
        icon_flow_record_getdef(flow_state, name, len);
    }
    int trace_index = -1;
    if (name != nullptr) {
        const int index = g_getdef_name_count.load(std::memory_order_relaxed);
        if (index < 3) {
            int expected = index;
            if (g_getdef_name_count.compare_exchange_strong(
                    expected, index + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                const std::uint32_t copy = len < sizeof(g_getdef_names[0]) - 1
                                               ? len
                                               : static_cast<std::uint32_t>(
                                                     sizeof(g_getdef_names[0]) - 1);
                std::memcpy(g_getdef_names[index], name, copy);
                g_getdef_names[index][copy] = '\0';
            }
        }
        if (g_icon_block.load(std::memory_order_relaxed)) {
            static std::atomic<int> traced{0};
            const int next = traced.fetch_add(1, std::memory_order_relaxed);
            if (next < 40) {
                char text[96]{};
                const std::uint32_t copy = len < sizeof(text) - 1
                                               ? len
                                               : static_cast<std::uint32_t>(sizeof(text) - 1);
                std::memcpy(text, name, copy);
                trace_index = next;
                trace_fmt("getdef[%d] %s", next, text);
                // 同一个类名有时命中、有时落空，先看查询落在哪个 VM / 域上。
                trace_fmt("getdef[%d] vm %p domain %p", next, vm, domain);
                // 记下是谁在查类名：这决定了“已加载的提示”能不能被我们主动重建。
                void* frames[12]{};
                const USHORT depth = RtlCaptureStackBackTrace(
                    0, static_cast<DWORD>(std::size(frames)), frames, nullptr);
                for (USHORT i = 0; i < depth; ++i) {
                    const auto address = reinterpret_cast<std::uintptr_t>(frames[i]);
                    if (g_icon_base != nullptr &&
                        address >= reinterpret_cast<std::uintptr_t>(g_icon_base)) {
                        trace_fmt("getdef[%d] stack[%u] game+0x%llX", next,
                                  static_cast<unsigned>(i),
                                  static_cast<unsigned long long>(
                                      address - reinterpret_cast<std::uintptr_t>(g_icon_base)));
                    } else {
                        trace_fmt("getdef[%d] stack[%u] %p", next,
                                  static_cast<unsigned>(i), frames[i]);
                    }
                }
            }
        }
    }
    // 只有屏蔽打开时才重定向：屏蔽关着 = 启动器接管，界面从头到脚都该是启动器美术。
    // （之前“屏蔽关也重定向到 vise_orig”会让两个开关都关时也显示成原版图标。）
    if (g_icon_block.load(std::memory_order_relaxed) && out != nullptr && name != nullptr &&
        len > 0 && len <= 96) {
        std::string alternate;
        if (g_test_enabled.load(std::memory_order_relaxed)) {
            alternate = icon_variant_class_for_name(name, len);
            if (alternate.empty()) {
                // 当前状态这个按钮没有绑定键：回退到原版美术，而不是一个不存在的测试类。
                alternate = alt_class_name(name, len, kOrigClassPrefix);
            }
        } else {
            alternate = alt_class_name(name, len, kOrigClassPrefix);
        }
        if (!alternate.empty()) {
            g_prev_get_definition(vm, domain, out, alternate.c_str(),
                                  static_cast<std::uint32_t>(alternate.size()));
            if (value_is_class(out)) {
                g_test_redirect_hits.fetch_add(1, std::memory_order_relaxed);
                if (icon_class_query) {
                    icon_flow_bump(g_icon_getdef_hit_by_state, flow_state);
                }
                note_vm_lookup(vm, true);
                if (trace_index >= 0) {
                    trace_value("alt-hit", trace_index, out);
                }
                return;
            }
            g_test_redirect_misses.fetch_add(1, std::memory_order_relaxed);
            if (icon_class_query) {
                icon_flow_bump(g_icon_getdef_miss_by_state, flow_state);
            }
            note_vm_lookup(vm, false);
            if (trace_index >= 0) {
                trace_value("alt", trace_index, out);
            }
        }
    }
    g_prev_get_definition(vm, domain, out, name, len);
    if (trace_index >= 0) {
        trace_value("orig", trace_index, out);
    }
}

bool install_get_definition_hook(std::uint8_t* base) {
    if (g_get_definition_active || base == nullptr) {
        return g_get_definition_active;
    }
    std::uint8_t* target = base + kGetDefinitionRva;
    std::uint8_t bytes[sizeof(kGetDefinitionEntry)]{};
    static bool mismatch_logged = false;
    if (!read_guarded(target, bytes, sizeof(bytes)) ||
        std::memcmp(bytes, kGetDefinitionEntry, sizeof(bytes)) != 0) {
        // 启动器可能已经把入口改成一条 5 字节的 E9 跳转。不要覆盖它的功能：
        // 把它那条跳转的目标当作“原函数”接力，我们只换掉 5 字节入口。
        // 5 字节相对跳转只能覆盖 ±2 GB；插件模块通常离游戏镜像很远，所以先在
        // 入口附近分配一段中转代码（mov rax, detour; jmp rax），再跳到中转。
        if (read_guarded(target, bytes, 5) && bytes[0] == 0xE9) {
            std::int32_t rel = 0;
            std::memcpy(&rel, bytes + 1, 4);
            auto* dest = target + 5 + rel;
            if (dest != nullptr &&
                dest != reinterpret_cast<void*>(&detour_get_definition)) {
                void* relay = allocate_relay_near(target);
                if (relay != nullptr) {
                    std::uint8_t code[12] = {0x48, 0xB8};  // mov rax, imm64
                    const auto to =
                        reinterpret_cast<std::uintptr_t>(&detour_get_definition);
                    std::memcpy(code + 2, &to, sizeof(to));
                    code[10] = 0xFF;  // jmp rax
                    code[11] = 0xE0;
                    std::memcpy(relay, code, sizeof(code));
                    FlushInstructionCache(GetCurrentProcess(), relay, sizeof(code));
                    const std::int64_t jump =
                        static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(relay)) -
                        static_cast<std::int64_t>(
                            reinterpret_cast<std::uintptr_t>(target) + 5);
                    DWORD old = 0;
                    if (jump >= INT32_MIN && jump <= INT32_MAX &&
                        VirtualProtect(target, 5, PAGE_EXECUTE_READWRITE, &old) != FALSE) {
                        std::uint8_t patch[5] = {0xE9};
                        const std::int32_t rel32 = static_cast<std::int32_t>(jump);
                        std::memcpy(patch + 1, &rel32, 4);
                        std::memcpy(g_getdef_chain_saved, bytes, 5);
                        std::memcpy(target, patch, 5);
                        DWORD ignored = 0;
                        VirtualProtect(target, 5, old, &ignored);
                        FlushInstructionCache(GetCurrentProcess(), target, 5);
                        g_getdef_chained = true;
                        g_getdef_relay = relay;
                        g_prev_get_definition = reinterpret_cast<GetDefinitionFn>(dest);
                        g_get_definition_target = target;
                        g_get_definition_active = true;
                        log("图标: 启动器已钩过 getDefinition，改为接力它的跳转"
                            "（目标 +0x%llX，中转页 %p）",
                            static_cast<unsigned long long>(
                                reinterpret_cast<std::uintptr_t>(dest) -
                                reinterpret_cast<std::uintptr_t>(base)),
                            relay);
                        return true;
                    }
                    VirtualFree(relay, 0, MEM_RELEASE);
                }
            }
        }
        if (!mismatch_logged) {
            mismatch_logged = true;
            log("图标: getDefinition 的入口字节不匹配（可能已被别的启动器钩过），跳过重定向；"
                "读到 %02X %02X %02X %02X %02X %02X %02X",
                bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6]);
        }
        return false;
    }
    if (!ensure_minhook()) {
        return false;
    }
    void* original = nullptr;
    const MH_STATUS status =
        MH_CreateHook(target, reinterpret_cast<void*>(&detour_get_definition), &original);
    if (status != MH_OK && status != MH_ERROR_ALREADY_CREATED) {
        log("图标: getDefinition 挂钩失败（MH_STATUS=%d）", static_cast<int>(status));
        return false;
    }
    if (status == MH_OK && MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        log("图标: getDefinition 启用失败");
        return false;
    }
    g_prev_get_definition = reinterpret_cast<GetDefinitionFn>(original);
    g_get_definition_target = target;
    g_get_definition_active = true;
    log("图标: 已挂钩 getDefinition（+0x%llX），开关打开后把图标类重定向到测试类",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(target) -
                                        reinterpret_cast<std::uintptr_t>(base)));
    return true;
}

void uninstall_get_definition_hook() {
    if (!g_get_definition_active) {
        return;
    }
    g_get_definition_active = false;
    if (g_getdef_chained && g_get_definition_target != nullptr) {
        DWORD old = 0;
        if (VirtualProtect(g_get_definition_target, 5, PAGE_EXECUTE_READWRITE, &old) != FALSE) {
            std::memcpy(g_get_definition_target, g_getdef_chain_saved, 5);
            DWORD ignored = 0;
            VirtualProtect(g_get_definition_target, 5, old, &ignored);
            FlushInstructionCache(GetCurrentProcess(), g_get_definition_target, 5);
        }
        g_getdef_chained = false;
        if (g_getdef_relay != nullptr) {
            VirtualFree(g_getdef_relay, 0, MEM_RELEASE);
            g_getdef_relay = nullptr;
        }
    } else if (g_get_definition_target != nullptr) {
        MH_DisableHook(g_get_definition_target);
        MH_RemoveHook(g_get_definition_target);
    }
    g_get_definition_target = nullptr;
    g_prev_get_definition = nullptr;
}


std::uint8_t* resolve_game_base_for_icons() {
    const auto cached = g_game_base.load(std::memory_order_acquire);
    if (cached != 0) {
        return reinterpret_cast<std::uint8_t*>(cached);
    }
    std::uint8_t* target = nullptr;
    if (find_auto_centre_module(&target) != nullptr && target != nullptr) {
        return target - kAutoCentreRva;
    }
    bool exact = false;
    PeIdentity identity{};
    return find_mapped_game_image(&exact, &identity);
}

bool write_icon_slot(void* value) {
    if (g_icon_base == nullptr) {
        return false;
    }
    auto* slot = reinterpret_cast<void**>(g_icon_base + kMovieSlotRva);
    DWORD old_protect = 0;
    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_protect) == FALSE) {
        log("图标: 无法改写指针槽（VirtualProtect 错误码 %lu）", GetLastError());
        return false;
    }
    std::memcpy(slot, &value, sizeof(value));
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old_protect, &ignored);
    return true;
}

void detour_movie_address(void* self, void* out, const void* location) {
    if (g_in_movie_detour) {
        // 重入（上一级函数又绕回我们）：直接走游戏原始构建函数，别自己套自己。
        MovieAddressFn raw = g_original_movie_address;
        if (raw == nullptr ||
            reinterpret_cast<void*>(raw) ==
                reinterpret_cast<void*>(&detour_movie_address)) {
            return;
        }
        if (g_prev_movie_hooked && g_prev_trampoline != nullptr &&
            reinterpret_cast<void*>(raw) == g_prev_hooked_target) {
            raw = g_prev_trampoline;
        }
        raw(self, out, location);
        return;
    }
    struct DetourScope {
        DetourScope() { g_in_movie_detour = true; }
        ~DetourScope() { g_in_movie_detour = false; }
    } scope;
    std::uint32_t kind = 0xFFFFFFFFu;
    char name[96]{};
    const bool named = read_movie_name(location, kind, name, sizeof(name));
    {
        char marker[160]{};
        std::snprintf(marker, sizeof(marker), "req kind=%u named=%d name=%.48s", kind,
                      named ? 1 : 0, named ? name : "-");
        trace_stage(marker);
    }
    // kind 0 是“流式存储刚把影片读进内存”的交接请求，location 里的不是影片名，
    // 而且没有安全的改写时机；只处理 kind 3（按名字加载），并且只在名字确实是
    // 图标影片时才改写，避免碰字体 / 贴图这类大资源。
    if (named && kind == 3) {
        note_movie_name(name, kind);
    }
    const bool is_icon = named && kind == 3 && std::strstr(name, "input_icons") != nullptr;
    if (is_icon) {
        g_icon_request_count.fetch_add(1, std::memory_order_relaxed);
        g_icon_request_total.fetch_add(1, std::memory_order_relaxed);
        const int flow_state = icon_effective_state();
        icon_flow_bump(g_icon_movie_req_by_state, flow_state);
        icon_flow_record(IconFlowKind::Request, flow_state, name);
        const int index = g_icon_name_sample_count.load(std::memory_order_relaxed);
        if (index < kIconNameSamples) {
            int expected = index;
            if (g_icon_name_sample_count.compare_exchange_strong(
                    expected, index + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                IconRequestSample& sample = g_icon_samples[index];
                sample.kind = kind;
                RtlCaptureStackBackTrace(1, 3, reinterpret_cast<void**>(sample.frames), nullptr);
                std::snprintf(sample.name, sizeof(sample.name), "%s", name);
            }
        }
    } else {
        g_other_movie_count.fetch_add(1, std::memory_order_relaxed);
        g_other_movie_total.fetch_add(1, std::memory_order_relaxed);
    }

    // 高级控制关着：一字不改，接力启动器自己的影片——界面从头到脚都是启动器美术。
    // 高级控制开着：也接力启动器自己的影片（启动器可能把真正的取影片函数藏在自己的
    // 钩子后面，绕过它就等于绕过整条取片链路），拿到字节后由下面把按键图标换成
    // advance_control\icon 里的图片。
    const bool bypass = !g_icon_block.load(std::memory_order_relaxed);
    MovieAddressFn target = g_prev_movie_address;
    if (target == nullptr) {
        target = g_original_movie_address;
    }
    if (target == nullptr) {
        return;
    }
    target(self, out, location);
    if (bypass) {
        g_icon_bypass_count.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // kind 0 = 存储刚把影片读进内存（答案指向真实影片字节），只缓存、不改答案；
    // kind 3 = 按名字加载图标影片，交回改写后的变体（没有就现改）。
    if (kind == 0) {
        capture_icon_answer(out);
        serve_test_movie(out, nullptr);
        return;
    }
    if (!is_icon) {
        return;
    }
    if (g_icon_movie_source != 0 &&
        (g_cached_icon_movie != nullptr || test_name_failed(name))) {
        serve_cached_movie(out, name);
    } else {
        // 交接时没抓到原片：直接从答案地址改。
        serve_test_movie(out, name);
    }
}

// 游戏如果在模块初始化时就把指针槽里的函数指针读走缓存了（只改槽值追不上），
// 就把槽里原来那个函数（启动器的钩子）本身也钩住，让“缓存了函数指针”的调用
// 路径也能进 detour。成功时链式目标改成跳板，避免 detour 调到自己。
bool install_prev_movie_hook(std::uint64_t previous) {
    if (previous == 0) {
        return false;
    }
    void* target = reinterpret_cast<void*>(previous);
    if (target == reinterpret_cast<void*>(&detour_movie_address)) {
        return false;
    }
    if (g_prev_movie_hooked && g_prev_hooked_target == target &&
        g_prev_trampoline != nullptr) {
        g_prev_movie_address = g_prev_trampoline;
        return true;
    }
    if (g_prev_movie_hooked && g_prev_hooked_target != nullptr) {
        MH_DisableHook(g_prev_hooked_target);
        MH_RemoveHook(g_prev_hooked_target);
        g_prev_movie_hooked = false;
        g_prev_hooked_target = nullptr;
        g_prev_trampoline = nullptr;
    }
    if (!ensure_minhook()) {
        return false;
    }
    void* original = nullptr;
    const MH_STATUS status =
        MH_CreateHook(target, reinterpret_cast<void*>(&detour_movie_address), &original);
    if (status != MH_OK) {
        if (status == MH_ERROR_ALREADY_CREATED && g_prev_trampoline == nullptr) {
            g_prev_movie_address = reinterpret_cast<MovieAddressFn>(previous);
            log("图标: 上一个取影片函数 0x%llX 已经被钩过（MH_ERROR_ALREADY_CREATED），"
                "保持接力原函数",
                static_cast<unsigned long long>(previous));
            return false;
        }
        log("图标: 钩住上一个取影片函数 0x%llX 失败（MH_STATUS=%d），只靠指针槽"
            "（游戏若缓存过函数指针，替换仍不会生效）",
            static_cast<unsigned long long>(previous), static_cast<int>(status));
        return false;
    }
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        log("图标: 启用上一个取影片函数的钩子失败");
        return false;
    }
    g_prev_hooked_target = target;
    g_prev_trampoline = reinterpret_cast<MovieAddressFn>(original);
    g_prev_movie_address = g_prev_trampoline;
    g_prev_movie_hooked = true;
    log("图标: 已钩住上一个取影片函数 0x%llX（游戏若缓存了函数指针，也会走到这里）",
        static_cast<unsigned long long>(previous));
    return true;
}

bool install_icon_hook() {
    if (g_icon_active) {
        return true;
    }
    std::uint8_t* base = resolve_game_base_for_icons();
    if (base == nullptr) {
        if (!g_icon_install_failed_logged) {
            g_icon_install_failed_logged = true;
            log("图标: 还没找到游戏镜像，稍后重试接管启动器的图标钩子");
        }
        return false;
    }
    PeIdentity identity{};
    if (!read_pe_identity(base, &identity) ||
        identity.image_size <= kMovieSlotRva + sizeof(void*) ||
        identity.image_size <= kMovieBuilderRva + sizeof(kMovieBuilderPrologue)) {
        if (!g_icon_install_failed_logged) {
            g_icon_install_failed_logged = true;
            log("图标: 游戏镜像的 PE 头异常（image_size=0x%X），跳过图标接管", identity.image_size);
        }
        return false;
    }

    std::uint64_t slot_value = 0;
    if (!read_guarded(base + kMovieSlotRva, &slot_value, sizeof(slot_value))) {
        if (!g_icon_install_failed_logged) {
            g_icon_install_failed_logged = true;
            log("图标: 指针槽 0x%llX 不可读，跳过图标接管",
                static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(base) +
                                                kMovieSlotRva));
        }
        return false;
    }

    const std::uint64_t image_begin = reinterpret_cast<std::uint64_t>(base);
    const std::uint64_t image_end = image_begin + identity.image_size;
    const bool slot_in_image = slot_value >= image_begin && slot_value < image_end;
    std::uint8_t bytes[sizeof(kMovieBuilderPrologue)]{};
    MovieAddressFn original = nullptr;
    if (slot_in_image &&
        read_guarded(reinterpret_cast<const void*>(slot_value), bytes, sizeof(bytes)) &&
        std::memcmp(bytes, kMovieBuilderPrologue, sizeof(bytes)) == 0) {
        original = reinterpret_cast<MovieAddressFn>(slot_value);
    }
    if (original == nullptr) {
        auto* fallback = base + kMovieBuilderRva;
        if (read_guarded(fallback, bytes, sizeof(bytes)) &&
            std::memcmp(bytes, kMovieBuilderPrologue, sizeof(bytes)) == 0) {
            original = reinterpret_cast<MovieAddressFn>(fallback);
        }
    }
    if (original == nullptr) {
        if (!g_icon_install_failed_logged) {
            g_icon_install_failed_logged = true;
            log("图标: 找不到游戏原始的影片地址构建函数（+0x1A30040 的 prologue 不匹配，可能不是 1.0.2.1），跳过图标接管");
        }
        return false;
    }

    g_icon_base = base;
    g_icon_slot = reinterpret_cast<void**>(base + kMovieSlotRva);
    g_original_movie_address = original;
    g_prev_movie_address = reinterpret_cast<MovieAddressFn>(slot_value);
    if (!write_icon_slot(reinterpret_cast<void*>(&detour_movie_address))) {
        g_icon_base = nullptr;
        g_icon_slot = nullptr;
        g_original_movie_address = nullptr;
        g_prev_movie_address = nullptr;
        return false;
    }
    g_icon_active = true;
    g_icon_launcher_detected = !slot_in_image;
    g_slot_previous = reinterpret_cast<MovieAddressFn>(slot_value);
    install_prev_movie_hook(slot_value);
    if (slot_in_image) {
        log("图标: 指针槽原值是游戏镜像内的原函数 0x%llX（未检测到启动器的图标钩子），已接管",
            static_cast<unsigned long long>(slot_value));
    } else {
        log("图标: 检测到启动器图标钩子 0x%llX（不在游戏镜像内），已接管指针槽；"
            "打开【屏蔽启动器按键图标】后直通游戏原影片",
            static_cast<unsigned long long>(slot_value));
    }
    // 0.17.3 起把 getDefinition 重定向重新装回去：启动器很多图标实例是在影片建好之后
    // 才创建的（包括启动菜单），原地替换改不到它们，而 0.16.x 能正常显示正是靠这条链路。
    // 两条链路同时开着：类名重定向管新实例，原地替换管已经缓存住的实例。
    if (g_icon_block.load(std::memory_order_relaxed)) {
        install_get_definition_hook(base);
    }
    return true;
}

// 启动器可能在本插件之后才装钩子（覆盖指针槽），每秒检查一次并重新接管。
void refresh_icon_slot() {
    if (!g_icon_active || g_icon_slot == nullptr) {
        return;
    }
    std::uint64_t current = 0;
    if (!read_guarded(g_icon_slot, &current, sizeof(current)) ||
        current == reinterpret_cast<std::uint64_t>(&detour_movie_address)) {
        return;
    }
    if (current != 0) {
        g_prev_movie_address = reinterpret_cast<MovieAddressFn>(current);
        g_slot_previous = reinterpret_cast<MovieAddressFn>(current);
        install_prev_movie_hook(current);
    }
    if (write_icon_slot(reinterpret_cast<void*>(&detour_movie_address))) {
        log("图标: 指针槽被重新写入 0x%llX（启动器后装的钩子？），已重新接管",
            static_cast<unsigned long long>(current));
    }
}

// 类重定向的补装：首次安装时游戏镜像可能还没映射好，所以每秒重试一次。
void refresh_icon_redirect() {
    if (!g_icon_block.load(std::memory_order_relaxed) || g_icon_base == nullptr) {
        return;
    }
    if (!g_get_definition_active) {
        install_get_definition_hook(g_icon_base);
    }
}

// 类重定向跟着【高级控制】开关走：打开就装，关掉就卸（否则界面里还显示我们换过的图）。
void apply_icon_redirect(bool on) {
    if (!on) {
        uninstall_get_definition_hook();
        return;
    }
    if (g_icon_base != nullptr && !g_get_definition_active) {
        install_get_definition_hook(g_icon_base);
    }
}

void uninstall_icon_hook() {
    g_icon_block.store(false, std::memory_order_relaxed);
    uninstall_get_definition_hook();
    if (!g_icon_active) {
        return;
    }
    g_icon_active = false;
    if (g_prev_movie_hooked && g_prev_hooked_target != nullptr) {
        MH_DisableHook(g_prev_hooked_target);
        MH_RemoveHook(g_prev_hooked_target);
        g_prev_movie_hooked = false;
        g_prev_hooked_target = nullptr;
        g_prev_trampoline = nullptr;
    }
    if (g_slot_previous != nullptr) {
        write_icon_slot(reinterpret_cast<void*>(g_slot_previous));
    }
    g_slot_previous = nullptr;
    g_icon_base = nullptr;
    g_icon_slot = nullptr;
    g_prev_movie_address = nullptr;
    g_original_movie_address = nullptr;
}

// ---------------------------------------------------------------------------
// INI
// ---------------------------------------------------------------------------





void apply_icon_block(bool on, bool save) {
    if (on && !g_icon_active) {
        install_icon_hook();  // 游戏镜像可能刚映射，先试一次
    }
    if (on && !g_icon_active) {
        g_rt.icon_block.store(false, std::memory_order_relaxed);
        sync_toggle_state();
        log("图标: 打开失败 —— 还没找到 1.0.2.1 的游戏镜像（或 0x001A30040 的 prologue 不匹配），"
            "无法接管启动器的图标钩子");
        return;
    }
    g_rt.icon_block.store(on, std::memory_order_relaxed);
    g_icon_block.store(on, std::memory_order_relaxed);
    if (g_icon_base != nullptr) {
        if (on) {
            // 类重定向跟着开关走：关掉时必须卸掉，否则界面里还会显示我们换过的图。
            install_get_definition_hook(g_icon_base);
        }
    }
    if (!on) {
        uninstall_get_definition_hook();
    }
    if (!on) {
        g_trace_enabled.store(g_rt.debug.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
    }
    sync_toggle_state();
    if (save) {
        save_config();
    }
    if (!g_icon_launcher_detected) {
        log("图标: 没有检测到启动器的图标钩子，无需屏蔽");
    } else {
        log("图标: %s", on ? "已屏蔽启动器的按键图标（已加载的界面要等重新加载图标影片后才变；"
                             "要立刻看到效果请保持 icon_block=1 后重启游戏）"
                           : "已恢复启动器的按键图标（之后加载的影片由启动器自己画；"
                             "已经画好的界面要等它重新加载）");
    }
}

void on_icon_toggle(void* /*user*/, std::int32_t enabled) {
    g_rt.icon_pending.store(enabled != 0 ? 1 : -1, std::memory_order_relaxed);
}
