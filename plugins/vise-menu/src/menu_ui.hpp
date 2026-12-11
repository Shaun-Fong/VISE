#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

struct ImDrawList;
struct ImFont;

namespace vise_menu {

enum class ThemeId : int {
    ClassicBlue = 0, // Iconic GTAVMenuBase royal blue banner + crisp white highlight
    ViceDusk    = 1, // Leonida sunset indigo-to-magenta gradient + cyan accent
    Crimson     = 2, // Deep GTA red banner
    Emerald     = 3, // Franklin green-inspired banner
    Midnight    = 4, // Matte charcoal + gold accent
    Count       = 5,
};

enum class MenuSoundEvent {
    Open,
    Close,
    Navigate,
    Select,
    Back,
    ToggleOn,
    ToggleOff,
    SliderStep,
    Favorite,
};

inline constexpr int kMaxVisibleRows = 12;

inline constexpr float kUiScaleMin = 0.85f;
inline constexpr float kUiScaleMax = 5.00f;
inline constexpr float kUiScaleDefault = 2.00f;
inline constexpr std::array<float, 9> kUiScalePresets = {
    0.85f, 1.00f, 1.25f, 1.50f, 2.00f, 2.50f, 3.00f, 4.00f, 5.00f,
};

// Menu text size on top of ui_scale. Capped at 1.30x so body text still fits the row height.
inline constexpr float kFontScaleMin = 0.85f;
inline constexpr float kFontScaleMax = 1.30f;
inline constexpr std::array<float, 4> kFontScalePresets = {
    0.85f, 1.00f, 1.15f, 1.30f,
};

inline constexpr float kMenuOpacityMin = 0.80f;
inline constexpr float kMenuOpacityMax = 1.00f;
inline constexpr float kMenuOpacityDefault = 0.95f;
inline constexpr std::array<float, 4> kMenuOpacityPresets = {
    0.80f, 0.90f, 0.95f, 1.00f,
};

[[nodiscard]] inline float sanitize_ui_scale(float v) noexcept {
    if (!std::isfinite(v)) {
        return kUiScaleDefault;
    }
    return std::clamp(v, kUiScaleMin, kUiScaleMax);
}

[[nodiscard]] inline float sanitize_font_scale(float v) noexcept {
    if (!std::isfinite(v)) {
        return 1.0f;
    }
    return std::clamp(v, kFontScaleMin, kFontScaleMax);
}

[[nodiscard]] inline int font_scale_to_preset_index(float v) noexcept {
    const float clamped = sanitize_font_scale(v);
    int best_idx = 1; // 1.00x
    float best_diff = 999.0f;
    for (std::size_t i = 0u; i < kFontScalePresets.size(); ++i) {
        const float diff = std::fabs(clamped - kFontScalePresets[i]);
        if (diff < best_diff) {
            best_diff = diff;
            best_idx = static_cast<int>(i);
        }
    }
    return best_idx;
}

[[nodiscard]] inline int ui_scale_to_preset_index(float v) noexcept {
    const float clamped = sanitize_ui_scale(v);
    int best_idx = 4; // 2.00x
    float best_diff = 999.0f;
    for (std::size_t i = 0u; i < kUiScalePresets.size(); ++i) {
        const float diff = std::fabs(clamped - kUiScalePresets[i]);
        if (diff < best_diff) {
            best_diff = diff;
            best_idx = static_cast<int>(i);
        }
    }
    return best_idx;
}

[[nodiscard]] inline float sanitize_menu_opacity(float v) noexcept {
    if (!std::isfinite(v)) {
        return kMenuOpacityDefault;
    }
    return std::clamp(v, kMenuOpacityMin, kMenuOpacityMax);
}

[[nodiscard]] inline int menu_opacity_to_preset_index(float v) noexcept {
    const float clamped = sanitize_menu_opacity(v);
    int best_idx = 2; // 95%
    float best_diff = 999.0f;
    for (std::size_t i = 0u; i < kMenuOpacityPresets.size(); ++i) {
        const float diff = std::fabs(clamped - kMenuOpacityPresets[i]);
        if (diff < best_diff) {
            best_diff = diff;
            best_idx = static_cast<int>(i);
        }
    }
    return best_idx;
}

[[nodiscard]] inline const char* cardinal_from_heading_deg(float heading_deg) noexcept {
    if (!std::isfinite(heading_deg)) {
        return "N";
    }
    float deg = std::fmod(heading_deg, 360.0f);
    if (deg < 0.0f) {
        deg += 360.0f;
    }
    if (deg >= 360.0f) {
        deg = 0.0f;
    }
    constexpr std::array<const char*, 8> kCardinals = {
        "N", "NE", "E", "SE", "S", "SW", "W", "NW",
    };
    const int idx = static_cast<int>(std::floor((deg + 22.5f) / 45.0f)) & 7;
    return kCardinals[static_cast<std::size_t>(idx)];
}

struct MenuSettings {
    int theme = static_cast<int>(ThemeId::ClassicBlue);
    float pos_x = 0.024f;
    float pos_y = 0.036f;
    float width = 0.225f; // Classic GTAVMenuBase 22.5% screen width
    float ui_scale = kUiScaleDefault; // Global UI & HUD scale multiplier (0.85x..5.00x)
    float font_scale = 1.0f; // Menu text size multiplier on top of ui_scale (0.85x..1.30x)
    float menu_opacity = kMenuOpacityDefault; // Panel background opacity (0.80..1.00, default 0.95)
    int toggle_vk = 0x73; // VK_F4 (also VK_INSERT accepted as secondary)
    bool show_telemetry_hud = false; // Compact corner Telemetry HUD bar (default OFF)
    bool gamepad_enabled = true;     // Xbox XInput gamepad navigation
    int gamepad_combo = 0;           // 0 = RB + D-Pad Left, 1 = RB + A, 2 = LB + D-Pad Left
    bool sound_haptics = true;       // Subtle UI sound cues + gamepad haptics
};

enum class RowKind {
    Action,
    Submenu,
    Toggle,
    IntSlider,
    FloatSlider,
    Choice,
    SectionHeader,
    SearchTrigger,
    TextInput,
};

struct MenuRow {
    RowKind kind = RowKind::Action;
    std::string label;
    std::string description;
    std::string target_menu;
    std::string right_text;
    bool starred = false;

