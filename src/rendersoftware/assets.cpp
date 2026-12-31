#include "assets.hpp"
#include "../gmrt_project.hpp"
#include "bit_cast.hpp"
#include "platform/wii/gpu.hpp"
#if REGML_DSI
#include "platform/dsi/gpu.hpp"
#endif
#if REGML_GLMODERN
#include "glmodern/gl_gpu.hpp"
#elif REGML_GX2
#include "gx2/gx2_gpu.hpp"
#endif
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <png.h>
#if REGML_WII
#include <malloc.h>
extern "C" std::uint32_t SYS_GetArena2Size(void);
#endif
#if REGML_HAS_BZIP2
#include <bzlib.h>
#endif
namespace regml {
#if REGML_DSI
#include <cerrno>
std::uint64_t dsi_timer_ticks() noexcept;
#endif
namespace {
#if REGML_DSI
void dsi_fast_font_invalidate_hook() noexcept;
#endif
#if REGML_WII
std::size_t wii_available_memory_bytes() noexcept {
    const auto heap = mallinfo();
    const std::size_t heap_free = heap.fordblks > 0 ? static_cast<std::size_t>(heap.fordblks) : 0;
    const std::size_t mem2_free = static_cast<std::size_t>(SYS_GetArena2Size());
    return heap_free + mem2_free;
}
std::uint32_t read_be32(const std::uint8_t *bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
}
#endif
std::uint32_t next_asset_cache_generation = 0;
struct DecodedQoi {
    int width = 0, height = 0;
    std::vector<std::uint32_t> pixels;
};
std::uint16_t read_le16(const std::uint8_t *bytes) {
    return static_cast<std::uint16_t>(bytes[0] | (static_cast<unsigned>(bytes[1]) << 8));
}
std::uint32_t read_le32(const std::uint8_t *bytes) {
    return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}
std::uint64_t read_le64(const std::uint8_t *bytes) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i)
        value |= static_cast<std::uint64_t>(bytes[i]) << (i * 8);
    return value;
}
DecodedQoi decode_qoi(std::span<const std::uint8_t> bytes, bool compressed, std::size_t offset) {
    std::vector<std::uint8_t> decoded;
    if (compressed) {
        if (bytes.size() < 12 || std::memcmp(bytes.data(), "2zoq", 4) != 0)
            throw Error(ErrorKind::malformed, "invalid BZ2-QOI texture header", offset);
#if REGML_HAS_BZIP2
        const auto payload_size = static_cast<std::size_t>(read_le32(bytes.data() + 8));
        if (payload_size > 64ULL * 1024 * 1024 || payload_size > std::numeric_limits<unsigned int>::max() ||
            bytes.size() - 12 > std::numeric_limits<unsigned int>::max())
            throw Error(ErrorKind::unsupported, "BZ2-QOI texture exceeds decode limit", offset);
        decoded.resize(payload_size);
        unsigned int decoded_size = static_cast<unsigned int>(decoded.size());
        const auto status = BZ2_bzBuffToBuffDecompress(
            reinterpret_cast<char *>(decoded.data()), &decoded_size,
            reinterpret_cast<char *>(const_cast<std::uint8_t *>(bytes.data() + 12)),
            static_cast<unsigned int>(bytes.size() - 12), 0, 0);
        if (status != BZ_OK || decoded_size != decoded.size())
            throw Error(ErrorKind::malformed, "BZ2-QOI texture decompression failed", offset);
        bytes = decoded;
#else
        throw Error(ErrorKind::unsupported, "BZ2-QOI textures require BZip2 support", offset);
#endif
    }
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "fioq", 4) != 0)
        throw Error(ErrorKind::malformed, "invalid QOI texture header", offset);
    DecodedQoi result;
    result.width = read_le16(bytes.data() + 4);
    result.height = read_le16(bytes.data() + 6);
    const auto encoded_size = static_cast<std::size_t>(read_le32(bytes.data() + 8));
    if (!result.width || !result.height || result.width > 8192 || result.height > 8192 ||
        encoded_size > bytes.size() - 12)
        throw Error(ErrorKind::malformed, "invalid QOI texture dimensions or data size", offset);
    const auto pixel_count = static_cast<std::size_t>(result.width) * result.height;
    if (pixel_count > 4ULL * 1024 * 1024)
        throw Error(ErrorKind::unsupported, "QOI texture exceeds decode limit", offset);
    const auto encoded = bytes.subspan(12, encoded_size);
    std::array<std::array<std::uint8_t, 4>, 64> index{};
    std::array<std::uint8_t, 4> pixel{0, 0, 0, 255};
    std::size_t position = 0, output = 0;
    result.pixels.resize(pixel_count);
    auto require = [&](std::size_t count) {
        if (position > encoded.size() || count > encoded.size() - position)
            throw Error(ErrorKind::malformed, "truncated FIOQ pixel stream", offset + 12 + position);
    };
    auto hash_pixel = [&] {
        return static_cast<std::size_t>((pixel[0] ^ pixel[1] ^ pixel[2] ^ pixel[3]) & 0x3f);
    };
    auto emit = [&] {
        result.pixels[output++] = (static_cast<std::uint32_t>(pixel[3]) << 24) |
                                  (static_cast<std::uint32_t>(pixel[0]) << 16) |
                                  (static_cast<std::uint32_t>(pixel[1]) << 8) | pixel[2];
    };
    auto signed_bits = [](unsigned value, unsigned bits) {
        const unsigned sign = 1U << (bits - 1);
        return (value & sign) ? static_cast<int>(value) - static_cast<int>(1U << bits)
                              : static_cast<int>(value);
    };
    auto update_diff = [&](int dr, int dg, int db, int da = 0) {
        pixel[0] = static_cast<std::uint8_t>(static_cast<int>(pixel[0]) + dr);
        pixel[1] = static_cast<std::uint8_t>(static_cast<int>(pixel[1]) + dg);
        pixel[2] = static_cast<std::uint8_t>(static_cast<int>(pixel[2]) + db);
        pixel[3] = static_cast<std::uint8_t>(static_cast<int>(pixel[3]) + da);
        index[hash_pixel()] = pixel;
        emit();
    };
    while (output < pixel_count) {
        require(1);
        const auto op = encoded[position++];
        if ((op & 0xc0) == 0x00) {
            pixel = index[op & 0x3f];
            emit();
            continue;
        }
        if ((op & 0xc0) == 0x40) {
            std::size_t run = 0;
            if ((op & 0xe0) == 0x60) {
                require(1);
                run = (static_cast<std::size_t>(op & 0x1f) << 8) + encoded[position++] + 33;
            } else {
                run = static_cast<std::size_t>(op & 0x1f) + 1;
            }
            if (run > pixel_count - output)
                throw Error(ErrorKind::malformed, "FIOQ run exceeds image dimensions",
                            offset + 12 + position);
            while (run--)
                emit();
            continue;
        }
        if ((op & 0xc0) == 0x80) {
            update_diff(signed_bits((op >> 4) & 3, 2), signed_bits((op >> 2) & 3, 2), signed_bits(op & 3, 2));
            continue;
        }
        if ((op & 0xf0) == 0xc0 || (op & 0xf0) == 0xd0) {
            require(1);
            const auto second = encoded[position++];
            const int dr = (op & 0xf0) == 0xd0 ? static_cast<int>(op & 0x0f) - 16 : op & 0x0f;
            update_diff(dr, signed_bits(second >> 4, 4), signed_bits(second & 0x0f, 4));
            continue;
        }
        if ((op & 0xf0) == 0xe0) {
            require(2);
            const std::uint32_t packed = (static_cast<std::uint32_t>(op & 0x0f) << 16) |
                                         (static_cast<std::uint32_t>(encoded[position]) << 8) |
                                         encoded[position + 1];
            position += 2;
            update_diff(signed_bits((packed >> 15) & 0x1f, 5), signed_bits((packed >> 10) & 0x1f, 5),
                        signed_bits((packed >> 5) & 0x1f, 5), signed_bits(packed & 0x1f, 5));
            continue;
        }
        if ((op & 0xf0) == 0xf0) {
            for (int channel = 0; channel < 4; ++channel)
                if (op & (0x08 >> channel)) {
                    require(1);
                    pixel[static_cast<std::size_t>(channel)] = encoded[position++];
                }
            index[hash_pixel()] = pixel;
            emit();
            continue;
        }
        throw Error(ErrorKind::malformed, "unknown FIOQ operation", offset + 11 + position);
    }
    return result;
}
#if REGML_LOW_MEMORY
std::vector<std::uint32_t>
read_png_region(const Package &package, std::size_t offset, int x, int y, int w, int h) {
    struct Input {
        const Package *package;
        std::size_t position, end;
    } input{&package, offset, package.find_chunk("TXTR")->data_offset + package.find_chunk("TXTR")->size};
    auto *png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png)
        throw Error(ErrorKind::io, "PNG reader allocation failed");
    auto *info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        throw Error(ErrorKind::io, "PNG metadata allocation failed");
    }
    struct Guard {
        png_structp &png;
        png_infop &info;
        ~Guard() { png_destroy_read_struct(&png, &info, nullptr); }
    } guard{png, info};
    std::vector<std::uint32_t> pixels;
    std::vector<unsigned char> row;
    if (setjmp(png_jmpbuf(png)))
        throw Error(ErrorKind::malformed, "streamed texture PNG decode failed", offset);
    png_set_read_fn(png, &input, [](png_structp decoder, png_bytep output, png_size_t length) {
        auto &source = *static_cast<Input *>(png_get_io_ptr(decoder));
        bool failed = source.position > source.end || length > source.end - source.position;
        if (!failed) {
            try {
                source.package->read_into(source.position, {output, length});
                source.position += length;
            } catch (...) {
                failed = true;
            }
        }
        if (failed)
            png_error(decoder, "texture read exceeds package or failed");
    });
    png_read_info(png, info);
    const auto width = png_get_image_width(png, info), height = png_get_image_height(png, info);
    const int color = png_get_color_type(png, info), bits = png_get_bit_depth(png, info);
    if (!width || !height || width > 8192 || height > 8192 || x < 0 || y < 0 || w < 0 || h < 0 ||
        static_cast<std::size_t>(x) + w > width || static_cast<std::size_t>(y) + h > height)
        throw Error(ErrorKind::malformed, "texture region outside page", offset);
    if (bits == 16)
        png_set_strip_16(png);
    if (color == PNG_COLOR_TYPE_PALETTE)
        png_set_palette_to_rgb(png);
    if (color == PNG_COLOR_TYPE_GRAY && bits < 8)
        png_set_expand_gray_1_2_4_to_8(png);
    const bool transparent = png_get_valid(png, info, PNG_INFO_tRNS);
    if (transparent)
        png_set_tRNS_to_alpha(png);
    if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    if (!(color & PNG_COLOR_MASK_ALPHA) && !transparent)
        png_set_add_alpha(png, 255, PNG_FILLER_AFTER);
    if constexpr (std::endian::native == std::endian::little)
        png_set_bgr(png);
    else
        png_set_swap_alpha(png);
    const int passes = png_set_interlace_handling(png);
    png_read_update_info(png, info);
    row.resize(png_get_rowbytes(png, info));
    pixels.resize(static_cast<std::size_t>(w) * h);
    // unpack the atlas a row at a time and keep only the sprite we need
    for (int pass = 0; pass < passes; ++pass)
        for (png_uint_32 iy = 0; iy < height; ++iy) {
            const bool selected = iy >= static_cast<unsigned>(y) && iy - y < static_cast<unsigned>(h);
            auto *destination = selected ? pixels.data() + static_cast<std::size_t>(iy - y) * w : nullptr;
            if (passes > 1) {
                std::fill(row.begin(), row.end(), 0);
                if (selected)
                    std::copy_n(reinterpret_cast<const unsigned char *>(destination),
                                static_cast<std::size_t>(w) * 4,
                                row.data() + static_cast<std::size_t>(x) * 4);
            }
            png_read_row(png, row.data(), nullptr);
            if (selected)
                std::copy_n(row.data() + static_cast<std::size_t>(x) * 4, static_cast<std::size_t>(w) * 4,
                            reinterpret_cast<unsigned char *>(destination));
        }
    png_read_end(png, info);
    return pixels;
}
#endif
std::size_t frame_index(double frame, std::size_t count) {
    if (frame >= 0 && frame < static_cast<double>(count))
        return static_cast<std::size_t>(frame);
    double wrapped = std::fmod(std::floor(frame), static_cast<double>(count));
    if (wrapped < 0)
        wrapped += static_cast<double>(count);
    return static_cast<std::size_t>(wrapped);
}
} // namespace
GameAssets::GameAssets(const Package &package, const std::filesystem::path &directory)
    : package_(package), cache_generation_(++next_asset_cache_generation) {
    std::unordered_map<std::string, std::vector<std::uint8_t>> chunk_data;
    auto data_for = [&](const Chunk &c) -> const std::vector<std::uint8_t> & {
        const auto key = std::string(c.tag.data(), c.tag.size());
        auto [it, inserted] = chunk_data.try_emplace(key);
        if (inserted) {
            auto size = c.size;
            if (c.name() == "TXTR") {
                const auto prefix = package.read_bytes(c.data_offset, 4);
                const auto count = BinaryView(prefix, c.data_offset).u32(0);
                if (count > (c.size - 4) / 4)
                    throw Error(ErrorKind::malformed, "texture table range", c.data_offset);
                const auto table = package.read_bytes(c.data_offset, 4 + static_cast<std::size_t>(count) * 4);
                const BinaryView view(table, c.data_offset);
                const bool bytecode17 =
                    package.general_info() && package.general_info()->bytecode_version == 17;
                size = table.size();
                for (std::size_t i = 0; i < count; ++i) {
                    const auto at = view.u32(4 + i * 4);
                    const auto record_size = bytecode17 ? std::size_t{28} : std::size_t{8};
                    if (at < c.data_offset || at - c.data_offset > c.size ||
                        c.size - (at - c.data_offset) < record_size)
                        throw Error(ErrorKind::malformed, "texture record range", at);
                    size = std::max<std::size_t>(size,
                                                 static_cast<std::size_t>(at - c.data_offset) + record_size);
                }
            }
            it->second = package.read_bytes(c.data_offset, size);
        }
        return it->second;
    };
    auto view_for = [&](const Chunk &c) { return BinaryView(data_for(c), c.data_offset); };
    auto list = [&](std::size_t at, const Chunk &c) {
        if (at < c.data_offset || at > c.data_offset + c.size || c.data_offset + c.size - at < 4)
            throw Error(ErrorKind::malformed, "asset list outside chunk", at);
        const auto data = view_for(c);
        const auto local = at - c.data_offset;
        const auto count = static_cast<std::size_t>(data.u32(local));
        if (count > 1'000'000 || count > (c.data_offset + c.size - at - 4) / 4)
            throw Error(ErrorKind::malformed, "asset list count", at);
        std::vector<std::size_t> out;
        for (std::size_t i = 0; i < count; ++i) {
            const auto p = data.u32(local + 4 + i * 4);
            if (p && (p < c.data_offset || p >= c.data_offset + c.size))
                throw Error(ErrorKind::malformed, "asset record outside chunk", p);
            out.push_back(p);
        }
        return out;
    };
    auto rec = [&](std::size_t at, const Chunk &c, std::size_t bytes) {
        if (at < c.data_offset || at > c.data_offset + c.size || bytes > c.data_offset + c.size - at)
            throw Error(ErrorKind::malformed, "asset record range", at);
        return view_for(c).slice(at - c.data_offset, bytes);
    };
    const auto *tx = package.find_chunk("TXTR");
    const auto *tp = package.find_chunk("TPAG");
    const auto *sp = package.find_chunk("SPRT");
    const auto *fo = package.find_chunk("FONT");
    if (!tx || !tp || !sp || !fo)
        throw Error(ErrorKind::unsupported, "graphics resources missing");
    const bool bytecode17 = package.general_info() && package.general_info()->bytecode_version == 17;
    auto sprite_frames = [&](std::size_t p) {
        const auto marker = rec(p, *sp, 60).u32(56);
        if (marker != 0xffffffffU)
            return std::pair{p + 56, static_cast<std::size_t>(marker)};
        const auto header = rec(p, *sp, 68);
        const auto version = header.u32(60);
        const auto type = header.u32(64);
        if (!bytecode17 || type != 0 || version == 0)
            throw Error(ErrorKind::unsupported, "special sprite type is unsupported", p + 56);
        const auto list_at = p + 76 + (version >= 2 ? 4 : 0) + (version >= 3 ? 4 : 0);
        const auto count = rec(list_at, *sp, 4).u32(0);
        return std::pair{list_at, static_cast<std::size_t>(count)};
    };
    const auto texture_records = list(tx->data_offset, *tx);
    pages_.reserve(texture_records.size() + max_dynamic_sprites_);
    for (auto p : texture_records) {
        if (!bytecode17) {
            const auto r = rec(p, *tx, 8);
            const auto image = r.u32(4);
            if (image < tx->data_offset || image >= tx->data_offset + tx->size)
                throw Error(ErrorKind::malformed, "PNG outside TXTR", p + 4);
            pages_.push_back({0, 0, image});
            continue;
        }
        const auto r = rec(p, *tx, 28);
        std::size_t image = 0;
        std::size_t image_field = 0;
        TextureFormat format = TextureFormat::png;
        for (const std::size_t field : {24U, 12U, 8U, 4U}) {
            const auto pointer = r.u32(field);
            if (pointer < tx->data_offset || pointer > tx->data_offset + tx->size ||
                tx->data_offset + tx->size - pointer < 4)
                continue;
            const auto signature = package.read_bytes(pointer, 4);
            if (signature[0] == 0x89 && signature[1] == 'P' && signature[2] == 'N' && signature[3] == 'G')
                format = TextureFormat::png;
            else if (signature[0] == '2' && signature[1] == 'z' && signature[2] == 'o' && signature[3] == 'q')
                format = TextureFormat::bzip2_qoi;
            else if (signature[0] == 'f' && signature[1] == 'i' && signature[2] == 'o' && signature[3] == 'q')
                format = TextureFormat::qoi;
            else
                continue;
            image = pointer;
            image_field = field;
            break;
        }
        if (!image)
            throw Error(ErrorKind::unsupported, "external or unknown v17 texture format", p);
        const auto block_size = image_field == 24 || image_field == 12 ? r.u32(8) : 0;
        pages_.push_back({0, 0, image, block_size, format});
    }
    {
        std::filesystem::path texpack_path;
        std::error_code ec;
        if (!directory.empty()) {
            const auto candidate = directory / "regml-dsi.texpack";
            if (std::filesystem::exists(candidate, ec) && !ec)
                texpack_path = candidate;
        }
#if REGML_DSI
        if (texpack_path.empty()) {
            for (const char *fallback : {"regml-dsi.texpack", "nitro:/regml-dsi.texpack", "sd:/regml-dsi.texpack"}) {
                const std::filesystem::path candidate(fallback);
                if (std::filesystem::exists(candidate, ec) && !ec) {
                    texpack_path = candidate;
                    break;
                }
            }
        }
#endif
        if (!texpack_path.empty()) {
            std::ifstream texpack(texpack_path, std::ios::binary | std::ios::ate);
            if (texpack) {
                const auto end_pos = texpack.tellg();
                const auto file_size = end_pos > 0 ? static_cast<std::uint64_t>(end_pos) : 0ULL;
                texpack.seekg(0, std::ios::beg);
                std::uint8_t header[16]{};
                if (file_size >= 12 && texpack.read(reinterpret_cast<char *>(header), 12)) {
                    const bool is_v1 = std::memcmp(header, "RDSI1\0\0\0", 8) == 0;
                    const bool is_v2 = std::memcmp(header, "RDSI2\0\0\0", 8) == 0;
                    if (is_v2 && file_size >= 16 && texpack.read(reinterpret_cast<char *>(header + 12), 4)) {
                        const auto page_count = read_le32(header + 8);
                        const auto rect_count = read_le32(header + 12);
                        const std::uint64_t page_table_bytes = static_cast<std::uint64_t>(page_count) * 28ULL;
                        const std::uint64_t rect_table_bytes = static_cast<std::uint64_t>(rect_count) * 20ULL;
                        if (page_count <= 65536 && rect_count <= 262144 &&
                            16ULL + page_table_bytes + rect_table_bytes <= file_size) {
                            std::vector<std::uint8_t> page_table(static_cast<std::size_t>(page_table_bytes));
                            std::vector<std::uint8_t> rect_table(static_cast<std::size_t>(rect_table_bytes));
                            if ((page_table_bytes == 0 ||
                                 texpack.read(reinterpret_cast<char *>(page_table.data()),
                                              static_cast<std::streamsize>(page_table_bytes))) &&
                                (rect_table_bytes == 0 ||
                                 texpack.read(reinterpret_cast<char *>(rect_table.data()),
                                              static_cast<std::streamsize>(rect_table_bytes)))) {
                                dsi_texpack_path_ = std::move(texpack_path);
                                dsi_texpack_pages_.resize(page_count);
                                for (std::uint32_t i = 0; i < page_count; ++i) {
                                    const std::uint8_t *e = page_table.data() + static_cast<std::size_t>(i) * 28U;
                                    DsiTexpackPage entry;
                                    entry.orig_w = read_le32(e + 0);
                                    entry.orig_h = read_le32(e + 4);
                                    entry.scaled_w = read_le32(e + 8);
                                    entry.scaled_h = read_le32(e + 12);
                                    if (entry.orig_w > 0 && entry.orig_h > 0 && entry.scaled_w > 0 &&
                                        entry.scaled_h > 0 && entry.scaled_w <= 8192 &&
                                        entry.scaled_h <= 8192) {
                                        entry.valid = true;
                                        if (i < pages_.size()) {
                                            pages_[i].width = static_cast<int>(entry.scaled_w);
                                            pages_[i].height = static_cast<int>(entry.scaled_h);
                                        }
                                    }
                                    dsi_texpack_pages_[i] = entry;
                                }
                                dsi_texpack_rects_.resize(rect_count);
                                for (std::uint32_t i = 0; i < rect_count; ++i) {
                                    const std::uint8_t *e = rect_table.data() + static_cast<std::size_t>(i) * 20U;
                                    DsiTexpackRect rect;
                                    rect.page = read_le32(e + 0);
                                    rect.rx = read_le16(e + 4);
                                    rect.ry = read_le16(e + 6);
                                    rect.rw = read_le16(e + 8);
                                    rect.rh = read_le16(e + 10);
                                    rect.data_offset = read_le64(e + 12);
                                    dsi_texpack_rects_[i] = rect;
                                }
                            }
                        }
                    } else if (is_v1) {
                        const auto page_count = read_le32(header + 8);
                        const std::uint64_t table_bytes = static_cast<std::uint64_t>(page_count) * 28ULL;
                        if (page_count <= 65536 && 12ULL + table_bytes <= file_size) {
                            std::vector<std::uint8_t> table(static_cast<std::size_t>(table_bytes));
                            if (table_bytes == 0 ||
                                texpack.read(reinterpret_cast<char *>(table.data()), static_cast<std::streamsize>(table_bytes))) {
                                dsi_texpack_path_ = std::move(texpack_path);
                                dsi_texpack_pages_.resize(page_count);
                                for (std::uint32_t i = 0; i < page_count; ++i) {
                                    const std::uint8_t *e = table.data() + static_cast<std::size_t>(i) * 28U;
                                    DsiTexpackPage entry;
                                    entry.orig_w = read_le32(e + 0);
                                    entry.orig_h = read_le32(e + 4);
                                    entry.scaled_w = read_le32(e + 8);
                                    entry.scaled_h = read_le32(e + 12);
                                    entry.data_offset = read_le64(e + 16);
                                    entry.data_bytes = read_le32(e + 24);
                                    const std::uint64_t expected_bytes =
                                        static_cast<std::uint64_t>(entry.scaled_w) *
                                        static_cast<std::uint64_t>(entry.scaled_h) * sizeof(std::uint16_t);
                                    if (entry.orig_w > 0 && entry.orig_h > 0 && entry.scaled_w > 0 &&
                                        entry.scaled_h > 0 && entry.scaled_w <= 8192 && entry.scaled_h <= 8192 &&
                                        entry.data_bytes == expected_bytes &&
                                        entry.data_offset >= 12ULL + table_bytes &&
                                        entry.data_offset <= file_size &&
                                        entry.data_bytes <= file_size - entry.data_offset) {
                                        entry.valid = true;
                                        if (i < pages_.size()) {
                                            pages_[i].width = static_cast<int>(entry.scaled_w);
                                            pages_[i].height = static_cast<int>(entry.scaled_h);
                                        }
                                    }
                                    dsi_texpack_pages_[i] = entry;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    const auto texture_pages = list(tp->data_offset, *tp);
    regions_.reserve(texture_pages.size() + max_dynamic_sprites_);
    for (auto p : texture_pages) {
        const auto r = rec(p, *tp, 22);
        Region region{r.u16(0),  r.u16(2),  r.u16(4),  r.u16(6), r.u16(8),
                      r.u16(10), r.u16(12), r.u16(14), r.i16(20)};
        if (region.page < 0 || static_cast<std::size_t>(region.page) >= pages_.size())
            throw Error(ErrorKind::malformed, "invalid texture page ID", p + 20);
        if (static_cast<std::size_t>(region.page) < dsi_texpack_pages_.size()) {
            const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(region.page)];
            if (tp_page.valid && (tp_page.scaled_w != tp_page.orig_w || tp_page.scaled_h != tp_page.orig_h)) {
                const int rx0 = static_cast<int>(
                    (static_cast<std::uint64_t>(region.x) * tp_page.scaled_w) / tp_page.orig_w);
                const int ry0 = static_cast<int>(
                    (static_cast<std::uint64_t>(region.y) * tp_page.scaled_h) / tp_page.orig_h);
                const int rx1 = static_cast<int>(
                    (static_cast<std::uint64_t>(region.x + region.w) * tp_page.scaled_w + tp_page.orig_w - 1) /
                    tp_page.orig_w);
                const int ry1 = static_cast<int>(
                    (static_cast<std::uint64_t>(region.y + region.h) * tp_page.scaled_h + tp_page.orig_h - 1) /
                    tp_page.orig_h);
                region.x = std::clamp(rx0, 0, static_cast<int>(tp_page.scaled_w));
                region.y = std::clamp(ry0, 0, static_cast<int>(tp_page.scaled_h));
                region.w = std::max(region.w > 0 ? 1 : 0,
                                    std::clamp(rx1, 0, static_cast<int>(tp_page.scaled_w)) - region.x);
                region.h = std::max(region.h > 0 ? 1 : 0,
                                    std::clamp(ry1, 0, static_cast<int>(tp_page.scaled_h)) - region.y);
            }
        }
        regions_.push_back({static_cast<std::uint32_t>(p), region});
    }
    std::sort(regions_.begin(), regions_.end(),
              [](const RegionEntry &left, const RegionEntry &right) { return left.pointer < right.pointer; });
    for (std::size_t i = 1; i < regions_.size(); ++i)
        if (regions_[i - 1].pointer == regions_[i].pointer)
            throw Error(ErrorKind::malformed, "duplicate texture page pointer", regions_[i].pointer);
    const auto sprite_records = list(sp->data_offset, *sp);
    std::size_t total_sprite_frames = 0;
    for (const auto p : sprite_records) {
        const auto [list_at, count] = sprite_frames(p);
        (void)list_at;
        if (count > 10000 || count > std::numeric_limits<std::size_t>::max() - total_sprite_frames)
            throw Error(ErrorKind::unsupported, "sprite frame count exceeds limit", p + 56);
        total_sprite_frames += count;
    }
    sprite_frame_regions_.reserve(total_sprite_frames + max_dynamic_sprites_);
    std::vector<std::pair<std::size_t, std::size_t>> sprite_frame_ranges;
    sprite_frame_ranges.reserve(sprite_records.size());
    sprites_.reserve(sprite_records.size() + max_dynamic_sprites_);
    for (auto p : sprite_records) {
        const auto [list_at, count] = sprite_frames(p);
        const auto r = rec(p, *sp, 60);
        Sprite sprite;
        sprite.name = package.string_pointer(r.u32(0));
        sprite.width = r.i32(4);
        sprite.height = r.i32(8);
        sprite.ox = r.i32(48);
        sprite.oy = r.i32(52);
        sprite.left = r.i32(12);
        sprite.right = r.i32(16);
        sprite.bottom = r.i32(20);
        sprite.top = r.i32(24);
        sprite.bbox_mode = r.i32(40);
        sprite.auto_left = sprite.left;
        sprite.auto_right = sprite.right;
        sprite.auto_top = sprite.top;
        sprite.auto_bottom = sprite.bottom;
        if (count > 10000)
            throw Error(ErrorKind::unsupported, "sprite frame count exceeds limit", p + 56);
        const auto frames_at = list_at + 4;
        const auto frames = rec(frames_at, *sp, count * 4);
        for (std::size_t i = 0; i < count; ++i) {
            const auto region = frames.u32(i * 4);
            const auto index = region ? find_region_index(region) : std::numeric_limits<std::uint32_t>::max();
            if (region && index == std::numeric_limits<std::uint32_t>::max())
                throw Error(ErrorKind::malformed, "sprite TPAG reference invalid", frames_at + i * 4);
            sprite_frame_regions_.push_back(index);
        }
        sprite_frame_ranges.emplace_back(sprite_frame_regions_.size() - count, count);
        sprite.precise = r.u32(44) != 0;
        const auto mask_at = frames_at + count * 4;
        const auto mask_count = rec(mask_at, *sp, 4).u32(0);
        if (sprite.width < 0 || sprite.height < 0 || mask_count > 10000)
            throw Error(ErrorKind::malformed, "invalid sprite collision mask dimensions", mask_at);
        const auto mask_size =
            ((static_cast<std::size_t>(sprite.width) + 7) / 8) * static_cast<std::size_t>(sprite.height);
        if (mask_size > 64ULL * 1024 * 1024 || (mask_size && mask_count > sp->size / mask_size))
            throw Error(ErrorKind::malformed, "sprite collision mask size exceeds chunk", mask_at);
        const auto masks = rec(mask_at + 4, *sp, mask_size * mask_count);
        sprite.mask_count = mask_count;
#if REGML_DSI
        (void)mask_data_;
        sprite.mask_source = masks.origin();
#else
        sprite.mask_offset = mask_data_.size();
        const auto mask_bytes = masks.bytes();
        mask_data_.insert(mask_data_.end(), mask_bytes.begin(), mask_bytes.end());
#endif
        sprites_.push_back(std::move(sprite));
    }
    for (std::size_t i = 0; i < sprites_.size(); ++i) {
        const auto [offset, count] = sprite_frame_ranges[i];
        sprites_[i].frames = std::span<const std::uint32_t>(sprite_frame_regions_).subspan(offset, count);
    }
    if (const auto *bg = package.find_chunk("BGND"))
        for (auto p : list(bg->data_offset, *bg)) {
            const auto r = rec(p, *bg, 20);
            const auto ptr = r.u32(16);
            if (ptr && !find_region(ptr))
                throw Error(ErrorKind::malformed, "background TPAG reference invalid", p + 16);
            backgrounds_.push_back(ptr);
            Tileset tileset;
            if (package.general_info() && package.general_info()->reported_version[0] >= 2 &&
                p <= bg->data_offset + bg->size && bg->data_offset + bg->size - p >= 64) {
                const auto metadata = rec(p, *bg, 64);
                tileset.width = static_cast<int>(metadata.u32(24));
                tileset.height = static_cast<int>(metadata.u32(28));
                tileset.border_x = static_cast<int>(metadata.u32(32));
                tileset.border_y = static_cast<int>(metadata.u32(36));
                tileset.columns = static_cast<int>(metadata.u32(40));
                tileset.frames_per_tile = static_cast<int>(metadata.u32(44));
                tileset.count = static_cast<int>(metadata.u32(48));
                tileset.frame_length_us = metadata.u64(56);
                if (tileset.width <= 0 || tileset.height <= 0 || tileset.width > 8192 ||
                    tileset.height > 8192 || tileset.border_x < 0 || tileset.border_x > 256 ||
                    tileset.border_y < 0 || tileset.border_y > 256 || tileset.columns <= 0 ||
                    tileset.columns > 8192 || tileset.frames_per_tile < 1 || tileset.frames_per_tile > 1024 ||
                    tileset.count < 0 || tileset.count > 1'000'000 ||
                    static_cast<std::uint64_t>(tileset.count) * tileset.frames_per_tile > 4'000'000 ||
                    static_cast<std::uint64_t>(tileset.count) * tileset.frames_per_tile * 4 >
                        bg->data_offset + bg->size - p - 64)
                    tileset = {};
                else {
                    const auto ids = rec(p, *bg,
                                         64 + static_cast<std::size_t>(tileset.count) *
                                                  static_cast<std::size_t>(tileset.frames_per_tile) * 4);
                    tileset.tile_ids.reserve(static_cast<std::size_t>(tileset.count) *
                                             tileset.frames_per_tile);
                    for (std::size_t i = 0;
                         i < static_cast<std::size_t>(tileset.count) * tileset.frames_per_tile; ++i)
                        tileset.tile_ids.push_back(ids.u32(64 + i * 4));
                }
            }
            tilesets_.push_back(tileset);
        }
    auto font_glyphs = [&](std::size_t p) {
        std::size_t best_offset = bytecode17 ? 44 : 40;
        std::size_t best_count = 0;
        const auto try_offset = [&](std::size_t offset) {
            const auto at = p + offset;
            if (at < fo->data_offset || at > fo->data_offset + fo->size ||
                fo->data_offset + fo->size - at < 4)
                return;
            const auto count = static_cast<std::size_t>(rec(at, *fo, 4).u32(0));
            if (count > 65536 || count > (fo->data_offset + fo->size - at - 4) / 4)
                return;
            const auto pointers = rec(at + 4, *fo, count * 4);
            for (std::size_t i = 0; i < count; ++i) {
                const auto glyph = pointers.u32(i * 4);
                if (!glyph || glyph < fo->data_offset || glyph > fo->data_offset + fo->size ||
                    fo->data_offset + fo->size - glyph < 16)
                    return;
            }
            if (count > best_count) {
                best_count = count;
                best_offset = offset;
            }
        };
        if (bytecode17) {
            for (const std::size_t offset : {44U, 48U, 52U, 56U})
                try_offset(offset);
        } else
            try_offset(40);
        return list(p + best_offset, *fo);
    };
    for (auto p : list(fo->data_offset, *fo)) {
        const auto r = rec(p, *fo, 44);
        Font font;
        const auto encoded_size = r.u32(8);
        const auto em_size = (encoded_size & 0x80000000U) != 0 ? -regml::bit_cast<float>(encoded_size)
                                                               : static_cast<float>(encoded_size);
        if (!std::isfinite(em_size) || em_size < 0 || em_size > 8192)
            throw Error(ErrorKind::malformed, "invalid font size", p + 8);
        font.size = static_cast<int>(em_size);
        font.region = r.u32(28);
        if (!find_region(font.region))
            throw Error(ErrorKind::malformed, "font TPAG reference invalid", p + 28);
        {
            const auto atlas_tp = rec(font.region, *tp, 4);
            font.orig_atlas_x = atlas_tp.u16(0);
            font.orig_atlas_y = atlas_tp.u16(2);
            font.has_orig_atlas = true;
        }
        for (auto q : font_glyphs(p)) {
            const auto g = rec(q, *fo, 16);
            const auto character = g.u16(0);
            if (character < font.glyphs.size()) {
                font.glyphs[character] = {g.u16(2), g.u16(4), g.u16(6), g.u16(8), g.i16(10), g.i16(12)};
                font.has_glyph[character] = true;
            }
        }
        fonts_.push_back(std::move(font));
#if REGML_DSI
        dsi_fast_font_invalidate_hook();
#endif
    }
    background_regions_.reserve(backgrounds_.size());
    for (const auto pointer : backgrounds_)
        background_regions_.push_back(pointer ? find_region(pointer) : nullptr);
    for (auto &font : fonts_)
        font.atlas = find_region(font.region);
}
int GameAssets::add_sprite_font(int sprite_id,
                                std::string_view string_map,
                                bool proportional,
                                int separation) {
    if (!sprite_exists(sprite_id))
        throw Error(ErrorKind::vm, "font_add_sprite_ext received an invalid sprite");
    if (fonts_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw Error(ErrorKind::vm, "font limit reached");
    const auto &source = sprite(sprite_id);
    Font font;
    font.size = std::max(source.height, 1);
    font.page_per_glyph = true;
    std::size_t frame_index = 0;
    std::size_t str_pos = 0;
    while (str_pos < string_map.size() && frame_index < source.frames.size()) {
        std::uint32_t codepoint = 0;
        const auto b0 = static_cast<unsigned char>(string_map[str_pos]);
        std::size_t char_len = 1;
        if (b0 < 0x80) {
            codepoint = b0;
            char_len = 1;
        } else if ((b0 & 0xe0) == 0xc0 && str_pos + 1 < string_map.size()) {
            codepoint = ((b0 & 0x1f) << 6) | (static_cast<unsigned char>(string_map[str_pos + 1]) & 0x3f);
            char_len = 2;
        } else if ((b0 & 0xf0) == 0xe0 && str_pos + 2 < string_map.size()) {
            codepoint = ((b0 & 0x0f) << 12) |
                        ((static_cast<unsigned char>(string_map[str_pos + 1]) & 0x3f) << 6) |
                        (static_cast<unsigned char>(string_map[str_pos + 2]) & 0x3f);
            char_len = 3;
        } else if ((b0 & 0xf8) == 0xf0 && str_pos + 3 < string_map.size()) {
            codepoint = ((b0 & 0x07) << 18) |
                        ((static_cast<unsigned char>(string_map[str_pos + 1]) & 0x3f) << 12) |
                        ((static_cast<unsigned char>(string_map[str_pos + 2]) & 0x3f) << 6) |
                        (static_cast<unsigned char>(string_map[str_pos + 3]) & 0x3f);
            char_len = 4;
        } else {
            codepoint = b0;
            char_len = 1;
        }
        str_pos += char_len;

        const auto region_index = source.frames[frame_index++];
        if (region_index >= regions_.size())
            continue;
        const auto &region = regions_[region_index].region;
        if (region.x < 0 || region.y < 0 || region.w < 0 || region.h < 0 || region.x > 65535 ||
            region.y > 65535 || region.w > 65535 || region.h > 65535 || region.page < 0 ||
            region.page > 65535)
            throw Error(ErrorKind::unsupported, "sprite font glyph exceeds supported bounds");
        const int advance = (proportional ? region.w : source.width) + separation;
        if (advance < std::numeric_limits<std::int16_t>::min() ||
            advance > std::numeric_limits<std::int16_t>::max())
            throw Error(ErrorKind::unsupported, "sprite font advance exceeds supported bounds");
        if (codepoint < 256) {
            const auto character = static_cast<unsigned char>(codepoint);
            font.glyphs[character] = {
                static_cast<std::uint16_t>(region.x),   static_cast<std::uint16_t>(region.y),
                static_cast<std::uint16_t>(region.w),   static_cast<std::uint16_t>(region.h),
                static_cast<std::int16_t>(advance),     0,
                static_cast<std::uint16_t>(region.page)};
            font.has_glyph[character] = true;
        } else if (codepoint == 0x2026) {
            // Windows-1252 ellipsis mapping (0x85)
            font.glyphs[0x85] = {
                static_cast<std::uint16_t>(region.x),   static_cast<std::uint16_t>(region.y),
                static_cast<std::uint16_t>(region.w),   static_cast<std::uint16_t>(region.h),
                static_cast<std::int16_t>(advance),     0,
                static_cast<std::uint16_t>(region.page)};
            font.has_glyph[0x85] = true;
        }
    }
    auto atlas = std::make_unique<Region>();
    font.atlas = atlas.get();
    dynamic_font_atlases_.push_back(std::move(atlas));
    fonts_.push_back(std::move(font));
#if REGML_DSI
    dsi_fast_font_invalidate_hook();
#endif
    return static_cast<int>(fonts_.size() - 1);
}
std::uint32_t GameAssets::find_region_index(std::size_t pointer) const noexcept {
    if (pointer > std::numeric_limits<std::uint32_t>::max())
        return std::numeric_limits<std::uint32_t>::max();
    const auto key = static_cast<std::uint32_t>(pointer);
    const auto found =
        std::lower_bound(regions_.begin(), regions_.end(), key,
                         [](const RegionEntry &entry, std::uint32_t value) { return entry.pointer < value; });
    if (found == regions_.end() || found->pointer != key ||
        static_cast<std::size_t>(found - regions_.begin()) >= std::numeric_limits<std::uint32_t>::max())
        return std::numeric_limits<std::uint32_t>::max();
    return static_cast<std::uint32_t>(found - regions_.begin());
}
const GameAssets::Region *GameAssets::find_region(std::size_t pointer) const noexcept {
    const auto index = find_region_index(pointer);
    return index == std::numeric_limits<std::uint32_t>::max() ? nullptr : &regions_[index].region;
}
std::uint64_t GameAssets::image_cache_key(const Region &region) const noexcept {
    if (region.cached_key != 0 && region.cached_key_gen == cache_generation_)
        return region.cached_key;
    std::uint64_t key = 1469598103934665603ULL;
    key = (key ^ cache_generation_) * 1099511628211ULL;
    for (const int value : {region.page, region.x, region.y, region.w, region.h})
        key = (key ^ static_cast<unsigned>(value)) * 1099511628211ULL;
    key = key ? key : 1;
    region.cached_key = key;
    region.cached_key_gen = cache_generation_;
    return key;
}
GameAssets::GameAssets(const Package &package, const GmrtProject &project)
    : package_(package), cache_generation_(++next_asset_cache_generation) {
    const auto &resources = project.sprites();
    std::size_t frame_count = 0;
    for (const auto &resource : resources)
        frame_count += resource.frames.size();
    sprites_.reserve(resources.size() + max_dynamic_sprites_);
    pages_.reserve(frame_count + max_dynamic_sprites_);
    regions_.reserve(frame_count + max_dynamic_sprites_);
    sprite_frame_regions_.reserve(frame_count + max_dynamic_sprites_);
    sprites_.resize(resources.size());
    std::vector<std::pair<std::size_t, std::size_t>> ranges(resources.size());
    for (std::size_t id = 0; id < resources.size(); ++id) {
        const auto &source = resources[id];
        auto &sprite = sprites_[id];
        if (source.id < 0)
            continue;
        sprite.name = source.name;
        sprite.width = source.width;
        sprite.height = source.height;
        sprite.ox = source.origin_x;
        sprite.oy = source.origin_y;
        sprite.left = source.left;
        sprite.right = source.right;
        sprite.top = source.top;
        sprite.bottom = source.bottom;
        ranges[id].first = sprite_frame_regions_.size();
        for (const auto &image_path : source.frames) {
            Page page;
            page.external_file =
                image_path.is_absolute() ? image_path : project.index_path().parent_path() / image_path;
            const auto page_id = static_cast<int>(pages_.size());
            pages_.push_back(std::move(page));
            Region region;
            region.w = source.width;
            region.h = source.height;
            region.tw = source.width;
            region.th = source.height;
            region.page = page_id;
            const auto region_id = static_cast<std::uint32_t>(regions_.size());
            regions_.push_back({0, region});
            sprite_frame_regions_.push_back(region_id);
        }
        ranges[id].second = sprite_frame_regions_.size() - ranges[id].first;
    }
    for (std::size_t id = 0; id < sprites_.size(); ++id)
        sprites_[id].frames = std::span<const std::uint32_t>(sprite_frame_regions_)
                                  .subspan(ranges[id].first, ranges[id].second);
}

const GameAssets::Sprite &GameAssets::sprite(int id) const {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id))
        throw Error(ErrorKind::vm, "sprite ID out of range");
    return sprites_[static_cast<std::size_t>(id)];
}
std::optional<GameAssets::SpriteFrameInfo> GameAssets::sprite_frame_info(int id, std::size_t frame) const {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id))
        return std::nullopt;
    const auto &source = sprites_[static_cast<std::size_t>(id)];
    if (frame >= source.frames.size())
        return std::nullopt;
    const auto region_index = source.frames[frame];
    if (region_index >= regions_.size())
        return SpriteFrameInfo{0, 0, 0, 0, -1, source.width, source.height};
    const auto &region = regions_[region_index].region;
    return SpriteFrameInfo{region.x,      region.y, region.tw, region.th, region.page, source.width,
                           source.height, region.w, region.h,  region.tx, region.ty};
}
std::array<double, 8> GameAssets::sprite_uvs(int id, double frame) {
    const auto &source = sprite(id);
    if (source.frames.empty() || !std::isfinite(frame))
        return {};
    auto frame_index =
        static_cast<long long>(std::fmod(std::floor(frame), static_cast<double>(source.frames.size())));
    if (frame_index < 0)
        frame_index += static_cast<long long>(source.frames.size());
    const auto region_index = source.frames[static_cast<std::size_t>(frame_index)];
    if (region_index >= regions_.size())
        return {};
    const auto &region = regions_[region_index].region;
    if (region.page < 0 || static_cast<std::size_t>(region.page) >= pages_.size())
        return {};
    int page_w = 0, page_h = 0;
    if (!page_dimensions(region.page, page_w, page_h))
        return {};
    return {static_cast<double>(region.x) / page_w,
            static_cast<double>(region.y) / page_h,
            static_cast<double>(region.x + region.w) / page_w,
            static_cast<double>(region.y + region.h) / page_h,
            static_cast<double>(region.tx),
            static_cast<double>(region.ty),
            source.width > 0 ? static_cast<double>(region.tw) / source.width : 0,
            source.height > 0 ? static_cast<double>(region.th) / source.height : 0};
}
void GameAssets::texture_texel_size(int id, double frame, double &width, double &height) {
    width = height = 0.0;
    const auto &source = sprite(id);
    if (source.frames.empty() || !std::isfinite(frame))
        return;
    auto frame_index =
        static_cast<long long>(std::fmod(std::floor(frame), static_cast<double>(source.frames.size())));
    if (frame_index < 0)
        frame_index += static_cast<long long>(source.frames.size());
    const auto region_index = source.frames[static_cast<std::size_t>(frame_index)];
    if (region_index >= regions_.size())
        return;
    const int page_id = regions_[region_index].region.page;
    if (page_id < 0 || static_cast<std::size_t>(page_id) >= pages_.size())
        return;
    int page_w = 0, page_h = 0;
    (void)page_dimensions(page_id, page_w, page_h);
    width = page_w > 0 ? 1.0 / page_w : 0.0;
    height = page_h > 0 ? 1.0 / page_h : 0.0;
}
int GameAssets::duplicate_sprite(int id) {
    if (!sprite_exists(id) || dynamic_sprite_count_ >= max_dynamic_sprites_ ||
        sprites_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return -1;
    auto copy = sprite(id);
    copy.dynamic = true;
    sprites_.push_back(copy);
    ++dynamic_sprite_count_;
    return static_cast<int>(sprites_.size() - 1);
}
bool GameAssets::delete_sprite(int id) {
    id = unpack_sprite_reference(id);
    if (id < 0 || static_cast<std::size_t>(id) >= sprites_.size())
        return false;
    auto &target = sprites_[static_cast<std::size_t>(id)];
    if (!target.dynamic || !target.valid)
        return false;
    target.valid = false;
    return true;
}
bool GameAssets::set_sprite_offset(int id, int x, int y) {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id))
        return false;
    auto &target = sprites_[static_cast<std::size_t>(id)];
    target.ox = x;
    target.oy = y;
    return true;
}
bool GameAssets::set_sprite_bbox(int id, int left, int top, int right, int bottom) {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id))
        return false;
    auto &target = sprites_[static_cast<std::size_t>(id)];
    target.left = left;
    target.top = top;
    target.right = right;
    target.bottom = bottom;
    target.bbox_mode = 2;
    return true;
}
bool GameAssets::set_sprite_bbox_mode(int id, int mode) {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id) || mode < 0 || mode > 2)
        return false;
    auto &target = sprites_[static_cast<std::size_t>(id)];
    target.bbox_mode = mode;
    if (mode == 0) {
        target.left = target.auto_left;
        target.right = target.auto_right;
        target.top = target.auto_top;
        target.bottom = target.auto_bottom;
    } else if (mode == 1) {
        target.left = 0;
        target.top = 0;
        target.right = std::max(0, target.width - 1);
        target.bottom = std::max(0, target.height - 1);
    }
    return true;
}
int GameAssets::sprite_bbox_mode(int id) const {
    return sprite(id).bbox_mode;
}
int GameAssets::create_sprite_from_surface(const Canvas &surface,
                                           int x,
                                           int y,
                                           int width,
                                           int height,
                                           bool remove_background,
                                           bool smooth,
                                           int origin_x,
                                           int origin_y) {
    if (width <= 0 || height <= 0 || dynamic_sprite_count_ >= max_dynamic_sprites_ ||
        sprites_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        regions_.size() >= std::numeric_limits<std::uint32_t>::max() ||
        pages_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        package_.size() > std::numeric_limits<std::uint32_t>::max() - max_dynamic_sprites_ - 1)
        return -1;
    const auto pixel_count = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
    const auto byte_count = pixel_count * sizeof(std::uint32_t);
    if (pixel_count > std::numeric_limits<std::size_t>::max() ||
        byte_count > max_dynamic_sprite_bytes_ - dynamic_sprite_bytes_)
        return -1;

    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(pixel_count));
    std::vector<std::uint32_t> scratch;
    std::span<const std::uint32_t> source = surface.pixels();
    if (surface.gpu_target()) {
        scratch.resize(static_cast<std::size_t>(surface.width()) * surface.height());
        if (surface.gpu_readback(scratch))
            source = scratch;
    }
    if (x == 0 && y == 0 && width == surface.width() && height == surface.height() &&
        source.size() == pixels.size()) {
        std::copy(source.begin(), source.end(), pixels.begin());
    } else {
        const auto copy_left = std::max<std::int64_t>(x, 0);
        const auto copy_right = std::min<std::int64_t>(static_cast<std::int64_t>(x) + width, surface.width());
        const auto copy_width = static_cast<std::size_t>(std::max<std::int64_t>(0, copy_right - copy_left));
        const auto destination_left = static_cast<std::size_t>(copy_left - x);
        if (copy_width && !source.empty()) {
            for (int row = 0; row < height; ++row) {
                const auto source_y = static_cast<std::int64_t>(y) + row;
                if (source_y < 0 || source_y >= surface.height())
                    continue;
                const auto source_offset = static_cast<std::size_t>(source_y) * surface.width() +
                                           static_cast<std::size_t>(copy_left);
                if (source_offset + copy_width > source.size())
                    continue;
                const auto destination_offset = static_cast<std::size_t>(row) * width + destination_left;
                std::copy_n(source.begin() + static_cast<std::ptrdiff_t>(source_offset), copy_width,
                            pixels.begin() + static_cast<std::ptrdiff_t>(destination_offset));
            }
        }
    }

    if (remove_background) {
        const auto background = pixels[static_cast<std::size_t>(height - 1) * width] & 0x00ffffffU;
        for (auto &pixel : pixels) {
            if ((pixel & 0x00ffffffU) == background)
                pixel &= 0x00ffffffU;
            else
                pixel |= 0xff000000U;
        }
        if (smooth) {
            auto smoothed = pixels;
            for (int row = 0; row < height; ++row)
                for (int column = 0; column < width; ++column) {
                    const auto index = static_cast<std::size_t>(row) * width + column;
                    if ((pixels[index] >> 24) == 0)
                        continue;
                    bool edge = false;
                    for (int dy = -1; dy <= 1 && !edge; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int nx = column + dx, ny = row + dy;
                            if (nx >= 0 && ny >= 0 && nx < width && ny < height &&
                                (pixels[static_cast<std::size_t>(ny) * width + nx] >> 24) == 0) {
                                edge = true;
                                break;
                            }
                        }
                    if (edge)
                        smoothed[index] = (smoothed[index] & 0x00ffffffU) | 0x80000000U;
                }
            pixels.swap(smoothed);
        }
    }

    int left = width, right = -1, top = height, bottom = -1;
    const bool fully_opaque =
        std::all_of(pixels.begin(), pixels.end(), [](std::uint32_t pixel) { return (pixel >> 24) == 255; });
    if (fully_opaque) {
        left = top = 0;
        right = width - 1;
        bottom = height - 1;
    } else {
        for (int row = 0; row < height; ++row)
            for (int column = 0; column < width; ++column)
                if ((pixels[static_cast<std::size_t>(row) * width + column] >> 24) != 0) {
                    left = std::min(left, column);
                    right = std::max(right, column);
                    top = std::min(top, row);
                    bottom = std::max(bottom, row);
                }
    }
    if (right < 0)
        left = right = top = bottom = 0;

    const int id = static_cast<int>(sprites_.size());
    const int page_id = static_cast<int>(pages_.size());
    const auto region_id = static_cast<std::uint32_t>(regions_.size());
    const auto pointer = static_cast<std::uint32_t>(package_.size() + dynamic_sprite_count_ + 1);

    Page page;
    page.width = width;
    page.height = height;
    page.last_used = ++page_cache_clock_;
    page.format = TextureFormat::qoi;
    page.pixels = std::move(pixels);
    page.generated = true;
    pages_.push_back(std::move(page));

    Region region;
    region.w = region.tw = width;
    region.h = region.th = height;
    region.page = page_id;
    region.alpha_mode = fully_opaque ? 2 : -1;
    regions_.push_back({pointer, region});
    const auto frame_start = sprite_frame_regions_.size();
    sprite_frame_regions_.push_back(region_id);

    Sprite sprite;
    sprite.width = width;
    sprite.height = height;
    sprite.ox = origin_x;
    sprite.oy = origin_y;
    sprite.left = left;
    sprite.right = right;
    sprite.top = top;
    sprite.bottom = bottom;
    sprite.auto_left = left;
    sprite.auto_right = right;
    sprite.auto_top = top;
    sprite.auto_bottom = bottom;
    sprite.dynamic = true;
    sprite.frames = std::span<const std::uint32_t>(sprite_frame_regions_).subspan(frame_start, 1);
    sprites_.push_back(std::move(sprite));
    ++dynamic_sprite_count_;
    dynamic_sprite_bytes_ += static_cast<std::size_t>(byte_count);
    return id;
}
int GameAssets::create_sprite_from_file(
    const std::filesystem::path &path, bool remove_background, bool smooth, int origin_x, int origin_y) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    struct Guard {
        png_image &image;
        ~Guard() { png_image_free(&image); }
    } guard{image};
    const auto filename = path.string();
    if (!png_image_begin_read_from_file(&image, filename.c_str()) || !image.width || !image.height ||
        image.width > 8192 || image.height > 8192 ||
        static_cast<std::uint64_t>(image.width) * image.height * sizeof(std::uint32_t) > 16ULL * 1024 * 1024)
        return -1;
    if constexpr (std::endian::native == std::endian::little)
        image.format = PNG_FORMAT_BGRA;
    else
        image.format = PNG_FORMAT_ARGB;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(image.width) * image.height);
    if (!png_image_finish_read(&image, nullptr, reinterpret_cast<unsigned char *>(pixels.data()), 0, nullptr))
        return -1;
    Canvas surface(static_cast<int>(image.width), static_cast<int>(image.height));
    std::copy(pixels.begin(), pixels.end(), surface.pixels().begin());
    return create_sprite_from_surface(surface, 0, 0, static_cast<int>(image.width),
                                      static_cast<int>(image.height), remove_background, smooth, origin_x,
                                      origin_y);
}
bool GameAssets::mask_pixel(int id, double frame, int x, int y) const {
    const auto &s = sprite(id);
    if (x < s.left || x > s.right || y < s.top || y > s.bottom || x < 0 || y < 0 || x >= s.width ||
        y >= s.height)
        return false;
    if (!s.precise || s.mask_count == 0)
        return true;
    const auto index = static_cast<std::size_t>(std::fmod(
        std::fmod(std::floor(frame), static_cast<double>(s.mask_count)) + static_cast<double>(s.mask_count),
        static_cast<double>(s.mask_count)));
    const auto stride = (static_cast<std::size_t>(s.width) + 7) / 8;
    const auto mask = mask_frame(id, index);
    const auto byte = mask[static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) / 8];
    return (byte & (0x80U >> (x & 7))) != 0;
}
std::span<const std::uint8_t> GameAssets::mask_frame(int id, std::size_t frame) const {
    id = unpack_sprite_reference(id);
    const auto &s = sprite(id);
    if (frame >= s.mask_count)
        throw Error(ErrorKind::vm, "sprite mask frame out of range");
    const auto mask_size = ((static_cast<std::size_t>(s.width) + 7) / 8) * static_cast<std::size_t>(s.height);
#if REGML_DSI
    if (static_cast<std::size_t>(id) >= mask_cache_.size())
        mask_cache_.resize(static_cast<std::size_t>(id) + 1);
    auto &cached = mask_cache_[static_cast<std::size_t>(id)];
    if (!cached)
        cached = std::make_unique<std::vector<std::uint8_t>>(
            package_.read_bytes(s.mask_source, mask_size * s.mask_count));
    return std::span<const std::uint8_t>(*cached).subspan(frame * mask_size, mask_size);
#else
    const auto offset = s.mask_offset + frame * mask_size;
    return std::span<const std::uint8_t>(mask_data_).subspan(offset, mask_size);
#endif
}
std::pair<int, int> GameAssets::background_size(int id) const {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return {0, 0};
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return {0, 0};
    const auto &r = *region;
    return {r.tw, r.th};
}
std::optional<GameAssets::TileSource> GameAssets::background_tile_source(
    int id, std::uint32_t tile, std::uint64_t elapsed_us, std::optional<std::size_t> animation_frame) const {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size() ||
        static_cast<std::size_t>(id) >= tilesets_.size())
        return std::nullopt;
    const auto &tileset = tilesets_[static_cast<std::size_t>(id)];
    if (tile >= static_cast<std::uint32_t>(tileset.count) || tileset.width <= 0 || tileset.height <= 0 ||
        tileset.columns <= 0 || tileset.frames_per_tile <= 0)
        return std::nullopt;
    const auto frame = animation_frame ? *animation_frame % static_cast<std::size_t>(tileset.frames_per_tile)
                       : tileset.frame_length_us
                           ? static_cast<std::size_t>((elapsed_us / tileset.frame_length_us) %
                                                      static_cast<std::uint64_t>(tileset.frames_per_tile))
                           : 0;
    const auto tile_id_at = static_cast<std::size_t>(tile) * tileset.frames_per_tile + frame;
    if (tile_id_at >= tileset.tile_ids.size())
        return std::nullopt;
    tile = tileset.tile_ids[tile_id_at];
    if (tile >= static_cast<std::uint32_t>(tileset.count))
        return std::nullopt;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return std::nullopt;
    const auto stride_x = tileset.width + 2 * tileset.border_x;
    const auto stride_y = tileset.height + 2 * tileset.border_y;
    const auto x =
        static_cast<int>(tile % static_cast<std::uint32_t>(tileset.columns)) * stride_x + tileset.border_x;
    const auto y =
        static_cast<int>(tile / static_cast<std::uint32_t>(tileset.columns)) * stride_y + tileset.border_y;
    if (x < 0 || y < 0 || x > region->tw - tileset.width || y > region->th - tileset.height)
        return std::nullopt;
    return TileSource{x, y, tileset.width, tileset.height};
}
bool GameAssets::page_dimensions(int id, int &width, int &height) {
    auto &page = pages_.at(static_cast<std::size_t>(id));
    if (page.width > 0 && page.height > 0) {
        width = page.width;
        height = page.height;
        return true;
    }
    if (id >= 0 && static_cast<std::size_t>(id) < dsi_texpack_pages_.size() &&
        dsi_texpack_pages_[static_cast<std::size_t>(id)].valid) {
        const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(id)];
        page.width = width = static_cast<int>(tp_page.scaled_w);
        page.height = height = static_cast<int>(tp_page.scaled_h);
        return true;
    }
    if (page.format == TextureFormat::png && page.external_file.empty()) {
        if (const auto *txtr = package_.find_chunk("TXTR")) {
            const auto chunk_end = txtr->data_offset + txtr->size;
            if (page.png <= chunk_end && chunk_end - page.png >= 24) {
                const auto ihdr = package_.read_bytes(page.png, 24);
                if (ihdr[0] == 0x89 && ihdr[1] == 'P' && ihdr[2] == 'N' && ihdr[3] == 'G' &&
                    ihdr[4] == 0x0d && ihdr[5] == 0x0a && ihdr[6] == 0x1a && ihdr[7] == 0x0a &&
                    ihdr[12] == 'I' && ihdr[13] == 'H' && ihdr[14] == 'D' && ihdr[15] == 'R') {
                    const auto be32 = [](const std::uint8_t *p) noexcept -> std::size_t {
                        return (static_cast<std::size_t>(p[0]) << 24) |
                               (static_cast<std::size_t>(p[1]) << 16) |
                               (static_cast<std::size_t>(p[2]) << 8) |
                               static_cast<std::size_t>(p[3]);
                    };
                    const auto pw = be32(ihdr.data() + 16);
                    const auto ph = be32(ihdr.data() + 20);
                    if (pw > 0 && ph > 0 && pw <= 8192 && ph <= 8192) {
                        page.width = width = static_cast<int>(pw);
                        page.height = height = static_cast<int>(ph);
                        return true;
                    }
                }
            }
        }
    }
    if (page.format == TextureFormat::qoi && page.external_file.empty()) {
        if (const auto *txtr = package_.find_chunk("TXTR")) {
            const auto chunk_end = txtr->data_offset + txtr->size;
            if (page.png <= chunk_end && chunk_end - page.png >= 12) {
                const auto hdr = package_.read_bytes(page.png, 12);
                if (std::memcmp(hdr.data(), "fioq", 4) == 0) {
                    const auto pw = read_le16(hdr.data() + 4);
                    const auto ph = read_le16(hdr.data() + 6);
                    if (pw > 0 && ph > 0 && pw <= 8192 && ph <= 8192) {
                        page.width = width = static_cast<int>(pw);
                        page.height = height = static_cast<int>(ph);
                        return true;
                    }
                }
            }
        }
    }
    const auto &loaded = load_page(id);
    width = loaded.width;
    height = loaded.height;
    return width > 0 && height > 0;
}
#if REGML_WII
bool GameAssets::ensure_wii_gpu_page(int page_id, std::uint64_t page_key, int &page_w, int &page_h) {
    if (wii_gpu_has_cached_image(page_key) && page_dimensions(page_id, page_w, page_h))
        return true;
    if (page_dimensions(page_id, page_w, page_h) &&
        (page_w > 1024 || page_h > 1024 ||
         static_cast<std::size_t>(page_w) * static_cast<std::size_t>(page_h) * sizeof(std::uint32_t) >
             page_cache_limit_)) {
        return false;
    }
    const auto &page = load_page(page_id);
    page_w = page.width;
    page_h = page.height;
    if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
        wii_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
        release_page_pixels(page_id, page);
        return wii_gpu_has_cached_image(page_key);
    }
    return false;
}
#elif REGML_DSI
bool GameAssets::ensure_dsi_gpu_page(int page_id, std::uint64_t page_key, int &page_w, int &page_h) {
    if (dsi_gpu_has_cached_image(page_key) && page_dimensions(page_id, page_w, page_h))
        return true;
    if (page_dimensions(page_id, page_w, page_h) &&
        (page_w > 1024 || page_h > 1024 ||
         static_cast<std::size_t>(page_w) * static_cast<std::size_t>(page_h) * sizeof(std::uint32_t) >
             page_cache_limit_)) {
        return false;
    }
    const auto &page = load_page(page_id);
    page_w = page.width;
    page_h = page.height;
    if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
        dsi_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
        evict_cpu_caches();
        return dsi_gpu_has_cached_image(page_key);
    }
    return false;
}
namespace {
std::vector<std::uint16_t> s_dsi_tp_row_buf;
std::vector<std::uint32_t> s_dsi_tp_accum;
std::vector<std::uint16_t> s_dsi_tp_col_map;
std::vector<std::uint16_t> s_dsi_tp_chunk_buf;
std::vector<std::uint16_t> s_dsi_tp_row_buf2;
std::vector<std::uint8_t> s_dsi_tp_row_bytes;

void release_dsi_texpack_scratch() noexcept {
    std::vector<std::uint16_t>().swap(s_dsi_tp_row_buf);
    std::vector<std::uint32_t>().swap(s_dsi_tp_accum);
    std::vector<std::uint16_t>().swap(s_dsi_tp_col_map);
    std::vector<std::uint16_t>().swap(s_dsi_tp_chunk_buf);
    std::vector<std::uint16_t>().swap(s_dsi_tp_row_buf2);
    std::vector<std::uint8_t>().swap(s_dsi_tp_row_bytes);
}
} // namespace
void dsi_gpu_evict_scratch() noexcept;
bool GameAssets::read_dsi_texpack_region_rgb5a1(int page_id,
                                                  int rx,
                                                  int ry,
                                                  int rw,
                                                  int rh,
                                                  std::vector<std::uint16_t> &out,
                                                  int *out_w,
                                                  int *out_h,
                                                  int target_w,
                                                  int target_h) {
    if (dsi_texpack_path_.empty() || page_id < 0 ||
        static_cast<std::size_t>(page_id) >= dsi_texpack_pages_.size() || rw <= 0 || rh <= 0) {
        return false;
    }
    const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(page_id)];
    if (!tp_page.valid || rx < 0 || ry < 0 ||
        static_cast<std::uint32_t>(rx + rw) > tp_page.scaled_w ||
        static_cast<std::uint32_t>(ry + rh) > tp_page.scaled_h) {
        return false;
    }
    static std::filesystem::path s_cached_texpack_path;
    static std::FILE *s_texpack_file = nullptr;
    if (!s_texpack_file || s_cached_texpack_path != dsi_texpack_path_) {
        if (s_texpack_file) {
            std::fclose(s_texpack_file);
            s_texpack_file = nullptr;
        }
        s_texpack_file = std::fopen(dsi_texpack_path_.string().c_str(), "rb");
        if (s_texpack_file)
            std::setvbuf(s_texpack_file, nullptr, _IONBF, 0);
        s_cached_texpack_path = dsi_texpack_path_;
    }
    if (!s_texpack_file)
        return false;
    try {
        if (target_w > 0 || target_h > 0) {
            if (target_w <= 0 || target_h <= 0 || target_w > rw || target_h > rh) {
                return false;
            }
            if (target_w != rw || target_h != rh) {
                std::uint64_t base = 0;
                int rect_x = 0, rect_y = 0, rect_w = 0;
                if (!dsi_texpack_rects_.empty()) {
                    const auto key = std::make_tuple(static_cast<std::uint32_t>(page_id),
                                                     static_cast<std::uint16_t>(rx),
                                                     static_cast<std::uint16_t>(ry),
                                                     static_cast<std::uint16_t>(rw),
                                                     static_cast<std::uint16_t>(rh));
                    auto it = std::lower_bound(dsi_texpack_rects_.begin(), dsi_texpack_rects_.end(), key,
                                               [](const DsiTexpackRect &a, const auto &k) {
                                                   return std::tie(a.page, a.rx, a.ry, a.rw, a.rh) < k;
                                               });
                    if (it != dsi_texpack_rects_.end() &&
                        std::tie(it->page, it->rx, it->ry, it->rw, it->rh) == key) {
                        base = it->data_offset;
                        rect_x = rx;
                        rect_y = ry;
                        rect_w = rw;
                    } else {
                        bool found = false;
                        auto page_it =
                            std::lower_bound(dsi_texpack_rects_.begin(), dsi_texpack_rects_.end(),
                                             static_cast<std::uint32_t>(page_id),
                                             [](const DsiTexpackRect &a, std::uint32_t pg) { return a.page < pg; });
                        for (; page_it != dsi_texpack_rects_.end() &&
                               page_it->page == static_cast<std::uint32_t>(page_id);
                             ++page_it) {
                            if (rx >= page_it->rx && ry >= page_it->ry &&
                                rx + rw <= static_cast<int>(page_it->rx) + page_it->rw &&
                                ry + rh <= static_cast<int>(page_it->ry) + page_it->rh) {
                                base = page_it->data_offset;
                                rect_x = page_it->rx;
                                rect_y = page_it->ry;
                                rect_w = page_it->rw;
                                found = true;
                                break;
                            }
                        }
                        if (!found) {
                            return false;
                        }
                    }
                } else if (tp_page.data_bytes != 0) {
                    base = tp_page.data_offset;
                    rect_x = 0;
                    rect_y = 0;
                    rect_w = static_cast<int>(tp_page.scaled_w);
                } else {
                    return false;
                }
                s_dsi_tp_row_buf.resize(static_cast<std::size_t>(rw));
                const std::uint32_t tw = static_cast<std::uint32_t>(target_w);
                s_dsi_tp_accum.assign(static_cast<std::size_t>(tw) * 5u, 0u);
                s_dsi_tp_col_map.resize(static_cast<std::size_t>(rw));
                for (int sx = 0; sx < rw; ++sx) {
                    s_dsi_tp_col_map[static_cast<std::size_t>(sx)] =
                        static_cast<std::uint16_t>(sx * target_w / rw);
                }
                out.assign(static_cast<std::size_t>(target_w) * static_cast<std::size_t>(target_h), 0u);
                auto flush_row = [&](int dy) {
                    std::uint16_t *dst =
                        out.data() + static_cast<std::size_t>(dy) * static_cast<std::size_t>(target_w);
                    for (int dx = 0; dx < target_w; ++dx) {
                        const std::size_t ux = static_cast<std::size_t>(dx);
                        const std::uint32_t cnt = s_dsi_tp_accum[3u * tw + ux];
                        const std::uint32_t tot = s_dsi_tp_accum[4u * tw + ux];
                        std::uint16_t p = 0;
                        if (cnt > 0u && cnt * 4u >= tot) {
                            const std::uint32_t r = (s_dsi_tp_accum[ux] + cnt / 2u) / cnt;
                            const std::uint32_t g = (s_dsi_tp_accum[tw + ux] + cnt / 2u) / cnt;
                            const std::uint32_t b = (s_dsi_tp_accum[2u * tw + ux] + cnt / 2u) / cnt;
                            p = static_cast<std::uint16_t>((r & 31u) | ((g & 31u) << 5) |
                                                           ((b & 31u) << 10) | 0x8000u);
                        }
                        dst[dx] = p;
                    }
                    std::fill(s_dsi_tp_accum.begin(), s_dsi_tp_accum.end(), 0u);
                };
                const std::uint64_t src_col_off = static_cast<std::uint64_t>(rx - rect_x) * 2ULL;
                const std::uint64_t row_stride = static_cast<std::uint64_t>(rect_w) * 2ULL;
                const bool exact_2x = (rw == target_w * 2) && (rh == target_h * 2);
                const bool contiguous_rows = (rect_w == rw);
                if (exact_2x && contiguous_rows) {
                    constexpr int kChunkPairRows = 16; // 32 src rows at a time
                    const int chunk_src_rows = std::min(rh, kChunkPairRows * 2);
                    s_dsi_tp_chunk_buf.resize(static_cast<std::size_t>(chunk_src_rows) * static_cast<std::size_t>(rw));
                    const std::uint64_t start_off =
                        base + static_cast<std::uint64_t>(ry - rect_y) * row_stride + src_col_off;
                    if (std::fseek(s_texpack_file, static_cast<long>(start_off), SEEK_SET) != 0) {
                        out.clear();
                        return false;
                    }
                    int dy = 0;
                    while (dy < target_h) {
                        const int pairs = std::min(kChunkPairRows, target_h - dy);
                        const std::size_t read_elems =
                            static_cast<std::size_t>(pairs * 2) * static_cast<std::size_t>(rw);
                        if (std::fread(s_dsi_tp_chunk_buf.data(), 2U, read_elems, s_texpack_file) != read_elems) {
                            out.clear();
                            return false;
                        }
                        for (int py = 0; py < pairs; ++py) {
                            const std::uint16_t *r0 = s_dsi_tp_chunk_buf.data() +
                                                      static_cast<std::size_t>(py * 2) * static_cast<std::size_t>(rw);
                            const std::uint16_t *r1 = r0 + static_cast<std::size_t>(rw);
                            std::uint16_t *dst =
                                out.data() + static_cast<std::size_t>(dy + py) * static_cast<std::size_t>(target_w);
                            for (int dx = 0; dx < target_w; ++dx) {
                                const int sx = dx << 1;
                                const std::uint16_t p00 = r0[sx];
                                const std::uint16_t p01 = r0[sx + 1];
                                const std::uint16_t p10 = r1[sx];
                                const std::uint16_t p11 = r1[sx + 1];
                                std::uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
                                if (p00 & 0x8000u) { sr += p00 & 31u; sg += (p00 >> 5) & 31u; sb += (p00 >> 10) & 31u; ++cnt; }
                                if (p01 & 0x8000u) { sr += p01 & 31u; sg += (p01 >> 5) & 31u; sb += (p01 >> 10) & 31u; ++cnt; }
                                if (p10 & 0x8000u) { sr += p10 & 31u; sg += (p10 >> 5) & 31u; sb += (p10 >> 10) & 31u; ++cnt; }
                                if (p11 & 0x8000u) { sr += p11 & 31u; sg += (p11 >> 5) & 31u; sb += (p11 >> 10) & 31u; ++cnt; }
                                if (cnt == 0u) {
                                    dst[dx] = 0u;
                                } else {
                                    std::uint32_t r, g, b;
                                    if (cnt == 1u) { r = sr; g = sg; b = sb; }
                                    else if (cnt == 2u) { r = (sr + 1u) >> 1; g = (sg + 1u) >> 1; b = (sb + 1u) >> 1; }
                                    else if (cnt == 3u) { r = ((sr + 1u) * 43u) >> 7; g = ((sg + 1u) * 43u) >> 7; b = ((sb + 1u) * 43u) >> 7; }
                                    else { r = (sr + 2u) >> 2; g = (sg + 2u) >> 2; b = (sb + 2u) >> 2; }
                                    dst[dx] = static_cast<std::uint16_t>((r & 31u) | ((g & 31u) << 5) |
                                                                           ((b & 31u) << 10) | 0x8000u);
                                }
                            }
                        }
                        dy += pairs;
                    }
                    if (out_w) *out_w = target_w;
                    if (out_h) *out_h = target_h;
                    return true;
                }
                std::uint64_t next_off = std::numeric_limits<std::uint64_t>::max();
                int cur_dy = -1;
                for (int sy = 0; sy < rh; ++sy) {
                    const int dy = sy * target_h / rh;
                    if (dy != cur_dy) {
                        if (cur_dy >= 0) {
                            flush_row(cur_dy);
                        }
                        cur_dy = dy;
                    }
                    const std::uint64_t off =
                        base + static_cast<std::uint64_t>(ry - rect_y + sy) * row_stride + src_col_off;
                    if (off != next_off) {
                        if (std::fseek(s_texpack_file, static_cast<long>(off), SEEK_SET) != 0) {
                            out.clear();
                            return false;
                        }
                    }
                    if (std::fread(s_dsi_tp_row_buf.data(), 2U, static_cast<std::size_t>(rw), s_texpack_file) !=
                        static_cast<std::size_t>(rw)) {
                        out.clear();
                        return false;
                    }
                    if (sy + 1 < rh) {
                        next_off =
                            base + static_cast<std::uint64_t>(ry - rect_y + sy + 1) * row_stride + src_col_off;
                    } else {
                        next_off = std::numeric_limits<std::uint64_t>::max();
                    }
                    for (int sx = 0; sx < rw; ++sx) {
                        const std::uint16_t p = s_dsi_tp_row_buf[static_cast<std::size_t>(sx)];
                        const std::size_t dx = s_dsi_tp_col_map[static_cast<std::size_t>(sx)];
                        if ((p & 0x8000u) != 0u) {
                            s_dsi_tp_accum[dx] += (p & 31u);
                            s_dsi_tp_accum[tw + dx] += ((p >> 5) & 31u);
                            s_dsi_tp_accum[2u * tw + dx] += ((p >> 10) & 31u);
                            s_dsi_tp_accum[3u * tw + dx] += 1u;
                        }
                        s_dsi_tp_accum[4u * tw + dx] += 1u;
                    }
                }
                if (cur_dy >= 0) {
                    flush_row(cur_dy);
                }
                if (out_w) *out_w = target_w;
                if (out_h) *out_h = target_h;
                return true;
            }
        }
        const std::size_t full_elems = static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh);
        if (out_w && out_h && target_w <= 0 && target_h <= 0 && full_elems > 32768U && !dsi_texpack_rects_.empty()) {
            const auto key = std::make_tuple(static_cast<std::uint32_t>(page_id), static_cast<std::uint16_t>(rx),
                                             static_cast<std::uint16_t>(ry), static_cast<std::uint16_t>(rw),
                                             static_cast<std::uint16_t>(rh));
            auto it = std::lower_bound(dsi_texpack_rects_.begin(), dsi_texpack_rects_.end(), key,
                                       [](const DsiTexpackRect &a, const auto &k) {
                                           return std::tie(a.page, a.rx, a.ry, a.rw, a.rh) < k;
                                       });
            if (it != dsi_texpack_rects_.end() &&
                std::tie(it->page, it->rx, it->ry, it->rw, it->rh) == key) {
                int tw = 8;
                while (tw < rw && tw < 512) tw <<= 1;
                int th = 8;
                while (th < rh && th < 512) th <<= 1;
                while (static_cast<std::size_t>(tw) * static_cast<std::size_t>(th) > 32768U &&
                       (tw > 8 || th > 8)) {
                    if (static_cast<std::uint64_t>(tw) * static_cast<std::uint64_t>(rh) >=
                            static_cast<std::uint64_t>(th) * static_cast<std::uint64_t>(rw) &&
                        tw > 8) {
                        tw >>= 1;
                    } else if (th > 8) {
                        th >>= 1;
                    } else {
                        tw >>= 1;
                    }
                }
                const int uw = std::min(rw, tw);
                const int uh = std::min(rh, th);
                out.resize(static_cast<std::size_t>(uw) * static_cast<std::size_t>(uh));
                s_dsi_tp_row_buf2.resize(static_cast<std::size_t>(rw));
                for (int dy = 0; dy < uh; ++dy) {
                    const int sy = (uh != rh) ? (dy * rh / uh) : dy;
                    const std::uint64_t row_off =
                        it->data_offset + static_cast<std::uint64_t>(sy) * static_cast<std::uint64_t>(rw) * 2ULL;
                    if (std::fseek(s_texpack_file, static_cast<long>(row_off), SEEK_SET) != 0 ||
                        std::fread(s_dsi_tp_row_buf2.data(), 2U, static_cast<std::size_t>(rw), s_texpack_file) !=
                            static_cast<std::size_t>(rw)) {
                        out.clear();
                        return false;
                    }
                    std::uint16_t *dst = out.data() + static_cast<std::size_t>(dy) * static_cast<std::size_t>(uw);
                    if (uw == rw) {
                        std::copy_n(s_dsi_tp_row_buf2.data(), uw, dst);
                    } else {
                        for (int dx = 0; dx < uw; ++dx)
                            dst[dx] = s_dsi_tp_row_buf2[static_cast<std::size_t>(dx * rw / uw)];
                    }
                }
                *out_w = uw;
                *out_h = uh;
                return true;
            }
        }
        out.resize(full_elems);
        if (!dsi_texpack_rects_.empty()) {
            const auto key = std::make_tuple(static_cast<std::uint32_t>(page_id), static_cast<std::uint16_t>(rx),
                                             static_cast<std::uint16_t>(ry), static_cast<std::uint16_t>(rw),
                                             static_cast<std::uint16_t>(rh));
            auto it = std::lower_bound(dsi_texpack_rects_.begin(), dsi_texpack_rects_.end(), key,
                                       [](const DsiTexpackRect &a, const auto &k) {
                                           return std::tie(a.page, a.rx, a.ry, a.rw, a.rh) < k;
                                       });
            if (it != dsi_texpack_rects_.end() &&
                std::tie(it->page, it->rx, it->ry, it->rw, it->rh) == key) {
                std::size_t got = 0;
                const std::size_t total_bytes = out.size() * 2U;
                static long s_texpack_pos = -1;
                const long want_pos = static_cast<long>(it->data_offset);
                int _sk = -9;
                int _er = 0;
                if (s_texpack_file) {
                    errno = 0;
                    _sk = (s_texpack_pos == want_pos)
                              ? 0
                              : std::fseek(s_texpack_file, want_pos, SEEK_SET);
                    if (_sk == 0) {
                        const std::size_t n = std::fread(out.data(), 1U, total_bytes, s_texpack_file);
                        got = n / 2U;
                        s_texpack_pos = (n == total_bytes) ? (want_pos + static_cast<long>(n)) : -1;
                    } else {
                        s_texpack_pos = -1;
                    }
                    _er = errno;
                }
                if (got != out.size()) {
                    s_texpack_pos = -1;
                    if (s_texpack_file) std::fclose(s_texpack_file);
                    s_texpack_file = std::fopen(dsi_texpack_path_.string().c_str(), "rb");
                    if (s_texpack_file) {
                        std::setvbuf(s_texpack_file, nullptr, _IONBF, 0);
                        errno = 0;
                        _sk = std::fseek(s_texpack_file, want_pos, SEEK_SET);
                        if (_sk == 0) {
                            const std::size_t n = std::fread(out.data(), 1U, total_bytes, s_texpack_file);
                            got = n / 2U;
                            s_texpack_pos = (n == total_bytes) ? (want_pos + static_cast<long>(n)) : -1;
                        }
                        _er = errno;
                    }
                }
                if (got != out.size()) {
                    // no$gba / libfat fucks up EIO on big reads at high offsets... retry in 4k chunks.
                    std::ifstream tf(dsi_texpack_path_, std::ios::binary);
                    if (tf) {
                        tf.seekg(static_cast<std::streamoff>(it->data_offset), std::ios::beg);
                        char *dst = reinterpret_cast<char *>(out.data());
                        std::size_t done = 0;
                        while (done < total_bytes) {
                            const std::size_t chunk = std::min<std::size_t>(4096U, total_bytes - done);
                            tf.read(dst + done, static_cast<std::streamsize>(chunk));
                            const std::size_t n = static_cast<std::size_t>(tf.gcount());
                            if (n == 0)
                                break;
                            done += n;
                        }
                        got = done / 2U;
                    }
                }
                if (got != out.size()) {
                    if (s_texpack_file) std::clearerr(s_texpack_file);
                    out.clear();
                    return false;
                }
                if (out_w) *out_w = rw;
                if (out_h) *out_h = rh;
                return true;
            }
            auto page_it = std::lower_bound(dsi_texpack_rects_.begin(), dsi_texpack_rects_.end(),
                                            static_cast<std::uint32_t>(page_id),
                                            [](const DsiTexpackRect &a, std::uint32_t pg) { return a.page < pg; });
            for (; page_it != dsi_texpack_rects_.end() && page_it->page == static_cast<std::uint32_t>(page_id);
                 ++page_it) {
                if (rx >= page_it->rx && ry >= page_it->ry &&
                    rx + rw <= static_cast<int>(page_it->rx) + page_it->rw &&
                    ry + rh <= static_cast<int>(page_it->ry) + page_it->rh) {
                    const std::size_t row_elems = static_cast<std::size_t>(rw);
                    for (int row = 0; row < rh; ++row) {
                        const std::uint64_t off =
                            page_it->data_offset +
                            (static_cast<std::uint64_t>(ry - page_it->ry + row) * page_it->rw +
                             static_cast<std::uint64_t>(rx - page_it->rx)) *
                                2ULL;
                        std::uint16_t *dst = out.data() + static_cast<std::size_t>(row) * row_elems;
                        if (std::fseek(s_texpack_file, static_cast<long>(off), SEEK_SET) != 0 ||
                            std::fread(dst, 2U, row_elems, s_texpack_file) != row_elems) {
                            out.clear();
                            return false;
                        }
                    }
                    return true;
                }
            }
            std::printf("TP_MISS p=%d %d,%d %dx%d n=%zu\n", page_id, rx, ry, rw, rh, dsi_texpack_rects_.size());
            out.clear();
            return false;
        }
        if (tp_page.data_bytes == 0) {
            std::printf("TP_MISS p=%d %d,%d %dx%d n=%zu\n", page_id, rx, ry, rw, rh, dsi_texpack_rects_.size());
            out.clear();
            return false;
        }
        const std::size_t row_elems = static_cast<std::size_t>(rw);
        for (int row = 0; row < rh; ++row) {
            const std::uint64_t off =
                tp_page.data_offset +
                (static_cast<std::uint64_t>(ry + row) * tp_page.scaled_w + static_cast<std::uint64_t>(rx)) * 2ULL;
            std::uint16_t *dst = out.data() + static_cast<std::size_t>(row) * row_elems;
            if (std::fseek(s_texpack_file, static_cast<long>(off), SEEK_SET) != 0 ||
                std::fread(dst, 2U, row_elems, s_texpack_file) != row_elems) {
                out.clear();
                return false;
            }
        }
        return true;
    } catch (const std::bad_alloc &) {
        out.clear();
        return false;
    }
}
bool GameAssets::read_dsi_texpack_region(int page_id,
                                         int rx,
                                         int ry,
                                         int rw,
                                         int rh,
                                         std::vector<std::uint32_t> &out) {
    if (dsi_texpack_path_.empty() || page_id < 0 ||
        static_cast<std::size_t>(page_id) >= dsi_texpack_pages_.size() || rw <= 0 || rh <= 0) {
        return false;
    }
    const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(page_id)];
    if (!tp_page.valid || rx < 0 || ry < 0 ||
        static_cast<std::uint32_t>(rx + rw) > tp_page.scaled_w ||
        static_cast<std::uint32_t>(ry + rh) > tp_page.scaled_h) {
        return false;
    }
    static std::filesystem::path s_cached_texpack_path;
    static std::ifstream s_texpack_stream;
    if (!s_texpack_stream.is_open() || s_cached_texpack_path != dsi_texpack_path_) {
        s_texpack_stream.close();
        s_texpack_stream.clear();
        s_texpack_stream.open(dsi_texpack_path_, std::ios::binary);
        s_cached_texpack_path = dsi_texpack_path_;
    }
    if (!s_texpack_stream)
        return false;
    try {
        out.resize(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh));
        s_dsi_tp_row_bytes.resize(static_cast<std::size_t>(rw) * 2U);
        for (int row = 0; row < rh; ++row) {
            const std::uint64_t off =
                tp_page.data_offset +
                (static_cast<std::uint64_t>(ry + row) * tp_page.scaled_w + static_cast<std::uint64_t>(rx)) * 2ULL;
            s_texpack_stream.seekg(static_cast<std::streamoff>(off), std::ios::beg);
            if (!s_texpack_stream.read(reinterpret_cast<char *>(s_dsi_tp_row_bytes.data()),
                                       static_cast<std::streamsize>(s_dsi_tp_row_bytes.size()))) {
                s_texpack_stream.clear();
                out.clear();
                return false;
            }
            std::uint32_t *dst = out.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(rw);
            for (int col = 0; col < rw; ++col) {
                const std::uint16_t p = read_le16(s_dsi_tp_row_bytes.data() + static_cast<std::size_t>(col) * 2U);
                const std::uint32_t r5 = p & 0x1fU;
                const std::uint32_t g5 = (p >> 5) & 0x1fU;
                const std::uint32_t b5 = (p >> 10) & 0x1fU;
                const std::uint32_t r = (r5 << 3) | (r5 >> 2);
                const std::uint32_t g = (g5 << 3) | (g5 >> 2);
                const std::uint32_t b = (b5 << 3) | (b5 >> 2);
                const std::uint32_t a = (p & 0x8000U) ? 255U : 0U;
                dst[col] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
        return true;
    } catch (const std::bad_alloc &) {
        out.clear();
        return false;
    }
}
#endif
GameAssets::Page &GameAssets::load_page(int id) {
    auto &page = pages_.at(static_cast<std::size_t>(id));
    if (!page.pixels.empty()) {
        page.last_used = ++page_cache_clock_;
        return page;
    }
    if constexpr (page_cache_limit_ != 0) {
        if (scratch_page_id_ == id && !scratch_page_.pixels.empty())
            return scratch_page_;
        if (!scratch_page_.pixels.empty())
            release_scratch_page();
    }
    const bool use_texpack =
        !dsi_texpack_path_.empty() && id >= 0 &&
        static_cast<std::size_t>(id) < dsi_texpack_pages_.size() &&
        dsi_texpack_pages_[static_cast<std::size_t>(id)].valid;
    const bool is_png = page.format == TextureFormat::png;
#if REGML_WII
    if (!use_texpack && is_png && page.external_file.empty()) {
        const auto *chunk = package_.find_chunk("TXTR");
        const auto chunk_end = chunk->data_offset + chunk->size;
        if (page.png <= chunk_end && chunk_end - page.png >= 24) {
            const auto ihdr = package_.read_bytes(page.png, 24);
            if (ihdr[0] == 0x89 && ihdr[1] == 'P' && ihdr[2] == 'N' && ihdr[3] == 'G' &&
                ihdr[4] == 0x0d && ihdr[5] == 0x0a && ihdr[6] == 0x1a && ihdr[7] == 0x0a &&
                ihdr[12] == 'I' && ihdr[13] == 'H' && ihdr[14] == 'D' && ihdr[15] == 'R') {
                const auto pw = static_cast<std::size_t>(read_be32(ihdr.data() + 16));
                const auto ph = static_cast<std::size_t>(read_be32(ihdr.data() + 20));
                if (pw > 0 && ph > 0 && pw <= 8192 && ph <= 8192) {
                    page.width = static_cast<int>(pw);
                    page.height = static_cast<int>(ph);
                    const auto est_bytes = pw * ph * sizeof(std::uint32_t);
                    const auto needed =
                        est_bytes + std::min<std::size_t>(est_bytes, 8ULL * 1024 * 1024) + 2ULL * 1024 * 1024;
                    if (est_bytes > page_cache_limit_ && wii_available_memory_bytes() < needed) {
                        evict_cpu_caches();
                        if (wii_available_memory_bytes() < needed)
                            return page;
                    }
                }
            }
        }
    }
#endif
#if REGML_WII || REGML_DSI || REGML_WIIU || REGML_LOW_MEMORY
    try {
#endif
    png_image image{};
    struct Guard {
        png_image &image;
        bool active = false;
        ~Guard() {
            if (active)
                png_image_free(&image);
        }
    } guard{image};
    DecodedQoi qoi;
    std::vector<std::uint8_t> png_bytes;
    std::size_t width = 0, height = 0;
    if (use_texpack) {
        const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(id)];
        width = tp_page.scaled_w;
        height = tp_page.scaled_h;
    } else if (is_png) {
        if (!page.external_file.empty()) {
            image.version = PNG_IMAGE_VERSION;
            const auto path = page.external_file.string();
            if (!png_image_begin_read_from_file(&image, path.c_str()))
                throw Error(ErrorKind::io, "cannot open sprite frame: " + path);
            guard.active = true;
            if (image.width > 8192 || image.height > 8192 || !image.width || !image.height)
                throw Error(ErrorKind::unsupported, "sprite frame dimensions exceed limit");
            if constexpr (std::endian::native == std::endian::little)
                image.format = PNG_FORMAT_BGRA;
            else
                image.format = PNG_FORMAT_ARGB;
            width = image.width;
            height = image.height;
        } else {
            if (page.data_size > 0) {
                png_bytes = package_.read_bytes(page.png, page.data_size);
            } else {
                const auto *chunk = package_.find_chunk("TXTR");
                const auto png_header = package_.read_bytes(page.png, 8);
                if (png_header[0] != 0x89 || png_header[1] != 'P' || png_header[2] != 'N' ||
                    png_header[3] != 'G' || png_header[4] != 0x0d || png_header[5] != 0x0a ||
                    png_header[6] != 0x1a || png_header[7] != 0x0a)
                    throw Error(ErrorKind::malformed, "texture PNG header invalid", page.png);
                std::size_t png_size = 8;
                bool found_end = false;
                const auto chunk_end = chunk->data_offset + chunk->size;
                while (page.png <= chunk_end && png_size <= chunk_end - page.png &&
                       chunk_end - page.png - png_size >= 12) {
                    const auto record = package_.read_bytes(page.png + png_size, 8);
                    const auto length = (static_cast<std::size_t>(record[0]) << 24) |
                                        (static_cast<std::size_t>(record[1]) << 16) |
                                        (static_cast<std::size_t>(record[2]) << 8) | record[3];
                    if (length > chunk_end - page.png - png_size - 12)
                        throw Error(ErrorKind::malformed, "texture PNG chunk exceeds TXTR", page.png + png_size);
                    found_end = record[4] == 'I' && record[5] == 'E' && record[6] == 'N' && record[7] == 'D';
                    png_size += 12 + length;
                    if (found_end)
                        break;
                }
                if (!found_end)
                    throw Error(ErrorKind::malformed, "texture PNG has no IEND chunk", page.png);
                page.data_size = png_size;
                png_bytes = package_.read_bytes(page.png, png_size);
            }
            image.version = PNG_IMAGE_VERSION;
            if (!png_image_begin_read_from_memory(&image, png_bytes.data(), png_bytes.size()))
                throw Error(ErrorKind::malformed, "texture PNG header invalid", page.png);
            guard.active = true;
            if (image.width > 8192 || image.height > 8192 || !image.width || !image.height)
                throw Error(ErrorKind::unsupported, "texture dimensions exceed limit", page.png);
            if constexpr (std::endian::native == std::endian::little)
                image.format = PNG_FORMAT_BGRA;
            else
                image.format = PNG_FORMAT_ARGB;
            width = image.width;
            height = image.height;
        }
    } else {
        std::size_t texture_size = page.data_size;
        if (!texture_size && page.format == TextureFormat::qoi) {
            const auto header = package_.read_bytes(page.png, 12);
            texture_size = 12 + static_cast<std::size_t>(read_le32(header.data() + 8));
        }
        const auto *chunk = package_.find_chunk("TXTR");
        const auto chunk_end = chunk->data_offset + chunk->size;
        if (texture_size < 12 || page.png < chunk->data_offset || page.png > chunk_end ||
            texture_size > chunk_end - page.png)
            throw Error(ErrorKind::malformed, "QOI texture block leaves TXTR", page.png);
        const auto bytes = package_.read_bytes(page.png, texture_size);
        qoi = decode_qoi(bytes, page.format == TextureFormat::bzip2_qoi, page.png);
        width = static_cast<std::size_t>(qoi.width);
        height = static_cast<std::size_t>(qoi.height);
    }
    page.width = static_cast<int>(width);
    page.height = static_cast<int>(height);
    const auto decoded_size = width * height * sizeof(std::uint32_t);
    if (decoded_size > 16ULL * 1024 * 1024)
        throw Error(ErrorKind::unsupported, "texture page exceeds Wii decode limit", page.png);
#if REGML_WII
    if (is_png && decoded_size > page_cache_limit_) {
        const auto needed =
            decoded_size + std::min<std::size_t>(decoded_size, 4ULL * 1024 * 1024) + 2ULL * 1024 * 1024;
        if (wii_available_memory_bytes() < needed) {
            evict_cpu_caches();
            if (wii_available_memory_bytes() < needed)
                return page;
        }
    }
#endif
    const bool oversized_for_cache = page_cache_limit_ != 0 && decoded_size > page_cache_limit_;
    std::vector<std::uint32_t> pixels;
    if (oversized_for_cache) {
        // if a page is bigger than the whole cache, keep it around just for this draw
        // blit() frees that scratch memory on every exit
        scratch_page_ = {};
        scratch_page_id_ = id;
        pixels.swap(scratch_page_.pixels);
    } else {
        pixels.swap(page_buffer_);
    }
    if constexpr (page_cache_limit_ != 0) {
        if (!oversized_for_cache) {
            while (page_cache_bytes_ + decoded_size > page_cache_limit_) {
                auto oldest = pages_.end();
                for (auto candidate = pages_.begin(); candidate != pages_.end(); ++candidate) {
                    if (&*candidate == &page || candidate->generated || candidate->pixels.empty())
                        continue;
                    if (oldest == pages_.end() || candidate->last_used < oldest->last_used)
                        oldest = candidate;
                }
                if (oldest == pages_.end())
                    break;
                page_cache_bytes_ -= oldest->pixels.capacity() * sizeof(std::uint32_t);
                if (oldest->pixels.capacity() >= width * height && pixels.capacity() < width * height) {
                    pixels.swap(oldest->pixels);
                    pixels.clear();
                } else {
                    std::vector<std::uint32_t>().swap(oldest->pixels);
                }
            }
        } else {
            // keep one oversized page ready. Undertale has lots of 8-16 MiB
            // pages, and tossing it after each sprite would make us decode
            // the same PNG over and over in one room
            for (auto &candidate : pages_) {
                if (!candidate.generated && !candidate.pixels.empty()) {
                    page_cache_bytes_ -= candidate.pixels.capacity() * sizeof(std::uint32_t);
                    std::vector<std::uint32_t>().swap(candidate.pixels);
                }
            }
        }
    }
    if (use_texpack) {
        const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(id)];
        std::ifstream texpack(dsi_texpack_path_, std::ios::binary);
        if (!texpack)
            throw Error(ErrorKind::io, "cannot open regml-dsi.texpack: " + dsi_texpack_path_.string());
        const std::size_t pixel_count = width * height;
        pixels.resize(pixel_count);
        const auto decode_pixel = [](std::uint16_t p) noexcept -> std::uint32_t {
            const std::uint32_t r5 = p & 0x1fU;
            const std::uint32_t g5 = (p >> 5) & 0x1fU;
            const std::uint32_t b5 = (p >> 10) & 0x1fU;
            const std::uint32_t r = (r5 << 3) | (r5 >> 2);
            const std::uint32_t g = (g5 << 3) | (g5 >> 2);
            const std::uint32_t b = (b5 << 3) | (b5 >> 2);
            const std::uint32_t a = (p & 0x8000U) ? 255U : 0U;
            return (a << 24) | (r << 16) | (g << 8) | b;
        };
        if (tp_page.data_bytes != 0) {
            texpack.seekg(static_cast<std::streamoff>(tp_page.data_offset), std::ios::beg);
            std::array<std::uint8_t, 65536> chunk{};
            std::size_t remaining = tp_page.data_bytes;
            std::size_t out_idx = 0;
            while (remaining > 0) {
                const std::size_t to_read = std::min(remaining, chunk.size());
                if (!texpack.read(reinterpret_cast<char *>(chunk.data()), static_cast<std::streamsize>(to_read)))
                    throw Error(ErrorKind::io, "failed reading regml-dsi.texpack page");
                for (std::size_t j = 0; j + 1 < to_read && out_idx < pixel_count; j += 2)
                    pixels[out_idx++] = decode_pixel(read_le16(chunk.data() + j));
                remaining -= to_read;
            }
        } else if (!dsi_texpack_rects_.empty()) {
            // RDSI2 stores deduplicated rectangles instead of full pages.
            std::vector<std::uint16_t> row;
            for (const auto &rect : dsi_texpack_rects_) {
                if (rect.page != static_cast<std::uint32_t>(id) || rect.rw == 0 || rect.rh == 0 ||
                    rect.data_offset == 0)
                    continue;
                if (static_cast<int>(rect.rx) + static_cast<int>(rect.rw) > static_cast<int>(width) ||
                    static_cast<int>(rect.ry) + static_cast<int>(rect.rh) > static_cast<int>(height))
                    continue;
                row.resize(rect.rw);
                texpack.seekg(static_cast<std::streamoff>(rect.data_offset), std::ios::beg);
                for (std::uint32_t y = 0; y < rect.rh; ++y) {
                    if (!texpack.read(reinterpret_cast<char *>(row.data()),
                                      static_cast<std::streamsize>(rect.rw * sizeof(std::uint16_t))))
                        throw Error(ErrorKind::io, "failed reading regml-dsi.texpack rect");
                    std::uint32_t *dst =
                        pixels.data() + static_cast<std::size_t>(rect.ry + y) * width + rect.rx;
                    for (std::uint32_t x = 0; x < rect.rw; ++x)
                        dst[x] = decode_pixel(row[x]);
                }
            }
        }
    } else if (is_png) {
        pixels.resize(width * height);
        if (!png_image_finish_read(&image, nullptr, reinterpret_cast<unsigned char *>(pixels.data()), 0,
                                   nullptr))
            throw Error(ErrorKind::malformed,
                        std::string("texture PNG decode failed") +
                            (image.message[0] ? ": " + std::string(image.message) : ""),
                        page.png);
    } else {
        pixels = std::move(qoi.pixels);
    }
    if (oversized_for_cache) {
        scratch_page_.width = static_cast<int>(width);
        scratch_page_.height = static_cast<int>(height);
        scratch_page_.pixels = std::move(pixels);
        scratch_region_valid_ = false;
        return scratch_page_;
    }
    const auto allocation_bytes = pixels.capacity() * sizeof(std::uint32_t);
    if constexpr (page_cache_limit_ != 0) {
        if (page_cache_bytes_ + allocation_bytes > page_cache_limit_) {
            for (auto &candidate : pages_) {
                if (!candidate.generated && !candidate.pixels.empty()) {
                    page_cache_bytes_ -= candidate.pixels.capacity() * sizeof(std::uint32_t);
                    std::vector<std::uint32_t>().swap(candidate.pixels);
                }
            }
            scratch_page_ = {};
            scratch_page_id_ = id;
            scratch_region_valid_ = false;
            scratch_page_.width = static_cast<int>(width);
            scratch_page_.height = static_cast<int>(height);
            scratch_page_.pixels = std::move(pixels);
            return scratch_page_;
        }
    }
    page.pixels = std::move(pixels);
    page.last_used = ++page_cache_clock_;
    page_cache_bytes_ += allocation_bytes;
    return page;
