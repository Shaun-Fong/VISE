// 图标影片改写引擎：GFX tag 流解析、克隆原版字符、生成 TEST 字母 / 色块拼图、
// 测试图解码。纯字节层，不碰菜单与钩子。详见 ac_gfx.hpp。

#include "ac_common.hpp"
#include "ac_gfx.hpp"

// false（默认）= 只追加测试类 + DoABC，原字符定义不动，靠 getDefinition 重定向切换。
//                实测游戏确实按类名查图标（trace 里 alt-hit 命中），所以开关打开/关闭
//                只影响 getDefinition 的返回值：界面不用重新加载影片也能切。
// true = 原地替换原字符定义：TEST 一定能显示，但关掉开关后已经加载的界面仍是 TEST，
//        要等重新加载影片才恢复，只作为兜底模式保留。
// 1 = 只追加测试类 + 靠 getDefinition 重定向，绝不动原字符定义。这样开关关掉后任何
// 界面都能恢复原版；代价是设置页这类缓存了原始类实例的界面永远保持原版，不显示图片。

// 测试图片的呈现方式（ini 键 icon_test_image）：
//   3 = 色块拼图（默认：把图缩成 20x20 色块，用纯色矩形画出来；只用已验证的纯色填充）
//   2 = 位图填充（DefineBitsLossless2 + 0x41 位图填充；这版 Scaleform 会崩，留作对照）
//   1 = 只加 DefineBitsLossless2 标签，形状仍画 TEST 字母（对照用）
//   0 = 完全不碰位图，回到纯字母版本

// 图标格子的边长（Twips）。0 = 按原图标的形状边界自动测量；量出来不合理时可以用
// ini 键 icon_test_cell 强制指定（例如 icon_test_cell=1220）。

std::uint16_t gfx_u16(const std::vector<std::uint8_t>& bytes, std::size_t at) {
    return static_cast<std::uint16_t>(bytes[at]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[at + 1]) << 8);
}

void gfx_put_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

// 同一按钮在不同状态/不同键下各生成一个变体类：主类名 + "_" + 键名。
// 只保留字母数字和下划线，保证是合法的 AS3 标识符。
std::string gfx_icon_variant_class(const std::string& class_name, const std::string& key) {
    const std::size_t base = sizeof(kIconClassPrefix) - 1;
    if (key.empty() || class_name.size() <= base ||
        class_name.compare(0, base, kIconClassPrefix) != 0) {
        return {};
    }
    std::string safe;
    for (const char c : key) {
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            c == '_') {
            safe.push_back(c);
        } else {
            safe.push_back('_');
        }
    }
    if (safe.empty()) {
        return {};
    }
    return std::string(kTestClassPrefix) + class_name.substr(base) + "_" + safe;
}

// 按 SWF 的 tag 流遍历 [first, limit) 区间；clips 里遇到 END 就停。
bool gfx_tag_stream(const std::vector<std::uint8_t>& bytes, std::size_t first,
                    std::size_t limit, std::vector<GfxTag>& out) {
    std::size_t at = first;
    while (at + 2 <= limit) {
        const std::uint16_t head = gfx_u16(bytes, at);
        const std::uint16_t code = static_cast<std::uint16_t>(head >> 6);
        std::size_t body = at + 2;
        std::size_t length = static_cast<std::size_t>(head & 0x3Fu);
        if ((head & 0x3Fu) == kTagLong) {
            if (at + 6 > limit) {
                return false;
            }
            length = static_cast<std::size_t>(bytes[at + 2]) |
                     (static_cast<std::size_t>(bytes[at + 3]) << 8) |
                     (static_cast<std::size_t>(bytes[at + 4]) << 16) |
                     (static_cast<std::size_t>(bytes[at + 5]) << 24);
            body = at + 6;
        }
        if (body > limit || length > limit - body) {
            return false;
        }
        out.push_back(GfxTag{code, at, body, body + length});
        at = body + length;
        if (code == kTagEnd) {
            return true;
        }
    }
    return at == limit;
}

// 校验 GFX 头（8 字节 magic+长度），返回第一个 tag 的偏移并解析整个 tag 流。
void trace_stage(const char* stage);

bool gfx_split_movie(const std::vector<std::uint8_t>& bytes, std::size_t& first,
                     std::vector<GfxTag>& tags) {
    if (bytes.size() < 13 || bytes[0] != 'G' || bytes[1] != 'F' || bytes[2] != 'X') {
        return false;
    }
    const std::uint32_t declared = static_cast<std::uint32_t>(bytes[4]) |
                                   (static_cast<std::uint32_t>(bytes[5]) << 8) |
                                   (static_cast<std::uint32_t>(bytes[6]) << 16) |
                                   (static_cast<std::uint32_t>(bytes[7]) << 24);
    if (static_cast<std::size_t>(declared) != bytes.size()) {
        return false;
    }
    const unsigned field_bits = static_cast<unsigned>(bytes[8] >> 3);
    const std::size_t rect_bytes = (5u + 4u * field_bits + 7u) / 8u;
    first = 8 + rect_bytes + 4;
    if (first >= bytes.size()) {
        return false;
    }
    {
        char marker[128]{};
        std::snprintf(marker, sizeof(marker), "aug:hdr bits=%u first=%zu size=%zu",
                      field_bits, first, bytes.size());
        trace_stage(marker);
    }
    if (!gfx_tag_stream(bytes, first, bytes.size(), tags)) {
        return false;
    }
    {
        char marker[96]{};
        std::snprintf(marker, sizeof(marker), "aug:tags %zu", tags.size());
        trace_stage(marker);
    }
    return true;
}

