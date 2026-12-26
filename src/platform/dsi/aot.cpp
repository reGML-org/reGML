#include "aot.hpp"
#if REGML_DSI
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <malloc.h>
#include <nds.h>

namespace regml {
char g_dsi_aot_load_status[24] = "no_call";
namespace {

bool g_aot_enabled = true;

} // namespace

void dsi_aot_set_enabled(bool enabled) noexcept { g_aot_enabled = enabled; }
bool dsi_aot_is_enabled() noexcept { return g_aot_enabled; }

DsiAotRuntime::~DsiAotRuntime() { unload(); }

void DsiAotRuntime::unload() noexcept {
    if (code_blob_) {
        std::free(code_blob_);
        code_blob_ = nullptr;
    }
    code_bytes_ = 0;
    entries_.clear();
    path_.clear();
    header_ = {};
}

bool DsiAotRuntime::load(const std::filesystem::path &package_path, std::uint32_t data_win_size) {
    unload();
    const auto aot_path = package_path.parent_path() / "regml-code.bin";
    std::ifstream in(aot_path, std::ios::binary);
    if (!in) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "missing");
        return false;
    }

    aot::Header hdr{};
    if (!in.read(reinterpret_cast<char *>(&hdr), sizeof(hdr))) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "bad_hdr");
        return false;
    }
    if (hdr.magic != aot::kMagic) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "bad_magic");
        return false;
    }
    if (hdr.abi_version != aot::kAbiVersion) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "abi_%lu",
                      static_cast<unsigned long>(hdr.abi_version));
        return false;
    }
    if (hdr.data_win_size != data_win_size) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "dw_mismatch");
        return false;
    }
    if (hdr.entry_count == 0 || hdr.code_bytes == 0 || hdr.code_bytes > 1024u * 1024u) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "bad_cnt");
        return false;
    }

    std::vector<aot::Entry> raw_entries(hdr.entry_count);
    if (!in.read(reinterpret_cast<char *>(raw_entries.data()),
                 static_cast<std::streamsize>(raw_entries.size() * sizeof(aot::Entry)))) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "short_ent");
        return false;
    }

    const std::size_t alloc_size = (hdr.code_bytes + 31u) & ~std::size_t{31u};
    void *blob = ::memalign(32, alloc_size);
    if (!blob) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "oom_%luK",
                      static_cast<unsigned long>(alloc_size / 1024u));
        return false;
    }
    std::memset(blob, 0, alloc_size);
    if (!in.read(reinterpret_cast<char *>(blob), static_cast<std::streamsize>(hdr.code_bytes))) {
        std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "short_code");
        std::free(blob);
        return false;
    }

    DC_FlushRange(blob, alloc_size);
    IC_InvalidateRange(blob, alloc_size);

    entries_.reserve(raw_entries.size());
    const auto *base = static_cast<const std::uint8_t *>(blob);
    for (const auto &re : raw_entries) {
        if (re.code_offset >= hdr.code_bytes || re.code_size == 0 ||
            re.code_offset + re.code_size > hdr.code_bytes || (re.code_offset & 1u) != 0) {
            std::free(blob);
            entries_.clear();
            return false;
        }
        DsiAotEntryRuntime rt{};
        rt.code_id = re.code_id;
        rt.fn = reinterpret_cast<aot::AotEntryFn>(
            reinterpret_cast<std::uintptr_t>(base + re.code_offset) | std::uintptr_t{1});
        rt.code_offset = re.code_offset;
        rt.code_size = re.code_size;
        rt.bytecode_hash = re.bytecode_hash;
        rt.expected_local_count = re.expected_local_count;
        rt.flags = re.flags;
        rt.debug_first = re.debug_first;
        rt.debug_count = re.debug_count;
        rt.compiled_ops = re.compiled_ops;
        entries_.push_back(rt);
    }

    code_blob_ = blob;
    code_bytes_ = hdr.code_bytes;
    header_ = hdr;
    path_ = aot_path;
    std::snprintf(g_dsi_aot_load_status, sizeof(g_dsi_aot_load_status), "ok_%lu",
                  static_cast<unsigned long>(entries_.size()));
    std::printf("AOT: loaded %lu scripts (%lu B Thumb-1)\n",
                static_cast<unsigned long>(entries_.size()),
                static_cast<unsigned long>(code_bytes_));
    std::fflush(stdout);
    return true;
}

const DsiAotEntryRuntime *DsiAotRuntime::find_entry(std::uint32_t code_id) const noexcept {
    if (entries_.empty())
        return nullptr;
    auto it = std::lower_bound(entries_.begin(), entries_.end(), code_id,
                               [](const DsiAotEntryRuntime &e, std::uint32_t id) {
                                   return e.code_id < id;
                               });
    if (it == entries_.end() || it->code_id != code_id)
        return nullptr;
    return &(*it);
}

std::string DsiAotRuntime::format_deopt_detail(const DsiAotEntryRuntime &entry,
                                               std::uint32_t gml_pc,
                                               std::uint8_t reason) const {
    std::string out = std::string(aot::deopt_reason_name(reason)) + " @ pc=" + std::to_string(gml_pc);
    if (path_.empty() || entry.debug_count == 0 || header_.debug_entry_count == 0)
        return out;
    std::ifstream in(path_, std::ios::binary);
    if (!in)
        return out;
    const auto table_off = static_cast<std::streamoff>(
        header_.debug_offset + static_cast<std::size_t>(entry.debug_first) * sizeof(aot::DebugEntry));
    in.seekg(table_off);
    if (!in)
        return out;
    std::vector<aot::DebugEntry> dbg(entry.debug_count);
    if (!in.read(reinterpret_cast<char *>(dbg.data()),
                 static_cast<std::streamsize>(dbg.size() * sizeof(aot::DebugEntry)))) {
        return out;
    }
    const aot::DebugEntry *match = nullptr;
    for (const auto &d : dbg) {
        if (d.gml_pc == gml_pc) {
            match = &d;
            break;
        }
        if (d.gml_pc < gml_pc)
            match = &d;
    }
    if (!match || match->text_offset == std::numeric_limits<std::uint32_t>::max() ||
        match->text_offset >= header_.debug_string_bytes) {
        return out;
    }
    const auto str_pos = static_cast<std::streamoff>(
        header_.debug_offset +
        static_cast<std::size_t>(header_.debug_entry_count) * sizeof(aot::DebugEntry) +
        match->text_offset);
    in.seekg(str_pos);
    char buf[128]{};
    in.read(buf, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    if (buf[0] != '\0') {
        out += " (insn #" + std::to_string(match->gml_insn_index) + ": " + buf + ")";
    }
    return out;
}

} // namespace regml
#endif
