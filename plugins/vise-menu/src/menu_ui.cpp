#include "menu_ui.hpp"

#include "input_nav.hpp"
#include "localization.hpp"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace vise_menu {

namespace {

constexpr int kAutoSearchableMinRows = 12;
constexpr std::size_t kLargePageRowThreshold = 128u;
constexpr float kLargePageRefreshIntervalSec = 0.35f;
constexpr std::size_t kMaxFilterTextLen = 48u;
constexpr std::size_t kMaxTextInputLen = 64u;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kHalfPi = 1.57079632679489661923f;

std::mutex g_toast_mutex;
std::mutex g_feedback_mutex;

struct ThemePalette {
    ImU32 header_tl;
    ImU32 header_tr;
    ImU32 header_bl;
    ImU32 header_br;
    ImU32 accent;
    ImU32 accent_dim;
    ImU32 footer_bg;
    ImU32 toggle_on;
    ImU32 toggle_on_sel;
};

ThemePalette palette_for(int theme_id) noexcept {
    switch (static_cast<ThemeId>(theme_id)) {
        case ThemeId::ViceDusk:
            return {
                IM_COL32(27, 53, 136, 250),   // #1B3588
                IM_COL32(68, 42, 140, 250),
                IM_COL32(114, 38, 126, 250),
                IM_COL32(140, 44, 126, 250),  // #8C2C7E
                IM_COL32(46, 232, 255, 255),  // Cyan accent
                IM_COL32(46, 232, 255, 110),
                IM_COL32(22, 13, 36, 242),
                IM_COL32(46, 232, 255, 255),
                IM_COL32(0, 124, 148, 255),
            };
        case ThemeId::Crimson:
            return {
                IM_COL32(186, 28, 42, 250),
                IM_COL32(148, 20, 32, 250),
                IM_COL32(102, 11, 20, 250),
                IM_COL32(72, 7, 13, 250),
                IM_COL32(255, 86, 102, 255),
                IM_COL32(255, 86, 102, 110),
                IM_COL32(34, 10, 14, 242),
                IM_COL32(52, 232, 142, 255),
                IM_COL32(13, 138, 78, 255),
            };
        case ThemeId::Emerald:
            return {
                IM_COL32(26, 145, 88, 250),
                IM_COL32(20, 118, 70, 250),
                IM_COL32(11, 80, 47, 250),
                IM_COL32(7, 56, 32, 250),
                IM_COL32(60, 232, 146, 255),
                IM_COL32(60, 232, 146, 110),
                IM_COL32(9, 30, 20, 242),
                IM_COL32(68, 242, 155, 255),
                IM_COL32(12, 125, 68, 255),
            };
        case ThemeId::Midnight:
            return {
                IM_COL32(36, 40, 50, 252),
                IM_COL32(26, 30, 38, 252),
                IM_COL32(16, 19, 25, 252),
                IM_COL32(10, 12, 16, 252),
                IM_COL32(240, 194, 84, 255),
                IM_COL32(240, 194, 84, 110),
                IM_COL32(13, 15, 20, 246),
                IM_COL32(240, 194, 84, 255),
                IM_COL32(158, 115, 18, 255),
            };
        case ThemeId::ClassicBlue:
        default:
            return {
                IM_COL32(26, 84, 184, 250),   // #1A54B8
                IM_COL32(22, 72, 164, 250),
                IM_COL32(13, 53, 128, 250),   // #0D3580
                IM_COL32(9, 38, 98, 250),
                IM_COL32(78, 158, 255, 255),
                IM_COL32(78, 158, 255, 115),
                IM_COL32(9, 20, 38, 242),
                IM_COL32(46, 230, 138, 255),
                IM_COL32(13, 138, 78, 255),
            };
    }
}

float snap_px(float v) noexcept {
    return std::floor(v + 0.5f);
}

ImU32 scale_alpha(ImU32 col, float factor) noexcept {
    const float clamped = std::clamp(factor, 0.0f, 1.0f);
    const unsigned int a = static_cast<unsigned int>((col >> IM_COL32_A_SHIFT) & 0xFFu);
    const unsigned int na = static_cast<unsigned int>(std::round(static_cast<float>(a) * clamped));
    return (col & ~(0xFFu << IM_COL32_A_SHIFT)) | ((na & 0xFFu) << IM_COL32_A_SHIFT);
}

std::string to_upper_ascii(const std::string& input) {
    std::string out = input;
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

bool contains_icase_ascii(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    for (std::size_t i = 0u; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0u; j < needle.size(); ++j) {
            const auto a = static_cast<unsigned char>(haystack[i + j]);
            const auto b = static_cast<unsigned char>(needle[j]);
            if (std::tolower(a) != std::tolower(b)) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

std::string sanitize_printable_ascii(std::string_view raw, std::size_t max_len) {
    std::string out;
    out.reserve(std::min<std::size_t>(raw.size(), max_len));
    for (char c : raw) {
        const auto uc = static_cast<unsigned char>(c);
        if (uc >= 0x20u && uc <= 0x7Eu) {
            out.push_back(c);
            if (out.size() >= max_len) {
                break;
            }
        }
    }
    return out;
}

std::string sanitize_filter_query(std::string_view raw) {
    return sanitize_printable_ascii(raw, kMaxFilterTextLen);
}

// Fast-path UTF-8 display text resolver: pure ASCII strings return text.c_str() with
// zero allocation. When non-ASCII UTF-8 punctuation (em-dash, en-dash, smart quotes,
// ellipsis) is present and missing from the active font atlas (e.g. fallback ProggyClean),
// replaces it with clean ASCII equivalents instead of rendering ImGui's '?' fallback glyph.
const char* resolve_display_text(const std::string& text, ImFont* font, std::string& scratch) {
    bool has_non_ascii = false;
    for (unsigned char c : text) {
        if (c >= 0x80u) {
            has_non_ascii = true;
            break;
        }
    }
    if (!has_non_ascii) {
        return text.c_str();
    }
    scratch.clear();
    scratch.reserve(text.size());
    const std::size_t len = text.size();
    for (std::size_t i = 0u; i < len;) {
        const unsigned char b0 = static_cast<unsigned char>(text[i]);
        if (b0 < 0x80u) {
            scratch.push_back(text[i++]);
            continue;
        }
        std::uint32_t cp = 0u;
        std::size_t seq_len = 1u;
        if ((b0 & 0xE0u) == 0xC0u && i + 1u < len) {
            cp = (static_cast<std::uint32_t>(b0 & 0x1Fu) << 6) |
                 static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 1u]) & 0x3Fu);
            seq_len = 2u;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2u < len) {
            cp = (static_cast<std::uint32_t>(b0 & 0x0Fu) << 12) |
                 (static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 1u]) & 0x3Fu) << 6) |
                 static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 2u]) & 0x3Fu);
            seq_len = 3u;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3u < len) {
            cp = (static_cast<std::uint32_t>(b0 & 0x07u) << 18) |
                 (static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 1u]) & 0x3Fu) << 12) |
                 (static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 2u]) & 0x3Fu) << 6) |
                 static_cast<std::uint32_t>(static_cast<unsigned char>(text[i + 3u]) & 0x3Fu);
            seq_len = 4u;
        }

        const bool has_glyph = (font != nullptr) && (cp != 0u) && (cp <= 0xFFFFu) &&
                               (font->FindGlyphNoFallback(static_cast<ImWchar>(cp)) != nullptr);
        if (has_glyph) {
            scratch.append(text, i, seq_len);
        } else {
            switch (cp) {
                case 0x2013u: // en-dash
                case 0x2014u: // em-dash
                case 0x2212u: // minus sign
                    scratch.push_back('-');
                    break;
                case 0x2018u: // left single quote
                case 0x2019u: // right single quote
                    scratch.push_back('\'');
                    break;
                case 0x201Cu: // left double quote
                case 0x201Du: // right double quote
                    scratch.push_back('"');
                    break;
                case 0x2026u: // ellipsis
                    scratch.append("...");
                    break;
                case 0x2022u: // bullet
                    scratch.push_back('*');
                    break;
                case 0x00A0u: // non-breaking space
                    scratch.push_back(' ');
                    break;
                default:
                    if (cp != 0u) {
                        scratch.append(text, i, seq_len);
                    }
                    break;
            }
        }
        i += seq_len;
    }
    return scratch.c_str();
}

std::string compact_crumb_label(const std::string& menu_id, const std::string& subtitle) {
    if (menu_id == "main") {
        return "MAIN";
    }
    std::string s = subtitle.empty() ? menu_id : subtitle;
    // Strip trailing parenthetical counters such as "VEHICLE SPAWNER (110)" -> "VEHICLE SPAWNER".
    const size_t paren = s.rfind(" (");
    if (paren != std::string::npos && paren > 2u && !s.empty() && s.back() == ')') {
        s.erase(paren);
    }
    s = to_upper_ascii(s);
    constexpr std::string_view kMenuSuffix = " MENU";
    if (s.size() > kMenuSuffix.size() &&
        s.compare(s.size() - kMenuSuffix.size(), kMenuSuffix.size(), kMenuSuffix) == 0) {
        s.erase(s.size() - kMenuSuffix.size());
    }
    return s;
}

std::string format_float_value(const MenuRow& row) {
    if (!row.right_text.empty()) {
        return row.right_text;
    }
    const char* fmt = row.float_fmt.empty() ? "%.1f" : row.float_fmt.c_str();
    char buf[64]{};
    const int written = std::snprintf(buf, sizeof(buf), fmt, static_cast<double>(row.float_val));
    if (written <= 0) {
        std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(row.float_val));
    }
    return std::string(buf);
}

void draw_drop_shadow(ImDrawList* dl, ImVec2 min_p, ImVec2 max_p, float rounding = 0.0f) {
    dl->AddRectFilled(
        ImVec2(min_p.x - 1.0f, min_p.y + 1.0f),
        ImVec2(max_p.x + 2.0f, max_p.y + 3.0f),
        IM_COL32(0, 0, 0, 72),
        rounding);
    dl->AddRectFilled(
        ImVec2(min_p.x - 3.0f, min_p.y + 3.0f),
        ImVec2(max_p.x + 5.0f, max_p.y + 6.0f),
        IM_COL32(0, 0, 0, 36),
        rounding);
}

// Draws a crisp 5-pointed filled star using 5 convex triangles around center.
void draw_filled_star(ImDrawList* dl, float cx, float cy, float outer_r, ImU32 col) {
    const float inner_r = outer_r * 0.43f;
    std::array<ImVec2, 10> pts{};
    for (size_t i = 0; i < 10; ++i) {
        const float angle = -kHalfPi + static_cast<float>(i) * (kTwoPi / 10.0f);
        const float r = ((i & 1u) == 0u) ? outer_r : inner_r;
        pts[i] = ImVec2(cx + std::cos(angle) * r, cy + std::sin(angle) * r);
    }
    const ImVec2 center(cx, cy);
    for (size_t i = 0; i < 10; ++i) {
        dl->AddTriangleFilled(center, pts[i], pts[(i + 1u) % 10u], col);
    }
}

void draw_double_chevron_right(ImDrawList* dl, float right_x, float center_y, float size, ImU32 col) {
    const float h = size * 0.45f;
    const float w = size * 0.40f;
    const float gap = size * 0.42f;
    const float thickness = 1.65f;

    const float x2_tip = right_x;
    const ImVec2 p2[3] = {
        ImVec2(x2_tip - w, center_y - h),
        ImVec2(x2_tip, center_y),
        ImVec2(x2_tip - w, center_y + h),
    };
    dl->AddPolyline(p2, 3, col, ImDrawFlags_None, thickness);

    const float x1_tip = right_x - gap;
    const ImVec2 p1[3] = {
        ImVec2(x1_tip - w, center_y - h),
        ImVec2(x1_tip, center_y),
        ImVec2(x1_tip - w, center_y + h),
    };
    dl->AddPolyline(p1, 3, col, ImDrawFlags_None, thickness);
}

void draw_up_down_chevrons(ImDrawList* dl, float center_x, float center_y,
                           ImU32 up_col, ImU32 down_col) {
    const float w = 4.6f;
    const float h = 3.4f;
    const float gap = 1.8f;
    const float thickness = 1.6f;

    const ImVec2 up[3] = {
        ImVec2(center_x - w, center_y - gap),
        ImVec2(center_x, center_y - gap - h),
        ImVec2(center_x + w, center_y - gap),
    };
    dl->AddPolyline(up, 3, up_col, ImDrawFlags_None, thickness);

    const ImVec2 dn[3] = {
        ImVec2(center_x - w, center_y + gap),
        ImVec2(center_x, center_y + gap + h),
        ImVec2(center_x + w, center_y + gap),
    };
    dl->AddPolyline(dn, 3, down_col, ImDrawFlags_None, thickness);
}

void draw_slider_value(ImDrawList* dl, ImFont* font, float font_size,
                       float right_x, float row_center_y,
                       const std::string& val_text, bool selected, const ThemePalette& pal) {
    const float arrow_w = 4.2f;
    const float arrow_h = 3.8f;
    const float arrow_pad = 7.0f;
    const float thickness = 1.5f;

    const ImVec2 text_sz = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, val_text.c_str());
    const float right_arrow_tip = right_x;
    const float text_x = snap_px(right_arrow_tip - arrow_w - arrow_pad - text_sz.x);
    const float text_y = snap_px(row_center_y - text_sz.y * 0.5f);
    const float left_arrow_tip = text_x - arrow_pad - arrow_w;

    const ImU32 arrow_col = selected ? IM_COL32(20, 28, 40, 220) : pal.accent;
    const ImU32 text_col = selected ? IM_COL32(11, 14, 20, 255) : IM_COL32(236, 241, 248, 245);

    const ImVec2 left_pts[3] = {
        ImVec2(left_arrow_tip + arrow_w, row_center_y - arrow_h),
        ImVec2(left_arrow_tip, row_center_y),
        ImVec2(left_arrow_tip + arrow_w, row_center_y + arrow_h),
    };
    dl->AddPolyline(left_pts, 3, arrow_col, ImDrawFlags_None, thickness);

    dl->AddText(font, font_size, ImVec2(text_x, text_y), text_col, val_text.c_str());

    const ImVec2 right_pts[3] = {
        ImVec2(right_arrow_tip - arrow_w, row_center_y - arrow_h),
        ImVec2(right_arrow_tip, row_center_y),
        ImVec2(right_arrow_tip - arrow_w, row_center_y + arrow_h),
    };
    dl->AddPolyline(right_pts, 3, arrow_col, ImDrawFlags_None, thickness);
}