void gfx_append_tag(std::vector<std::uint8_t>& out, std::uint16_t code,
                    const std::vector<std::uint8_t>& body) {
    if (body.size() < 0x3Fu) {
        gfx_put_u16(out, static_cast<std::uint16_t>((code << 6) | body.size()));
    } else {
        gfx_put_u16(out, static_cast<std::uint16_t>((code << 6) | kTagLong));
        const std::uint32_t length = static_cast<std::uint32_t>(body.size());
        out.push_back(static_cast<std::uint8_t>(length & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((length >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((length >> 24) & 0xFFu));
    }
    out.insert(out.end(), body.begin(), body.end());
}

// MSB 先写的位流（GFX shape 编码用）。
struct GfxBits {
    std::vector<std::uint8_t> bytes;
    int free = 0;

    void put(std::uint32_t value, int count) {
        for (int bit = count - 1; bit >= 0; --bit) {
            const std::uint32_t one = (value >> bit) & 1u;
            if (free == 0) {
                bytes.push_back(0);
                free = 8;
            }
            bytes.back() = static_cast<std::uint8_t>(bytes.back() |
                                                     static_cast<std::uint8_t>(one << (free - 1)));
            --free;
        }
    }

    void put_signed(std::int32_t value, int count) {
        const std::uint32_t raw = static_cast<std::uint32_t>(value);
        const std::uint32_t mask = (count >= 32) ? 0xFFFFFFFFu : ((1u << count) - 1u);
        put(raw & mask, count);
    }

    static int width(std::uint32_t value) {
        std::uint32_t spread = value ^ (value >> 31);
        int bits = 1;
        while (spread > 1u) {
            spread >>= 1;
            ++bits;
        }
        return bits;
    }

    // SWF 的有符号字段：位宽必须能同时容纳符号位（100 用 7 位会被读成 -28，
    // 所以这里求的是二补数的最小位宽，100 -> 8）。
    static int signed_width(std::int32_t value) {
        for (int bits = 1; bits < 32; ++bits) {
            const std::int64_t min = -(static_cast<std::int64_t>(1) << (bits - 1));
            const std::int64_t max = (static_cast<std::int64_t>(1) << (bits - 1)) - 1;
            if (value >= min && value <= max) {
                return bits;
            }
        }
        return 32;
    }
};

// 读 DefineShape3 的包围盒：body+2 起是 RECT = 5 位字段宽度 + 4 个有符号字段
// （字段紧接着 5 位宽度，整个 RECT 结束后才按字节对齐，中间没有 3 位填充）。
bool gfx_shape_bounds(const std::vector<std::uint8_t>& bytes, const GfxTag& tag, ShapeBounds& bounds) {
    if (tag.end < tag.body + 6) {
        return false;
    }
    std::size_t bit = (tag.body + 2) * 8;
    const std::size_t end_bit = tag.end * 8;
    const auto read = [&](int width, std::uint32_t& value) -> bool {
        if (bit + static_cast<std::size_t>(width) > end_bit) {
            return false;
        }
        std::uint32_t result = 0;
        for (int i = 0; i < width; ++i) {
            const std::size_t index = bit / 8;
            result = (result << 1) | ((bytes[index] >> (7 - bit % 8)) & 1u);
            ++bit;
        }
        value = result;
        return true;
    };
    std::uint32_t width = 0;
    if (!read(5, width) || width == 0 || width > 31) {
        return false;
    }
    std::int32_t values[4]{};
    for (int i = 0; i < 4; ++i) {
        std::uint32_t value = 0;
        if (!read(static_cast<int>(width), value)) {
            return false;
        }
        if ((value & (1u << (width - 1))) != 0) {
            value |= ~((1u << width) - 1u);
        }
        values[i] = static_cast<std::int32_t>(value);
    }
    bounds.left = values[0];
    bounds.right = values[1];
    bounds.top = values[2];
    bounds.bottom = values[3];
    return bounds.right > bounds.left && bounds.bottom > bounds.top;
}

void gfx_add_rect(std::vector<std::vector<GfxPoint>>& contours, std::int32_t x1, std::int32_t y1,
                  std::int32_t x2, std::int32_t y2) {
    contours.push_back({GfxPoint{x1, y1}, GfxPoint{x2, y1}, GfxPoint{x2, y2}, GfxPoint{x1, y2}});
}

// 用纯色填充生成一个 DefineShape3 body（id + 包围盒 + 一条填充样式 + 若干闭合轮廓）。
bool gfx_make_shape(std::uint16_t id, const std::vector<std::vector<GfxPoint>>& contours,
                    std::vector<std::uint8_t>& out, const std::uint8_t* fill = kTestFill) {
    std::int32_t left = 0;
    std::int32_t right = 0;
    std::int32_t top = 0;
    std::int32_t bottom = 0;
    bool first = true;
    for (const auto& contour : contours) {
        if (contour.size() < 2) {
            continue;
        }
        for (const GfxPoint& point : contour) {
            if (first) {
                left = right = point.x;
                top = bottom = point.y;
                first = false;
            } else {
                left = std::min(left, point.x);
                right = std::max(right, point.x);
                top = std::min(top, point.y);
                bottom = std::max(bottom, point.y);
            }
        }
    }
    if (first) {
        return false;
    }
    const int field_bits = std::min(31, std::max({GfxBits::signed_width(left),
                                                  GfxBits::signed_width(right),
                                                  GfxBits::signed_width(top),
                                                  GfxBits::signed_width(bottom)}));
    GfxBits bits;
    bits.bytes.push_back(static_cast<std::uint8_t>(id & 0xFFu));
    bits.bytes.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFu));
    bits.free = 0;
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(left, field_bits);
    bits.put_signed(right, field_bits);
    bits.put_signed(top, field_bits);
    bits.put_signed(bottom, field_bits);
    bits.free = 0;  // 对齐
    bits.bytes.push_back(1);  // 填充样式数量
    bits.bytes.push_back(0);  // 纯色
    bits.bytes.insert(bits.bytes.end(), fill, fill + 4);
    bits.bytes.push_back(0);   // 线样式数量
    bits.bytes.push_back(0x10);  // NumFillBits = 1, NumLineBits = 0

    bool first_contour = true;
    for (const auto& contour : contours) {
        if (contour.size() < 2) {
            continue;
        }
        bits.put(0, 1);
        bits.put(first_contour ? 0b00011u : 0b00001u, 5);
        bits.put(static_cast<std::uint32_t>(field_bits), 5);  // moveto 的字段宽度
        bits.put_signed(contour[0].x, field_bits);
        bits.put_signed(contour[0].y, field_bits);
        if (first_contour) {
            bits.put(1, 1);
            first_contour = false;
        }
        for (std::size_t i = 0; i < contour.size(); ++i) {
            const GfxPoint& from = contour[i];
            const GfxPoint& to = contour[(i + 1) % contour.size()];
            const int edge_width = std::max(2, GfxBits::signed_width(
                                                   std::max(std::abs(from.x - to.x),
                                                            std::abs(from.y - to.y))));
            if (edge_width > 17) {
                return false;
            }            bits.put(0b11u, 2);
            bits.put(static_cast<std::uint32_t>(edge_width - 2), 4);
            bits.put(1, 1);
            bits.put_signed(to.x - from.x, edge_width);
            bits.put_signed(to.y - from.y, edge_width);
        }
    }
    bits.put(0, 6);  // 结束记录
    out = bits.bytes;
    return true;
}

// ---- 测试图片：把一张图铺到每个图标上 ----------------------------------------
// 只做“一张图铺满所有图标”的验证，所以 zlib 用 stored 块（BTYPE=00）直通，不压缩、
// 也不引入 zlib 依赖；图标影片本来就小，多几十 KB 无所谓。
TestImage g_test_image;

std::uint32_t zlib_adler32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (std::size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

std::vector<std::uint8_t> zlib_store(const std::uint8_t* data, std::size_t size) {
    std::vector<std::uint8_t> out;
    out.reserve(size + (size / 65535u + 1u) * 5u + 16u);
    out.push_back(0x78);  // CMF：deflate，32K 窗口
    out.push_back(0x01);  // FLG：无预设字典
    std::size_t offset = 0;
    do {
        const std::size_t chunk = std::min<std::size_t>(65535, size - offset);
        const bool last = offset + chunk >= size;
        out.push_back(last ? 1u : 0u);  // BFINAL + BTYPE=00（stored）
        out.push_back(static_cast<std::uint8_t>(chunk & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((chunk >> 8) & 0xFFu));
        const std::uint16_t inverse = static_cast<std::uint16_t>(~static_cast<std::uint16_t>(chunk));
        out.push_back(static_cast<std::uint8_t>(inverse & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((inverse >> 8) & 0xFFu));
        if (chunk != 0) {
            out.insert(out.end(), data + offset, data + offset + chunk);
        }
        offset += chunk;
    } while (offset < size);
    const std::uint32_t check = zlib_adler32(data, size);
    out.push_back(static_cast<std::uint8_t>((check >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((check >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((check >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(check & 0xFFu));
    return out;
}

// DefineBitsLossless2（tag 36）：id + 格式 5（32 位 ARGB）+ 宽高 + zlib 像素。
bool gfx_make_bitmap_tag(std::uint16_t id, const TestImage& image, std::vector<std::uint8_t>& body) {
    if (!image.ok || image.width <= 0 || image.height <= 0) {
        return false;
    }
    const std::size_t expected = static_cast<std::size_t>(image.width) *
                                 static_cast<std::size_t>(image.height) * 4u;
    if (image.argb.size() != expected || image.width > 0xFFFF || image.height > 0xFFFF) {
        return false;
    }
    body.clear();
    gfx_put_u16(body, id);
    body.push_back(5);
    gfx_put_u16(body, static_cast<std::uint16_t>(image.width));
    gfx_put_u16(body, static_cast<std::uint16_t>(image.height));
    const std::vector<std::uint8_t> compressed = zlib_store(image.argb.data(), image.argb.size());
    body.insert(body.end(), compressed.begin(), compressed.end());
    return true;
}

// 用位图填充画一个矩形：填充样式 0x41（裁剪位图）+ 把图片缩放到包围盒的 MATRIX。
bool gfx_make_bitmap_shape(std::uint16_t id, int width, int height, std::uint16_t bitmap_id,
                           int image_width, int image_height, std::vector<std::uint8_t>& out) {
    if (width <= 0 || height <= 0 || image_width <= 0 || image_height <= 0) {
        return false;
    }
    const std::int32_t right = width;
    const std::int32_t bottom = height;
    const int field_bits =
        std::min(31, std::max(GfxBits::signed_width(right), GfxBits::signed_width(bottom)));
    GfxBits bits;
    bits.bytes.push_back(static_cast<std::uint8_t>(id & 0xFFu));
    bits.bytes.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFu));
    bits.free = 0;
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(0, field_bits);
    bits.put_signed(right, field_bits);
    bits.put_signed(0, field_bits);
    bits.put_signed(bottom, field_bits);
    bits.free = 0;  // 对齐
    bits.bytes.push_back(1);     // 填充样式数量
    bits.bytes.push_back(0x41);  // 裁剪位图填充
    // MATRIX：ScaleX/ScaleY 是 16.16 定点数，位宽 = 能装下 raw 值的位数。
    const std::int32_t scale_x =
        std::max<std::int32_t>(1, static_cast<std::int32_t>((static_cast<std::int64_t>(width) << 16) /
                                                            image_width));
    const std::int32_t scale_y =
        std::max<std::int32_t>(1, static_cast<std::int32_t>((static_cast<std::int64_t>(height) << 16) /
                                                            image_height));
    const int scale_bits =
        std::min(31, std::max(GfxBits::signed_width(scale_x), GfxBits::signed_width(scale_y)));
    bits.put(1, 1);  // HasScale
    bits.put(static_cast<std::uint32_t>(scale_bits), 5);
    bits.put_signed(scale_x, scale_bits);
    bits.put_signed(scale_y, scale_bits);
    bits.put(0, 1);  // HasRotate
    bits.put(1, 5);  // NTranslateBits
    bits.put_signed(0, 1);
    bits.put_signed(0, 1);
    // 形状记录从 RECT 之后就是一整条位流：矩阵后面紧接 BitmapId，再紧接线样式数量
    // 和 NumFillBits/NumLineBits，中间不能对齐，否则解码器会读到错位的填充数据。
    bits.put(bitmap_id, 16);
    bits.put(0, 8);     // 线样式数量
    bits.put(0x10, 8);  // NumFillBits = 1, NumLineBits = 0
    // 一条矩形轮廓，填充样式 1。
    bits.put(0, 1);
    bits.put(0b00011u, 5);  // MoveTo + FillStyle1
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(0, field_bits);
    bits.put_signed(0, field_bits);
    bits.put(1, 1);
    const auto edge = [&](std::int32_t dx, std::int32_t dy) {
        const int edge_bits =
            std::max(2, GfxBits::signed_width(std::max(std::abs(dx), std::abs(dy))));
        bits.put(0b11u, 2);
        bits.put(static_cast<std::uint32_t>(edge_bits - 2), 4);
        bits.put(1, 1);
        bits.put_signed(dx, edge_bits);
        bits.put_signed(dy, edge_bits);
    };
    edge(right, 0);
    edge(0, bottom);
    edge(-right, 0);
    edge(0, -bottom);
    bits.put(0, 6);  // 结束记录
    out = bits.bytes;
    return true;
}

// 用纯色矩形拼图：把图片按 20x20 采样、相邻同色格子合并成矩形，每个矩形一条填充轮廓。
// 不用位图标签 —— DefineBitsLossless2 加位图填充在这版 Scaleform 上会让游戏崩溃，
// 而纯色填充（TEST 字母用的就是它）已验证可用，所以这条路只用纯色矩形。
bool gfx_make_mosaic_shape(std::uint16_t id, int width, int height, const TestImage& image,
                           std::vector<std::uint8_t>& out) {
    if (width <= 0 || height <= 0 || !image.ok || image.width <= 0 || image.height <= 0) {
        return false;
    }
    const int grid = 16;
    std::vector<std::uint32_t> palette;
    std::vector<int> cells(static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid), 0);
    const auto palette_index = [&palette](std::uint32_t color) {
        for (std::size_t i = 0; i < palette.size(); ++i) {
            if (palette[i] == color) {
                return static_cast<int>(i);
            }
        }
        palette.push_back(color);
        return static_cast<int>(palette.size() - 1);
    };
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const int px =
                std::min(image.width - 1, (2 * gx * image.width + image.width) / (2 * grid));
            const int py =
                std::min(image.height - 1, (2 * gy * image.height + image.height) / (2 * grid));
            const std::size_t at = (static_cast<std::size_t>(py) *
                                        static_cast<std::size_t>(image.width) +
                                    static_cast<std::size_t>(px)) *
                                   4u;
            std::uint32_t a = image.argb[at + 0];
            std::uint32_t r = image.argb[at + 1];
            std::uint32_t g = image.argb[at + 2];
            std::uint32_t b = image.argb[at + 3];
            if (a == 0) {
                r = g = b = 0;
            } else if (a != 255) {
                r = std::min(255u, r * 255u / a);
                g = std::min(255u, g * 255u / a);
                b = std::min(255u, b * 255u / a);
            }
            // 每通道量化到 5 位，限制填充样式数量。
            r &= 0xF8u;
            g &= 0xF8u;
            b &= 0xF8u;
            cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                  static_cast<std::size_t>(gx)] = palette_index((a << 24) | (r << 16) | (g << 8) | b);
        }
    }
    if (palette.empty() || palette.size() > 0x7FFFu) {
        return false;
    }
    // 填充索引是 1..palette.size()，所以位宽要能表示 palette.size() 本身（之前用 < 会让
    // 两种颜色的拼图只留 1 位，索引 2 被截断成 0，形状就变成没有填充的空记录）。
    int fill_bits = 1;
    while (fill_bits < 15 && (std::size_t{1} << fill_bits) <= palette.size()) {
        ++fill_bits;
    }
    struct MosaicRect {
        int x0 = 0;
        int y0 = 0;
        int x1 = 0;
        int y1 = 0;
        int color = 0;
    };
    std::vector<MosaicRect> rects;
    std::vector<char> used(static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid), 0);
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const std::size_t at = static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                                   static_cast<std::size_t>(gx);
            if (used[at] != 0) {
                continue;
            }
            const int color = cells[at];
            int x1 = gx;
            while (x1 + 1 < grid &&
                   used[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                        static_cast<std::size_t>(x1 + 1)] == 0 &&
                   cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                         static_cast<std::size_t>(x1 + 1)] == color) {
                ++x1;
            }
            int y1 = gy;
            bool grow = true;
            while (grow && y1 + 1 < grid) {
                for (int x = gx; x <= x1; ++x) {
                    const std::size_t probe =
                        static_cast<std::size_t>(y1 + 1) * static_cast<std::size_t>(grid) +
                        static_cast<std::size_t>(x);
                    if (used[probe] != 0 || cells[probe] != color) {
                        grow = false;
                        break;
                    }
                }
                if (grow) {
                    ++y1;
                }
            }
            for (int y = gy; y <= y1; ++y) {
                for (int x = gx; x <= x1; ++x) {
                    used[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid) +
                         static_cast<std::size_t>(x)] = 1;
                }
            }
            rects.push_back(MosaicRect{gx, gy, x1 + 1, y1 + 1, color});
        }
    }
    const auto to_x = [width, grid](int cell) {
        return static_cast<std::int32_t>(static_cast<std::int64_t>(cell) * width / grid);
    };
    const auto to_y = [height, grid](int cell) {
        return static_cast<std::int32_t>(static_cast<std::int64_t>(cell) * height / grid);
    };
    const int field_bits =
        std::min(31, std::max(GfxBits::signed_width(width), GfxBits::signed_width(height)));
    GfxBits bits;
    bits.bytes.push_back(static_cast<std::uint8_t>(id & 0xFFu));
    bits.bytes.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFu));
    bits.free = 0;
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(0, field_bits);
    bits.put_signed(width, field_bits);
    bits.put_signed(0, field_bits);
    bits.put_signed(height, field_bits);
    bits.free = 0;  // 对齐
    if (palette.size() < 255) {
        bits.bytes.push_back(static_cast<std::uint8_t>(palette.size()));
    } else {
        bits.bytes.push_back(0xFF);
        bits.bytes.push_back(static_cast<std::uint8_t>(palette.size() & 0xFFu));
        bits.bytes.push_back(static_cast<std::uint8_t>((palette.size() >> 8) & 0xFFu));
    }
    for (std::uint32_t color : palette) {
        bits.bytes.push_back(0);  // 纯色
        bits.bytes.push_back(static_cast<std::uint8_t>((color >> 16) & 0xFFu));  // R
        bits.bytes.push_back(static_cast<std::uint8_t>((color >> 8) & 0xFFu));   // G
        bits.bytes.push_back(static_cast<std::uint8_t>(color & 0xFFu));          // B
        bits.bytes.push_back(static_cast<std::uint8_t>((color >> 24) & 0xFFu));  // A
    }
    bits.bytes.push_back(0);  // 线样式数量
    bits.bytes.push_back(
        static_cast<std::uint8_t>((static_cast<unsigned>(fill_bits) << 4) & 0xF0u));
    for (const MosaicRect& rect : rects) {
        const std::int32_t x0 = to_x(rect.x0);
        const std::int32_t y0 = to_y(rect.y0);
        const std::int32_t x1 = to_x(rect.x1);
        const std::int32_t y1 = to_y(rect.y1);
        bits.put(0, 1);
        bits.put(0b00011u, 5);  // FillStyle0 + MoveTo
        bits.put(static_cast<std::uint32_t>(rect.color + 1), fill_bits);
        bits.put(static_cast<std::uint32_t>(field_bits), 5);
        bits.put_signed(x0, field_bits);
        bits.put_signed(y0, field_bits);
        bits.put(1, 1);
        const auto edge = [&bits](std::int32_t dx, std::int32_t dy) {
            const int edge_bits =
                std::max(2, GfxBits::signed_width(std::max(std::abs(dx), std::abs(dy))));
            bits.put(0b11u, 2);
            bits.put(static_cast<std::uint32_t>(edge_bits - 2), 4);
            bits.put(1, 1);
            bits.put_signed(dx, edge_bits);
            bits.put_signed(dy, edge_bits);
        };
        edge(x1 - x0, 0);
        edge(0, y1 - y0);
        edge(-(x1 - x0), 0);
        edge(0, -(y1 - y0));
    }
    bits.put(0, 6);  // 结束记录
    out = bits.bytes;
    return true;
}

