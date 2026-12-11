// The native Game UI table driven with fake game functions: a notice of each
// implemented kind, the prompt-manager prompt, the unimplemented surfaces,
// and the script-thread gate.

#include "gfx_test_files.hpp"

#include <vise/game_ui_runtime.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace vise::core;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

struct RecordSnapshot {
    std::array<uint8_t, 0x100> bytes{};
    std::size_t size = 0u;
    uint32_t type = 0u;
    void* manager = nullptr;
};

struct Fake {
    std::array<uint8_t, 0x200> record{};
    std::array<uint8_t, 0x40> dictionary{};
    std::array<uint8_t, 0x100> texture{};
    std::array<uint8_t, 0x40> store{};
    RecordSnapshot posted{};
    std::map<std::size_t, std::string> strings;
    std::vector<std::string> calls;
    int lock_depth = 0;
    bool no_manager = false;
    bool fault_in_post = false;
    bool thread_ok = true;
    bool script_ok = true;
    bool key_exists = false;
    uint32_t next_id = 77u;
    uint8_t manager{};
    uint8_t lock_object{};
    uint8_t prompt_object{};
    int32_t prompt_handle = 0;
    // With own_prompt_handles every prompt gets its own handle, a deleted one
    // is gone and only a live one reports a press; otherwise every prompt is 42.
    bool own_prompt_handles = false;
    std::vector<int32_t> live_prompts;
    std::vector<int32_t> deleted_prompts;
    // The handles the pressed query was asked about, in order (own handles only).
    std::vector<int32_t> asked_prompts;
    uint64_t allocated_size = 0u;
    std::string prompt_text;
    int create_calls = 0;
    bool refuse_texture = false; // the game makes no texture (no memory for one)
    int register_calls = 0;
    int remove_calls = 0;
    int dict_dtor_calls = 0;
    uint32_t registered_slot = 5u;
    uint64_t page_handle = 0x1122334455667788ull;
    int page_push_calls = 0;
    int page_remove_calls = 0;
    int page_update_calls = 0;
    uint32_t page_heading = 0u;
    uint32_t page_background = 0u;
    uint8_t page_priority = 0u;
    std::array<uint32_t, 5> page_labels{};
    uint32_t page_label_count = 0u;
    std::string page_body;
    std::vector<uint64_t> phone_fields;
    int phone_notify_calls = 0;
    int phone_appended_calls = 0;
    int phone_removed_calls = 0;
    uint32_t phone_removed_index = 0u;
    std::array<uint8_t, 8u * 0x40u> phone_pool{};
    uint32_t phone_pool_used = 0u;
};

Fake g_fake;

std::size_t offset_in_record(const void* p)
{
    return static_cast<std::size_t>(static_cast<const uint8_t*>(p) - g_fake.record.data());
}

std::string record_string(std::size_t offset)
{
    const auto it = g_fake.strings.find(offset);
    return it == g_fake.strings.end() ? std::string{} : it->second;
}

template <typename T>
T record_value(std::size_t offset)
{
    T value{};
    std::memcpy(&value, g_fake.posted.bytes.data() + offset, sizeof(value));
    return value;
}

uint32_t read_u32_test(const void* base, std::size_t offset)
{
    uint32_t value = 0u;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

void fake_lock(void* lock)
{
    g_fake.calls.push_back(lock == &g_fake.lock_object ? "lock" : "lock?");
    ++g_fake.lock_depth;
}

void fake_unlock(void* lock)
{
    g_fake.calls.push_back(lock == &g_fake.lock_object ? "unlock" : "unlock?");
    --g_fake.lock_depth;
}

void* fake_manager()
{
    return g_fake.no_manager ? nullptr : &g_fake.manager;
}

void* fake_allocate(uint64_t size)
{
    if (size > g_fake.record.size())
        return nullptr;
    g_fake.allocated_size = size;
    if (size == 0x40u) {
        g_fake.dictionary.fill(0);
        return g_fake.dictionary.data();
    }
    g_fake.record.fill(0xCC);
    return g_fake.record.data();
}

void fake_set_string(void* field, const char* text)
{
    g_fake.strings[offset_in_record(field)] = text ? text : "";
}

uint32_t fake_post(void* manager, uint32_t type, void* record)
{
    if (g_fake.fault_in_post)
        return 0u;
    g_fake.posted.size = static_cast<std::size_t>(g_fake.allocated_size);
    std::memcpy(g_fake.posted.bytes.data(), record, g_fake.posted.bytes.size());
    g_fake.posted.type = type;
    g_fake.posted.manager = manager;
    return g_fake.next_id;
}

template <uint32_t Type>
void* fake_ctor(void* record)
{
    std::memset(record, 0, 0x10);
    return record;
}

bool fake_prompt_live(int32_t handle)
{
    if (!g_fake.own_prompt_handles)
        return handle == 42;
    return std::find(g_fake.live_prompts.begin(), g_fake.live_prompts.end(), handle) !=
           g_fake.live_prompts.end();
}

void* fake_prompt_lookup(int32_t handle)
{
    g_fake.prompt_handle = handle;
    return fake_prompt_live(handle) ? &g_fake.prompt_object : nullptr;
}

void fake_prompt_set_text(void* prompt, uint32_t, const char* text)
{
    if (prompt == &g_fake.prompt_object)
        g_fake.prompt_text = text ? text : "";
}

void fake_dict_dtor(void*, int)
{
    ++g_fake.dict_dtor_calls;
}

void* g_dict_vtable[1] = {reinterpret_cast<void*>(&fake_dict_dtor)};

void* fake_create_texture(
    uint64_t,
    const void*,
    uint32_t,
    uint32_t,
    const void*,
    uint32_t,
    uint8_t,
    void*,
    uint64_t,
    void*)
{
    ++g_fake.create_calls;
    if (g_fake.refuse_texture)
        return nullptr;
    g_fake.texture.fill(0);
    *reinterpret_cast<uint16_t*>(g_fake.texture.data() + 0x46u) = 1u;
    return g_fake.texture.data();
}

void* fake_make_dictionary(void* dictionary)
{
    *reinterpret_cast<void**>(dictionary) = g_dict_vtable;
    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(dictionary) + 0x18u) = 1u;
    return dictionary;
}

bool fake_add_texture(void*, uint32_t, void*)
{
    return true;
}

void fake_register_dictionary(void*, uint32_t* out_slot, uint64_t, void*)
{
    ++g_fake.register_calls;
    *out_slot = g_fake.registered_slot;
}

bool fake_key_exists(void*, uint64_t)
{
    return g_fake.key_exists;
}

uint32_t fake_slot_holders(void*, uint32_t)
{
    return 1u;
}

void fake_remove_slot(void*, uint32_t)
{
    ++g_fake.remove_calls;
}

void fake_release_texture(void*)
{
    ++g_fake.dict_dtor_calls;
}

void* fake_alert_manager()
{
    return &g_fake.manager;
}

uint64_t fake_alert_push(
    void*,
    uint32_t heading,
    const char* body,
    const void* buttons,
    uint8_t priority,
    uint32_t background)
{
    ++g_fake.page_push_calls;
    g_fake.page_heading = heading;
    g_fake.page_body = body ? body : "";
    g_fake.page_priority = priority;
    g_fake.page_background = background;
    g_fake.page_label_count = 0u;
    if (buttons) {
        const auto* labels = static_cast<const uint32_t*>(buttons);
        for (uint32_t i = 0; i < 5u && labels[i] != 0u; ++i) {
            g_fake.page_labels[i] = labels[i];
            ++g_fake.page_label_count;
        }
    }
    return g_fake.page_handle;
}

void fake_alert_remove(void*, uint64_t)
{
    ++g_fake.page_remove_calls;
}

void fake_alert_update(void*, uint64_t, uint32_t heading, const char* body)
{
    ++g_fake.page_update_calls;
    g_fake.page_heading = heading;
    g_fake.page_body = body ? body : "";
}

void fake_button_original(void*, void*) {}

struct PauseSettingsFake {
    int pause_copies = 0;
    int pause_inserts = 0;
    int pause_parse_calls = 0;
    std::array<std::array<uint8_t, 0x68>, 8> pause_copies_storage{};
    int pause_attach_calls = 0;
    int pause_send_calls = 0;
    int pause_route_calls = 0;
    int settings_count_calls = 0;
    int settings_maker_calls = 0;
    int settings_refresh_calls = 0;
    int settings_labels_calls = 0;
    int settings_original_changes = 0;
    int settings_growth_calls = 0;
    int settings_section_find_calls = 0;
    std::array<uint8_t, 0x100> settings_row{};
    std::array<uint8_t, 0x18> settings_reference{};
    uint8_t* our_section = nullptr;
};

PauseSettingsFake g_ps;

void* fake_pause_copy_element(void*)
{
    if (g_ps.pause_copies >= static_cast<int>(g_ps.pause_copies_storage.size()))
        return nullptr;
    auto* const copy = g_ps.pause_copies_storage[g_ps.pause_copies++].data();
    return copy;
}

void fake_pause_insert_after(void*, void*)
{
    ++g_ps.pause_inserts;
}

void fake_pause_parse_array(void*, void*, void*)
{
    ++g_ps.pause_parse_calls;
}

void fake_pause_attach(void*, void*, uint8_t)
{
    ++g_ps.pause_attach_calls;
}

void fake_pause_send(void*, void*)
{
    ++g_ps.pause_send_calls;
}

int fake_pause_route(void*, void*)
{
    ++g_ps.pause_route_calls;
    return 7;
}

struct FakePauseAttribute {
    uint8_t pad[8]{};
    const char* text = nullptr;
    uint8_t kind = 0; // 0 = string value, at attr+0x10
};

void* fake_pause_find_attribute(void*, const char* name)
{
    static const char stack_type[] = "rage__fwuiStackPanel";
    static FakePauseAttribute attr{};
    attr.text = stack_type;
    return name && std::strcmp(name, "type") == 0 ? &attr : nullptr;
}

int fake_settings_count(void* rows, uint32_t* count)
{
    ++g_ps.settings_count_calls;
    (void)rows;
    if (count)
        *count = 10u;
    return 10;
}

void* fake_settings_row_maker(void* reference)
{
    ++g_ps.settings_maker_calls;
    std::memcpy(g_ps.settings_reference.data(), reference, g_ps.settings_reference.size());
    g_ps.settings_row.fill(0);
    return g_ps.settings_row.data();
}

void fake_settings_growth(void* section, uint32_t capacity)
{
    ++g_ps.settings_growth_calls;
    *reinterpret_cast<uint32_t*>(section) = capacity;
}

void* fake_settings_section_find(void*, uint32_t* hash)
{
    ++g_ps.settings_section_find_calls;
    if (g_ps.our_section && hash)
        *reinterpret_cast<uint32_t*>(g_ps.our_section + 0x10u) = *hash;
    return g_ps.our_section;
}

void fake_settings_row_refresh(void*)
{
    ++g_ps.settings_refresh_calls;
}

void fake_settings_row_labels(void*)
{
    ++g_ps.settings_labels_calls;
}

void fake_settings_value_change(void*, void*)
{
    ++g_ps.settings_original_changes;
}

void fake_phone_lock(void* lock)
{
    g_fake.calls.push_back(lock == &g_fake.lock_object ? "phone_lock" : "phone_lock?");
}

void fake_phone_unlock(void* lock)
{
    g_fake.calls.push_back(lock == &g_fake.lock_object ? "phone_unlock" : "phone_unlock?");
}

void fake_phone_notify_field(void* field)
{
    ++g_fake.phone_notify_calls;
    g_fake.phone_fields.push_back(reinterpret_cast<uint64_t>(field));
}

void fake_phone_notify_appended(void* field)
{
    ++g_fake.phone_appended_calls;
    g_fake.phone_fields.push_back(reinterpret_cast<uint64_t>(field));
}

void fake_phone_notify_removed(void* field, uint32_t index)
{
    ++g_fake.phone_removed_calls;
    g_fake.phone_removed_index = index;
    g_fake.phone_fields.push_back(reinterpret_cast<uint64_t>(field));
}

void fake_phone_new(void** out, void* klass)
{
    if (!out || g_fake.phone_pool_used >= 8u) {
        if (out)
            *out = nullptr;
        return;
    }
    uint8_t* const slot = g_fake.phone_pool.data() + g_fake.phone_pool_used * 0x40u;
    ++g_fake.phone_pool_used;
    std::memset(slot, 0, 0x40u);
    *reinterpret_cast<void**>(slot) = klass;
    *out = slot;
}

void fake_phone_array_store(void* array, uint32_t index, void* value)
{
    if (!array || index >= 32u)
        return;
    *reinterpret_cast<void**>(static_cast<uint8_t*>(array) + 0x28u + index * 8u) = value;
}

void* fake_phone_new_array(uint32_t, uint32_t, void*)
{
    return nullptr;
}

void fake_phone_original(void*) {}

bool fake_thread_ready() noexcept
{
    return g_fake.thread_ok;
}

bool fake_script_ready() noexcept
{
    return g_fake.script_ok;
}

void fake_log(void*, const char*) noexcept {}

GameUiGame fake_game();

void configure_runtime(GameUiRuntime& runtime, NativeRegistry* natives)
{
    runtime.game = fake_game();
    runtime.natives = natives;
    runtime.thread_ready = &fake_thread_ready;
    runtime.script_ready = &fake_script_ready;
    runtime.log = &fake_log;
    runtime.hud_ready = true;
    runtime.prompt_ready = true;
}

GameUiGame fake_game()
{
    GameUiGame game{};
    game.native_lock = &g_fake.lock_object;
    game.lock = &fake_lock;
    game.unlock = &fake_unlock;
    game.message_manager = &fake_manager;
    game.allocate = &fake_allocate;
    game.set_string = &fake_set_string;
    game.post = &fake_post;
    game.ctor_type0 = &fake_ctor<0>;
    game.ctor_type1 = &fake_ctor<1>;
    game.ctor_type3 = &fake_ctor<3>;
    game.ctor_type4 = &fake_ctor<4>;
    game.ctor_type6 = &fake_ctor<6>;
    game.ctor_type7 = &fake_ctor<7>;
    game.ctor_type8 = &fake_ctor<8>;
    game.ctor_type11 = &fake_ctor<11>;
    game.ctor_type12 = &fake_ctor<12>;
    game.prompt_lookup = &fake_prompt_lookup;
    game.prompt_set_text = &fake_prompt_set_text;
    game.picture_store = g_fake.store.data();
    game.create_texture = &fake_create_texture;
    game.make_dictionary = &fake_make_dictionary;
    game.add_texture = &fake_add_texture;
    game.register_dictionary = &fake_register_dictionary;
    game.key_exists = &fake_key_exists;
    game.slot_holders = &fake_slot_holders;
    game.remove_slot = &fake_remove_slot;
    game.release_texture = &fake_release_texture;
    game.alert_manager = &fake_alert_manager;
    game.alert_push = &fake_alert_push;
    game.alert_remove = &fake_alert_remove;
    game.alert_update = &fake_alert_update;
    game.pause_parse_array = &fake_pause_parse_array;
    game.pause_copy_element = &fake_pause_copy_element;
    game.pause_insert_after = &fake_pause_insert_after;
    game.pause_attach = &fake_pause_attach;
    game.pause_send = &fake_pause_send;
    game.pause_route = &fake_pause_route;
    game.pause_find_attribute = &fake_pause_find_attribute;
    game.settings_section_count = &fake_settings_count;
    game.settings_row_maker = &fake_settings_row_maker;
    game.settings_growth = &fake_settings_growth;
    game.settings_section_find = &fake_settings_section_find;
    game.settings_value_change = &fake_settings_value_change;
    game.settings_row_refresh = &fake_settings_row_refresh;
    game.settings_row_labels = &fake_settings_row_labels;
    game.phone_lock_object = &g_fake.lock_object;
    game.phone_lock = &fake_phone_lock;
    game.phone_unlock = &fake_phone_unlock;
    game.phone_notify_field = &fake_phone_notify_field;
    game.phone_notify_cleared = nullptr;
    game.phone_notify_appended = &fake_phone_notify_appended;
    game.phone_notify_removed = &fake_phone_notify_removed;
    game.phone_new = &fake_phone_new;
    game.phone_array_store = &fake_phone_array_store;
    game.phone_new_array = &fake_phone_new_array;
    return game;
}

void reset_fake()
{
    g_fake = Fake{};
    g_ps = PauseSettingsFake{};
}

// --- Fake prompt-manager script commands -----------------------------------

struct PromptCalls {
    int begin = 0;
    int set_type = 0;
    int control = 0;
    int standard = 0;
    int end = 0;
    int pressed_asks = 0;
    int deletes = 0;
};

PromptCalls g_prompts;
int32_t g_last_type = 0;
uint32_t g_last_action = 0u;

vise_status_t fake_prompt_begin(void*, NativeCallContext& ctx) noexcept
{
    ++g_prompts.begin;
    int32_t handle = 42;
    if (g_fake.own_prompt_handles) {
        handle = 1000 + g_prompts.begin;
        g_fake.live_prompts.push_back(handle);
    }
    ctx.set_return_i32(handle);
    return VISE_OK;
}

