// Small GFX files built in memory for tests: fonts with a square 'H' and
// icon exports with a red square or a stroked line. Shared by the GFX reader
// tests and the game UI atlas tests.

#ifndef VISE_TEST_GFX_TEST_FILES_HPP
#define VISE_TEST_GFX_TEST_FILES_HPP

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace gfx_test {

struct BitWriter {
    std::vector<uint8_t> bytes;
    int bit = 0;

    void ub(uint32_t value, int n)
    {
        for (int i = n - 1; i >= 0; --i) {
            if (bit == 0)
                bytes.push_back(0);
            if ((value >> i) & 1u)
                bytes.back() |= static_cast<uint8_t>(0x80u >> bit);
            bit = (bit + 1) & 7;
        }
    }
    void sb(int32_t value, int n) { ub(static_cast<uint32_t>(value) & ((1u << n) - 1u), n); }
};

inline void u8(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v));
}
inline void u16(std::vector<uint8_t>& out, uint32_t v)
{
    u8(out, v & 0xFFu);
    u8(out, (v >> 8) & 0xFFu);
}
inline void u32(std::vector<uint8_t>& out, uint32_t v)
{
    u16(out, v & 0xFFFFu);
    u16(out, v >> 16);
}
inline void text(std::vector<uint8_t>& out, const std::string& s)
{
    out.insert(out.end(), s.begin(), s.end());
}