void draw_toggle_pill(ImDrawList* dl, ImFont* bold_font, float font_size,
                      float right_x, float row_center_y,
                      bool enabled, bool selected, const ThemePalette& pal,
                      float ui_scale = 1.0f) {
    const float pill_w = snap_px(38.0f * ui_scale);
    const float pill_h = snap_px(17.0f * ui_scale);
    const float x1 = snap_px(right_x);
    const float x0 = x1 - pill_w;
    const float y0 = snap_px(row_center_y - pill_h * 0.5f);
    const float y1 = y0 + pill_h;
    const float rounding = 3.0f;

    ImU32 fill_col = 0;
    ImU32 border_col = 0;
    ImU32 txt_col = 0;
    std::string toggle_scratch;
    const char* label_en = enabled ? "ON" : "OFF";
    const char* label = zh::localize(label_en, toggle_scratch);
    if (label == nullptr) {
        label = label_en;
    }

    if (enabled) {
        if (selected) {
            fill_col = pal.toggle_on_sel;
            border_col = pal.toggle_on_sel;
            txt_col = IM_COL32(255, 255, 255, 255);
        } else {
            fill_col = scale_alpha(pal.toggle_on, 0.16f);
            border_col = scale_alpha(pal.toggle_on, 0.85f);
            txt_col = pal.toggle_on;
        }
    } else {
        if (selected) {
            fill_col = IM_COL32(15, 23, 42, 24);
            border_col = IM_COL32(15, 23, 42, 96);
            txt_col = IM_COL32(62, 74, 92, 255);
        } else {
            fill_col = IM_COL32(255, 255, 255, 14);
            border_col = IM_COL32(148, 163, 184, 90);
            txt_col = IM_COL32(142, 156, 176, 225);
        }
    }

    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), fill_col, rounding);
    dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), border_col, rounding, ImDrawFlags_None, 1.0f);

    const float tag_size = std::max(10.5f, font_size * 0.72f);
    const ImVec2 sz = bold_font->CalcTextSizeA(tag_size, FLT_MAX, 0.0f, label);
    const float tx = snap_px(x0 + (pill_w - sz.x) * 0.5f);
    const float ty = snap_px(y0 + (pill_h - sz.y) * 0.5f);
    dl->AddText(bold_font, tag_size, ImVec2(tx, ty), txt_col, label);
}

std::string format_rpm_label(float rpm_value) {
    const int rpm_int = static_cast<int>(std::round(std::clamp(rpm_value, 0.0f, 30000.0f)));
    char buf[32]{};
    if (rpm_int >= 1000) {
        std::snprintf(buf, sizeof(buf), "%d,%03d RPM", rpm_int / 1000, rpm_int % 1000);
    } else {
        std::snprintf(buf, sizeof(buf), "%d RPM", rpm_int);
    }
    return buf;
}

void draw_speedometer(ImDrawList* dl, float screen_w, float screen_h,
                      ImFont* bold_font,
                      const HudState& hud, const ThemePalette& pal,
                      float ui_scale = 1.0f,
                      float bg_opacity = kMenuOpacityDefault) {
    if (!hud.show_speedometer || !hud.in_vehicle) {
        return;
    }

    const float panel_alpha = sanitize_menu_opacity(bg_opacity);
    const bool has_rpm = std::isfinite(hud.engine_rpm) && hud.engine_rpm >= 0.0f;
    const float rpm_val = has_rpm ? std::clamp(hud.engine_rpm, 0.0f, 30000.0f) : 0.0f;

    const float base_scale = std::clamp(screen_h / 1080.0f, 0.72f, 1.35f);
    const float scale = std::clamp(base_scale * sanitize_ui_scale(ui_scale), 0.65f, 6.75f);
    const float box_w = snap_px(196.0f * scale);
    const float box_h = snap_px((has_rpm ? 94.0f : 76.0f) * scale);
    const float margin_x = snap_px(28.0f * scale);
    const float margin_y = snap_px(28.0f * scale);

    const float x1 = screen_w - margin_x;
    const float x0 = x1 - box_w;
    const float y1 = screen_h - margin_y;
    const float y0 = y1 - box_h;

    draw_drop_shadow(dl, ImVec2(x0, y0), ImVec2(x1, y1), 3.0f);

    // Dark translucent gradient panel
    dl->AddRectFilledMultiColor(
        ImVec2(x0, y0), ImVec2(x1, y1),
        scale_alpha(IM_COL32(14, 21, 34, 226), panel_alpha),
        scale_alpha(IM_COL32(14, 21, 34, 226), panel_alpha),
        scale_alpha(IM_COL32(8, 12, 20, 240), panel_alpha),
        scale_alpha(IM_COL32(8, 12, 20, 240), panel_alpha));
    dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(255, 255, 255, 26), 0.0f, ImDrawFlags_None, 1.0f);

    // Top theme accent hairline
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y0 + 2.0f), pal.accent);

    const float kmh = std::isfinite(hud.speed_kmh) ? std::clamp(hud.speed_kmh, 0.0f, 9999.0f) : 0.0f;
    const float display_speed = hud.use_mph ? (kmh * 0.621371f) : kmh;
    const int speed_int = static_cast<int>(std::round(display_speed));

    char speed_buf[16]{};
    std::snprintf(speed_buf, sizeof(speed_buf), "%d", speed_int);
    const std::string unit = zh::localize_copy(hud.use_mph ? "MPH" : "KM/H");
    const std::string speed_lbl = zh::localize_copy("SPEED");

    const float num_size = std::clamp(44.0f * scale, 31.0f, 54.0f);
    const float unit_size = std::clamp(14.5f * scale, 11.5f, 19.0f);
    const float label_size = std::clamp(11.5f * scale, 9.5f, 14.0f);
    const float pad_x = snap_px(14.0f * scale);

    const ImVec2 num_sz = bold_font->CalcTextSizeA(num_size, FLT_MAX, 0.0f, speed_buf);
    const ImVec2 unit_sz = bold_font->CalcTextSizeA(unit_size, FLT_MAX, 0.0f, unit.c_str());

    const float num_y = snap_px(y0 + (has_rpm ? 14.0f : 7.0f) * scale);
    const float baseline_y = snap_px(num_y + num_sz.y);
    const float unit_x = snap_px(x1 - pad_x - unit_sz.x);
    const float unit_y = snap_px(baseline_y - unit_sz.y - 4.0f * scale);
    const float num_x = snap_px(std::max(x0 + pad_x, unit_x - 8.0f * scale - num_sz.x));

    dl->AddText(bold_font, label_size, ImVec2(x0 + pad_x, snap_px(y0 + 10.0f * scale)),
                IM_COL32(148, 163, 184, 180), speed_lbl.c_str());

    // Subtle Engine RPM pill (live GET_VEHICLE_ENVEFF_SCALE powertrain readout)
    if (has_rpm) {
        const std::string rpm_text = format_rpm_label(rpm_val);
        const float rpm_font_sz = std::clamp(11.0f * scale, 9.0f, 13.5f);
        const ImVec2 rpm_sz = bold_font->CalcTextSizeA(rpm_font_sz, FLT_MAX, 0.0f, rpm_text.c_str());
        const float pill_pad_x = snap_px(6.0f * scale);
        const float pill_h = snap_px(16.0f * scale);
        const float pill_w = snap_px(rpm_sz.x + pill_pad_x * 2.0f);
        const float px1 = snap_px(x1 - pad_x);
        const float px0 = px1 - pill_w;
        const float py0 = snap_px(y0 + 7.5f * scale);
        const float py1 = py0 + pill_h;

        const float rpm_ratio = std::clamp(rpm_val / 9000.0f, 0.0f, 1.0f);
        const ImU32 rpm_accent = (rpm_ratio > 0.85f)
            ? IM_COL32(255, 92, 92, 255)
            : (rpm_ratio > 0.65f ? IM_COL32(255, 198, 72, 255) : pal.accent);

        dl->AddRectFilled(ImVec2(px0, py0), ImVec2(px1, py1), scale_alpha(rpm_accent, 0.16f), 3.0f);
        dl->AddRect(ImVec2(px0, py0), ImVec2(px1, py1), scale_alpha(rpm_accent, 0.72f), 3.0f, ImDrawFlags_None, 1.0f);
        dl->AddText(bold_font, rpm_font_sz,
                    ImVec2(snap_px(px0 + (pill_w - rpm_sz.x) * 0.5f),
                           snap_px(py0 + (pill_h - rpm_sz.y) * 0.5f)),
                    rpm_accent, rpm_text.c_str());
    }

    // Subtle drop shadow under digits
    dl->AddText(bold_font, num_size, ImVec2(num_x + 1.0f, num_y + 1.0f), IM_COL32(0, 0, 0, 145), speed_buf);
    dl->AddText(bold_font, num_size, ImVec2(num_x, num_y), IM_COL32(246, 249, 255, 255), speed_buf);
    dl->AddText(bold_font, unit_size, ImVec2(unit_x, unit_y), pal.accent, unit.c_str());

    // Sleek speed bar + optional tachometer RPM line directly underneath
    const float bar_h = std::max(4.0f, snap_px(4.5f * scale));
    const float tach_h = has_rpm ? std::max(2.5f, snap_px(2.5f * scale)) : 0.0f;
    const float tach_gap = has_rpm ? snap_px(4.0f * scale) : 0.0f;
    const float bar_x0 = x0 + pad_x;
    const float bar_x1 = x1 - pad_x;
    const float tach_y1 = y1 - snap_px(9.0f * scale);
    const float tach_y0 = tach_y1 - tach_h;
    const float bar_y1 = has_rpm ? (tach_y0 - tach_gap) : (y1 - snap_px(10.0f * scale));
    const float bar_y0 = bar_y1 - bar_h;
    const float ratio = std::clamp(kmh / 300.0f, 0.0f, 1.0f);

    dl->AddRectFilled(ImVec2(bar_x0, bar_y0), ImVec2(bar_x1, bar_y1), IM_COL32(255, 255, 255, 28), 1.5f);
    if (ratio > 0.005f) {
        const float fill_x1 = bar_x0 + (bar_x1 - bar_x0) * ratio;
        const ImU32 high_col = (ratio > 0.78f)
            ? IM_COL32(255, 92, 92, 255)
            : (ratio > 0.50f ? IM_COL32(255, 198, 72, 255) : pal.accent);
        dl->AddRectFilledMultiColor(
            ImVec2(bar_x0, bar_y0), ImVec2(fill_x1, bar_y1),
            pal.accent, high_col, high_col, pal.accent);
    }

    if (has_rpm) {
        const float rpm_ratio = std::clamp(rpm_val / 9000.0f, 0.0f, 1.0f);
        dl->AddRectFilled(ImVec2(bar_x0, tach_y0), ImVec2(bar_x1, tach_y1), IM_COL32(255, 255, 255, 20), 1.0f);
        if (rpm_ratio > 0.005f) {
            const float tach_fill_x1 = bar_x0 + (bar_x1 - bar_x0) * rpm_ratio;
            const ImU32 tach_col = (rpm_ratio > 0.85f)
                ? IM_COL32(255, 84, 84, 255)
                : (rpm_ratio > 0.65f ? IM_COL32(255, 194, 68, 255) : scale_alpha(pal.accent, 0.90f));
            dl->AddRectFilledMultiColor(
                ImVec2(bar_x0, tach_y0), ImVec2(tach_fill_x1, tach_y1),
                scale_alpha(pal.accent, 0.75f), tach_col, tach_col, scale_alpha(pal.accent, 0.75f));
        }
    }
}