// 把测试图片量化成若干纯色矩形（图标坐标）。每个矩形之后各自变成一张“单填充、
// 单轮廓”的形状，再用精灵把它们摞起来——这套编码和 TEST 字母完全一样，是实测
// 能显示的；多填充样式 + 每条记录自带填充索引那套这版 Scaleform 画不出来。
bool gfx_mosaic_rects(int width, int height, const TestImage& image,
                      std::vector<MosaicQuad>& out, int uniform_box = 0) {
    if (width <= 0 || height <= 0 || !image.ok || image.width <= 0 || image.height <= 0) {
        return false;
    }
    // 图片怎么放进图标的格子里：全影片统一尺寸。所有图标都用同一个边长（uniform_box），
    // 保持图片宽高比、居中，超出格子/边长的部分裁掉 —— 图标格子大小不一时视觉尺寸也一致。
    const int edge = uniform_box > 0 ? uniform_box : std::min(width, height);
    const double sx = static_cast<double>(edge) / static_cast<double>(image.width);
    const double sy = static_cast<double>(edge) / static_cast<double>(image.height);
    const double scale = std::min(sx, sy);
    int box_w = std::max(1, static_cast<int>(image.width * scale));
    int box_h = std::max(1, static_cast<int>(image.height * scale));
    const int offset_x = (width - box_w) / 2;
    const int offset_y = (height - box_h) / 2;
    // 32×32：16×16 的时候两个字符以上的字（`Ctrl`、`PgUp`）已经糊成一团了。
    // 色块数上限是 255（填充表是一字节，`gfx_make_quads_shape` 直接拒收），键帽这种
    // 纯色图最多一百来个；照片那种超过就跳过这个图标、保持原版美术。
    const int grid = 32;
    std::vector<std::uint32_t> palette;
    std::vector<int> cells(static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid), 0);
    const auto palette_index = [&palette](std::uint32_t color) {
        for (std::size_t i = 0; i < palette.size(); ++i) {
            if (palette[i] == color) {
                return static_cast<int>(i);
            }
        }
        palette.push_back(color);
        return static_cast<int>(palette.size() - 1);
    };
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const int px =
                std::min(image.width - 1, (2 * gx * image.width + image.width) / (2 * grid));
            const int py =
                std::min(image.height - 1, (2 * gy * image.height + image.height) / (2 * grid));
            const std::size_t at = (static_cast<std::size_t>(py) *
                                        static_cast<std::size_t>(image.width) +
                                    static_cast<std::size_t>(px)) *
                                   4u;
            std::uint32_t a = image.argb[at + 0];
            std::uint32_t r = image.argb[at + 1];
            std::uint32_t g = image.argb[at + 2];
            std::uint32_t b = image.argb[at + 3];
            if (a == 0) {
                r = g = b = 0;
            } else if (a != 255) {
                r = std::min(255u, r * 255u / a);
                g = std::min(255u, g * 255u / a);
                b = std::min(255u, b * 255u / a);
            }
            // 每通道量化到 5 位：相近的格子能合并成更大的矩形，形状数量少很多。
            r &= 0xF8u;
            g &= 0xF8u;
            b &= 0xF8u;
            cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                  static_cast<std::size_t>(gx)] =
                palette_index((a << 24) | (r << 16) | (g << 8) | b);
        }
    }
    if (palette.empty()) {
        return false;
    }
    std::vector<char> used(static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid), 0);
    const auto to_x = [box_w, grid, offset_x](int cell) {
        return static_cast<std::int32_t>(offset_x + static_cast<std::int64_t>(cell) * box_w / grid);
    };
    const auto to_y = [box_h, grid, offset_y](int cell) {
        return static_cast<std::int32_t>(offset_y + static_cast<std::int64_t>(cell) * box_h / grid);
    };
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const std::size_t at = static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                                   static_cast<std::size_t>(gx);
            if (used[at] != 0) {
                continue;
            }
            const int color = cells[at];
            int x1 = gx;
            while (x1 + 1 < grid &&
                   used[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                        static_cast<std::size_t>(x1 + 1)] == 0 &&
                   cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                         static_cast<std::size_t>(x1 + 1)] == color) {
                ++x1;
            }
            int y1 = gy;
            bool grow = true;
            while (grow && y1 + 1 < grid) {
                for (int x = gx; x <= x1; ++x) {
                    const std::size_t probe =
                        static_cast<std::size_t>(y1 + 1) * static_cast<std::size_t>(grid) +
                        static_cast<std::size_t>(x);
                    if (used[probe] != 0 || cells[probe] != color) {
                        grow = false;
                        break;
                    }
                }
                if (grow) {
                    ++y1;
                }
            }
            for (int y = gy; y <= y1; ++y) {
                for (int x = gx; x <= x1; ++x) {
                    used[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid) +
                         static_cast<std::size_t>(x)] = 1;
                }
            }
            MosaicQuad quad;
            quad.x0 = to_x(gx);
            quad.y0 = to_y(gy);
            quad.x1 = to_x(x1 + 1);
            quad.y1 = to_y(y1 + 1);
            if (quad.x1 <= quad.x0 || quad.y1 <= quad.y0) {
                continue;
            }
            const std::uint32_t packed = palette[static_cast<std::size_t>(color)];
            quad.rgba[0] = static_cast<std::uint8_t>((packed >> 16) & 0xFFu);
            quad.rgba[1] = static_cast<std::uint8_t>((packed >> 8) & 0xFFu);
            quad.rgba[2] = static_cast<std::uint8_t>(packed & 0xFFu);
            quad.rgba[3] = static_cast<std::uint8_t>((packed >> 24) & 0xFFu);
            out.push_back(quad);
        }
    }
    return !out.empty();
}

// 把一串色块拼成“一张形状”：每种颜色一个填充样式，每个矩形一条轮廓。
// 关键是记录内的字段顺序必须是 flags → moveto → 填充索引 → 边：TEST 字母就是这么
// 写的（单填充时 moveto 后面那个 put(1,1) 就是填充索引），顺序反过来这版 Scaleform
// 会解析错位、整条形状画不出来（实测图标位置全空）。
bool gfx_make_quads_shape(std::uint16_t id, const std::vector<MosaicQuad>& quads,
                          std::vector<std::uint8_t>& out) {
    if (quads.empty() || quads.size() > 255) {
        return false;
    }
    std::int32_t left = quads[0].x0;
    std::int32_t top = quads[0].y0;
    std::int32_t right = quads[0].x1;
    std::int32_t bottom = quads[0].y1;
    for (const MosaicQuad& quad : quads) {
        left = std::min(left, quad.x0);
        top = std::min(top, quad.y0);
        right = std::max(right, quad.x1);
        bottom = std::max(bottom, quad.y1);
    }
    if (right <= left || bottom <= top) {
        return false;
    }
    const int field_bits =
        std::min(31, std::max({GfxBits::signed_width(left), GfxBits::signed_width(right),
                               GfxBits::signed_width(top), GfxBits::signed_width(bottom)}));
    int fill_bits = 1;
    while ((1 << fill_bits) < static_cast<int>(quads.size()) + 1 && fill_bits < 15) {
        ++fill_bits;
    }
    GfxBits bits;
    bits.bytes.push_back(static_cast<std::uint8_t>(id & 0xFFu));
    bits.bytes.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFu));
    bits.free = 0;
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(left, field_bits);
    bits.put_signed(right, field_bits);
    bits.put_signed(top, field_bits);
    bits.put_signed(bottom, field_bits);
    bits.free = 0;
    bits.bytes.push_back(static_cast<std::uint8_t>(quads.size()));
    for (const MosaicQuad& quad : quads) {
        bits.bytes.push_back(0x00);  // 纯色填充
        bits.bytes.insert(bits.bytes.end(), quad.rgba, quad.rgba + 4);
    }
    bits.bytes.push_back(0);  // 线样式数量
    bits.bytes.push_back(static_cast<std::uint8_t>((fill_bits << 4) | 0));  // NumFillBits / NumLineBits
    for (std::size_t i = 0; i < quads.size(); ++i) {
        const MosaicQuad& quad = quads[i];
        bits.put(0, 1);
        bits.put(0b00011u, 5);  // FillStyle0 + MoveTo
        bits.put(static_cast<std::uint32_t>(field_bits), 5);
        bits.put_signed(quad.x0, field_bits);
        bits.put_signed(quad.y0, field_bits);
        bits.put(static_cast<std::uint32_t>(i + 1), fill_bits);  // 填充索引（1 起）
        const auto edge = [&bits](std::int32_t dx, std::int32_t dy) {
            const int edge_bits =
                std::max(2, GfxBits::signed_width(std::max(std::abs(dx), std::abs(dy))));
            bits.put(0b11u, 2);
            bits.put(static_cast<std::uint32_t>(edge_bits - 2), 4);
            bits.put(1, 1);
            bits.put_signed(dx, edge_bits);
            bits.put_signed(dy, edge_bits);
        };
        edge(quad.x1 - quad.x0, 0);
        edge(0, quad.y1 - quad.y0);
        edge(-(quad.x1 - quad.x0), 0);
        edge(0, -(quad.y1 - quad.y0));
    }
    bits.put(0, 6);  // 结束记录
    out = bits.bytes;
    return true;
}