    bool bool_val = false;
    int int_val = 0;
    int int_min = 0;
    int int_max = 100;
    int int_step = 1;

    float float_val = 0.0f;
    float float_min = 0.0f;
    float float_max = 1.0f;
    float float_step = 0.1f;
    std::string float_fmt = "%.1f";

    std::vector<std::string> choices;
    int choice_index = 0;

    std::string input_prompt;
    std::string input_initial;

    std::function<void()> on_activate;
    std::function<void()> on_secondary;
    std::function<void(bool)> on_toggle;
    std::function<void(int)> on_int;
    std::function<void(float)> on_float;
    std::function<void(int)> on_choice;
    std::function<void(const std::string&)> on_text_submit;
};

struct MenuPage {
    std::string id;
    std::string subtitle;
    std::vector<MenuRow> rows;
    bool searchable = false;
};

struct HudState {
    bool show_speedometer = false;
    bool use_mph = false;
    bool in_vehicle = false;
    float speed_kmh = 0.0f;
    float engine_rpm = -1.0f; // >= 0.0f when valid (GET_VEHICLE_ENVEFF_SCALE avg engine RPM, -1.0f invalid)
    float player_x = 0.0f;
    float player_y = 0.0f;
    float player_z = 0.0f;
    float heading_deg = 0.0f;
    int clock_hour = 12;
    int clock_min = 0;
    int wanted_level = 0;
    bool noclip_active = false;
    bool freecam_active = false;
    bool natives_ready = false;
    float fps = 0.0f;
    std::string protagonist_name; // "Jason" / "Lucia" when known, empty otherwise
    std::string zone_name;        // Live Leonida region / area name (e.g. "Vice City", "Leonida Keys")
    uint32_t street_hash = 0u;    // Live PATH::GET_STREET_NAME_AT_COORD JOAAT32 hash
    bool on_road = false;         // Live PATH::IS_POINT_ON_ROAD readout
};

struct MenuPanelBounds {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

// Panel geometry and base text sizes of the main menu column, shared by the
// renderer and menu_panel_bounds() so both always agree.
//
// Every size is tuned for a surface 1080 pixels tall. On a taller surface
// (1440p, 4K) the whole panel grows with the surface height, so the menu keeps
// the same share of the screen. `scale` is that growth times the user's
// ui_scale: multiply any fixed pixel size of the panel by it. `text_scale` is
// `scale` times the user's font_scale: multiply text sizes, and controls that
// hold text, by it.
struct MenuLayout {
    float scale = 1.0f;
    float text_scale = 1.0f;
    float menu_x = 0.0f;
    float menu_y = 0.0f;
    float menu_w = 0.0f;
    float pad_x = 0.0f;
    float header_h = 0.0f;
    float sub_h = 0.0f;
    float filter_h = 0.0f;
    float row_h = 0.0f;
    float footer_h = 0.0f;
    float body_ref = 0.0f;  // Row text size at scale 1.0; text sizes derive from it.
    float body_size = 0.0f; // body_ref * text_scale.
};

[[nodiscard]] MenuLayout compute_menu_layout(const MenuSettings& settings, float screen_w, float screen_h,
                                             bool show_filter) noexcept;

// Pure GTAVMenuBase-inspired menu state & ImDrawList canvas renderer.
// Zero standard ImGui windows or widgets — every pixel is drawn directly onto
// the transparent overlay draw list.
class MenuUi {
public:
    MenuUi();