vise_status_t fake_prompt_set_type(void*, NativeCallContext& ctx) noexcept
{
    ++g_prompts.set_type;
    g_last_type = ctx.arg_i32(1);
    return VISE_OK;
}

vise_status_t fake_prompt_control(void*, NativeCallContext& ctx) noexcept
{
    ++g_prompts.control;
    g_last_action = static_cast<uint32_t>(ctx.arg_u64(1));
    return VISE_OK;
}

vise_status_t fake_prompt_standard(void*, NativeCallContext&) noexcept
{
    ++g_prompts.standard;
    return VISE_OK;
}

vise_status_t fake_prompt_end(void*, NativeCallContext&) noexcept
{
    ++g_prompts.end;
    return VISE_OK;
}

vise_status_t fake_prompt_pressed(void*, NativeCallContext& ctx) noexcept
{
    ++g_prompts.pressed_asks;
    if (g_fake.own_prompt_handles)
        g_fake.asked_prompts.push_back(ctx.arg_i32(0));
    const bool pressed = !g_fake.own_prompt_handles || fake_prompt_live(ctx.arg_i32(0));
    ctx.set_return_i32(pressed ? 1 : 0);
    return VISE_OK;
}

vise_status_t fake_prompt_delete(void*, NativeCallContext& ctx) noexcept
{
    ++g_prompts.deletes;
    if (g_fake.own_prompt_handles) {
        const int32_t handle = ctx.arg_i32(0);
        auto& live = g_fake.live_prompts;
        live.erase(std::remove(live.begin(), live.end(), handle), live.end());
        g_fake.deleted_prompts.push_back(handle);
    }
    return VISE_OK;
}

struct ClearCalls {
    int count = 0;
    int32_t type = 0;
    int32_t id = 0;
};
ClearCalls g_clears;

vise_status_t fake_clear_message(void*, NativeCallContext& ctx) noexcept
{
    ++g_clears.count;
    g_clears.type = ctx.arg_i32(0);
    g_clears.id = ctx.arg_i32(1);
    return VISE_OK;
}

bool register_fake_prompt_natives(NativeRegistry& registry)
{
    g_prompts = {};
    g_clears = {};
    return registry.register_native(gameui_prompt_register_begin_hash, &fake_prompt_begin) ==
               VISE_OK &&
           registry.register_native(gameui_prompt_set_type_hash, &fake_prompt_set_type) ==
               VISE_OK &&
           registry.register_native(gameui_prompt_set_control_action_hash,
                                    &fake_prompt_control) == VISE_OK &&
           registry.register_native(gameui_prompt_set_standard_mode_hash,
                                    &fake_prompt_standard) == VISE_OK &&
           registry.register_native(gameui_prompt_end_registration_hash, &fake_prompt_end) ==
               VISE_OK &&
           registry.register_native(gameui_prompt_is_just_pressed_hash,
                                    &fake_prompt_pressed) == VISE_OK &&
           registry.register_native(gameui_prompt_delete_hash, &fake_prompt_delete) == VISE_OK &&
           registry.register_native(gameui_clear_message_request_hash, &fake_clear_message) ==
               VISE_OK;
}

// --- Tests -----------------------------------------------------------------

bool test_tip_notice()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);
    CHECK(api && api->size == sizeof(vise_gameui_api_v1));
    CHECK(api->version == VISE_GAMEUI_API_VERSION);
    CHECK(api->available == 1u);

    uint32_t id = 0u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "Title", "A tip", 0u, 0.0f, nullptr, 0u,
                           &id) == VISE_OK);
    CHECK(id == 77u);
    CHECK(g_fake.posted.type == 4u);
    CHECK(g_fake.posted.size == 0x68u);
    CHECK(record_value<uint32_t>(0x48u) == 4u);
    CHECK(record_value<uint32_t>(0x34u) == 0xEDE11BCFu);
    CHECK(std::fabs(record_value<float>(0x4Cu) - 7.5f) < 0.001f);
    CHECK(record_string(0x60u) == "A tip");
    CHECK(g_fake.lock_depth == 0);
    return true;
}

bool test_card_notice()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);

    uint32_t id = 0u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_CARD, "Card title", "Card line",
                           0x1122334455667788ull, 3.0f, nullptr, 0u, &id) == VISE_OK);
    CHECK(id == 77u);
    CHECK(g_fake.posted.type == 12u);
    CHECK(g_fake.posted.size == 0xC8u);
    CHECK(record_value<uint32_t>(0x34u) == 0x33104E7Cu);
    CHECK(std::fabs(record_value<float>(0x4Cu) - 3.0f) < 0.001f);
    CHECK(record_value<uint64_t>(0x58u) == 0x1122334455667788ull);
    CHECK(record_string(0x98u) == "Card title");
    CHECK(record_string(0xA8u) == "Card line");
    return true;
}

bool test_banner_and_big()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);

    uint32_t id = 0u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_BANNER, "Banner", "", 0u, 0.0f, nullptr, 0u,
                           &id) == VISE_OK);
    CHECK(g_fake.posted.type == 0u);
    CHECK(g_fake.posted.size == 0xD8u);
    CHECK(record_string(0xD0u) == "Banner");

    reset_fake();
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_BIG, "Headline", "Details", 0u,
                           0.0f, nullptr, 0u, &id) == VISE_OK);
    CHECK(g_fake.posted.type == 1u);
    CHECK(g_fake.posted.size == 0x70u);
    CHECK(record_string(0x60u) == "Headline");
    CHECK(record_string(0x58u) == "Details");
    return true;
}

bool test_choice_and_stubs()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);
    uint32_t id = 1u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_CHOICE, "Choice", "Body", 0u, 0.0f,
                           nullptr, 0u, &id) == VISE_OK);
    CHECK(id == 77u);
    CHECK(g_fake.posted.type == 7u);
    CHECK(g_fake.posted.size == 0xF8u);
    CHECK(record_value<uint32_t>(0x34u) == 0xF77A5ECEu);
    CHECK(record_string(0x60u) == "Choice");
    CHECK(record_string(0x70u) == "Body");

    // Type 2 is refused by the title's filter; raw types 5/9/10/13 have no maker.
    CHECK(api->hud_show(api->ctx, 2, "No", "No", 0u, 0.0f, nullptr, 0u, &id) ==
          VISE_ERR_NOT_SUPPORTED);
    CHECK(api->hud_show(api->ctx, 5, "No", "No", 0u, 0.0f, nullptr, 0u, &id) ==
          VISE_ERR_NOT_SUPPORTED);

    // No prompt natives here, so a group has nothing to show.
    CHECK(api->group_show(api->ctx, "Heading", nullptr, 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->group_close(api->ctx, id) == VISE_ERR_NOT_FOUND);
    const char* page_button[] = {"OK"};
    uint64_t page_handle = 0u;
    CHECK(api->page_show(api->ctx, "head", "body", page_button, 1u, 0u, 0u,
                         &page_handle) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->page_close(api->ctx, 1u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_app_add(api->ctx, "app", "label", 0u, &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_app_remove(api->ctx, 1u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_reminder_add(api->ctx, "r", "b", &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_message_send(api->ctx, "t", "b", &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_feed_post(api->ctx, "t", "b", 0u, &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_wallpaper_set(api->ctx, 1u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_picture_set(api->ctx, 1u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->pause_row_add(api->ctx, "row", &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->pause_row_remove(api->ctx, 77u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->settings_section_add(api->ctx, "sec", &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->settings_section_remove(api->ctx, 77u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->settings_row_add(api->ctx, 1u, "row", &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->settings_row_remove(api->ctx, 77u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->radio_station_add(api->ctx, "station", 1u, &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->radio_station_remove(api->ctx, 1u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->radio_tile_set(api->ctx, 1u, 1u) == VISE_ERR_NOT_SUPPORTED);
    return true;
}

bool test_thread_gate()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);
    uint32_t id = 0u;
    g_fake.thread_ok = false;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "T", "B", 0u, 0.0f, nullptr, 0u, &id) ==
          VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.posted.manager == nullptr);
    return true;
}

bool test_prompt()
{
    reset_fake();
    NativeRegistry registry;
    CHECK(register_fake_prompt_natives(registry));
    GameUiRuntime runtime{}; configure_runtime(runtime, &registry);
    const auto* api = make_game_ui_api(runtime);

    uint32_t id = 0u;
    CHECK(api->prompt_show(api->ctx, "Search the crate", &id) == VISE_OK);
    CHECK(id == 42u);
    CHECK(g_prompts.begin == 1);
    CHECK(g_prompts.set_type == 2);
    CHECK(g_prompts.control == 1);
    CHECK(g_last_action == gameui_prompt_control_action);
    CHECK(g_prompts.standard == 1);
    CHECK(g_prompts.end == 1);
    CHECK(g_fake.prompt_handle == 42);
    CHECK(g_fake.prompt_text == "Search the crate");

    int32_t pressed = 0;
    CHECK(api->prompt_pressed(api->ctx, id, &pressed) == VISE_OK);
    CHECK(pressed == 1);
    CHECK(g_prompts.pressed_asks == 1);

    CHECK(api->prompt_hide(api->ctx, id) == VISE_OK);
    CHECK(g_prompts.deletes == 1);
    CHECK(api->prompt_pressed(api->ctx, id, &pressed) == VISE_ERR_NOT_FOUND);
    return true;
}

bool test_prompt_without_natives()
{
    reset_fake();
    g_prompts = {};
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    runtime.prompt_ready = false;
    const auto* api = make_game_ui_api(runtime);
    uint32_t id = 0u;
    CHECK(api->prompt_show(api->ctx, "No natives", &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(g_prompts.begin == 0);
    return true;
}

bool test_notice_refusal_frees()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);
    g_fake.fault_in_post = true; // post returns 0, as a refused message does
    uint32_t id = 0u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TOAST, "", "Toast", 0u, 0.0f, nullptr, 0u, &id) ==
          VISE_ERR_INTERNAL);
    CHECK(g_fake.lock_depth == 0);
    return true;
}

bool test_raw_types()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);
    uint32_t id = 0u;

    CHECK(api->hud_show(api->ctx, 3, "Bar", "Green", 0u, 0.0f, nullptr, 0u, &id) == VISE_OK);
    CHECK(g_fake.posted.type == 3u);
    CHECK(g_fake.posted.size == 0x80u);
    CHECK(record_string(0x60u) == "Green");

    reset_fake();
    CHECK(api->hud_show(api->ctx, 6, "", "Pink line", 0u, 0.0f, nullptr, 0u, &id) == VISE_OK);
    CHECK(g_fake.posted.type == 6u);
    CHECK(g_fake.posted.size == 0x70u);
    CHECK(record_string(0x60u) == "Pink line");

    reset_fake();
    CHECK(api->hud_show(api->ctx, 8, "First", "Second", 0u, 0.0f, nullptr, 0u, &id) ==
          VISE_OK);
    CHECK(g_fake.posted.type == 8u);
    CHECK(g_fake.posted.size == 0x88u);
    CHECK(record_string(0x58u) == "First");
    CHECK(record_string(0x60u) == "Second");
    return true;
}

bool test_choice_answers()
{
    reset_fake();
    NativeRegistry registry;
    CHECK(register_fake_prompt_natives(registry));
    GameUiRuntime runtime{}; configure_runtime(runtime, &registry);
    const auto* api = make_game_ui_api(runtime);

    const char* answers[] = {"Yes", "No"};
    uint32_t id = 0u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_CHOICE, "Continue?", "Pick one", 0u,
                           0.0f, answers, 2u, &id) == VISE_OK);
    CHECK(id == 77u);
    CHECK(g_prompts.begin == 2);
    CHECK(g_fake.prompt_text == "No");

    int32_t answer = 0;
    CHECK(api->hud_poll(api->ctx, id, &answer) == VISE_OK);
    CHECK(answer == 1);
    CHECK(g_prompts.deletes == 2);
    CHECK(api->hud_poll(api->ctx, id, &answer) == VISE_OK);
    CHECK(answer == 0);
    return true;
}

// The title ends most notices by itself and never says so, so a script that
// posts many of them fills the tracking table. Later notices must still be
// cancellable and a later choice must still have its answers read; a choice
// that still waits for its answer must never be the one that gives way.
bool test_notice_table_reuses_oldest()
{
    reset_fake();
    NativeRegistry registry;
    CHECK(register_fake_prompt_natives(registry));
    GameUiRuntime runtime{}; configure_runtime(runtime, &registry);
    const auto* api = make_game_ui_api(runtime);

    // Forty tips, none cancelled: eight more than the table holds.
    uint32_t id = 0u;
    for (uint32_t i = 0u; i < 40u; ++i) {
        g_fake.next_id = 100u + i;
        CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "", "A tip", 0u, 0.0f, nullptr,
                               0u, &id) == VISE_OK);
        CHECK(id == 100u + i);
    }
    // The newest is taken down through the title's clear request...
    CHECK(api->notice_cancel(api->ctx, 139u) == VISE_OK);
    CHECK(g_clears.count == 1 && g_clears.type == 4 && g_clears.id == 139);
    // ...and so is the oldest one still tracked; the eight before it gave way.
    CHECK(api->notice_cancel(api->ctx, 108u) == VISE_OK);
    CHECK(g_clears.count == 2 && g_clears.id == 108);
    CHECK(api->notice_cancel(api->ctx, 107u) == VISE_ERR_NOT_FOUND);
    CHECK(api->notice_cancel(api->ctx, 100u) == VISE_ERR_NOT_FOUND);
    CHECK(g_clears.count == 2);

    // A choice posted into a full table keeps its answer prompts and has them read.
    for (uint32_t i = 0u; i < 2u; ++i) {
        g_fake.next_id = 140u + i;
        CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "", "A tip", 0u, 0.0f, nullptr,
                               0u, &id) == VISE_OK);
    }
    const char* answers[] = {"Yes", "No"};
    g_fake.next_id = 200u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_CHOICE, "Continue?", "Pick one", 0u,
                           0.0f, answers, 2u, &id) == VISE_OK);
    CHECK(id == 200u);
    CHECK(g_prompts.deletes == 0);

    // Forty more tips: plain notices give way, the choice never does.
    for (uint32_t i = 0u; i < 40u; ++i) {
        g_fake.next_id = 300u + i;
        CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "", "A tip", 0u, 0.0f, nullptr,
                               0u, &id) == VISE_OK);
    }
    CHECK(g_prompts.deletes == 0);
    int32_t answer = 0;
    CHECK(api->hud_poll(api->ctx, 200u, &answer) == VISE_OK);
    CHECK(answer == 1);
    CHECK(g_prompts.deletes == 2);

    // A table of nothing but choices that still wait for an answer: none of
    // them gives way, so none loses its answer prompts to a later notice.
    reset_fake();
    NativeRegistry choices_registry;
    CHECK(register_fake_prompt_natives(choices_registry));
    // Every prompt has its own handle here (1001, 1002, ... in the order made),
    // so the checks see whose prompts are deleted and whose still answer.
    g_fake.own_prompt_handles = true;
    GameUiRuntime choices{}; configure_runtime(choices, &choices_registry);
    const auto* choices_api = make_game_ui_api(choices);
    for (uint32_t i = 0u; i < 32u; ++i) {
        g_fake.next_id = 500u + i;
        CHECK(choices_api->notice_show(choices_api->ctx, VISE_GAMEUI_NOTICE_CHOICE, "Continue?",
                                       "Pick one", 0u, 0.0f, answers, 2u, &id) == VISE_OK);
    }
    CHECK(g_prompts.deletes == 0);
    CHECK(g_fake.live_prompts.size() == 64u);
    // A tip posted now is shown but not remembered, and no prompt is deleted for it.
    g_fake.next_id = 600u;
    CHECK(choices_api->notice_show(choices_api->ctx, VISE_GAMEUI_NOTICE_TIP, "", "A tip", 0u, 0.0f,
                                   nullptr, 0u, &id) == VISE_OK);
    CHECK(id == 600u);
    CHECK(g_prompts.deletes == 0);
    CHECK(choices_api->notice_cancel(choices_api->ctx, 600u) == VISE_ERR_NOT_FOUND);
    // A 33rd choice is shown without answers: its own two prompts are deleted.
    g_fake.next_id = 601u;
    CHECK(choices_api->notice_show(choices_api->ctx, VISE_GAMEUI_NOTICE_CHOICE, "Continue?",
                                   "Pick one", 0u, 0.0f, answers, 2u, &id) == VISE_OK);
    CHECK(g_prompts.deletes == 2);
    CHECK(g_fake.deleted_prompts == std::vector<int32_t>({1065, 1066}));
    CHECK(g_fake.live_prompts.size() == 64u);
    CHECK(choices_api->hud_poll(choices_api->ctx, 601u, &answer) == VISE_ERR_NOT_FOUND);
    // The oldest choice still has its answer read, from its own prompts only;
    // once answered it holds no prompts, so the next notice takes its place.
    g_fake.asked_prompts.clear();
    CHECK(choices_api->hud_poll(choices_api->ctx, 500u, &answer) == VISE_OK);
    CHECK(answer == 1);
    CHECK(!g_fake.asked_prompts.empty());
    for (const int32_t asked : g_fake.asked_prompts)
        CHECK(asked == 1001 || asked == 1002);
    CHECK(g_prompts.deletes == 4);
    CHECK(g_fake.deleted_prompts == std::vector<int32_t>({1065, 1066, 1001, 1002}));
    g_fake.next_id = 602u;
    CHECK(choices_api->notice_show(choices_api->ctx, VISE_GAMEUI_NOTICE_TIP, "", "A tip", 0u, 0.0f,
                                   nullptr, 0u, &id) == VISE_OK);
    CHECK(g_prompts.deletes == 4);
    CHECK(choices_api->hud_poll(choices_api->ctx, 500u, &answer) == VISE_ERR_NOT_FOUND);
    g_fake.asked_prompts.clear();
    CHECK(choices_api->hud_poll(choices_api->ctx, 501u, &answer) == VISE_OK);
    CHECK(answer == 1);
    CHECK(!g_fake.asked_prompts.empty());
    for (const int32_t asked : g_fake.asked_prompts)
        CHECK(asked == 1003 || asked == 1004);
    CHECK(g_fake.deleted_prompts == std::vector<int32_t>({1065, 1066, 1001, 1002, 1003, 1004}));
    g_clears = {};
    CHECK(choices_api->notice_cancel(choices_api->ctx, 602u) == VISE_OK);
    CHECK(g_clears.count == 1 && g_clears.type == 4 && g_clears.id == 602);
    return true;
}

