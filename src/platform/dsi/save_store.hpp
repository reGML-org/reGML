#pragma once

#if REGML_DSI
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace regml {

void dsi_save_store_init() noexcept;
bool dsi_raw_save_active() noexcept;
bool dsi_raw_save_exists(std::string_view name) noexcept;
bool dsi_raw_save_read(std::string_view name, std::string &out) noexcept;
bool dsi_raw_save_write(std::string_view name, std::string_view data) noexcept;
bool dsi_raw_save_delete(std::string_view name) noexcept;

} // namespace regml

#ifdef REGML_SAVE_STORE_IMPL
#include <cstdio>
#include <cstring>
#include <nds.h>

namespace regml {

namespace {
// do not touch sector 0
constexpr std::uint32_t kSaveHdrSector = 38u;
constexpr std::uint32_t kSaveDataSector = 39u;
constexpr std::uint32_t kSaveDataSectors = 24u;
constexpr std::size_t kSaveDataCap = static_cast<std::size_t>(kSaveDataSectors) * 512u;
constexpr std::size_t kSaveMaxFiles = 12u;
constexpr char kSaveMagic[8] = {'R', 'G', 'M', 'L', 'S', 'A', 'V', '1'};

struct RawSaveEntry {
    char name[24];
    std::uint32_t offset;
    std::uint32_t size;
};

struct RawSaveHeader {
    char magic[8];
    std::uint32_t seq;
    std::uint32_t crc;
    std::uint16_t count;
    std::uint16_t pad;
    RawSaveEntry entries[kSaveMaxFiles];
};

alignas(32) unsigned char g_save_sec[512]{};
alignas(32) unsigned char g_save_blob[kSaveDataCap]{};
RawSaveHeader g_save_hdr{};
bool g_save_raw_active = false;

[[gnu::section(".twl"), gnu::optimize("Os")]]
std::uint32_t save_crc32(const unsigned char *buf, std::size_t len) noexcept {
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) {
        c ^= buf[i];
        for (int b = 0; b < 8; ++b)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
void norm_name(std::string_view src, char out[24]) noexcept {
    const auto slash = src.find_last_of("/\\");
    if (slash != std::string_view::npos)
        src = src.substr(slash + 1);
    std::memset(out, 0, 24);
    const std::size_t n = src.size() < 23u ? src.size() : 23u;
    for (std::size_t i = 0; i < n; ++i) {
        char ch = src[i];
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
        out[i] = ch;
    }
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
std::uint32_t used_bytes() noexcept {
    std::uint32_t end = 0u;
    for (std::uint16_t i = 0; i < g_save_hdr.count; ++i) {
        const auto e = g_save_hdr.entries[i].offset + g_save_hdr.entries[i].size;
        if (e > end)
            end = e;
    }
    return end;
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
int find_entry(const char key[24]) noexcept {
    for (std::uint16_t i = 0; i < g_save_hdr.count; ++i)
        if (std::strcmp(g_save_hdr.entries[i].name, key) == 0)
            return static_cast<int>(i);
    return -1;
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
bool save_commit() noexcept {
    if (!g_save_raw_active)
        return false;
    std::memcpy(g_save_hdr.magic, kSaveMagic, 8);
    ++g_save_hdr.seq;
    const std::uint32_t len = used_bytes();
    g_save_hdr.crc = len ? save_crc32(g_save_blob, len) : 0u;
    const std::uint32_t secs = (len + 511u) >> 9;
    for (std::uint32_t s = 0; s < secs; ++s) {
        std::memcpy(g_save_sec, g_save_blob + (static_cast<std::size_t>(s) << 9), 512);
        if (!blkDevWriteSectors(BlkDevice_TwlSdCard, g_save_sec, kSaveDataSector + s, 1u))
            return false;
    }
    std::memset(g_save_sec, 0, 512);
    std::memcpy(g_save_sec, &g_save_hdr, sizeof(g_save_hdr));
    return blkDevWriteSectors(BlkDevice_TwlSdCard, g_save_sec, kSaveHdrSector, 1u);
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
void remove_entry(int idx) noexcept {
    const auto &rm = g_save_hdr.entries[idx];
    const std::uint32_t rm_off = rm.offset;
    const std::uint32_t rm_sz = rm.size;
    const std::uint32_t total = used_bytes();
    if (rm_off + rm_sz < total)
        std::memmove(g_save_blob + rm_off, g_save_blob + rm_off + rm_sz, total - (rm_off + rm_sz));
    for (std::uint16_t i = static_cast<std::uint16_t>(idx); i + 1 < g_save_hdr.count; ++i)
        g_save_hdr.entries[i] = g_save_hdr.entries[i + 1];
    --g_save_hdr.count;
    for (std::uint16_t i = 0; i < g_save_hdr.count; ++i)
        if (g_save_hdr.entries[i].offset > rm_off)
            g_save_hdr.entries[i].offset -= rm_sz;
}
} // namespace

[[gnu::section(".twl"), gnu::optimize("Os")]]
void dsi_save_store_init() noexcept {
    g_save_raw_active = false;
    std::memset(&g_save_hdr, 0, sizeof(g_save_hdr));
    // this because emulators i use currently are inaccurate as FUCK
    if (blkDevGetSectorCount(BlkDevice_TwlSdCard) != 245504u)
        return;
    if (!blkDevReadSectors(BlkDevice_TwlSdCard, g_save_sec, 0u, 1u))
        return;
    std::uint32_t part0_start = 0u;
    std::memcpy(&part0_start, g_save_sec + 0x1C6, 4);
    if (part0_start < 63u)
        return;
    if (!blkDevReadSectors(BlkDevice_TwlSdCard, g_save_sec, kSaveHdrSector, 1u))
        return;
    bool all_zero = true;
    for (std::size_t i = 0; i < 512; ++i) {
        if (g_save_sec[i] != 0u) {
            all_zero = false;
            break;
        }
    }
    if (!all_zero) {
        RawSaveHeader tmp{};
        std::memcpy(&tmp, g_save_sec, sizeof(tmp));
        if (std::memcmp(tmp.magic, kSaveMagic, 8) != 0 || tmp.count > kSaveMaxFiles)
            return;
        std::uint32_t max_end = 0u;
        for (std::uint16_t i = 0; i < tmp.count; ++i) {
            if (tmp.entries[i].size > kSaveDataCap ||
                tmp.entries[i].offset > kSaveDataCap - tmp.entries[i].size)
                return;
            const auto e = tmp.entries[i].offset + tmp.entries[i].size;
            if (e > max_end)
                max_end = e;
        }
        const std::uint32_t secs = (max_end + 511u) >> 9;
        for (std::uint32_t s = 0; s < secs; ++s) {
            if (!blkDevReadSectors(BlkDevice_TwlSdCard, g_save_sec, kSaveDataSector + s, 1u))
                return;
            std::memcpy(g_save_blob + (static_cast<std::size_t>(s) << 9), g_save_sec, 512);
        }
        const std::uint32_t crc = max_end ? save_crc32(g_save_blob, max_end) : 0u;
        if (crc == tmp.crc)
            g_save_hdr = tmp;
    }
    g_save_raw_active = true;
    std::printf("SAVE: raw OK (%u)\n", static_cast<unsigned>(g_save_hdr.count));
    std::fflush(stdout);
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
bool dsi_raw_save_active() noexcept {
    return g_save_raw_active;
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
bool dsi_raw_save_exists(std::string_view name) noexcept {
    if (!g_save_raw_active)
        return false;
    char key[24];
    norm_name(name, key);
    return find_entry(key) >= 0;
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
bool dsi_raw_save_read(std::string_view name, std::string &out) noexcept {
    if (!g_save_raw_active)
        return false;
    char key[24];
    norm_name(name, key);
    const int idx = find_entry(key);
    if (idx < 0)
        return false;
    const auto &e = g_save_hdr.entries[idx];
    out.assign(reinterpret_cast<const char *>(g_save_blob + e.offset), e.size);
    return true;
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
bool dsi_raw_save_write(std::string_view name, std::string_view data) noexcept {
    if (!g_save_raw_active || data.size() > kSaveDataCap)
        return false;
    char key[24];
    norm_name(name, key);
    const int old_idx = find_entry(key);
    const std::uint32_t cur_used = used_bytes();
    const std::uint32_t old_sz = (old_idx >= 0) ? g_save_hdr.entries[old_idx].size : 0u;
    const std::uint16_t next_cnt = (old_idx >= 0) ? g_save_hdr.count : static_cast<std::uint16_t>(g_save_hdr.count + 1u);
    if (next_cnt > kSaveMaxFiles || cur_used - old_sz > kSaveDataCap - data.size())
        return false;
    if (old_idx >= 0)
        remove_entry(old_idx);
    const std::uint32_t off = used_bytes();
    auto &ne = g_save_hdr.entries[g_save_hdr.count++];
    std::memcpy(ne.name, key, 24);
    ne.offset = off;
    ne.size = static_cast<std::uint32_t>(data.size());
    if (!data.empty())
        std::memcpy(g_save_blob + off, data.data(), data.size());
    return save_commit();
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
bool dsi_raw_save_delete(std::string_view name) noexcept {
    if (!g_save_raw_active)
        return false;
    char key[24];
    norm_name(name, key);
    const int idx = find_entry(key);
    if (idx >= 0) {
        remove_entry(idx);
        return save_commit();
    }
    return true;
}

} // namespace regml
#endif
#endif
