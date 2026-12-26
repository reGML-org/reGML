#pragma once
#if REGML_DSI
#include "aot_format.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace regml {

struct DsiAotEntryRuntime {
    std::uint32_t code_id = 0;
    aot::AotEntryFn fn = nullptr;
    std::uint32_t code_offset = 0;
    std::uint32_t code_size = 0;
    std::uint64_t bytecode_hash = 0;
    std::uint16_t expected_local_count = 0;
    std::uint16_t flags = 0;
    std::uint16_t debug_first = 0;
    std::uint16_t debug_count = 0;
    std::uint16_t compiled_ops = 0;
    mutable std::uint8_t hash_state = 0; // 0=unchecked, 1=ok, 2=mismatch
};

class DsiAotRuntime {
  public:
    DsiAotRuntime() = default;
    ~DsiAotRuntime();
    DsiAotRuntime(const DsiAotRuntime &) = delete;
    DsiAotRuntime &operator=(const DsiAotRuntime &) = delete;

    // Loads regml-code.bin beside data.win if present and valid.
    // Never fails boot: returns false and leaves normal VM active on any mismatch.
    bool load(const std::filesystem::path &package_path, std::uint32_t data_win_size);
    void unload() noexcept;

    [[nodiscard]] bool active() const noexcept { return code_blob_ != nullptr && !entries_.empty(); }
    [[nodiscard]] std::size_t entry_count() const noexcept { return entries_.size(); }
    [[nodiscard]] std::size_t code_bytes() const noexcept { return code_bytes_; }

    [[nodiscard]] const DsiAotEntryRuntime *find_entry(std::uint32_t code_id) const noexcept;

    // Lazily reads cold DebugMap from SD only when formatting a real error or crash.
    std::string format_deopt_detail(const DsiAotEntryRuntime &entry,
                                    std::uint32_t gml_pc,
                                    std::uint8_t reason) const;

  private:
    std::filesystem::path path_;
    aot::Header header_{};
    void *code_blob_ = nullptr;
    std::size_t code_bytes_ = 0;
    std::vector<DsiAotEntryRuntime> entries_;
};

void dsi_aot_set_enabled(bool enabled) noexcept;
bool dsi_aot_is_enabled() noexcept;

} // namespace regml
#endif