bool test_group_prompts()
{
    reset_fake();
    NativeRegistry registry;
    CHECK(register_fake_prompt_natives(registry));
    GameUiRuntime runtime{}; configure_runtime(runtime, &registry);
    const auto* api = make_game_ui_api(runtime);

    const char* choices[] = {"Say hello", "Pop the hood"};
    uint32_t id = 0u;
    CHECK(api->group_show(api->ctx, "Larp", choices, 2u, &id) == VISE_OK);
    CHECK(id >= 0x40000001u);
    CHECK(g_prompts.begin == 2);
    CHECK(g_fake.prompt_text == "Larp Pop the hood");

    int32_t choice = 0;
    CHECK(api->group_poll(api->ctx, id, &choice) == VISE_OK);
    CHECK(choice == 1);
    CHECK(api->group_poll(api->ctx, id, &choice) == VISE_ERR_NOT_FOUND);
    return true;
}

bool test_picture_gate()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);
    const auto cwd_u8 = std::filesystem::current_path().u8string();
    runtime.scripts_dir.assign(cwd_u8.begin(), cwd_u8.end());

    const auto image = std::filesystem::current_path() / "vise_game_ui_test.png";
    {
        std::ofstream out(image, std::ios::binary);
        out << "not a real png, only the gate is tested";
    }

    uint64_t key = 1u;
    CHECK(api->picture_load(api->ctx, "vise_game_ui_test.png", "test", &key) ==
          VISE_ERR_NOT_SUPPORTED);
    CHECK(key == 0u);
    CHECK(api->picture_load(api->ctx, "../outside.png", "test", &key) == VISE_ERR_INVALID_ARG);
    CHECK(api->picture_load(api->ctx, "vise_game_ui_test.txt", "test", &key) ==
          VISE_ERR_INVALID_ARG);

    std::error_code ec;
    std::filesystem::remove(image, ec);
    return true;
}

bool test_picture_key()
{
    CHECK(game_ui_picture_key("loading_screen_01") == 0x4139DEC467B6636Bull);
    CHECK(game_ui_picture_key("larp_test") == 0x816FDEA548FC0DDBull);
    CHECK(game_ui_picture_key("app_icon_settings") == 0x6FC7906F07CE87BAull);
    CHECK(game_ui_picture_key("Phone_Home_Background_01") == 0xC58E8A5D46542B25ull);
    return true;
}

#ifdef _WIN32
bool test_picture_insertion()
{
    reset_fake();
    const unsigned char png[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48,
        0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06, 0x00, 0x00,
        0x00, 0x72, 0xB6, 0x0D, 0x24, 0x00, 0x00, 0x00, 0x12, 0x49, 0x44, 0x41, 0x54, 0x78,
        0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0, 0x1F, 0x0C, 0x81, 0x34, 0x18, 0x00, 0x00, 0x49,
        0xC8, 0x09, 0xF7, 0xF9, 0xAB, 0xB6, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
        0x44, 0xAE, 0x42, 0x60, 0x82};
    const auto image = std::filesystem::current_path() / "vise_game_ui_quadrants.png";
    {
        std::ofstream out(image, std::ios::binary);
        out.write(reinterpret_cast<const char*>(png), sizeof(png));
    }

    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    runtime.picture_ready = true;
    runtime.image_base = 0x140000000ull;
    const uint64_t vtable = runtime.image_base + 0x61CF7C0ull;
    std::memcpy(g_fake.store.data(), &vtable, sizeof(vtable));
    const auto cwd_u8 = std::filesystem::current_path().u8string();
    runtime.scripts_dir.assign(cwd_u8.begin(), cwd_u8.end());

    const auto* api = make_game_ui_api(runtime);
    uint64_t key = 0u;
    CHECK(api->picture_load(api->ctx, "vise_game_ui_quadrants.png", "vise_test_quadrants",
                            &key) == VISE_OK);
    CHECK(key == game_ui_picture_key("vise_test_quadrants"));
    CHECK(g_fake.create_calls == 1);
    CHECK(g_fake.register_calls == 1);

    uint64_t again = 0u;
    CHECK(api->picture_load(api->ctx, "vise_game_ui_quadrants.png", "vise_test_quadrants",
                            &again) == VISE_OK);
    CHECK(again == key);
    CHECK(g_fake.create_calls == 1); // cached by path + key

    uint32_t id = 0u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_CARD, "Quadrants", "RGBA", key, 5.0f,
                           nullptr, 0u, &id) == VISE_OK);
    CHECK(record_value<uint64_t>(0x58u) == 0u);
    CHECK(record_value<uint64_t>(0x60u) == key);
    CHECK(record_value<uint32_t>(0x68u) == joaat("vise_test_quadrants"));

    const uint64_t asset_key = 0x1234567890ABCDEFull;
    CHECK(api->picture_bind(api->ctx, asset_key, key) == VISE_OK);
    game_ui_set_override_ready(runtime, true);
    uint64_t reference[2] = {0u, asset_key};
    CHECK(game_ui_picture_ready(reference) == 4);
    uint16_t size[2] = {0u, 0u};
    CHECK(game_ui_picture_size(size, asset_key));
    CHECK(size[0] == 2u && size[1] == 2u);
    game_ui_set_override_ready(runtime, false);

    CHECK(api->picture_release(api->ctx, key) == VISE_OK);
    CHECK(g_fake.remove_calls == 1);
    CHECK(g_fake.dict_dtor_calls == 1);
    CHECK(api->picture_release(api->ctx, key) == VISE_ERR_NOT_FOUND);

    g_fake.key_exists = true;
    uint64_t collision = 0u;
    CHECK(api->picture_load(api->ctx, "vise_game_ui_quadrants.png", "vise_test_other",
                            &collision) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.create_calls == 1);

    std::error_code ec;
    std::filesystem::remove(image, ec);
    return true;
}
#endif

#ifdef _WIN32
// The game's archives as the atlas build sees them: a name, one entry, its bytes.
struct FakeArchive {
    std::string name;
    std::string entry;
    std::vector<uint8_t> bytes;
    int opens = 0;
    std::size_t at = 0;
    bool ready = true;  // false: the game has not finished opening it
    bool listed = true; // in the game's archive table (still open)
    bool named = true;  // false: the game can't find its file by name, only by place
    int tries = 0;      // opens asked for, found or not
};

struct FakeArchives {
    std::vector<FakeArchive> list;
    int walks = 0;
    std::vector<std::string> logs;
} g_archives;

bool fake_archive_at(void*, uint32_t index, void** out)
{
    if (index == 0u)
        ++g_archives.walks;
    if (index >= g_archives.list.size())
        return false;
    *out = &g_archives.list[index];
    return true;
}

const char* fake_archive_name(void*, void* archive)
{
    return static_cast<FakeArchive*>(archive)->name.c_str();
}

int64_t fake_archive_open(void*, void* archive, const char* entry)
{
    auto& file = *static_cast<FakeArchive*>(archive);
    ++file.tries;
    if (!file.ready || !file.named || file.entry != entry)
        return -1;
    ++file.opens;
    file.at = 0;
    return 7;
}

int64_t fake_archive_size(void*, void* archive, int64_t)
{
    return static_cast<int64_t>(static_cast<FakeArchive*>(archive)->bytes.size());
}

int32_t fake_archive_read(void*, void* archive, int64_t, void* buffer, int32_t count)
{
    auto& file = *static_cast<FakeArchive*>(archive);
    const std::size_t n = std::min<std::size_t>(static_cast<std::size_t>(count), file.bytes.size() - file.at);
    std::memcpy(buffer, file.bytes.data() + file.at, n);
    file.at += n;
    return static_cast<int32_t>(n);
}

bool fake_archive_close(void*, void*, int64_t)
{
    return true;
}

bool fake_archive_listed(void*, void* archive)
{
    return static_cast<FakeArchive*>(archive)->listed;
}

int64_t fake_archive_count(void*, void*)
{
    return 1;
}

int64_t fake_archive_open_index(void*, void* archive, uint32_t index)
{
    auto& file = *static_cast<FakeArchive*>(archive);
    if (!file.ready || index != 0u)
        return -1;
    ++file.opens;
    file.at = 0;
    return 7;
}

void capture_log(void*, const char* text) noexcept
{
    g_archives.logs.emplace_back(text);
}

void setup_atlas_runtime(GameUiRuntime& runtime, bool with_fontlib)
{
    configure_runtime(runtime, nullptr);
    runtime.log = &capture_log;
    runtime.picture_ready = true;
    runtime.image_base = 0x140000000ull;
    const uint64_t vtable = runtime.image_base + 0x61CF7C0ull;
    std::memcpy(g_fake.store.data(), &vtable, sizeof(vtable));
    g_archives = {};
    g_archives.list.push_back({"common.rpf", "other.gfx", {1u, 2u}});
    if (with_fontlib) {
        g_archives.list.push_back({"data.rpf/data/ui/scaleform/scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx",
                                   gfx_test::font_file({"gta_art_deco_regular", "gta_art_deco_bold",
                                                        "gta_art_deco_condensed_bold",
                                                        "gta_art_deco_condensed_heavy"})});
    }
    g_archives.list.push_back({"data.rpf/data/ui/scaleform/scaleform_platform_xbsx.rpf", "input_icons.gfx",
                               gfx_test::icon_file({{"platform_xbsx.input_icons.Main_Button_30", false}})});
    runtime.archives.archive_at = &fake_archive_at;
    runtime.archives.archive_name = &fake_archive_name;
    runtime.archives.open = &fake_archive_open;
    runtime.archives.size = &fake_archive_size;
    runtime.archives.read = &fake_archive_read;
    runtime.archives.close = &fake_archive_close;
    runtime.archives.listed = &fake_archive_listed;
    runtime.archives.file_count = &fake_archive_count;
    runtime.archives.open_index = &fake_archive_open_index;
    runtime.archives_ready = true;
    runtime.atlas_draw_inline = true;
}

std::size_t logs_starting(const char* prefix)
{
    return static_cast<std::size_t>(std::count_if(g_archives.logs.begin(), g_archives.logs.end(),
        [prefix](const std::string& line) { return line.rfind(prefix, 0) == 0; }));
}

bool test_atlas_one_build_per_session()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, true);
    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas == nullptr && why != nullptr && std::string_view(why) == "building");
    CHECK(g_fake.create_calls == 0);

    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas != nullptr && why == nullptr);
    CHECK(atlas->key == game_ui_picture_key("vise_ui_kit_game_atlas"));
    CHECK(atlas->texture_hash == joaat("vise_ui_kit_game_atlas"));
    CHECK(atlas->width == 2048u && atlas->height == 256u);
    CHECK(atlas->font_count == 8u);
    CHECK(std::string_view(atlas->fonts[0].face) == "plain" && atlas->fonts[0].size == 30u);
    CHECK(std::string_view(atlas->fonts[7].face) == "heavy" && atlas->fonts[7].size == 60u);
    CHECK(atlas->fonts[0].glyph_count == 1u && atlas->fonts[0].glyphs[0].code == 72u);
    CHECK(atlas->fonts[0].pad == 2);
    CHECK(atlas->shape_count == 15u && std::string_view(atlas->shapes[0].name) == "white");
    CHECK(atlas->icon_count == 5u);
    bool has_btn_a = false;
    for (uint32_t i = 0; i < atlas->icon_count; ++i) {
        if (std::string_view(atlas->icons[i].name) == "btn_a")
            has_btn_a = atlas->icons[i].w == 13u && atlas->icons[i].h == 13u;
    }
    CHECK(has_btn_a);
    CHECK(g_fake.create_calls == 1 && g_fake.register_calls == 1);
    CHECK(logs_starting("game ui atlas: built") == 1u);

    const vise_gameui_atlas* again = nullptr;
    CHECK(api->game_atlas(api->ctx, &again, &why) == VISE_OK);
    CHECK(again == atlas && why == nullptr);
    CHECK(g_fake.create_calls == 1);
    CHECK(g_archives.list[1].opens == 1 && g_archives.list[2].opens == 1);
    CHECK(logs_starting("game ui atlas: built") == 1u);

    // The kit's atlas is not a script's to release.
    CHECK(api->picture_release(api->ctx, atlas->key) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.remove_calls == 0);
    game_ui_shutdown(runtime);
    return true;
}

// The game can refuse a picture (it has no memory for a texture that size):
// the log says which step it refused, and for what size.
bool test_atlas_says_what_the_game_refused()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, true);
    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    g_fake.refuse_texture = true;
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas == nullptr && why != nullptr && std::string_view(why) == "building");
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_ERR_INTERNAL);
    CHECK(atlas == nullptr && why != nullptr);
    CHECK(g_fake.create_calls == 1 && g_fake.register_calls == 0);
    CHECK(logs_starting("game ui picture: the game made no texture for 'vise_ui_kit_game_atlas' "
                        "(2048x256)") == 1u);
    CHECK(logs_starting("game ui atlas: not built") == 1u);
    game_ui_shutdown(runtime);
    return true;
}

// A full picture table or a store not ready yet are waited out: the drawn
// atlas is kept and added on a later call.
bool test_atlas_waits_for_room_and_the_store()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, true);
    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    for (std::size_t i = 0; i < runtime.pictures.size(); ++i)
        runtime.pictures[i].key = 0x1000u + i;
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK); // drawn
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_ERR_UNAVAILABLE);
    CHECK(atlas == nullptr && why != nullptr &&
          std::string_view(why) == "no free picture slot for the atlas yet");
    CHECK(g_fake.create_calls == 0);
    runtime.pictures[3].key = 0u; // a script released one

    // The store without its final vtable yet: wait for it too.
    const uint64_t vtable = runtime.image_base + 0x61CF7C0ull;
    const uint64_t early = vtable + 8u;
    std::memcpy(g_fake.store.data(), &early, sizeof(early));
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_ERR_UNAVAILABLE);
    CHECK(why != nullptr && std::string_view(why) == "the game's picture store is not ready yet");
    std::memcpy(g_fake.store.data(), &vtable, sizeof(vtable));

    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas != nullptr && why == nullptr);
    CHECK(g_fake.create_calls == 1 && g_fake.register_calls == 1);
    CHECK(logs_starting("game ui atlas: not built") == 0u);
    CHECK(runtime.game_atlas.atlas.rgba.capacity() == 0u);
    game_ui_shutdown(runtime);
    return true;
}

// After a restart in the same process the game's store still holds the atlas
// VISE added before: it is taken as it is.
bool test_atlas_takes_its_picture_back_after_a_restart()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, true);
    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    g_fake.key_exists = true;
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas != nullptr && why == nullptr);
    CHECK(atlas->key == game_ui_picture_key("vise_ui_kit_game_atlas"));
    CHECK(g_fake.create_calls == 0 && g_fake.register_calls == 0);
    bool tracked = false;
    for (const auto& entry : runtime.pictures)
        tracked = tracked || (entry.key == atlas->key && entry.internal);
    CHECK(tracked);
    CHECK(api->picture_release(api->ctx, atlas->key) == VISE_ERR_INVALID_ARG);
    g_fake.key_exists = false;
    game_ui_shutdown(runtime);
    return true;
}