#if REGML_WII || REGML_DSI || REGML_WIIU || REGML_LOW_MEMORY
    } catch (const std::bad_alloc &) {
        evict_cpu_caches();
        return page;
    }
#endif
}
void GameAssets::release_scratch_page() noexcept {
    std::vector<std::uint32_t>().swap(scratch_page_.pixels);
    scratch_page_.width = scratch_page_.height = 0;
    scratch_page_id_ = -1;
    scratch_region_valid_ = false;
}
void GameAssets::release_page_pixels(int id, const Page &page) noexcept {
    if (&page == &scratch_page_) {
        release_scratch_page();
        return;
    }
    if (id >= 0 && static_cast<std::size_t>(id) < pages_.size()) {
        auto &stored = pages_[static_cast<std::size_t>(id)];
        if (&page == &stored && !stored.generated && !stored.pixels.empty()) {
            const auto bytes = stored.pixels.capacity() * sizeof(std::uint32_t);
            page_cache_bytes_ = page_cache_bytes_ >= bytes ? page_cache_bytes_ - bytes : 0;
            std::vector<std::uint32_t>().swap(stored.pixels);
        }
    }
}
void GameAssets::release_scratch_region() noexcept {
    if (!scratch_region_.pixels.empty())
        std::vector<std::uint32_t>().swap(scratch_region_.pixels);
    scratch_region_.width = 0;
    scratch_region_.height = 0;
    scratch_region_valid_ = false;
}
void GameAssets::evict_cpu_caches() noexcept {
    release_scratch_page();
    release_scratch_region();
    std::vector<std::uint32_t>().swap(page_buffer_);
    std::vector<std::uint32_t>().swap(dsi_sub_pixels_);
    std::vector<std::uint16_t>().swap(dsi_sub_pixels_u16_);
#if REGML_DSI
    release_dsi_texpack_scratch();
    dsi_gpu_evict_scratch();
#endif
    for (auto &candidate : pages_) {
        if (!candidate.generated && !candidate.pixels.empty())
            std::vector<std::uint32_t>().swap(candidate.pixels);
    }
    page_cache_bytes_ = 0;
    region_cache_.clear();
    region_cache_bytes_ = 0;
}
void GameAssets::prefetch(int id) {
    const auto &spr = sprite(id);
    if constexpr (page_cache_limit_ != 0)
        return;
    for (const auto region : spr.frames)
        if (region != std::numeric_limits<std::uint32_t>::max())
            load_page(regions_[region].region.page);
}
void GameAssets::prefetch(int id, double frame) {
    const auto &spr = sprite(id);
    if (spr.frames.empty() || !std::isfinite(frame))
        return;
    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return;
    const auto &region = regions_[region_index].region;
    if (region.page < 0 || static_cast<std::size_t>(region.page) >= pages_.size())
        return;
    int source_x = 0, source_y = 0;
    const auto &page = region_pixels(region, source_x, source_y);
    if (page.pixels.empty())
        return;
    (void)page;
    (void)source_x;
    (void)source_y;
}
void GameAssets::gpu_preload_sprite(int id, double frame) {
#if REGML_WII || REGML_DSI || REGML_GLMODERN || REGML_GX2
    if (!sprite_exists(id))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty() || !std::isfinite(frame))
        return;
    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return;
    const auto &region = regions_[region_index].region;
    if (region.page < 0 || static_cast<std::size_t>(region.page) >= pages_.size())
        return;
    const auto key = image_cache_key(region);