// 用 WIC 解码任意常见格式（PNG / JPEG / BMP / GIF），统一成预乘 alpha 的 A R G B。
bool decode_test_image(const std::wstring& path, TestImage& out) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninitialize = SUCCEEDED(initialized);
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;
    IWICBitmapSource* source = nullptr;
    bool ok = false;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) {
        hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnLoad, &decoder);
    }
    if (SUCCEEDED(hr)) {
        hr = decoder->GetFrame(0, &frame);
    }
    UINT width = 0;
    UINT height = 0;
    if (SUCCEEDED(hr)) {
        hr = frame->GetSize(&width, &height);
    }
    if (SUCCEEDED(hr) && width > 0 && height > 0) {
        source = frame;
        // 大图缩到 256 以内，避免把几十 MB 的贴图塞进影片。
        if (width > 256 || height > 256) {
            const double ratio = 256.0 / static_cast<double>(width > height ? width : height);
            hr = factory->CreateBitmapScaler(&scaler);
            if (SUCCEEDED(hr)) {
                hr = scaler->Initialize(frame, static_cast<UINT>(width * ratio),
                                        static_cast<UINT>(height * ratio),
                                        WICBitmapInterpolationModeFant);
            }
            if (SUCCEEDED(hr)) {
                source = scaler;
                width = static_cast<UINT>(width * ratio);
                height = static_cast<UINT>(height * ratio);
            }
        }
        if (SUCCEEDED(hr)) {
            hr = factory->CreateFormatConverter(&converter);
        }
        if (SUCCEEDED(hr)) {
            hr = converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                       nullptr, 0.0, WICBitmapPaletteTypeCustom);
        }
        if (SUCCEEDED(hr)) {
            UINT actual_width = 0;
            UINT actual_height = 0;
            hr = converter->GetSize(&actual_width, &actual_height);
            if (SUCCEEDED(hr) && actual_width > 0 && actual_height > 0) {
                const std::size_t stride = static_cast<std::size_t>(actual_width) * 4u;
                std::vector<std::uint8_t> bgra(stride * actual_height);
                hr = converter->CopyPixels(nullptr, static_cast<UINT>(stride),
                                           static_cast<UINT>(bgra.size()), bgra.data());
                if (SUCCEEDED(hr)) {
                    out.width = static_cast<int>(actual_width);
                    out.height = static_cast<int>(actual_height);
                    out.argb.resize(bgra.size());
                    for (std::size_t i = 0; i + 3 < bgra.size(); i += 4) {
                        out.argb[i + 0] = bgra[i + 3];  // A（已预乘）
                        out.argb[i + 1] = bgra[i + 2];  // R
                        out.argb[i + 2] = bgra[i + 1];  // G
                        out.argb[i + 3] = bgra[i + 0];  // B
                    }
                    out.ok = true;
                    ok = true;
                }
            }
        }
    }
    if (converter != nullptr) {
        converter->Release();
    }
    if (scaler != nullptr) {
        scaler->Release();
    }
    if (frame != nullptr) {
        frame->Release();
    }
    if (decoder != nullptr) {
        decoder->Release();
    }
    if (factory != nullptr) {
        factory->Release();
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return ok;
}

// 没给图片时的内置测试图案：四色方块 + 白色边 + 中心黑点，一眼能认出来。
void make_builtin_test_image(TestImage& out) {
    const int size = 64;
    out.width = size;
    out.height = size;
    out.argb.assign(static_cast<std::size_t>(size) * size * 4u, 0);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            std::uint8_t r = 0;
            std::uint8_t g = 0;
            std::uint8_t b = 0;
            if (x < size / 2) {
                if (y < size / 2) {
                    r = 0xE5;
                    g = 0x39;
                    b = 0x35;
                } else {
                    r = 0x1E;
                    g = 0x88;
                    b = 0xE5;
                }
            } else if (y < size / 2) {
                r = 0x43;
                g = 0xA0;
                b = 0x47;
            } else {
                r = 0xFD;
                g = 0xD8;
                b = 0x35;
            }
            const int border = std::min({x, y, size - 1 - x, size - 1 - y});
            if (border < 3) {
                r = g = b = 0xFF;
            }
            const int dx = x - size / 2;
            const int dy = y - size / 2;
            if (dx * dx + dy * dy < 36) {
                r = g = b = 0x00;
            }
            const std::size_t at = (static_cast<std::size_t>(y) * size + x) * 4u;
            out.argb[at + 0] = 0xFF;
            out.argb[at + 1] = r;
            out.argb[at + 2] = g;
            out.argb[at + 3] = b;
        }
    }
    out.source = "built-in 64x64";
    out.ok = true;
}

bool gfx_load_image_file(const std::wstring& path, TestImage& out) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::path(path), ec) || ec) {
        return false;
    }
    TestImage image;
    if (!decode_test_image(path, image) || !image.ok) {
        return false;
    }
    image.source = std::filesystem::path(path).filename().string() + " " +
                   std::to_string(image.width) + "x" + std::to_string(image.height);
    out = std::move(image);
    return true;
}

// 把精灵外壳（DefineSprite + PlaceObject2 + ShowFrame + End）拼出来。
// 精灵内容也是 tag 流：PlaceObject2 必须带 tag 头（code 26），否则解析器会把
// 标志字节当成 tag 头，后面的 ShowFrame/End 全部错位。
void gfx_make_wrapper_sprite(std::uint16_t sprite_id, std::uint16_t child_id,
                             std::vector<std::uint8_t>& out) {
    std::vector<std::uint8_t> body;
    gfx_put_u16(body, sprite_id);
    gfx_put_u16(body, 1);  // 帧数
    std::vector<std::uint8_t> placement;
    placement.push_back(0x02);  // PlaceObject2：HasCharacter
    gfx_put_u16(placement, 1);  // 深度
    gfx_put_u16(placement, child_id);
    gfx_append_tag(body, 26, placement);
    gfx_append_tag(body, kTagShowFrame, std::vector<std::uint8_t>{});
    gfx_append_tag(body, kTagEnd, std::vector<std::uint8_t>{});
    out = std::move(body);
}

// 一帧里按顺序摆一串子形状（色块拼图用）：每个子对象占一层，坐标由形状自己带，
// 所以矩阵可以省略。
void gfx_make_multi_sprite(std::uint16_t sprite_id, const std::vector<std::uint16_t>& children,
                           std::vector<std::uint8_t>& out) {
    std::vector<std::uint8_t> body;
    gfx_put_u16(body, sprite_id);
    gfx_put_u16(body, 1);  // 帧数
    for (std::size_t i = 0; i < children.size(); ++i) {
        std::vector<std::uint8_t> placement;
        placement.push_back(0x02);  // PlaceObject2：HasCharacter
        gfx_put_u16(placement, static_cast<std::uint16_t>(i + 1));  // 深度
        gfx_put_u16(placement, children[i]);
        gfx_append_tag(body, 26, placement);
    }
    gfx_append_tag(body, kTagShowFrame, std::vector<std::uint8_t>{});
    gfx_append_tag(body, kTagEnd, std::vector<std::uint8_t>{});
    out = std::move(body);
}


// 把 “TEST” 四个字母画成横排矩形轮廓（大写 T/E/S/T 用矩形拼）。
void gfx_test_letters(int width, std::vector<std::vector<GfxPoint>>& contours) {
    const int cell = std::max(1, width / 24);
    const int glyph = std::max(3, width / 5);
    const int gap = std::max(1, cell);
    const int top = cell;
    const int bottom = static_cast<int>(glyph * 0.72f);
    auto bar = [&](int x, int y, int w, int h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        gfx_add_rect(contours, x, y, x + w, y + h);
    };
    int x = gap;
    // T
    {
        const int thick = std::max(1, glyph / 6);
        bar(x, top, glyph, thick);
        bar(x + (glyph - thick) / 2, top, thick, bottom - top);
        x += glyph + gap;
    }
    // E
    {
        const int thick = std::max(1, glyph / 5);
        bar(x, top, glyph, thick);
        bar(x, top, thick, bottom - top);
        bar(x, top + (bottom - top) / 2, glyph * 9 / 10, thick);
        bar(x, bottom - thick, glyph, thick);
        x += glyph + gap;
    }
    // S
    {
        const int thick = std::max(1, glyph / 5);
        const int mid = top + (bottom - top) / 2;
        bar(x, top, glyph, thick);
        bar(x, top, thick, (mid - top) + thick);
        bar(x, mid - thick, glyph, thick);
        bar(x + glyph - thick, mid - thick, thick, (bottom - mid) + thick);
        bar(x, bottom - thick, glyph, thick);
        x += glyph + gap;
    }
    // T
    {
        const int thick = std::max(1, glyph / 6);
        bar(x, top, glyph, thick);
        bar(x + (glyph - thick) / 2, top, thick, bottom - top);
    }
}

// 读 SymbolClass 表（一个影片可以有多张，全部合并解析）。
bool gfx_symbol_classes(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                        std::size_t& class_index, std::vector<GfxClass>& out) {
    // vodka 也是另加一张 SymbolClass 表，全部合并解析。
    std::size_t found = 0;
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].code != kTagSymbolClass) {
            continue;
        }
        if (found == 0) {
            class_index = i;
        }
        ++found;
        const GfxTag& tag = tags[i];
        if (tag.end - tag.body < 2) {
            return false;
        }
        const std::uint16_t count = gfx_u16(bytes, tag.body);
        std::size_t at = tag.body + 2;
        for (std::uint16_t entry = 0; entry < count; ++entry) {
            if (at + 2 > tag.end) {
                return false;
            }
            const std::uint16_t id = gfx_u16(bytes, at);
            at += 2;
            const std::size_t start = at;
            while (at < tag.end && bytes[at] != 0) {
                ++at;
            }
            if (at >= tag.end) {
                return false;
            }
            out.push_back(GfxClass{id, std::string(reinterpret_cast<const char*>(bytes.data() + start),
                                                   at - start)});
            ++at;
        }
    }
    return found != 0;
}

// 读 ExportAssets 表（tag 56）。游戏按类名查 getDefinition 实际用的是导出表；
// 启动器影片里有些主按键类只登记在这里、没进 SymbolClass（0.17.12 的 LB/RB 就是）。
bool gfx_export_classes(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                        std::vector<GfxClass>& out) {
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagExportAssets) {
            continue;
        }
        if (tag.end - tag.body < 2) {
            return false;
        }
        const std::uint16_t count = gfx_u16(bytes, tag.body);
        std::size_t at = tag.body + 2;
        for (std::uint16_t entry = 0; entry < count; ++entry) {
            if (at + 2 > tag.end) {
                return false;
            }
            const std::uint16_t id = gfx_u16(bytes, at);
            at += 2;
            const std::size_t start = at;
            while (at < tag.end && bytes[at] != 0) {
                ++at;
            }
            if (at >= tag.end) {
                return false;
            }
            out.push_back(GfxClass{id, std::string(reinterpret_cast<const char*>(bytes.data() + start),
                                                   at - start)});
            ++at;
        }
    }
    return true;  // 没有导出表不算错；老的自检影片只有 SymbolClass。
}

// 把 ExportAssets 中独有的类并入 SymbolClass 列表；保持 SymbolClass 的原有顺序。
void gfx_merge_classes(std::vector<GfxClass>& classes, std::vector<GfxClass>& extra) {
    for (GfxClass& entry : extra) {
        bool exists = false;
        for (const GfxClass& have : classes) {
            if (have.id == entry.id && have.name == entry.name) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            classes.push_back(std::move(entry));
        }
    }
}