bool test_atlas_failure_is_sticky()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, false);
    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    // Off the game thread nothing is read and nothing is decided.
    g_fake.thread_ok = false;
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_ERR_UNAVAILABLE);
    CHECK(g_archives.walks == 0);
    g_fake.thread_ok = true;

    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_ERR_NOT_FOUND);
    CHECK(atlas == nullptr && why != nullptr);
    CHECK(std::string_view(why).find("scaleform_fontlib.rpf") != std::string_view::npos);
    const std::string first = why;
    const int walks = g_archives.walks;
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_ERR_NOT_FOUND);
    CHECK(atlas == nullptr && why != nullptr && first == why);
    CHECK(g_archives.walks == walks);
    CHECK(g_fake.create_calls == 0);
    // one line says it was not built, one what the game has open
    CHECK(logs_starting("game ui atlas: not built") == 1u);
    CHECK(logs_starting("game ui atlas: archives: ") == 1u);

    // A missing archive is asked for again after a while (the game may open it
    // later): the next walk finds it and the atlas is built.
    runtime.game_atlas.failed_at -= std::chrono::seconds(11);
    g_archives.list.insert(g_archives.list.begin() + 1,
        FakeArchive{"data.rpf/data/ui/scaleform/scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx",
                    gfx_test::font_file({"gta_art_deco_regular", "gta_art_deco_bold",
                                         "gta_art_deco_condensed_bold", "gta_art_deco_condensed_heavy"})});
    // (OK without an atlas while it is being drawn)
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(g_archives.walks > walks);
    for (int i = 0; i < 3 && atlas == nullptr; ++i)
        CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas != nullptr);
    CHECK(logs_starting("game ui atlas: the game's archive was open on try 2") == 1u);
    CHECK(logs_starting("game ui atlas: not built") == 1u);
    CHECK(logs_starting("game ui atlas: archives: ") == 1u);

    // Without the game's picture store there is nothing to build into.
    GameUiRuntime bare{};
    setup_atlas_runtime(bare, true);
    bare.picture_ready = false;
    const auto* bare_api = make_game_ui_api(bare);
    CHECK(bare_api->game_atlas(bare_api->ctx, &atlas, &why) == VISE_ERR_NOT_SUPPORTED);
    CHECK(why != nullptr && g_archives.walks == 0);
    // other failures are not asked again
    bare.game_atlas.failed_at -= std::chrono::seconds(11);
    CHECK(bare_api->game_atlas(bare_api->ctx, &atlas, &why) == VISE_ERR_NOT_SUPPORTED);
    CHECK(g_archives.walks == 0);
    return true;
}

// The game opens its font archive only at start-up and closes it again: VISE
// reads the font file the moment the game opens it, and builds from that copy.
bool test_atlas_uses_the_font_read_at_start_up()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, false);
    // the button archive is closed later too: none open when the atlas asks
    g_archives.list.pop_back();
    FakeArchive general{"scaleform_general.rpf", "other.gfx", {1u}};
    FakeArchive fontlib{"scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx",
                        gfx_test::font_file({"gta_art_deco_regular", "gta_art_deco_bold",
                                             "gta_art_deco_condensed_bold", "gta_art_deco_condensed_heavy"})};
    FakeArchive icons{"scaleform_platform_xbsx.rpf", "input_icons.gfx",
                      gfx_test::icon_file({{"platform_xbsx.input_icons.Main_Button_30", false}})};
    game_ui_archive_opened(runtime, &general);
    game_ui_archive_opened(runtime, &fontlib);
    game_ui_archive_opened(runtime, &icons);
    CHECK(fontlib.opens == 1 && icons.opens == 1);
    // a second opening of the same archive reads nothing more
    game_ui_archive_opened(runtime, &fontlib);
    game_ui_archive_opened(runtime, &icons);
    CHECK(fontlib.opens == 1 && icons.opens == 1);

    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    for (int i = 0; i < 4 && atlas == nullptr; ++i)
        CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas != nullptr && atlas->font_count == 8u);
    CHECK(logs_starting("game ui atlas: the font file was read when the game opened its archive") == 1u);
    return true;
}

// The game opens an archive before it can be read from: VISE tries again
// while the archive stays open, and the atlas then has the font.
bool test_atlas_reads_the_font_again_while_its_archive_is_open()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, false);
    g_archives.list.pop_back();
    FakeArchive fontlib{"scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx",
                        gfx_test::font_file({"gta_art_deco_regular", "gta_art_deco_bold",
                                             "gta_art_deco_condensed_bold", "gta_art_deco_condensed_heavy"})};
    FakeArchive icons{"scaleform_platform_xbsx.rpf", "input_icons.gfx",
                      gfx_test::icon_file({{"platform_xbsx.input_icons.Main_Button_30", false}})};
    fontlib.ready = false;
    icons.ready = false;
    game_ui_archive_opened(runtime, &fontlib);
    game_ui_archive_opened(runtime, &icons);
    CHECK(fontlib.opens == 0 && fontlib.tries == 1);
    // not ready yet: asked again, still kept
    CHECK(game_ui_archive_poll(runtime));
    CHECK(fontlib.tries == 2 && fontlib.opens == 0);
    fontlib.ready = true;
    icons.ready = true;
    CHECK(!game_ui_archive_poll(runtime)); // both read: nothing left to try
    CHECK(fontlib.opens == 1 && icons.opens == 1);
    CHECK(logs_starting("game ui atlas: read gfxfontlib_efigs.gfx on try 3") == 1u);
    CHECK(!game_ui_archive_poll(runtime));
    CHECK(fontlib.tries == 3);

    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    for (int i = 0; i < 4 && atlas == nullptr; ++i)
        CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas != nullptr && atlas->font_count == 8u);
    return true;
}

// The game's archives don't give their files by name to VISE: the files are
// read by their place instead, and the atlas has the game's font.
bool test_atlas_reads_the_font_by_its_place()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, false);
    g_archives.list.pop_back();
    FakeArchive fontlib{"scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx",
                        gfx_test::font_file({"gta_art_deco_regular", "gta_art_deco_bold",
                                             "gta_art_deco_condensed_bold", "gta_art_deco_condensed_heavy"})};
    FakeArchive icons{"scaleform_platform_xbsx.rpf", "input_icons.gfx",
                      gfx_test::icon_file({{"platform_xbsx.input_icons.Main_Button_30", false}})};
    fontlib.named = false;
    icons.named = false;
    game_ui_archive_opened(runtime, &fontlib);
    game_ui_archive_opened(runtime, &icons);
    {
        std::lock_guard<std::mutex> guard(runtime.opened_mutex);
        CHECK(!runtime.opened_fontlib.empty() && !runtime.opened_icons.empty());
        CHECK(runtime.opened_pending.empty());
    }
    CHECK(logs_starting("game ui atlas: read gfxfontlib_efigs.gfx by its place in scaleform_fontlib.rpf") == 1u);
    CHECK(logs_starting("game ui atlas: read input_icons.gfx by its place in scaleform_platform_xbsx.rpf") == 1u);

    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    for (int i = 0; i < 4 && atlas == nullptr; ++i)
        CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas != nullptr && atlas->font_count == 8u);
    return true;
}

// An archive still in the game's table whose files the game won't give by name
// is read by place too, not only one caught as it opened.
bool test_atlas_reads_a_listed_archive_by_its_place()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, true);
    for (auto& archive : g_archives.list)
        archive.named = false;
    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    for (int i = 0; i < 4 && atlas == nullptr; ++i)
        CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
    CHECK(atlas != nullptr && atlas->font_count == 8u);
    CHECK(logs_starting("game ui atlas: read gfxfontlib_efigs.gfx by its place in scaleform_fontlib.rpf") == 1u);
    CHECK(logs_starting("game ui atlas: read input_icons.gfx by its place in scaleform_platform_xbsx.rpf") == 1u);
    game_ui_shutdown(runtime);
    return true;
}

// An archive is only read from while the game's table holds it: one closed
// (or never listed) is let go, and the log says so.
bool test_atlas_lets_a_closed_archive_go()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, false);
    FakeArchive fontlib{"scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", {1u, 2u}};
    FakeArchive icons{"scaleform_platform_xbsx.rpf", "input_icons.gfx", {1u}};
    fontlib.ready = false;
    icons.ready = false;
    icons.listed = false;
    game_ui_archive_opened(runtime, &fontlib);
    game_ui_archive_opened(runtime, &icons);
    CHECK(fontlib.tries == 1 && icons.tries == 1);
    fontlib.listed = false;
    CHECK(!game_ui_archive_poll(runtime));
    CHECK(fontlib.tries == 1 && icons.tries == 1); // neither asked again
    {
        std::lock_guard<std::mutex> guard(runtime.opened_mutex);
        CHECK(runtime.opened_reason.find("closed before it could be read") != std::string::npos);
        CHECK(runtime.opened_first_reason.find("gfxfontlib_efigs.gfx") != std::string::npos);
    }
    return true;
}

// Archives the game opens are only remembered by name when VISE can't read
// the font from them: the log then says what the game opened.
bool test_atlas_names_start_up_archives_when_the_font_is_missing()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, false);
    FakeArchive general{"scaleform_general.rpf", "other.gfx", {1u}};
    FakeArchive maps{"maps.rpf", "other.gfx", {1u}};
    game_ui_archive_opened(runtime, &general);
    game_ui_archive_opened(runtime, &maps);
    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_ERR_NOT_FOUND);
    bool named = false;
    for (const auto& line : g_archives.logs) {
        if (line.rfind("game ui atlas: archives: ", 0) == 0)
            named = line.find("opened since VISE started: 2, with scaleform/font: scaleform_general.rpf") !=
                        std::string::npos &&
                    line.find("maps.rpf") == std::string::npos;
    }
    CHECK(named);
    return true;
}

// The game finds a file in an archive by its folder and name: the folder is
// the archive's path up to its file name, as long as the archive says it is.
bool test_archive_full_name()
{
    std::string path = "platform:/data/ui/scaleform/scaleform_fontlib.rpf";
    std::array<uint8_t, 0x80> desc{};
    std::array<uint8_t, 0x80> archive{};
    const char* text = path.c_str();
    std::memcpy(desc.data() + 0x38, &text, sizeof(text));
    const uint16_t name_at = 28u;
    std::memcpy(desc.data() + 0x0E, &name_at, sizeof(name_at));
    const uint8_t* desc_at = desc.data();
    std::memcpy(archive.data() + 8, &desc_at, sizeof(desc_at));
    uint32_t mount = 28u;
    std::memcpy(archive.data() + 0x78, &mount, sizeof(mount));
    char out[512] = {};
    CHECK(game_archive_full_name(archive.data(), "gfxfontlib_efigs.gfx", out, sizeof(out)));
    CHECK(std::string(out) == "platform:/data/ui/scaleform/gfxfontlib_efigs.gfx");
    // a name with a device is used as it is
    CHECK(!game_archive_full_name(archive.data(), "common:/x.gfx", out, sizeof(out)));
    // a folder length not set yet is no disagreement
    mount = 0u;
    std::memcpy(archive.data() + 0x78, &mount, sizeof(mount));
    CHECK(game_archive_full_name(archive.data(), "input_icons.gfx", out, sizeof(out)));
    CHECK(std::string(out) == "platform:/data/ui/scaleform/input_icons.gfx");
    // the archive and its path must agree on the folder
    mount = 27u;
    std::memcpy(archive.data() + 0x78, &mount, sizeof(mount));
    CHECK(!game_archive_full_name(archive.data(), "gfxfontlib_efigs.gfx", out, sizeof(out)));
    mount = 28u;
    std::memcpy(archive.data() + 0x78, &mount, sizeof(mount));
    // a short name kept inside the descriptor has no folder
    desc[0x47] = 0x8Du;
    CHECK(!game_archive_full_name(archive.data(), "gfxfontlib_efigs.gfx", out, sizeof(out)));
    desc[0x47] = 0u;
    // too long for the room given
    CHECK(!game_archive_full_name(archive.data(), "gfxfontlib_efigs.gfx", out, 30u));
    return true;
}

bool test_atlas_draws_on_a_worker()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_atlas_runtime(runtime, true);
    runtime.atlas_draw_inline = false;
    const auto* api = make_game_ui_api(runtime);
    const vise_gameui_atlas* atlas = nullptr;
    const char* why = nullptr;
    for (int i = 0; i < 1000 && atlas == nullptr; ++i) {
        CHECK(api->game_atlas(api->ctx, &atlas, &why) == VISE_OK);
        if (atlas == nullptr)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(atlas != nullptr && atlas->font_count == 8u);
    CHECK(g_fake.create_calls == 1);
    game_ui_shutdown(runtime);
    return true;
}
#endif

// The game's texture-set store as texture_set_request sees it.
struct FakeSets {
    std::map<uint64_t, uint32_t> known; // key -> index
    std::map<uint32_t, int32_t> loaded; // index -> 1 loaded, 0 loading, -1 failed call
    int finds = 0;
    int requests = 0;
    int releases = 0;
    bool release_skips = false;
} g_sets;

bool fake_set_find(void*, uint64_t key, uint32_t* out_index)
{
    ++g_sets.finds;
    const auto it = g_sets.known.find(key);
    if (it == g_sets.known.end())
        return false;
    *out_index = it->second;
    return true;
}

int32_t fake_set_loaded(void*, uint32_t index)
{
    return g_sets.loaded[index];
}

bool fake_set_request(void*, uint32_t, void* object)
{
    ++g_sets.requests;
    std::memset(object, 0xAB, 8u);
    return true;
}

int32_t fake_set_release(void*, void* object)
{
    if (g_sets.release_skips) // the game call was not made (an earlier fault)
        return 0;
    if (static_cast<const uint8_t*>(object)[0] == 0xABu)
        ++g_sets.releases;
    return 1;
}

void setup_sets_runtime(GameUiRuntime& runtime)
{
    configure_runtime(runtime, nullptr);
    g_sets = {};
    runtime.game.texture_sets.find = &fake_set_find;
    runtime.game.texture_sets.loaded = &fake_set_loaded;
    runtime.game.texture_sets.request = &fake_set_request;
    runtime.game.texture_sets.release = &fake_set_release;
    runtime.texture_sets_ready = true;
}

bool test_texture_set_hold()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_sets_runtime(runtime);
    const auto* api = make_game_ui_api(runtime);
    const uint64_t controls = 0x1111222233334444ull;
    g_sets.known[controls] = 5u;
    g_sets.loaded[5u] = 0;

    int32_t loaded = -1;
    CHECK(api->texture_set_request(api->ctx, controls, &loaded) == VISE_OK);
    CHECK(loaded == 0 && g_sets.requests == 1);
    g_sets.loaded[5u] = 1;
    CHECK(api->texture_set_request(api->ctx, controls, &loaded) == VISE_OK);
    CHECK(loaded == 1 && g_sets.requests == 1); // held: asked once
    CHECK(api->texture_set_release(api->ctx, controls) == VISE_OK);
    CHECK(g_sets.releases == 1);
    CHECK(api->texture_set_release(api->ctx, controls) == VISE_ERR_NOT_FOUND);
    CHECK(g_sets.releases == 1);

    // A set the game has loaded already is drawn as it is: no request, nothing to release.
    const uint64_t blips = 0x5555666677778888ull;
    g_sets.known[blips] = 6u;
    g_sets.loaded[6u] = 1;
    CHECK(api->texture_set_request(api->ctx, blips, &loaded) == VISE_OK);
    CHECK(loaded == 1 && g_sets.requests == 1);
    CHECK(api->texture_set_release(api->ctx, blips) == VISE_ERR_NOT_FOUND);

    // Unknown sets, a failed loaded call, zero keys and our own pictures are refused.
    CHECK(api->texture_set_request(api->ctx, 0x9999ull, &loaded) == VISE_ERR_NOT_FOUND);
    g_sets.known[0x7777ull] = 7u;
    g_sets.loaded[7u] = -1;
    CHECK(api->texture_set_request(api->ctx, 0x7777ull, &loaded) == VISE_ERR_INTERNAL);
    CHECK(api->texture_set_request(api->ctx, 0u, &loaded) == VISE_ERR_INVALID_ARG);
    CHECK(api->texture_set_request(api->ctx, controls, nullptr) == VISE_ERR_INVALID_ARG);
    runtime.pictures[0].key = 0xABCDull;
    g_sets.known[0xABCDull] = 8u;
    CHECK(api->texture_set_request(api->ctx, 0xABCDull, &loaded) == VISE_ERR_INVALID_ARG);
    runtime.pictures[0].key = 0u;

    // Off the game thread nothing is asked of the game.
    g_fake.thread_ok = false;
    const int finds = g_sets.finds;
    CHECK(api->texture_set_request(api->ctx, controls, &loaded) == VISE_ERR_UNAVAILABLE);
    CHECK(api->texture_set_release(api->ctx, controls) == VISE_ERR_UNAVAILABLE);
    CHECK(g_sets.finds == finds);
    g_fake.thread_ok = true;

    // Without the traced store calls there is nothing to ask.
    runtime.texture_sets_ready = false;
    CHECK(api->texture_set_request(api->ctx, controls, &loaded) == VISE_ERR_NOT_SUPPORTED);
    runtime.texture_sets_ready = true;
    return true;
}