#if REGML_WII
    const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                          (static_cast<std::uint32_t>(region.page) + 1U);
    if (wii_gpu_has_cached_image(page_key) || wii_gpu_has_cached_image(key))
        return;
    int page_w = 0, page_h = 0;
    if (ensure_wii_gpu_page(region.page, page_key, page_w, page_h))
        return;
    int src_x = 0, src_y = 0;
    const auto &reg_page = region_pixels(region, src_x, src_y);
    if (reg_page.width > 0 && reg_page.height > 0 && !reg_page.pixels.empty()) {
        wii_gpu_preload_image(reg_page.pixels, reg_page.width, src_x, src_y, region.w, region.h, key);
        if (&reg_page == &scratch_region_)
            release_scratch_region();
    }
#elif REGML_DSI
    const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                          (static_cast<std::uint32_t>(region.page) + 1U);
    if (dsi_gpu_has_cached_image(page_key) || dsi_gpu_has_cached_image(key))
        return;
    int page_w = 0, page_h = 0;
    if (ensure_dsi_gpu_page(region.page, page_key, page_w, page_h))
        return;
    int src_x = 0, src_y = 0;
    const auto &reg_page = region_pixels(region, src_x, src_y);
    if (reg_page.width > 0 && reg_page.height > 0 && !reg_page.pixels.empty()) {
        dsi_gpu_preload_image(reg_page.pixels, reg_page.width, src_x, src_y, region.w, region.h, key);
        if (&reg_page == &scratch_region_)
            release_scratch_region();
    }