// 求某个字符（图标）的横向宽度：先直接找 shape，再找 sprite 里摆放的第一个 shape。
// 影片内容不可信：sprite 可能自引用/成环，递归必须限深，否则会栈溢出。
// 量一个字符（DefineShape3，或 DefineSprite 里摆放的形状）的宽高（twips）。
bool gfx_character_size(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                        std::uint16_t id, int& out_width, int& out_height, int depth = 0) {
    if (depth > 6) {
        return false;
    }
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineShape3 || tag.end < tag.body + 2 || gfx_u16(bytes, tag.body) != id) {
            continue;
        }
        ShapeBounds bounds{};
        if (!gfx_shape_bounds(bytes, tag, bounds)) {
            return false;
        }
        out_width = bounds.right - bounds.left;
        out_height = bounds.bottom - bounds.top;
        return out_width > 0 && out_height > 0;
    }
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineSprite || tag.end < tag.body + 4 || gfx_u16(bytes, tag.body) != id) {
            continue;
        }
        std::vector<GfxTag> inner;
        if (!gfx_tag_stream(bytes, tag.body + 4, tag.end, inner)) {
            return false;
        }
        for (const GfxTag& placement : inner) {
            if (placement.code != 26 || placement.end < placement.body + 5) {
                continue;
            }
            if ((bytes[placement.body] & 0x02u) == 0) {
                continue;
            }
            const std::uint16_t child = gfx_u16(bytes, placement.body + 3);
            int width = 0;
            int height = 0;
            if (gfx_character_size(bytes, tags, child, width, height, depth + 1)) {
                out_width = width;
                out_height = height;
                return true;
            }
        }
        return false;
    }
    return false;
}

int gfx_character_width(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                        std::uint16_t id, int depth = 0) {
    int width = 0;
    int height = 0;
    return gfx_character_size(bytes, tags, id, width, height, depth) ? width : 0;
}

// 取角色自身的坐标范围。精灵只往下找第一个带角色的放置记录，返回的是子形状自己的
// 范围——放置矩阵会被原样保留（见 gfx_make_sprite_like），所以这里不需要换算。
bool gfx_character_bounds(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                          std::uint16_t id, ShapeBounds& out, int depth = 0) {
    if (depth > 6) {
        return false;
    }
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineShape3 || tag.end < tag.body + 2 || gfx_u16(bytes, tag.body) != id) {
            continue;
        }
        return gfx_shape_bounds(bytes, tag, out);
    }
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineSprite || tag.end < tag.body + 4 || gfx_u16(bytes, tag.body) != id) {
            continue;
        }
        std::vector<GfxTag> inner;
        if (!gfx_tag_stream(bytes, tag.body + 4, tag.end, inner)) {
            return false;
        }
        for (const GfxTag& placement : inner) {
            if (placement.code != 26 || placement.end < placement.body + 5) {
                continue;
            }
            if ((bytes[placement.body] & 0x02u) == 0) {
                continue;
            }
            return gfx_character_bounds(bytes, tags, gfx_u16(bytes, placement.body + 3), out,
                                        depth + 1);
        }
        return false;
    }
    return false;
}

// 原精灵的放置记录（PlaceObject2）连同矩阵原样复制，只把角色 id 换成新形状。
// 这样新图标在原界面里的位置、缩放和原来完全一致（比如 910 高的图原来是在 1220 的
// 格子里垂直居中的，靠矩阵的平移位）。
bool gfx_make_sprite_like(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                          std::uint16_t sprite_id, std::uint16_t child_id,
                          std::vector<std::uint8_t>& out) {
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineSprite || tag.end < tag.body + 4 ||
            gfx_u16(bytes, tag.body) != sprite_id) {
            continue;
        }
        std::vector<GfxTag> inner;
        if (!gfx_tag_stream(bytes, tag.body + 4, tag.end, inner)) {
            return false;
        }
        for (const GfxTag& placement : inner) {
            if (placement.code != 26 || placement.end < placement.body + 5) {
                continue;
            }
            if ((bytes[placement.body] & 0x02u) == 0) {
                continue;
            }
            std::vector<std::uint8_t> body;
            gfx_put_u16(body, sprite_id);
            gfx_put_u16(body, 1);  // 帧数
            std::vector<std::uint8_t> copy(bytes.begin() + static_cast<std::ptrdiff_t>(placement.body),
                                           bytes.begin() + static_cast<std::ptrdiff_t>(placement.end));
            copy[3] = static_cast<std::uint8_t>(child_id & 0xFFu);
            copy[4] = static_cast<std::uint8_t>((child_id >> 8) & 0xFFu);
            gfx_append_tag(body, 26, copy);
            gfx_append_tag(body, kTagShowFrame, std::vector<std::uint8_t>{});
            gfx_append_tag(body, kTagEnd, std::vector<std::uint8_t>{});
            out = std::move(body);
            return true;
        }
        return false;
    }
    return false;
}

// 游戏自己的图标影片：启动器接管时界面上加载的是启动器那份美术，想在“关掉测试 / 只开屏蔽”
// 时还原成游戏原版，只能等游戏自己把 38 个主按键图标读进来（kind 0 里约 28KB 的 GFX）。
// 只要看见一份“含图标类的 GFX 影片”就留下来，并尽量落盘，下次启动也能直接用。

std::mutex g_icon_art_mutex;
std::vector<std::uint8_t> g_icon_art;
std::vector<GfxTag> g_icon_art_tags;
std::vector<GfxClass> g_icon_art_classes;

std::size_t icon_class_count(const std::vector<GfxClass>& classes) {
    const std::size_t prefix = sizeof(kIconClassPrefix) - 1;
    std::size_t count = 0;
    for (const GfxClass& entry : classes) {
        if (entry.name.size() > prefix && entry.name.compare(0, prefix, kIconClassPrefix) == 0) {
            ++count;
        }
    }
    return count;
}

// 这份字节是不是一份“带图标类”的 GFX 影片。
bool icon_art_is_movie(const std::vector<std::uint8_t>& bytes, std::size_t& icons,
                       std::vector<GfxTag>* tags_out, std::vector<GfxClass>* classes_out) {
    if (bytes.size() < kIconArtMinBytes || bytes.size() > kIconArtMaxBytes) {
        return false;
    }
    std::vector<std::uint8_t> copy = bytes;
    std::size_t first = 0;
    std::vector<GfxTag> tags;
    if (!gfx_split_movie(copy, first, tags)) {
        return false;
    }
    std::size_t class_index = 0;
    std::vector<GfxClass> classes;
    if (!gfx_symbol_classes(copy, tags, class_index, classes)) {
        return false;
    }
    std::vector<GfxClass> exported;
    if (!gfx_export_classes(copy, tags, exported)) {
        return false;
    }
    gfx_merge_classes(classes, exported);
    icons = icon_class_count(classes);
    if (icons == 0) {
        return false;
    }
    if (tags_out != nullptr) {
        *tags_out = std::move(tags);
    }
    if (classes_out != nullptr) {
        *classes_out = std::move(classes);
    }
    return true;
}

// 0.17.13 起统一放进数据目录；旧版 `.asi` 同目录的旧缓存不再读取。
std::wstring icon_art_path() {
    return data_path(L"advance_control-original-icons.gfx");
}

void save_icon_art_file(const std::vector<std::uint8_t>& bytes) {
    const std::wstring path = icon_art_path();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        trace_stage("aug:art write_failed");
        return;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(file);
    if (ok && written == bytes.size()) {
        trace_fmt("aug:art saved %zu", bytes.size());
    } else {
        trace_stage("aug:art write_failed");
    }
}

void capture_icon_art(const std::vector<std::uint8_t>& bytes, const char* stage) {
    std::size_t icons = 0;
    std::vector<GfxTag> tags;
    std::vector<GfxClass> classes;
    if (!icon_art_is_movie(bytes, icons, &tags, &classes)) {
        return;
    }
    bool stored = false;
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        if (g_icon_art.empty()) {
            g_icon_art = bytes;
            g_icon_art_tags = std::move(tags);
            g_icon_art_classes = std::move(classes);
            stored = true;
        }
    }
    if (!stored) {
        return;
    }
    trace_fmt("aug:art captured %zu icons=%zu via %s", bytes.size(), icons, stage);
    save_icon_art_file(bytes);
}

void load_icon_art_file() {
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        if (!g_icon_art.empty()) {
            return;
        }
    }
    const std::wstring path = icon_art_path();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 64 || size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(file);
        return;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok || read != bytes.size()) {
        return;
    }
    std::size_t icons = 0;
    std::vector<GfxTag> tags;
    std::vector<GfxClass> classes;
    if (!icon_art_is_movie(bytes, icons, &tags, &classes)) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        if (!g_icon_art.empty()) {
            return;
        }
        g_icon_art = std::move(bytes);
        g_icon_art_tags = std::move(tags);
        g_icon_art_classes = std::move(classes);
    }
    trace_fmt("aug:art loaded icons=%zu from disk", icons);
}

// 按类名在一份影片里找角色 id。
bool icon_art_find(const std::vector<GfxClass>& classes, const std::string& name,
                   std::uint16_t& id) {
    for (const GfxClass& entry : classes) {
        if (entry.name == name) {
            id = entry.id;
            return true;
        }
    }
    return false;
}

// 诊断用：影片里出现过的符号类名。游戏线程写入，tick 线程读出来写诊断文件。
std::mutex g_class_name_mutex;
std::vector<std::string> g_class_names_seen;

void note_gfx_class_name(const std::string& name) {
    if (name.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_class_name_mutex);
    if (g_class_names_seen.size() >= 40) {
        return;
    }
    for (const std::string& seen : g_class_names_seen) {
        if (seen == name) {
            return;
        }
    }
    g_class_names_seen.push_back(name);
}

std::string gfx_class_names_seen() {
    std::lock_guard<std::mutex> lock(g_class_name_mutex);
    std::string out;
    std::size_t icons = 0;
    std::size_t others = 0;
    const auto append = [&out](const std::string& name) {
        if (!out.empty()) {
            out += ", ";
        }
        out += name;
    };
    // 先列图标类（最多 16 个），再列几个其它类：能一眼看出前缀到底叫什么。
    for (const std::string& name : g_class_names_seen) {
        if (name.find("input_icons") == std::string::npos || icons >= 16) {
            continue;
        }
        ++icons;
        append(name);
    }
    for (const std::string& name : g_class_names_seen) {
        if (name.find("input_icons") != std::string::npos || others >= 6) {
            continue;
        }
        ++others;
        append(name);
    }
    return out;
}