bool test_texture_set_limit_and_shutdown()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_sets_runtime(runtime);
    const auto* api = make_game_ui_api(runtime);
    int32_t loaded = -1;
    for (uint32_t i = 0; i < 33u; ++i) {
        g_sets.known[0x100ull + i] = 100u + i;
        g_sets.loaded[100u + i] = 0;
    }
    for (uint32_t i = 0; i < 32u; ++i)
        CHECK(api->texture_set_request(api->ctx, 0x100ull + i, &loaded) == VISE_OK);
    CHECK(api->texture_set_request(api->ctx, 0x100ull + 32u, &loaded) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(g_sets.requests == 32);
    // A released set makes room.
    CHECK(api->texture_set_release(api->ctx, 0x100ull) == VISE_OK);
    CHECK(api->texture_set_request(api->ctx, 0x100ull + 32u, &loaded) == VISE_OK);
    // A release that was not tried keeps its hold, to be given back later.
    g_sets.release_skips = true;
    CHECK(api->texture_set_release(api->ctx, 0x101ull) == VISE_ERR_INTERNAL);
    g_sets.release_skips = false;
    CHECK(api->texture_set_release(api->ctx, 0x101ull) == VISE_OK);
    CHECK(api->texture_set_request(api->ctx, 0x101ull, &loaded) == VISE_OK);
    // Shutdown on the game thread gives every held set back.
    game_ui_shutdown(runtime);
    CHECK(g_sets.releases == 2 + 32);
    CHECK(api->texture_set_release(api->ctx, 0x101ull) == VISE_ERR_NOT_FOUND);
    return true;
}

// Before VISE stops ticking on the game thread it asks that thread to give the
// holds back, and new holds are refused from then on.
bool test_texture_sets_go_back_on_the_game_thread()
{
    reset_fake();
    GameUiRuntime runtime{};
    setup_sets_runtime(runtime);
    const auto* api = make_game_ui_api(runtime);
    int32_t loaded = -1;
    g_sets.known[0x200ull] = 20u;
    g_sets.loaded[20u] = 0;
    CHECK(api->texture_set_request(api->ctx, 0x200ull, &loaded) == VISE_OK);
    // Nothing asked: a tick does nothing.
    game_ui_game_thread_tick(runtime);
    CHECK(g_sets.releases == 0);
    // Asked with no game-thread tick to answer: it gives up after the wait.
    CHECK(!game_ui_release_on_game_thread(runtime, std::chrono::milliseconds(5)));
    std::atomic<bool> stop{false};
    std::thread game_thread([&runtime, &stop] {
        while (!stop.load()) {
            game_ui_game_thread_tick(runtime);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    const bool answered = game_ui_release_on_game_thread(runtime, std::chrono::milliseconds(2000));
    stop.store(true);
    game_thread.join();
    CHECK(answered);
    CHECK(g_sets.releases == 1);
    CHECK(api->texture_set_request(api->ctx, 0x200ull, &loaded) == VISE_ERR_UNAVAILABLE);
    game_ui_shutdown(runtime);
    CHECK(g_sets.releases == 1);
    return true;
}

bool test_text_hook()
{
    game_ui_text_reset();
    const uint32_t hello = game_ui_text_add("Hello");
    const uint32_t hello_again = game_ui_text_add("Hello");
    const uint32_t world = game_ui_text_add("World");
    CHECK(hello != 0u);
    CHECK(hello == hello_again);
    CHECK(world != 0u && world != hello);
    CHECK(hello >= 0x4C415251u && hello <= 0x4C415350u);
    CHECK(game_ui_text_is_ours(hello));
    CHECK(!game_ui_text_is_ours(0x22222222u));

    void* const entry = game_ui_text_lookup_entry(hello);
    CHECK(entry != nullptr);
    uint64_t table = 0u;
    uint64_t found = 0u;
    CHECK(game_ui_text_lookup(&table, hello, 0u, &found) == entry);
    CHECK(table == 0xFFFFFFFEA5B67FD4ull);
    CHECK(found == 0xFFFFFFFEA5B67FD4ull);
    auto* const* const vtable = *static_cast<void* const* const*>(entry);
    CHECK(vtable != nullptr);
    char record[0x30]{};
    const auto get_text = reinterpret_cast<bool (*)(void*, int, void*)>(vtable[1]);
    CHECK(get_text(entry, 0, record));
    CHECK(std::strcmp(*reinterpret_cast<const char**>(record + 0x18u), "Hello") == 0);

    CHECK(game_ui_text_add("") == 0u);
    CHECK(game_ui_text_add(std::string(256u, 'a')) == 0u);
    CHECK(game_ui_text_add("bad\n") == 0u);
    game_ui_text_reset();
    return true;
}

bool test_text_hook_bounds()
{
    game_ui_text_reset();
    for (int i = 0; i < 256; ++i) {
        const std::string text = "vise_text_" + std::to_string(i);
        const uint32_t hash = game_ui_text_add(text);
        CHECK(hash >= 0x4C415251u && hash <= 0x4C415350u);
    }
    CHECK(game_ui_text_add("one_too_many") == 0u);
    game_ui_text_reset();
    return true;
}

bool test_page()
{
    reset_fake();
    game_ui_text_reset();
    game_ui_page_events_reset();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    runtime.page_symbols_ok = true;
    runtime.page_ready = true;
    const auto* api = make_game_ui_api(runtime);

    const char* buttons[] = {"OK", "BACK"};
    uint64_t handle = 0u;
    CHECK(api->page_show(api->ctx, "Heading", "Body", buttons, 2u, 3u, 6u, &handle) ==
          VISE_OK);
    CHECK(handle == g_fake.page_handle);
    CHECK(g_fake.page_push_calls == 1);
    CHECK(g_fake.page_heading == game_ui_text_add("Heading"));
    CHECK(g_fake.page_body == "Body");
    CHECK(g_fake.page_priority == 3u);
    CHECK(g_fake.page_background == 0x750CBA04u);
    CHECK(g_fake.page_label_count == 2u);
    CHECK(g_fake.page_labels[0] == game_ui_text_add("OK"));
    CHECK(g_fake.page_labels[1] == game_ui_text_add("BACK"));

    struct Payload {
        uint64_t header;
        uint64_t handle;
        uint32_t action;
        uint32_t pad;
    } payload{0u, handle, 0xBECD815Au, 0u};
    game_ui_button_hook_install(reinterpret_cast<void*>(&fake_button_original));
    game_ui_button_event(nullptr, &payload);

    int32_t slot = 0;
    CHECK(api->page_poll(api->ctx, handle, &slot) == VISE_OK);
    CHECK(slot == 1);
    CHECK(api->page_poll(api->ctx, handle, &slot) == VISE_OK);
    CHECK(slot == 0);

    CHECK(api->page_update(api->ctx, handle, "New heading", "New body") == VISE_OK);
    CHECK(g_fake.page_update_calls == 1);
    CHECK(g_fake.page_heading == game_ui_text_add("New heading"));

    CHECK(api->page_close(api->ctx, handle) == VISE_OK);
    CHECK(g_fake.page_remove_calls == 1);
    CHECK(api->page_poll(api->ctx, handle, &slot) == VISE_ERR_NOT_FOUND);

    // A hot reload clears tracking; close must still reach the title.
    CHECK(api->page_close(api->ctx, handle) == VISE_OK);
    CHECK(g_fake.page_remove_calls == 2);

    CHECK(api->page_show(api->ctx, "", "Body", buttons, 1u, 0u, 0u, &handle) ==
          VISE_ERR_INVALID_ARG);
    const char* six[] = {"1", "2", "3", "4", "5", "6"};
    CHECK(api->page_show(api->ctx, "H", "B", six, 6u, 0u, 0u, &handle) ==
          VISE_ERR_INVALID_ARG);
    CHECK(api->page_show(api->ctx, "H", "B", buttons, 2u, 0u, 7u, &handle) ==
          VISE_ERR_INVALID_ARG);

    game_ui_text_reset();
    game_ui_page_events_reset();
    return true;
}

bool test_phone_validation()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);
    uint32_t id = 0u;

    CHECK(api->phone_app_add(api->ctx, nullptr, "l", 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_app_add(api->ctx, "app", "l", 0u, nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_app_add(api->ctx, "app", "l", 0u, &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_app_remove(api->ctx, 0u) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_app_remove(api->ctx, 1u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_reminder_add(api->ctx, "", "b", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_reminder_add(api->ctx, "t", "b", &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_message_send(api->ctx, "t", "", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_message_send(api->ctx, "t", "b", &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_feed_post(api->ctx, "", "b", 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_feed_post(api->ctx, "t", "b", 0u, &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_wallpaper_set(api->ctx, 0u) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_wallpaper_set(api->ctx, 1u) == VISE_ERR_NOT_SUPPORTED);
    CHECK(api->phone_picture_set(api->ctx, 0u) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_picture_set(api->ctx, 1u) == VISE_ERR_NOT_SUPPORTED);
    return true;
}

bool test_pause_settings_validation()
{
    reset_fake();
    GameUiRuntime runtime{};
    configure_runtime(runtime, nullptr);
    runtime.pause_symbols_ok = true;
    runtime.settings_symbols_ok = true;
    game_ui_set_override_ready(runtime, false);
    game_ui_set_pause_ready(runtime, true);
    game_ui_set_settings_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);
    CHECK(api->available == 1u);
    uint32_t id = 0u;

    CHECK(api->pause_row_add(api->ctx, nullptr, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->pause_row_add(api->ctx, "", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->pause_row_add(api->ctx, "bad\nlabel", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->pause_row_add(api->ctx, "Row 1", &id) == VISE_OK);
    const uint32_t first = id;
    CHECK(api->pause_row_add(api->ctx, "Row 1", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->pause_row_add(api->ctx, "Row 2", &id) == VISE_OK);
    CHECK(api->pause_row_add(api->ctx, "Row 3", &id) == VISE_OK);
    CHECK(api->pause_row_add(api->ctx, "Row 4", &id) == VISE_OK);
    CHECK(api->pause_row_add(api->ctx, "Row 5", &id) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(api->pause_row_remove(api->ctx, 0u) == VISE_ERR_INVALID_ARG);
    CHECK(api->pause_row_remove(api->ctx, first) == VISE_OK);
    CHECK(api->pause_row_remove(api->ctx, first) == VISE_ERR_NOT_FOUND);
    g_fake.thread_ok = false;
    CHECK(api->pause_row_add(api->ctx, "Row 5", &id) == VISE_ERR_UNAVAILABLE);
    g_fake.thread_ok = true;

    CHECK(api->settings_section_add(api->ctx, nullptr, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->settings_section_add(api->ctx, "", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->settings_section_add(api->ctx, "VISE", &id) == VISE_OK);
    uint32_t section = id;
    CHECK(api->settings_section_add(api->ctx, "Another", &id) == VISE_OK);
    CHECK(id != section);
    section = id;
    CHECK(api->settings_row_add(api->ctx, section + 1u, "Bad section", &id) ==
          VISE_ERR_NOT_FOUND);
    CHECK(api->settings_row_add_ex(api->ctx, section, "Row", 1, 0, &id) ==
          VISE_ERR_NOT_SUPPORTED);
    CHECK(api->settings_row_add_ex(api->ctx, section, "Row", 0, 2, &id) ==
          VISE_ERR_INVALID_ARG);
    for (int i = 0; i < 8; ++i) {
        char label[16] = {};
        std::snprintf(label, sizeof(label), "Setting %d", i);
        CHECK(api->settings_row_add(api->ctx, section, label, &id) == VISE_OK);
        if (i == 0)
            CHECK(api->settings_row_poll(api->ctx, id, nullptr, nullptr) ==
                  VISE_ERR_INVALID_ARG);
    }
    CHECK(api->settings_row_add(api->ctx, section, "Overflow", &id) ==
          VISE_ERR_OUT_OF_MEMORY);

    int32_t value = -1;
    int32_t changed = -1;
    CHECK(api->settings_row_poll(api->ctx, 999999u, &value, &changed) == VISE_ERR_NOT_FOUND);
    CHECK(api->settings_row_remove(api->ctx, 999999u) == VISE_ERR_NOT_FOUND);
    CHECK(api->settings_section_remove(api->ctx, section) == VISE_OK);
    CHECK(api->settings_row_add(api->ctx, section, "Gone", &id) == VISE_ERR_NOT_FOUND);

    const char* status = nullptr;
    CHECK(api->status(api->ctx, &status) == VISE_OK && status);
    CHECK(std::strstr(status, "pause/settings=ready") != nullptr);
    game_ui_set_settings_ready(runtime, false);
    CHECK(std::strstr(runtime.status_text.data(), "pause=ready; settings=") != nullptr);
    runtime.pause_symbols_ok = false;
    runtime.settings_symbols_ok = false;
    game_ui_set_pause_ready(runtime, false);
    game_ui_set_settings_ready(runtime, false);
    CHECK(std::strstr(runtime.status_text.data(), "pause/settings=not_supported") != nullptr);
    return true;
}

bool test_settings_value_change_and_section_count()
{
    reset_fake();
    GameUiRuntime runtime{};
    configure_runtime(runtime, nullptr);
    runtime.pause_symbols_ok = true;
    runtime.settings_symbols_ok = true;
    runtime.image_base = 0x140000000ull;
    game_ui_set_override_ready(runtime, false);
    game_ui_set_pause_ready(runtime, true);
    game_ui_set_settings_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);
    uint32_t section = 0u;
    uint32_t row = 0u;
    CHECK(api->settings_section_add(api->ctx, "LARP", &section) == VISE_OK);
    CHECK(api->settings_row_add(api->ctx, section, "Green mode", &row) == VISE_OK);

    game_ui_settings_hook_install(
        nullptr,
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_settings_value_change)));
    int32_t value = -1;
    int32_t changed = -1;
    CHECK(api->settings_row_poll(api->ctx, row, &value, &changed) == VISE_OK);
    CHECK(value == 0 && changed == 0);
    runtime.settings_values[0] = 1u;
    game_ui_settings_value_change(nullptr, &runtime.settings_values[0]);
    CHECK(g_ps.settings_original_changes == 0);
    CHECK(api->settings_row_poll(api->ctx, row, &value, &changed) == VISE_OK);
    CHECK(value == 1 && changed == 1);
    CHECK(api->settings_row_poll(api->ctx, row, &value, &changed) == VISE_OK);
    CHECK(changed == 0);
    uint8_t foreign = 1u;
    game_ui_settings_value_change(nullptr, &foreign);
    CHECK(g_ps.settings_original_changes == 1);

    // A fake Settings rows object with one Visual Effects bool row (the
    // reference source) and a Display tab selected.
    alignas(8) std::array<uint8_t, 0x300> rows{};
    alignas(8) std::array<uint8_t, 0x20> visual{};
    alignas(8) std::array<uint8_t, 0x20> ours{};
    alignas(8) std::array<uint8_t, 0x80> visual_row{};
    void* visual_rows[1] = {visual_row.data()};
    void* our_rows[8] = {};
    g_ps.our_section = ours.data();
    const auto put32 = [](void* base, std::size_t offset, uint32_t v) {
        std::memcpy(static_cast<uint8_t*>(base) + offset, &v, sizeof(v));
    };
    const auto putptr = [](void* base, std::size_t offset, void* v) {
        std::memcpy(static_cast<uint8_t*>(base) + offset, &v, sizeof(v));
    };
    put32(rows.data(), 0x22Cu, 0x8CB118F1u);
    put32(rows.data(), 0x21Cu, 1u);
    putptr(rows.data(), 0x220u, visual.data());
    put32(visual.data(), 0x10u, 0x96851F91u);
    put32(visual.data(), 0x4u, 1u);
    putptr(visual.data(), 0x8u, &visual_rows[0]);
    putptr(visual_row.data(), 0x0u,
           reinterpret_cast<void*>(0x140000000ull + 0x61CAE80ull));
    std::memcpy(visual_row.data() + 0x40u, &g_ps.settings_reference[0], 0x18u);
    putptr(ours.data(), 0x8u, &our_rows[0]);
    game_ui_settings_hook_install(
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_settings_count)),
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_settings_value_change)));

    uint32_t count = 0u;
    const int result = game_ui_settings_section_count(rows.data(), &count);
    CHECK(result == 11);
    CHECK(count == 11u);
    CHECK(g_ps.settings_count_calls == 1);
    CHECK(g_ps.settings_maker_calls == 1);
    CHECK(g_ps.settings_refresh_calls == 1);
    CHECK(g_ps.settings_labels_calls == 1);
    CHECK(g_ps.settings_section_find_calls == 1);
    CHECK(read_u32_test(ours.data(), 0x4u) == 1u);
    CHECK(our_rows[0] == g_ps.settings_row.data());
    CHECK(read_u32_test(g_ps.settings_row.data(), 0x1Cu) != 0u);
    CHECK(read_u32_test(g_ps.settings_row.data(), 0x20u) == 0u);
    CHECK(g_ps.settings_row[0x69u] == 1u);
    const void* bound = nullptr;
    std::memcpy(&bound, g_ps.settings_reference.data() + 0x10u, sizeof(bound));
    CHECK(bound == &runtime.settings_values[0]);
    return true;
}

bool test_pause_parser_detour()
{
    reset_fake();
    GameUiRuntime runtime{};
    configure_runtime(runtime, nullptr);
    runtime.pause_symbols_ok = true;
    runtime.pause_ready = true;
    game_ui_set_override_ready(runtime, false);
    const auto* api = make_game_ui_api(runtime);
    uint32_t id = 0u;
    CHECK(api->pause_row_add(api->ctx, "LARP", &id) == VISE_OK);

    alignas(8) std::array<uint8_t, 0x68> source{};
    std::array<std::array<uint8_t, 0x68>, 7> children{};
    // Each row/stack child needs at least three leaf children; the shape check
    // counts them by walking +0x48/+0x30, not a fixed count offset.
    std::array<std::array<std::array<uint8_t, 0x40>, 3>, 7> leaves{};
    const auto putptr = [](void* base, std::size_t offset, void* v) {
        std::memcpy(static_cast<uint8_t*>(base) + offset, &v, sizeof(v));
    };
    for (std::size_t i = 0; i + 1u < children.size(); ++i) {
        putptr(children[i].data(), 0x30u, children[i + 1u].data());
    }
    for (std::size_t i = 0; i < children.size(); ++i) {
        putptr(children[i].data(), 0x48u, leaves[i][0].data());
        for (std::size_t j = 0; j + 1u < leaves[i].size(); ++j)
            putptr(leaves[i][j].data(), 0x30u, leaves[i][j + 1u].data());
    }
    putptr(source.data(), 0x48u, children[0].data());

    game_ui_pause_hook_install(
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_pause_parse_array)),
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_pause_attach)),
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_pause_send)),
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_pause_route)));
    game_ui_pause_parse_array(nullptr, source.data(), nullptr);
    CHECK(g_ps.pause_parse_calls == 1);
    CHECK(g_ps.pause_copies == 1);
    CHECK(g_ps.pause_inserts == 1);
    CHECK(runtime.pause_shape_matches == 1u);
    return true;
}

bool test_phone_app_grid()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    runtime.phone_symbols_ok = true;
    game_ui_phone_hook_install(
        reinterpret_cast<void*>(&fake_phone_original),
        reinterpret_cast<void*>(&fake_phone_original),
        reinterpret_cast<void*>(&fake_phone_original),
        reinterpret_cast<void*>(&fake_phone_original),
        reinterpret_cast<void*>(&fake_phone_original));
    game_ui_set_phone_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);

    alignas(8) uint8_t home[0x100]{};
    alignas(8) uint8_t home_class[0x80]{};
    alignas(8) uint8_t list[0x20]{};
    alignas(8) uint8_t array[0x100]{};
    alignas(8) uint8_t wrappers[3][0x20]{};
    alignas(8) uint8_t items[3][0x30]{};
    alignas(8) uint8_t wrapper_class[0x80]{};
    alignas(8) uint8_t item_class[0x80]{};
    *reinterpret_cast<void**>(home) = home_class;
    *reinterpret_cast<uint32_t*>(home_class + 0x18u) = 0x910D6A0Fu;
    *reinterpret_cast<void**>(home + 8u + 0x28u) = list;
    *reinterpret_cast<void**>(list + 8u) = array;
    *reinterpret_cast<uint32_t*>(list + 0x10u) = 2u;
    *reinterpret_cast<uint32_t*>(list + 0x14u) = 1u;
    // The stock grid's array length equals its used count (the real grid is
    // 14 in room 16); an append must grow it, not refuse on count == length.
    *reinterpret_cast<uint32_t*>(array + 0x8u) = 2u;
    *reinterpret_cast<uint32_t*>(array + 0xCu) = 16u;
    *reinterpret_cast<uint32_t*>(array + 0x10u) = 8u;
    *reinterpret_cast<uint32_t*>(array + 0x14u) = 1u;
    *reinterpret_cast<void**>(array + 0x20u) = wrapper_class;
    *reinterpret_cast<uint32_t*>(wrapper_class + 0x18u) = 0x3300F2B0u;
    *reinterpret_cast<uint32_t*>(item_class + 0x18u) = 0x5E564F80u;
    for (uint32_t i = 0; i < 2u; ++i) {
        *reinterpret_cast<void**>(wrappers[i]) = wrapper_class;
        *reinterpret_cast<void**>(wrappers[i] + 8u) = items[i];
        *reinterpret_cast<void**>(items[i]) = item_class;
        *reinterpret_cast<uint32_t*>(items[i] + 8u) = 0x1000u + i;
        *reinterpret_cast<uint32_t*>(items[i] + 0xCu) = 0x2000u + i;
        *reinterpret_cast<uint64_t*>(items[i] + 0x10u) = 0x3000u + i;
        *reinterpret_cast<void**>(array + 0x28u + i * 8u) = wrappers[i];
    }

    uint64_t args[2] = {0x5AF9E133ull, reinterpret_cast<uint64_t>(home)};
    void* cell[1] = {args};
    game_ui_phone_register_object(cell, nullptr);
    CHECK(runtime.phone_home.load() == reinterpret_cast<uint64_t>(home) + 8u);

    uint32_t id = 0u;
    CHECK(api->phone_app_add(api->ctx, "vise_demo", "VISE", 0xABCull, &id) == VISE_OK);
    CHECK(id != 0u);
    CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 2u); // queued, not allocated

    // The grid clear opens the fill window; the card-count text call ends it.
    uint64_t clear_args[1] = {reinterpret_cast<uint64_t>(home) + 8u + 0x28u};
    void* clear_cell[1] = {clear_args};
    game_ui_phone_array_cleared(clear_cell, nullptr);
    uint64_t text_args[3] = {0u, 0xA7853678ull, 0u};
    void* text_cell[1] = {text_args};
    game_ui_phone_text_created(text_cell, nullptr);

    CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 3u);
    CHECK(*reinterpret_cast<uint32_t*>(list + 0x14u) == 2u);
    CHECK(*reinterpret_cast<uint32_t*>(array + 0x8u) == 3u);
    auto* const wrapper = *reinterpret_cast<uint8_t**>(array + 0x28u + 2u * 8u);
    CHECK(wrapper != nullptr);
    CHECK(*reinterpret_cast<void**>(wrapper) == wrapper_class);
    auto* const item = *reinterpret_cast<uint8_t**>(wrapper + 8u);
    CHECK(item != nullptr);
    CHECK(*reinterpret_cast<void**>(item) == item_class);
    CHECK(*reinterpret_cast<uint32_t*>(item + 8u) == id);
    CHECK(*reinterpret_cast<uint64_t*>(item + 0x10u) == 0xABCull);
    CHECK(item[0x18u] == 0u);
    CHECK(g_fake.phone_appended_calls == 1);
    CHECK(g_fake.phone_fields.size() >= 5u);
    CHECK(g_fake.phone_fields.back() ==
          reinterpret_cast<uint64_t>(home) + 8u + 0x28u);

    // Remove takes only our item out of the live grid.
    CHECK(api->phone_app_remove(api->ctx, id) == VISE_OK);
    CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 2u);
    CHECK(*reinterpret_cast<uint32_t*>(list + 0x14u) == 3u);
    CHECK(*reinterpret_cast<void**>(array + 0x28u + 2u * 8u) == nullptr);
    CHECK(g_fake.phone_removed_calls == 1);
    CHECK(g_fake.phone_removed_index == 2u);
    CHECK(api->phone_app_remove(api->ctx, id) == VISE_ERR_NOT_FOUND);

    // An app with no picture key clones the template's stock icon so it stays
    // visible instead of drawing a blank cell (or a lone dot).
    uint32_t stock = 0u;
    CHECK(api->phone_app_add(api->ctx, "vise_stock", "Stock", 0u, &stock) == VISE_OK);
    CHECK(stock != 0u);
    uint64_t clear_stock[1] = {reinterpret_cast<uint64_t>(home) + 8u + 0x28u};
    void* clear_stock_cell[1] = {clear_stock};
    game_ui_phone_array_cleared(clear_stock_cell, nullptr);
    uint64_t text_stock[3] = {0u, 0xA7853678ull, 0u};
    void* text_stock_cell[1] = {text_stock};
    game_ui_phone_text_created(text_stock_cell, nullptr);
    CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 3u);
    auto* const stock_wrapper =
        *reinterpret_cast<uint8_t**>(array + 0x28u + 2u * 8u);
    CHECK(stock_wrapper != nullptr);
    auto* const stock_item = *reinterpret_cast<uint8_t**>(stock_wrapper + 8u);
    CHECK(stock_item != nullptr);
    CHECK(*reinterpret_cast<uint32_t*>(stock_item + 8u) == stock);
    CHECK(*reinterpret_cast<uint64_t*>(stock_item + 0x10u) == 0x3001ull); // template icon
    CHECK(stock_item[0x18u] == 0u);                                     // no dot
    CHECK(api->phone_app_remove(api->ctx, stock) == VISE_OK);
    CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 2u);

    // A full storage refuses the append and leaves the app tracked.
    *reinterpret_cast<uint32_t*>(array + 0xCu) = 2u;
    uint32_t second = 0u;
    CHECK(api->phone_app_add(api->ctx, "vise_full", "Full", 0u, &second) == VISE_OK);
    uint64_t clear2[1] = {reinterpret_cast<uint64_t>(home) + 8u + 0x28u};
    void* clear2_cell[1] = {clear2};
    game_ui_phone_array_cleared(clear2_cell, nullptr);
    uint64_t text2[3] = {0u, 0xA7853678ull, 0u};
    void* text2_cell[1] = {text2};
    game_ui_phone_text_created(text2_cell, nullptr);
    CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 2u);
    CHECK(api->phone_app_remove(api->ctx, second) == VISE_OK);

    // Closed phone: the app is tracked for the next open but not drawn.
    uint64_t close_args[1] = {reinterpret_cast<uint64_t>(home)};
    void* close_cell[1] = {close_args};
    game_ui_phone_unregister_object(close_cell, nullptr);
    uint32_t third = 0u;
    CHECK(api->phone_app_add(api->ctx, "vise_later", "Later", 0u, &third) ==
          VISE_ERR_UNAVAILABLE);
    CHECK(third != 0u);

    // A fill opened by the clear survives a new home registering afterwards;
    // the pending app from the closed phone lands in the new home's grid at
    // the fill end. This is the reopen path the game uses.
    alignas(8) uint8_t home2[0x100]{};
    alignas(8) uint8_t list2[0x20]{};
    alignas(8) uint8_t array2[0x100]{};
    alignas(8) uint8_t home3[0x100]{};
    alignas(8) uint8_t list3[0x20]{};
    alignas(8) uint8_t array3[0x100]{};
    for (uint8_t* h : {home2, home3})
        *reinterpret_cast<void**>(h) = home_class;
    *reinterpret_cast<void**>(home2 + 8u + 0x28u) = list2;
    *reinterpret_cast<void**>(home3 + 8u + 0x28u) = list3;
    for (uint8_t* l : {list2, list3}) {
        *reinterpret_cast<void**>(l + 8u) =
            l == list2 ? array2 : array3;
        *reinterpret_cast<uint32_t*>(l + 0x10u) = 2u;
        *reinterpret_cast<uint32_t*>(l + 0x14u) = 1u;
    }
    for (uint8_t* a : {array2, array3}) {
        *reinterpret_cast<uint32_t*>(a + 0x8u) = 2u;
        *reinterpret_cast<uint32_t*>(a + 0xCu) = 16u;
        *reinterpret_cast<uint32_t*>(a + 0x10u) = 8u;
        *reinterpret_cast<uint32_t*>(a + 0x14u) = 1u;
        *reinterpret_cast<void**>(a + 0x20u) = wrapper_class;
        for (uint32_t i = 0; i < 2u; ++i)
            *reinterpret_cast<void**>(a + 0x28u + i * 8u) = wrappers[i];
    }

    uint64_t args2[2] = {0x5AF9E133ull, reinterpret_cast<uint64_t>(home2)};
    void* cell2[1] = {args2};
    game_ui_phone_register_object(cell2, nullptr);
    uint32_t fourth = 0u;
    CHECK(api->phone_app_add(api->ctx, "vise_home2", "Home2", 0u, &fourth) == VISE_OK);
    uint64_t clear3[1] = {reinterpret_cast<uint64_t>(home2) + 8u + 0x28u};
    void* clear3_cell[1] = {clear3};
    game_ui_phone_array_cleared(clear3_cell, nullptr);
    uint64_t args3[2] = {0x5AF9E133ull, reinterpret_cast<uint64_t>(home3)};
    void* cell3[1] = {args3};
    game_ui_phone_register_object(cell3, nullptr);
    uint64_t text3[3] = {0u, 0xA7853678ull, 0u};
    void* text3_cell[1] = {text3};
    game_ui_phone_text_created(text3_cell, nullptr);
    CHECK(*reinterpret_cast<uint32_t*>(list3 + 0x10u) == 4u);
    auto* const landed_third =
        *reinterpret_cast<uint8_t**>(array3 + 0x28u + 2u * 8u);
    auto* const landed_fourth =
        *reinterpret_cast<uint8_t**>(array3 + 0x28u + 3u * 8u);
    CHECK(landed_third != nullptr && landed_fourth != nullptr);
    CHECK(*reinterpret_cast<uint32_t*>(*reinterpret_cast<uint8_t**>(landed_third + 8u) + 8u) ==
          third);
    CHECK(*reinterpret_cast<uint32_t*>(*reinterpret_cast<uint8_t**>(landed_fourth + 8u) + 8u) ==
          fourth);
    CHECK(*reinterpret_cast<uint32_t*>(list2 + 0x10u) == 2u); // old grid untouched
    uint64_t close3[1] = {reinterpret_cast<uint64_t>(home3)};
    void* close3_cell[1] = {close3};
    game_ui_phone_unregister_object(close3_cell, nullptr);

    game_ui_set_phone_ready(runtime, false);
    return true;
}