    void set_settings(const MenuSettings& s) noexcept {
        const MenuSettings defaults{};
        MenuSettings clean = s;
        clean.theme = std::clamp(clean.theme, 0, static_cast<int>(ThemeId::Count) - 1);
        clean.width = std::isfinite(clean.width) ? std::clamp(clean.width, 0.18f, 0.30f) : defaults.width;
        clean.pos_x = std::isfinite(clean.pos_x) ? std::clamp(clean.pos_x, 0.01f, 0.75f) : defaults.pos_x;
        clean.pos_y = std::isfinite(clean.pos_y) ? std::clamp(clean.pos_y, 0.01f, 0.40f) : defaults.pos_y;
        clean.ui_scale = sanitize_ui_scale(clean.ui_scale);
        clean.font_scale = sanitize_font_scale(clean.font_scale);
        clean.menu_opacity = sanitize_menu_opacity(clean.menu_opacity);
        if (std::fabs(clean.ui_scale - settings_.ui_scale) > 0.001f ||
            std::fabs(clean.width - settings_.width) > 0.0005f ||
            std::fabs(clean.pos_x - settings_.pos_x) > 0.0005f ||
            std::fabs(clean.pos_y - settings_.pos_y) > 0.0005f) {
            last_menu_bounds_ = {};
            last_bounds_screen_w_ = 0.0f;
            last_bounds_screen_h_ = 0.0f;
        }
        settings_ = clean;
    }
    [[nodiscard]] MenuSettings settings() const noexcept { return settings_; }

    void set_open(bool open) noexcept;
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    void toggle_open() noexcept { set_open(!open_); }
    [[nodiscard]] bool has_visible_content(const HudState& hud) const noexcept;
    [[nodiscard]] MenuPanelBounds menu_panel_bounds(float screen_w, float screen_h) const noexcept;

    void push_toast(std::string message, double duration_sec = 2.6);
    void set_feedback_callback(std::function<void(MenuSoundEvent)> cb);

    // Navigation input actions (driven by Keyboard or Xbox XInput Gamepad).
    void nav_up();
    void nav_down();
    void nav_page_up();
    void nav_page_down();
    void nav_home();
    void nav_end();
    void nav_left();
    void nav_right();
    void nav_select();
    void nav_back();
    void nav_secondary();
    void mark_page_dirty() noexcept { page_dirty_.store(true, std::memory_order_release); }