bool gfx_augment_icon_movie(std::vector<std::uint8_t> input, IconTestMovie& out,
                            const IconImageFor& image_for, int primary_state) {
    {
        char marker[160]{};
        std::snprintf(marker, sizeof(marker), "aug:enter %zu %02X%02X%02X%02X %02X%02X%02X%02X",
                      input.size(), input.size() > 0 ? input[0] : 0, input.size() > 1 ? input[1] : 0,
                      input.size() > 2 ? input[2] : 0, input.size() > 3 ? input[3] : 0,
                      input.size() > 4 ? input[4] : 0, input.size() > 5 ? input[5] : 0,
                      input.size() > 6 ? input[6] : 0, input.size() > 7 ? input[7] : 0);
        trace_stage(marker);
    }
    out.bytes.clear();
    out.class_names.clear();
    out.error.clear();
    out.ok = false;
    out.keymap_state = primary_state;
    // 0.17.0 起只做原地替换：纯追加变体实机加载会崩（0.10.8 实测），而原地替换
    // 连设置页那种缓存了原始类实例的界面也能换过来。
    constexpr bool inplace = true;
    trace_stage("aug:c1");
    // 有的存储会带上对齐填充：按头部声明的长度收一下，头部比实际还大就放弃。
    if (input.size() >= 8) {
        const std::uint32_t declared = static_cast<std::uint32_t>(input[4]) |
                                       (static_cast<std::uint32_t>(input[5]) << 8) |
                                       (static_cast<std::uint32_t>(input[6]) << 16) |
                                       (static_cast<std::uint32_t>(input[7]) << 24);
        if (declared >= 16 && static_cast<std::size_t>(declared) < input.size()) {
            input.resize(declared);
        }
    }
    trace_stage("aug:c2");
    out.original = input;
    std::size_t first = 0;
    std::vector<GfxTag> tags;
    if (!gfx_split_movie(input, first, tags)) {
        trace_stage("aug:splitfail");
        out.error = "影片头或 tag 流不可解析";
        trace_stage("aug:c3");
        return false;
    }
    {
        char marker[96]{};
        std::snprintf(marker, sizeof(marker), "aug:split tags=%zu", tags.size());
        trace_stage(marker);
    }
    std::size_t class_index = 0;
    std::vector<GfxClass> classes;
    if (!gfx_symbol_classes(input, tags, class_index, classes)) {
        out.error = "找不到唯一的 SymbolClass 表";
        return false;
    }
    std::vector<GfxClass> exported;
    if (!gfx_export_classes(input, tags, exported)) {
        out.error = "ExportAssets 表不可解析";
        return false;
    }
    gfx_merge_classes(classes, exported);
    trace_fmt("aug:classes %zu exported=%zu", classes.size(), exported.size());
    for (const GfxClass& entry : classes) {
        note_gfx_class_name(entry.name);
    }
    const std::size_t prefix_len = sizeof(kIconClassPrefix) - 1;
    std::uint32_t max_id = 0;
    for (const GfxClass& entry : classes) {
        max_id = std::max<std::uint32_t>(max_id, entry.id);
    }
    for (const GfxTag& tag : tags) {
        // 扫描所有“带字符 id 的定义”，不只是 shape/sprite：影片里还有字体、文本、位图、
        // 按钮、声音等字符，id 可能比 shape/sprite 更大。只看 shape/sprite 会让我们新分配
        // 的 id 撞上它们，把原定义顶掉（实测撞掉 125 个）。
        bool has_id = false;
        switch (tag.code) {
        case 2:   // DefineShape
        case 10:  // DefineFont
        case 11:  // DefineText
        case 14:  // DefineSound
        case 20:  // DefineBitsLossless
        case 21:  // DefineBitsJPEG2
        case 22:  // DefineShape2
        case 23:  // DefineButton
        case 32:  // DefineShape3
        case 33:  // DefineText2
        case 34:  // DefineButton2
        case 35:  // DefineBitsJPEG3
        case 36:  // DefineBitsLossless2
        case 37:  // DefineEditText
        case 39:  // DefineSprite
        case 46:  // DefineMorphShape
        case 48:  // DefineFont2
        case 60:  // DefineVideoStream
        case 73:  // DefineFontAlignZones
        case 75:  // DefineFont3
        case 76:  // DefineFontInfo2 之类
        case 83:  // DefineShape4
        case 84:  // DefineMorphShape2
        case 90:  // DefineBitsJPEG4
        case 91:  // DefineFont4
            has_id = true;
            break;
        default:
            break;
        }
        if (has_id && tag.end >= tag.body + 2) {
            max_id = std::max<std::uint32_t>(max_id, gfx_u16(input, tag.body));
        }
    }
    trace_fmt("aug:maxid %u", static_cast<unsigned>(max_id));

    std::vector<std::pair<std::uint16_t, std::string>> icons;
    // 诊断：图标名存在、但目标 id 没有 shape/sprite 定义（通常是位图，改不了），
    // 以及影片里其它非图标类——用来解释“还有图标没变”。
    std::vector<std::string> unshapeable;
    std::vector<std::string> other_classes;
    std::vector<std::string> seen_icon_names;
    for (std::size_t i = 0; i < classes.size(); ++i) {
        const std::string& name = classes[i].name;
        if (name.size() <= prefix_len || name.compare(0, prefix_len, kIconClassPrefix) != 0) {
            if (other_classes.size() < 8) {
                other_classes.push_back(name);
            }
            continue;
        }
        bool digits = true;
        for (std::size_t at = prefix_len; at < name.size(); ++at) {
            if (name[at] < '0' || name[at] > '9') {
                digits = false;
                break;
            }
        }
        if (!digits) {
            continue;
        }
        bool already = false;
        for (const std::string& seen_name : seen_icon_names) {
            if (seen_name == name) {
                already = true;
                break;
            }
        }
        if (already) {
            continue;
        }
        seen_icon_names.push_back(name);
        // 只要求某个同名登记（SymbolClass 或 ExportAssets）在影片里有 shape/sprite 定义；
        // 宽度读不出来时用默认尺寸，别让“量不到边界”把整类图标漏掉（不同版本的摆放 tag 布局不一样）。
        const auto defines = [&tags, &input](std::uint16_t id) {
            if (id == 0) {
                return false;
            }
            for (const GfxTag& tag : tags) {
                if ((tag.code == kTagDefineShape3 || tag.code == kTagDefineSprite) &&
                    tag.end >= tag.body + 2 && gfx_u16(input, tag.body) == id) {
                    return true;
                }
            }
            return false;
        };
        std::uint16_t character = 0;
        for (const GfxClass& entry : classes) {
            if (entry.name == name && defines(entry.id)) {
                character = entry.id;
                break;
            }
        }
        if (character == 0) {
            unshapeable.push_back(name);
            continue;
        }
        icons.emplace_back(character, name);
    }
    if (icons.empty()) {
        std::string sample;
        for (std::size_t i = 0; i < classes.size() && i < 3; ++i) {
            if (!sample.empty()) {
                sample += ", ";
            }
            sample += classes[i].name;
        }
        out.error = "影片里没有找到图标类（类 " + std::to_string(classes.size()) + " 个：" +
                    sample + "）";
        return false;
    }
    {
        char marker[96]{};
        std::snprintf(marker, sizeof(marker), "aug:icons %zu", icons.size());
        trace_stage(marker);
    }
    {
        const auto join = [](const std::vector<std::string>& names, std::size_t limit) {
            std::string text;
            for (std::size_t i = 0; i < names.size() && i < limit; ++i) {
                if (!text.empty()) {
                    text += ", ";
                }
                text += names[i];
            }
            if (names.size() > limit) {
                text += " …";
            }
            return text;
        };
        if (!unshapeable.empty()) {
            log("图标测试: %zu 个图标类没有 shape/sprite 定义（可能是位图），无法替换：%s",
                unshapeable.size(), join(unshapeable, 6).c_str());
        }
        if (!other_classes.empty()) {
            log("图标测试: 影片里还有 %zu 个非图标类：%s", other_classes.size(),
                join(other_classes, 6).c_str());
        }
    }

    // 只保留文件头（第一个 tag 之前）；各 tag 在下面的循环里按顺序重新拼一遍。
    std::vector<std::uint8_t> rebuilt(input.begin(),
                                      input.begin() + static_cast<std::ptrdiff_t>(tags[0].start));
    struct AddedTag {
        std::uint16_t code = 0;
        std::uint16_t id = 0;
        std::vector<std::uint8_t> body;
    };
    std::vector<AddedTag> added;
    std::vector<std::pair<std::uint16_t, std::string>> new_classes;
    // ExportAssets（tag 56）才是游戏查类名时的“符号导出表”：实测原影片里
    // 38 个 Main_Button_N 都登记在这里。只加 SymbolClass 不会让新符号可查。
    std::vector<std::pair<std::uint16_t, std::string>> new_exports;
    // 原地替换：getDefinition 被启动器占了也能生效（只影响之后重新加载的界面）。
    struct ReplacedTag {
        std::uint16_t code = 0;
        std::uint16_t id = 0;
        std::vector<std::uint8_t> body;
    };
    std::vector<ReplacedTag> replaced;

    // 统一尺寸：先扫一遍有图的图标，取所有图标格子边长的最大值当统一边长。
    int uniform_box = 0;
    for (const auto& [character, name] : icons) {
        ShapeBounds bounds{0, 64, 0, 64};
        if (!gfx_character_bounds(input, tags, character, bounds)) {
            continue;
        }
        const int width = bounds.right - bounds.left;
        const int height = bounds.bottom - bounds.top;
        for (int state = 0; state < ac_keymap::kStateCount; ++state) {
            std::string key;
            const TestImage* art =
                image_for != nullptr ? image_for(name, state, &key) : nullptr;
            if (art == nullptr || !art->ok) {
                continue;
            }
            uniform_box = std::max(uniform_box, std::max(width, height));
        }
    }
    trace_fmt("aug:uniform %d", uniform_box);

    // 原版美术副本：优先从“游戏自己那份图标影片”里克隆（启动器影片里只有启动器的
    // 美术），没有就退回当前影片。精灵连同放置矩阵、帧一起复制，子形状也克隆一份并
    // 改 id，所以即使原定义被换成测试图，这份副本仍是原版。
    std::function<bool(const std::vector<std::uint8_t>&, const std::vector<GfxTag>&,
                       std::uint16_t, std::uint16_t&, int)>
        clone_from;
    clone_from = [&](const std::vector<std::uint8_t>& src, const std::vector<GfxTag>& src_tags,
                     std::uint16_t source, std::uint16_t& out_id, int depth) -> bool {
        if (depth > 3 || max_id >= 0xFFF0u) {
            return false;
        }
        for (const GfxTag& tag : src_tags) {
            if ((tag.code != kTagDefineShape3 && tag.code != kTagDefineSprite) ||
                tag.end < tag.body + 2 || gfx_u16(src, tag.body) != source) {
                continue;
            }
            const std::uint16_t clone_id = static_cast<std::uint16_t>(max_id + 1);
            // 先占住这个 id：下面递归克隆子形状时还要从 max_id 取下一个 id，否则
            // 子克隆会拿到同一个号，精灵就指向自己了。
            max_id = clone_id;
            if (tag.code == kTagDefineShape3) {
                std::vector<std::uint8_t> body(
                    src.begin() + static_cast<std::ptrdiff_t>(tag.body),
                    src.begin() + static_cast<std::ptrdiff_t>(tag.end));
                body[0] = static_cast<std::uint8_t>(clone_id & 0xFFu);
                body[1] = static_cast<std::uint8_t>(clone_id >> 8);
                added.push_back(AddedTag{kTagDefineShape3, clone_id, std::move(body)});
                out_id = clone_id;
                return true;
            }
            // 精灵可能由多个子对象叠出来（背景 + 图案），也可能带帧。
            // 整个内部 tag 流原样复制（ShowFrame 等一律保留），只把
            // PlaceObject2 里“放置新角色”的 id 换成克隆件；子角色不是
            // 形状 / 精灵（例如文本、字体）时保持原 id，画面仍是原版。
            std::vector<GfxTag> inner;
            std::vector<std::uint8_t> body;
            bool has_placement = false;
            if (gfx_tag_stream(src, tag.body + 4, tag.end, inner)) {
                gfx_put_u16(body, clone_id);
                gfx_put_u16(body, gfx_u16(src, tag.body + 2));
                for (const GfxTag& placement : inner) {
                    std::vector<std::uint8_t> copy(
                        src.begin() + static_cast<std::ptrdiff_t>(placement.body),
                        src.begin() + static_cast<std::ptrdiff_t>(placement.end));
                    if (placement.code == 26 && placement.end >= placement.body + 5) {
                        if ((src[placement.body] & 0x02u) != 0) {
                            const std::uint16_t child = gfx_u16(src, placement.body + 3);
                            std::uint16_t child_clone = 0;
                            if (clone_from(src, src_tags, child, child_clone, depth + 1)) {
                                copy[3] = static_cast<std::uint8_t>(child_clone & 0xFFu);
                                copy[4] = static_cast<std::uint8_t>(child_clone >> 8);
                            }
                        }
                        has_placement = true;
                    }
                    gfx_append_tag(body, placement.code, copy);
                }
            }
            if (has_placement) {
                trace_fmt("aug:clone %u from %u body=%zu", clone_id, source, body.size());
                gfx_append_tag(body, kTagEnd, std::vector<std::uint8_t>{});
                added.push_back(AddedTag{kTagDefineSprite, clone_id, std::move(body)});
                out_id = clone_id;
                return true;
            }
            std::vector<std::uint8_t> raw(src.begin() + static_cast<std::ptrdiff_t>(tag.body),
                                          src.begin() + static_cast<std::ptrdiff_t>(tag.end));
            raw[0] = static_cast<std::uint8_t>(clone_id & 0xFFu);
            raw[1] = static_cast<std::uint8_t>(clone_id >> 8);

            added.push_back(AddedTag{tag.code, clone_id, std::move(raw)});
            out_id = clone_id;
            return true;
        }
        return false;
    };

    // 克隆原版美术时优先用“游戏自己那份图标影片”；没有就退回当前影片。
    std::vector<std::uint8_t> art_bytes;
    std::vector<GfxTag> art_tags;
    std::vector<GfxClass> art_classes;
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        art_bytes = g_icon_art;
        art_tags = g_icon_art_tags;
        art_classes = g_icon_art_classes;
    }
    if (!art_bytes.empty()) {
        trace_fmt("aug:art using %zu bytes", art_bytes.size());
    }

    for (const auto& [character, name] : icons) {
        // 每个 (按钮, 键名) 生成一个变体类；不同状态如果解析到同一个键，共用一个类。
        struct IconVariant {
            std::string key;
            const TestImage* art = nullptr;
            std::vector<std::uint8_t> mosaic_body;
            std::uint16_t mosaic_id = 0;
            int primary_rank = 99;
            bool primary_state_icon = false;
        };
        std::vector<IconVariant> variants;
        for (int state = 0; state < ac_keymap::kStateCount; ++state) {
            std::string key;
            const TestImage* art =
                image_for != nullptr ? image_for(name, state, &key) : nullptr;
            if (art == nullptr || !art->ok || key.empty()) {
                continue;
            }
            std::size_t existing = variants.size();
            for (std::size_t v = 0; v < variants.size(); ++v) {
                if (variants[v].key == key) {
                    existing = v;
                    break;
                }
            }
            int rank = 3;
            if (state == primary_state) {
                rank = 0;
            } else if (state == static_cast<int>(ac_keymap::State::Menu)) {
                rank = 1;
            } else if (state == 0) {
                rank = 2;
            }
            if (existing == variants.size()) {
                IconVariant variant;
                variant.key = key;
                variant.art = art;
                variant.primary_rank = rank;
                variants.push_back(std::move(variant));
            } else if (rank < variants[existing].primary_rank) {
                variants[existing].primary_rank = rank;
            }
            if (state == primary_state) {
                variants[existing].primary_state_icon = true;
            }
        }
        if (variants.empty()) {
            continue;  // 所有状态都没有图：保持原版美术。
        }
        if (max_id >= 0xFFF0u) {
            out.error = "字符 id 用完了";
            return false;
        }
        int measured_width = 0;
        int measured_height = 0;
        ShapeBounds cell_bounds{0, 64, 0, 64};
        if (!gfx_character_bounds(input, tags, character, cell_bounds)) {
            cell_bounds = ShapeBounds{0, 64, 0, 64};
        }
        measured_width = cell_bounds.right - cell_bounds.left;
        measured_height = cell_bounds.bottom - cell_bounds.top;
        if (measured_width <= 0 || measured_height <= 0) {
            cell_bounds = ShapeBounds{0, 64, 0, 64};
            measured_width = 64;
            measured_height = 64;
        }
        const int cell_left = cell_bounds.left;
        const int cell_top = cell_bounds.top;
        const int cell_width = (measured_width > 0 && measured_width <= 4096) ? measured_width : 64;
        const int cell_height =
            (measured_height > 0 && measured_height <= 4096) ? measured_height : cell_width;
        trace_fmt("aug:cell %d x %d measured=%d x %d", cell_width, cell_height, measured_width,
                  measured_height);

        for (IconVariant& variant : variants) {
            if (max_id >= 0xFFF0u - 2) {
                out.error = "字符 id 用完了";
                return false;
            }
            // 色块模式：整张图变成“一张形状、多种填充”，再用只含一个子对象的精灵包起来
            // （单子对象精灵是实测能显示的；多子对象精灵实测画不出来）。
            std::vector<MosaicQuad> quads;
            gfx_mosaic_rects(cell_width, cell_height, *variant.art, quads, uniform_box);
            if (quads.empty()) {
                trace_fmt("aug:quads_failed %d x %d", cell_width, cell_height);
                variant.art = nullptr;
                continue;
            }
            // 色块坐标从 (cell_left, cell_top) 开始，和原形状自己的坐标范围对齐。
            for (MosaicQuad& quad : quads) {
                quad.x0 += cell_left;
                quad.x1 += cell_left;
                quad.y0 += cell_top;
                quad.y1 += cell_top;
            }
            const std::uint16_t mosaic_id = static_cast<std::uint16_t>(max_id + 1);
            if (!gfx_make_quads_shape(mosaic_id, quads, variant.mosaic_body)) {
                trace_fmt("aug:quads_shape_failed %zu", quads.size());
                variant.art = nullptr;
                continue;
            }
            max_id = mosaic_id;
            variant.mosaic_id = mosaic_id;
            added.push_back(AddedTag{kTagDefineShape3, mosaic_id, variant.mosaic_body});
            trace_fmt("aug:quads %zu art=%s", quads.size(), variant.art->source.c_str());

            const std::string test_name = gfx_icon_variant_class(name, variant.key);
            if (test_name.empty()) {
                out.error = "生成变体类名失败";
                return false;
            }
            const std::uint16_t wrapper = static_cast<std::uint16_t>(max_id + 1);
            max_id = wrapper;
            std::vector<std::uint8_t> sprite_body;
            gfx_make_wrapper_sprite(wrapper, mosaic_id, sprite_body);
            trace_fmt("aug:sprite %u children=1", wrapper);
            added.push_back(AddedTag{kTagDefineSprite, wrapper, std::move(sprite_body)});
            new_classes.emplace_back(wrapper, test_name);
            new_exports.emplace_back(wrapper, test_name);
            trace_fmt("aug:variant %s", test_name.c_str());
        }
        IconVariant* primary = nullptr;
        for (IconVariant& variant : variants) {
            if (variant.art == nullptr || !variant.primary_state_icon) {
                continue;
            }
            if (primary == nullptr || variant.primary_rank < primary->primary_rank) {
                primary = &variant;
            }
        }
        if (primary == nullptr) {
            continue;
        }
        bool original_is_sprite = false;
        for (const GfxTag& tag : tags) {
            if (tag.code == kTagDefineSprite && tag.end >= tag.body + 2 &&
                gfx_u16(input, tag.body) == character) {
                original_is_sprite = true;
                break;
            }
        }

        // 原版美术副本：优先照“游戏自己那份图标影片”克隆，这样启动器接管过的画面
        // 关掉测试也能回到真正的原版；没有这份数据时才退回克隆当前影片。
        {
            std::uint16_t orig_clone = 0;
            std::uint16_t art_source = 0;
            bool cloned = false;
            if (!art_bytes.empty() && icon_art_find(art_classes, name, art_source)) {
                cloned = clone_from(art_bytes, art_tags, art_source, orig_clone, 0);
                if (cloned) {
                    trace_fmt("aug:orig art %u -> %u", art_source, orig_clone);
                }
            }
            if (!cloned) {
                cloned = clone_from(input, tags, character, orig_clone, 0);
            }
            if (cloned) {
                const std::string orig_name =
                    std::string(kOrigClassPrefix) + name.substr(prefix_len);
                new_classes.emplace_back(orig_clone, orig_name);
                new_exports.emplace_back(orig_clone, orig_name);
            }
        }

        // 原地替换：启动器接管了 getDefinition，有些界面（设置页）在 VM 建好时就把
        // 原始类实例缓存住了，重定向改不到它们，只有改原字符自己的定义才能保证显示。
        // 用 primary_state 那一份（启动主菜单传 Menu，得到 [menu] 的键）。
        (void)original_is_sprite;
        for (const GfxTag& tag : tags) {
            if ((tag.code != kTagDefineShape3 && tag.code != kTagDefineSprite) ||
                tag.end < tag.body + 2 || gfx_u16(input, tag.body) != character) {
                continue;
            }
            ReplacedTag replacement;
            replacement.code = tag.code;
            replacement.id = character;
            if (tag.code == kTagDefineShape3) {
                replacement.body = primary->mosaic_body;  // 色块形状直接顶替原形状
            } else if (!(gfx_make_sprite_like(input, tags, character, primary->mosaic_id,
                                               replacement.body))) {
                gfx_make_wrapper_sprite(character, primary->mosaic_id, replacement.body);
            }
            replaced.push_back(std::move(replacement));
            break;
        }
    }

    // 新定义必须放在第一帧之前：放在帧之后的符号在加载期不可见，
    // getDefinition 也就查不到我们的测试类（vodka 的 with_sprite_copies 同样这么做）。
    std::size_t insert_at = tags.size();
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].code == kTagShowFrame) {
            insert_at = i;
            break;
        }
    }
    if (insert_at == tags.size()) {
        for (std::size_t i = 0; i < tags.size(); ++i) {
            if (tags[i].code == kTagEnd) {
                insert_at = i;
                break;
            }
        }
    }

    // 新字符定义要放在“第一个字符定义”之前：原地替换的图标形状在文件里可能很靠前，
    // 形状引用的位图必须更早定义，否则 Scaleform 流式解析会读到未定义的 id 而崩溃。
    // 但绝不能插到 FileAttributes(69) / Metadata(77) / SetBackgroundColor(9) 之前：
    // 这些必须留在影片开头，插到它们前面会让整部影片失效（实测整个界面只剩背景、字全没了）。
    std::size_t defs_at = tags.size();
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].code == kTagDefineShape3 || tags[i].code == kTagDefineSprite) {
            defs_at = i;
            break;
        }
    }
    if (defs_at == tags.size()) {
        defs_at = insert_at;
    }

    std::size_t swap_hits = 0;
    std::size_t swap_bytes = 0;
    std::size_t dup_skips = 0;
    std::size_t swap_shape = 0;
    std::size_t swap_sprite = 0;
    std::size_t tag_shape = 0;
    std::size_t tag_sprite = 0;
    for (const GfxTag& t : tags) {
        if (t.code == kTagDefineShape3) {
            ++tag_shape;
        } else if (t.code == kTagDefineSprite) {
            ++tag_sprite;
        }
    }
    trace_fmt("aug:tagcount %zu shape3=%zu sprite=%zu", tags.size(), tag_shape, tag_sprite);
    for (std::size_t r = 0; r < replaced.size() && r < 3; ++r) {
        trace_fmt("aug:rep[%zu] code=%u id=%u body=%zu", r, replaced[r].code, replaced[r].id,
                  replaced[r].body.size());
    }
    for (std::size_t i = 0; i < tags.size(); ++i) {
        const GfxTag& tag = tags[i];
        if (i == defs_at) {
            for (const AddedTag& extra : added) {
                gfx_append_tag(rebuilt, extra.code, extra.body);
            }
            trace_fmt("aug:defs_at %zu/%zu first=%u", i, tags.size(), tag.code);
        }
        if (i == insert_at) {
            // 只给测试符号建一张新的导出表：原有表不动，避免破坏原影片。
            if (!new_exports.empty()) {
                if (new_exports.size() > 0xFFFFu) {
                    out.error = "ExportAssets 项数过多";
                    return false;
                }
                std::vector<std::uint8_t> table;
                gfx_put_u16(table, static_cast<std::uint16_t>(new_exports.size()));
                for (const auto& [id, name] : new_exports) {
                    gfx_put_u16(table, id);
                    table.insert(table.end(), name.begin(), name.end());
                    table.push_back(0);
                }
                trace_fmt("aug:export %zu", new_exports.size());
                gfx_append_tag(rebuilt, kTagExportAssets, table);
            }
            if (!new_classes.empty()) {
                vise_abc::Writer writer;
                bool defined = true;
                for (const auto& entry : new_classes) {
                    if (!writer.sprite_asset(entry.second)) {
                        defined = false;
                        break;
                    }
                }
                if (defined) {
                    std::vector<std::uint8_t> abc = writer.do_abc();
                    trace_stage("aug:abc");
                    gfx_append_tag(rebuilt, kTagDoAbc, abc);
                } else {
                    out.error = "生成 AS3 类定义失败";
                    return false;
                }
                if (new_classes.size() > 0xFFFFu) {
                    out.error = "SymbolClass 项数过多";
                    return false;
                }
                std::vector<std::uint8_t> table;
                gfx_put_u16(table, static_cast<std::uint16_t>(new_classes.size()));
                for (const auto& [id, name] : new_classes) {
                    gfx_put_u16(table, id);
                    table.insert(table.end(), name.begin(), name.end());
                    table.push_back(0);
                }
                gfx_append_tag(rebuilt, kTagSymbolClass, table);
            }
        }
        if (tag.code == kTagEnd) {
            rebuilt.insert(rebuilt.end(),
                           input.begin() + static_cast<std::ptrdiff_t>(tag.start), input.end());
            break;
        }
        bool swapped = false;
        if (tag.end >= tag.body + 2) {
            const std::uint16_t id = gfx_u16(input, tag.body);
            for (const ReplacedTag& replacement : replaced) {
                if (replacement.id == id && replacement.code == tag.code) {
                    gfx_append_tag(rebuilt, replacement.code, replacement.body);
                    swapped = true;
                    ++swap_hits;
                    if (tag.code == kTagDefineShape3) {
                        ++swap_shape;
                    } else {
                        ++swap_sprite;
                    }
                    swap_bytes += tag.end - tag.start;
                    break;
                }
            }
        }
        if (swapped) {
            continue;
        }
        bool duplicated = false;
        for (const AddedTag& extra : added) {
            if (tag.end >= tag.body + 2 && extra.id != 0 && gfx_u16(input, tag.body) == extra.id) {
                duplicated = true;
                ++dup_skips;
                break;
            }
        }
        if (duplicated) {
            continue;
        }
        rebuilt.insert(rebuilt.end(),
                       input.begin() + static_cast<std::ptrdiff_t>(tag.start),
                       input.begin() + static_cast<std::ptrdiff_t>(tag.end));
    }
    if (rebuilt.size() > 0xFFFFFFFFu) {
        out.error = "改写后的影片过大";
        return false;
    }
    {
        char marker[160]{};
        std::snprintf(marker, sizeof(marker),
                      "aug:rebuilt %zu swaps=%zu replaced_bytes=%zu added=%zu/%zu replaced=%zu/%zu dups=%zu", 
                      rebuilt.size(), swap_hits, swap_bytes, added.size(),
                      [&] { std::size_t n = 0; for (const AddedTag& a : added) n += a.body.size(); return n; }(),
                      replaced.size(),
                      [&] { std::size_t n = 0; for (const ReplacedTag& r : replaced) n += r.body.size(); return n; }(),
                      dup_skips);
        trace_fmt("aug:swapkinds shape3=%zu sprite=%zu", swap_shape, swap_sprite);
        trace_stage(marker);
    }
    const std::uint32_t length = static_cast<std::uint32_t>(rebuilt.size());
    rebuilt[4] = static_cast<std::uint8_t>(length & 0xFFu);
    rebuilt[5] = static_cast<std::uint8_t>((length >> 8) & 0xFFu);
    rebuilt[6] = static_cast<std::uint8_t>((length >> 16) & 0xFFu);
    rebuilt[7] = static_cast<std::uint8_t>((length >> 24) & 0xFFu);

    // 自检：改写后的影片必须还能解析，且新类名都在 SymbolClass / ExportAssets 里。
    std::size_t check_first = 0;
    std::vector<GfxTag> check_tags;
    if (!gfx_split_movie(rebuilt, check_first, check_tags)) {
        out.error = "改写后的影片不可解析";
        return false;
    }
    std::size_t check_index = 0;
    std::vector<GfxClass> check_classes;
    if (!gfx_symbol_classes(rebuilt, check_tags, check_index, check_classes)) {
        out.error = "改写后的 SymbolClass 不可解析";
        return false;
    }
    std::vector<GfxClass> check_exports;
    if (!gfx_export_classes(rebuilt, check_tags, check_exports)) {
        out.error = "改写后的 ExportAssets 不可解析";
        return false;
    }
    for (const auto& [id, name] : new_classes) {
        bool present = false;
        for (const GfxClass& entry : check_classes) {
            if (entry.name == name) {
                present = true;
                break;
            }
        }
        if (!present) {
            out.error = "改写后的测试类名缺失";
            return false;
        }
    }
    for (const auto& [id, name] : new_exports) {
        bool present = false;
        for (const GfxClass& entry : check_exports) {
            if (entry.name == name) {
                present = true;
                break;
            }
        }
        if (!present) {
            out.error = "改写后的导出类名缺失";
            return false;
        }
    }
    out.class_names.clear();
    for (const auto& [id, name] : new_classes) {
        out.class_names.push_back(name);
    }
    out.replaced = replaced.size();
    {
        std::size_t added_bytes = 0;
        std::size_t replaced_bytes = 0;
        for (const AddedTag& extra : added) {
            added_bytes += extra.body.size() + 6;
        }
        for (const ReplacedTag& replacement : replaced) {
            replaced_bytes += replacement.body.size() + 6;
        }
        trace_fmt("aug:parts added=%zu/%zu replaced=%zu/%zu", added.size(), added_bytes,
                  replaced.size(), replaced_bytes);
    }
    out.added = added.size();
    out.bytes = std::move(rebuilt);
    out.inplace = inplace;
    out.ok = true;
    return true;
}