bool test_phone_wallpaper()
{
    reset_fake();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    runtime.phone_symbols_ok = true;
    game_ui_phone_hook_install(
        reinterpret_cast<void*>(&fake_phone_original),
        reinterpret_cast<void*>(&fake_phone_original),
        reinterpret_cast<void*>(&fake_phone_original), nullptr, nullptr);
    game_ui_set_phone_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);

    // A home object the script registered: class pointer at +0, fields +8.
    alignas(8) uint8_t home[0x100]{};
    alignas(8) uint8_t home_class[0x80]{};
    *reinterpret_cast<void**>(home) = home_class;
    *reinterpret_cast<uint32_t*>(home_class + 0x18u) = 0x910D6A0Fu;

    // Before the phone opens the key is kept but nothing is written.
    CHECK(api->phone_wallpaper_set(api->ctx, 0x1122334455667788ull) ==
          VISE_ERR_NOT_SUPPORTED);

    uint64_t args[2] = {0x5AF9E133ull, reinterpret_cast<uint64_t>(home)};
    void* cell[1] = {args};
    game_ui_phone_register_object(cell, nullptr);
    CHECK(runtime.phone_home.load() == reinterpret_cast<uint64_t>(home) + 8u);
    CHECK(api->phone_wallpaper_set(api->ctx, 0x1122334455667788ull) == VISE_OK);
    uint64_t written = 0u;
    std::memcpy(&written, home + 8u + 0x50u, sizeof(written));
    CHECK(written == 0x1122334455667788ull);
    CHECK(!g_fake.phone_fields.empty());
    CHECK(g_fake.phone_fields.back() ==
          reinterpret_cast<uint64_t>(home) + 8u + 0x50u);

    // The script writes its own key at each open; the notify hook puts ours
    // back after the script's notification.
    const uint64_t title_key = 0xC58E8A5D46542B25ull;
    std::memcpy(home + 8u + 0x50u, &title_key, sizeof(title_key));
    const auto before = g_fake.phone_fields.size();
    uint64_t field_args[1] = {reinterpret_cast<uint64_t>(home) + 8u + 0x50u};
    void* field_cell[1] = {field_args};
    game_ui_phone_field_changed(field_cell, nullptr);
    CHECK(g_fake.phone_fields.size() == before + 1u);
    std::memcpy(&written, home + 8u + 0x50u, sizeof(written));
    CHECK(written == 0x1122334455667788ull);

    // Close: the home object goes away; the key stays for the next open.
    uint64_t close_args[1] = {reinterpret_cast<uint64_t>(home)};
    void* close_cell[1] = {close_args};
    game_ui_phone_unregister_object(close_cell, nullptr);
    CHECK(runtime.phone_home.load() == 0u);
    CHECK(api->phone_wallpaper_set(api->ctx, 0x99ull) == VISE_ERR_NOT_SUPPORTED);

    game_ui_set_phone_ready(runtime, false);
    return true;
}

struct FakeRadio {
    uint8_t object[0x20]{};
    uint8_t storage[0x100]{};
};

FakeRadio g_fake_radio;

struct FakeRadioRegistry {
    std::array<uint8_t, 0x1000> manager{};
    std::array<void*, 141> table{};
    std::array<std::array<uint8_t, 0x380>, 141> stations{};
    std::array<std::array<uint8_t, 80>, 141> metadata{};
    std::array<std::array<uint8_t, 0x660>, 4> created_stations{};
    std::array<std::array<uint8_t, 80>, 4> created_metadata{};
    void* manager_ptr = nullptr;
    int metadata_used = 0;
    int stations_used = 0;
};

FakeRadioRegistry g_registry;

