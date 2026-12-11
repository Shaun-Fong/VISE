// The UI kit's game atlas: the game's own font glyphs and button icons drawn
// into one RGBA picture, packed as scripts/make-ui-kit-atlas.py packs it.
//
// Inputs are the bytes of the game's gfxfontlib_efigs.gfx and
// input_icons.gfx, read at run time; nothing is stored on disk.

#ifndef VISE_KIT_ATLAS_HPP
#define VISE_KIT_ATLAS_HPP

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace vise::core {

struct KitGlyph {
    uint32_t code = 0u;
    uint16_t x = 0u;
    uint16_t y = 0u;
    uint16_t w = 0u;
    uint16_t h = 0u;
    int16_t xoff = 0;
    int16_t advance = 0;
};

struct KitFont {
    std::string face; // plain, bold, condensed, heavy
    uint32_t size = 0u;
    int32_t line = 0;
    int32_t ascent = 0;
    int32_t descent = 0;
    int32_t pad = 0;
    int32_t cap_top = 0; // first row of 'H' with alpha >= 128
    int32_t cap = 0;     // rows of 'H' with alpha >= 128
    std::vector<KitGlyph> glyphs;
};

struct KitIcon {
    std::string name; // btn_a, btn_dpad_up, ...
    uint16_t x = 0u;
    uint16_t y = 0u;
    uint16_t w = 0u;
    uint16_t h = 0u;
};

struct KitAtlas {
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba; // width * height * 4, straight alpha
    std::vector<KitIcon> shapes; // the kit's own: white, circle, ring, ... backdrop
    std::vector<KitFont> fonts;
    std::vector<KitIcon> icons; // lock, arrow_right, arrow_left, tick (shapes), then buttons
};

inline constexpr uint32_t kit_atlas_width = 2048u;
inline constexpr uint32_t kit_atlas_max_height = 4096u;

// In make-ui-kit-atlas.py's order: the kit's own shapes, the button icons,
// then the four faces at 30 and 60 px (characters 32-126 and the kit's
// extras), placed size by size so the game's own fonts fit 2048x1024.
// Every face must be there; a missing button is left out (the kit
// keeps its stand-in for it).
bool build_kit_atlas(std::span<const uint8_t> fontlib,
                     std::span<const uint8_t> icons,
                     KitAtlas& out,
                     std::string& reason);

} // namespace vise::core

#endif // VISE_KIT_ATLAS_HPP