void draw_telemetry_hud(ImDrawList* dl, float screen_w, float screen_h,
                        ImFont* body_font, ImFont* bold_font,
                        const HudState& hud, float fps_value,
                        bool menu_open, float menu_x, float menu_y, float menu_w,
                        const ThemePalette& pal,
                        float ui_scale = 1.0f,
                        float bg_opacity = kMenuOpacityDefault) {
    const float panel_alpha = sanitize_menu_opacity(bg_opacity);
    const float base_scale = std::clamp(screen_h / 1080.0f, 0.72f, 1.35f);
    const float scale = std::clamp(base_scale * sanitize_ui_scale(ui_scale), 0.65f, 6.75f);
    const float label_sz = std::clamp(11.0f * scale, 9.5f, 20.0f);
    const float val_sz = std::clamp(14.5f * scale, 12.0f, 26.0f);
    const float pad_x = snap_px(12.0f * scale);
    const float seg_gap = snap_px(11.0f * scale);
    const float bar_h = snap_px(32.0f * scale);
    const float margin_x = snap_px(24.0f * scale);
    const float margin_y = snap_px(20.0f * scale);

    const float px = std::isfinite(hud.player_x) ? std::clamp(hud.player_x, -99999.0f, 99999.0f) : 0.0f;
    const float py = std::isfinite(hud.player_y) ? std::clamp(hud.player_y, -99999.0f, 99999.0f) : 0.0f;
    const float pz = std::isfinite(hud.player_z) ? std::clamp(hud.player_z, -99999.0f, 99999.0f) : 0.0f;

    char coords_buf[64]{};
    std::snprintf(coords_buf, sizeof(coords_buf), "%.1f, %.1f, %.1f",
                  static_cast<double>(px), static_cast<double>(py), static_cast<double>(pz));

    float norm_hdg = std::isfinite(hud.heading_deg) ? std::fmod(hud.heading_deg, 360.0f) : 0.0f;
    if (norm_hdg < 0.0f) {
        norm_hdg += 360.0f;
    }
    int hdg_deg_int = static_cast<int>(std::round(norm_hdg)) % 360;
    if (hdg_deg_int < 0) {
        hdg_deg_int += 360;
    }
    const char* cardinal = cardinal_from_heading_deg(norm_hdg);
    char compass_buf[24]{};
    std::snprintf(compass_buf, sizeof(compass_buf), "%s %03d", cardinal, hdg_deg_int);

    const int ch = std::clamp(hud.clock_hour, 0, 23);
    const int cm = std::clamp(hud.clock_min, 0, 59);
    char clock_buf[16]{};
    std::snprintf(clock_buf, sizeof(clock_buf), "%02d:%02d", ch, cm);

    const int wanted = std::clamp(hud.wanted_level, 0, 6);

    const float safe_fps = std::isfinite(fps_value) ? std::clamp(fps_value, 0.0f, 999.0f) : 0.0f;
    const int fps_int = static_cast<int>(std::round(safe_fps));
    char fps_buf[16]{};
    std::snprintf(fps_buf, sizeof(fps_buf), "%d", fps_int);

    const bool has_protag = !hud.protagonist_name.empty();
    std::string protag_text;
    if (has_protag) {
        protag_text = to_upper_ascii(hud.protagonist_name.substr(0, 16u));
    }

    const bool has_zone = !hud.zone_name.empty();
    std::string zone_text;
    if (has_zone) {
        zone_text = hud.zone_name.substr(0, 18u);
    }

    const ImVec2 protag_lbl_sz = has_protag
        ? bold_font->CalcTextSizeA(label_sz, FLT_MAX, 0.0f, protag_text.c_str())
        : ImVec2(0.0f, 0.0f);
    const std::string area_lbl = zh::localize_copy("AREA");
    const ImVec2 zone_lbl_sz = has_zone
        ? bold_font->CalcTextSizeA(label_sz, FLT_MAX, 0.0f, area_lbl.c_str())
        : ImVec2(0.0f, 0.0f);
    const ImVec2 zone_val_sz = has_zone
        ? body_font->CalcTextSizeA(val_sz, FLT_MAX, 0.0f, zone_text.c_str())
        : ImVec2(0.0f, 0.0f);
    const std::string xyz_lbl = zh::localize_copy("XYZ");
    const std::string hdg_lbl = zh::localize_copy("HDG");
    const std::string clk_lbl = zh::localize_copy("TIME");
    std::string mode_pill_scratch;
    const char* mode_pill_en = hud.freecam_active ? "FREECAM" : "NOCLIP";
    const char* mode_pill_label = zh::localize(mode_pill_en, mode_pill_scratch);
    if (mode_pill_label == nullptr) {
        mode_pill_label = mode_pill_en;
    }
    const std::string fps_lbl = zh::localize_copy("FPS");
    const ImVec2 xyz_lbl_sz = bold_font->CalcTextSizeA(label_sz, FLT_MAX, 0.0f, xyz_lbl.c_str());
    const ImVec2 xyz_val_sz = body_font->CalcTextSizeA(val_sz, FLT_MAX, 0.0f, coords_buf);
    const ImVec2 hdg_lbl_sz = bold_font->CalcTextSizeA(label_sz, FLT_MAX, 0.0f, hdg_lbl.c_str());
    const ImVec2 hdg_val_sz = bold_font->CalcTextSizeA(val_sz, FLT_MAX, 0.0f, compass_buf);
    const ImVec2 clk_lbl_sz = bold_font->CalcTextSizeA(label_sz, FLT_MAX, 0.0f, clk_lbl.c_str());
    const ImVec2 clk_val_sz = bold_font->CalcTextSizeA(val_sz, FLT_MAX, 0.0f, clock_buf);
    const ImVec2 nc_lbl_sz  = bold_font->CalcTextSizeA(label_sz, FLT_MAX, 0.0f, mode_pill_label);
    const ImVec2 fps_lbl_sz = bold_font->CalcTextSizeA(label_sz, FLT_MAX, 0.0f, fps_lbl.c_str());
    const ImVec2 fps_val_sz = bold_font->CalcTextSizeA(val_sz, FLT_MAX, 0.0f, fps_buf);

    const float star_r = std::clamp(5.4f * scale, 4.2f, 7.0f);
    const float star_step = star_r * 2.35f;
    const float stars_w = star_step * 5.0f + star_r * 2.0f;
    const float pill_h = snap_px(18.0f * scale);
    const float protag_pill_w = has_protag ? snap_px(protag_lbl_sz.x + 12.0f * scale) : 0.0f;
    const float nc_pill_w = snap_px(nc_lbl_sz.x + 12.0f * scale);
    const float nc_pill_h = pill_h;
    const float inner_gap = snap_px(5.0f * scale);

    const float seg0_w = has_protag ? (protag_pill_w + seg_gap * 2.0f) : 0.0f;
    const float seg_zone_w = has_zone ? (zone_lbl_sz.x + inner_gap + zone_val_sz.x + seg_gap * 2.0f) : 0.0f;
    const float seg1_w = xyz_lbl_sz.x + inner_gap + xyz_val_sz.x;
    const float seg_hdg_w = hdg_lbl_sz.x + inner_gap + hdg_val_sz.x;
    const float seg2_w = clk_lbl_sz.x + inner_gap + clk_val_sz.x;
    const float seg3_w = stars_w;
    const float seg4_w = nc_pill_w;
    const float seg5_w = fps_lbl_sz.x + inner_gap + fps_val_sz.x;

    const float total_w = snap_px(
        pad_x * 2.0f + seg0_w + seg_zone_w + seg1_w + seg_hdg_w + seg2_w + seg3_w + seg4_w + seg5_w + seg_gap * 10.0f);

    float x1 = snap_px(screen_w - margin_x);
    float x0 = snap_px(std::max(8.0f, x1 - total_w));
    const float y0 = margin_y;
    const float y1 = y0 + bar_h;

    // Avoid overlapping the menu when the user docks the menu on the top-right.
    if (menu_open && (menu_x + menu_w > x0 - 12.0f) && (menu_y < y1 + 12.0f) &&
        (menu_x > total_w + 24.0f)) {
        x0 = margin_x;
        x1 = x0 + total_w;
    }

    draw_drop_shadow(dl, ImVec2(x0, y0), ImVec2(x1, y1), 3.0f);

    dl->AddRectFilledMultiColor(
        ImVec2(x0, y0), ImVec2(x1, y1),
        scale_alpha(IM_COL32(14, 21, 34, 226), panel_alpha),
        scale_alpha(IM_COL32(14, 21, 34, 226), panel_alpha),
        scale_alpha(IM_COL32(8, 12, 20, 240), panel_alpha),
        scale_alpha(IM_COL32(8, 12, 20, 240), panel_alpha));
    dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(255, 255, 255, 26), 0.0f, ImDrawFlags_None, 1.0f);

    // Top 2px theme accent hairline matching all 5 themes
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y0 + 2.0f), pal.accent);

    const float cy = y0 + bar_h * 0.5f + 0.5f;
    float cx = x0 + pad_x;

    auto draw_divider = [&]() {
        cx += seg_gap;
        dl->AddLine(
            ImVec2(snap_px(cx), y0 + 7.0f * scale),
            ImVec2(snap_px(cx), y1 - 6.0f * scale),
            IM_COL32(255, 255, 255, 26), 1.0f);
        cx += seg_gap;
    };

    // 0. Optional Protagonist Badge (Jason / Lucia)
    if (has_protag) {
        const float p_y0 = snap_px(cy - pill_h * 0.5f);
        const float p_y1 = p_y0 + pill_h;
        dl->AddRectFilled(ImVec2(snap_px(cx), p_y0), ImVec2(snap_px(cx + protag_pill_w), p_y1),
                          scale_alpha(pal.accent, 0.22f), 3.0f);
        dl->AddRect(ImVec2(snap_px(cx), p_y0), ImVec2(snap_px(cx + protag_pill_w), p_y1),
                    scale_alpha(pal.accent, 0.90f), 3.0f, ImDrawFlags_None, 1.0f);
        dl->AddText(bold_font, label_sz,
                    ImVec2(snap_px(cx + (protag_pill_w - protag_lbl_sz.x) * 0.5f),
                           snap_px(p_y0 + (pill_h - protag_lbl_sz.y) * 0.5f)),
                    pal.accent, protag_text.c_str());
        cx += protag_pill_w;
        draw_divider();
    }

    // 0b. Optional Live Leonida Zone / Area Name
    if (has_zone) {
        dl->AddText(bold_font, label_sz, ImVec2(snap_px(cx), snap_px(cy - zone_lbl_sz.y * 0.5f)),
                    IM_COL32(148, 163, 184, 205), area_lbl.c_str());
        cx += zone_lbl_sz.x + inner_gap;
        dl->AddText(body_font, val_sz, ImVec2(snap_px(cx), snap_px(cy - zone_val_sz.y * 0.5f)),
                    IM_COL32(236, 242, 250, 248), zone_text.c_str());
        cx += zone_val_sz.x;
        draw_divider();
    }

    // 1. Live Coordinates (X, Y, Z)
    dl->AddText(bold_font, label_sz, ImVec2(snap_px(cx), snap_px(cy - xyz_lbl_sz.y * 0.5f)), pal.accent, xyz_lbl.c_str());
    cx += xyz_lbl_sz.x + inner_gap;
    dl->AddText(body_font, val_sz, ImVec2(snap_px(cx), snap_px(cy - xyz_val_sz.y * 0.5f)),
                IM_COL32(236, 242, 250, 248), coords_buf);
    cx += xyz_val_sz.x;

    draw_divider();

    // 1b. 8-Point Compass Cardinal + Heading Degrees
    dl->AddText(bold_font, label_sz, ImVec2(snap_px(cx), snap_px(cy - hdg_lbl_sz.y * 0.5f)),
                IM_COL32(148, 163, 184, 205), hdg_lbl.c_str());
    cx += hdg_lbl_sz.x + inner_gap;
    dl->AddText(bold_font, val_sz, ImVec2(snap_px(cx), snap_px(cy - hdg_val_sz.y * 0.5f)),
                pal.accent, compass_buf);
    cx += hdg_val_sz.x;

    draw_divider();

    // 2. In-Game Clock
    dl->AddText(bold_font, label_sz, ImVec2(snap_px(cx), snap_px(cy - clk_lbl_sz.y * 0.5f)),
                IM_COL32(148, 163, 184, 205), clk_lbl.c_str());
    cx += clk_lbl_sz.x + inner_gap;
    dl->AddText(bold_font, val_sz, ImVec2(snap_px(cx), snap_px(cy - clk_val_sz.y * 0.5f)),
                IM_COL32(242, 246, 252, 250), clock_buf);
    cx += clk_val_sz.x;

    draw_divider();

    // 3. Wanted Stars (6 crisp vector stars matching 1.0.2.1 eWantedLevel 0..6)
    for (int i = 0; i < 6; ++i) {
        const float sx = cx + star_r + static_cast<float>(i) * star_step;
        const ImU32 scol = (i < wanted)
            ? IM_COL32(255, 206, 68, 255)
            : IM_COL32(148, 163, 184, 58);
        draw_filled_star(dl, sx, cy, star_r, scol);
    }
    cx += stars_w;

    draw_divider();

    // 4. Freecam / Noclip Indicator Pill
    const float nc_y0 = snap_px(cy - nc_pill_h * 0.5f);
    const float nc_y1 = nc_y0 + nc_pill_h;
    const bool mode_active = hud.freecam_active || hud.noclip_active;
    const ImU32 mode_accent = hud.freecam_active ? pal.accent : pal.toggle_on;
    const ImU32 nc_fill = mode_active ? scale_alpha(mode_accent, 0.22f) : IM_COL32(255, 255, 255, 10);
    const ImU32 nc_border = mode_active ? scale_alpha(mode_accent, 0.90f) : IM_COL32(148, 163, 184, 65);
    const ImU32 nc_txt = mode_active ? mode_accent : IM_COL32(138, 152, 174, 175);
    dl->AddRectFilled(ImVec2(snap_px(cx), nc_y0), ImVec2(snap_px(cx + nc_pill_w), nc_y1), nc_fill, 3.0f);
    dl->AddRect(ImVec2(snap_px(cx), nc_y0), ImVec2(snap_px(cx + nc_pill_w), nc_y1), nc_border, 3.0f, ImDrawFlags_None, 1.0f);
    dl->AddText(bold_font, label_sz,
                ImVec2(snap_px(cx + (nc_pill_w - nc_lbl_sz.x) * 0.5f),
                       snap_px(nc_y0 + (nc_pill_h - nc_lbl_sz.y) * 0.5f)),
                nc_txt, mode_pill_label);
    cx += nc_pill_w;

    draw_divider();

    // 5. FPS Readout
    dl->AddText(bold_font, label_sz, ImVec2(snap_px(cx), snap_px(cy - fps_lbl_sz.y * 0.5f)),
                IM_COL32(148, 163, 184, 205), fps_lbl.c_str());
    cx += fps_lbl_sz.x + inner_gap;
    const ImU32 fps_col = (fps_int <= 0 || fps_int >= 45)
        ? IM_COL32(242, 246, 252, 252)
        : (fps_int >= 25 ? IM_COL32(255, 202, 74, 255) : IM_COL32(255, 96, 96, 255));
    dl->AddText(bold_font, val_sz, ImVec2(snap_px(cx), snap_px(cy - fps_val_sz.y * 0.5f)), fps_col, fps_buf);
}

void draw_toast(ImDrawList* dl, float screen_w, float screen_h,
                ImFont* body_font, const std::string& text,
                double remaining_sec, const ThemePalette& pal,
                float ui_scale = 1.0f) {
    if (text.empty() || remaining_sec <= 0.0) {
        return;
    }

    const float s = sanitize_ui_scale(ui_scale);
    const float alpha = static_cast<float>(std::clamp(remaining_sec / 0.45, 0.0, 1.0));
    const float font_size = std::clamp(0.021f * screen_h * s, 12.0f, 30.0f);
    const float max_text_w = std::clamp(screen_w * 0.42f * s, 220.0f, std::max(220.0f, screen_w - 64.0f));
    std::string toast_zh_scratch;
    const char* toast_zh = zh::localize(text, toast_zh_scratch);
    const std::string toast_shown = (toast_zh != nullptr) ? std::string(toast_zh) : text;
    std::string toast_scratch;
    const char* display_text = resolve_display_text(toast_shown, body_font, toast_scratch);
    const ImVec2 sz = body_font->CalcTextSizeA(font_size, FLT_MAX, max_text_w, display_text);

    const float pad_x = snap_px(18.0f * s);
    const float pad_y = snap_px(9.0f * s);
    const float pill_w = snap_px(sz.x + pad_x * 2.0f + 4.0f);
    const float pill_h = snap_px(sz.y + pad_y * 2.0f);

    const float x0 = snap_px((screen_w - pill_w) * 0.5f);
    const float y1 = snap_px(screen_h - std::clamp(0.055f * screen_h, 32.0f, 64.0f));
    const float y0 = y1 - pill_h;
    const float x1 = x0 + pill_w;

    dl->AddRectFilled(
        ImVec2(x0 - 2.0f, y0 + 2.0f),
        ImVec2(x1 + 2.0f, y1 + 4.0f),
        scale_alpha(IM_COL32(0, 0, 0, 75), alpha),
        3.0f);
    dl->AddRectFilled(
        ImVec2(x0, y0), ImVec2(x1, y1),
        scale_alpha(IM_COL32(10, 15, 25, 236), alpha),
        2.0f);
    dl->AddRect(
        ImVec2(x0, y0), ImVec2(x1, y1),
        scale_alpha(IM_COL32(255, 255, 255, 28), alpha),
        2.0f, ImDrawFlags_None, 1.0f);

    // Crisp left theme accent strip
    dl->AddRectFilled(
        ImVec2(x0, y0), ImVec2(x0 + 3.0f, y1),
        scale_alpha(pal.accent, alpha));

    const float tx = snap_px(x0 + pad_x + 3.0f);
    const float ty = snap_px(y0 + pad_y);
    dl->AddText(body_font, font_size, ImVec2(tx, ty),
                scale_alpha(IM_COL32(242, 246, 252, 255), alpha),
                display_text, nullptr, max_text_w);
}

} // namespace

