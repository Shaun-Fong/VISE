// vise_swf_dump: prints what vise::swf makes of a GFX file, for
// scripts/test-swf-raster.py to compare with scripts/ui_kit_swf_font.py and
// scripts/ui_kit_swf_icons.py.
//
//   vise_swf_dump font <gfx> <font> <px> <code,code,...>
//     line 1: ascent descent line
//     then one line per glyph: code w h xoff advance <alpha as hex>
//   vise_swf_dump icon <gfx> <export> <scale> <pad>
//     one line: w h <rgba as hex>
//   vise_swf_dump exports <gfx>
//     one export name a line
//   vise_swf_dump atlas <fontlib gfx> <icons gfx> <out.png>
//     the kit's game atlas as an uncompressed PNG, and its counts

#include <vise/kit_atlas.hpp>
#include <vise/swf_raster.hpp>

#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace {

// False for anything that is not a readable regular file (a folder included).
bool read_file(const char* path, std::vector<uint8_t>& out)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec)
        return false;
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return false;
        out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return !in.bad();
    } catch (...) {
        out.clear();
        return false;
    }
}

std::vector<uint32_t> parse_codes(const std::string& text)
{
    std::vector<uint32_t> codes;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t comma = text.find(',', at);
        const std::string part = text.substr(at, comma == std::string::npos ? std::string::npos
                                                                             : comma - at);
        if (!part.empty())
            codes.push_back(static_cast<uint32_t>(std::strtoul(part.c_str(), nullptr, 10)));
        if (comma == std::string::npos)
            break;
        at = comma + 1u;
    }
    return codes;
}

int font_command(int argc, char** argv)
{
    if (argc < 6) {
        std::fprintf(stderr, "usage: vise_swf_dump font <gfx> <font> <px> <codes>\n");
        return 2;
    }
    std::vector<uint8_t> file;
    if (!read_file(argv[2], file)) {
        std::fprintf(stderr, "cannot read %s\n", argv[2]);
        return 2;
    }
    const auto codes = parse_codes(argv[5]);
    vise::swf::FontRaster raster;
    std::string why;
    if (!vise::swf::rasterize_font(file, argv[3], std::atoi(argv[4]), codes, raster, why)) {
        std::fprintf(stderr, "failed: %s\n", why.c_str());
        return 1;
    }
    std::printf("%d %d %d\n", raster.ascent, raster.descent, raster.line);
    for (const auto& glyph : raster.glyphs) {
        std::printf("%u %d %d %d %d ", glyph.code, glyph.w, glyph.h, glyph.xoff, glyph.advance);
        for (const uint8_t a : glyph.alpha)
            std::printf("%02x", a);
        std::printf("\n");
    }
    return 0;
}

int icon_command(int argc, char** argv)
{
    if (argc < 6) {
        std::fprintf(stderr, "usage: vise_swf_dump icon <gfx> <export> <scale> <pad>\n");
        return 2;
    }
    std::vector<uint8_t> file;
    if (!read_file(argv[2], file)) {
        std::fprintf(stderr, "cannot read %s\n", argv[2]);
        return 2;
    }
    vise::swf::IconBitmap icon;
    std::string why;
    if (!vise::swf::render_icon(file, argv[3], std::strtod(argv[4], nullptr), std::atoi(argv[5]),
                                icon, why)) {
        std::fprintf(stderr, "failed: %s\n", why.c_str());
        return 1;
    }
    std::printf("%d %d ", icon.w, icon.h);
    for (const uint8_t v : icon.rgba)
        std::printf("%02x", v);
    std::printf("\n");
    return 0;
}

int exports_command(int argc, char** argv)
{
    std::vector<uint8_t> file;
    if (argc < 3 || !read_file(argv[2], file)) {
        std::fprintf(stderr, "usage: vise_swf_dump exports <gfx>\n");
        return 2;
    }
    for (const auto& name : vise::swf::list_exports(file))
        std::printf("%s\n", name.c_str());
    return 0;
}

uint32_t crc32_of(const uint8_t* data, std::size_t size, uint32_t crc = 0xFFFFFFFFu)
{
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

void put_be32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<uint8_t>(v >> shift));
}

void chunk(std::vector<uint8_t>& png, const char* type, const std::vector<uint8_t>& data)
{
    put_be32(png, static_cast<uint32_t>(data.size()));
    const std::size_t start = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    put_be32(png, crc32_of(png.data() + start, png.size() - start) ^ 0xFFFFFFFFu);
}