#elif REGML_GLMODERN
    if (glmodern::gl_gpu_cached_image(region.w, region.h, 0, 0, 0, 0, 0, 0xffffff, 1.0, key))
        return;
    int source_x = 0, source_y = 0;
    const auto &page = region_pixels(region, source_x, source_y);
    if (page.pixels.empty())
        return;
    glmodern::gl_gpu_image(page.pixels, page.width, source_x, source_y,
                           region.w, region.h, 0, 0, 0, 0, 0, 0xffffff, 1.0, key);
#elif REGML_GX2
    (void)key;
    const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                          (static_cast<std::uint32_t>(region.page) + 1U);
    if (gx2::gx2_gpu_has_cached_image(page_key))
        return;
    const auto &page = load_page(region.page);
    if (page.width > 0 && page.height > 0 && !page.pixels.empty())
        gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page.width, page.height, page_key);
#endif
#else
    (void)id;
    (void)frame;
#endif
}
bool GameAssets::prefetch_texture_group(std::string_view name) {
    if (!package_.texture_group_exists(name))
        return false;
    const auto page_ids = package_.texture_group_pages(name);
#if REGML_WII || REGML_DSI || REGML_GX2
    for (const auto page_id : page_ids) {
        if (page_id >= pages_.size())
            throw Error(ErrorKind::malformed, "texture group references an invalid page");
        const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                              (static_cast<std::uint32_t>(page_id) + 1U);
#if REGML_WII
        int page_w = 0, page_h = 0;
        (void)ensure_wii_gpu_page(static_cast<int>(page_id), page_key, page_w, page_h);
#elif REGML_DSI
        int page_w = 0, page_h = 0;
        (void)ensure_dsi_gpu_page(static_cast<int>(page_id), page_key, page_w, page_h);
#else
        if (gx2::gx2_gpu_has_cached_image(page_key))
            continue;
        const auto &page = load_page(static_cast<int>(page_id));
        if (page.width > 0 && page.height > 0 && !page.pixels.empty())
            gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page.width, page.height, page_key);
#endif
    }
    return true;
#else
    if constexpr (page_cache_limit_ != 0)
        return true;
    for (const auto page_id : page_ids) {
        if (page_id >= pages_.size())
            throw Error(ErrorKind::malformed, "texture group references an invalid page");
        (void)load_page(static_cast<int>(page_id));
    }
    return true;
#endif
}
void GameAssets::flush_texture_group(std::string_view name) {
    for (const auto page_id : package_.texture_group_pages(name)) {
        if (page_id >= pages_.size())
            continue;
        if ((scratch_page_id_ == static_cast<int>(page_id)) ||
            (scratch_region_valid_ && scratch_region_key_[0] == static_cast<int>(page_id)))
            release_scratch_page();
        auto &page = pages_[page_id];
        if (!page.generated && !page.pixels.empty()) {
            const auto bytes = page.pixels.capacity() * sizeof(std::uint32_t);
            page_cache_bytes_ = page_cache_bytes_ >= bytes ? page_cache_bytes_ - bytes : 0;
            std::vector<std::uint32_t>().swap(page.pixels);
        }
        for (auto it = region_cache_.begin(); it != region_cache_.end();) {
            if (it->first[0] == static_cast<int>(page_id)) {
                const auto bytes = it->second.pixels.capacity() * sizeof(std::uint32_t);
                region_cache_bytes_ = region_cache_bytes_ >= bytes ? region_cache_bytes_ - bytes : 0;
                it = region_cache_.erase(it);
            } else {
                ++it;
            }
        }
    }
}
void GameAssets::draw_background(Canvas &canvas, int id, double x, double y) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return;
    const auto &r = *region;
    blit(canvas, r, x + r.tx, y + r.ty, 1, 1, 0, 0xffffff, 1);
}
void GameAssets::draw_background_stretched(
    Canvas &canvas, int id, double x, double y, double width, double height) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return;
    const auto &r = *region;
    if (r.tw > 0 && r.th > 0)
        blit(canvas, r, x, y, width / r.tw, height / r.th, 0, 0xffffff, 1);
}
void GameAssets::draw_background_part_ext(Canvas &canvas,
                                          int id,
                                          double left,
                                          double top,
                                          double width,
                                          double height,
                                          double x,
                                          double y,
                                          double sx,
                                          double sy,
                                          unsigned color,
                                          double alpha) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return;
    const auto &r = *region;
    const double l = std::max(0.0, left), t = std::max(0.0, top);
    const double rr = std::min(static_cast<double>(r.tw), left + width),
                 bb = std::min(static_cast<double>(r.th), top + height);
    if (rr <= l || bb <= t)
        return;
    const int ix = static_cast<int>(std::floor(l)), iy = static_cast<int>(std::floor(t));
    const int ir = static_cast<int>(std::ceil(rr)), ib = static_cast<int>(std::ceil(bb));
    Region crop{r.x + static_cast<int>(ix * r.w / r.tw),
                r.y + static_cast<int>(iy * r.h / r.th),
                static_cast<int>((ir - ix) * r.w / r.tw),
                static_cast<int>((ib - iy) * r.h / r.th),
                0,
                0,
                ir - ix,
                ib - iy,
                r.page};
    crop.alpha_mode = r.alpha_mode;
    blit(canvas, crop, x + ix * sx, y + iy * sy, sx, sy, 0, color, alpha);
}
void GameAssets::draw_tile(Canvas &canvas,
                           int id,
                           int source_x,
                           int source_y,
                           int width,
                           int height,
                           double x,
                           double y,
                           double sx,
                           double sy,
                           unsigned color,
                           std::uint32_t tile_data) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "tile background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return;
    const auto &r = *region;
    const int left = std::max(source_x, r.tx), top = std::max(source_y, r.ty),
              right = std::min(source_x + width, r.tx + r.tw),
              bottom = std::min(source_y + height, r.ty + r.th);
    if (right <= left || bottom <= top)
        return;
    const int cut_x = r.tw > 0 ? r.x + (left - r.tx) * r.w / r.tw : r.x + (left - r.tx);
    const int cut_y = r.th > 0 ? r.y + (top - r.ty) * r.h / r.th : r.y + (top - r.ty);
    const int cut_w = r.tw > 0 ? std::max(1, (right - left) * r.w / r.tw) : (right - left);
    const int cut_h = r.th > 0 ? std::max(1, (bottom - top) * r.h / r.th) : (bottom - top);
    Region cut{cut_x, cut_y, cut_w, cut_h, 0, 0, right - left, bottom - top, r.page};
    cut.alpha_mode = r.alpha_mode;
#if !REGML_DSI
    const auto draw_x = x + (left - source_x) * sx;
    const auto draw_y = y + (top - source_y) * sy;
#endif
    constexpr std::uint32_t mirror_mask = 1U << 28;
    constexpr std::uint32_t flip_mask = 1U << 29;
    constexpr std::uint32_t rotate_mask = 1U << 30;
    const auto transform = tile_data & (mirror_mask | flip_mask | rotate_mask);
#if REGML_WII || REGML_DSI || REGML_GX2
    if (canvas.gpu_target() && !(transform & rotate_mask) && r.page >= 0 &&
        static_cast<std::size_t>(r.page) < pages_.size()) {
        if ((color >> 24) == 0 || sx == 0 || sy == 0)
            return;
#if REGML_DSI
        const float f_scale = static_cast<float>(canvas.render_scale());
        const float f_vsx = static_cast<float>(view_sx_);
        const float f_vsy = static_cast<float>(view_sy_);
        const float f_sx = static_cast<float>(sx);
        const float f_sy = static_cast<float>(sy);
        const float f_draw_x = static_cast<float>(x) + static_cast<float>(left - source_x) * f_sx;
        const float f_draw_y = static_cast<float>(y) + static_cast<float>(top - source_y) * f_sy;
        const float dest_x = ((f_draw_x - static_cast<float>(view_x_)) * f_vsx + static_cast<float>(port_x_)) * f_scale;
        const float dest_y = ((f_draw_y - static_cast<float>(view_y_)) * f_vsy + static_cast<float>(port_y_)) * f_scale;
        const float dest_w = static_cast<float>(cut.tw) * f_sx * f_vsx * f_scale;
        const float dest_h = static_cast<float>(cut.th) * f_sy * f_vsy * f_scale;
        if (dest_w == 0.0f || dest_h == 0.0f)
            return;
        const float right_x = dest_x + dest_w, bottom_y = dest_y + dest_h;
        if (std::max(dest_x, right_x) <= 0.0f || std::max(dest_y, bottom_y) <= 0.0f ||
            std::min(dest_x, right_x) >= static_cast<float>(canvas.width()) ||
            std::min(dest_y, bottom_y) >= static_cast<float>(canvas.height()))
            return;
#else
        const double scale = canvas.render_scale();
        const double dest_x = ((draw_x - view_x_) * view_sx_ + port_x_) * scale;
        const double dest_y = ((draw_y - view_y_) * view_sy_ + port_y_) * scale;
        const double dest_w = static_cast<double>(cut.tw) * sx * view_sx_ * scale;
        const double dest_h = static_cast<double>(cut.th) * sy * view_sy_ * scale;
        if (dest_w == 0 || dest_h == 0)
            return;
        const double right_x = dest_x + dest_w, bottom_y = dest_y + dest_h;
        if (std::max(dest_x, right_x) <= 0 || std::max(dest_y, bottom_y) <= 0 ||
            std::min(dest_x, right_x) >= canvas.width() || std::min(dest_y, bottom_y) >= canvas.height())
            return;
#endif
        const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                              (static_cast<std::uint32_t>(r.page) + 1U);
        int page_w = pages_[static_cast<std::size_t>(r.page)].width;
        int page_h = pages_[static_cast<std::size_t>(r.page)].height;
#if REGML_WII
        const bool cached = ensure_wii_gpu_page(r.page, page_key, page_w, page_h);
#elif REGML_DSI
        const unsigned rgb = color & 0xffffffU;
        const unsigned tint = ((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff);
        const unsigned a8 = color >> 24;
        const float alpha_f = (a8 == 255U) ? 1.0f : static_cast<float>(a8) * (1.0f / 255.0f);
        const bool allow_cut_cache =
            cut.w > 0 && cut.h > 0 &&
            ((cut.w <= 256 && cut.h <= 256) ||
             ((page_w > 512 || page_h > 512) && cut.w <= 512 && cut.h <= 512));
        if (allow_cut_cache) {
            const std::uint64_t cut_key =
                (static_cast<std::uint64_t>(cache_generation_) << 56) | 0x0040000000000000ULL |
                (static_cast<std::uint64_t>(r.page) << 40) |
                (static_cast<std::uint64_t>(cut.x & 0x3FF) << 30) |
                (static_cast<std::uint64_t>(cut.y & 0x3FF) << 20) |
                (static_cast<std::uint64_t>(cut.w & 0x3FF) << 10) |
                static_cast<std::uint64_t>(cut.h & 0x3FF);
            DsiTexHandle th = dsi_gpu_resolve_cached_image(cut_key);
            if (th.gl_id <= 0) {
                if (read_dsi_texpack_region_rgb5a1(r.page, cut.x, cut.y, cut.w, cut.h, dsi_sub_pixels_u16_)) {
                    dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, cut.w, cut.h, cut_key);
                } else {
                    const auto &page = load_page(r.page);
                    if (!page.pixels.empty() && page.width > 0 && page.height > 0) {
                        dsi_gpu_preload_image(page.pixels, page.width, cut.x, cut.y, cut.w, cut.h, cut_key);
                    }
                }
                th = dsi_gpu_resolve_cached_image(cut_key);
            }
            if (th.gl_id > 0) {
                std::int16_t s0 = 0;
                std::int16_t t0 = 0;
                std::int16_t s1 = static_cast<std::int16_t>(th.used_w << 4);
                std::int16_t t1 = static_cast<std::int16_t>(th.used_h << 4);
                if (transform & mirror_mask) std::swap(s0, s1);
                if (transform & flip_mask) std::swap(t0, t1);
                const std::int32_t x_q8 = static_cast<std::int32_t>(dest_x * 256.0f + (dest_x >= 0.0f ? 0.5f : -0.5f));
                const std::int32_t y_q8 = static_cast<std::int32_t>(dest_y * 256.0f + (dest_y >= 0.0f ? 0.5f : -0.5f));
                const std::int32_t w_q8 = static_cast<std::int32_t>(dest_w * 256.0f + (dest_w >= 0.0f ? 0.5f : -0.5f));
                const std::int32_t h_q8 = static_cast<std::int32_t>(dest_h * 256.0f + (dest_h >= 0.0f ? 0.5f : -0.5f));
                dsi_gpu_draw_sub_quad_fixed(th.gl_id, x_q8, y_q8, w_q8, h_q8, s0, t0, s1, t1,
                                            tint, static_cast<std::uint8_t>(a8));
                return;
            }
        }
        const bool cached = ensure_dsi_gpu_page(r.page, page_key, page_w, page_h);
#else
        bool cached = gx2::gx2_gpu_has_cached_image(page_key);
        if (!cached || page_w <= 0 || page_h <= 0) {
            const auto &page = load_page(r.page);
            page_w = page.width;
            page_h = page.height;
            if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
                cached = true;
            }
        }
#endif
        if (page_w > 0 && page_h > 0 && cached) {
            const float inv_w = 1.0f / static_cast<float>(page_w);
            const float inv_h = 1.0f / static_cast<float>(page_h);
            constexpr float kTexelInset = 0.01f;
            float u0 = (static_cast<float>(cut.x) + kTexelInset) * inv_w;
            float v0 = (static_cast<float>(cut.y) + kTexelInset) * inv_h;
            float u1 = (static_cast<float>(cut.x + cut.w) - kTexelInset) * inv_w;
            float v1 = (static_cast<float>(cut.y + cut.h) - kTexelInset) * inv_h;
            if (transform & mirror_mask) std::swap(u0, u1);
            if (transform & flip_mask) std::swap(v0, v1);
#if !REGML_DSI
            const unsigned rgb = color & 0xffffffU;
            const unsigned tint = ((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff);
            const double alpha = static_cast<double>(color >> 24) / 255.0;
#endif
#if REGML_WII
            if (wii_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h,
                                         u0, v0, u1, v1, tint, alpha, page_key)) {
                return;
            }
#elif REGML_DSI
            if (dsi_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h,
                                         u0, v0, u1, v1, tint, alpha_f, page_key)) {
                return;
            }
#else
            if (gx2::gx2_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h,
                                              u0, v0, u1, v1, tint, alpha, page_key)) {
                return;
            }
#endif
        }
    }
#endif
#if REGML_DSI
    const auto draw_x = x + (left - source_x) * sx;
    const auto draw_y = y + (top - source_y) * sy;
#endif
    if (!transform) {
        blit(canvas, cut, draw_x, draw_y, sx, sy, 0, color & 0xffffff,
             static_cast<double>(color >> 24) / 255);
        return;
    }
    if (canvas.gpu_target() && !(transform & rotate_mask)) {
        const bool mirror_x = (transform & mirror_mask) != 0;
        const bool flip_y = (transform & flip_mask) != 0;
        const double tile_w = (right - left) * sx;
        const double tile_h = (bottom - top) * sy;
        blit(canvas, cut, mirror_x ? draw_x + tile_w : draw_x, flip_y ? draw_y + tile_h : draw_y,
             mirror_x ? -sx : sx, flip_y ? -sy : sy, 0, color & 0xffffff,
             static_cast<double>(color >> 24) / 255);
        return;
    }

    double target_x = (draw_x - view_x_) * view_sx_ + port_x_;
    double target_y = (draw_y - view_y_) * view_sy_ + port_y_;
    double target_w = (right - left) * sx * view_sx_;
    double target_h = (bottom - top) * sy * view_sy_;
    bool mirror = (transform & mirror_mask) != 0;
    bool flip = (transform & flip_mask) != 0;
    if (target_w < 0) {
        target_x += target_w;
        target_w = -target_w;
        mirror = !mirror;
    }
    if (target_h < 0) {
        target_y += target_h;
        target_h = -target_h;
        flip = !flip;
    }
    const auto render_scale = canvas.render_scale();
    target_x *= render_scale;
    target_y *= render_scale;
    target_w *= render_scale;
    target_h *= render_scale;
    if (target_w <= 0 || target_h <= 0)
        return;

    const int dest_left =
        static_cast<int>(std::clamp(std::ceil(target_x - 0.5), 0.0, static_cast<double>(canvas.width())));
    const int dest_top =
        static_cast<int>(std::clamp(std::ceil(target_y - 0.5), 0.0, static_cast<double>(canvas.height())));
    const int dest_right = static_cast<int>(
        std::clamp(std::ceil(target_x + target_w - 0.5), 0.0, static_cast<double>(canvas.width())));
    const int dest_bottom = static_cast<int>(
        std::clamp(std::ceil(target_y + target_h - 0.5), 0.0, static_cast<double>(canvas.height())));
    if (dest_left >= dest_right || dest_top >= dest_bottom)
        return;

    int page_x = 0, page_y = 0;
    const auto &page = region_pixels(cut, page_x, page_y);
    if (page.pixels.empty())
        return;
    const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
    const double alpha = static_cast<double>(color >> 24) / 255;
    for (int dy = dest_top; dy < dest_bottom; ++dy) {
        for (int dx = dest_left; dx < dest_right; ++dx) {
            double u = (dx + 0.5 - target_x) / target_w;
            double v = (dy + 0.5 - target_y) / target_h;
            if (transform & rotate_mask) {
                const auto old_u = u;
                u = v;
                v = 1 - old_u;
            }
            if (flip)
                v = 1 - v;
            if (mirror)
                u = 1 - u;
            const int sample_x = left + static_cast<int>(u * (right - left));
            const int sample_y = top + static_cast<int>(v * (bottom - top));
            if (sample_x < left || sample_x >= right || sample_y < top || sample_y >= bottom)
                continue;
            const int pixel_x = page_x + (sample_x - left) * cut.w / cut.tw;
            const int pixel_y = page_y + (sample_y - top) * cut.h / cut.th;
            const auto rgba = page.pixels[static_cast<std::size_t>(pixel_y) * page.width + pixel_x];
            canvas.rgba_pixel_tinted(dx, dy, rgba, tint, alpha);
        }
    }
}
#if REGML_DSI
void GameAssets::dsi_tile_view_params(Canvas &canvas,
                                      std::int32_t &out_view_x_q8,
                                      std::int32_t &out_view_y_q8,
                                      std::int32_t &out_port_x_q8,
                                      std::int32_t &out_port_y_q8,
                                      std::int32_t &out_vsx_q16,
                                      std::int32_t &out_vsy_q16) const noexcept {
    const double scale = canvas.render_scale();
    out_view_x_q8 = static_cast<std::int32_t>(view_x_ * 256.0 + (view_x_ >= 0.0 ? 0.5 : -0.5));
    out_view_y_q8 = static_cast<std::int32_t>(view_y_ * 256.0 + (view_y_ >= 0.0 ? 0.5 : -0.5));
    out_port_x_q8 = static_cast<std::int32_t>(port_x_ * scale * 256.0 + (port_x_ >= 0.0 ? 0.5 : -0.5));
    out_port_y_q8 = static_cast<std::int32_t>(port_y_ * scale * 256.0 + (port_y_ >= 0.0 ? 0.5 : -0.5));
    out_vsx_q16 = static_cast<std::int32_t>(view_sx_ * scale * 65536.0 + 0.5);
    out_vsy_q16 = static_cast<std::int32_t>(view_sy_ * scale * 65536.0 + 0.5);
}

void GameAssets::get_dsi_view_params(Canvas &canvas,
                                     std::int32_t &vx_q8,
                                     std::int32_t &vy_q8,
                                     std::int32_t &px_q8,
                                     std::int32_t &py_q8,
                                     std::int32_t &sx_q16,
                                     std::int32_t &sy_q16,
                                     bool &unit_scale,
                                     std::uint32_t &cache_gen,
                                     std::uint32_t &evict_gen) const noexcept {
    dsi_tile_view_params(canvas, vx_q8, vy_q8, px_q8, py_q8, sx_q16, sy_q16);
    unit_scale = (sx_q16 == 65536 && sy_q16 == 65536);
    cache_gen = cache_generation_;
    evict_gen = g_dsi_evict_gen;
}