void* fake_radio_alloc(uint64_t size)
{
    if (size == 80u && g_registry.metadata_used < 4) {
        return g_registry.created_metadata[static_cast<std::size_t>(g_registry.metadata_used++)]
            .data();
    }
    if (size == 0x660u && g_registry.stations_used < 4) {
        return g_registry.created_stations[static_cast<std::size_t>(g_registry.stations_used++)]
            .data();
    }
    return nullptr;
}

void* fake_radio_ctor(void* station, const void* descriptor)
{
    std::memcpy(static_cast<uint8_t*>(station) + 0x360u, &descriptor, sizeof(descriptor));
    return station;
}

void fake_radio_init(void*)
{
}

void reset_registry()
{
    g_registry = FakeRadioRegistry{};
    g_registry.manager_ptr = g_registry.manager.data();
    for (std::size_t i = 0u; i < g_registry.table.size(); ++i) {
        auto* const station = g_registry.stations[i].data();
        auto* const metadata = g_registry.metadata[i].data();
        metadata[0] = 0x10u;
        const uint32_t flags = 0u;
        const uint32_t key = 0x1000u + static_cast<uint32_t>(i);
        const uint32_t order = 22000u + static_cast<uint32_t>(i);
        std::memcpy(metadata + 1u, &flags, sizeof(flags));
        std::memcpy(metadata + 8u, &key, sizeof(key));
        std::memcpy(metadata + 12u, &order, sizeof(order));
        std::memcpy(station + 0x360u, &metadata, sizeof(metadata));
        g_registry.table[i] = station;
    }
    std::memcpy(g_registry.manager.data() + 0x40u, g_registry.table.data(),
                g_registry.table.size() * sizeof(void*));
    const uint32_t count = 141u;
    const uint32_t unlocked = 22u;
    std::memcpy(g_registry.manager.data() + 0x840u, &count, sizeof(count));
    std::memcpy(g_registry.manager.data() + 0x964u, &unlocked, sizeof(unlocked));
}

void fake_radio_parser(void*, void* storage_field)
{
    auto* const object = static_cast<uint8_t*>(storage_field) - 8u;
    const uint64_t vtable = 0x140000000ull + 0x61DA110ull;
    std::memcpy(object, &vtable, sizeof(vtable));
    *reinterpret_cast<void**>(object + 8u) = g_fake_radio.storage;
    *reinterpret_cast<uint16_t*>(object + 0x10u) = 2u;
    *reinterpret_cast<uint16_t*>(object + 0x12u) = 2u;
    std::memset(g_fake_radio.storage, 0, sizeof(g_fake_radio.storage));
    for (uint32_t i = 0; i < 2u; ++i) {
        uint32_t station = 0x11110000u + i;
        uint32_t display = 0x22220000u + i;
        std::memcpy(g_fake_radio.storage + i * 0x18u, &station, sizeof(station));
        std::memcpy(g_fake_radio.storage + i * 0x18u + 4u, &display, sizeof(display));
    }
}

bool test_radio()
{
    reset_fake();
    reset_registry();
    g_fake_radio = FakeRadio{};
    game_ui_text_reset();
    GameUiRuntime runtime{}; configure_runtime(runtime, nullptr);
    runtime.image_base = 0x140000000ull;
    runtime.radio_symbols_ok = true;
    runtime.radio_registry_ok = true;
    runtime.page_ready = true; // text hook serves our display name
    runtime.game.radio_manager_global = &g_registry.manager_ptr;
    runtime.game.radio_station_alloc = &fake_radio_alloc;
    runtime.game.radio_station_ctor = &fake_radio_ctor;
    runtime.game.radio_station_init = &fake_radio_init;
    game_ui_set_override_ready(runtime, false); // sets the active runtime pointer
    game_ui_radio_hook_install(reinterpret_cast<void*>(&fake_radio_parser));
    game_ui_set_radio_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);

    // The parser fills the title table; the hook caches it and appends ours.
    game_ui_radio_parser(nullptr, g_fake_radio.object + 8u);
    uint32_t id = 0u;
    CHECK(api->radio_station_add(api->ctx, "VISE Radio", 0u, &id) == VISE_OK);
    CHECK(id != 0u);
    CHECK(*reinterpret_cast<uint16_t*>(g_fake_radio.object + 0x10u) == 3u);
    auto* const storage = *reinterpret_cast<uint8_t**>(g_fake_radio.object + 8u);
    uint32_t display = 0u;
    std::memcpy(&display, storage + 2u * 0x18u + 4u, sizeof(display));
    CHECK(display == game_ui_text_add("VISE Radio"));

    // The registry replace is what the wheel draws: a visible slot replaced,
    // count and unlocked unchanged (the mod's proven scheme).
    CHECK(g_registry.stations_used == 1);
    uint32_t count = 0u;
    uint32_t unlocked = 0u;
    std::memcpy(&count, g_registry.manager.data() + 0x840u, sizeof(count));
    std::memcpy(&unlocked, g_registry.manager.data() + 0x964u, sizeof(unlocked));
    CHECK(count == 141u);
    CHECK(unlocked == 22u);
    void* published_station = nullptr;
    std::memcpy(&published_station, g_registry.manager.data() + 0x40u + 20u * sizeof(void*),
                sizeof(published_station));
    CHECK(published_station == g_registry.created_stations[0].data());
    const void* metadata = nullptr;
    std::memcpy(&metadata, static_cast<const uint8_t*>(published_station) + 0x360u,
                sizeof(metadata));
    uint32_t key = 0u;
    std::memcpy(&key, static_cast<const uint8_t*>(metadata) + 8u, sizeof(key));
    // The registry slot keeps the stock key (slot 20 -> 0x1014 in the fake
    // table); the label is relabelled separately.
    CHECK(key == 0x1014u);

    // A second station takes the next visible slot, not the same one.
    uint32_t second_id = 0u;
    CHECK(api->radio_station_add(api->ctx, "VISE Radio 2", 0u, &second_id) == VISE_OK);
    std::memcpy(&published_station, g_registry.manager.data() + 0x40u + 19u * sizeof(void*),
                sizeof(published_station));
    CHECK(published_station == g_registry.created_stations[1].data());

    CHECK(api->radio_tile_set(api->ctx, id, 0u) == VISE_OK);
    CHECK(api->radio_station_remove(api->ctx, id) == VISE_OK);
    CHECK(api->radio_station_remove(api->ctx, second_id) == VISE_OK);
    CHECK(*reinterpret_cast<uint16_t*>(g_fake_radio.object + 0x10u) == 2u);

    CHECK(api->radio_station_add(api->ctx, "", 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->radio_station_remove(api->ctx, 0u) == VISE_ERR_INVALID_ARG);
    CHECK(api->radio_tile_set(api->ctx, 0u, 0u) == VISE_ERR_INVALID_ARG);

    // A count mismatch is refused before any write.
    const uint32_t wrong_count = 140u;
    std::memcpy(g_registry.manager.data() + 0x840u, &wrong_count, sizeof(wrong_count));
    CHECK(api->radio_station_add(api->ctx, "Refused", 0u, &id) == VISE_ERR_NOT_SUPPORTED);
    CHECK(id == 0u);
    std::memcpy(&unlocked, g_registry.manager.data() + 0x964u, sizeof(unlocked));
    CHECK(unlocked == 22u);

    game_ui_set_radio_ready(runtime, false);
    return true;
}

bool g_clear_message_should_fail = false;

vise_status_t fake_clear_message_toggle(void*, NativeCallContext&) noexcept
{
    return g_clear_message_should_fail ? VISE_ERR_INTERNAL : VISE_OK;
}

bool g_radio_null_storage = false;

void fake_radio_parser_null_storage(void*, void* storage_field)
{
    auto* const object = static_cast<uint8_t*>(storage_field) - 8u;
    const uint64_t vtable = 0x140000000ull + 0x61DA110ull;
    std::memcpy(object, &vtable, sizeof(vtable));
    *reinterpret_cast<void**>(object + 8u) = g_radio_null_storage ? nullptr : g_fake_radio.storage;
    *reinterpret_cast<uint16_t*>(object + 0x10u) = 2u;
    *reinterpret_cast<uint16_t*>(object + 0x12u) = 2u;
}

void* fake_allocate_fail(uint64_t)
{
    return nullptr;
}

