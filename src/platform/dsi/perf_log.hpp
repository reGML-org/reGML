#pragma once

#ifndef REGML_DSI_PERF_LOG
#define REGML_DSI_PERF_LOG 0
#endif

#if REGML_DSI_PERF_LOG

#include <cstddef>
#include <cstdint>

namespace regml {

void dsi_perf_log_init() noexcept;
void dsi_perf_log_flush() noexcept;
void dsi_perf_log_printf(const char *fmt, ...) noexcept;

} // namespace regml

#ifdef REGML_PERF_LOG_IMPL
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <nds.h>

namespace regml {

namespace {
// raw mbr gap because fopen wb wedges no$gba's sd driver.. stays off unless that perf log is 1, which i hate because its for debugging either way
constexpr std::uint32_t kPerfStartSector = 10u;
constexpr std::uint32_t kPerfSectorCount = 28u;
constexpr std::size_t kPerfFileCap = static_cast<std::size_t>(kPerfSectorCount) * 512u;

alignas(32) char g_perf_sec[512]{};
std::size_t g_perf_pos = 0u;
std::uint32_t g_perf_loaded_sec = 0xFFFFFFFFu;
bool g_perf_ready = false;
bool g_perf_dirty = false;

[[gnu::section(".twl"), gnu::optimize("Os")]]
bool perf_write_sec(std::uint32_t sec_idx) noexcept {
    if (!blkDevWriteSectors(BlkDevice_TwlSdCard, g_perf_sec, kPerfStartSector + sec_idx, 1u)) {
        g_perf_ready = false;
        return false;
    }
    g_perf_dirty = false;
    return true;
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
bool perf_flush_cur() noexcept {
    if (!g_perf_ready || !g_perf_dirty)
        return true;
    const std::uint32_t sec_idx = static_cast<std::uint32_t>(g_perf_pos >> 9);
    if (sec_idx >= kPerfSectorCount) {
        g_perf_ready = false;
        return false;
    }
    return perf_write_sec(sec_idx);
}
} // namespace

[[gnu::section(".twl"), gnu::optimize("Os")]]
void dsi_perf_log_flush() noexcept {
    if (g_perf_ready)
        perf_flush_cur();
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
void dsi_perf_log_init() noexcept {
    g_perf_ready = false;
    g_perf_dirty = false;
    g_perf_pos = 0u;
    g_perf_loaded_sec = 0xFFFFFFFFu;

    static constexpr char kMagic[] = "REGML_PERF_SLOT\n";
    static constexpr char kHdr[] = "reGML DSi perf log\n";

    const char *err = nullptr;
    if (!blkDevIsPresent(BlkDevice_TwlSdCard)) {
        err = "no sd";
    } else if (!blkDevReadSectors(BlkDevice_TwlSdCard, g_perf_sec, kPerfStartSector, 1u)) {
        err = "rd fail";
    } else if (std::memcmp(g_perf_sec, kMagic, sizeof(kMagic) - 1u) != 0 &&
               std::memcmp(g_perf_sec, kHdr, sizeof(kHdr) - 1u) != 0) {
        err = "no slot";
    } else {
        std::memset(g_perf_sec, ' ', sizeof(g_perf_sec));
        std::memcpy(g_perf_sec, kHdr, sizeof(kHdr) - 1u);
        g_perf_sec[sizeof(g_perf_sec) - 1u] = '\n';
        if (!perf_write_sec(0u)) {
            err = "wr fail";
        } else {
            std::memset(g_perf_sec, 0, sizeof(g_perf_sec));
            if (!blkDevReadSectors(BlkDevice_TwlSdCard, g_perf_sec, kPerfStartSector, 1u) ||
                std::memcmp(g_perf_sec, kHdr, sizeof(kHdr) - 1u) != 0) {
                err = "vrf fail";
            }
        }
    }
    if (err) {
        std::printf("PERF: %s\n", err);
        std::fflush(stdout);
        return;
    }
    g_perf_loaded_sec = 0u;
    g_perf_pos = sizeof(kHdr) - 1u;
    g_perf_ready = true;
    std::printf("PERF: OK\n");
    std::fflush(stdout);
}

[[gnu::section(".twl"), gnu::optimize("Os")]]
void dsi_perf_log_printf(const char *fmt, ...) noexcept {
    if (!g_perf_ready || !fmt)
        return;
    char tmp[160];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);
    if (n <= 0)
        return;
    std::size_t rem = static_cast<std::size_t>(n) < sizeof(tmp)
                          ? static_cast<std::size_t>(n)
                          : (sizeof(tmp) - 1u);
    const char *src = tmp;
    while (rem > 0u && g_perf_ready) {
        if (g_perf_pos >= kPerfFileCap) {
            perf_flush_cur();
            g_perf_ready = false;
            return;
        }
        const std::uint32_t sec_idx = static_cast<std::uint32_t>(g_perf_pos >> 9);
        const std::size_t sec_off = g_perf_pos & 511u;
        if (sec_idx != g_perf_loaded_sec) {
            if (!perf_flush_cur())
                return;
            std::memset(g_perf_sec, ' ', sizeof(g_perf_sec));
            g_perf_loaded_sec = sec_idx;
        }
        const std::size_t space = 512u - sec_off;
        const std::size_t chunk = rem < space ? rem : space;
        std::memcpy(g_perf_sec + sec_off, src, chunk);
        g_perf_pos += chunk;
        src += chunk;
        rem -= chunk;
        g_perf_dirty = true;
        if ((g_perf_pos & 511u) == 0u && !perf_write_sec(sec_idx))
            return;
    }
}

} // namespace regml
#endif

#else

namespace regml {
inline void dsi_perf_log_init() noexcept {}
inline void dsi_perf_log_flush() noexcept {}
inline void dsi_perf_log_printf(const char *, ...) noexcept {}
} // namespace regml

#endif