// 合成一部最小影片跑一遍改写器，确认编码器/解析器自洽（不需要游戏）。
bool gfx_self_test() {
    std::vector<std::uint8_t> movie;
    // GFX 头 = "GFX" + u32 长度 + 帧矩形（字节 8 的高 5 位是坐标位宽）+ 4 字节。
    // 这里位宽写 11，矩形占 7 字节，所以 tag 从 19 开始。
    std::uint8_t header[19] = {'G', 'F', 'X', 0, 0, 0, 0, 0, 11u << 3};
    movie.insert(movie.end(), header, header + sizeof(header));
    std::vector<std::vector<GfxPoint>> rect;
    gfx_add_rect(rect, 0, 0, 100, 100);
    std::vector<std::uint8_t> shape_body;
    if (!gfx_make_shape(10, rect, shape_body)) {
        return false;
    }
    gfx_append_tag(movie, kTagDefineShape3, shape_body);
    std::vector<std::uint8_t> sprite_body;
    gfx_make_wrapper_sprite(20, 10, sprite_body);
    gfx_append_tag(movie, kTagDefineSprite, sprite_body);
    // 第二份美术只登记在 ExportAssets（游戏实际影片的 38 个基础图标类就是这种形态）。
    std::vector<std::uint8_t> export_shape_body;
    if (!gfx_make_shape(11, rect, export_shape_body)) {
        return false;
    }
    gfx_append_tag(movie, kTagDefineShape3, export_shape_body);
    std::vector<std::uint8_t> export_sprite_body;
    gfx_make_wrapper_sprite(21, 11, export_sprite_body);
    gfx_append_tag(movie, kTagDefineSprite, export_sprite_body);
    std::vector<std::uint8_t> class_body;
    gfx_put_u16(class_body, 1);
    gfx_put_u16(class_body, 20);
    const char icon_name[] = "platform_xbsx.input_icons.Main_Button_4";
    class_body.insert(class_body.end(), icon_name, icon_name + sizeof(icon_name));
    gfx_append_tag(movie, kTagSymbolClass, class_body);
    std::vector<std::uint8_t> export_body;
    gfx_put_u16(export_body, 1);
    gfx_put_u16(export_body, 21);
    const char export_name[] = "platform_xbsx.input_icons.Main_Button_34";
    export_body.insert(export_body.end(), export_name, export_name + sizeof(export_name));
    gfx_append_tag(movie, kTagExportAssets, export_body);
    gfx_append_tag(movie, kTagEnd, std::vector<std::uint8_t>{});
    const std::uint32_t length = static_cast<std::uint32_t>(movie.size());
    movie[4] = static_cast<std::uint8_t>(length & 0xFFu);
    movie[5] = static_cast<std::uint8_t>((length >> 8) & 0xFFu);
    movie[6] = static_cast<std::uint8_t>((length >> 16) & 0xFFu);
    movie[7] = static_cast<std::uint8_t>((length >> 24) & 0xFFu);
    IconTestMovie result;
    TestImage art;
    make_builtin_test_image(art);
    if (!gfx_augment_icon_movie(movie, result,
                                [&art](const std::string&, int, std::string* key) {
                                    if (key != nullptr) {
                                        *key = "Space";
                                    }
                                    return &art;
                                },
                                0)) {
        log("图标测试: 改写器自检失败 —— %s", result.error.c_str());
        return false;
    }
    bool saw_export_variant = false;
    for (const std::string& name : result.class_names) {
        if (name == "vise_test.input_icons.Main_Button_34_Space") {
            saw_export_variant = true;
            break;
        }
    }
    if (!saw_export_variant) {
        log("图标测试: 改写器自检失败 —— ExportAssets-only 的 Main_Button_34 没有被识别");
        return false;
    }
    log("图标测试: 改写器自检通过（合成影片 %zu -> %zu 字节，测试类 %zu 个，含 ExportAssets-only 图标，原地替换 %zu 个）",
        movie.size(), result.bytes.size(), result.class_names.size(), result.replaced);
    return true;
}


std::atomic<bool> g_test_enabled{false};
std::atomic<bool> g_test_ready{false};
// 1 = 状态行附带潜行两个原生的原始返回值，用来确认潜行判定（排查完置 0）。
// 崩溃追踪只在这个开关打开时写文件：debug=1 或【图标替换测试】打开时写。
std::atomic<std::int64_t> g_test_served{0};
std::atomic<std::int64_t> g_test_redirect_hits{0};
std::atomic<std::int64_t> g_test_redirect_misses{0};
std::atomic<std::int64_t> g_getdef_calls{0};
std::atomic<int> g_getdef_name_count{0};
char g_getdef_names[3][96]{};
// 同一个类名在不同 VM/域上时好时坏：按 vm 记命中/未命中，判断是不是“老 VM 里没有我们的类”。
VmLookupStat g_vm_stats[8]{};
std::atomic<int> g_vm_stat_count{0};
std::mutex g_vm_stat_mutex;