// RGBA PNG with stored (uncompressed) deflate blocks: no zlib needed.
bool write_png(const char* path, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba)
{
    std::vector<uint8_t> raw;
    raw.reserve((static_cast<std::size_t>(w) * 4u + 1u) * h);
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0u);
        const auto row = rgba.begin() + static_cast<std::ptrdiff_t>(y) * w * 4;
        raw.insert(raw.end(), row, row + static_cast<std::ptrdiff_t>(w) * 4);
    }
    std::vector<uint8_t> z = {0x78u, 0x01u};
    for (std::size_t at = 0; at < raw.size() || at == 0;) {
        const std::size_t n = std::min<std::size_t>(65535u, raw.size() - at);
        z.push_back(at + n >= raw.size() ? 1u : 0u);
        z.push_back(static_cast<uint8_t>(n));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n));
        z.push_back(static_cast<uint8_t>(~n >> 8));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(at),
                 raw.begin() + static_cast<std::ptrdiff_t>(at + n));
        at += n;
        if (n == 0)
            break;
    }
    uint32_t a = 1u, b = 0u;
    for (const uint8_t v : raw) {
        a = (a + v) % 65521u;
        b = (b + a) % 65521u;
    }
    put_be32(z, (b << 16) | a);
    std::vector<uint8_t> png = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<uint8_t> ihdr;
    put_be32(ihdr, w);
    put_be32(ihdr, h);
    ihdr.insert(ihdr.end(), {8u, 6u, 0u, 0u, 0u});
    chunk(png, "IHDR", ihdr);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return !!out;
}

int atlas_command(int argc, char** argv)
{
    std::vector<uint8_t> fontlib;
    std::vector<uint8_t> icons;
    if (argc < 5 || !read_file(argv[2], fontlib) || !read_file(argv[3], icons)) {
        std::fprintf(stderr, "usage: vise_swf_dump atlas <fontlib gfx> <icons gfx> <out.png>\n");
        return 2;
    }
    vise::core::KitAtlas atlas;
    std::string why;
    if (!vise::core::build_kit_atlas(fontlib, icons, atlas, why)) {
        std::fprintf(stderr, "failed: %s\n", why.c_str());
        return 1;
    }
    std::size_t glyphs = 0u;
    for (const auto& font : atlas.fonts) {
        glyphs += font.glyphs.size();
        std::printf("%s %u: line %d ascent %d descent %d cap_top %d cap %d, %zu glyphs\n",
                    font.face.c_str(), font.size, font.line, font.ascent, font.descent,
                    font.cap_top, font.cap, font.glyphs.size());
    }
    for (const auto& font : atlas.fonts) {
        std::printf("font %s %u %d %d %d %d %d %d:", font.face.c_str(), font.size, font.line,
                    font.ascent, font.descent, font.pad, font.cap_top, font.cap);
        for (const auto& g : font.glyphs)
            std::printf(" %u,%u,%u,%u,%u,%d,%d", g.code, g.x, g.y, g.w, g.h, g.xoff, g.advance);
        std::printf("\n");
    }
    for (const auto& r : atlas.shapes)
        std::printf("shape %s %u %u %u %u\n", r.name.c_str(), r.x, r.y, r.w, r.h);
    for (const auto& r : atlas.icons)
        std::printf("icon %s %u %u %u %u\n", r.name.c_str(), r.x, r.y, r.w, r.h);
    std::printf("%ux%u, %zu fonts, %zu glyphs, %zu shapes, %zu icons\n", atlas.width, atlas.height,
                atlas.fonts.size(), glyphs, atlas.shapes.size(), atlas.icons.size());
    if (!write_png(argv[4], atlas.width, atlas.height, atlas.rgba)) {
        std::fprintf(stderr, "could not write %s (does its folder exist?)\n", argv[4]);
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const std::string command = argc >= 2 ? argv[1] : "";
    if (command == "font")
        return font_command(argc, argv);
    if (command == "icon")
        return icon_command(argc, argv);
    if (command == "exports")
        return exports_command(argc, argv);
    if (command == "atlas")
        return atlas_command(argc, argv);
    std::fprintf(stderr, "usage: vise_swf_dump font|icon|exports|atlas ...\n");
    return 2;
}