bool GameAssets::populate_dsi_tile_cache(Canvas &canvas,
                                         DsiTileCache &tc,
                                         int id,
                                         int source_x,
                                         int source_y,
                                         int width,
                                         int height,
                                         double sx,
                                         double sy,
                                         unsigned color,
                                         std::uint32_t tile_data) {
    constexpr std::uint32_t mirror_mask = 1U << 28;
    constexpr std::uint32_t flip_mask = 1U << 29;
    constexpr std::uint32_t rotate_mask = 1U << 30;
    const auto transform = tile_data & (mirror_mask | flip_mask | rotate_mask);
    if (tc.valid && tc.cache_gen == cache_generation_ && tc.evict_gen == g_dsi_evict_gen &&
        canvas.gpu_target()) {
        return true;
    }
    if (!canvas.gpu_target() || (transform & rotate_mask) || id < 0 ||
        static_cast<std::size_t>(id) >= backgrounds_.size() || !backgrounds_[static_cast<std::size_t>(id)] ||
        !background_regions_[static_cast<std::size_t>(id)] || (color >> 24) == 0 || sx == 0 || sy == 0) {
        return false;
    }
    const auto &r = *background_regions_[static_cast<std::size_t>(id)];
    if (r.page < 0 || static_cast<std::size_t>(r.page) >= pages_.size()) {
        return false;
    }
    const int left = std::max(source_x, r.tx), top = std::max(source_y, r.ty),
              right = std::min(source_x + width, r.tx + r.tw),
              bottom = std::min(source_y + height, r.ty + r.th);
    if (right <= left || bottom <= top) {
        return false;
    }
    const int cut_x = r.tw > 0 ? r.x + (left - r.tx) * r.w / r.tw : r.x + (left - r.tx);
    const int cut_y = r.th > 0 ? r.y + (top - r.ty) * r.h / r.th : r.y + (top - r.ty);
    const int cut_w = r.tw > 0 ? std::max(1, (right - left) * r.w / r.tw) : (right - left);
    const int cut_h = r.th > 0 ? std::max(1, (bottom - top) * r.h / r.th) : (bottom - top);
    const int page_w = pages_[static_cast<std::size_t>(r.page)].width;
    const int page_h = pages_[static_cast<std::size_t>(r.page)].height;
    const bool allow_cut_cache =
        cut_w > 0 && cut_h > 0 &&
        ((cut_w <= 256 && cut_h <= 256) ||
         ((page_w > 512 || page_h > 512) && cut_w <= 512 && cut_h <= 512));
    if (!allow_cut_cache) {
        return false;
    }
    const std::uint64_t cut_key =
        (static_cast<std::uint64_t>(cache_generation_) << 56) | 0x0040000000000000ULL |
        (static_cast<std::uint64_t>(r.page) << 40) |
        (static_cast<std::uint64_t>(cut_x & 0x3FF) << 30) |
        (static_cast<std::uint64_t>(cut_y & 0x3FF) << 20) |
        (static_cast<std::uint64_t>(cut_w & 0x3FF) << 10) |
        static_cast<std::uint64_t>(cut_h & 0x3FF);
    DsiTexHandle th = dsi_gpu_resolve_cached_image(cut_key);
    if (th.gl_id <= 0) {
        if (read_dsi_texpack_region_rgb5a1(r.page, cut_x, cut_y, cut_w, cut_h, dsi_sub_pixels_u16_)) {
            dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, cut_w, cut_h, cut_key);
        } else {
            const auto &page = load_page(r.page);
            if (!page.pixels.empty() && page.width > 0 && page.height > 0) {
                dsi_gpu_preload_image(page.pixels, page.width, cut_x, cut_y, cut_w, cut_h, cut_key);
            }
        }
        th = dsi_gpu_resolve_cached_image(cut_key);
    }
    if (th.gl_id <= 0) {
        return false;
    }
    std::int16_t s0 = 0, t0 = 0;
    std::int16_t s1 = static_cast<std::int16_t>(th.used_w << 4);
    std::int16_t t1 = static_cast<std::int16_t>(th.used_h << 4);
    if (transform & mirror_mask) std::swap(s0, s1);
    if (transform & flip_mask) std::swap(t0, t1);
    const unsigned rgb = color & 0xffffffU;
    tc.gl_id = th.gl_id;
    tc.s0 = s0; tc.t0 = t0; tc.s1 = s1; tc.t1 = t1;
    tc.dx_off_q8 = static_cast<std::int32_t>(static_cast<double>(left - source_x) * sx * 256.0);
    tc.dy_off_q8 = static_cast<std::int32_t>(static_cast<double>(top - source_y) * sy * 256.0);
    tc.dw_q8 = static_cast<std::int32_t>(static_cast<double>(right - left) * sx * 256.0);
    tc.dh_q8 = static_cast<std::int32_t>(static_cast<double>(bottom - top) * sy * 256.0);
    tc.tint = ((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff);
    tc.a8 = static_cast<std::uint8_t>(color >> 24);
    tc.cache_gen = cache_generation_;
    tc.evict_gen = dsi_gpu_evict_generation();
    tc.memo.valid = 0;
    tc.valid = 1;
    return true;
}

bool GameAssets::build_dsi_static_tile_quad(Canvas &canvas,
                                            DsiTileCache &tc,
                                            int id,
                                            int source_x,
                                            int source_y,
                                            int width,
                                            int height,
                                            float x,
                                            float y,
                                            double sx,
                                            double sy,
                                            unsigned color,
                                            std::uint32_t tile_data,
                                            DsiStaticTileQuad &out_quad) {
    constexpr std::uint32_t rotate_mask = 1U << 30;
    if ((tile_data & rotate_mask) != 0u ||
        !populate_dsi_tile_cache(canvas, tc, id, source_x, source_y, width, height, sx, sy, color, tile_data)) {
        return false;
    }
    const std::int32_t rx_q8 =
        static_cast<std::int32_t>(x * 256.0f + (x >= 0.0f ? 0.5f : -0.5f)) + tc.dx_off_q8;
    const std::int32_t ry_q8 =
        static_cast<std::int32_t>(y * 256.0f + (y >= 0.0f ? 0.5f : -0.5f)) + tc.dy_off_q8;
    out_quad = {tc.gl_id, rx_q8, ry_q8, tc.dw_q8, tc.dh_q8,
                tc.s0, tc.t0, tc.s1, tc.t1, tc.tint, tc.a8};
    return true;
}

[[gnu::section(".twl"), gnu::optimize("O3"), gnu::target("arm"), gnu::hot]]
void GameAssets::draw_tile_dsi_cached(Canvas &canvas,
                                      DsiTileCache &tc,
                                      int id,
                                      int source_x,
                                      int source_y,
                                      int width,
                                      int height,
                                      float x,
                                      float y,
                                      double sx,
                                      double sy,
                                      unsigned color,
                                      std::uint32_t tile_data) {
    if (populate_dsi_tile_cache(canvas, tc, id, source_x, source_y, width, height, sx, sy, color, tile_data)) {
        static dsi::draw::ViewCache s_tile_vc{};
        dsi::draw::sync_view(s_tile_vc, view_gen_, canvas.render_scale(),
                             view_x_, view_y_, port_x_, port_y_, view_sx_, view_sy_);
        dsi::draw::emit_quad_cached_f(s_tile_vc, tc.memo, x, y,
                                      tc.dx_off_q8, tc.dy_off_q8, tc.dw_q8, tc.dh_q8,
                                      tc.gl_id, tc.s0, tc.t0, tc.s1, tc.t1, tc.tint, tc.a8);
        return;
    }
    draw_tile(canvas, id, source_x, source_y, width, height,
              static_cast<double>(x), static_cast<double>(y), sx, sy, color, tile_data);
}
#endif
#if REGML_DSI
static std::uint64_t s_dsi_tc_cur_view[6] = {};
static std::uint64_t s_dsi_tc_saved_view[6] = {};
#endif
void GameAssets::view(double x, double y, double sx, double sy, double px, double py) {
    if (!std::isfinite(x + y + sx + sy + px + py))
        throw Error(ErrorKind::vm, "nonfinite view transform");
    view_x_ = x;
    view_y_ = y;
    view_sx_ = sx;
    view_sy_ = sy;
    port_x_ = px;
    port_y_ = py;
#if REGML_DSI
    ++view_gen_;
    s_dsi_tc_cur_view[0] = regml::bit_cast<std::uint64_t>(x);
    s_dsi_tc_cur_view[1] = regml::bit_cast<std::uint64_t>(y);
    s_dsi_tc_cur_view[2] = regml::bit_cast<std::uint64_t>(sx);
    s_dsi_tc_cur_view[3] = regml::bit_cast<std::uint64_t>(sy);
    s_dsi_tc_cur_view[4] = regml::bit_cast<std::uint64_t>(px);
    s_dsi_tc_cur_view[5] = regml::bit_cast<std::uint64_t>(py);
    view_line_scale_ = (sx == sy) ? std::fabs(sx) : std::sqrt(std::fabs(sx * sy));
#endif
}
std::array<double, 2> GameAssets::transform_point(double x, double y) const noexcept {
    return {(x - view_x_) * view_sx_ + port_x_, (y - view_y_) * view_sy_ + port_y_};
}
void GameAssets::draw_circle(Canvas &canvas, double x, double y, double radius, bool outline) const {
    const auto center = transform_point(x, y);
    const double center_x = center[0], center_y = center[1];
    const double radius_x = std::fabs(radius * view_sx_);
    const double radius_y = std::fabs(radius * view_sy_);
    if (std::fabs(radius_x - radius_y) <= 1e-9)
        canvas.circle(center_x, center_y, radius_x, outline);
    else
        canvas.ellipse(center_x - radius_x, center_y - radius_y, center_x + radius_x, center_y + radius_y,
                       outline);
}
void GameAssets::draw_line(Canvas &canvas, double x1, double y1, double x2, double y2, double width) const {
    const auto start = transform_point(x1, y1), end = transform_point(x2, y2);
#if REGML_DSI
    const double scale = view_line_scale_;
#else
    const double scale = std::sqrt(std::fabs(view_sx_ * view_sy_));
#endif
    canvas.line(start[0], start[1], end[0], end[1], width * scale);
}
void GameAssets::draw_triangle(
    Canvas &canvas, double x1, double y1, double x2, double y2, double x3, double y3, bool outline) const {
    const auto first = transform_point(x1, y1), second = transform_point(x2, y2),
               third = transform_point(x3, y3);
    canvas.triangle(first[0], first[1], second[0], second[1], third[0], third[1], outline);
}
void GameAssets::draw_ellipse(
    Canvas &canvas, double x1, double y1, double x2, double y2, bool outline) const {
    const auto first = transform_point(x1, y1), second = transform_point(x2, y2);
    canvas.ellipse(first[0], first[1], second[0], second[1], outline);
}
void GameAssets::draw_round_rectangle(Canvas &canvas,
                                      double x1,
                                      double y1,
                                      double x2,
                                      double y2,
                                      double radius_x,
                                      double radius_y,
                                      bool outline) const {
    const auto first = transform_point(x1, y1), second = transform_point(x2, y2);
    canvas.round_rectangle(first[0], first[1], second[0], second[1], std::fabs(radius_x * view_sx_),
                           std::fabs(radius_y * view_sy_), outline);
}
void GameAssets::rectangle(Canvas &canvas, double x1, double y1, double x2, double y2, bool outline) const {
    canvas.rectangle((x1 - view_x_) * view_sx_ + port_x_, (y1 - view_y_) * view_sy_ + port_y_,
                     (x2 + 1 - view_x_) * view_sx_ + port_x_, (y2 + 1 - view_y_) * view_sy_ + port_y_,
                     outline);
}
const GameAssets::Page &GameAssets::region_pixels(const Region &r, int &source_x, int &source_y) {
    source_x = r.x;
    source_y = r.y;
    constexpr std::size_t budget = region_cache_limit_;
    const auto bytes = static_cast<std::size_t>(r.w) * static_cast<std::size_t>(r.h) * sizeof(std::uint32_t);
    const std::array<int, 5> key{r.page, r.x, r.y, r.w, r.h};
    if constexpr (page_cache_limit_ != 0) {
        if (scratch_region_valid_ && scratch_region_key_ == key && !scratch_region_.pixels.empty()) {
            source_x = source_y = 0;
            return scratch_region_;
        }
        if (const auto found = region_cache_.find(key); found != region_cache_.end()) {
            found->second.last_used = ++page_cache_clock_;
            source_x = source_y = 0;
            return found->second;
        }
    }
#if REGML_LOW_MEMORY
    while (region_cache_bytes_ + bytes > budget && !region_cache_.empty()) {
        const auto oldest = std::min_element(region_cache_.begin(), region_cache_.end(),
                                             [](const auto &left, const auto &right) {
                                                 return left.second.last_used < right.second.last_used;
                                             });
        region_cache_bytes_ -= oldest->second.pixels.capacity() * sizeof(std::uint32_t);
        region_cache_.erase(oldest);
    }
    Page cropped;
    cropped.width = r.w;
    cropped.height = r.h;
    cropped.last_used = ++page_cache_clock_;
    const auto &page = pages_.at(static_cast<std::size_t>(r.page));
    try {
        if (page.format == TextureFormat::png && page.external_file.empty()) {
            if (!scratch_region_.pixels.empty())
                release_scratch_region();
            cropped.pixels = read_png_region(package_, page.png, r.x, r.y, r.w, r.h);
        } else {
            const auto &source = load_page(r.page);
            if (r.x < 0 || r.y < 0 || r.w < 0 || r.h < 0 || r.x + r.w > source.width || r.y + r.h > source.height)
                throw Error(ErrorKind::malformed, "texture region outside page");
            if (source.pixels.empty())
                return source;
            cropped.pixels.resize(static_cast<std::size_t>(r.w) * r.h);
            for (int row = 0; row < r.h; ++row)
                std::copy_n(source.pixels.begin() + static_cast<std::ptrdiff_t>(r.y + row) * source.width + r.x,
                            r.w, cropped.pixels.begin() + static_cast<std::ptrdiff_t>(row) * r.w);
        }
    } catch (const std::bad_alloc &) {
        evict_cpu_caches();
        try {
            if (page.format == TextureFormat::png && page.external_file.empty()) {
                cropped.pixels = read_png_region(package_, page.png, r.x, r.y, r.w, r.h);
            } else {
                const auto &source = load_page(r.page);
                if (source.pixels.empty())
                    return source;
                cropped.pixels.resize(static_cast<std::size_t>(r.w) * r.h);
                for (int row = 0; row < r.h; ++row)
                    std::copy_n(source.pixels.begin() + static_cast<std::ptrdiff_t>(r.y + row) * source.width +
                                    r.x,
                                r.w, cropped.pixels.begin() + static_cast<std::ptrdiff_t>(row) * r.w);
            }
        } catch (const std::bad_alloc &) {
            evict_cpu_caches();
            return scratch_region_;
        }
    }
    source_x = source_y = 0;
    if (bytes <= budget) {
        auto [entry, inserted] = region_cache_.emplace(key, std::move(cropped));
        region_cache_bytes_ += entry->second.pixels.capacity() * sizeof(std::uint32_t);
        return entry->second;
    }
    scratch_region_ = std::move(cropped);
    scratch_region_key_ = key;
    scratch_region_valid_ = true;
    return scratch_region_;
#else
    const auto &source = load_page(r.page);
    if (r.x < 0 || r.y < 0 || r.w < 0 || r.h < 0 || r.x + r.w > source.width || r.y + r.h > source.height)
        throw Error(ErrorKind::malformed, "texture region outside page");
    if constexpr (page_cache_limit_ != 0) {
        if (bytes <= budget) {
            Page cached;
            cached.width = r.w;
            cached.height = r.h;
            cached.last_used = ++page_cache_clock_;
            cached.pixels.resize(bytes / sizeof(std::uint32_t));
            for (int row = 0; row < r.h; ++row)
                std::copy_n(source.pixels.begin() + static_cast<std::ptrdiff_t>(r.y + row) * source.width +
                                r.x,
                            r.w, cached.pixels.begin() + static_cast<std::ptrdiff_t>(row) * r.w);
            const auto allocation_bytes = cached.pixels.capacity() * sizeof(std::uint32_t);
            while (region_cache_bytes_ + allocation_bytes > budget && !region_cache_.empty()) {
                const auto oldest = std::min_element(
                    region_cache_.begin(), region_cache_.end(), [](const auto &left, const auto &right) {
                        return left.second.last_used < right.second.last_used;
                    });
                region_cache_bytes_ -= oldest->second.pixels.capacity() * sizeof(std::uint32_t);
                region_cache_.erase(oldest);
            }
            if (region_cache_bytes_ + allocation_bytes <= budget) {
                auto [it, inserted] = region_cache_.emplace(key, std::move(cached));
                region_cache_bytes_ += allocation_bytes;
                source_x = source_y = 0;
                return it->second;
            }
        }
    }
    return source;
#endif
}
void GameAssets::blit(Canvas &canvas,
                      const Region &r,
                      double x,
                      double y,
                      double sx,
                      double sy,
                      double angle,
                      unsigned color,
                      double alpha) {
#if REGML_DSI
    if (canvas.gpu_target()) {
        if (sx == 0 || sy == 0 || r.w == 0 || r.h == 0 || alpha <= 0 || view_sx_ == 0 || view_sy_ == 0)
            return;
        const float f_scale = static_cast<float>(canvas.render_scale());
        const float f_vsx = static_cast<float>(view_sx_);
        const float f_vsy = static_cast<float>(view_sy_);
        const float fx = ((static_cast<float>(x) - static_cast<float>(view_x_)) * f_vsx +
                          static_cast<float>(port_x_)) *
                         f_scale;
        const float fy = ((static_cast<float>(y) - static_cast<float>(view_y_)) * f_vsy +
                          static_cast<float>(port_y_)) *
                         f_scale;
        const float fsx = static_cast<float>(sx) * f_vsx * f_scale;
        const float fsy = static_cast<float>(sy) * f_vsy * f_scale;
        const float fw = static_cast<float>(r.tw) * fsx;
        const float fh = static_cast<float>(r.th) * fsy;
        const float fcw = static_cast<float>(canvas.width());
        const float fch = static_cast<float>(canvas.height());
        if (angle == 0.0) {
            const float right = fx + fw, bottom = fy + fh;
            if (std::max(fx, right) <= 0.0f || std::max(fy, bottom) <= 0.0f ||
                std::min(fx, right) >= fcw || std::min(fy, bottom) >= fch)
                return;
        } else {
            float cs = 0.0f, sn = 0.0f;
            dsi_gpu_sincos_deg(static_cast<float>(angle), cs, sn);
            const float w_cs = fw * cs, w_sn = fw * sn;
            const float h_cs = fh * cs, h_sn = fh * sn;
            const float xx[] = {fx, fx + w_cs, fx + h_sn, fx + w_cs + h_sn};
            const float yy[] = {fy, fy - w_sn, fy + h_cs, fy - w_sn + h_cs};
            if (*std::max_element(xx, xx + 4) <= 0.0f || *std::max_element(yy, yy + 4) <= 0.0f ||
                *std::min_element(xx, xx + 4) >= fcw || *std::min_element(yy, yy + 4) >= fch)
                return;
        }
        const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
        const auto key = image_cache_key(r);
        if (dsi_gpu_cached_image(r.w, r.h, fx, fy, fw, fh, angle, tint, alpha, key))
            return;
        auto blit_dsi_miss = [this, &r, fx, fy, fw, fh, angle, tint, alpha, key]() __attribute__((noinline, cold)) {
            const auto _bt0 = dsi_timer_ticks();
            int tex_w = r.w, tex_h = r.h;
            const bool _tp_ok = read_dsi_texpack_region_rgb5a1(r.page, r.x, r.y, r.w, r.h, dsi_sub_pixels_u16_, &tex_w, &tex_h);
            const auto _bt1 = dsi_timer_ticks();
            (void)_bt0;
            if (_tp_ok) {
                dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, tex_w, tex_h, key);
                (void)dsi_gpu_cached_image(r.w, r.h, fx, fy, fw, fh, angle, tint, alpha, key);
                return;
            }
            if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
                const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                      (static_cast<std::uint32_t>(r.page) + 1U);
                int page_w = 0, page_h = 0;
                if (ensure_dsi_gpu_page(r.page, page_key, page_w, page_h) && page_w > 0 && page_h > 0) {
                    const float inv_w = 1.0f / static_cast<float>(page_w);
                    const float inv_h = 1.0f / static_cast<float>(page_h);
                    const float u0 = static_cast<float>(r.x) * inv_w;
                    const float v0 = static_cast<float>(r.y) * inv_h;
                    const float u1 = static_cast<float>(r.x + r.w) * inv_w;
                    const float v1 = static_cast<float>(r.y + r.h) * inv_h;
                    if (dsi_gpu_cached_sub_image(fx, fy, fw, fh,
                                                 u0, v0, u1, v1, tint, alpha, page_key, angle)) {
                        return;
                    }
                }
            }
            int source_x = 0, source_y = 0;
            const auto &page = region_pixels(r, source_x, source_y);
            if (!page.pixels.empty()) {
                dsi_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, fx, fy, fw, fh,
                              angle, tint, alpha, key);
                if (&page == &scratch_region_)
                    release_scratch_region();
            }
            const auto _bt3 = dsi_timer_ticks();
            (void)_bt1;
            (void)_bt3;
        };
        blit_dsi_miss();
        return;
    }
#endif
    const double render_scale = canvas.render_scale();
    x = ((x - view_x_) * view_sx_ + port_x_) * render_scale;
    y = ((y - view_y_) * view_sy_ + port_y_) * render_scale;
    sx *= view_sx_ * render_scale;
    sy *= view_sy_ * render_scale;
#if !REGML_DSI
    if (!std::isfinite(x + y + sx + sy + angle + alpha))
        throw Error(ErrorKind::vm, "nonfinite sprite transform");
#endif
    if (sx == 0 || sy == 0 || r.w == 0 || r.h == 0 || alpha <= 0)
        return;
    int source_x = 0, source_y = 0;
    const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
#if REGML_WII || REGML_GLMODERN || REGML_GX2
    if (canvas.gpu_target()) {
        const double w = r.tw * sx, h = r.th * sy;
        const double cw = canvas.width(), ch = canvas.height();
        if (angle == 0) {
            const double right = x + w, bottom = y + h;
            if (std::max(x, right) <= 0 || std::max(y, bottom) <= 0 || std::min(x, right) >= cw ||
                std::min(y, bottom) >= ch)
                return;
        } else {
            const double radians = angle * 3.141592653589793 / 180.0;
            const double cs = std::cos(radians), sn = std::sin(radians);
            const double w_cs = w * cs, w_sn = w * sn;
            const double h_cs = h * cs, h_sn = h * sn;
            const double xx[] = {x, x + w_cs, x + h_sn, x + w_cs + h_sn};
            const double yy[] = {y, y - w_sn, y + h_cs, y - w_sn + h_cs};
            if (*std::max_element(xx, xx + 4) <= 0 || *std::max_element(yy, yy + 4) <= 0 ||
                *std::min_element(xx, xx + 4) >= cw ||
                *std::min_element(yy, yy + 4) >= ch)
                return;
        }
        const auto key = image_cache_key(r);
#if REGML_WII
        if (wii_gpu_cached_image(r.w, r.h, x, y, r.tw * sx, r.th * sy, angle, tint, alpha, key))
            return;
        if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
            const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                  (static_cast<std::uint32_t>(r.page) + 1U);
            int page_w = 0, page_h = 0;
            if (ensure_wii_gpu_page(r.page, page_key, page_w, page_h) && page_w > 0 && page_h > 0) {
                const float inv_w = 1.0f / static_cast<float>(page_w);
                const float inv_h = 1.0f / static_cast<float>(page_h);
                const float u0 = static_cast<float>(r.x) * inv_w;
                const float v0 = static_cast<float>(r.y) * inv_h;
                const float u1 = static_cast<float>(r.x + r.w) * inv_w;
                const float v1 = static_cast<float>(r.y + r.h) * inv_h;
                if (wii_gpu_cached_sub_image(x, y, r.tw * sx, r.th * sy,
                                             u0, v0, u1, v1, tint, alpha, page_key, angle)) {
                    return;
                }
            }
        }
        const auto &page = region_pixels(r, source_x, source_y);
        if (!page.pixels.empty()) {
            wii_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, x, y, r.tw * sx, r.th * sy,
                          angle, tint, alpha, key);
            if (&page == &scratch_region_)
                release_scratch_region();
        }
#elif REGML_DSI
        if (dsi_gpu_cached_image(r.w, r.h, x, y, w, h, angle, tint, alpha, key))
            return;
        {
            if (read_dsi_texpack_region_rgb5a1(r.page, r.x, r.y, r.w, r.h, dsi_sub_pixels_u16_)) {
                dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, r.w, r.h, key);
                (void)dsi_gpu_cached_image(r.w, r.h, x, y, w, h, angle, tint, alpha, key);
                return;
            }
        }
        if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
            const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                  (static_cast<std::uint32_t>(r.page) + 1U);
            int page_w = 0, page_h = 0;
            if (ensure_dsi_gpu_page(r.page, page_key, page_w, page_h) && page_w > 0 && page_h > 0) {
                const float inv_w = 1.0f / static_cast<float>(page_w);
                const float inv_h = 1.0f / static_cast<float>(page_h);
                const float u0 = static_cast<float>(r.x) * inv_w;
                const float v0 = static_cast<float>(r.y) * inv_h;
                const float u1 = static_cast<float>(r.x + r.w) * inv_w;
                const float v1 = static_cast<float>(r.y + r.h) * inv_h;
                if (dsi_gpu_cached_sub_image(x, y, r.tw * sx, r.th * sy,
                                             u0, v0, u1, v1, tint, alpha, page_key, angle)) {
                    return;
                }
            }
        }
        const auto &page = region_pixels(r, source_x, source_y);
        if (!page.pixels.empty()) {
            dsi_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, x, y, r.tw * sx, r.th * sy,
                          angle, tint, alpha, key);
            if (&page == &scratch_region_)
                release_scratch_region();
        }
#elif REGML_GLMODERN
        if (glmodern::gl_gpu_cached_image(r.w, r.h, x, y, r.tw * sx, r.th * sy, angle, tint, alpha, key))
            return;
        const auto &page = region_pixels(r, source_x, source_y);
        glmodern::gl_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, x, y, r.tw * sx, r.th * sy,
                              angle, tint, alpha, key);
#elif REGML_GX2
        if (gx2::gx2_gpu_cached_image(r.w, r.h, x, y, r.tw * sx, r.th * sy, angle, tint, alpha, key))
            return;
        if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
            const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                  (static_cast<std::uint32_t>(r.page) + 1U);
            int page_w = 0, page_h = 0;
            bool cached = gx2::gx2_gpu_has_cached_image(page_key) && page_dimensions(r.page, page_w, page_h);
            if (!cached) {
                const auto &page = load_page(r.page);
                page_w = page.width;
                page_h = page.height;
                if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                    gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
                    cached = gx2::gx2_gpu_has_cached_image(page_key);
                }
            }
            if (page_w > 0 && page_h > 0 && cached) {
                const float inv_w = 1.0f / static_cast<float>(page_w);
                const float inv_h = 1.0f / static_cast<float>(page_h);
                const float u0 = static_cast<float>(r.x) * inv_w;
                const float v0 = static_cast<float>(r.y) * inv_h;
                const float u1 = static_cast<float>(r.x + r.w) * inv_w;
                const float v1 = static_cast<float>(r.y + r.h) * inv_h;
                if (gx2::gx2_gpu_cached_sub_image(x, y, r.tw * sx, r.th * sy,
                                                  u0, v0, u1, v1, tint, alpha, page_key, angle)) {
                    return;
                }
            }
        }
        const auto &page = region_pixels(r, source_x, source_y);
        if (!page.pixels.empty()) {
            gx2::gx2_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, x, y, r.tw * sx, r.th * sy,
                               angle, tint, alpha, key);
        }
#endif
        return;
    }
#endif
    const auto &page = region_pixels(r, source_x, source_y);
    if (page.pixels.empty())
        return;
#if REGML_240P
    if (canvas.render_scale() < 1 && (std::fabs(sx) * r.tw < r.w || std::fabs(sy) * r.th < r.h)) {
        const double rad = angle * 3.141592653589793 / 180, cs = std::cos(rad), sn = std::sin(rad);
        const double w = r.tw * sx, h = r.th * sy;
        const double xx[] = {x, x + w * cs, x + h * sn, x + w * cs + h * sn};
        const double yy[] = {y, y - w * sn, y + h * cs, y - w * sn + h * cs};
        const int left = static_cast<int>(
            std::clamp(std::floor(*std::min_element(xx, xx + 4)), 0.0, double(canvas.width())));
        const int right = static_cast<int>(
            std::clamp(std::ceil(*std::max_element(xx, xx + 4)), 0.0, double(canvas.width())));
        const int top = static_cast<int>(
            std::clamp(std::floor(*std::min_element(yy, yy + 4)), 0.0, double(canvas.height())));
        const int bottom = static_cast<int>(
            std::clamp(std::ceil(*std::max_element(yy, yy + 4)), 0.0, double(canvas.height())));
        for (int dy = top; dy < bottom; ++dy)
            for (int dx = left; dx < right; ++dx) {
                const double px = dx + 0.5 - x, py = dy + 0.5 - y;
                const double tx = (px * cs - py * sn) / sx, ty = (px * sn + py * cs) / sy;

                const double u = tx * r.w / r.tw - 0.5, v = ty * r.h / r.th - 0.5;
                const int ix = static_cast<int>(std::floor(u)), iy = static_cast<int>(std::floor(v));
                const double fx = u - ix, fy = v - iy;
                std::uint32_t rgba = 0;
                unsigned best = 0;
                for (int yy = 0; yy < 2; ++yy)
                    for (int xx = 0; xx < 2; ++xx) {
                        const int ux = ix + xx, uy = iy + yy;
                        if (ux < 0 || uy < 0 || ux >= r.w || uy >= r.h)
                            continue;
                        const double weight = (xx ? fx : 1 - fx) * (yy ? fy : 1 - fy);
                        if (weight <= 0)
                            continue;
                        const auto p =
                            page.pixels[static_cast<std::size_t>(source_y + uy) * page.width + source_x + ux];
                        // use an actual source color; pick visible strokes over blank or dark pixels
                        const unsigned score = (p >> 24) * (1 + (p >> 16 & 255) + (p >> 8 & 255) + (p & 255));
                        if (score > best) {
                            best = score;
                            rgba = p;
                        }
                    }
                if (!best)
                    continue;
                canvas.rgba_pixel_tinted(dx, dy, rgba, tint, alpha);
            }
        return;
    }