inline void tag(std::vector<uint8_t>& out, uint32_t code, const std::vector<uint8_t>& body)
{
    u16(out, (code << 6) | 63u);
    u32(out, static_cast<uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
}

// The GFX header and frame fields around a list of tags.
inline std::vector<uint8_t> gfx_file(const std::vector<uint8_t>& tags)
{
    std::vector<uint8_t> body;
    BitWriter frame;
    frame.ub(0, 5); // RECT with 0-bit fields
    body.insert(body.end(), frame.bytes.begin(), frame.bytes.end());
    u16(body, 30 << 8); // frame rate
    u16(body, 1);       // frame count
    body.insert(body.end(), tags.begin(), tags.end());
    u16(body, 0); // end
    std::vector<uint8_t> file = {'G', 'F', 'X', 10};
    u32(file, static_cast<uint32_t>(body.size() + 8u));
    file.insert(file.end(), body.begin(), body.end());
    return file;
}

// A square from (0,-10240) to (10240,0) twips: above the baseline.
inline std::vector<uint8_t> square_glyph()
{
    BitWriter w;
    w.ub(1, 4); // fill bits
    w.ub(0, 4); // line bits
    w.ub(0, 1); // style change: move + fill style 1
    w.ub(0x05, 5);
    w.ub(16, 5);
    w.sb(0, 16);
    w.sb(-10240, 16);
    w.ub(1, 1);
    const auto line = [&w](int32_t dx, int32_t dy) {
        w.ub(1, 1);  // edge
        w.ub(1, 1);  // straight
        w.ub(14, 4); // 16 bits
        w.ub(0, 1);
        if (dx == 0) {
            w.ub(1, 1); // vertical
            w.sb(dy, 16);
        } else {
            w.ub(0, 1); // horizontal
            w.sb(dx, 16);
        }
    };
    line(10240, 0);
    line(0, 10240);
    line(-10240, 0);
    line(0, -10240);
    w.ub(0, 1); // end of shape
    w.ub(0, 5);
    return w.bytes;
}

// DefineFont3 with one glyph 'H' (the square, or `shape`), ascent 16384,
// descent 4096.
inline std::vector<uint8_t> font_tag_body(const std::string& name,
                                          const std::vector<uint8_t>& shape = square_glyph())
{
    std::vector<uint8_t> body;
    u16(body, 1);   // font id
    u8(body, 0x84); // has layout, wide codes
    u8(body, 0);    // language
    u8(body, static_cast<uint32_t>(name.size()));
    text(body, name);
    u16(body, 1); // glyphs
    u16(body, 4);                                         // offset of glyph 0
    u16(body, 4u + static_cast<uint32_t>(shape.size())); // code table offset
    body.insert(body.end(), shape.begin(), shape.end());
    u16(body, 'H');
    u16(body, 16384); // ascent
    u16(body, 4096);  // descent
    u16(body, 0);     // leading
    u16(body, 10240); // advance
    u8(body, 0);      // bounds RECT (no bits)
    u16(body, 0);     // kerning count
    return body;
}

inline std::vector<uint8_t> font_file(const std::vector<std::string>& names)
{
    std::vector<uint8_t> tags;
    tag(tags, 9, {0, 0, 0}); // background colour (skipped)
    for (const auto& name : names)
        tag(tags, 75, font_tag_body(name));
    return gfx_file(tags);
}

// DefineShape3 `id`: a solid square of `side` twips, or (line_width > 0) a
// horizontal line `side` twips long in white.
inline std::vector<uint8_t> shape_tag_body(uint32_t id, int32_t side, uint32_t line_width,
                                           uint8_t r = 255, uint8_t g = 0, uint8_t b = 0)
{
    std::vector<uint8_t> shape;
    u16(shape, id);
    {
        BitWriter bounds;
        bounds.ub(0, 5);
        shape.insert(shape.end(), bounds.bytes.begin(), bounds.bytes.end());
    }
    BitWriter w;
    if (line_width == 0u) {
        u8(shape, 1); // one solid fill
        u8(shape, 0);
        u8(shape, r);
        u8(shape, g);
        u8(shape, b);
        u8(shape, 255);
        u8(shape, 0); // no lines
        w.ub(1, 4);
        w.ub(0, 4);
        w.ub(0, 1);
        w.ub(0x05, 5); // move + fill style 1
    } else {
        u8(shape, 0); // no fills
        u8(shape, 1); // one line, white
        u16(shape, line_width);
        u8(shape, 255);
        u8(shape, 255);
        u8(shape, 255);
        u8(shape, 255);
        w.ub(0, 4);
        w.ub(1, 4);
        w.ub(0, 1);
        w.ub(0x09, 5); // move + line style
    }
    w.ub(14, 5);
    w.sb(0, 14);
    w.sb(0, 14);
    w.ub(1, 1);
    const auto line = [&w](int32_t dx, int32_t dy) {
        w.ub(1, 1);
        w.ub(1, 1);
        w.ub(12, 4); // 14 bits
        w.ub(0, 1);
        if (dx == 0) {
            w.ub(1, 1);
            w.sb(dy, 14);
        } else {
            w.ub(0, 1);
            w.sb(dx, 14);
        }
    };
    line(side, 0);
    if (line_width == 0u) {
        line(0, side);
        line(-side, 0);
        line(0, -side);
    }
    w.ub(0, 1);
    w.ub(0, 5);
    shape.insert(shape.end(), w.bytes.begin(), w.bytes.end());
    return shape;
}

// A one-frame sprite placing `character` at depth 1.
inline std::vector<uint8_t> sprite_tag_body(uint32_t id, uint32_t character)
{
    std::vector<uint8_t> out;
    u16(out, id);
    u16(out, 1); // frames
    std::vector<uint8_t> place;
    u8(place, 0x02); // has character
    u16(place, 1);   // depth
    u16(place, character);
    tag(out, 26, place);
    u16(out, 1u << 6); // show frame
    u16(out, 0);       // end
    return out;
}

// Each export is a sprite holding its own shape: a red 400-twip square, or
// (second == true) a white 400-twip line 40 twips wide.
inline std::vector<uint8_t> icon_file(const std::vector<std::pair<std::string, bool>>& exports)
{
    std::vector<uint8_t> tags;
    std::vector<uint8_t> table;
    u16(table, static_cast<uint32_t>(exports.size()));
    uint32_t id = 1u;
    for (const auto& [name, is_line] : exports) {
        tag(tags, 32, shape_tag_body(id, 400, is_line ? 40u : 0u));
        tag(tags, 39, sprite_tag_body(id + 1u, id));
        u16(table, id + 1u);
        text(table, name);
        u8(table, 0);
        id += 2u;
    }
    tag(tags, 56, table);
    return gfx_file(tags);
}

} // namespace gfx_test

#endif // VISE_TEST_GFX_TEST_FILES_HPP