bool test_null_ctx_and_out_param_zeroing()
{
    reset_fake();
    GameUiRuntime runtime{};
    configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);

    const char* status = "stale";
    CHECK(api->status(nullptr, &status) == VISE_ERR_INVALID_ARG);
    CHECK(status == nullptr);

    uint32_t id = 999u;
    CHECK(api->notice_show(nullptr, VISE_GAMEUI_NOTICE_TIP, "T", "B", 0u, 0.0f, nullptr, 0u, &id) ==
          VISE_ERR_INVALID_ARG);
    CHECK(api->hud_show(nullptr, 4, "T", "B", 0u, 0.0f, nullptr, 0u, &id) == VISE_ERR_INVALID_ARG);
    int32_t out_i = 99;
    CHECK(api->hud_poll(nullptr, 1u, &out_i) == VISE_ERR_INVALID_ARG);
    CHECK(api->notice_cancel(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    CHECK(api->prompt_show(nullptr, "x", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->prompt_pressed(nullptr, 1u, &out_i) == VISE_ERR_INVALID_ARG);
    CHECK(api->prompt_hide(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    CHECK(api->group_show(nullptr, "h", nullptr, 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->group_poll(nullptr, 1u, &out_i) == VISE_ERR_INVALID_ARG);
    CHECK(api->group_close(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    uint64_t handle = 999u;
    CHECK(api->page_show(nullptr, "h", "b", nullptr, 0u, 0u, 0u, &handle) == VISE_ERR_INVALID_ARG);
    CHECK(api->page_close(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    CHECK(api->page_update(nullptr, 1u, "h", "b") == VISE_ERR_INVALID_ARG);
    CHECK(api->page_poll(nullptr, 1u, &out_i) == VISE_ERR_INVALID_ARG);
    CHECK(api->pause_row_add(nullptr, "r", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->pause_row_remove(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    CHECK(api->settings_section_add(nullptr, "s", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->settings_section_remove(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    CHECK(api->settings_row_add(nullptr, 1u, "r", &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->settings_row_remove(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    CHECK(api->radio_station_add(nullptr, "r", 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->radio_station_remove(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    CHECK(api->radio_tile_set(nullptr, 1u, 0u) == VISE_ERR_INVALID_ARG);
    CHECK(api->picture_load(nullptr, "a.png", "a", &handle) == VISE_ERR_INVALID_ARG);
    CHECK(api->picture_release(nullptr, 1u) == VISE_ERR_INVALID_ARG);
    CHECK(api->picture_bind(nullptr, 1u, 1u) == VISE_ERR_INVALID_ARG);

    // Out-parameter zeroing on error paths.
    int32_t slot = 42;
    CHECK(api->page_poll(api->ctx, 0u, &slot) == VISE_ERR_INVALID_ARG);
    CHECK(slot == 0);
    int32_t val = 42;
    int32_t changed = 42;
    CHECK(api->settings_row_poll(api->ctx, 0u, &val, &changed) == VISE_ERR_INVALID_ARG);
    CHECK(val == 0 && changed == 0);

    // Phone stub control-character and length validation + out_id zeroing.
    id = 123u;
    CHECK(api->phone_app_add(api->ctx, "bad\nname", "label", 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(id == 0u);
    id = 123u;
    CHECK(api->phone_reminder_add(api->ctx, "ok", "bad\x7F", &id) == VISE_ERR_INVALID_ARG);
    CHECK(id == 0u);
    id = 123u;
    const std::string too_long(256u, 'x');
    CHECK(api->phone_message_send(api->ctx, too_long.c_str(), "body", &id) == VISE_ERR_INVALID_ARG);
    CHECK(id == 0u);
    return true;
}

bool test_notice_seconds_and_text_bounds()
{
    reset_fake();
    NativeRegistry registry;
    CHECK(register_fake_prompt_natives(registry));
    GameUiRuntime runtime{};
    configure_runtime(runtime, &registry);
    const auto* api = make_game_ui_api(runtime);
    uint32_t id = 0u;

    // NaN / +Inf / -Inf / > 60.0f rejected.
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "T", "B", 0u,
                           std::numeric_limits<float>::quiet_NaN(), nullptr, 0u, &id) ==
          VISE_ERR_INVALID_ARG);
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "T", "B", 0u,
                           std::numeric_limits<float>::infinity(), nullptr, 0u, &id) ==
          VISE_ERR_INVALID_ARG);
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "T", "B", 0u,
                           -std::numeric_limits<float>::infinity(), nullptr, 0u, &id) ==
          VISE_ERR_INVALID_ARG);
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "T", "B", 0u, 60.01f, nullptr, 0u,
                           &id) == VISE_ERR_INVALID_ARG);

    // Negative finite falls back to default; exact 60.0f succeeds.
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "T", "B", 0u, -5.0f, nullptr, 0u,
                           &id) == VISE_OK);
    CHECK(std::fabs(record_value<float>(0x4Cu) - 7.5f) < 0.001f);
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "T", "B", 0u, 60.0f, nullptr, 0u,
                           &id) == VISE_OK);
    CHECK(std::fabs(record_value<float>(0x4Cu) - 60.0f) < 0.001f);

    // 255-byte UTF-8 boundary accepted; 256-byte and control bytes rejected.
    const std::string max_text(255u, 'a');
    const std::string over_text(256u, 'a');
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "", max_text.c_str(), 0u, 0.0f,
                           nullptr, 0u, &id) == VISE_OK);
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "", over_text.c_str(), 0u, 0.0f,
                           nullptr, 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "", "ctrl\x01" "byte", 0u, 0.0f,
                           nullptr, 0u, &id) == VISE_ERR_INVALID_ARG);
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_TIP, "", "del\x7F" "byte", 0u, 0.0f,
                           nullptr, 0u, &id) == VISE_ERR_INVALID_ARG);

    // Choice answers must NOT create prompts if HUD is unavailable.
    runtime.hud_disabled.store(true, std::memory_order_release);
    const char* answers[] = {"Yes", "No"};
    const int before_begin = g_prompts.begin;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_CHOICE, "Q", "Body", 0u, 0.0f, answers, 2u,
                           &id) == VISE_ERR_UNAVAILABLE);
    CHECK(g_prompts.begin == before_begin);
    return true;
}

bool test_notice_cancel_preserves_prompts_on_failure()
{
    reset_fake();
    g_clear_message_should_fail = true;
    NativeRegistry registry;
    CHECK(register_fake_prompt_natives(registry));
    // Re-register clear_message_request with our controllable handler.
    NativeRegistry custom_registry;
    g_prompts = {};
    CHECK(custom_registry.register_native(gameui_prompt_register_begin_hash, &fake_prompt_begin) ==
          VISE_OK);
    CHECK(custom_registry.register_native(gameui_prompt_set_type_hash, &fake_prompt_set_type) ==
          VISE_OK);
    CHECK(custom_registry.register_native(gameui_prompt_set_control_action_hash,
                                          &fake_prompt_control) == VISE_OK);
    CHECK(custom_registry.register_native(gameui_prompt_set_standard_mode_hash,
                                          &fake_prompt_standard) == VISE_OK);
    CHECK(custom_registry.register_native(gameui_prompt_end_registration_hash, &fake_prompt_end) ==
          VISE_OK);
    CHECK(custom_registry.register_native(gameui_prompt_is_just_pressed_hash,
                                          &fake_prompt_pressed) == VISE_OK);
    CHECK(custom_registry.register_native(gameui_prompt_delete_hash, &fake_prompt_delete) ==
          VISE_OK);
    CHECK(custom_registry.register_native(gameui_clear_message_request_hash,
                                          &fake_clear_message_toggle) == VISE_OK);

    GameUiRuntime runtime{};
    configure_runtime(runtime, &custom_registry);
    const auto* api = make_game_ui_api(runtime);

    const char* answers[] = {"Accept", "Decline"};
    uint32_t id = 0u;
    CHECK(api->notice_show(api->ctx, VISE_GAMEUI_NOTICE_CHOICE, "Offer", "Pick", 0u, 0.0f, answers,
                           2u, &id) == VISE_OK);
    CHECK(g_prompts.begin == 2);
    CHECK(g_prompts.deletes == 0);

    // Failed cancel must NOT delete prompts and must keep the notice tracked.
    CHECK(api->notice_cancel(api->ctx, id) == VISE_ERR_INTERNAL);
    CHECK(g_prompts.deletes == 0);

    // Subsequent successful cancel deletes the 2 prompts cleanly.
    g_clear_message_should_fail = false;
    CHECK(api->notice_cancel(api->ctx, id) == VISE_OK);
    CHECK(g_prompts.deletes == 2);
    CHECK(api->notice_cancel(api->ctx, id) == VISE_ERR_NOT_FOUND);
    return true;
}

bool test_thread_gate_all_surfaces()
{
    reset_fake();
    NativeRegistry registry;
    CHECK(register_fake_prompt_natives(registry));
    GameUiRuntime runtime{};
    configure_runtime(runtime, &registry);
    runtime.page_symbols_ok = true;
    runtime.pause_symbols_ok = true;
    runtime.settings_symbols_ok = true;
    runtime.radio_symbols_ok = true;
    game_ui_set_pages_ready(runtime, true);
    game_ui_set_pause_ready(runtime, true);
    game_ui_set_settings_ready(runtime, true);
    game_ui_set_radio_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);

    g_fake.thread_ok = false;
    int32_t out_i = 0;
    int32_t out_c = 0;
    uint32_t id = 0u;
    uint64_t key = 0u;
    CHECK(api->group_close(api->ctx, 1u) == VISE_ERR_UNAVAILABLE);
    CHECK(api->hud_poll(api->ctx, 1u, &out_i) == VISE_ERR_UNAVAILABLE);
    CHECK(api->page_poll(api->ctx, 1u, &out_i) == VISE_ERR_UNAVAILABLE);
    CHECK(api->pause_row_remove(api->ctx, 1u) == VISE_ERR_UNAVAILABLE);
    CHECK(api->settings_row_poll(api->ctx, 1u, &out_i, &out_c) == VISE_ERR_UNAVAILABLE);
    CHECK(api->radio_station_add(api->ctx, "R", 0u, &id) == VISE_ERR_UNAVAILABLE);
    CHECK(api->radio_station_remove(api->ctx, 1u) == VISE_ERR_UNAVAILABLE);
    CHECK(api->radio_tile_set(api->ctx, 1u, 0u) == VISE_ERR_UNAVAILABLE);
    CHECK(api->picture_load(api->ctx, "x.png", "x", &key) == VISE_ERR_UNAVAILABLE);
    CHECK(api->picture_release(api->ctx, 1u) == VISE_ERR_UNAVAILABLE);
    CHECK(api->picture_bind(api->ctx, 1u, 1u) == VISE_ERR_UNAVAILABLE);
    return true;
}

bool test_group_capacity_no_prompt_leak()
{
    reset_fake();
    NativeRegistry registry;
    CHECK(register_fake_prompt_natives(registry));
    GameUiRuntime runtime{};
    configure_runtime(runtime, &registry);
    const auto* api = make_game_ui_api(runtime);

    const char* choices[] = {"One"};
    std::array<uint32_t, 16> ids{};
    for (std::size_t i = 0; i < ids.size(); ++i) {
        CHECK(api->group_show(api->ctx, "H", choices, 1u, &ids[i]) == VISE_OK);
    }
    const int begins_before = g_prompts.begin;
    uint32_t overflow_id = 0u;
    CHECK(api->group_show(api->ctx, "H", choices, 1u, &overflow_id) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(overflow_id == 0u);
    CHECK(g_prompts.begin == begins_before);

    for (uint32_t gid : ids)
        CHECK(api->group_close(api->ctx, gid) == VISE_OK);
    return true;
}

bool test_text_hook_fixed_double_buffer_and_no_slot_leaks()
{
    reset_fake();
    game_ui_text_reset();
    constexpr uint32_t kSettingsHash = 0x4D214AACu;

    CHECK(game_ui_text_add_fixed(0x12345678u, "Rejected") == 0u);
    CHECK(game_ui_text_add_fixed(kSettingsHash, "First") == kSettingsHash);
    void* const entry = game_ui_text_lookup_entry(kSettingsHash);
    CHECK(entry != nullptr);
    auto* const* const vtable = *static_cast<void* const* const*>(entry);
    const auto get_text = reinterpret_cast<bool (*)(void*, int, void*)>(vtable[1]);
    char rec1[0x30]{};
    CHECK(get_text(entry, 0, rec1));
    const char* ptr1 = *reinterpret_cast<const char**>(rec1 + 0x18u);
    CHECK(std::strcmp(ptr1, "First") == 0);

    // Updating the fixed hash switches to the alternate buffer cleanly.
    CHECK(game_ui_text_add_fixed(kSettingsHash, "Second") == kSettingsHash);
    char rec2[0x30]{};
    CHECK(get_text(entry, 0, rec2));
    const char* ptr2 = *reinterpret_cast<const char**>(rec2 + 0x18u);
    CHECK(std::strcmp(ptr2, "Second") == 0);
    CHECK(ptr2 != ptr1);

    // Repeated failed pause/settings row additions must not exhaust TextHook's 256 slots.
    GameUiRuntime runtime{};
    configure_runtime(runtime, nullptr);
    runtime.pause_symbols_ok = true;
    runtime.settings_symbols_ok = true;
    game_ui_set_pause_ready(runtime, true);
    game_ui_set_settings_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);

    uint32_t id = 0u;
    for (int i = 0; i < 4; ++i) {
        const std::string label = "Pause_" + std::to_string(i);
        CHECK(api->pause_row_add(api->ctx, label.c_str(), &id) == VISE_OK);
    }
    for (int i = 0; i < 300; ++i) {
        const std::string label = "OverflowPause_" + std::to_string(i);
        CHECK(api->pause_row_add(api->ctx, label.c_str(), &id) == VISE_ERR_OUT_OF_MEMORY);
    }
    for (int i = 0; i < 300; ++i) {
        const std::string label = "BadSecRow_" + std::to_string(i);
        CHECK(api->settings_row_add(api->ctx, 0xDEADBEEFu, label.c_str(), &id) ==
              VISE_ERR_NOT_FOUND);
    }
    CHECK(game_ui_text_add("StillHasRoom") != 0u);
    game_ui_text_reset();
    return true;
}

bool test_page_body_control_chars_and_newlines()
{
    reset_fake();
    game_ui_text_reset();
    game_ui_page_events_reset();
    GameUiRuntime runtime{};
    configure_runtime(runtime, nullptr);
    runtime.page_symbols_ok = true;
    game_ui_set_pages_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);

    const char* status = nullptr;
    CHECK(api->status(api->ctx, &status) == VISE_OK && status);
    CHECK(std::strstr(status, "pages=ready") != nullptr);

    const char* buttons[] = {"OK"};
    uint64_t handle = 0u;
    CHECK(api->page_show(api->ctx, "Multi", "Line 1\nLine 2\r\n\tIndented", buttons, 1u, 0u, 0u,
                         &handle) == VISE_OK);
    CHECK(api->page_update(api->ctx, handle, "Multi", "Bad\x01" "body") == VISE_ERR_INVALID_ARG);
    CHECK(api->page_update(api->ctx, handle, "Multi", "Bad\x7F" "body") == VISE_ERR_INVALID_ARG);
    CHECK(api->page_show(api->ctx, "Bad", "Ctrl\x1Bseq", buttons, 1u, 0u, 0u, &handle) ==
          VISE_ERR_INVALID_ARG);
    game_ui_text_reset();
    game_ui_page_events_reset();
    return true;
}

bool test_radio_hardening_null_storage_rollback_and_disabled()
{
    reset_fake();
    reset_registry();
    g_fake_radio = FakeRadio{};
    game_ui_text_reset();

    // Only radio ready -> api->available must be 1 and status must say radio=ready.
    GameUiRuntime runtime{};
    runtime.game = fake_game();
    runtime.game.radio_manager_global = &g_registry.manager_ptr;
    runtime.game.radio_station_alloc = &fake_radio_alloc;
    runtime.game.radio_station_ctor = &fake_radio_ctor;
    runtime.game.radio_station_init = &fake_radio_init;
    runtime.thread_ready = &fake_thread_ready;
    runtime.script_ready = &fake_script_ready;
    runtime.log = &fake_log;
    runtime.image_base = 0x140000000ull;
    runtime.radio_symbols_ok = true;
    runtime.radio_registry_ok = true;
    runtime.page_ready = true;
    game_ui_set_radio_ready(runtime, true);
    const auto* api = make_game_ui_api(runtime);
    CHECK(api->available == 1u);
    const char* status = nullptr;
    CHECK(api->status(api->ctx, &status) == VISE_OK && status);
    CHECK(std::strstr(status, "radio=ready") != nullptr);

    // Null storage with count > 0 in radio parser must not crash/UB.
    g_radio_null_storage = true;
    game_ui_radio_hook_install(
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_radio_parser_null_storage)));
    game_ui_radio_parser(nullptr, g_fake_radio.object + 8u);
    CHECK(runtime.radio_title_count == 0u);

    // Restore normal parser & add a station.
    game_ui_radio_hook_install(
        reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&fake_radio_parser)));
    game_ui_radio_parser(nullptr, g_fake_radio.object + 8u);
    uint32_t id = 0u;
    CHECK(api->radio_station_add(api->ctx, "Hardened FM", 0u, &id) == VISE_OK);
    CHECK(id != 0u);

    // Allocation failure during remove must roll back the station instead of erasing it.
    runtime.game.allocate = &fake_allocate_fail;
    CHECK(api->radio_station_remove(api->ctx, id) == VISE_ERR_INTERNAL);
    runtime.game.allocate = &fake_allocate;
    CHECK(api->radio_station_remove(api->ctx, id) == VISE_OK);

    // radio_disabled must block add, remove, and tile_set.
    runtime.radio_disabled.store(true, std::memory_order_release);
    CHECK(api->radio_station_add(api->ctx, "Off FM", 0u, &id) == VISE_ERR_UNAVAILABLE);
    CHECK(api->radio_station_remove(api->ctx, 1u) == VISE_ERR_UNAVAILABLE);
    CHECK(api->radio_tile_set(api->ctx, 1u, 0u) == VISE_ERR_UNAVAILABLE);
    game_ui_set_radio_ready(runtime, false);
    game_ui_text_reset();
    return true;
}

bool test_picture_empty_scripts_dir_rejected()
{
    reset_fake();
    GameUiRuntime runtime{};
    configure_runtime(runtime, nullptr);
    runtime.scripts_dir.clear();
    const auto* api = make_game_ui_api(runtime);

    const auto image = std::filesystem::current_path() / "vise_empty_dir_test.png";
    {
        std::ofstream out(image, std::ios::binary);
        out << "dummy";
    }
    uint64_t key = 1u;
    CHECK(api->picture_load(api->ctx, "vise_empty_dir_test.png", "test", &key) ==
          VISE_ERR_INVALID_ARG);
    CHECK(key == 0u);

    std::error_code ec;
    std::filesystem::remove(image, ec);
    return true;
}

bool test_phone_screen_rect_and_open_state()
{
    reset_fake();
    GameUiRuntime runtime{};
    configure_runtime(runtime, nullptr);
    const auto* api = make_game_ui_api(runtime);
    CHECK(api != nullptr);
    CHECK(api->phone_is_open != nullptr);
    CHECK(api->phone_screen_rect != nullptr);
    CHECK(api->phone_set_screen_rect != nullptr);

    // Closed by default.
    int32_t open = -1;
    CHECK(api->phone_is_open(api->ctx, &open) == VISE_OK && open == 0);
    CHECK(api->phone_is_open(nullptr, &open) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_is_open(api->ctx, nullptr) == VISE_ERR_INVALID_ARG);

    // Default normalized rect matches calibrated 16:9 values.
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    CHECK(api->phone_screen_rect(api->ctx, &x, &y, &w, &h) == VISE_OK);
    CHECK(x > 0.7f && x < 0.85f);
    CHECK(y > 0.35f && y < 0.55f);
    CHECK(w > 0.1f && w < 0.3f);
    CHECK(h > 0.3f && h < 0.6f);

    // Null output pointers rejected cleanly.
    CHECK(api->phone_screen_rect(api->ctx, nullptr, &y, &w, &h) == VISE_ERR_INVALID_ARG);

    // Out-of-bounds / non-finite screen rects rejected without corrupting state.
    CHECK(api->phone_set_screen_rect(api->ctx, -0.1f, 0.4f, 0.2f, 0.4f) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_set_screen_rect(api->ctx, 0.9f, 0.4f, 0.2f, 0.4f) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_set_screen_rect(api->ctx, 0.5f, 0.5f, 0.0f, 0.4f) == VISE_ERR_INVALID_ARG);
    CHECK(api->phone_set_screen_rect(api->ctx, std::numeric_limits<float>::quiet_NaN(),
                                     0.4f, 0.2f, 0.4f) == VISE_ERR_INVALID_ARG);

    // Valid custom ultrawide rect persists across reads (even when off script thread).
    g_fake.thread_ok = false;
    CHECK(api->phone_set_screen_rect(api->ctx, 0.80f, 0.42f, 0.14f, 0.50f) == VISE_OK);
    CHECK(api->phone_screen_rect(api->ctx, &x, &y, &w, &h) == VISE_OK);
    CHECK(std::fabs(x - 0.80f) < 1e-5f);
    CHECK(std::fabs(y - 0.42f) < 1e-5f);
    CHECK(std::fabs(w - 0.14f) < 1e-5f);
    CHECK(std::fabs(h - 0.50f) < 1e-5f);

    // Phone open state tracks runtime.phone_home atomically (safe off script thread).
    runtime.phone_home.store(0x12345678ull, std::memory_order_release);
    CHECK(api->phone_is_open(api->ctx, &open) == VISE_OK && open == 1);
    runtime.phone_home.store(0u, std::memory_order_release);
    CHECK(api->phone_is_open(api->ctx, &open) == VISE_OK && open == 0);
    return true;
}

bool test_teardown_clears_active_runtime_and_null_image_base()
{
    reset_fake();
    {
        GameUiRuntime temp{};
        configure_runtime(temp, nullptr);
        temp.pause_symbols_ok = true;
        temp.settings_symbols_ok = true;
        game_ui_set_pause_ready(temp, true);
        game_ui_set_settings_ready(temp, true);
        (void)make_game_ui_api(temp);
    }
    // After temp is destroyed, detours must not touch freed memory.
    game_ui_override_hook_install(nullptr, nullptr, nullptr);
    uint64_t ref[2] = {0u, 0x1234ull};
    CHECK(game_ui_picture_ready(ref) == 0);
    uint16_t sz[2] = {0u, 0u};
    CHECK(!game_ui_picture_size(sz, 0x1234ull));
    game_ui_radio_hook_install(nullptr);
    game_ui_radio_parser(nullptr, nullptr);
    game_ui_settings_hook_install(nullptr, nullptr);
    game_ui_settings_value_change(nullptr, nullptr);
    game_ui_pause_hook_install(nullptr, nullptr, nullptr, nullptr);
    game_ui_pause_send(nullptr, nullptr);
    CHECK(game_ui_pause_route(nullptr, nullptr) == 0);

    // init_game_ui with image_base == 0 must fail safely without probing low memory.
    GameUiRuntime runtime{};
    uint32_t verified = 99u;
    uint32_t missing = 0u;
    CHECK(!init_game_ui(runtime, 0u, 0x10000000u, "1.0.2.1", "", nullptr, &fake_thread_ready,
                        &fake_script_ready, &fake_log, nullptr, verified, missing));
    CHECK(verified == 0u);
    CHECK(missing > 0u);
    return true;
}

} // namespace

int main()
{
    if (!test_tip_notice() || !test_card_notice() || !test_banner_and_big() ||
        !test_choice_and_stubs() || !test_raw_types() || !test_choice_answers() ||
        !test_notice_table_reuses_oldest() ||
        !test_group_prompts() || !test_picture_key() || !test_picture_gate() ||
#ifdef _WIN32
        !test_picture_insertion() || !test_atlas_one_build_per_session() ||
        !test_atlas_failure_is_sticky() || !test_atlas_draws_on_a_worker() ||
        !test_atlas_says_what_the_game_refused() ||
        !test_atlas_waits_for_room_and_the_store() ||
        !test_atlas_takes_its_picture_back_after_a_restart() ||
        !test_atlas_uses_the_font_read_at_start_up() ||
        !test_atlas_reads_the_font_again_while_its_archive_is_open() ||
        !test_atlas_lets_a_closed_archive_go() ||
        !test_atlas_reads_the_font_by_its_place() ||
        !test_atlas_reads_a_listed_archive_by_its_place() ||
        !test_archive_full_name() ||
        !test_atlas_names_start_up_archives_when_the_font_is_missing() ||
#endif
        !test_texture_set_hold() || !test_texture_set_limit_and_shutdown() ||
        !test_texture_sets_go_back_on_the_game_thread() ||
        !test_text_hook() || !test_text_hook_bounds() || !test_page() ||
        !test_radio() || !test_phone_validation() || !test_phone_wallpaper() ||
        !test_phone_app_grid() || !test_thread_gate() || !test_prompt() ||
        !test_prompt_without_natives() || !test_notice_refusal_frees() ||
        !test_pause_settings_validation() || !test_settings_value_change_and_section_count() ||
        !test_pause_parser_detour() || !test_null_ctx_and_out_param_zeroing() ||
        !test_notice_seconds_and_text_bounds() || !test_notice_cancel_preserves_prompts_on_failure() ||
        !test_thread_gate_all_surfaces() || !test_group_capacity_no_prompt_leak() ||
        !test_text_hook_fixed_double_buffer_and_no_slot_leaks() ||
        !test_page_body_control_chars_and_newlines() ||
        !test_radio_hardening_null_storage_rollback_and_disabled() ||
        !test_picture_empty_scripts_dir_rejected() ||
        !test_phone_screen_rect_and_open_state() ||
        !test_teardown_clears_active_runtime_and_null_image_base()) {
        return 1;
    }
    std::printf("game_ui tests passed\n");
    return 0;
}