MenuLayout compute_menu_layout(const MenuSettings& settings, float screen_w, float screen_h,
                               bool show_filter) noexcept {
    constexpr float kReferenceHeight = 1080.0f;
    const float ref_h = std::min(screen_h, kReferenceHeight);
    const float ui_scale = sanitize_ui_scale(settings.ui_scale);
    const float s = ui_scale * std::max(1.0f, screen_h / kReferenceHeight);

    const float safe_width = std::isfinite(settings.width) ? settings.width : 0.225f;
    const float safe_pos_x = std::isfinite(settings.pos_x) ? settings.pos_x : 0.024f;
    const float safe_pos_y = std::isfinite(settings.pos_y) ? settings.pos_y : 0.036f;

    MenuLayout l{};
    l.scale = s;
    l.text_scale = s * sanitize_font_scale(settings.font_scale);
    l.menu_w = snap_px(std::clamp(safe_width * screen_w * ui_scale,
                                  280.0f * s,
                                  std::max(280.0f * s, std::min(480.0f * s, screen_w - 16.0f))));
    l.menu_x = snap_px(std::clamp(safe_pos_x * screen_w, 8.0f,
                                  std::max(8.0f, screen_w - l.menu_w - 8.0f)));
    l.menu_y = snap_px(std::clamp(safe_pos_y * screen_h, 8.0f,
                                  std::max(8.0f, screen_h - 220.0f)));
    l.pad_x = snap_px(12.0f * s);
    l.header_h = snap_px(std::clamp(0.095f * ref_h, 72.0f, 108.0f) * s);
    l.sub_h = snap_px(std::clamp(0.034f * ref_h, 26.0f, 38.0f) * s);
    l.filter_h = show_filter ? snap_px(std::clamp(0.030f * ref_h, 24.0f, 34.0f) * s) : 0.0f;
    l.row_h = snap_px(std::clamp(0.035f * ref_h, 27.0f, 40.0f) * s);
    l.footer_h = snap_px(std::clamp(0.030f * ref_h, 22.0f, 34.0f) * s);
    l.body_ref = std::clamp(0.0225f * ref_h, 15.0f, 19.0f);
    l.body_size = l.body_ref * l.text_scale;
    return l;
}

MenuUi::MenuUi() = default;

void MenuUi::set_feedback_callback(std::function<void(MenuSoundEvent)> cb) {
    std::lock_guard<std::mutex> lock(g_feedback_mutex);
    feedback_cb_ = std::move(cb);
}

void MenuUi::emit_feedback(MenuSoundEvent ev) noexcept {
    if (!settings_.sound_haptics) {
        return;
    }
    std::function<void(MenuSoundEvent)> cb;
    {
        std::lock_guard<std::mutex> lock(g_feedback_mutex);
        cb = feedback_cb_;
    }
    if (!cb) {
        return;
    }
    try {
        cb(ev);
    } catch (...) {
    }
}

void MenuUi::set_open(bool open) noexcept {
    if (open_ == open) {
        return;
    }
    open_ = open;
    if (open_) {
        smooth_sel_y_ = -1.0f;
        smooth_scroll_frac_ = -1.0f;
        page_dirty_.store(true, std::memory_order_release);
        page_refresh_accum_sec_ = 0.0f;
        emit_feedback(MenuSoundEvent::Open);
    } else {
        filter_active_ = false;
        filter_text_.clear();
        cancel_text_input();
        try {
            rebuild_filtered_indices();
        } catch (...) {
        }
        emit_feedback(MenuSoundEvent::Close);
    }
}

void MenuUi::push_toast(std::string message, double duration_sec) {
    {
        std::lock_guard<std::mutex> lock(g_toast_mutex);
        if (message.empty()) {
            toast_text_.clear();
            toast_remaining_sec_ = 0.0;
            return;
        }
        toast_text_ = std::move(message);
        toast_remaining_sec_ = std::max(0.25, duration_sec);
    }
    // Async script completions (e.g. live wardrobe/ped catalog scans) notify via toast;
    // mark the active page dirty so large cached pages refresh on the very next frame.
    page_dirty_.store(true, std::memory_order_release);
}

bool MenuUi::has_visible_content(const HudState& hud) const noexcept {
    if (open_ || settings_.show_telemetry_hud || (hud.show_speedometer && hud.in_vehicle)) {
        return true;
    }
    std::lock_guard<std::mutex> lock(g_toast_mutex);
    return toast_remaining_sec_ > 0.0 && !toast_text_.empty();
}

MenuPanelBounds MenuUi::menu_panel_bounds(float screen_w, float screen_h) const noexcept {
    if (!std::isfinite(screen_w) || !std::isfinite(screen_h) || screen_w <= 16.0f || screen_h <= 16.0f) {
        return {};
    }

    if (open_ && last_menu_bounds_.width > 0.0f && last_menu_bounds_.height > 0.0f &&
        std::fabs(last_bounds_screen_w_ - screen_w) < 1.0f &&
        std::fabs(last_bounds_screen_h_ - screen_h) < 1.0f) {
        return last_menu_bounds_;
    }

    const bool show_filter = text_input_active_ || is_page_searchable() || filter_active_ || !filter_text_.empty();
    const MenuLayout layout = compute_menu_layout(settings_, screen_w, screen_h, show_filter);
    const float ui_scale = layout.scale;
    const float menu_w = layout.menu_w;
    const float menu_x = layout.menu_x;
    const float menu_y = layout.menu_y;
    const float header_h = layout.header_h;
    const float sub_h = layout.sub_h;
    const float filter_h = layout.filter_h;
    const float row_h = layout.row_h;
    const float footer_h = layout.footer_h;

    const float est_desc_h = snap_px(std::clamp(0.085f * std::min(screen_h, 1080.0f), 58.0f, 96.0f) * ui_scale);
    const float chrome_h = header_h + sub_h + filter_h + footer_h + snap_px(5.0f * ui_scale) + est_desc_h;
    // Never let the panel grow past the bottom of the screen: shrink the list viewport first,
    // so a large ui_scale still leaves the footer and description panel reachable.
    const int fit_rows = std::clamp(
        static_cast<int>(std::floor((screen_h - menu_y - 8.0f - chrome_h) / std::max(row_h, 1.0f))),
        1, kMaxVisibleRows);
    const int row_count = filtered_indices_.empty()
        ? (active_page_.rows.empty() ? fit_rows : 1)
        : std::min(static_cast<int>(filtered_indices_.size()), fit_rows);
    const float list_h = static_cast<float>(std::max(row_count, 1)) * row_h;
    const float total_h = chrome_h + list_h;

    const float clamped_w = std::clamp(menu_w, 16.0f, std::max(16.0f, screen_w - menu_x));
    const float clamped_h = std::clamp(total_h, 16.0f, std::max(16.0f, screen_h - menu_y));
    return MenuPanelBounds{menu_x, menu_y, clamped_w, clamped_h};
}

void MenuUi::set_page_builder(std::function<MenuPage(const std::string& menu_id)> builder) {
    page_builder_ = std::move(builder);
    page_loaded_ = false;
    page_dirty_.store(true, std::memory_order_release);
    page_refresh_accum_sec_ = 0.0f;
    ensure_page_loaded(true);
}

void MenuUi::reset_to_root() {
    nav_stack_.clear();
    nav_titles_.clear();
    current_menu_id_ = "main";
    selected_index_ = 0;
    scroll_offset_ = 0;
    smooth_sel_y_ = -1.0f;
    smooth_scroll_frac_ = -1.0f;
    filter_active_ = false;
    filter_text_.clear();
    cancel_text_input();
    page_loaded_ = false;
    page_dirty_.store(true, std::memory_order_release);
    page_refresh_accum_sec_ = 0.0f;
    ensure_page_loaded(true);
}

bool MenuUi::is_page_searchable() const noexcept {
    if (active_page_.searchable) {
        return true;
    }
    int selectable_count = 0;
    for (const auto& row : active_page_.rows) {
        if (row.kind != RowKind::SectionHeader) {
            ++selectable_count;
            if (selectable_count >= kAutoSearchableMinRows) {
                return true;
            }
        }
    }
    return false;
}

const MenuRow* MenuUi::selected_row() const noexcept {
    if (!is_selectable(selected_index_)) {
        return nullptr;
    }
    const int raw_idx = filtered_indices_[static_cast<std::size_t>(selected_index_)];
    if (raw_idx < 0 || raw_idx >= static_cast<int>(active_page_.rows.size())) {
        return nullptr;
    }
    return &active_page_.rows[static_cast<std::size_t>(raw_idx)];
}

void MenuUi::begin_filter() {
    ensure_page_loaded(false);
    if (text_input_active_) {
        return;
    }
    if (!is_page_searchable() && !filter_active_ && filter_text_.empty()) {
        return;
    }
    if (!filter_active_) {
        filter_active_ = true;
        filter_blink_sec_ = 0.0f;
        emit_feedback(MenuSoundEvent::Select);
    }
}

void MenuUi::end_filter(bool clear_query) {
    if (clear_query) {
        clear_filter();
        return;
    }
    filter_active_ = false;
}

void MenuUi::set_filter_text(std::string text) {
    ensure_page_loaded(false);
    filter_text_ = sanitize_filter_query(text);
    selected_index_ = 0;
    scroll_offset_ = 0;
    smooth_sel_y_ = -1.0f;
    smooth_scroll_frac_ = -1.0f;
    rebuild_filtered_indices();
    clamp_selection();
}

void MenuUi::filter_push_char(char ch) {
    if (text_input_active_) {
        text_input_push_char(ch);
        return;
    }
    if (!filter_active_) {
        return;
    }
    const auto uc = static_cast<unsigned char>(ch);
    if (uc < 0x20u || uc > 0x7Eu) {
        return;
    }
    if (filter_text_.size() >= kMaxFilterTextLen) {
        return;
    }
    filter_text_.push_back(ch);
    filter_blink_sec_ = 0.0f;
    selected_index_ = 0;
    scroll_offset_ = 0;
    smooth_sel_y_ = -1.0f;
    smooth_scroll_frac_ = -1.0f;
    rebuild_filtered_indices();
    clamp_selection();
}

void MenuUi::filter_backspace() {
    if (text_input_active_) {
        text_input_backspace();
        return;
    }
    if (!filter_active_) {
        return;
    }
    if (filter_text_.empty()) {
        return;
    }
    filter_text_.pop_back();
    filter_blink_sec_ = 0.0f;
    selected_index_ = 0;
    scroll_offset_ = 0;
    smooth_sel_y_ = -1.0f;
    smooth_scroll_frac_ = -1.0f;
    rebuild_filtered_indices();
    clamp_selection();
}

void MenuUi::clear_filter() {
    if (text_input_active_) {
        cancel_text_input();
        return;
    }
    const bool had_filter = filter_active_ || !filter_text_.empty();
    filter_active_ = false;
    filter_text_.clear();
    if (had_filter) {
        const auto it = last_selected_.find(current_menu_id_);
        selected_index_ = (it != last_selected_.end()) ? it->second : 0;
        scroll_offset_ = 0;
        smooth_sel_y_ = -1.0f;
        smooth_scroll_frac_ = -1.0f;
    }
    rebuild_filtered_indices();
    clamp_selection();
}

void MenuUi::begin_text_input(std::string prompt,
                              std::string initial_text,
                              std::function<void(const std::string&)> on_submit) {
    filter_active_ = false;
    text_input_active_ = true;
    text_input_prompt_ = sanitize_printable_ascii(prompt, 32u);
    text_input_text_ = sanitize_printable_ascii(initial_text, kMaxTextInputLen);
    text_input_submit_ = std::move(on_submit);
    filter_blink_sec_ = 0.0f;
    emit_feedback(MenuSoundEvent::Select);
}

void MenuUi::submit_text_input() {
    if (!text_input_active_) {
        return;
    }
    std::string submitted = std::move(text_input_text_);
    auto cb = std::move(text_input_submit_);
    text_input_active_ = false;
    text_input_prompt_.clear();
    text_input_text_.clear();
    text_input_submit_ = {};
    if (cb) {
        try {
            cb(submitted);
        } catch (...) {
        }
    }
    emit_feedback(MenuSoundEvent::Select);
    ensure_page_loaded(true);
}

void MenuUi::cancel_text_input() {
    text_input_active_ = false;
    text_input_prompt_.clear();
    text_input_text_.clear();
    text_input_submit_ = {};
}

void MenuUi::text_input_push_char(char ch) {
    if (!text_input_active_) {
        return;
    }
    const auto uc = static_cast<unsigned char>(ch);
    if (uc < 0x20u || uc > 0x7Eu) {
        return;
    }
    if (text_input_text_.size() >= kMaxTextInputLen) {
        return;
    }
    text_input_text_.push_back(ch);
    filter_blink_sec_ = 0.0f;
}

void MenuUi::text_input_backspace() {
    if (!text_input_active_ || text_input_text_.empty()) {
        return;
    }
    text_input_text_.pop_back();
    filter_blink_sec_ = 0.0f;
}

void MenuUi::rebuild_filtered_indices() {
    filtered_indices_.clear();
    selectable_ordinals_.clear();
    selectable_total_ = 0;
    const int n = static_cast<int>(active_page_.rows.size());
    filtered_indices_.reserve(static_cast<std::size_t>(n));
    selectable_ordinals_.reserve(static_cast<std::size_t>(n));
    if (filter_text_.empty()) {
        for (int i = 0; i < n; ++i) {
            filtered_indices_.push_back(i);
            if (active_page_.rows[static_cast<std::size_t>(i)].kind != RowKind::SectionHeader) {
                ++selectable_total_;
                selectable_ordinals_.push_back(selectable_total_);
            } else {
                selectable_ordinals_.push_back(0);
            }
        }
        return;
    }
    for (int i = 0; i < n; ++i) {
        const MenuRow& row = active_page_.rows[static_cast<std::size_t>(i)];
        if (row.kind == RowKind::SectionHeader || row.kind == RowKind::SearchTrigger) {
            continue;
        }
        if (contains_icase_ascii(row.label, filter_text_) ||
            contains_icase_ascii(row.right_text, filter_text_) ||
            contains_icase_ascii(row.description, filter_text_)) {
            filtered_indices_.push_back(i);
            ++selectable_total_;
            selectable_ordinals_.push_back(selectable_total_);
        }
    }
}