#endif
    // Tiny solid sprites (for example a 4x4 fade pixel stretched over the
    // screen) do not need a source-coordinate map or one span per source run.
    // Cache this property per texture region and send one blended span per row.
    const auto solid_pixel_limit = std::size_t{64};
    const auto region_pixels_count = static_cast<std::size_t>(r.w) * static_cast<std::size_t>(r.h);
    if (angle == 0 && !canvas.pixel_shader_active() && r.w > 0 && r.h > 0 &&
        region_pixels_count <= solid_pixel_limit && r.tx == 0 && r.ty == 0 && r.tw == r.w && r.th == r.h) {
        if (r.solid_mode < 0) {
            const auto first = page.pixels[static_cast<std::size_t>(source_y) * page.width + source_x];
            bool solid = true;
            for (std::size_t index = 1; index < region_pixels_count; ++index) {
                const auto y = index / static_cast<std::size_t>(r.w);
                const auto x = index % static_cast<std::size_t>(r.w);
                if (page.pixels[(static_cast<std::size_t>(source_y) + y) * page.width +
                                static_cast<std::size_t>(source_x) + x] != first) {
                    solid = false;
                    break;
                }
            }
            r.solid_rgba = first;
            r.solid_mode = solid ? 1 : 0;
            if (solid && tint == 0xffffff && r.alpha_mode < 0) {
                const auto source_alpha = first >> 24;
                r.alpha_mode = source_alpha == 255 ? 2 : source_alpha == 0 ? 1 : 0;
            }
        }
        if (r.solid_mode == 1) {
            const double w = r.tw * sx, h = r.th * sy;
            const double x_begin = sx > 0 ? std::ceil(x - 0.5) : std::floor(x + w - 0.5) + 1;
            const double x_end = sx > 0 ? std::ceil(x + w - 0.5) : std::floor(x - 0.5) + 1;
            const double y_begin = sy > 0 ? std::ceil(y - 0.5) : std::floor(y + h - 0.5) + 1;
            const double y_end = sy > 0 ? std::ceil(y + h - 0.5) : std::floor(y - 0.5) + 1;
            const int left = static_cast<int>(std::clamp(x_begin, 0.0, static_cast<double>(canvas.width())));
            const int top = static_cast<int>(std::clamp(y_begin, 0.0, static_cast<double>(canvas.height())));
            const int right = static_cast<int>(std::clamp(x_end, 0.0, static_cast<double>(canvas.width())));
            const int bottom = static_cast<int>(std::clamp(y_end, 0.0, static_cast<double>(canvas.height())));
            for (int row = top; row < bottom; ++row)
                canvas.rgba_span(left, row, right - left, r.solid_rgba, tint, alpha);
            return;
        }
    }
    std::int8_t source_alpha_mode = 0;
    if (tint == 0xffffff) {
        if (r.alpha_mode < 0) {
            r.alpha_mode = 2;
            for (int row = 0; row < r.h && r.alpha_mode != 0; ++row) {
                const auto at =
                    static_cast<std::size_t>(source_y + row) * static_cast<std::size_t>(page.width) +
                    static_cast<std::size_t>(source_x);
                for (int column = 0; column < r.w; ++column) {
                    const auto pixel_alpha = page.pixels[at + static_cast<std::size_t>(column)] >> 24;
                    if (pixel_alpha == 0)
                        r.alpha_mode = 1;
                    else if (pixel_alpha != 255) {
                        r.alpha_mode = 0;
                        break;
                    }
                }
            }
        }
        source_alpha_mode = r.alpha_mode;
    }
    if (angle == 0 && sx == 1 && sy == 1 && r.tw == r.w && r.th == r.h) {
        const auto left = std::clamp(std::ceil(x - 0.5), 0.0, static_cast<double>(canvas.width()));
        const auto top = std::clamp(std::ceil(y - 0.5), 0.0, static_cast<double>(canvas.height()));
        const auto right = std::clamp(std::ceil(x + r.tw - 0.5), 0.0, static_cast<double>(canvas.width()));
        const auto bottom = std::clamp(std::ceil(y + r.th - 0.5), 0.0, static_cast<double>(canvas.height()));
        const int dx = static_cast<int>(left), dy = static_cast<int>(top);
        const int width = static_cast<int>(right) - dx, height = static_cast<int>(bottom) - dy;
        if (width <= 0 || height <= 0)
            return;
        const int crop_x = static_cast<int>(std::floor(dx + 0.5 - x));
        const int crop_y = static_cast<int>(std::floor(dy + 0.5 - y));
        canvas.blit_rgba(page.pixels, page.width, source_x + crop_x, source_y + crop_y, dx, dy, width, height,
                         tint, alpha, source_alpha_mode);
        return;
    }
    if (angle == 0) {
        const double w = r.tw * sx, h = r.th * sy;
        // the flipped axis starts at the origin edge and stops before the far edge
        const double x_begin = sx > 0 ? std::ceil(x - 0.5) : std::floor(x + w - 0.5) + 1;
        const double x_end = sx > 0 ? std::ceil(x + w - 0.5) : std::floor(x - 0.5) + 1;
        const double y_begin = sy > 0 ? std::ceil(y - 0.5) : std::floor(y + h - 0.5) + 1;
        const double y_end = sy > 0 ? std::ceil(y + h - 0.5) : std::floor(y - 0.5) + 1;
        const int left = static_cast<int>(std::clamp(x_begin, 0.0, static_cast<double>(canvas.width())));
        const int top = static_cast<int>(std::clamp(y_begin, 0.0, static_cast<double>(canvas.height())));
        const int right = static_cast<int>(std::clamp(x_end, 0.0, static_cast<double>(canvas.width())));
        const int bottom = static_cast<int>(std::clamp(y_end, 0.0, static_cast<double>(canvas.height())));
        if (left >= right || top >= bottom)
            return;
        const auto sample_width = static_cast<std::size_t>(right - left);
        const auto sample_height = static_cast<std::size_t>(bottom - top);
        if (scaled_x_.size() < sample_width)
            scaled_x_.resize(sample_width);
        if (scaled_y_.size() < sample_height)
            scaled_y_.resize(sample_height);
        for (int dx = left; dx < right; ++dx) {
            const double tx = (dx + 0.5 - x) / sx;
            scaled_x_[static_cast<std::size_t>(dx - left)] =
                std::clamp(source_x + static_cast<int>(tx * r.w / r.tw), 0, page.width - 1);
        }
        for (int dy = top; dy < bottom; ++dy) {
            const double ty = (dy + 0.5 - y) / sy;
            scaled_y_[static_cast<std::size_t>(dy - top)] =
                std::clamp(source_y + static_cast<int>(ty * r.h / r.th), 0, page.height - 1);
        }
        if (tint == 0xffffff && source_alpha_mode == 2 &&
            canvas.blit_rgba_scaled_opaque(
                page.pixels, page.width, std::span<const int>(scaled_x_.data(), sample_width),
                std::span<const int>(scaled_y_.data(), sample_height), left, top, alpha))
            return;
        if (tint == 0xffffff && alpha == 1 && source_alpha_mode == 1 &&
            canvas.blit_rgba_scaled_binary_alpha(
                page.pixels, page.width, std::span<const int>(scaled_x_.data(), sample_width),
                std::span<const int>(scaled_y_.data(), sample_height), left, top))
            return;
        // Inspect the actual nearest-neighbor map: atlas trim ratios can change
        // the repeat count. Short runs stay in the four-pixel compositor;
        // longer runs reuse one transformed source color across the span.
        const auto source_x_map = std::span<const int>(scaled_x_.data(), sample_width);
        const bool repeated_x =
            std::adjacent_find(source_x_map.begin(), source_x_map.end()) != source_x_map.end();
        const bool pixel_shader_active = canvas.pixel_shader_active();
        if (repeated_x && !pixel_shader_active) {
            scaled_runs_.clear();
            for (int dx = left; dx < right;) {
                const int ux = scaled_x_[static_cast<std::size_t>(dx - left)];
                int end = dx + 1;
                while (end < right && scaled_x_[static_cast<std::size_t>(end - left)] == ux)
                    ++end;
                scaled_runs_.push_back({dx - left, end - dx, ux});
                dx = end;
            }
        }
        const bool spans = !pixel_shader_active && repeated_x && scaled_runs_.size() <= sample_width / 4;
        if (!spans && canvas.blit_rgba_scaled_tinted(page.pixels, page.width, source_x_map,
                                                     std::span<const int>(scaled_y_.data(), sample_height),
                                                     left, top, tint, alpha))
            return;
        int previous_source_y = -1;
        const double opacity = std::clamp(alpha, 0.0, 1.0);
        for (int dy = top; dy < bottom; ++dy) {
            const int uy = scaled_y_[static_cast<std::size_t>(dy - top)];
            const auto row = static_cast<std::size_t>(uy) * static_cast<std::size_t>(page.width);
            if (spans) {
                if (uy != previous_source_y) {
                    for (auto &run : scaled_runs_) {
                        const auto pixel = page.pixels[row + static_cast<std::size_t>(run.source_x)];
                        const unsigned a =
                            alpha == 1
                                ? pixel >> 24
                                : static_cast<unsigned>(static_cast<double>(pixel >> 24) * opacity + 0.5);
                        const unsigned red = ((pixel >> 16) & 255) * ((tint >> 16) & 255) / 255;
                        const unsigned green = ((pixel >> 8) & 255) * ((tint >> 8) & 255) / 255;
                        const unsigned blue = (pixel & 255) * (tint & 255) / 255;
                        run.rgba = (a << 24) | (red << 16) | (green << 8) | blue;
                    }
                    previous_source_y = uy;
                }
                for (const auto &run : scaled_runs_)
                    canvas.rgba_span(left + run.offset, dy, run.count, run.rgba, 0xffffff, 1);
                continue;
            }
            for (int dx = left; dx < right; ++dx) {
                const int ux = scaled_x_[static_cast<std::size_t>(dx - left)];
                const auto pixel = page.pixels[row + static_cast<std::size_t>(ux)];
                // Use the canvas compositor for fallback samples. The opaque
                // and binary-alpha copy shortcuts above are only safe when
                // their renderer-state checks pass; a raw pixel assignment
                // here would skip alpha masks, color-write masks, and custom
                // blend modes.
                canvas.rgba_pixel_tinted(dx, dy, pixel, tint, alpha);
            }
        }
        return;
    }
    const auto radians = angle * 3.141592653589793 / 180;
    const auto c = std::cos(radians), s = std::sin(radians);
    const double w = r.tw * sx, h = r.th * sy;
    const double xx[] = {x, x + w * c, x + h * s, x + w * c + h * s};
    const double yy[] = {y, y - w * s, y + h * c, y - w * s + h * c};
    const auto left = static_cast<int>(
        std::clamp(std::floor(*std::min_element(xx, xx + 4)), 0.0, static_cast<double>(canvas.width())));
    const auto right = static_cast<int>(
        std::clamp(std::ceil(*std::max_element(xx, xx + 4)), 0.0, static_cast<double>(canvas.width())));
    const auto top = static_cast<int>(
        std::clamp(std::floor(*std::min_element(yy, yy + 4)), 0.0, static_cast<double>(canvas.height())));
    const auto bottom = static_cast<int>(
        std::clamp(std::ceil(*std::max_element(yy, yy + 4)), 0.0, static_cast<double>(canvas.height())));
    for (int dy = top; dy < bottom; ++dy)
        for (int dx = left; dx < right; ++dx) {
            const auto px = dx + 0.5 - x, py = dy + 0.5 - y;
            const auto tx = (px * c - py * s) / sx, ty = (px * s + py * c) / sy;
            if (tx < 0 || ty < 0 || tx >= r.tw || ty >= r.th)
                continue;
            const int ux = source_x + static_cast<int>(tx * r.w / r.tw),
                      uy = source_y + static_cast<int>(ty * r.h / r.th);
            canvas.rgba_pixel_tinted(
                dx, dy,
                page.pixels[static_cast<std::size_t>(uy) * static_cast<std::size_t>(page.width) +
                            static_cast<std::size_t>(ux)],
                tint, alpha);
        }
}
#if REGML_DSI
[[gnu::section(".twl"), gnu::optimize("O3"), gnu::target("arm"), gnu::hot]]
void GameAssets::draw_sprite_dsi_cached(Canvas &canvas,
                                        DsiSpriteCache &sc,
                                        int id,
                                        double frame,
                                        double x,
                                        double y,
                                        double sx,
                                        double sy,
                                        double angle,
                                        unsigned color,
                                        double alpha) {
    if (angle != 0.0 || !canvas.gpu_target() || id < 0 || alpha <= 0.0 || sx == 0.0 || sy == 0.0) {
        draw_sprite(canvas, id, frame, x, y, sx, sy, angle, color, alpha);
        return;
    }
    const std::uint64_t sx_bits = regml::bit_cast<std::uint64_t>(sx);
    const std::uint64_t sy_bits = regml::bit_cast<std::uint64_t>(sy);
    const std::uint64_t a_bits = regml::bit_cast<std::uint64_t>(alpha);
    if (!std::isfinite(frame) || frame < 0.0 || frame >= 2147483648.0) {
        draw_sprite(canvas, id, frame, x, y, sx, sy, angle, color, alpha);
        return;
    }
    const std::uint32_t fi = static_cast<std::uint32_t>(frame);
    if (sc.valid && sc.sprite_id == id && sc.frame_idx == fi &&
        sc.sx_bits == sx_bits && sc.sy_bits == sy_bits &&
        sc.color == color && sc.alpha_bits == a_bits &&
        sc.cache_gen == cache_generation_ && sc.evict_gen == g_dsi_evict_gen) {
        static dsi::draw::ViewCache s_spr_vc{};
        dsi::draw::sync_view(s_spr_vc, view_gen_, canvas.render_scale(),
                                 view_x_, view_y_, port_x_, port_y_, view_sx_, view_sy_);
        const std::uint64_t xb = regml::bit_cast<std::uint64_t>(x);
        const std::uint64_t yb = regml::bit_cast<std::uint64_t>(y);
        dsi::draw::emit_quad_cached(s_spr_vc, sc.memo, xb, yb, x, y,
                                        sc.dx_off_q8, sc.dy_off_q8, sc.dw_q8, sc.dh_q8,
                                        sc.gl_id, sc.s0, sc.t0, sc.s1, sc.t1, sc.tint, sc.a8);
        return;
    }
    if (sprite_exists(unpack_sprite_reference(id))) {
        const auto &spr = sprite(id);
        if (!spr.frames.empty()) {
            const auto index = frame_index(frame, spr.frames.size());
            const auto region_index = spr.frames[index];
            if (region_index != std::numeric_limits<std::uint32_t>::max()) {
                const auto &r = regions_[region_index].region;
                const std::uint64_t key = image_cache_key(r);
                DsiTexHandle th = dsi_gpu_resolve_cached_image(key);
                if (th.gl_id <= 0 && r.w > 0 && r.h > 0 && r.w <= 256 && r.h <= 256 &&
                    r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
                    int tex_w = 0, tex_h = 0;
                    if (read_dsi_texpack_region_rgb5a1(r.page, r.x, r.y, r.w, r.h, dsi_sub_pixels_u16_, &tex_w, &tex_h)) {
                        dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, tex_w > 0 ? tex_w : r.w, tex_h > 0 ? tex_h : r.h, key);
                        th = dsi_gpu_resolve_cached_image(key);
                    }
                }
                if (th.gl_id > 0) {
                    const double asx = std::fabs(sx), asy = std::fabs(sy);
                    std::int16_t s0 = 0, t0 = 0;
                    std::int16_t s1 = static_cast<std::int16_t>(th.used_w << 4);
                    std::int16_t t1 = static_cast<std::int16_t>(th.used_h << 4);
                    if (sx < 0.0) std::swap(s0, s1);
                    if (sy < 0.0) std::swap(t0, t1);
                    const double ox_l = static_cast<double>(r.tx - spr.ox) * sx;
                    const double oy_l = static_cast<double>(r.ty - spr.oy) * sy;
                    if (r.tw <= 0 || r.th <= 0) {
                        draw_sprite(canvas, id, frame, x, y, sx, sy, angle, color, alpha);
                        return;
                    }
                    const double dw = static_cast<double>(r.tw) * asx;
                    const double dh = static_cast<double>(r.th) * asy;
                    const double dx_off = (sx < 0.0) ? (ox_l - dw) : ox_l;
                    const double dy_off = (sy < 0.0) ? (oy_l - dh) : oy_l;
                    const unsigned rgb = color & 0xffffffU;
                    sc.gl_id = th.gl_id;
                    sc.sprite_id = id;
                    sc.frame_idx = static_cast<std::uint32_t>(index);
                    sc.s0 = s0; sc.t0 = t0; sc.s1 = s1; sc.t1 = t1;
                    sc.dx_off_q8 = static_cast<std::int32_t>(dx_off * 256.0 + (dx_off >= 0.0 ? 0.5 : -0.5));
                    sc.dy_off_q8 = static_cast<std::int32_t>(dy_off * 256.0 + (dy_off >= 0.0 ? 0.5 : -0.5));
                    sc.dw_q8 = static_cast<std::int32_t>(dw * 256.0 + 0.5);
                    sc.dh_q8 = static_cast<std::int32_t>(dh * 256.0 + 0.5);
                    sc.color = color;
                    sc.tint = ((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff);
                    const int ai = alpha >= 1.0 ? 255 : static_cast<int>(alpha * 255.0 + 0.5);
                    sc.a8 = static_cast<std::uint8_t>(ai > 255 ? 255 : ai);
                    sc.sx_bits = sx_bits; sc.sy_bits = sy_bits; sc.alpha_bits = a_bits;
                    sc.cache_gen = cache_generation_;
                    sc.evict_gen = g_dsi_evict_gen;
                    sc.memo.valid = 0;
                    sc.valid = 1;
                    if (fi == sc.frame_idx) {
                        draw_sprite_dsi_cached(canvas, sc, id, frame, x, y, sx, sy, angle, color, alpha);
                        return;
                    }
                }
            }
        }
    }
    draw_sprite(canvas, id, frame, x, y, sx, sy, angle, color, alpha);
}
#endif
void GameAssets::draw_sprite(Canvas &canvas,
                             int id,
                             double frame,
                             double x,
                             double y,
                             double sx,
                             double sy,
                             double angle,
                             unsigned color,
                             double alpha) {
    if (!sprite_exists(unpack_sprite_reference(id)))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return;
#if !REGML_DSI
    if (!std::isfinite(frame))
        throw Error(ErrorKind::vm, "nonfinite sprite frame");
#endif
    const auto index = frame_index(frame, spr.frames.size());
    const auto region_index = spr.frames[index];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return;
    const auto &r = regions_[region_index].region;
#if REGML_DSI
    const float fsx = static_cast<float>(sx), fsy = static_cast<float>(sy);
    const float ox = static_cast<float>(r.tx - spr.ox) * fsx, oy = static_cast<float>(r.ty - spr.oy) * fsy;
    if (angle == 0.0) {
        blit(canvas, r, static_cast<float>(x) + ox, static_cast<float>(y) + oy, sx, sy, 0, color, alpha);
        return;
    }
    float cs = 0.0f, sn = 0.0f;
    dsi_gpu_sincos_deg(static_cast<float>(angle), cs, sn);
    blit(canvas, r, static_cast<float>(x) + ox * cs + oy * sn, static_cast<float>(y) - ox * sn + oy * cs,
         sx, sy, angle, color, alpha);
#else
    const double ox = (r.tx - spr.ox) * sx, oy = (r.ty - spr.oy) * sy;
    if (angle == 0) {
        blit(canvas, r, x + ox, y + oy, sx, sy, 0, color, alpha);
        return;
    }
    const double rad = angle * 3.141592653589793 / 180.0;
    const double cs = std::cos(rad), sn = std::sin(rad);
    blit(canvas, r, x + ox * cs + oy * sn, y - ox * sn + oy * cs,
         sx, sy, angle, color, alpha);
#endif
}
void GameAssets::draw_sprite_stretched(Canvas &canvas,
                                       int id,
                                       double frame,
                                       double x,
                                       double y,
                                       double width,
                                       double height,
                                       unsigned color,
                                       double alpha) {
    if (!sprite_exists(unpack_sprite_reference(id)))
        return;
    const auto &s = sprite(id);
    if (s.width <= 0 || s.height <= 0)
        return;
    draw_sprite(canvas, id, frame, x, y, width / static_cast<double>(s.width),
                height / static_cast<double>(s.height), 0.0, color, alpha);
}
void GameAssets::draw_sprite_pos(
    Canvas &canvas, int id, double frame, const std::array<double, 8> &corners, double alpha) {
    if (!sprite_exists(id))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty() || !std::isfinite(frame + alpha) ||
        !std::all_of(corners.begin(), corners.end(), [](double value) { return std::isfinite(value); }))
        return;
    if (alpha <= 0 || spr.width <= 0 || spr.height <= 0)
        return;

    // Chapter transitions commonly stretch a captured full-screen sprite to
    // four axis-aligned corners. Keep that case on the row-based sprite blitter
    // instead of rasterizing two software triangles and bilinearly sampling
    // every output pixel.
    const auto aligned = [](double left, double right) {
        return std::fabs(left - right) <= 1e-9 * std::max({1.0, std::fabs(left), std::fabs(right)});
    };
    if (aligned(corners[1], corners[3]) && aligned(corners[2], corners[4]) &&
        aligned(corners[5], corners[7]) && aligned(corners[6], corners[0])) {
        const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
        if (region_index != std::numeric_limits<std::uint32_t>::max() && region_index < regions_.size()) {
            const auto &region = regions_[region_index].region;
            const double sx = (corners[2] - corners[0]) / spr.width;
            const double sy = (corners[7] - corners[1]) / spr.height;
            if (sx != 0 && sy != 0) {
                blit(canvas, region, corners[0] + region.tx * sx, corners[1] + region.ty * sy, sx, sy, 0,
                     0xffffff, alpha);
                return;
            }
        }
    }

    // PS2 and Wii submit drawing directly to their hardware framebuffers. Keep
    // those paths batched through the existing sprite renderer; software
    // canvases below can rasterize the full, possibly skewed quadrilateral.
    if (canvas.gpu_target()) {
        double left = corners[0], right = corners[0], top = corners[1], bottom = corners[1];
        for (std::size_t i = 2; i < corners.size(); i += 2) {
            left = std::min(left, corners[i]);
            right = std::max(right, corners[i]);
            top = std::min(top, corners[i + 1]);
            bottom = std::max(bottom, corners[i + 1]);
        }
        const double sx = (right - left) / spr.width, sy = (bottom - top) / spr.height;
        draw_sprite(canvas, id, frame, left + spr.ox * sx, top + spr.oy * sy, sx, sy, 0, 0xffffff, alpha);
        return;
    }

    std::array<std::array<double, 2>, 4> points{};
    for (std::size_t i = 0; i < points.size(); ++i) {
        const double x = (corners[i * 2] - view_x_) * view_sx_ + port_x_;
        const double y = (corners[i * 2 + 1] - view_y_) * view_sy_ + port_y_;
        points[i] = {x * canvas.render_scale(), y * canvas.render_scale()};
    }
    double min_x = points[0][0], max_x = points[0][0];
    double min_y = points[0][1], max_y = points[0][1];
    for (const auto &point : points) {
        min_x = std::min(min_x, point[0]);
        max_x = std::max(max_x, point[0]);
        min_y = std::min(min_y, point[1]);
        max_y = std::max(max_y, point[1]);
    }
    const int left =
        static_cast<int>(std::clamp(std::floor(min_x), 0.0, static_cast<double>(canvas.width())));
    const int right =
        static_cast<int>(std::clamp(std::ceil(max_x), 0.0, static_cast<double>(canvas.width())));
    const int top =
        static_cast<int>(std::clamp(std::floor(min_y), 0.0, static_cast<double>(canvas.height())));
    const int bottom =
        static_cast<int>(std::clamp(std::ceil(max_y), 0.0, static_cast<double>(canvas.height())));
    if (left >= right || top >= bottom)
        return;

    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max() || region_index >= regions_.size())
        return;
    const auto &region = regions_[region_index].region;
    if (spr.width <= 0 || spr.height <= 0 || region.tw <= 0 || region.th <= 0 || region.w <= 0 ||
        region.h <= 0)
        return;
    int source_x = 0, source_y = 0;
    const auto &page = region_pixels(region, source_x, source_y);
    if (page.pixels.empty())
        return;
    const auto sample = [&](double u, double v) {
        if (!std::isfinite(u + v))
            throw Error(ErrorKind::vm, "nonfinite texture sample coordinate");
        u = std::clamp(u, 0.0, 1.0);
        v = std::clamp(v, 0.0, 1.0);
        const auto texel = [&](int x, int y) -> std::uint32_t {
            x = std::clamp(x, 0, spr.width - 1);
            y = std::clamp(y, 0, spr.height - 1);
            const double local_x = x + 0.5 - region.tx, local_y = y + 0.5 - region.ty;
            if (local_x < 0 || local_y < 0 || local_x >= region.tw || local_y >= region.th)
                return 0;
            const int sx = source_x + static_cast<int>(local_x * region.w / region.tw);
            const int sy = source_y + static_cast<int>(local_y * region.h / region.th);
            if (sx < 0 || sy < 0 || sx >= page.width || sy >= page.height)
                return 0;
            return page.pixels[static_cast<std::size_t>(sy) * static_cast<std::size_t>(page.width) + sx];
        };
        return texel(static_cast<int>(u * spr.width), static_cast<int>(v * spr.height));
    };

    const auto draw_triangle = [&](std::size_t ia, std::size_t ib, std::size_t ic, std::array<double, 2> uva,
                                   std::array<double, 2> uvb, std::array<double, 2> uvc,
                                   bool skip_shared_edge) {
        const auto &a = points[ia];
        const auto &b = points[ib];
        const auto &c = points[ic];
        const double area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if (std::fabs(area) < 1e-12)
            return;
        const double inverse_area = 1.0 / area;
        const double wb_dx = (c[1] - a[1]) * inverse_area;
        const double wb_dy = (a[0] - c[0]) * inverse_area;
        const double wc_dx = (a[1] - b[1]) * inverse_area;
        const double wc_dy = (b[0] - a[0]) * inverse_area;
        for (int y = top; y < bottom; ++y) {
            const double py = y + 0.5;
            const double first_px = left + 0.5;
            double row_wb = ((first_px - a[0]) * (c[1] - a[1]) - (py - a[1]) * (c[0] - a[0])) * inverse_area;
            double row_wc = ((b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (first_px - a[0])) * inverse_area;
            double wb = row_wb, wc = row_wc;
            for (int x = left; x < right; ++x) {
                const double wa = 1.0 - wb - wc;
                if (wa >= -1e-9 && wb >= -1e-9 && wc >= -1e-9 && (!skip_shared_edge || wc > 1e-9)) {
                    const double u = wa * uva[0] + wb * uvb[0] + wc * uvc[0];
                    const double v = wa * uva[1] + wb * uvb[1] + wc * uvc[1];
                    canvas.rgba_pixel_tinted(x, y, sample(u, v), 0xffffff, alpha);
                }
                wb += wb_dx;
                wc += wc_dx;
            }
        }
    };
    draw_triangle(0, 1, 2, {0, 0}, {1, 0}, {1, 1}, false);
    draw_triangle(0, 2, 3, {0, 0}, {1, 1}, {0, 1}, true);
}
std::uint64_t GameAssets::ensure_sprite_gpu_texture(int id, double frame) {
#if REGML_GLMODERN
    if (!sprite_exists(id) || !std::isfinite(frame))
        return 0;
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return 0;
    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return 0;
    const auto &entry = regions_[region_index];
    const auto &r = entry.region;
    if (r.w <= 0 || r.h <= 0)
        return 0;
    const std::uint64_t key =
        (static_cast<std::uint64_t>(cache_generation_) << 32) | (region_index + 1U);
    if (!glmodern::gl_gpu_has_cached_image(key)) {
        int source_x = 0, source_y = 0;
        const auto &page = region_pixels(r, source_x, source_y);
        glmodern::gl_gpu_preload_image(page.pixels, page.width, source_x, source_y, r.w, r.h, key);
    }
    return key;
#else
    (void)id;
    (void)frame;
    return 0;
#endif
}
std::uint32_t GameAssets::sample_sprite(int id, double frame, double u, double v, bool repeat) {
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return 0;
    if (!std::isfinite(frame + u + v))
        throw Error(ErrorKind::vm, "nonfinite texture sample coordinate");
    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return 0;
    const auto &r = regions_[region_index].region;
    if (spr.width <= 0 || spr.height <= 0 || r.tw <= 0 || r.th <= 0 || r.w <= 0 || r.h <= 0)
        return 0;

    auto wrap = [](double value) { return value - std::floor(value); };
    if (repeat) {
        u = wrap(u);
        v = wrap(v);
    } else {
        u = std::clamp(u, 0.0, 1.0);
        v = std::clamp(v, 0.0, 1.0);
    }
    const double pixel_x = u * spr.width - 0.5, pixel_y = v * spr.height - 0.5;
    const int x0 = static_cast<int>(std::floor(pixel_x)), y0 = static_cast<int>(std::floor(pixel_y));
    const double fx = pixel_x - x0, fy = pixel_y - y0;
    int source_x = 0, source_y = 0;
    const auto &page = region_pixels(r, source_x, source_y);
    if (page.pixels.empty())
        return 0;
    auto texel = [&](int x, int y) -> std::uint32_t {
        if (repeat) {
            x = (x % spr.width + spr.width) % spr.width;
            y = (y % spr.height + spr.height) % spr.height;
        } else {
            x = std::clamp(x, 0, spr.width - 1);
            y = std::clamp(y, 0, spr.height - 1);
        }
        const double local_x = x + 0.5 - r.tx, local_y = y + 0.5 - r.ty;
        if (local_x < 0 || local_y < 0 || local_x >= r.tw || local_y >= r.th)
            return 0;
        const int sx = source_x + static_cast<int>(local_x * r.w / r.tw);
        const int sy = source_y + static_cast<int>(local_y * r.h / r.th);
        if (sx < 0 || sy < 0 || sx >= page.width || sy >= page.height)
            return 0;
        return page.pixels[static_cast<std::size_t>(sy) * static_cast<std::size_t>(page.width) + sx];
    };
    const std::array<std::uint32_t, 4> colors = {texel(x0, y0), texel(x0 + 1, y0), texel(x0, y0 + 1),
                                                 texel(x0 + 1, y0 + 1)};
    const std::array<double, 4> weights = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
    std::uint32_t result = 0;
    for (unsigned shift : {0U, 8U, 16U, 24U}) {
        double channel = 0;
        for (std::size_t i = 0; i < colors.size(); ++i)
            channel += ((colors[i] >> shift) & 255) * weights[i];
        result |= static_cast<std::uint32_t>(std::lround(channel)) << shift;
    }
    return result;
}
void GameAssets::draw_sprite_part(Canvas &canvas,
                                  int id,
                                  double frame,
                                  double left,
                                  double top,
                                  double width,
                                  double height,
                                  double x,
                                  double y,
                                  double sx,
                                  double sy,
                                  unsigned color,
                                  double alpha) {
    if (!sprite_exists(unpack_sprite_reference(id)))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return;
#if !REGML_DSI
    if (!std::isfinite(frame + left + top + width + height + x + y + sx + sy + alpha))
        throw Error(ErrorKind::vm, "nonfinite sprite-part argument");
#endif
    if (width <= 0 || height <= 0 || sx == 0 || sy == 0)
        return;
    const auto index = frame_index(frame, spr.frames.size());
    const auto region_index = spr.frames[index];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return;
    const auto &r = regions_[region_index].region;
    const double l = std::max({left, 0.0, static_cast<double>(r.tx)}),
                 t = std::max({top, 0.0, static_cast<double>(r.ty)});
    const double rr = std::min(
                     {left + width, static_cast<double>(spr.width), static_cast<double>(r.tx + r.tw)}),
                 bb = std::min(
                     {top + height, static_cast<double>(spr.height), static_cast<double>(r.ty + r.th)});
    if (rr <= l || bb <= t)
        return;
    const int ix = static_cast<int>(std::floor(l)), iy = static_cast<int>(std::floor(t)),
              ir = static_cast<int>(std::ceil(rr)), ib = static_cast<int>(std::ceil(bb));

#if REGML_DSI
    if (canvas.gpu_target() && r.tw > 0 && r.th > 0 && alpha > 0.0) {
        const float f_scale = static_cast<float>(canvas.render_scale());
        const float f_vsx = static_cast<float>(view_sx_);
        const float f_vsy = static_cast<float>(view_sy_);
        const float f_sx = static_cast<float>(sx);
        const float f_sy = static_cast<float>(sy);
        const float dest_x = ((static_cast<float>(x) + static_cast<float>(ix - left) * f_sx - static_cast<float>(view_x_)) * f_vsx + static_cast<float>(port_x_)) * f_scale;
        const float dest_y = ((static_cast<float>(y) + static_cast<float>(iy - top) * f_sy - static_cast<float>(view_y_)) * f_vsy + static_cast<float>(port_y_)) * f_scale;
        const float dest_w = static_cast<float>(ir - ix) * f_sx * f_vsx * f_scale;
        const float dest_h = static_cast<float>(ib - iy) * f_sy * f_vsy * f_scale;
        const float min_dx = dest_w >= 0.0f ? dest_x : dest_x + dest_w;
        const float max_dx = dest_w >= 0.0f ? dest_x + dest_w : dest_x;
        const float min_dy = dest_h >= 0.0f ? dest_y : dest_y + dest_h;
        const float max_dy = dest_h >= 0.0f ? dest_y + dest_h : dest_y;
        if (max_dx <= 0.0f || min_dx >= static_cast<float>(canvas.width()) ||
            max_dy <= 0.0f || min_dy >= static_cast<float>(canvas.height()))
            return;
        if (min_dx > -1023.0f && max_dx < 1023.0f && min_dy > -1023.0f && max_dy < 1023.0f) {
            struct DsiPartTexCacheEntry {
                std::uint64_t key = 0;
                std::uint32_t evict_gen = 0;
                int gl_id = 0;
                int used_w = 0;
                int used_h = 0;
            };
            static DsiPartTexCacheEntry s_dsi_part_cache[8]{};
            const auto base_key = image_cache_key(r);
            const std::size_t slot = static_cast<std::size_t>(base_key ^ (base_key >> 32)) & 7u;
            auto &ce = s_dsi_part_cache[slot];
            if (ce.key != base_key || ce.evict_gen != g_dsi_evict_gen || ce.gl_id <= 0) {
                const auto resolved = dsi_gpu_resolve_cached_image(base_key);
                if (resolved.gl_id > 0) {
                    ce.key = base_key;
                    ce.evict_gen = g_dsi_evict_gen;
                    ce.gl_id = resolved.gl_id;
                    ce.used_w = resolved.used_w;
                    ce.used_h = resolved.used_h;
                }
            }
            if (ce.key == base_key && ce.evict_gen == g_dsi_evict_gen && ce.gl_id > 0 &&
                ce.used_w == r.tw && ce.used_h == r.th) {
                auto round_f = [](float v) noexcept -> std::int32_t {
                    return static_cast<std::int32_t>(v >= 0.0f ? v + 0.5f : v - 0.5f);
                };
                const std::int32_t x_q8 = round_f(dest_x * 256.0f);
                const std::int32_t y_q8 = round_f(dest_y * 256.0f);
                const std::int32_t w_q8 = round_f(dest_w * 256.0f);
                const std::int32_t h_q8 = round_f(dest_h * 256.0f);
                const std::int16_t s0_q4 = static_cast<std::int16_t>((ix - r.tx) << 4);
                const std::int16_t t0_q4 = static_cast<std::int16_t>((iy - r.ty) << 4);
                const std::int16_t s1_q4 = static_cast<std::int16_t>((ir - r.tx) << 4);
                const std::int16_t t1_q4 = static_cast<std::int16_t>((ib - r.ty) << 4);
                const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
                const int alpha_i = (alpha >= 1.0) ? 255 : round_f(static_cast<float>(alpha) * 255.0f);
                const std::uint8_t a8 =
                    static_cast<std::uint8_t>(alpha_i < 0 ? 0 : (alpha_i > 255 ? 255 : alpha_i));
                dsi_gpu_draw_sub_quad_fixed(ce.gl_id, x_q8, y_q8, w_q8, h_q8,
                                            s0_q4, t0_q4, s1_q4, t1_q4, tint, a8);
                return;
            }
        }
    }
    auto draw_sprite_part_cold = [this](Canvas &canvas, const Region &r, int ix, int iy, int ir, int ib,
                                        double left, double top, double x, double y, double sx, double sy,
                                        unsigned color, double alpha) __attribute__((noinline)) {
#endif
#if REGML_DSI
    const float f_scale = static_cast<float>(canvas.render_scale());
    const float f_vsx = static_cast<float>(view_sx_);
    const float f_vsy = static_cast<float>(view_sy_);
    const float f_sx = static_cast<float>(sx);
    const float f_sy = static_cast<float>(sy);
    const float dest_x = ((static_cast<float>(x) + static_cast<float>(ix - left) * f_sx - static_cast<float>(view_x_)) * f_vsx + static_cast<float>(port_x_)) * f_scale;
    const float dest_y = ((static_cast<float>(y) + static_cast<float>(iy - top) * f_sy - static_cast<float>(view_y_)) * f_vsy + static_cast<float>(port_y_)) * f_scale;
    const float dest_w = static_cast<float>(ir - ix) * f_sx * f_vsx * f_scale;
    const float dest_h = static_cast<float>(ib - iy) * f_sy * f_vsy * f_scale;
    const float min_dx = dest_w >= 0.0f ? dest_x : dest_x + dest_w;
    const float max_dx = dest_w >= 0.0f ? dest_x + dest_w : dest_x;
    const float min_dy = dest_h >= 0.0f ? dest_y : dest_y + dest_h;
    const float max_dy = dest_h >= 0.0f ? dest_y + dest_h : dest_y;
    if (max_dx <= 0.0f || min_dx >= static_cast<float>(canvas.width()) ||
        max_dy <= 0.0f || min_dy >= static_cast<float>(canvas.height()))
        return;
#else
    const double dest_x = ((x + (ix - left) * sx - view_x_) * view_sx_ + port_x_) * canvas.render_scale();
    const double dest_y = ((y + (iy - top) * sy - view_y_) * view_sy_ + port_y_) * canvas.render_scale();
    const double dest_w = (ir - ix) * sx * view_sx_ * canvas.render_scale();
    const double dest_h = (ib - iy) * sy * view_sy_ * canvas.render_scale();
    const double min_dx = dest_w >= 0 ? dest_x : dest_x + dest_w;
    const double max_dx = dest_w >= 0 ? dest_x + dest_w : dest_x;
    const double min_dy = dest_h >= 0 ? dest_y : dest_y + dest_h;
    const double max_dy = dest_h >= 0 ? dest_y + dest_h : dest_y;
    if (max_dx <= 0.0 || min_dx >= canvas.width() || max_dy <= 0.0 || min_dy >= canvas.height())
        return;
#endif

#if REGML_WII || REGML_DSI || REGML_GLMODERN || REGML_GX2
    if (canvas.gpu_target() && r.tw > 0 && r.th > 0) {
        const auto base_key = image_cache_key(r);
        constexpr float kTexelInset = 0.01f;
        const float inv_tw = 1.0f / static_cast<float>(r.tw);
        const float inv_th = 1.0f / static_cast<float>(r.th);
        const float u0 = (static_cast<float>(ix - r.tx) + kTexelInset) * inv_tw;
        const float v0 = (static_cast<float>(iy - r.ty) + kTexelInset) * inv_th;
        const float u1 = (static_cast<float>(ir - r.tx) - kTexelInset) * inv_tw;
        const float v1 = (static_cast<float>(ib - r.ty) - kTexelInset) * inv_th;
        const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
#if REGML_WII
        if (!wii_gpu_has_cached_image(base_key)) {
            int src_x = 0, src_y = 0;
            const auto &page = region_pixels(r, src_x, src_y);
            if (!page.pixels.empty()) {
                wii_gpu_preload_image(page.pixels, page.width, src_x, src_y, r.w, r.h, base_key);
                if (&page == &scratch_page_)
                    release_scratch_page();
            }
        }
        if (wii_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
#elif REGML_DSI
        if (dsi_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
        if (read_dsi_texpack_region_rgb5a1(r.page, r.x, r.y, r.w, r.h, dsi_sub_pixels_u16_)) {
            dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, r.w, r.h, base_key);
        } else {
            bool used_page = false;
            if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
                const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                      (static_cast<std::uint32_t>(r.page) + 1U);
                int page_w = 0, page_h = 0;
                if (ensure_dsi_gpu_page(r.page, page_key, page_w, page_h) && page_w > 0 && page_h > 0) {
                    const float inv_w = 1.0f / static_cast<float>(page_w);
                    const float inv_h = 1.0f / static_cast<float>(page_h);
                    const float pu0 = (static_cast<float>(r.x) + static_cast<float>(ix - r.tx) * r.w / r.tw +
                                       kTexelInset) *
                                      inv_w;
                    const float pv0 = (static_cast<float>(r.y) + static_cast<float>(iy - r.ty) * r.h / r.th +
                                       kTexelInset) *
                                      inv_h;
                    const float pu1 = (static_cast<float>(r.x) + static_cast<float>(ir - r.tx) * r.w / r.tw -
                                       kTexelInset) *
                                      inv_w;
                    const float pv1 = (static_cast<float>(r.y) + static_cast<float>(ib - r.ty) * r.h / r.th -
                                       kTexelInset) *
                                      inv_h;
                    if (dsi_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, pu0, pv0, pu1, pv1, tint,
                                                 alpha, page_key))
                        return;
                    used_page = true;
                }
            }
            if (!used_page) {
                int src_x = 0, src_y = 0;
                const auto &page = region_pixels(r, src_x, src_y);
                if (!page.pixels.empty()) {
                    dsi_gpu_preload_image(page.pixels, page.width, src_x, src_y, r.w, r.h, base_key);
                    if (&page == &scratch_region_)
                        release_scratch_region();
                }
            }
        }
        if (dsi_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
#elif REGML_GLMODERN
        if (glmodern::gl_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
#elif REGML_GX2
        if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
            const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                  (static_cast<std::uint32_t>(r.page) + 1U);
            int page_w = 0, page_h = 0;
            bool cached = gx2::gx2_gpu_has_cached_image(page_key) && page_dimensions(r.page, page_w, page_h);
            if (!cached) {
                const auto &page = load_page(r.page);
                page_w = page.width;
                page_h = page.height;
                if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                    gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
                    cached = gx2::gx2_gpu_has_cached_image(page_key);
                }
            }
            if (page_w > 0 && page_h > 0 && cached) {
                const float inv_w = 1.0f / static_cast<float>(page_w);
                const float inv_h = 1.0f / static_cast<float>(page_h);
                const float pu0 = (static_cast<float>(r.x) + static_cast<float>(ix - r.tx) * r.w / r.tw) * inv_w;
                const float pv0 = (static_cast<float>(r.y) + static_cast<float>(iy - r.ty) * r.h / r.th) * inv_h;
                const float pu1 = (static_cast<float>(r.x) + static_cast<float>(ir - r.tx) * r.w / r.tw) * inv_w;
                const float pv1 = (static_cast<float>(r.y) + static_cast<float>(ib - r.ty) * r.h / r.th) * inv_h;
                if (gx2::gx2_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, pu0, pv0, pu1, pv1, tint,
                                                  alpha, page_key))
                    return;
            }
        }
        if (!gx2::gx2_gpu_has_cached_image(base_key)) {
            int src_x = 0, src_y = 0;
            const auto &page = region_pixels(r, src_x, src_y);
            if (!page.pixels.empty()) {
                gx2::gx2_gpu_preload_image(page.pixels, page.width, src_x, src_y, r.w, r.h, base_key);
            }
        }
        if (gx2::gx2_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
#endif
    }
#endif

    Region crop{r.x + static_cast<int>((ix - r.tx) * r.w / r.tw),
                r.y + static_cast<int>((iy - r.ty) * r.h / r.th),
                static_cast<int>((ir - ix) * r.w / r.tw),
                static_cast<int>((ib - iy) * r.h / r.th),
                0,
                0,
                ir - ix,
                ib - iy,
                r.page};
    crop.alpha_mode = r.alpha_mode;
    // draw_sprite_part uses the cropped region's top-left, so the sprite origin doesn't matter
    blit(canvas, crop, x + (ix - left) * sx, y + (iy - top) * sy, sx, sy, 0, color, alpha);
#if REGML_DSI
    };
    draw_sprite_part_cold(canvas, r, ix, iy, ir, ib, left, top, x, y, sx, sy, color, alpha);