    // Interactive catalog search / filter controls (activated via '/' or Ctrl+F or SearchTrigger row).
    void begin_filter();
    void end_filter(bool clear_query = false);
    void set_filter_text(std::string text);
    void filter_push_char(char ch);
    void filter_backspace();
    void clear_filter();
    [[nodiscard]] bool is_filter_active() const noexcept { return filter_active_ || text_input_active_; }
    [[nodiscard]] bool is_page_searchable() const noexcept;
    [[nodiscard]] const std::string& filter_text() const noexcept { return filter_text_; }
    [[nodiscard]] int filtered_row_count() const noexcept { return static_cast<int>(filtered_indices_.size()); }
    [[nodiscard]] const MenuRow* selected_row() const noexcept;

    // Interactive text-entry prompt (activated via RowKind::TextInput; shares keyboard capture
    // & game input suppression with filter mode via is_filter_active()/filter_push_char()).
    void begin_text_input(std::string prompt,
                          std::string initial_text,
                          std::function<void(const std::string&)> on_submit);
    void submit_text_input();
    void cancel_text_input();
    void text_input_push_char(char ch);
    void text_input_backspace();
    [[nodiscard]] bool is_text_input_active() const noexcept { return text_input_active_; }
    [[nodiscard]] const std::string& text_input_text() const noexcept { return text_input_text_; }
    [[nodiscard]] const std::string& text_input_prompt() const noexcept { return text_input_prompt_; }

    // Rebuilds the current page rows from the trainer builder before drawing.
    void set_page_builder(std::function<MenuPage(const std::string& menu_id)> builder);
    void reset_to_root();

    // Renders the menu + toast + optional speedometer + optional telemetry HUD onto ImDrawList.
    void render(ImDrawList* dl, float screen_w, float screen_h,
                ImFont* title_font, ImFont* body_font, ImFont* bold_font,
                const HudState& hud, float dt_sec);

    [[nodiscard]] const std::string& current_menu_id() const noexcept { return current_menu_id_; }
    [[nodiscard]] int selected_index() const noexcept { return selected_index_; }
    [[nodiscard]] std::string breadcrumb_text() const;
    [[nodiscard]] float current_fps() const noexcept { return smoothed_fps_; }

private:
    void ensure_page_loaded(bool force = true);
    void rebuild_filtered_indices();
    [[nodiscard]] bool is_selectable(int index) const noexcept;
    void clamp_selection();
    void enter_submenu(const std::string& target_id);
    void step_row_horizontal(int delta);
    void emit_feedback(MenuSoundEvent ev) noexcept;

    MenuSettings settings_{};
    bool open_ = false;
    std::string current_menu_id_ = "main";
    std::vector<std::string> nav_stack_;
    std::vector<std::string> nav_titles_;
    std::unordered_map<std::string, int> last_selected_;
    int selected_index_ = 0;
    int scroll_offset_ = 0;
    // Rows that currently fit the menu list viewport; recomputed every render from the
    // screen height, the panel chrome and the UI scale (never exceeds kMaxVisibleRows).
    int visible_rows_ = kMaxVisibleRows;
    float smooth_sel_y_ = -1.0f;
    float smooth_scroll_frac_ = -1.0f;
    float smoothed_fps_ = 0.0f;

    bool filter_active_ = false;
    std::string filter_text_;
    std::vector<int> filtered_indices_;
    std::vector<int> selectable_ordinals_;
    int selectable_total_ = 0;
    float filter_blink_sec_ = 0.0f;

    bool text_input_active_ = false;
    std::string text_input_prompt_;
    std::string text_input_text_;
    std::function<void(const std::string&)> text_input_submit_;

    std::function<MenuPage(const std::string&)> page_builder_;
    std::function<void(MenuSoundEvent)> feedback_cb_;
    MenuPage active_page_{};
    bool page_loaded_ = false;
    std::atomic<bool> page_dirty_{true};
    float page_refresh_accum_sec_ = 0.0f;

    std::string toast_text_;
    double toast_remaining_sec_ = 0.0;
    MenuPanelBounds last_menu_bounds_{};
    float last_bounds_screen_w_ = 0.0f;
    float last_bounds_screen_h_ = 0.0f;
};

} // namespace vise_menu