std::string MenuUi::breadcrumb_text() const {
    const std::string leaf = active_page_.subtitle.empty()
        ? (current_menu_id_ == "main" ? std::string("MAIN MENU") : to_upper_ascii(current_menu_id_))
        : to_upper_ascii(active_page_.subtitle);
    if (nav_titles_.empty()) {
        return leaf;
    }
    std::string out;
    for (const auto& t : nav_titles_) {
        out += t;
        out += " > ";
    }
    out += compact_crumb_label(current_menu_id_, active_page_.subtitle);
    return out;
}

void MenuUi::ensure_page_loaded(bool force) {
    if (page_builder_) {
        const bool id_mismatch = !page_loaded_ || (active_page_.id != current_menu_id_);
        const bool dirty = page_dirty_.load(std::memory_order_acquire);
        const bool small_page = active_page_.rows.size() <= kLargePageRowThreshold;
        if (force || id_mismatch || dirty || small_page) {
            page_dirty_.store(false, std::memory_order_release);
            page_refresh_accum_sec_ = 0.0f;
            try {
                active_page_ = page_builder_(current_menu_id_);
            } catch (...) {
                // Keep the last valid page snapshot rather than aborting the overlay thread.
            }
            if (active_page_.id.empty()) {
                active_page_.id = current_menu_id_;
            }
            page_loaded_ = true;
            rebuild_filtered_indices();
            clamp_selection();
            return;
        }
    }
    if (filtered_indices_.empty() && !active_page_.rows.empty() && filter_text_.empty()) {
        rebuild_filtered_indices();
    }
    clamp_selection();
}

bool MenuUi::is_selectable(int index) const noexcept {
    if (index < 0 || index >= static_cast<int>(filtered_indices_.size())) {
        return false;
    }
    const int raw_idx = filtered_indices_[static_cast<std::size_t>(index)];
    if (raw_idx < 0 || raw_idx >= static_cast<int>(active_page_.rows.size())) {
        return false;
    }
    return active_page_.rows[static_cast<std::size_t>(raw_idx)].kind != RowKind::SectionHeader;
}

void MenuUi::clamp_selection() {
    const int n = static_cast<int>(filtered_indices_.size());
    if (n <= 0) {
        selected_index_ = 0;
        scroll_offset_ = 0;
        return;
    }

    selected_index_ = std::clamp(selected_index_, 0, n - 1);
    if (!is_selectable(selected_index_)) {
        int found = -1;
        for (int i = selected_index_ + 1; i < n; ++i) {
            if (is_selectable(i)) {
                found = i;
                break;
            }
        }
        if (found < 0) {
            for (int i = selected_index_ - 1; i >= 0; --i) {
                if (is_selectable(i)) {
                    found = i;
                    break;
                }
            }
        }
        selected_index_ = (found >= 0) ? found : 0;
    }

    if (n <= visible_rows_) {
        scroll_offset_ = 0;
        return;
    }

    if (selected_index_ < scroll_offset_) {
        scroll_offset_ = selected_index_;
    } else if (selected_index_ >= scroll_offset_ + visible_rows_) {
        scroll_offset_ = selected_index_ - visible_rows_ + 1;
    }

    // Keep an immediately preceding SectionHeader visible above the selected row.
    if (scroll_offset_ > 0 && selected_index_ == scroll_offset_) {
        const int prev_raw = filtered_indices_[static_cast<std::size_t>(scroll_offset_ - 1)];
        if (prev_raw >= 0 && prev_raw < static_cast<int>(active_page_.rows.size()) &&
            active_page_.rows[static_cast<std::size_t>(prev_raw)].kind == RowKind::SectionHeader) {
            --scroll_offset_;
        }
    }

    scroll_offset_ = std::clamp(scroll_offset_, 0, n - visible_rows_);
}

void MenuUi::enter_submenu(const std::string& target_id) {
    if (target_id.empty() || nav_stack_.size() >= 32u) {
        return;
    }
    if (filter_text_.empty()) {
        last_selected_[current_menu_id_] = selected_index_;
    }
    filter_active_ = false;
    filter_text_.clear();
    cancel_text_input();
    nav_stack_.push_back(current_menu_id_);
    nav_titles_.push_back(compact_crumb_label(current_menu_id_, active_page_.subtitle));
    current_menu_id_ = target_id;

    const auto it = last_selected_.find(current_menu_id_);
    selected_index_ = (it != last_selected_.end()) ? it->second : 0;
    scroll_offset_ = 0;
    smooth_sel_y_ = -1.0f;
    smooth_scroll_frac_ = -1.0f;
    ensure_page_loaded(true);
}

void MenuUi::nav_up() {
    if (text_input_active_) {
        return;
    }
    ensure_page_loaded(false);
    const int n = static_cast<int>(filtered_indices_.size());
    if (n <= 0) {
        return;
    }
    const int prev = selected_index_;
    for (int step = 1; step <= n; ++step) {
        const int cand = (selected_index_ - step + n) % n;
        if (is_selectable(cand)) {
            selected_index_ = cand;
            break;
        }
    }
    if (filter_text_.empty()) {
        last_selected_[current_menu_id_] = selected_index_;
    }
    clamp_selection();
    if (selected_index_ != prev) {
        emit_feedback(MenuSoundEvent::Navigate);
    }
}

void MenuUi::nav_down() {
    if (text_input_active_) {
        return;
    }
    ensure_page_loaded(false);
    const int n = static_cast<int>(filtered_indices_.size());
    if (n <= 0) {
        return;
    }
    const int prev = selected_index_;
    for (int step = 1; step <= n; ++step) {
        const int cand = (selected_index_ + step) % n;
        if (is_selectable(cand)) {
            selected_index_ = cand;
            break;
        }
    }
    if (filter_text_.empty()) {
        last_selected_[current_menu_id_] = selected_index_;
    }
    clamp_selection();
    if (selected_index_ != prev) {
        emit_feedback(MenuSoundEvent::Navigate);
    }
}

void MenuUi::nav_page_up() {
    if (text_input_active_) {
        return;
    }
    ensure_page_loaded(false);
    const int n = static_cast<int>(filtered_indices_.size());
    if (n <= 0) {
        return;
    }
    const int prev = selected_index_;
    int jumped = 0;
    int cand = selected_index_;
    for (int i = selected_index_ - 1; i >= 0; --i) {
        if (is_selectable(i)) {
            cand = i;
            if (++jumped >= visible_rows_) {
                break;
            }
        }
    }
    selected_index_ = cand;
    if (filter_text_.empty()) {
        last_selected_[current_menu_id_] = selected_index_;
    }
    clamp_selection();
    if (selected_index_ != prev) {
        emit_feedback(MenuSoundEvent::Navigate);
    }
}

void MenuUi::nav_page_down() {
    if (text_input_active_) {
        return;
    }
    ensure_page_loaded(false);
    const int n = static_cast<int>(filtered_indices_.size());
    if (n <= 0) {
        return;
    }
    const int prev = selected_index_;
    int jumped = 0;
    int cand = selected_index_;
    for (int i = selected_index_ + 1; i < n; ++i) {
        if (is_selectable(i)) {
            cand = i;
            if (++jumped >= kMaxVisibleRows) {
                break;
            }
        }
    }
    selected_index_ = cand;
    if (filter_text_.empty()) {
        last_selected_[current_menu_id_] = selected_index_;
    }
    clamp_selection();
    if (selected_index_ != prev) {
        emit_feedback(MenuSoundEvent::Navigate);
    }
}

void MenuUi::nav_home() {
    if (text_input_active_) {
        return;
    }
    ensure_page_loaded(false);
    const int n = static_cast<int>(filtered_indices_.size());
    if (n <= 0) {
        return;
    }
    const int prev = selected_index_;
    for (int i = 0; i < n; ++i) {
        if (is_selectable(i)) {
            selected_index_ = i;
            break;
        }
    }
    if (filter_text_.empty()) {
        last_selected_[current_menu_id_] = selected_index_;
    }
    clamp_selection();
    if (selected_index_ != prev) {
        emit_feedback(MenuSoundEvent::Navigate);
    }
}

void MenuUi::nav_end() {
    if (text_input_active_) {
        return;
    }
    ensure_page_loaded(false);
    const int n = static_cast<int>(filtered_indices_.size());
    if (n <= 0) {
        return;
    }
    const int prev = selected_index_;
    for (int i = n - 1; i >= 0; --i) {
        if (is_selectable(i)) {
            selected_index_ = i;
            break;
        }
    }
    if (filter_text_.empty()) {
        last_selected_[current_menu_id_] = selected_index_;
    }
    clamp_selection();
    if (selected_index_ != prev) {
        emit_feedback(MenuSoundEvent::Navigate);
    }
}

void MenuUi::step_row_horizontal(int delta) {
    if (text_input_active_) {
        return;
    }
    ensure_page_loaded(false);
    if (!is_selectable(selected_index_)) {
        return;
    }

    const int raw_idx = filtered_indices_[static_cast<std::size_t>(selected_index_)];
    const MenuRow row = active_page_.rows[static_cast<std::size_t>(raw_idx)];
    switch (row.kind) {
        case RowKind::Toggle: {
            const bool next = !row.bool_val;
            if (row.on_toggle) {
                try { row.on_toggle(next); } catch (...) {}
            }
            emit_feedback(next ? MenuSoundEvent::ToggleOn : MenuSoundEvent::ToggleOff);
            break;
        }
        case RowKind::IntSlider: {
            const int64_t step = row.int_step > 0 ? static_cast<int64_t>(row.int_step) : 1;
            const int64_t lo = static_cast<int64_t>(std::min(row.int_min, row.int_max));
            const int64_t hi = static_cast<int64_t>(std::max(row.int_min, row.int_max));
            const int64_t stepped = static_cast<int64_t>(row.int_val) + static_cast<int64_t>(delta) * step;
            const int next = static_cast<int>(std::clamp(stepped, lo, hi));
            if (row.on_int) {
                try { row.on_int(next); } catch (...) {}
            }
            emit_feedback(MenuSoundEvent::SliderStep);
            break;
        }
        case RowKind::FloatSlider: {
            const float step = (std::isfinite(row.float_step) && row.float_step > 0.0f) ? row.float_step : 0.1f;
            const float raw_min = std::isfinite(row.float_min) ? row.float_min : 0.0f;
            const float raw_max = std::isfinite(row.float_max) ? row.float_max : 1.0f;
            const float lo = std::min(raw_min, raw_max);
            const float hi = std::max(raw_min, raw_max);
            const float base_val = std::isfinite(row.float_val) ? row.float_val : lo;
            const float candidate = base_val + static_cast<float>(delta) * step;
            float next = std::isfinite(candidate) ? std::clamp(candidate, lo, hi) : lo;
            if (std::fabs(next) < 1e-6f) {
                next = 0.0f;
            }
            if (row.on_float) {
                try { row.on_float(next); } catch (...) {}
            }
            emit_feedback(MenuSoundEvent::SliderStep);
            break;
        }
        case RowKind::Choice: {
            const int count = static_cast<int>(row.choices.size());
            if (count > 0) {
                const int next = ((row.choice_index + delta) % count + count) % count;
                if (row.on_choice) {
                    try { row.on_choice(next); } catch (...) {}
                }
                emit_feedback(MenuSoundEvent::SliderStep);
            }
            break;
        }
        case RowKind::Action:
            if (row.on_secondary) {
                try { row.on_secondary(); } catch (...) {}
                emit_feedback(MenuSoundEvent::Favorite);
            }
            break;
        case RowKind::SearchTrigger:
        case RowKind::TextInput:
        case RowKind::Submenu:
        case RowKind::SectionHeader:
        default:
            break;
    }

    ensure_page_loaded(true);
}

void MenuUi::nav_left() {
    step_row_horizontal(-1);
}

void MenuUi::nav_right() {
    step_row_horizontal(1);
}

void MenuUi::nav_select() {
    if (text_input_active_) {
        submit_text_input();
        return;
    }
    ensure_page_loaded(false);
    if (!is_selectable(selected_index_)) {
        return;
    }

    const int raw_idx = filtered_indices_[static_cast<std::size_t>(selected_index_)];
    const MenuRow row = active_page_.rows[static_cast<std::size_t>(raw_idx)];
    switch (row.kind) {
        case RowKind::SearchTrigger:
            begin_filter();
            break;
        case RowKind::TextInput:
            begin_text_input(
                row.input_prompt.empty() ? row.label : row.input_prompt,
                row.input_initial,
                row.on_text_submit);
            break;
        case RowKind::Action:
            if (row.on_activate) {
                try { row.on_activate(); } catch (...) {}
            }
            emit_feedback(MenuSoundEvent::Select);
            ensure_page_loaded(true);
            break;
        case RowKind::Submenu:
            if (row.on_activate) {
                try { row.on_activate(); } catch (...) {}
            }
            if (!row.target_menu.empty()) {
                emit_feedback(MenuSoundEvent::Select);
                enter_submenu(row.target_menu);
            }
            break;
        case RowKind::Toggle: {
            const bool next = !row.bool_val;
            if (row.on_toggle) {
                try { row.on_toggle(next); } catch (...) {}
            }
            emit_feedback(next ? MenuSoundEvent::ToggleOn : MenuSoundEvent::ToggleOff);
            ensure_page_loaded(true);
            break;
        }
        case RowKind::IntSlider:
            if (row.on_activate) {
                try { row.on_activate(); } catch (...) {}
            } else if (row.on_int) {
                try { row.on_int(row.int_val); } catch (...) {}
            }
            emit_feedback(MenuSoundEvent::Select);
            ensure_page_loaded(true);
            break;
        case RowKind::FloatSlider:
            if (row.on_activate) {
                try { row.on_activate(); } catch (...) {}
            } else if (row.on_float) {
                try { row.on_float(row.float_val); } catch (...) {}
            }
            emit_feedback(MenuSoundEvent::Select);
            ensure_page_loaded(true);
            break;
        case RowKind::Choice:
            if (row.on_activate) {
                try { row.on_activate(); } catch (...) {}
                emit_feedback(MenuSoundEvent::Select);
                ensure_page_loaded(true);
            } else {
                step_row_horizontal(1);
            }
            break;
        case RowKind::SectionHeader:
        default:
            break;
    }
}

void MenuUi::nav_secondary() {
    if (text_input_active_) {
        return;
    }
    ensure_page_loaded(false);
    if (!is_selectable(selected_index_)) {
        return;
    }
    const int raw_idx = filtered_indices_[static_cast<std::size_t>(selected_index_)];
    const MenuRow row = active_page_.rows[static_cast<std::size_t>(raw_idx)];
    if (row.on_secondary) {
        try { row.on_secondary(); } catch (...) {}
        emit_feedback(MenuSoundEvent::Favorite);
        ensure_page_loaded(true);
    }
}