#endif
}
void GameAssets::draw_sprite_general(Canvas &canvas,
                                     int id,
                                     double frame,
                                     double left,
                                     double top,
                                     double width,
                                     double height,
                                     double x,
                                     double y,
                                     double sx,
                                     double sy,
                                     double angle,
                                     const std::array<unsigned, 4> &colors,
                                     double alpha) {
    if (!sprite_exists(unpack_sprite_reference(id)))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return;
    if (!std::isfinite(frame + left + top + width + height + x + y + sx + sy + angle + alpha))
        throw Error(ErrorKind::vm, "nonfinite sprite-general argument");
    if (width <= 0 || height <= 0 || sx == 0 || sy == 0 || alpha <= 0)
        return;

    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max() || region_index >= regions_.size())
        return;
    const auto &region = regions_[region_index].region;
    const double visible_left = std::max({left, 0.0, static_cast<double>(region.tx)});
    const double visible_top = std::max({top, 0.0, static_cast<double>(region.ty)});
    const double visible_right =
        std::min({left + width, static_cast<double>(spr.width), static_cast<double>(region.tx + region.tw)});
    const double visible_bottom =
        std::min({top + height, static_cast<double>(spr.height), static_cast<double>(region.ty + region.th)});
    if (visible_right <= visible_left || visible_bottom <= visible_top || region.tw <= 0 || region.th <= 0 ||
        region.w <= 0 || region.h <= 0)
        return;

    const int source_left = static_cast<int>(std::floor(visible_left));
    const int source_top = static_cast<int>(std::floor(visible_top));
    const int source_right = static_cast<int>(std::ceil(visible_right));
    const int source_bottom = static_cast<int>(std::ceil(visible_bottom));
    const bool uniform_color = std::all_of(colors.begin() + 1, colors.end(),
                                           [&](unsigned color) { return color == colors[0]; });
    if (uniform_color) {
        Region crop{region.x + static_cast<int>((source_left - region.tx) * region.w / region.tw),
                    region.y + static_cast<int>((source_top - region.ty) * region.h / region.th),
                    static_cast<int>((source_right - source_left) * region.w / region.tw),
                    static_cast<int>((source_bottom - source_top) * region.h / region.th),
                    0,
                    0,
                    source_right - source_left,
                    source_bottom - source_top,
                    region.page};
        crop.alpha_mode = region.alpha_mode;
        blit(canvas, crop, x + (source_left - left) * sx, y + (source_top - top) * sy, sx, sy, angle,
             colors[0], alpha);
        return;
    }

    int page_x = 0, page_y = 0;
    const auto &page = region_pixels(region, page_x, page_y);
    if (page.pixels.empty())
        return;
    const double radians = angle * 3.14159265358979323846 / 180.0;
    const double cosine = std::cos(radians), sine = std::sin(radians);
    const double screen_x =
        ((x + (source_left - left) * sx - view_x_) * view_sx_ + port_x_) * canvas.render_scale();
    const double screen_y =
        ((y + (source_top - top) * sy - view_y_) * view_sy_ + port_y_) * canvas.render_scale();
    const double screen_sx = sx * view_sx_ * canvas.render_scale();
    const double screen_sy = sy * view_sy_ * canvas.render_scale();
    const double draw_width = (source_right - source_left) * screen_sx;
    const double draw_height = (source_bottom - source_top) * screen_sy;
    const std::array<double, 4> corner_x = {screen_x, screen_x + draw_width * cosine,
                                            screen_x + draw_height * sine,
                                            screen_x + draw_width * cosine + draw_height * sine};
    const std::array<double, 4> corner_y = {screen_y, screen_y - draw_width * sine,
                                            screen_y + draw_height * cosine,
                                            screen_y - draw_width * sine + draw_height * cosine};
    const int raster_left = static_cast<int>(std::clamp(
        std::floor(*std::min_element(corner_x.begin(), corner_x.end())), 0.0, double(canvas.width())));
    const int raster_right = static_cast<int>(std::clamp(
        std::ceil(*std::max_element(corner_x.begin(), corner_x.end())), 0.0, double(canvas.width())));
    const int raster_top = static_cast<int>(std::clamp(
        std::floor(*std::min_element(corner_y.begin(), corner_y.end())), 0.0, double(canvas.height())));
    const int raster_bottom = static_cast<int>(std::clamp(
        std::ceil(*std::max_element(corner_y.begin(), corner_y.end())), 0.0, double(canvas.height())));
    if (raster_left >= raster_right || raster_top >= raster_bottom)
        return;

    const auto interpolate_color = [&](double u, double v) {
        std::uint32_t result = 0;
        for (unsigned shift : {0U, 8U, 16U}) {
            const double top_channel = ((colors[0] >> shift) & 255) * (1.0 - u) +
                                       ((colors[1] >> shift) & 255) * u;
            const double bottom_channel = ((colors[3] >> shift) & 255) * (1.0 - u) +
                                          ((colors[2] >> shift) & 255) * u;
            const auto channel = static_cast<std::uint32_t>(std::lround(
                top_channel * (1.0 - v) + bottom_channel * v));
            result |= channel << shift;
        }
        return ((result & 0xffU) << 16) | (result & 0xff00U) | ((result >> 16) & 0xffU);
    };

    for (int py = raster_top; py < raster_bottom; ++py) {
        for (int px = raster_left; px < raster_right; ++px) {
            const double dx = px + 0.5 - screen_x;
            const double dy = py + 0.5 - screen_y;
            const double local_x = (dx * cosine - dy * sine) / screen_sx;
            const double local_y = (dx * sine + dy * cosine) / screen_sy;
            if (local_x < 0 || local_y < 0 || local_x >= source_right - source_left ||
                local_y >= source_bottom - source_top)
                continue;
            const double source_px = source_left + local_x;
            const double source_py = source_top + local_y;
            if (source_px < left || source_py < top || source_px >= left + width ||
                source_py >= top + height)
                continue;
            const int logical_x = static_cast<int>(std::floor(source_px));
            const int logical_y = static_cast<int>(std::floor(source_py));
            const int texture_x = page_x + static_cast<int>((logical_x - region.tx) * region.w / region.tw);
            const int texture_y = page_y + static_cast<int>((logical_y - region.ty) * region.h / region.th);
            if (texture_x < 0 || texture_y < 0 || texture_x >= page.width || texture_y >= page.height)
                continue;
            const auto rgba = page.pixels[static_cast<std::size_t>(texture_y) * page.width + texture_x];
            const auto tint = interpolate_color((source_px - left) / width, (source_py - top) / height);
            canvas.rgba_pixel_tinted(px, py, rgba, tint, alpha);
        }
    }
}
double GameAssets::text_width(int font, std::string_view text) const {
    if (font < 0 || static_cast<std::size_t>(font) >= fonts_.size())
        return static_cast<double>(text.size() * 6);
    const auto &f = fonts_[static_cast<std::size_t>(font)];
    if (text.size() == 1) {
        const auto c = static_cast<unsigned char>(text[0]);
        return (c == '\n' || c == '#' || !f.has_glyph[c]) ? 0.0 : static_cast<double>(f.glyphs[c].shift);
    }
    double line = 0, max = 0;
    for (char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c == '\n' || c == '#') {
            max = std::max(max, line);
            line = 0;
        } else if (f.has_glyph[c])
            line += f.glyphs[c].shift;
    }
    return std::max(line, max);
}
double GameAssets::text_character_width(int font, unsigned char character) const noexcept {
    if (font < 0 || static_cast<std::size_t>(font) >= fonts_.size())
        return 6;
    const auto &f = fonts_[static_cast<std::size_t>(font)];
    return f.has_glyph[character] ? f.glyphs[character].shift : 0;
}
double GameAssets::text_height(int font) const {
    return font < 0 || static_cast<std::size_t>(font) >= fonts_.size()
               ? 8
               : fonts_[static_cast<std::size_t>(font)].size;
}
#if REGML_DSI
namespace {
struct DsiFastGlyph {
    std::int16_t s0_q4 = 0;
    std::int16_t t0_q4 = 0;
    std::int16_t s1_q4 = 0;
    std::int16_t t1_q4 = 0;
    std::int16_t offset = 0;
    std::uint16_t w = 0;
    std::uint16_t h = 0;
    std::uint16_t pad = 0;
};
static_assert(sizeof(DsiFastGlyph) == 16);
struct DsiFastFontState {
    const void *owner = nullptr;
    const std::uint32_t *cache_gen_ptr = nullptr;
    const std::uint32_t *view_gen_ptr = nullptr;
    int font = -1;
    std::uint32_t cache_gen = 0;
    std::uint32_t evict_gen = 0;
    int gl_id = 0;
    std::int32_t sx_q12 = 65536;
    std::int32_t sy_q12 = 65536;
    std::int32_t ox_q12_r = 2048;
    std::int32_t oy_q12_r = 2048;
    std::uint32_t t_view_gen = 0;
    std::uint64_t t_sx_bits = ~std::uint64_t{0};
    std::uint64_t t_sy_bits = ~std::uint64_t{0};
    std::uint64_t t_sx_raw = ~std::uint64_t{0};
    std::uint64_t t_sy_raw = ~std::uint64_t{0};
    std::uint64_t t_scale_bits = ~std::uint64_t{0};
    std::int32_t total_sx_q8 = 0;
    std::int32_t total_sy_q8 = 0;
    std::int32_t vsx_q16 = 0;
    std::int32_t vsy_q16 = 0;
    std::int32_t ox_q16 = 0;
    std::int32_t oy_q16 = 0;
    bool can_fix_xform = false;
    float f_vsx_256 = 0.0f;
    float f_vsy_256 = 0.0f;
    float f_origin_x_256 = 0.0f;
    float f_origin_y_256 = 0.0f;
    unsigned last_color = 0x000000u;
    unsigned last_tint = 0x000000u;
    std::uint64_t last_alpha_bits = ~std::uint64_t{0};
    std::uint8_t last_a8 = 0;
    int last_cw = -1;
    int last_ch = -1;
    std::int32_t min_w_q8 = 256;
    std::int32_t min_h_q8 = 256;
};
DsiFastFontState s_dsi_fast_font{};
DsiFastGlyph s_dsi_fast_glyphs[128]{};
void dsi_fast_font_invalidate_hook() noexcept {
    s_dsi_fast_font.owner = nullptr;
    s_dsi_fast_font.font = -1;
}
[[gnu::always_inline]] inline bool dsi_pos_finite_double(double d) noexcept {
    return (regml::bit_cast<std::uint64_t>(d) - 1ULL) < 0x7FEFFFFFFFFFFFFFULL;
}
[[gnu::always_inline]] inline bool dsi_zero_double(double d) noexcept {
    return (regml::bit_cast<std::uint64_t>(d) << 1) == 0;
}
[[gnu::always_inline]] inline std::uint64_t dsi_pack_exact_i32_or_bits(double d, std::uint64_t bits) noexcept {
    if (d >= -2147483648.0 && d <= 2147483647.0) {
        const auto i = static_cast<std::int32_t>(d);
        if (static_cast<double>(i) == d)
            return (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(i);
    }
    return bits;
}
[[gnu::always_inline]] inline std::int32_t dsi_fast_round_f(float v) noexcept {
    return static_cast<std::int32_t>(v >= 0.0f ? v + 0.5f : v - 0.5f);
}
struct DsiTextCachedQuad {
    std::int32_t x_q8, y_q8, w_q8, h_q8;
    std::int16_t s0_q4, t0_q4, s1_q4, t1_q4;
    std::uint32_t tint;
    int gl_id;
    std::uint8_t a8;
    std::uint8_t pad[3];
};
static bool s_dsi_tc_recording = false;
static bool s_dsi_tc_valid = false;
static std::uint32_t s_dsi_tc_count = 0;
static constexpr std::uint32_t kDsiTcMaxQuads = 256;
static DsiTextCachedQuad s_dsi_tc_quads[kDsiTcMaxQuads];
static int s_dsi_tc_inst_id = -1;
static std::uint64_t s_dsi_tc_key = 0;
static std::uint32_t s_dsi_tc_evict_gen = 0;
static std::uint32_t s_dsi_tc_cache_gen = 0;
static int s_dsi_tc_cw = 0, s_dsi_tc_ch = 0;
static std::uint32_t s_dsi_tc_rec_count = 0;
static int s_dsi_tc_rec_inst_id = -1;
static std::uint64_t s_dsi_tc_rec_key = 0;
static int s_dsi_tc_rec_cw = 0, s_dsi_tc_rec_ch = 0;
static DsiTextCachedQuad s_dsi_tc_rec_buf[kDsiTcMaxQuads];
[[gnu::always_inline]] inline bool dsi_emit_fast_quad(const Canvas &canvas,
                                                      std::int32_t x_q8, std::int32_t y_q8,
                                                      std::uint16_t gw, std::uint16_t gh,
                                                      std::int16_t s0_q4, std::int16_t t0_q4,
                                                      std::int16_t s1_q4, std::int16_t t1_q4,
                                                      unsigned color, double alpha) noexcept {
    const std::uint64_t a_bits = regml::bit_cast<std::uint64_t>(alpha);
    std::uint8_t a8 = s_dsi_fast_font.last_a8;
    if (a_bits != s_dsi_fast_font.last_alpha_bits) {
        if ((a_bits - 1ULL) >= 0x7FEFFFFFFFFFFFFFULL)
            return false;
        s_dsi_fast_font.last_alpha_bits = a_bits;
        const int alpha_i = (a_bits >= 0x3FF0000000000000ULL)
                                ? 255
                                : static_cast<int>(static_cast<float>(alpha) * 255.0f + 0.5f);
        a8 = static_cast<std::uint8_t>(alpha_i > 255 ? 255 : alpha_i);
        s_dsi_fast_font.last_a8 = a8;
    }
    const int cw = canvas.width();
    const int ch_px = canvas.height();
    if (cw != s_dsi_fast_font.last_cw || ch_px != s_dsi_fast_font.last_ch) {
        s_dsi_fast_font.last_cw = cw;
        s_dsi_fast_font.last_ch = ch_px;
        s_dsi_fast_font.min_w_q8 = std::max<std::int32_t>(256, cw);
        s_dsi_fast_font.min_h_q8 = std::max<std::int32_t>(256, (ch_px * 4 + 1) / 3);
    }
    const std::int32_t w_q8 = std::max<std::int32_t>(s_dsi_fast_font.min_w_q8,
                                                     static_cast<std::int32_t>(gw) * s_dsi_fast_font.total_sx_q8);
    const std::int32_t h_q8 = std::max<std::int32_t>(s_dsi_fast_font.min_h_q8,
                                                     static_cast<std::int32_t>(gh) * s_dsi_fast_font.total_sy_q8);
    unsigned tint = s_dsi_fast_font.last_tint;
    if (color != s_dsi_fast_font.last_color) {
        s_dsi_fast_font.last_color = color;
        tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
        s_dsi_fast_font.last_tint = tint;
    }
    if (s_dsi_tc_recording) {
        if (s_dsi_tc_rec_count < kDsiTcMaxQuads) {
            auto &q = s_dsi_tc_rec_buf[s_dsi_tc_rec_count++];
            q.x_q8 = x_q8; q.y_q8 = y_q8; q.w_q8 = w_q8; q.h_q8 = h_q8;
            q.s0_q4 = s0_q4; q.t0_q4 = t0_q4; q.s1_q4 = s1_q4; q.t1_q4 = t1_q4;
            q.tint = tint; q.gl_id = s_dsi_fast_font.gl_id; q.a8 = a8;
        } else {
            s_dsi_tc_recording = false;
            if (s_dsi_tc_inst_id == s_dsi_tc_rec_inst_id)
                s_dsi_tc_valid = false;
        }
    }
    dsi_gpu_draw_sub_quad_fixed(s_dsi_fast_font.gl_id, x_q8, y_q8, w_q8, h_q8,
                                s0_q4, t0_q4, s1_q4, t1_q4, tint, a8);
    return true;
}
} // namespace

[[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
bool dsi_draw_text_char_fast(const void *assets_ptr, const Canvas &canvas, int font,
                             std::uint8_t ch, std::uint64_t x_raw, std::uint64_t y_raw,
                             unsigned color, double alpha,
                             std::uint64_t sx_raw, std::uint64_t sy_raw) noexcept {
    if (ch >= 128 || s_dsi_fast_font.owner != assets_ptr || s_dsi_fast_font.font != font ||
        !canvas.gpu_target() ||
        s_dsi_fast_font.evict_gen != g_dsi_evict_gen ||
        s_dsi_fast_font.cache_gen != *s_dsi_fast_font.cache_gen_ptr)
        return false;
    const std::uint64_t scale_bits = regml::bit_cast<std::uint64_t>(canvas.render_scale());
    if (s_dsi_fast_font.t_view_gen != *s_dsi_fast_font.view_gen_ptr ||
        s_dsi_fast_font.t_scale_bits != scale_bits ||
        (s_dsi_fast_font.t_sx_raw != sx_raw && s_dsi_fast_font.t_sx_bits != sx_raw) ||
        (s_dsi_fast_font.t_sy_raw != sy_raw && s_dsi_fast_font.t_sy_bits != sy_raw))
        return false;
    const auto &fg = s_dsi_fast_glyphs[ch];
    if (fg.w == 0)
        return true;
    const std::uint32_t hi_x = static_cast<std::uint32_t>(x_raw >> 32);
    const std::uint32_t hi_y = static_cast<std::uint32_t>(y_raw >> 32);
    std::int32_t x_q8, y_q8;
    if (s_dsi_fast_font.can_fix_xform && hi_x == 0xFFF80001u && hi_y == 0xFFF80001u &&
        static_cast<std::uint32_t>(static_cast<std::int32_t>(x_raw) + 4096) <= 8192u &&
        static_cast<std::uint32_t>(static_cast<std::int32_t>(y_raw) + 4096) <= 8192u) {
        const std::int32_t xi = static_cast<std::int32_t>(x_raw);
        const std::int32_t yi = static_cast<std::int32_t>(y_raw);
        x_q8 = ((xi * s_dsi_fast_font.vsx_q16 + s_dsi_fast_font.ox_q16 + 128) >> 8) +
               static_cast<std::int32_t>(fg.offset) * s_dsi_fast_font.total_sx_q8;
        y_q8 = (yi * s_dsi_fast_font.vsy_q16 + s_dsi_fast_font.oy_q16 + 128) >> 8;
    } else {
        if (hi_x > 0xFFF80001u || hi_y > 0xFFF80001u)
            return false;
        const float fx = (hi_x == 0xFFF80001u) ? static_cast<float>(static_cast<std::int32_t>(x_raw))
                                               : static_cast<float>(regml::bit_cast<double>(x_raw));
        const float fy = (hi_y == 0xFFF80001u) ? static_cast<float>(static_cast<std::int32_t>(y_raw))
                                               : static_cast<float>(regml::bit_cast<double>(y_raw));
        x_q8 = dsi_fast_round_f(fx * s_dsi_fast_font.f_vsx_256 + s_dsi_fast_font.f_origin_x_256) +
               static_cast<std::int32_t>(fg.offset) * s_dsi_fast_font.total_sx_q8;
        y_q8 = dsi_fast_round_f(fy * s_dsi_fast_font.f_vsy_256 + s_dsi_fast_font.f_origin_y_256);
    }
    return dsi_emit_fast_quad(canvas, x_q8, y_q8, fg.w, fg.h,
                              fg.s0_q4, fg.t0_q4, fg.s1_q4, fg.t1_q4, color, alpha);
}
[[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
bool dsi_text_cache_try_replay(int inst_id, std::uint64_t key, int cw, int ch,
                               const void *assets_ptr) noexcept {
    if (!s_dsi_tc_valid || s_dsi_tc_inst_id != inst_id || s_dsi_tc_key != key ||
        s_dsi_tc_cw != cw || s_dsi_tc_ch != ch || s_dsi_fast_font.owner != assets_ptr ||
        s_dsi_tc_evict_gen != g_dsi_evict_gen ||
        !s_dsi_fast_font.cache_gen_ptr || s_dsi_tc_cache_gen != *s_dsi_fast_font.cache_gen_ptr ||
        std::memcmp(s_dsi_tc_saved_view, s_dsi_tc_cur_view, sizeof(s_dsi_tc_cur_view)) != 0)
        return false;
    for (std::uint32_t k = 0; k < s_dsi_tc_count; ++k) {
        const auto &q = s_dsi_tc_quads[k];
        dsi_gpu_draw_sub_quad_fixed(q.gl_id, q.x_q8, q.y_q8, q.w_q8, q.h_q8,
                                    q.s0_q4, q.t0_q4, q.s1_q4, q.t1_q4, q.tint, q.a8);
    }
    return true;
}
[[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
void dsi_text_cache_begin_record(int inst_id, std::uint64_t key, int cw, int ch) noexcept {
    s_dsi_tc_recording = true;
    s_dsi_tc_rec_count = 0;
    s_dsi_tc_rec_inst_id = inst_id;
    s_dsi_tc_rec_key = key;
    s_dsi_tc_rec_cw = cw;
    s_dsi_tc_rec_ch = ch;
    std::memcpy(s_dsi_tc_saved_view, s_dsi_tc_cur_view, sizeof(s_dsi_tc_cur_view));
}
[[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
void dsi_text_cache_end_record(bool ok, std::uint64_t post_key) noexcept {
    if (s_dsi_tc_recording && s_dsi_tc_rec_count > 0) {
        if (ok && s_dsi_fast_font.cache_gen_ptr && s_dsi_fast_font.view_gen_ptr) {
            for (std::uint32_t k = 0; k < s_dsi_tc_rec_count; ++k)
                s_dsi_tc_quads[k] = s_dsi_tc_rec_buf[k];
            s_dsi_tc_count = s_dsi_tc_rec_count;
            s_dsi_tc_inst_id = s_dsi_tc_rec_inst_id;
            s_dsi_tc_key = post_key;
            s_dsi_tc_cw = s_dsi_tc_rec_cw;
            s_dsi_tc_ch = s_dsi_tc_rec_ch;
            s_dsi_tc_evict_gen = g_dsi_evict_gen;
            s_dsi_tc_cache_gen = *s_dsi_fast_font.cache_gen_ptr;
            s_dsi_tc_valid = true;
        } else if (s_dsi_tc_inst_id == s_dsi_tc_rec_inst_id) {
            s_dsi_tc_valid = false;
        }
    }
    s_dsi_tc_recording = false;
}
#endif
void GameAssets::draw_text(Canvas &canvas,
                           int font,
                           double x,
                           double y,
                           std::string_view text,
                           unsigned color,
                           double alpha,
                           int halign,
                           int valign,
                           double sx,
                           double sy,
                           double angle) {
#if REGML_DSI
    if (text.size() == 1 && halign == 0 && valign == 0 && dsi_zero_double(angle) &&
        dsi_pos_finite_double(sx) && dsi_pos_finite_double(sy) && dsi_pos_finite_double(alpha) &&
        canvas.gpu_target() &&
        s_dsi_fast_font.owner == this &&
        s_dsi_fast_font.font == font &&
        s_dsi_fast_font.cache_gen == cache_generation_ &&
        s_dsi_fast_font.evict_gen == g_dsi_evict_gen &&
        s_dsi_fast_font.gl_id > 0 &&
        font >= 0 && static_cast<std::size_t>(font) < fonts_.size()) {
        const auto ch = static_cast<unsigned char>(text[0]);
        if (ch == '\n' || ch == '#')
            return;
        const auto &f = fonts_[static_cast<std::size_t>(font)];
        if (!f.page_per_glyph) {
            if (!f.has_glyph[ch])
                return;
            const auto &g = f.glyphs[ch];
            if (g.w <= 0 || g.h <= 0)
                return;
            const double r_scale = canvas.render_scale();
            const std::uint64_t sx_bits = regml::bit_cast<std::uint64_t>(sx);
            const std::uint64_t sy_bits = regml::bit_cast<std::uint64_t>(sy);
            const std::uint64_t scale_bits = regml::bit_cast<std::uint64_t>(r_scale);
            const bool xform_hit = (s_dsi_fast_font.t_view_gen == view_gen_ &&
                                    s_dsi_fast_font.t_sx_bits == sx_bits &&
                                    s_dsi_fast_font.t_sy_bits == sy_bits &&
                                    s_dsi_fast_font.t_scale_bits == scale_bits);
            if (xform_hit || (dsi_pos_finite_double(view_sx_) && dsi_pos_finite_double(view_sy_))) {
                if (!xform_hit) {
                    const float f_scale = static_cast<float>(r_scale);
                    const float f_vsx = static_cast<float>(view_sx_);
                    const float f_vsy = static_cast<float>(view_sy_);
                    s_dsi_fast_font.t_view_gen = view_gen_;
                    s_dsi_fast_font.t_sx_bits = sx_bits;
                    s_dsi_fast_font.t_sy_bits = sy_bits;
                    s_dsi_fast_font.t_sx_raw = dsi_pack_exact_i32_or_bits(sx, sx_bits);
                    s_dsi_fast_font.t_sy_raw = dsi_pack_exact_i32_or_bits(sy, sy_bits);
                    s_dsi_fast_font.t_scale_bits = scale_bits;
                    s_dsi_fast_font.total_sx_q8 = dsi_fast_round_f(static_cast<float>(sx) * f_vsx * f_scale * 256.0f);
                    s_dsi_fast_font.total_sy_q8 = dsi_fast_round_f(static_cast<float>(sy) * f_vsy * f_scale * 256.0f);
                    const float f_vsx_256 = f_vsx * f_scale * 256.0f;
                    const float f_vsy_256 = f_vsy * f_scale * 256.0f;
                    const float f_ox_256 =
                        (static_cast<float>(port_x_) - static_cast<float>(view_x_) * f_vsx) * f_scale * 256.0f;
                    const float f_oy_256 =
                        (static_cast<float>(port_y_) - static_cast<float>(view_y_) * f_vsy) * f_scale * 256.0f;
                    s_dsi_fast_font.f_vsx_256 = f_vsx_256;
                    s_dsi_fast_font.f_vsy_256 = f_vsy_256;
                    s_dsi_fast_font.f_origin_x_256 = f_ox_256;
                    s_dsi_fast_font.f_origin_y_256 = f_oy_256;
                    const bool can_fix = std::fabs(f_vsx_256) <= 1024.0f &&
                                         std::fabs(f_vsy_256) <= 1024.0f &&
                                         std::fabs(f_ox_256) <= 524288.0f &&
                                         std::fabs(f_oy_256) <= 524288.0f;
                    s_dsi_fast_font.can_fix_xform = can_fix;
                    if (can_fix) {
                        s_dsi_fast_font.vsx_q16 = dsi_fast_round_f(f_vsx_256 * 256.0f);
                        s_dsi_fast_font.vsy_q16 = dsi_fast_round_f(f_vsy_256 * 256.0f);
                        s_dsi_fast_font.ox_q16 = dsi_fast_round_f(f_ox_256 * 256.0f);
                        s_dsi_fast_font.oy_q16 = dsi_fast_round_f(f_oy_256 * 256.0f);
                    }
                }
                if (ch < 128 &&
                    dsi_draw_text_char_fast(this, canvas, font, ch,
                                            regml::bit_cast<std::uint64_t>(x),
                                            regml::bit_cast<std::uint64_t>(y),
                                            color, alpha, sx_bits, sy_bits))
                    return;
            }
        }
    }
    auto draw_text_cold = [this](Canvas &canvas, int font, double x, double y, std::string_view text,
                                 unsigned color, double alpha, int halign, int valign,
                                 double sx, double sy, double angle) __attribute__((noinline)) {
#endif
    if (font < 0 || static_cast<std::size_t>(font) >= fonts_.size()) {
        canvas.color(color);
        canvas.alpha(alpha);
        canvas.text((x - view_x_) * view_sx_ + port_x_, (y - view_y_) * view_sy_ + port_y_, text,
                    sx * view_sx_, sy * view_sy_, angle, halign, valign);
        return;
    }
    if (text.empty() || alpha <= 0 || sx == 0 || sy == 0)
        return;
    const auto &f = fonts_[static_cast<std::size_t>(font)];
    const auto &atlas = *f.atlas;
    const double start = halign != 0 ? -text_width(font, text) * halign / 2.0 : 0.0;
    const bool has_newline =
        text.size() == 1 ? (text[0] == '\n' || text[0] == '#')
                         : (text.find('\n') != std::string_view::npos ||
                            text.find('#') != std::string_view::npos);
    const double font_h = (valign != 0 || has_newline) ? text_height(font) : 0.0;
    double lx = start, ly = valign != 0 ? -font_h * valign / 2.0 : 0.0;

#if REGML_WII || REGML_DSI || REGML_GX2
    if (canvas.gpu_target() && !f.page_per_glyph && angle == 0 && sx > 0 && sy > 0 && view_sx_ > 0 &&
        view_sy_ > 0 && alpha > 0 && !text.empty() && atlas.page >= 0 &&
        static_cast<std::size_t>(atlas.page) < pages_.size()) {
        const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                              (static_cast<std::uint32_t>(atlas.page) + 1U);
        int page_w = pages_[static_cast<std::size_t>(atlas.page)].width;
        int page_h = pages_[static_cast<std::size_t>(atlas.page)].height;
        const auto page_idx = static_cast<std::size_t>(atlas.page);
        const bool has_tp_page = page_idx < dsi_texpack_pages_.size() && dsi_texpack_pages_[page_idx].valid;
#if REGML_WII
        const bool cached = ensure_wii_gpu_page(atlas.page, page_key, page_w, page_h);
#elif REGML_DSI
        struct DsiFontResolveCache {
            int font = -1;
            std::uint32_t cache_gen = 0;
            std::uint32_t evict_gen = 0;
            bool use_subatlas = false;
            std::uint64_t active_key = 0;
            DsiTexHandle tex{};
        };
        static DsiFontResolveCache s_dsi_font_resolve{};
        DsiTexHandle dsi_tex{};
        std::uint64_t active_key = 0;
        bool use_font_subatlas = false;
        bool cached = false;
        if (s_dsi_font_resolve.font == font &&
            s_dsi_font_resolve.cache_gen == cache_generation_ &&
            s_dsi_font_resolve.evict_gen == g_dsi_evict_gen &&
            s_dsi_font_resolve.tex.gl_id > 0) {
            use_font_subatlas = s_dsi_font_resolve.use_subatlas;
            active_key = s_dsi_font_resolve.active_key;
            dsi_tex = s_dsi_font_resolve.tex;
            cached = true;
            if (page_w <= 0 || page_h <= 0)
                (void)page_dimensions(atlas.page, page_w, page_h);
        } else {
            int font_upload_w = 0;
            int font_upload_h = 0;
            use_font_subatlas =
                atlas.w > 0 && atlas.h > 0 && (has_tp_page || (atlas.w <= 512 && atlas.h <= 512)) &&
                dsi_gpu_font_atlas_size(atlas.w, atlas.h, font_upload_w, font_upload_h);
            const std::uint64_t base_active_key =
                use_font_subatlas
                    ? ((static_cast<std::uint64_t>(cache_generation_) << 32) | 0x80000000ULL |
                       static_cast<std::uint32_t>(font))
                    : page_key;
            active_key =
                (!use_font_subatlas)
                    ? (base_active_key ^ (static_cast<std::uint64_t>(atlas.x) << 48) ^ (static_cast<std::uint64_t>(atlas.y) << 32))
                    : base_active_key;
            if (use_font_subatlas) {
                dsi_tex = dsi_gpu_resolve_cached_image(active_key);
                if (dsi_tex.gl_id > 0) {
                    cached = true;
                    if (page_w <= 0 || page_h <= 0)
                        (void)page_dimensions(atlas.page, page_w, page_h);
                } else {
                    struct FailedFontEntry {
                        std::uint64_t key = 0;
                        std::uint32_t evict_gen = 0;
                    };
                    static FailedFontEntry s_failed_fonts[8]{};
                    static unsigned s_failed_font_next = 0;
                    bool recently_failed = false;
                    for (const auto &entry : s_failed_fonts) {
                        if (entry.key == active_key && entry.evict_gen == g_dsi_evict_gen) {
                            recently_failed = true;
                            break;
                        }
                    }
                    if (!recently_failed) {
                        const bool tp_ok = read_dsi_texpack_region_rgb5a1(
                            atlas.page, atlas.x, atlas.y, atlas.w, atlas.h, dsi_sub_pixels_u16_, nullptr, nullptr,
                            font_upload_w, font_upload_h);
                        if (tp_ok) {
                            if (page_w <= 0 || page_h <= 0)
                                (void)page_dimensions(atlas.page, page_w, page_h);
                            dsi_gpu_preload_font_rgb5a1(dsi_sub_pixels_u16_, font_upload_w, font_upload_h, active_key);
                            std::vector<std::uint16_t>().swap(dsi_sub_pixels_u16_);
                        } else {
                            const auto &page = load_page(atlas.page);
                            page_w = page.width;
                            page_h = page.height;
                            if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                                dsi_gpu_preload_image(page.pixels, page.width, atlas.x, atlas.y, atlas.w, atlas.h,
                                                      active_key);
                            }
                        }
                        dsi_tex = dsi_gpu_resolve_cached_image(active_key);
                        cached = dsi_tex.gl_id > 0;
                        if (!cached) {
                            s_failed_fonts[s_failed_font_next] = FailedFontEntry{active_key, g_dsi_evict_gen};
                            s_failed_font_next = (s_failed_font_next + 1u) & 7u;
                            static bool warned_font = false;
                            if (!warned_font) {
                                warned_font = true;
                                std::printf("DSi font miss f=%d p=%d %dx%d tp=%d\n",
                                            font, atlas.page, atlas.w, atlas.h, tp_ok ? 1 : 0);
                                std::fflush(stdout);
                            }
                        }
                    }
                }
            } else {
                cached = ensure_dsi_gpu_page(atlas.page, page_key, page_w, page_h);
                if (cached)
                    dsi_tex = dsi_gpu_resolve_cached_image(page_key);
            }
            if (cached && dsi_tex.gl_id > 0) {
                s_dsi_font_resolve = {font, cache_generation_, g_dsi_evict_gen,
                                      use_font_subatlas, active_key, dsi_tex};
            }
        }
#else
        bool cached = gx2::gx2_gpu_has_cached_image(page_key);
        if (!cached || page_w <= 0 || page_h <= 0) {
            const auto &page = load_page(atlas.page);
            page_w = page.width;
            page_h = page.height;
            if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
                cached = true;
            }
        }
#endif
        if (page_w > 0 && page_h > 0 && cached) {
            const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
            const int orig_w = has_tp_page ? static_cast<int>(dsi_texpack_pages_[page_idx].orig_w) : page_w;
            const int orig_h = has_tp_page ? static_cast<int>(dsi_texpack_pages_[page_idx].orig_h) : page_h;
            const float f_line_advance = static_cast<float>(font_h) + 2.0f;
            const float f_scale = static_cast<float>(canvas.render_scale());
            const float f_vsx = static_cast<float>(view_sx_);
            const float f_vsy = static_cast<float>(view_sy_);
            const float total_sx = static_cast<float>(sx) * f_vsx * f_scale;
            const float total_sy = static_cast<float>(sy) * f_vsy * f_scale;
            const float base_x = ((static_cast<float>(x) - static_cast<float>(view_x_)) * f_vsx +
                                  static_cast<float>(port_x_)) *
                                 f_scale;
            const float base_y = ((static_cast<float>(y) - static_cast<float>(view_y_)) * f_vsy +
                                  static_cast<float>(port_y_)) *
                                 f_scale;
            const float f_start = static_cast<float>(start);
            float flx = f_start;
            float fly = static_cast<float>(ly);
            float draw_y = base_y + fly * total_sy;
#if REGML_DSI
            auto fast_round = [](float v) -> std::int32_t {
                return static_cast<std::int32_t>(v >= 0.0f ? v + 0.5f : v - 0.5f);
            };
            struct FontCacheEntry {
                std::uint64_t key = 0;
                std::uint32_t evict_gen = 0;
                int used_w = 0;
                int used_h = 0;
                std::int32_t sx_q12 = 65536;
                std::int32_t sy_q12 = 65536;
                std::int32_t ox_q12 = 0;
                std::int32_t oy_q12 = 0;
            };
            static FontCacheEntry s_font_cache[4];
            const std::size_t cache_idx = static_cast<std::size_t>((active_key ^ (active_key >> 16)) & 3);
            auto &cached_entry = s_font_cache[cache_idx];
            std::int32_t dsi_sx_q12, dsi_sy_q12, dsi_ox_q12, dsi_oy_q12;
            if (cached_entry.key == active_key &&
                cached_entry.evict_gen == g_dsi_evict_gen &&
                cached_entry.used_w == dsi_tex.used_w &&
                cached_entry.used_h == dsi_tex.used_h) {
                dsi_sx_q12 = cached_entry.sx_q12;
                dsi_sy_q12 = cached_entry.sy_q12;
                dsi_ox_q12 = cached_entry.ox_q12;
                dsi_oy_q12 = cached_entry.oy_q12;
            } else {
                const double page_scale_x =
                    (orig_w == page_w) ? 1.0 : static_cast<double>(page_w) / static_cast<double>(orig_w);
                const double page_scale_y =
                    (orig_h == page_h) ? 1.0 : static_cast<double>(page_h) / static_cast<double>(orig_h);
                const int tex_src_w = use_font_subatlas ? atlas.w : page_w;
                const int tex_src_h = use_font_subatlas ? atlas.h : page_h;
                const double upload_scale_x =
                    (tex_src_w > 0 && dsi_tex.used_w > 0)
                        ? static_cast<double>(dsi_tex.used_w) / static_cast<double>(tex_src_w)
                        : 1.0;
                const double upload_scale_y =
                    (tex_src_h > 0 && dsi_tex.used_h > 0)
                        ? static_cast<double>(dsi_tex.used_h) / static_cast<double>(tex_src_h)
                        : 1.0;
                const double dsi_scale_x = page_scale_x * upload_scale_x;
                const double dsi_scale_y = page_scale_y * upload_scale_y;
                const double dsi_frac_x = f.has_orig_atlas
                                              ? (static_cast<double>(f.orig_atlas_x) * page_scale_x -
                                                 static_cast<double>(atlas.x))
                                              : 0.0;
                const double dsi_frac_y = f.has_orig_atlas
                                              ? (static_cast<double>(f.orig_atlas_y) * page_scale_y -
                                                 static_cast<double>(atlas.y))
                                              : 0.0;
                const double dsi_atlas_x = use_font_subatlas ? 0.0 : static_cast<double>(atlas.x);
                const double dsi_atlas_y = use_font_subatlas ? 0.0 : static_cast<double>(atlas.y);
                constexpr double kUvScaleQ12 = 16.0 * 4096.0;
                dsi_sx_q12 = static_cast<std::int32_t>(std::llround(dsi_scale_x * kUvScaleQ12));
                dsi_sy_q12 = static_cast<std::int32_t>(std::llround(dsi_scale_y * kUvScaleQ12));
                dsi_ox_q12 =
                    static_cast<std::int32_t>(std::llround((dsi_atlas_x + dsi_frac_x) * upload_scale_x * kUvScaleQ12));
                dsi_oy_q12 =
                    static_cast<std::int32_t>(std::llround((dsi_atlas_y + dsi_frac_y) * upload_scale_y * kUvScaleQ12));
                cached_entry.key = active_key;
                cached_entry.evict_gen = g_dsi_evict_gen;
                cached_entry.used_w = dsi_tex.used_w;
                cached_entry.used_h = dsi_tex.used_h;
                cached_entry.sx_q12 = dsi_sx_q12;
                cached_entry.sy_q12 = dsi_sy_q12;
                cached_entry.ox_q12 = dsi_ox_q12;
                cached_entry.oy_q12 = dsi_oy_q12;
            }
            if (dsi_tex.gl_id > 0 &&
                !(s_dsi_fast_font.owner == this && s_dsi_fast_font.font == font &&
                  s_dsi_fast_font.cache_gen == cache_generation_ &&
                  s_dsi_fast_font.evict_gen == g_dsi_evict_gen &&
                  s_dsi_fast_font.gl_id == dsi_tex.gl_id &&
                  s_dsi_fast_font.sx_q12 == dsi_sx_q12 &&
                  s_dsi_fast_font.sy_q12 == dsi_sy_q12 &&
                  s_dsi_fast_font.ox_q12_r == dsi_ox_q12 + 2048 &&
                  s_dsi_fast_font.oy_q12_r == dsi_oy_q12 + 2048)) {
                s_dsi_fast_font = DsiFastFontState{};
                s_dsi_fast_font.owner = this;
                s_dsi_fast_font.cache_gen_ptr = &cache_generation_;
                s_dsi_fast_font.view_gen_ptr = &view_gen_;
                s_dsi_fast_font.font = font;
                s_dsi_fast_font.cache_gen = cache_generation_;
                s_dsi_fast_font.evict_gen = g_dsi_evict_gen;
                s_dsi_fast_font.gl_id = dsi_tex.gl_id;
                s_dsi_fast_font.sx_q12 = dsi_sx_q12;
                s_dsi_fast_font.sy_q12 = dsi_sy_q12;
                s_dsi_fast_font.ox_q12_r = dsi_ox_q12 + 2048;
                s_dsi_fast_font.oy_q12_r = dsi_oy_q12 + 2048;
                for (std::size_t ci = 0; ci < 128; ++ci) {
                    auto &fg = s_dsi_fast_glyphs[ci];
                    if (ci == '\n' || ci == '#' || !f.has_glyph[ci]) {
                        fg.w = 0;
                        continue;
                    }
                    const auto &gg = f.glyphs[ci];
                    if (gg.w <= 0 || gg.h <= 0) {
                        fg.w = 0;
                        continue;
                    }
                    const std::int16_t s0 =
                        static_cast<std::int16_t>(((dsi_ox_q12 + gg.x * dsi_sx_q12 + 2048) >> 12) + 1);
                    const std::int16_t t0 =
                        static_cast<std::int16_t>(((dsi_oy_q12 + gg.y * dsi_sy_q12 + 2048) >> 12) + 1);
                    const std::int16_t s1 = static_cast<std::int16_t>(
                        std::max<std::int32_t>(s0, ((dsi_ox_q12 + (gg.x + gg.w) * dsi_sx_q12 + 2048) >> 12) - 1));
                    const std::int16_t t1 = static_cast<std::int16_t>(
                        std::max<std::int32_t>(t0, ((dsi_oy_q12 + (gg.y + gg.h) * dsi_sy_q12 + 2048) >> 12) - 1));
                    fg = {s0, t0, s1, t1, gg.offset, gg.w, gg.h, 0};
                }
            }
            const int alpha_i = fast_round(static_cast<float>(alpha) * 255.0f);
            const std::uint8_t dsi_alpha8 = static_cast<std::uint8_t>(alpha_i < 0 ? 0 : (alpha_i > 255 ? 255 : alpha_i));
            const std::int32_t total_sx_q8 = fast_round(total_sx * 256.0f);
            const std::int32_t total_sy_q8 = fast_round(total_sy * 256.0f);
            const std::int32_t base_x_q8 = fast_round(base_x * 256.0f);
            const std::int32_t base_y_q8 = fast_round(base_y * 256.0f);
            std::int32_t flx_i = fast_round(f_start);
            std::int32_t fly_i = fast_round(fly);
            const std::int32_t start_i = flx_i;
            const std::int32_t adv_i = fast_round(f_line_advance);
            std::int32_t draw_y_q8 = base_y_q8 + fly_i * total_sy_q8;
#else
            const float inv_w = 1.0f / static_cast<float>(page_w);
            const float inv_h = 1.0f / static_cast<float>(page_h);
            const float inv_orig_w = 1.0f / static_cast<float>(orig_w);
            const float inv_orig_h = 1.0f / static_cast<float>(orig_h);
#endif
#if REGML_DSI
            constexpr std::size_t kGlyphBatch = 32;
            static DsiSubQuad s_glyph_quads[kGlyphBatch];
            std::size_t glyph_quad_count = 0;
            auto flush_glyph_quads = [&]() {
                if (glyph_quad_count > 0) {
                    dsi_gpu_draw_sub_quads_fixed(dsi_tex.gl_id, s_glyph_quads, glyph_quad_count, tint, dsi_alpha8);
                    glyph_quad_count = 0;
                }
            };
            const std::int32_t min_w_q8 = std::max<std::int32_t>(256, canvas.width());
            const std::int32_t min_h_q8 = std::max<std::int32_t>(256, (canvas.height() * 4 + 1) / 3);
            for (char raw : text) {
                const auto ch = static_cast<unsigned char>(raw);
                if (ch == '\n' || ch == '#') {
                    flx_i = start_i;
                    fly_i += adv_i;
                    draw_y_q8 = base_y_q8 + fly_i * total_sy_q8;
                    continue;
                }
                if (!f.has_glyph[ch])
                    continue;
                const auto &g = f.glyphs[ch];
                if (g.w > 0 && g.h > 0) {
                    if (dsi_tex.gl_id > 0) {
                        if (glyph_quad_count >= kGlyphBatch) {
                            flush_glyph_quads();
                        }
                        auto &q = s_glyph_quads[glyph_quad_count++];
                        q.x_q8 = base_x_q8 + (flx_i + g.offset) * total_sx_q8;
                        q.y_q8 = draw_y_q8;
                        q.w_q8 = std::max<std::int32_t>(min_w_q8, static_cast<std::int32_t>(g.w) * total_sx_q8);
                        q.h_q8 = std::max<std::int32_t>(min_h_q8, static_cast<std::int32_t>(g.h) * total_sy_q8);
                        const std::int16_t s0_q4 =
                            static_cast<std::int16_t>(((dsi_ox_q12 + g.x * dsi_sx_q12 + 2048) >> 12) + 1);
                        const std::int16_t t0_q4 =
                            static_cast<std::int16_t>(((dsi_oy_q12 + g.y * dsi_sy_q12 + 2048) >> 12) + 1);
                        const std::int16_t s1_q4 = static_cast<std::int16_t>(
                            std::max<std::int32_t>(s0_q4, ((dsi_ox_q12 + (g.x + g.w) * dsi_sx_q12 + 2048) >> 12) - 1));
                        const std::int16_t t1_q4 = static_cast<std::int16_t>(
                            std::max<std::int32_t>(t0_q4, ((dsi_oy_q12 + (g.y + g.h) * dsi_sy_q12 + 2048) >> 12) - 1));
                        q.s0_q4 = s0_q4;
                        q.t0_q4 = t0_q4;
                        q.s1_q4 = s1_q4;
                        q.t1_q4 = t1_q4;
                    } else {
                        const int gx = orig_w != page_w ? static_cast<int>(g.x * page_w / orig_w) : g.x;
                        const int gy = orig_h != page_h ? static_cast<int>(g.y * page_h / orig_h) : g.y;
                        const int gw = orig_w != page_w ? std::max(1, static_cast<int>(g.w * page_w / orig_w)) : g.w;
                        const int gh = orig_h != page_h ? std::max(1, static_cast<int>(g.h * page_h / orig_h)) : g.h;
                        Region r{atlas.x + gx, atlas.y + gy, gw, gh, 0, 0, g.w, g.h, atlas.page};
                        r.alpha_mode = g.alpha_mode;
                        blit(canvas, r, x + (flx_i + g.offset) * sx, y + fly_i * sy, sx, sy, 0, color, alpha);
                        g.alpha_mode = r.alpha_mode;
                    }
                }
                flx_i += g.shift;
            }
            flush_glyph_quads();
#else
            for (char raw : text) {
                const auto ch = static_cast<unsigned char>(raw);
                if (ch == '\n' || ch == '#') {
                    flx = f_start;
                    fly += f_line_advance;
                    draw_y = base_y + fly * total_sy;
                    continue;
                }
                if (!f.has_glyph[ch])
                    continue;
                const auto &g = f.glyphs[ch];
                if (g.w > 0 && g.h > 0) {
                    const float draw_x = base_x + (flx + static_cast<float>(g.offset)) * total_sx;
                    const float draw_w = static_cast<float>(g.w) * total_sx;
                    const float draw_h = static_cast<float>(g.h) * total_sy;
#if REGML_WII
                    const float u0 = static_cast<float>(atlas.x) * inv_w + static_cast<float>(g.x) * inv_orig_w;
                    const float v0 = static_cast<float>(atlas.y) * inv_h + static_cast<float>(g.y) * inv_orig_h;
                    const float u1 =
                        static_cast<float>(atlas.x) * inv_w + static_cast<float>(g.x + g.w) * inv_orig_w;
                    const float v1 =
                        static_cast<float>(atlas.y) * inv_h + static_cast<float>(g.y + g.h) * inv_orig_h;
                    if (!wii_gpu_cached_sub_image(draw_x, draw_y, draw_w, draw_h,
                                                  u0, v0, u1, v1, tint, alpha, page_key)) {
                        Region r{atlas.x + g.x, atlas.y + g.y, g.w, g.h, 0, 0, g.w, g.h, atlas.page};
                        r.alpha_mode = g.alpha_mode;
                        blit(canvas, r, x + (flx + g.offset) * sx, y + fly * sy, sx, sy, 0, color, alpha);
                        g.alpha_mode = r.alpha_mode;
                    }
#else
                    const float u0 = static_cast<float>(atlas.x) * inv_w + static_cast<float>(g.x) * inv_orig_w;
                    const float v0 = static_cast<float>(atlas.y) * inv_h + static_cast<float>(g.y) * inv_orig_h;
                    const float u1 =
                        static_cast<float>(atlas.x) * inv_w + static_cast<float>(g.x + g.w) * inv_orig_w;
                    const float v1 =
                        static_cast<float>(atlas.y) * inv_h + static_cast<float>(g.y + g.h) * inv_orig_h;
                    gx2::gx2_gpu_cached_sub_image(draw_x, draw_y, draw_w, draw_h,
                                                  u0, v0, u1, v1, tint, alpha, page_key);
#endif
                }
                flx += static_cast<float>(g.shift);
            }
#endif
            return;
        }
    }
#endif
    const auto rad = angle * 3.141592653589793 / 180;
    const auto c = angle == 0 ? 1.0 : std::cos(rad), s = angle == 0 ? 0.0 : std::sin(rad);
    const double line_advance = text_height(font) + 2;
    for (char raw : text) {
        const auto ch = static_cast<unsigned char>(raw);
        if (ch == '\n' || ch == '#') {
            lx = start;
            ly += line_advance;
            continue;
        }
        if (!f.has_glyph[ch])
            continue;
        const auto &g = f.glyphs[ch];
        if (g.w > 0 && g.h > 0) {
            Region r{atlas.x + g.x,
                     atlas.y + g.y,
                     g.w,
                     g.h,
                     0,
                     0,
                     g.w,
                     g.h,
                     f.page_per_glyph ? static_cast<int>(g.page) : atlas.page};
            r.alpha_mode = g.alpha_mode;
            const auto ox = (lx + g.offset) * sx, oy = ly * sy;
            blit(canvas, r, x + ox * c + oy * s, y - ox * s + oy * c, sx, sy, angle, color, alpha);
            g.alpha_mode = r.alpha_mode;
        }
        lx += g.shift;
    }
#if REGML_DSI
    };
    draw_text_cold(canvas, font, x, y, text, color, alpha, halign, valign, sx, sy, angle);
#endif
}
} // namespace regml