void MenuUi::nav_back() {
    if (text_input_active_) {
        cancel_text_input();
        emit_feedback(MenuSoundEvent::Back);
        return;
    }
    if (filter_active_ || !filter_text_.empty()) {
        clear_filter();
        emit_feedback(MenuSoundEvent::Back);
        return;
    }
    if (nav_stack_.empty()) {
        set_open(false);
        return;
    }
    last_selected_[current_menu_id_] = selected_index_;
    current_menu_id_ = nav_stack_.back();
    nav_stack_.pop_back();
    if (!nav_titles_.empty()) {
        nav_titles_.pop_back();
    }

    const auto it = last_selected_.find(current_menu_id_);
    selected_index_ = (it != last_selected_.end()) ? it->second : 0;
    scroll_offset_ = 0;
    smooth_sel_y_ = -1.0f;
    smooth_scroll_frac_ = -1.0f;
    filter_active_ = false;
    filter_text_.clear();
    emit_feedback(MenuSoundEvent::Back);
    ensure_page_loaded(true);
}

void MenuUi::render(ImDrawList* dl, float screen_w, float screen_h,
                    ImFont* title_font, ImFont* body_font, ImFont* bold_font,
                    const HudState& hud, float dt_sec) {
    if (!dl || !std::isfinite(screen_w) || !std::isfinite(screen_h) ||
        screen_w <= 16.0f || screen_h <= 16.0f) {
        return;
    }

    ImFont* fallback_font = ImGui::GetFont();
    ImFont* f_body = body_font ? body_font : fallback_font;
    ImFont* f_bold = bold_font ? bold_font : f_body;
    ImFont* f_title = title_font ? title_font : f_bold;
    if (!f_body) {
        return;
    }

    const float clamped_dt = std::isfinite(dt_sec) ? std::clamp(dt_sec, 0.0f, 0.1f) : 0.0f;
    if (std::isfinite(hud.fps) && hud.fps > 0.0f) {
        smoothed_fps_ = std::clamp(hud.fps, 0.0f, 999.0f);
    } else if (std::isfinite(dt_sec) && dt_sec > 0.0005f) {
        const float inst_fps = std::clamp(1.0f / dt_sec, 0.0f, 999.0f);
        if (smoothed_fps_ <= 0.1f) {
            smoothed_fps_ = inst_fps;
        } else {
            const float alpha = 1.0f - std::exp(-8.0f * std::max(clamped_dt, 0.001f));
            smoothed_fps_ += (inst_fps - smoothed_fps_) * alpha;
        }
    }

    const ThemePalette pal = palette_for(settings_.theme);

    // Tick and snapshot toast state safely across threads.
    std::string toast_copy;
    double toast_rem = 0.0;
    {
        std::lock_guard<std::mutex> lock(g_toast_mutex);
        if (toast_remaining_sec_ > 0.0) {
            toast_remaining_sec_ = std::max(0.0, toast_remaining_sec_ - static_cast<double>(clamped_dt));
            toast_rem = toast_remaining_sec_;
            toast_copy = toast_text_;
            if (toast_remaining_sec_ <= 0.0) {
                toast_text_.clear();
            }
        }
    }

    // The HUD and toast size themselves from the surface; they take the user's scale as is.
    const float hud_scale = sanitize_ui_scale(settings_.ui_scale);
    const float bg_opacity = sanitize_menu_opacity(settings_.menu_opacity);

    // Speedometer & Telemetry HUD render independently of menu open state.
    // The filter row does not move the panel, so the HUD can place itself before the page loads.
    draw_speedometer(dl, screen_w, screen_h, f_bold, hud, pal, hud_scale, bg_opacity);
    if (settings_.show_telemetry_hud) {
        const MenuLayout panel = compute_menu_layout(settings_, screen_w, screen_h, false);
        draw_telemetry_hud(dl, screen_w, screen_h, f_body, f_bold, hud, smoothed_fps_,
                           open_, panel.menu_x, panel.menu_y, panel.menu_w, pal, hud_scale, bg_opacity);
    }

    if (open_) {
        page_refresh_accum_sec_ += clamped_dt;
        ensure_page_loaded(page_refresh_accum_sec_ >= kLargePageRefreshIntervalSec);
        if (filter_active_ || text_input_active_) {
            filter_blink_sec_ += clamped_dt;
            if (filter_blink_sec_ >= 1.0f) {
                filter_blink_sec_ -= 1.0f;
            }
        } else {
            filter_blink_sec_ = 0.0f;
        }

        // After ensure_page_loaded(): the loaded page decides whether the filter row shows.
        const bool show_filter_bar = text_input_active_ || is_page_searchable() || filter_active_ || !filter_text_.empty();
        const MenuLayout layout = compute_menu_layout(settings_, screen_w, screen_h, show_filter_bar);
        const float ui_scale = layout.scale;
        const float menu_w = layout.menu_w;
        const float menu_x = layout.menu_x;
        const float menu_y = layout.menu_y;
        const float pad_x = layout.pad_x;
        const float header_h = layout.header_h;
        const float sub_h = layout.sub_h;
        const float filter_h = layout.filter_h;
        const float row_h = layout.row_h;
        const float footer_h = layout.footer_h;

        const float est_desc_h = snap_px(std::clamp(0.085f * screen_h, 58.0f, 96.0f) * ui_scale);
        const float chrome_h = header_h + sub_h + filter_h + footer_h + snap_px(5.0f * ui_scale) + est_desc_h;
        visible_rows_ = std::clamp(
            static_cast<int>(std::floor((screen_h - menu_y - 8.0f - chrome_h) / std::max(row_h, 1.0f))),
            1, kMaxVisibleRows);
        clamp_selection();

        const int total_rows = static_cast<int>(filtered_indices_.size());
        const int visible_rows = std::min(total_rows, visible_rows_);
        const bool has_scrollbar = (total_rows > visible_rows);
        const float list_h = static_cast<float>(std::max(visible_rows, 1)) * row_h;

        // O(1) 1-based selectable item counter (skips SectionHeaders), precomputed in rebuild_filtered_indices().
        const int selectable_total = selectable_total_;
        const int selectable_pos = (selected_index_ >= 0 &&
                                    selected_index_ < static_cast<int>(selectable_ordinals_.size()))
            ? selectable_ordinals_[static_cast<std::size_t>(selected_index_)]
            : 0;

        char counter_buf[32]{};
        std::snprintf(counter_buf, sizeof(counter_buf), "%d / %d", selectable_pos, selectable_total);

        const float text_scale = layout.text_scale;
        const float body_ref = layout.body_ref;
        const float body_size = layout.body_size;
        const float sub_size = std::clamp(body_ref * 0.84f, 11.0f, 25.0f) * text_scale;
        const float title_size = header_h * 0.44f * (text_scale / ui_scale);

        const float sub_y = menu_y + header_h;
        const float filter_y = sub_y + sub_h;
        const float list_y = filter_y + filter_h;
        const float footer_y = list_y + list_h;
        const float total_main_h = (footer_y + footer_h) - menu_y;

        // Soft drop shadow behind main menu column
        draw_drop_shadow(dl, ImVec2(menu_x, menu_y), ImVec2(menu_x + menu_w, menu_y + total_main_h));

        // -----------------------------------------------------------------
        // 1. Iconic GTAVMenuBase Header Banner
        // -----------------------------------------------------------------
        dl->AddRectFilledMultiColor(
            ImVec2(menu_x, menu_y), ImVec2(menu_x + menu_w, menu_y + header_h),
            scale_alpha(pal.header_tl, bg_opacity), scale_alpha(pal.header_tr, bg_opacity),
            scale_alpha(pal.header_br, bg_opacity), scale_alpha(pal.header_bl, bg_opacity));

        // Subtle top glossy highlight band
        dl->AddRectFilledMultiColor(
            ImVec2(menu_x, menu_y), ImVec2(menu_x + menu_w, menu_y + header_h * 0.46f),
            IM_COL32(255, 255, 255, 30), IM_COL32(255, 255, 255, 20),
            IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));

        // Subtle angled architectural sheen stripes clipped to banner
        dl->PushClipRect(ImVec2(menu_x, menu_y), ImVec2(menu_x + menu_w, menu_y + header_h), true);
        {
            const float s1_x = menu_x + menu_w * 0.68f;
            const ImVec2 stripe1[4] = {
                ImVec2(s1_x, menu_y),
                ImVec2(s1_x + 26.0f, menu_y),
                ImVec2(s1_x - 14.0f, menu_y + header_h),
                ImVec2(s1_x - 40.0f, menu_y + header_h),
            };
            dl->AddConvexPolyFilled(stripe1, 4, IM_COL32(255, 255, 255, 14));

            const float s2_x = menu_x + menu_w * 0.84f;
            const ImVec2 stripe2[4] = {
                ImVec2(s2_x, menu_y),
                ImVec2(s2_x + 12.0f, menu_y),
                ImVec2(s2_x - 28.0f, menu_y + header_h),
                ImVec2(s2_x - 40.0f, menu_y + header_h),
            };
            dl->AddConvexPolyFilled(stripe2, 4, IM_COL32(255, 255, 255, 10));
        }
        dl->PopClipRect();

        // Crisp bottom accent hairline on banner
        dl->AddRectFilled(
            ImVec2(menu_x, menu_y + header_h - 2.0f),
            ImVec2(menu_x + menu_w, menu_y + header_h),
            scale_alpha(pal.accent, 0.85f));

        // Centered stylized "VISE Menu" title with crisp drop shadow
        std::string title_scratch;
        const char* title_en = "VISE Menu";
        const char* title_str = zh::localize(title_en, title_scratch);
        if (title_str == nullptr) {
            title_str = title_en;
        }
        const ImVec2 title_sz = f_title->CalcTextSizeA(title_size, FLT_MAX, 0.0f, title_str);
        const float title_x = snap_px(menu_x + (menu_w - title_sz.x) * 0.5f);
        const float title_y = snap_px(menu_y + (header_h - title_sz.y) * 0.5f - 1.0f);
        dl->AddText(f_title, title_size, ImVec2(title_x + 2.0f, title_y + 2.0f), IM_COL32(0, 0, 0, 165), title_str);
        dl->AddText(f_title, title_size, ImVec2(title_x + 1.0f, title_y + 1.0f), IM_COL32(0, 0, 0, 105), title_str);
        dl->AddText(f_title, title_size, ImVec2(title_x, title_y), IM_COL32(255, 255, 255, 255), title_str);

        // -----------------------------------------------------------------
        // 2. Solid Black Breadcrumb Subheader Bar
        // -----------------------------------------------------------------
        dl->AddRectFilled(
            ImVec2(menu_x, sub_y),
            ImVec2(menu_x + menu_w, sub_y + sub_h),
            scale_alpha(IM_COL32(0, 0, 0, 248), bg_opacity));
        dl->AddLine(
            ImVec2(menu_x, sub_y + sub_h - 1.0f),
            ImVec2(menu_x + menu_w, sub_y + sub_h - 1.0f),
            IM_COL32(255, 255, 255, 20), 1.0f);

        const ImVec2 cnt_sz = f_bold->CalcTextSizeA(sub_size, FLT_MAX, 0.0f, counter_buf);
        const float cnt_text_y = snap_px(sub_y + (sub_h - cnt_sz.y) * 0.5f);
        const float sub_clip_max = std::max(menu_x + pad_x + 40.0f, menu_x + menu_w - pad_x - cnt_sz.x - 10.0f);
        const float avail_sub_w = sub_clip_max - (menu_x + pad_x);

        dl->PushClipRect(ImVec2(menu_x + pad_x, sub_y), ImVec2(sub_clip_max, sub_y + sub_h), true);
        if (nav_titles_.empty()) {
            std::string subtitle_scratch;
            const std::string subtitle_en = active_page_.subtitle.empty()
                ? std::string("MAIN MENU")
                : active_page_.subtitle;
            const char* subtitle_zh = zh::localize(subtitle_en, subtitle_scratch);
            const std::string subtitle = (subtitle_zh != nullptr)
                ? std::string(subtitle_zh)
                : to_upper_ascii(subtitle_en);
            const ImVec2 sub_sz = f_bold->CalcTextSizeA(sub_size, FLT_MAX, 0.0f, subtitle.c_str());
            const float sub_text_y = snap_px(sub_y + (sub_h - sub_sz.y) * 0.5f);
            dl->AddText(f_bold, sub_size, ImVec2(menu_x + pad_x, sub_text_y), pal.accent, subtitle.c_str());
        } else {
            const float crumb_size = std::clamp(body_ref * 0.84f * 0.92f, 11.5f, 15.0f) * text_scale;
            std::string leaf_scratch;
            const std::string leaf_en = compact_crumb_label(current_menu_id_, active_page_.subtitle);
            const char* leaf_zh = zh::localize(leaf_en, leaf_scratch);
            const std::string leaf = (leaf_zh != nullptr) ? std::string(leaf_zh) : leaf_en;
            const char* sep = " > ";
            const float sep_w = f_body->CalcTextSizeA(crumb_size, FLT_MAX, 0.0f, sep).x;
            const float leaf_w = f_bold->CalcTextSizeA(crumb_size, FLT_MAX, 0.0f, leaf.c_str()).x;

            // Build visible parent chain, collapsing leading ancestors to "..." if wider than available space.
            std::vector<std::string> parents;
            parents.reserve(nav_titles_.size());
            for (const auto& parent_title : nav_titles_) {
                std::string parent_scratch;
                const char* parent_zh = zh::localize(parent_title, parent_scratch);
                parents.push_back((parent_zh != nullptr) ? std::string(parent_zh) : parent_title);
            }
            auto measure_parents = [&](const std::vector<std::string>& p_list) -> float {
                float w = 0.0f;
                for (const auto& s : p_list) {
                    w += f_body->CalcTextSizeA(crumb_size, FLT_MAX, 0.0f, s.c_str()).x + sep_w;
                }
                return w;
            };
            if (!parents.empty() && (measure_parents(parents) + leaf_w) > avail_sub_w) {
                // Replace the oldest ancestor with "..." once, then drop intermediate
                // ancestors from index 1 until the chain fits or only "..." remains.
                // Every iteration strictly shrinks parents.size(), guaranteeing termination
                // at any submenu nesting depth (depth >= 3 previously looped infinitely).
                parents[0] = "...";
                while (parents.size() > 1u && (measure_parents(parents) + leaf_w) > avail_sub_w) {
                    parents.erase(parents.begin() + 1);
                }
            }

            const float text_y = snap_px(sub_y + (sub_h - f_bold->CalcTextSizeA(crumb_size, FLT_MAX, 0.0f, leaf.c_str()).y) * 0.5f);
            float cur_x = menu_x + pad_x;
            for (const auto& p_str : parents) {
                const float pw = f_body->CalcTextSizeA(crumb_size, FLT_MAX, 0.0f, p_str.c_str()).x;
                dl->AddText(f_body, crumb_size, ImVec2(snap_px(cur_x), text_y),
                            IM_COL32(158, 174, 196, 215), p_str.c_str());
                cur_x += pw;
                dl->AddText(f_body, crumb_size, ImVec2(snap_px(cur_x), text_y),
                            IM_COL32(110, 128, 152, 180), sep);
                cur_x += sep_w;
            }
            dl->AddText(f_bold, crumb_size, ImVec2(snap_px(cur_x), text_y), pal.accent, leaf.c_str());
        }
        dl->PopClipRect();

        dl->AddText(f_bold, sub_size, ImVec2(menu_x + menu_w - pad_x - cnt_sz.x, cnt_text_y),
                    IM_COL32(240, 244, 248, 250), counter_buf);

        // -----------------------------------------------------------------
        // 2b. Compact Interactive Filter / Text Prompt Bar
        // -----------------------------------------------------------------
        if (show_filter_bar) {
            const bool bar_active = text_input_active_ || filter_active_;
            const ImU32 bar_bg = scale_alpha(
                bar_active
                    ? IM_COL32(18, 28, 44, 248)
                    : IM_COL32(10, 15, 24, 242),
                bg_opacity);
            dl->AddRectFilled(
                ImVec2(menu_x, filter_y),
                ImVec2(menu_x + menu_w, filter_y + filter_h),
                bar_bg);
            if (bar_active) {
                dl->AddRectFilled(
                    ImVec2(menu_x, filter_y),
                    ImVec2(menu_x + 3.0f, filter_y + filter_h),
                    pal.accent);
                dl->AddLine(
                    ImVec2(menu_x, filter_y + filter_h - 1.0f),
                    ImVec2(menu_x + menu_w, filter_y + filter_h - 1.0f),
                    pal.accent, 1.0f);
            } else {
                dl->AddLine(
                    ImVec2(menu_x, filter_y + filter_h - 1.0f),
                    ImVec2(menu_x + menu_w, filter_y + filter_h - 1.0f),
                    IM_COL32(255, 255, 255, 20), 1.0f);
            }

            const float f_font_sz = std::clamp(body_ref * 0.82f, 12.5f, 15.5f) * text_scale;
            std::string badge_scratch;
            const char* badge_en = text_input_active_
                ? "ENTER / ESC"
                : (!filter_text_.empty() || filter_active_ ? "ESC: CLEAR" : "/ or Ctrl+F");
            const char* right_badge = zh::localize(badge_en, badge_scratch);
            if (right_badge == nullptr) {
                right_badge = badge_en;
            }
            const ImVec2 badge_sz = f_bold->CalcTextSizeA(f_font_sz * 0.88f, FLT_MAX, 0.0f, right_badge);
            const float badge_x = snap_px(menu_x + menu_w - pad_x - badge_sz.x);
            const float badge_y = snap_px(filter_y + (filter_h - badge_sz.y) * 0.5f);
            const ImU32 badge_col = (bar_active || !filter_text_.empty())
                ? pal.accent
                : IM_COL32(148, 163, 184, 165);
            dl->AddText(f_bold, f_font_sz * 0.88f, ImVec2(badge_x, badge_y), badge_col, right_badge);

            std::string display_filter;
            ImU32 filter_col = IM_COL32(148, 163, 184, 185);
            if (text_input_active_) {
                const bool caret_on = filter_blink_sec_ < 0.55f;
                const std::string prompt_src = text_input_prompt_.empty() ? std::string("INPUT") : text_input_prompt_;
                const std::string prompt_lbl = zh::localize_copy(prompt_src);
                display_filter = prompt_lbl + ": " + text_input_text_ + (caret_on ? "_" : " ");
                filter_col = IM_COL32(244, 248, 255, 255);
            } else if (filter_active_) {
                const bool caret_on = filter_blink_sec_ < 0.55f;
                display_filter = zh::localize_copy("FILTER: ") + filter_text_ + (caret_on ? "_" : " ");
                filter_col = IM_COL32(244, 248, 255, 255);
            } else if (!filter_text_.empty()) {
                display_filter = zh::localize_copy("FILTER: ") + filter_text_;
                filter_col = pal.accent;
            } else {
                display_filter = zh::localize_copy("Search catalog...");
            }

            const float clip_right = std::max(menu_x + pad_x + 40.0f, badge_x - 8.0f);
            const ImVec2 fsz = f_body->CalcTextSizeA(f_font_sz, FLT_MAX, 0.0f, display_filter.c_str());
            const float fy = snap_px(filter_y + (filter_h - fsz.y) * 0.5f);
            dl->PushClipRect(ImVec2(menu_x + pad_x, filter_y), ImVec2(clip_right, filter_y + filter_h), true);
            dl->AddText(bar_active ? f_bold : f_body, f_font_sz,
                        ImVec2(snap_px(menu_x + pad_x + (bar_active ? 2.0f : 0.0f)), fy),
                        filter_col, display_filter.c_str());
            dl->PopClipRect();
        }

        // -----------------------------------------------------------------
        // 3. Option Rows Background + Smooth Selection Bar + Scroll Bar
        // -----------------------------------------------------------------
        dl->AddRectFilledMultiColor(
            ImVec2(menu_x, list_y), ImVec2(menu_x + menu_w, list_y + list_h),
            scale_alpha(IM_COL32(15, 22, 34, 220), bg_opacity),
            scale_alpha(IM_COL32(15, 22, 34, 220), bg_opacity),
            scale_alpha(IM_COL32(10, 14, 22, 235), bg_opacity),
            scale_alpha(IM_COL32(10, 14, 22, 235), bg_opacity));

        if (total_rows <= 0) {
            const std::string empty_text = zh::localize_copy(filter_text_.empty() ? "No items available" : "No matching items");
            const char* empty_msg = empty_text.c_str();
            const ImVec2 esz = f_body->CalcTextSizeA(body_size, FLT_MAX, 0.0f, empty_msg);
            dl->AddText(f_body, body_size,
                        ImVec2(snap_px(menu_x + pad_x), snap_px(list_y + (row_h - esz.y) * 0.5f)),
                        IM_COL32(148, 163, 184, 200), empty_msg);
        } else {
            // Subtle alternating row stripes for scanability
            for (int vis = 0; vis < visible_rows; ++vis) {
                if ((vis & 1) == 1) {
                    const float ry = list_y + static_cast<float>(vis) * row_h;
                    dl->AddRectFilled(
                        ImVec2(menu_x, ry), ImVec2(menu_x + menu_w, ry + row_h),
                        IM_COL32(255, 255, 255, 5));
                }
            }

            // Smooth exponential interpolation of selection highlight bar
            const int sel_vis = selected_index_ - scroll_offset_;
            const bool sel_in_view = (sel_vis >= 0 && sel_vis < visible_rows && is_selectable(selected_index_));
            if (sel_in_view) {
                const float target_y = list_y + static_cast<float>(sel_vis) * row_h;
                if (!std::isfinite(smooth_sel_y_) || smooth_sel_y_ < 0.0f || clamped_dt <= 0.0f ||
                    std::fabs(smooth_sel_y_ - target_y) > row_h * 6.0f) {
                    smooth_sel_y_ = target_y;
                } else {
                    const float lerp_t = 1.0f - std::exp(-24.0f * clamped_dt);
                    smooth_sel_y_ += (target_y - smooth_sel_y_) * lerp_t;
                    if (std::fabs(smooth_sel_y_ - target_y) < 0.35f) {
                        smooth_sel_y_ = target_y;
                    }
                }

                const float bar_y0 = snap_px(std::clamp(smooth_sel_y_, list_y, list_y + list_h - row_h));
                const float bar_y1 = bar_y0 + row_h;
                const float bar_x1 = has_scrollbar ? (menu_x + menu_w - 7.0f) : (menu_x + menu_w);

                dl->AddRectFilledMultiColor(
                    ImVec2(menu_x, bar_y0), ImVec2(bar_x1, bar_y1),
                    IM_COL32(244, 247, 252, 250), IM_COL32(244, 247, 252, 250),
                    IM_COL32(230, 236, 244, 248), IM_COL32(230, 236, 244, 248));
                // Crisp 3px theme accent indicator on the left edge of active row
                dl->AddRectFilled(
                    ImVec2(menu_x, bar_y0), ImVec2(menu_x + 3.0f, bar_y1),
                    pal.accent);
            }

            const float scroll_reserve = has_scrollbar ? 7.0f : 0.0f;

            // Draw individual rows
            for (int vis = 0; vis < visible_rows; ++vis) {
                const int idx = scroll_offset_ + vis;
                if (idx < 0 || idx >= total_rows) {
                    break;
                }

                const int raw_idx = filtered_indices_[static_cast<std::size_t>(idx)];
                if (raw_idx < 0 || raw_idx >= static_cast<int>(active_page_.rows.size())) {
                    continue;
                }
                const MenuRow& row = active_page_.rows[static_cast<std::size_t>(raw_idx)];
                const float ry0 = list_y + static_cast<float>(vis) * row_h;
                const float ry1 = ry0 + row_h;
                const float rcy = ry0 + row_h * 0.5f;
                const bool is_sel = (idx == selected_index_) && is_selectable(idx);

                if (row.kind == RowKind::SectionHeader) {
                    dl->AddRectFilled(
                        ImVec2(menu_x, ry0), ImVec2(menu_x + menu_w - scroll_reserve, ry1),
                        IM_COL32(0, 0, 0, 72));
                    const std::string hdr = [&row]() {
                        std::string scratch;
                        const char* hit = zh::localize(row.label, scratch);
                        return (hit != nullptr) ? std::string(hit) : to_upper_ascii(row.label);
                    }();
                    const float hdr_size = std::clamp(body_ref * 0.78f, 11.5f, 14.5f) * text_scale;
                    const ImVec2 hsz = f_bold->CalcTextSizeA(hdr_size, FLT_MAX, 0.0f, hdr.c_str());
                    const float hy = snap_px(rcy - hsz.y * 0.5f);
                    dl->AddText(f_bold, hdr_size, ImVec2(menu_x + pad_x, hy), pal.accent, hdr.c_str());
                    const float line_x0 = menu_x + pad_x + hsz.x + 8.0f;
                    const float line_x1 = menu_x + menu_w - pad_x - scroll_reserve;
                    if (line_x0 < line_x1) {
                        dl->AddLine(
                            ImVec2(line_x0, snap_px(rcy)),
                            ImVec2(line_x1, snap_px(rcy)),
                            pal.accent_dim, 1.0f);
                    }
                    continue;
                }

                // Determine right-hand reserved width so label never overlaps right control.
                std::string row_right_scratch;
                const char* row_right = zh::localize(row.right_text, row_right_scratch);
                if (row_right == nullptr) {
                    row_right = row.right_text.c_str();
                }
                float right_reserve = 12.0f * ui_scale + scroll_reserve;
                std::string value_str;
                switch (row.kind) {
                    case RowKind::Submenu:
                        right_reserve = 28.0f * ui_scale + scroll_reserve;
                        if (!row.right_text.empty()) {
                            right_reserve += f_body->CalcTextSizeA(body_size * 0.86f, FLT_MAX, 0.0f, row_right).x + 10.0f * ui_scale;
                        }
                        break;
                    case RowKind::Toggle:
                        right_reserve = 52.0f * text_scale + scroll_reserve;
                        if (!row.right_text.empty()) {
                            right_reserve += f_body->CalcTextSizeA(body_size * 0.86f, FLT_MAX, 0.0f, row_right).x + 10.0f * ui_scale;
                        }
                        break;
                    case RowKind::IntSlider:
                        value_str = row.right_text.empty() ? std::to_string(row.int_val) : std::string(row_right);
                        right_reserve = f_body->CalcTextSizeA(body_size, FLT_MAX, 0.0f, value_str.c_str()).x + 36.0f * ui_scale + scroll_reserve;
                        break;
                    case RowKind::FloatSlider:
                        value_str = format_float_value(row);
                        right_reserve = f_body->CalcTextSizeA(body_size, FLT_MAX, 0.0f, value_str.c_str()).x + 36.0f * ui_scale + scroll_reserve;
                        break;
                    case RowKind::Choice: {
                        if (!row.choices.empty()) {
                            const int ci = std::clamp(row.choice_index, 0, static_cast<int>(row.choices.size()) - 1);
                            value_str = zh::localize_copy(row.choices[static_cast<std::size_t>(ci)]);
                        } else {
                            value_str = std::string(row_right);
                        }
                        right_reserve = f_body->CalcTextSizeA(body_size, FLT_MAX, 0.0f, value_str.c_str()).x + 36.0f * ui_scale + scroll_reserve;
                        break;
                    }
                    case RowKind::Action:
                    case RowKind::SearchTrigger:
                        if (!row.right_text.empty()) {
                            right_reserve = f_body->CalcTextSizeA(body_size, FLT_MAX, 0.0f, row_right).x + 18.0f * ui_scale + scroll_reserve;
                        }
                        break;
                    case RowKind::TextInput: {
                        std::string hint_scratch;
                        const char* hint_en = row.right_text.empty() ? "TYPE..." : row_right;
                        const char* hint = zh::localize(hint_en, hint_scratch);
                        if (hint == nullptr) {
                            hint = hint_en;
                        }
                        right_reserve = f_bold->CalcTextSizeA(body_size * 0.86f, FLT_MAX, 0.0f, hint).x + 18.0f * ui_scale + scroll_reserve;
                        break;
                    }
                    case RowKind::SectionHeader:
                    default:
                        break;
                }

                const ImU32 text_col = is_sel ? IM_COL32(11, 14, 20, 255) : IM_COL32(238, 242, 247, 245);
                ImFont* row_font = is_sel ? f_bold : f_body;
                std::string label_src_scratch;
                const char* label_src_zh = zh::localize(row.label, label_src_scratch);
                const std::string label_src = (label_src_zh != nullptr) ? std::string(label_src_zh) : row.label;
                std::string label_scratch;
                const char* row_label_cstr = resolve_display_text(label_src, row_font, label_scratch);
                const ImVec2 lsz = row_font->CalcTextSizeA(body_size, FLT_MAX, 0.0f, row_label_cstr);
                float lx = menu_x + pad_x + (is_sel ? 2.0f : 0.0f);
                if (row.starred) {
                    const float star_r = std::clamp(body_ref * 0.34f, 4.5f, 6.4f) * text_scale;
                    const ImU32 star_col = is_sel ? IM_COL32(204, 138, 0, 255) : IM_COL32(255, 206, 68, 255);
                    draw_filled_star(dl, lx + star_r, rcy, star_r, star_col);
                    lx += star_r * 2.0f + 6.0f;
                }

                const float ly = snap_px(rcy - lsz.y * 0.5f);
                const float label_clip_max = std::max(lx + 40.0f, menu_x + menu_w - pad_x - right_reserve);

                dl->PushClipRect(ImVec2(menu_x, ry0), ImVec2(label_clip_max, ry1), true);
                dl->AddText(row_font, body_size, ImVec2(lx, ly), text_col, row_label_cstr);
                dl->PopClipRect();

                const float right_edge = menu_x + menu_w - pad_x - scroll_reserve;
                switch (row.kind) {
                    case RowKind::Submenu: {
                        if (!row.right_text.empty()) {
                            const float rsz_font = body_size * 0.86f;
                            const ImVec2 rsz = f_body->CalcTextSizeA(rsz_font, FLT_MAX, 0.0f, row_right);
                            const ImU32 rcol = is_sel ? IM_COL32(42, 52, 68, 225) : IM_COL32(158, 174, 198, 215);
                            dl->AddText(f_body, rsz_font,
                                        ImVec2(snap_px(right_edge - 16.0f * ui_scale - rsz.x),
                                               snap_px(rcy - rsz.y * 0.5f)),
                                        rcol, row_right);
                        }
                        const ImU32 chev_col = is_sel ? IM_COL32(11, 14, 20, 235) : IM_COL32(205, 218, 236, 215);
                        draw_double_chevron_right(dl, right_edge, rcy, 10.0f * ui_scale, chev_col);
                        break;
                    }
                    case RowKind::Toggle:
                        if (!row.right_text.empty()) {
                            const float rsz_font = body_size * 0.86f;
                            const ImVec2 rsz = f_body->CalcTextSizeA(rsz_font, FLT_MAX, 0.0f, row_right);
                            const ImU32 rcol = is_sel ? IM_COL32(42, 52, 68, 225) : IM_COL32(158, 174, 198, 215);
                            const float pill_w_est = std::clamp(body_size * 2.55f, 38.0f * text_scale, 48.0f * text_scale);
                            dl->AddText(f_body, rsz_font,
                                        ImVec2(snap_px(right_edge - pill_w_est - 8.0f * ui_scale - rsz.x),
                                               snap_px(rcy - rsz.y * 0.5f)),
                                        rcol, row_right);
                        }
                        draw_toggle_pill(dl, f_bold, body_size, right_edge, rcy, row.bool_val, is_sel, pal, text_scale);
                        break;
                    case RowKind::IntSlider:
                    case RowKind::FloatSlider:
                    case RowKind::Choice:
                        draw_slider_value(dl, row_font, body_size, right_edge, rcy, value_str, is_sel, pal);
                        break;
                    case RowKind::Action:
                    case RowKind::SearchTrigger:
                        if (!row.right_text.empty()) {
                            const ImVec2 rsz = f_body->CalcTextSizeA(body_size * 0.90f, FLT_MAX, 0.0f, row_right);
                            const ImU32 rcol = is_sel ? IM_COL32(36, 44, 58, 235) : IM_COL32(168, 182, 204, 220);
                            dl->AddText(f_body, body_size * 0.90f,
                                        ImVec2(snap_px(right_edge - rsz.x), snap_px(rcy - rsz.y * 0.5f)),
                                        rcol, row_right);
                        }
                        break;
                    case RowKind::TextInput: {
                        std::string hint_scratch;
                        const char* hint_en = row.right_text.empty() ? "TYPE..." : row_right;
                        const char* hint = zh::localize(hint_en, hint_scratch);
                        if (hint == nullptr) {
                            hint = hint_en;
                        }
                        const ImVec2 rsz = f_bold->CalcTextSizeA(body_size * 0.86f, FLT_MAX, 0.0f, hint);
                        const ImU32 rcol = is_sel ? IM_COL32(20, 28, 40, 235) : pal.accent;
                        dl->AddText(f_bold, body_size * 0.86f,
                                    ImVec2(snap_px(right_edge - rsz.x), snap_px(rcy - rsz.y * 0.5f)),
                                    rcol, hint);
                        break;
                    }
                    case RowKind::SectionHeader:
                    default:
                        break;
                }
            }

            // Smooth vertical scrollbar track & exponentially smoothed thumb
            if (has_scrollbar) {
                const int max_scroll = std::max(1, total_rows - visible_rows);
                const float target_frac = std::clamp(
                    static_cast<float>(scroll_offset_) / static_cast<float>(max_scroll), 0.0f, 1.0f);
                if (!std::isfinite(smooth_scroll_frac_) || smooth_scroll_frac_ < 0.0f || clamped_dt <= 0.0f) {
                    smooth_scroll_frac_ = target_frac;
                } else {
                    const float lerp_t = 1.0f - std::exp(-20.0f * clamped_dt);
                    smooth_scroll_frac_ += (target_frac - smooth_scroll_frac_) * lerp_t;
                    if (std::fabs(smooth_scroll_frac_ - target_frac) < 0.002f) {
                        smooth_scroll_frac_ = target_frac;
                    }
                }

                const float track_w = 3.0f;
                const float track_x1 = menu_x + menu_w - 2.5f;
                const float track_x0 = track_x1 - track_w;
                const float track_y0 = list_y + 4.0f;
                const float track_y1 = list_y + list_h - 4.0f;
                const float track_h = std::max(8.0f, track_y1 - track_y0);

                dl->AddRectFilled(
                    ImVec2(track_x0, track_y0), ImVec2(track_x1, track_y1),
                    IM_COL32(255, 255, 255, 22), 1.5f);

                const float ratio = static_cast<float>(visible_rows) / static_cast<float>(total_rows);
                const float thumb_h = std::clamp(track_h * ratio, 18.0f, track_h);
                const float thumb_y0 = snap_px(track_y0 + (track_h - thumb_h) * std::clamp(smooth_scroll_frac_, 0.0f, 1.0f));
                const float thumb_y1 = std::min(track_y1, thumb_y0 + thumb_h);

                dl->AddRectFilled(
                    ImVec2(track_x0, thumb_y0), ImVec2(track_x1, thumb_y1),
                    pal.accent, 1.5f);
            } else {
                smooth_scroll_frac_ = -1.0f;
            }
        }

        // -----------------------------------------------------------------
        // 4. Bottom Chevron Footer Bar
        // -----------------------------------------------------------------
        dl->AddRectFilled(
            ImVec2(menu_x, footer_y),
            ImVec2(menu_x + menu_w, footer_y + footer_h),
            scale_alpha(pal.footer_bg, bg_opacity));
        dl->AddLine(
            ImVec2(menu_x, footer_y),
            ImVec2(menu_x + menu_w, footer_y),
            IM_COL32(255, 255, 255, 26), 1.0f);

        const bool can_scroll_up = (scroll_offset_ > 0) || (selectable_total > 1);
        const bool can_scroll_dn = (scroll_offset_ + visible_rows < total_rows) || (selectable_total > 1);
        const ImU32 up_col = can_scroll_up ? IM_COL32(236, 242, 250, 235) : IM_COL32(140, 154, 174, 90);
        const ImU32 dn_col = can_scroll_dn ? IM_COL32(236, 242, 250, 235) : IM_COL32(140, 154, 174, 90);
        draw_up_down_chevrons(dl, snap_px(menu_x + menu_w * 0.5f), snap_px(footer_y + footer_h * 0.5f),
                              up_col, dn_col);

        const float foot_size = std::clamp(body_ref * 0.78f, 11.5f, 14.5f) * text_scale;
        const ImVec2 fcnt_sz = f_bold->CalcTextSizeA(foot_size, FLT_MAX, 0.0f, counter_buf);
        dl->AddText(f_bold, foot_size,
                    ImVec2(snap_px(menu_x + menu_w - pad_x - fcnt_sz.x),
                           snap_px(footer_y + (footer_h - fcnt_sz.y) * 0.5f)),
                    IM_COL32(198, 210, 226, 215), counter_buf);

        if (!nav_stack_.empty()) {
            std::string back_scratch;
            const char* back_en = settings_.gamepad_enabled ? "BACK (B)" : "BACK";
            const char* back_hint = zh::localize(back_en, back_scratch);
            if (back_hint == nullptr) {
                back_hint = back_en;
            }
            const ImVec2 bsz = f_body->CalcTextSizeA(foot_size, FLT_MAX, 0.0f, back_hint);
            dl->AddText(f_body, foot_size,
                        ImVec2(menu_x + pad_x, snap_px(footer_y + (footer_h - bsz.y) * 0.5f)),
                        IM_COL32(150, 166, 188, 185), back_hint);
        }

        // Crisp 1px outer frame around main menu column
        dl->AddRect(
            ImVec2(menu_x, menu_y),
            ImVec2(menu_x + menu_w, footer_y + footer_h),
            IM_COL32(255, 255, 255, 22), 0.0f, ImDrawFlags_None, 1.0f);

        // -----------------------------------------------------------------
        // 5. Separate Description Footer Box (5px vertical gap)
        // -----------------------------------------------------------------
        std::string desc_text;
        if (const MenuRow* sel = selected_row()) {
            desc_text = zh::localize_copy(sel->description);
        }
        std::string desc_scratch;
        const char* desc_cstr = desc_text.empty() ? "" : resolve_display_text(desc_text, f_body, desc_scratch);
        constexpr int kLargePageHintMinRows = 24;
        const bool show_fast_scroll_hint = (selectable_total > kLargePageHintMinRows);
        std::string hint_buf;
        if (text_input_active_) {
            hint_buf = zh::localize_copy("Type name or 0xHash | Enter: Confirm | Backspace: Del | Esc: Cancel");
        } else if (filter_active_) {
            hint_buf = zh::localize_copy(show_fast_scroll_hint
                ? "Type to filter | Up/Down | PgUp/PgDn: Fast | Enter: Select | Esc: Clear"
                : "Type to filter | Up/Down/PgUp/PgDn: Nav | Enter: Select | Esc: Clear");
        } else if (settings_.gamepad_enabled) {
            hint_buf = zh::localize_copy(show_fast_scroll_hint
                           ? "Arrows/D-Pad: Nav | PgUp/PgDn: Fast | Enter/A | Back/B | F4/"
                           : "Arrows/D-Pad: Nav | Enter/A: Select | Back/B | F4/") +
                       gamepad_combo_short_hint(settings_.gamepad_combo);
        } else {
            hint_buf = zh::localize_copy(show_fast_scroll_hint
                ? "Arrows: Nav | PgUp/PgDn: Fast | Enter: Select | Back | F4: Hide"
                : "Arrows/PgUp/PgDn: Nav | Enter: Select | Backspace: Back | F4: Hide");
        }
        const char* hint_str = hint_buf.c_str();

        const float desc_y = footer_y + footer_h + snap_px(5.0f * ui_scale);
        const float wrap_w = std::max(60.0f, menu_w - pad_x * 2.0f);
        const float desc_font_size = std::clamp(body_ref * 0.88f, 11.0f, 25.0f) * text_scale;
        const float hint_font_size = std::clamp(body_ref * 0.72f, 9.5f, 20.5f) * text_scale;

        const ImVec2 desc_sz = desc_text.empty()
            ? ImVec2(0.0f, 0.0f)
            : f_body->CalcTextSizeA(desc_font_size, FLT_MAX, wrap_w, desc_cstr);
        const ImVec2 hint_sz = f_body->CalcTextSizeA(hint_font_size, FLT_MAX, wrap_w, hint_str);

        const float top_pad = snap_px(9.0f * ui_scale);
        const float bot_pad = snap_px(7.0f * ui_scale);
        const float mid_gap = desc_text.empty() ? 0.0f : snap_px(7.0f * ui_scale);
        const float desc_h = snap_px(top_pad + desc_sz.y + mid_gap + (desc_text.empty() ? 0.0f : snap_px(6.0f * ui_scale)) + hint_sz.y + bot_pad);

        draw_drop_shadow(dl, ImVec2(menu_x, desc_y), ImVec2(menu_x + menu_w, desc_y + desc_h));
        dl->AddRectFilledMultiColor(
            ImVec2(menu_x, desc_y), ImVec2(menu_x + menu_w, desc_y + desc_h),
            scale_alpha(IM_COL32(13, 19, 30, 232), bg_opacity),
            scale_alpha(IM_COL32(13, 19, 30, 232), bg_opacity),
            scale_alpha(IM_COL32(8, 12, 20, 242), bg_opacity),
            scale_alpha(IM_COL32(8, 12, 20, 242), bg_opacity));
        dl->AddRect(
            ImVec2(menu_x, desc_y), ImVec2(menu_x + menu_w, desc_y + desc_h),
            IM_COL32(255, 255, 255, 20), 0.0f, ImDrawFlags_None, 1.0f);

        // Crisp 2px top theme hairline
        dl->AddRectFilled(
            ImVec2(menu_x, desc_y), ImVec2(menu_x + menu_w, desc_y + 2.0f),
            pal.accent);

        float cur_y = desc_y + top_pad;
        if (!desc_text.empty()) {
            dl->AddText(f_body, desc_font_size, ImVec2(menu_x + pad_x, snap_px(cur_y)),
                        IM_COL32(226, 233, 244, 242), desc_cstr, nullptr, wrap_w);
            cur_y += desc_sz.y + mid_gap;
            dl->AddLine(
                ImVec2(menu_x + pad_x, snap_px(cur_y)),
                ImVec2(menu_x + menu_w - pad_x, snap_px(cur_y)),
                IM_COL32(255, 255, 255, 20), 1.0f);
            cur_y += snap_px(6.0f * ui_scale);
        }

        dl->AddText(f_body, hint_font_size, ImVec2(menu_x + pad_x, snap_px(cur_y)),
                    IM_COL32(148, 163, 184, 215), hint_str, nullptr, wrap_w);

        const float exact_h = std::clamp((desc_y + desc_h) - menu_y, 16.0f, std::max(16.0f, screen_h - menu_y));
        const float exact_w = std::clamp(menu_w, 16.0f, std::max(16.0f, screen_w - menu_x));
        last_menu_bounds_ = MenuPanelBounds{menu_x, menu_y, exact_w, exact_h};
        last_bounds_screen_w_ = screen_w;
        last_bounds_screen_h_ = screen_h;
    } else {
        last_menu_bounds_ = {};
        last_bounds_screen_w_ = 0.0f;
        last_bounds_screen_h_ = 0.0f;
    }

    // Live toast notification pill (bottom-center, smooth fade-out).
    draw_toast(dl, screen_w, screen_h, f_body, toast_copy, toast_rem, pal, hud_scale);
}

} // namespace vise_menu
