#include "gpu.hpp"

#if REGML_DSI
#include "lookup.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <nds.h>
#include <vector>

#ifndef REGML_DSI_GPU_PROF
#define REGML_DSI_GPU_PROF 0
#endif

#if REGML_DSI_GPU_PROF
#include <cstdio>
#endif

namespace regml {

DTCM_DATA std::uint32_t g_dsi_evict_gen = 1;

#if REGML_DSI_GPU_PROF
std::uint64_t dsi_timer_ticks() noexcept;
#endif

namespace {

// 32-byte cache-line aligned scratch buffer for DMA / glTexImage2D uploads.
// Avoids false cache-line sharing with neighboring heap allocations on ARM9.
template <typename T>
struct AlignedScratchBuffer {
    void *raw = nullptr;
    T *ptr = nullptr;
    std::size_t cap = 0;
    std::size_t len = 0;

    ~AlignedScratchBuffer() {
        std::free(raw);
    }

    void release() noexcept {
        std::free(raw);
        raw = nullptr;
        ptr = nullptr;
        cap = 0;
        len = 0;
    }

    void reserve_exact(std::size_t count) noexcept {
        if (count <= cap) {
            return;
        }
        std::free(raw);
        const std::size_t bytes = count * sizeof(T);
        raw = std::malloc(bytes + 31u);
        if (!raw) {
            ptr = nullptr;
            cap = 0;
            len = 0;
            return;
        }
        const std::uintptr_t addr = (reinterpret_cast<std::uintptr_t>(raw) + 31u) & ~std::uintptr_t{31u};
        ptr = reinterpret_cast<T *>(addr);
        cap = count;
    }

    void resize(std::size_t count) noexcept {
        reserve_exact(count);
        len = (ptr != nullptr) ? count : 0u;
    }

    void assign(std::size_t count, T value) noexcept {
        resize(count);
        if (ptr != nullptr && count > 0u) {
            if (value == T{0}) {
                std::memset(ptr, 0, count * sizeof(T));
            } else {
                std::fill_n(ptr, count, value);
            }
        }
    }

    [[nodiscard]] T *data() noexcept { return ptr; }
    [[nodiscard]] const T *data() const noexcept { return ptr; }
};

#if REGML_DSI_GPU_PROF
struct GpuFrameProf {
    std::uint64_t begin_ticks = 0;
    std::uint64_t last_ticks = 0;
    std::uint64_t sum_ticks = 0;
    std::uint32_t frames = 0;
};
GpuFrameProf s_gpu_prof{};

inline void dsi_prof_begin_frame() noexcept {
    s_gpu_prof.begin_ticks = dsi_timer_ticks();
}

inline void dsi_prof_end_frame() noexcept {
    const std::uint64_t delta = dsi_timer_ticks() - s_gpu_prof.begin_ticks;
    s_gpu_prof.last_ticks = delta;
    s_gpu_prof.sum_ticks += delta;
    ++s_gpu_prof.frames;
    if (s_gpu_prof.frames >= 60u) {
        s_gpu_prof.sum_ticks = 0;
        s_gpu_prof.frames = 0;
    }
}

[[maybe_unused]] inline std::uint64_t dsi_prof_gpu_ticks() noexcept {
    return s_gpu_prof.last_ticks;
}
#else
inline void dsi_prof_begin_frame() noexcept {}
inline void dsi_prof_end_frame() noexcept {}
[[maybe_unused]] inline std::uint64_t dsi_prof_gpu_ticks() noexcept { return 0u; }
#endif

constexpr std::uint32_t kGxFifoCap = 256u;

inline void gx_wait_fifo_space(std::uint32_t needed_words) noexcept {
    // Hardware GFX_FIFO automatically stalls bus writes when full; avoid per-quad MMIO spin polling.
    (void)needed_words;
}

[[nodiscard]] inline std::uint32_t pack_v16_pair(v16 x, v16 y) noexcept {
    return VERTEX_PACK(static_cast<std::uint32_t>(static_cast<std::uint16_t>(x)),
                       static_cast<std::uint32_t>(static_cast<std::uint16_t>(y)));
}

[[nodiscard]] inline std::uint32_t pack_t16_pair(t16 s, t16 t) noexcept {
    return TEXTURE_PACK(static_cast<std::uint32_t>(static_cast<std::uint16_t>(s)),
                        static_cast<std::uint32_t>(static_cast<std::uint16_t>(t)));
}

// Emits 4 textured quad vertices (s0,t0)-(s1,t1) sharing depth z via packed GX FIFO commands.
// Caller must already have issued GFX_BEGIN = GL_QUAD (or be inside a GL_QUAD stream).
inline void emit_textured_quad_verts_packed(t16 s0,
                                            t16 t0,
                                            t16 s1,
                                            t16 t1,
                                            v16 vx0,
                                            v16 vy0,
                                            v16 vx1,
                                            v16 vy1,
                                            v16 z) noexcept {
    gx_wait_fifo_space(11u);
    GFX_FIFO = FIFO_COMMAND_PACK(FIFO_TEX_COORD, FIFO_VERTEX16, FIFO_TEX_COORD, FIFO_VERTEX_XY);
    GFX_FIFO = pack_t16_pair(s0, t0);
    GFX_FIFO = pack_v16_pair(vx0, vy0);
    GFX_FIFO = static_cast<std::uint32_t>(static_cast<std::uint16_t>(z));
    GFX_FIFO = pack_t16_pair(s1, t0);
    GFX_FIFO = pack_v16_pair(vx1, vy0);

    GFX_FIFO = FIFO_COMMAND_PACK(FIFO_TEX_COORD, FIFO_VERTEX_XY, FIFO_TEX_COORD, FIFO_VERTEX_XY);
    GFX_FIFO = pack_t16_pair(s1, t1);
    GFX_FIFO = pack_v16_pair(vx1, vy1);
    GFX_FIFO = pack_t16_pair(s0, t1);
    GFX_FIFO = pack_v16_pair(vx0, vy1);
}

inline void emit_textured_quad_4pts_packed(t16 s0,
                                           t16 t0,
                                           t16 s1,
                                           t16 t1,
                                           v16 vx0,
                                           v16 vy0,
                                           v16 vx1,
                                           v16 vy1,
                                           v16 vx2,
                                           v16 vy2,
                                           v16 vx3,
                                           v16 vy3,
                                           v16 z) noexcept {
    gx_wait_fifo_space(11u);
    GFX_FIFO = FIFO_COMMAND_PACK(FIFO_TEX_COORD, FIFO_VERTEX16, FIFO_TEX_COORD, FIFO_VERTEX_XY);
    GFX_FIFO = pack_t16_pair(s0, t0);
    GFX_FIFO = pack_v16_pair(vx0, vy0);
    GFX_FIFO = static_cast<std::uint32_t>(static_cast<std::uint16_t>(z));
    GFX_FIFO = pack_t16_pair(s1, t0);
    GFX_FIFO = pack_v16_pair(vx1, vy1);

    GFX_FIFO = FIFO_COMMAND_PACK(FIFO_TEX_COORD, FIFO_VERTEX_XY, FIFO_TEX_COORD, FIFO_VERTEX_XY);
    GFX_FIFO = pack_t16_pair(s1, t1);
    GFX_FIFO = pack_v16_pair(vx2, vy2);
    GFX_FIFO = pack_t16_pair(s0, t1);
    GFX_FIFO = pack_v16_pair(vx3, vy3);
}

// Emits 4 untextured quad vertices sharing depth z via packed GX FIFO commands.
// Caller must already have issued GFX_BEGIN = GL_QUAD (or be inside a GL_QUAD stream).
inline void emit_untextured_quad_verts_packed(v16 vx0,
                                              v16 vy0,
                                              v16 vx1,
                                              v16 vy1,
                                              v16 vx2,
                                              v16 vy2,
                                              v16 vx3,
                                              v16 vy3,
                                              v16 z) noexcept {
    gx_wait_fifo_space(8u);
    GFX_FIFO = FIFO_COMMAND_PACK(FIFO_VERTEX16, FIFO_VERTEX_XY, FIFO_VERTEX_XY, FIFO_VERTEX_XY);
    GFX_FIFO = pack_v16_pair(vx0, vy0);
    GFX_FIFO = static_cast<std::uint32_t>(static_cast<std::uint16_t>(z));
    GFX_FIFO = pack_v16_pair(vx1, vy1);
    GFX_FIFO = pack_v16_pair(vx2, vy2);
    GFX_FIFO = pack_v16_pair(vx3, vy3);
}

DTCM_DATA std::uint8_t kLumToPal[32] = {
    1,  1,  2,  2,  3,  3,  4,  4,
    5,  5,  6,  6,  6,  7,  7,  8,
    8,  9,  9,  10, 10, 10, 11, 11,
    12, 12, 13, 13, 14, 14, 15, 15,
};

// DS 3D vertices use 4.12 fixed-point (v16, range [-8.0, +7.99975]).
// Scaling modelview by 128 allows viewport coordinates up to ~1023 pixels.
constexpr int kCoordScale = 128;
constexpr int kV16PerPixelInt = 4096 / kCoordScale; // 32 (exact power of 2)
constexpr float kV16PerPixelF = static_cast<float>(kV16PerPixelInt);
constexpr v16 kMinDepthV16 = -3686; // -0.90 in 4.12
constexpr v16 kMaxDepthV16 = 3686;  // +0.90 in 4.12

constexpr std::size_t kMaxTexVramBytes = 480 * 1024;
constexpr std::size_t kMaxTexPalBytes = 60 * 1024;
constexpr std::size_t kMaxSingleTexBytes = 128 * 1024;
constexpr std::size_t kMaxSingleFontBytes = 64 * 1024;
constexpr std::size_t kMaxCachedTextures = 512;
constexpr std::size_t kTexCacheCap = 1024;
constexpr std::uint32_t kTexCacheMask = kTexCacheCap - 1u;
constexpr std::uint16_t kLruNull = 0xFFFFu;

struct CachedTexture {
    std::uint64_t key;
    std::size_t bytes;
    std::size_t last_used_frame;
    int gl_id;
    std::uint16_t tex_w;
    std::uint16_t tex_h;
    std::uint16_t orig_w;
    std::uint16_t orig_h;
    std::uint16_t used_w;
    std::uint16_t used_h;
    std::uint16_t lru_prev;
    std::uint16_t lru_next;
    std::uint8_t occupied;
    std::uint8_t is_pal16;
};

struct Color4 {
    std::uint8_t r;
    std::uint8_t g;
    std::uint8_t b;
    std::uint8_t a;
};

bool s_hw_initialized = false;
bool s_in_frame = false;
DTCM_DATA int s_viewport_w = render_width;
DTCM_DATA int s_viewport_h = render_height;
DTCM_DATA float s_viewport_wf = static_cast<float>(render_width);
DTCM_DATA float s_viewport_hf = static_cast<float>(render_height);
bool s_blend_enabled = true;
bool s_alpha_test_enabled = false;
float s_alpha_test_ref = 0.0f;
DTCM_DATA std::uint32_t s_poly_id = 1;
DTCM_DATA v16 s_current_depth = kMinDepthV16;

DTCM_BSS bool s_tint_cache_valid;
DTCM_BSS unsigned s_last_tint;
DTCM_DATA int s_last_opacity_q8 = -1;
DTCM_DATA Color4 s_last_color4 = {0, 0, 0, 0};
DTCM_BSS std::uint32_t s_last_color_key;
DTCM_BSS std::uint32_t s_last_alpha5;
DTCM_BSS std::uint32_t s_last_poly_fmt;
DTCM_BSS bool s_last_visible;

std::size_t s_frame_seq = 1;
std::size_t s_current_frame = 0;
std::size_t s_frame_draw_calls = 0;
std::size_t s_flush_draw_calls = 0;
std::uint32_t s_last_texture_id = 0;
std::vector<std::uint32_t> s_textures_used;

CachedTexture s_tex_slots[kTexCacheCap]{};
std::size_t s_tex_count = 0;
std::uint16_t s_tex_lru_head = kLruNull;
std::uint16_t s_tex_lru_tail = kLruNull;
std::size_t s_tex_vram_bytes = 0;
std::size_t s_tex_pal_bytes = 0;
std::size_t s_tex_evict_count = 0;
DTCM_BSS std::uint64_t s_last_cache_key;
DTCM_BSS CachedTexture *s_last_cache_tex;
DTCM_DATA int s_bound_gl_id = -1;
DTCM_DATA std::uint32_t s_bound_poly_fmt = 0xFFFFFFFFu;
DTCM_DATA std::uint32_t s_bound_color = 0xFFFFFFFFu;
DTCM_DATA bool s_in_quad_stream = false;
std::vector<int> s_pending_delete_textures;
std::vector<int> s_prev_delete_textures;
AlignedScratchBuffer<std::uint16_t> s_upload_buf;
AlignedScratchBuffer<std::uint16_t> s_pad_buf;
AlignedScratchBuffer<std::uint8_t> s_auto_pal16_buf;
AlignedScratchBuffer<std::uint8_t> s_rgb16_buf;

[[maybe_unused]] [[nodiscard]] inline v16 to_v16_int(int coord) noexcept {
    return static_cast<v16>(std::clamp(coord << 5, -32768, 32767));
}

[[nodiscard]] inline v16 to_v16_q8(std::int32_t coord_q8) noexcept {
    return static_cast<v16>(std::clamp<std::int32_t>((coord_q8 + 4) >> 3, -32768, 32767));
}

[[nodiscard]] inline v16 to_v16(float coord) noexcept {
    const float scaled = coord * kV16PerPixelF;
    const long v = static_cast<long>(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    return static_cast<v16>(std::clamp(v, -32768L, 32767L));
}

[[nodiscard]] inline std::uint32_t hash_tex_key(std::uint64_t key) noexcept {
    const std::uint32_t lo = static_cast<std::uint32_t>(key);
    const std::uint32_t hi = static_cast<std::uint32_t>(key >> 32);
    return ((lo ^ hi) * 0x9e3779b1u) >> 22;
}

inline void lru_push_front(std::uint16_t idx) noexcept {
    CachedTexture &node = s_tex_slots[idx];
    node.lru_prev = kLruNull;
    node.lru_next = s_tex_lru_head;
    if (s_tex_lru_head != kLruNull) {
        s_tex_slots[s_tex_lru_head].lru_prev = idx;
    } else {
        s_tex_lru_tail = idx;
    }
    s_tex_lru_head = idx;
}

inline void lru_unlink(std::uint16_t idx) noexcept {
    CachedTexture &node = s_tex_slots[idx];
    if (node.lru_prev != kLruNull) {
        s_tex_slots[node.lru_prev].lru_next = node.lru_next;
    } else if (s_tex_lru_head == idx) {
        s_tex_lru_head = node.lru_next;
    }
    if (node.lru_next != kLruNull) {
        s_tex_slots[node.lru_next].lru_prev = node.lru_prev;
    } else if (s_tex_lru_tail == idx) {
        s_tex_lru_tail = node.lru_prev;
    }
    node.lru_prev = kLruNull;
    node.lru_next = kLruNull;
}

[[nodiscard]] inline std::uint16_t find_tex_slot(std::uint64_t key) noexcept {
    if (key == 0 || s_tex_count == 0) {
        return kLruNull;
    }
    std::uint32_t idx = hash_tex_key(key);
    for (;;) {
        const CachedTexture &slot = s_tex_slots[idx];
        if (!slot.occupied) {
            return kLruNull;
        }
        if (slot.key == key) {
            return static_cast<std::uint16_t>(idx);
        }
        idx = (idx + 1u) & kTexCacheMask;
    }
}

void remove_tex_slot(std::uint16_t hole) noexcept {
    CachedTexture &dead = s_tex_slots[hole];
    if (!dead.occupied) {
        return;
    }
    if (s_last_cache_key == dead.key) {
        s_last_cache_key = 0;
        s_last_cache_tex = nullptr;
    }
    if (s_bound_gl_id == dead.gl_id) {
        s_bound_gl_id = -1;
        s_in_quad_stream = false;
    }
    s_tex_vram_bytes = (s_tex_vram_bytes >= dead.bytes) ? (s_tex_vram_bytes - dead.bytes) : 0;
    if (dead.is_pal16 && s_tex_pal_bytes >= 32u) {
        s_tex_pal_bytes -= 32u;
    }
    ++s_tex_evict_count;
    ++g_dsi_evict_gen;
    lru_unlink(hole);
    dead.occupied = 0;
    dead.is_pal16 = 0;
    dead.key = 0;
    --s_tex_count;

    // Backward-shift deletion avoids tombstones and keeps probe chains minimal.
    std::uint32_t hole_idx = hole;
    std::uint32_t scan = (hole_idx + 1u) & kTexCacheMask;
    while (s_tex_slots[scan].occupied) {
        const std::uint32_t home = hash_tex_key(s_tex_slots[scan].key);
        if (((hole_idx - home) & kTexCacheMask) < ((scan - home) & kTexCacheMask)) {
            s_tex_slots[hole_idx] = s_tex_slots[scan];
            const std::uint16_t h16 = static_cast<std::uint16_t>(hole_idx);
            if (s_tex_slots[hole_idx].lru_prev != kLruNull) {
                s_tex_slots[s_tex_slots[hole_idx].lru_prev].lru_next = h16;
            } else {
                s_tex_lru_head = h16;
            }
            if (s_tex_slots[hole_idx].lru_next != kLruNull) {
                s_tex_slots[s_tex_slots[hole_idx].lru_next].lru_prev = h16;
            } else {
                s_tex_lru_tail = h16;
            }
            if (s_last_cache_key == s_tex_slots[hole_idx].key) {
                s_last_cache_tex = &s_tex_slots[hole_idx];
            }
            s_tex_slots[scan].occupied = 0;
            s_tex_slots[scan].key = 0;
            hole_idx = scan;
        }
        scan = (scan + 1u) & kTexCacheMask;
    }
}

void insert_tex_slot(std::uint64_t key,
                     int gl_id,
                     int tex_w,
                     int tex_h,
                     int orig_w,
                     int orig_h,
                     int used_w,
                     int used_h,
                     std::size_t bytes,
                     bool is_pal16 = false) noexcept {
    std::uint32_t idx = hash_tex_key(key);
    while (s_tex_slots[idx].occupied) {
        if (s_tex_slots[idx].key == key) {
            return;
        }
        idx = (idx + 1u) & kTexCacheMask;
    }
    const std::uint16_t idx16 = static_cast<std::uint16_t>(idx);
    CachedTexture &slot = s_tex_slots[idx16];
    slot.key = key;
    slot.bytes = bytes;
    slot.last_used_frame = s_frame_seq;
    slot.gl_id = gl_id;
    slot.tex_w = static_cast<std::uint16_t>(tex_w);
    slot.tex_h = static_cast<std::uint16_t>(tex_h);
    slot.orig_w = static_cast<std::uint16_t>(orig_w);
    slot.orig_h = static_cast<std::uint16_t>(orig_h);
    slot.used_w = static_cast<std::uint16_t>(used_w);
    slot.used_h = static_cast<std::uint16_t>(used_h);
    slot.lru_prev = kLruNull;
    slot.lru_next = kLruNull;
    slot.occupied = 1;
    slot.is_pal16 = is_pal16 ? 1 : 0;
    lru_push_front(idx16);
    ++s_tex_count;
    s_tex_vram_bytes += bytes;
    if (is_pal16) {
        s_tex_pal_bytes += 32u;
    }
}

[[nodiscard]] inline t16 to_t16_prescaled(float scaled) noexcept {
    const long v = static_cast<long>(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    return static_cast<t16>(std::clamp(v, -32768L, 32767L));
}

[[nodiscard]] inline t16 to_t16(float texel) noexcept {
    return to_t16_prescaled(texel * 16.0f);
}

[[nodiscard]] v16 next_depth() noexcept {
    const v16 d = s_current_depth;
    if (s_current_depth < kMaxDepthV16) {
        ++s_current_depth;
    }
    return d;
}

[[nodiscard]] Color4 unpack_argb(std::uint32_t argb) noexcept {
    return {
        static_cast<std::uint8_t>((argb >> 16) & 0xFFu),
        static_cast<std::uint8_t>((argb >> 8) & 0xFFu),
        static_cast<std::uint8_t>(argb & 0xFFu),
        static_cast<std::uint8_t>((argb >> 24) & 0xFFu),
    };
}

[[nodiscard]] Color4 unpack_tint_alpha8(unsigned tint, int alpha8) noexcept {
    return {
        static_cast<std::uint8_t>((tint >> 16) & 0xFFu),
        static_cast<std::uint8_t>((tint >> 8) & 0xFFu),
        static_cast<std::uint8_t>(tint & 0xFFu),
        static_cast<std::uint8_t>(alpha8),
    };
}

[[nodiscard]] inline std::uint32_t alpha8_to_alpha5(std::uint32_t alpha8) noexcept {
    if (alpha8 == 255u) {
        return 31u;
    }
    if (alpha8 == 0u) {
        return 0u;
    }
    return ((alpha8 * 31u + 128u) * 257u) >> 16;
}

[[nodiscard]] std::uint32_t make_poly_fmt(std::uint8_t alpha8, bool &visible) noexcept {
    if (!s_blend_enabled) {
        visible = true;
        return POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
    }
    const std::uint32_t alpha5 = alpha8_to_alpha5(alpha8);
    if (alpha5 == 0u) {
        // POLY_ALPHA(0) renders wireframe on DS hardware; skip invisible geometry instead.
        visible = false;
        return 0u;
    }
    visible = true;
    if (alpha5 < 31u) {
        const std::uint32_t id = s_poly_id;
        s_poly_id = (s_poly_id >= 62u) ? 1u : (s_poly_id + 1u);
        return POLY_ALPHA(alpha5) | POLY_CULL_NONE | POLY_ID(id);
    }
    return POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
}

[[nodiscard]] int next_pow2_clamped(int val, int min_dim, int max_dim) noexcept {
    int p = min_dim;
    while (p < val && p < max_dim) {
        p <<= 1;
    }
    return std::clamp(p, min_dim, max_dim);
}

[[nodiscard]] int to_ds_tex_size_enum(int dim) noexcept {
    switch (dim) {
    case 8: return TEXTURE_SIZE_8;
    case 16: return TEXTURE_SIZE_16;
    case 32: return TEXTURE_SIZE_32;
    case 64: return TEXTURE_SIZE_64;
    case 128: return TEXTURE_SIZE_128;
    case 256: return TEXTURE_SIZE_256;
    case 512: return TEXTURE_SIZE_512;
    case 1024: return TEXTURE_SIZE_1024;
    default: return TEXTURE_SIZE_8;
    }
}

[[nodiscard]] std::uint16_t argb_to_rgb5a1(std::uint32_t px) noexcept {
    const std::uint32_t a = (px >> 24) & 0xFFu;
    if (a < 128u) {
        return 0u;
    }
    const std::uint32_t r = (px >> 19) & 0x1Fu;
    const std::uint32_t g = (px >> 11) & 0x1Fu;
    const std::uint32_t b = (px >> 3) & 0x1Fu;
    return static_cast<std::uint16_t>(RGB15(r, g, b) | BIT(15));
}

void apply_alpha_test_hw() noexcept {
    glEnable(GL_ALPHA_TEST);
    if (!s_alpha_test_enabled) {
        // Keep alpha test enabled with threshold 0 so A=0 texels in RGB5A1 textures
        // never write depth or draw black cutouts when blending is disabled.
        glAlphaFunc(0);
        return;
    }
    const int ref5 = static_cast<int>(std::clamp(s_alpha_test_ref, 0.0f, 1.0f) * 31.0f + 0.5f);
    glAlphaFunc(std::clamp(ref5, 0, 31));
}

void apply_matrices() noexcept {
    // Express the orthographic bounds in kCoordScale-divided units (1/128th of a pixel)
    // so glOrthof32's 20.12 fixed-point reciprocal keeps full precision for 640x480.
    const int ortho_w = std::max(1, (s_viewport_w << 12) / kCoordScale);
    const int ortho_h = std::max(1, (s_viewport_h << 12) / kCoordScale);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof32(0, ortho_w, ortho_h, 0, inttof32(-1), inttof32(1));
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

void init_hw_slow() noexcept {
    lcdMainOnTop();
    videoSetMode(MODE_0_3D);

    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankC(VRAM_C_TEXTURE);
    vramSetBankD(VRAM_D_TEXTURE);
    vramSetBankE(VRAM_E_TEX_PALETTE);

    glInit();
    glEnable(GL_TEXTURE_2D | (s_blend_enabled ? GL_BLEND : 0));
    apply_alpha_test_hw();
    glClearColor(2, 2, 6, 31);
    glClearPolyID(63);
    glClearDepth(0x7FFF);
    glViewport(0, 0, 255, 191);
    apply_matrices();
    glFlush(0);
    swiWaitForVBlank();

    s_hw_initialized = true;
}

inline void ensure_hw_initialized() noexcept {
    if (!s_hw_initialized) [[unlikely]] {
        init_hw_slow();
    }
}

void flush_pending_deletes() noexcept {
    // Wait one full rasterization frame before reusing VRAM of retired textures.
    if (!s_prev_delete_textures.empty()) {
        glDeleteTextures(static_cast<int>(s_prev_delete_textures.size()), s_prev_delete_textures.data());
        s_prev_delete_textures.clear();
    }
    s_prev_delete_textures.swap(s_pending_delete_textures);
}

bool evict_one_stale_lru() noexcept {
    std::uint16_t idx = s_tex_lru_tail;
    while (idx != kLruNull) {
        const CachedTexture &slot = s_tex_slots[idx];
        const std::uint16_t prev = slot.lru_prev;
        if (slot.last_used_frame + 2 <= s_frame_seq) {
            int gl_id = slot.gl_id;
            remove_tex_slot(idx);
            if (gl_id > 0) {
                glDeleteTextures(1, &gl_id);
            }
            return true;
        }
        idx = prev;
    }
    return false;
}

void evict_one_lru(bool immediate = false) noexcept {
    if (evict_one_stale_lru() || s_tex_lru_tail == kLruNull) {
        return;
    }
    const std::uint16_t oldest_idx = s_tex_lru_tail;
    const int gl_id = s_tex_slots[oldest_idx].gl_id;
    remove_tex_slot(oldest_idx);
    if (gl_id > 0) {
        if (immediate) {
            int id = gl_id;
            glDeleteTextures(1, &id);
        } else {
            s_pending_delete_textures.push_back(gl_id);
        }
    }
}

bool upload_rgb5a1_texture(std::span<const std::uint32_t> pixels,
                           int stride,
                           int left,
                           int top,
                           int width,
                           int height,
                           int &out_gl_id,
                           int &out_tex_w,
                           int &out_tex_h,
                           int &out_used_w,
                           int &out_used_h,
                           std::size_t &out_bytes) {
    if (width <= 0 || height <= 0 || stride <= 0 || pixels.empty()) {
        return false;
    }
    ensure_hw_initialized();

    int tex_w = next_pow2_clamped(width, 8, 512);
    int tex_h = next_pow2_clamped(height, 8, 512);
    while (static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h) * sizeof(std::uint16_t) > kMaxSingleTexBytes &&
           (tex_w > 8 || tex_h > 8)) {
        if (static_cast<std::uint64_t>(tex_w) * static_cast<std::uint64_t>(height) >=
                static_cast<std::uint64_t>(tex_h) * static_cast<std::uint64_t>(width) &&
            tex_w > 8) {
            tex_w >>= 1;
        } else if (tex_h > 8) {
            tex_h >>= 1;
        } else {
            tex_w >>= 1;
        }
    }

    int gl_id = 0;
    glGenTextures(1, &gl_id);
    if (gl_id <= 0) {
        return false;
    }
    s_bound_gl_id = gl_id;
    s_in_quad_stream = false;
    glBindTexture(0, gl_id);

    const std::size_t total_src = pixels.size();

    for (int attempt = 0; attempt < 2; ++attempt) {
        const int used_w = (width > tex_w) ? tex_w : width;
        const int used_h = (height > tex_h) ? tex_h : height;
        const std::size_t tex_bytes =
            static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h) * sizeof(std::uint16_t);

        while (s_tex_lru_tail != kLruNull &&
               (s_tex_count >= kMaxCachedTextures || s_tex_vram_bytes + tex_bytes > kMaxTexVramBytes)) {
            if (!evict_one_stale_lru()) {
                evict_one_lru();
            }
        }

        const std::size_t tex_pixels = static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h);
        if (used_w == tex_w && used_h == tex_h) {
            s_upload_buf.resize(tex_pixels);
        } else {
            s_upload_buf.assign(tex_pixels, 0u);
        }
        if (s_upload_buf.data() == nullptr) {
            break;
        }
        const bool resample_x = (used_w != width);
        const bool resample_y = (used_h != height);
        const bool fast_bounds = !resample_x && !resample_y && left >= 0 && top >= 0 && left + used_w <= stride;

        for (int dy = 0; dy < used_h; ++dy) {
            const int sy = resample_y ? static_cast<int>(div32(dy * height, used_h)) : dy;
            const int row = top + sy;
            if (row < 0) {
                continue;
            }
            const std::size_t row_off = static_cast<std::size_t>(row) * static_cast<std::size_t>(stride);
            if (row_off >= total_src) {
                break;
            }
            std::uint16_t *dst_row =
                s_upload_buf.data() + static_cast<std::size_t>(dy) * static_cast<std::size_t>(tex_w);
            if (fast_bounds && row_off + static_cast<std::size_t>(left + used_w) <= total_src) {
                const std::uint32_t *src_row = pixels.data() + row_off + static_cast<std::size_t>(left);
                for (int dx = 0; dx < used_w; ++dx) {
                    dst_row[dx] = argb_to_rgb5a1(src_row[dx]);
                }
            } else {
                for (int dx = 0; dx < used_w; ++dx) {
                    const int sx = resample_x ? static_cast<int>(div32(dx * width, used_w)) : dx;
                    const int col = left + sx;
                    if (col < 0 || col >= stride) {
                        continue;
                    }
                    const std::size_t idx = row_off + static_cast<std::size_t>(col);
                    if (idx < total_src) {
                        dst_row[dx] = argb_to_rgb5a1(pixels[idx]);
                    }
                }
            }
        }

        const int size_x = to_ds_tex_size_enum(tex_w);
        const int size_y = to_ds_tex_size_enum(tex_h);
        DC_FlushRange(s_upload_buf.data(), tex_bytes);
        int ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, s_upload_buf.data());
        if (ok == 0 && !s_pending_delete_textures.empty()) {
            glDeleteTextures(static_cast<int>(s_pending_delete_textures.size()), s_pending_delete_textures.data());
            s_pending_delete_textures.clear();
            ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, s_upload_buf.data());
        }
        for (int retry = 0; retry < 8 && ok == 0 && s_tex_lru_tail != kLruNull; ++retry) {
            if (!evict_one_stale_lru()) {
                evict_one_lru(true);
            }
            ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, s_upload_buf.data());
        }
        if (ok != 0) {
            out_gl_id = gl_id;
            out_tex_w = tex_w;
            out_tex_h = tex_h;
            out_used_w = used_w;
            out_used_h = used_h;
            out_bytes = tex_bytes;
            return true;
        }
        if (tex_bytes <= 64 * 1024 || (tex_w <= 8 && tex_h <= 8)) {
            break;
        }
        if (tex_w >= tex_h && tex_w > 8) {
            tex_w >>= 1;
        } else if (tex_h > 8) {
            tex_h >>= 1;
        }
    }

    glDeleteTextures(1, &gl_id);
    return false;
}

[[gnu::noinline]] bool clip_axis_quad(float &p0, float &p1, float dp, float &uv0, float &uv1, float vmax) noexcept {
    const float c0 = std::clamp(p0, 0.0f, vmax);
    const float c1 = std::clamp(p1, 0.0f, vmax);
    if (c0 == c1)
        return false;
    const float inv_dp = 1.0f / dp;
    const float t0 = (c0 - p0) * inv_dp;
    const float t1 = (c1 - p0) * inv_dp;
    const float duv = uv1 - uv0;
    uv1 = uv0 + duv * t1;
    uv0 = uv0 + duv * t0;
    p0 = c0;
    p1 = c1;
    return true;
}

[[gnu::noinline]] void emit_rotated_textured_quad(t16 s0, t16 t0, t16 s1, t16 t1,
                                                  float fx, float fy, float fdw, float fdh,
                                                  double angle, v16 z) noexcept {
    const std::int32_t ds_angle = static_cast<std::int32_t>(angle * (32768.0 / 360.0));
    const std::int16_t a16 = static_cast<std::int16_t>(ds_angle & 32767);
    const float cs = static_cast<float>(cosLerp(a16)) * (1.0f / 4096.0f);
    const float sn = static_cast<float>(sinLerp(a16)) * (1.0f / 4096.0f);
    const float wx = fdw * cs;
    const float wy = -fdw * sn;
    const float hx = fdh * sn;
    const float hy = fdh * cs;
    emit_textured_quad_4pts_packed(s0, t0, s1, t1,
                                   to_v16(fx), to_v16(fy),
                                   to_v16(fx + wx), to_v16(fy + wy),
                                   to_v16(fx + wx + hx), to_v16(fy + wy + hy),
                                   to_v16(fx + hx), to_v16(fy + hy),
                                   z);
}

void draw_textured_quad_internal(int gl_id,
                                 int used_w,
                                 int used_h,
                                 double x,
                                 double y,
                                 double dw,
                                 double dh,
                                 float u0,
                                 float v0,
                                 float u1,
                                 float v1,
                                 double angle,
                                 unsigned tint,
                                 double opacity) noexcept {
    if (gl_id <= 0 || dw == 0.0 || dh == 0.0) {
        return;
    }
    int alpha8 = 255;
    if (opacity <= 0.0) {
        if (s_blend_enabled) {
            return;
        }
        alpha8 = 0;
    } else if (opacity < 1.0) {
        alpha8 = static_cast<int>(static_cast<float>(opacity) * 255.0f + 0.5f);
        if (s_blend_enabled && alpha8 <= 0) {
            return;
        }
    }
    float fx = static_cast<float>(x);
    float fy = static_cast<float>(y);
    const float fdw = static_cast<float>(dw);
    const float fdh = static_cast<float>(dh);
    float fx2 = 0.0f;
    float fy2 = 0.0f;
    if (angle == 0.0) {
        fx2 = fx + fdw;
        fy2 = fy + fdh;
        const float fvw = s_viewport_wf;
        const float fvh = s_viewport_hf;
        const float min_x = (fdw >= 0.0f) ? fx : fx2;
        const float max_x = (fdw >= 0.0f) ? fx2 : fx;
        const float min_y = (fdh >= 0.0f) ? fy : fy2;
        const float max_y = (fdh >= 0.0f) ? fy2 : fy;
        if (max_x <= 0.0f || min_x >= fvw || max_y <= 0.0f || min_y >= fvh) {
            return;
        }
        if (min_x < -1023.0f || max_x > 1023.0f) {
            if (!clip_axis_quad(fx, fx2, fdw, u0, u1, fvw))
                return;
        }
        if (min_y < -1023.0f || max_y > 1023.0f) {
            if (!clip_axis_quad(fy, fy2, fdh, v0, v1, fvh))
                return;
        }
    }
    ensure_hw_initialized();
    Color4 c;
    std::uint32_t color_key = 0;
    std::uint32_t fmt = 0;
    bool visible = false;
    if (s_tint_cache_valid && s_last_tint == tint && s_last_opacity_q8 == alpha8) {
        if (!s_last_visible) {
            return;
        }
        c = s_last_color4;
        color_key = s_last_color_key;
        if (s_blend_enabled && s_last_alpha5 < 31u) {
            const std::uint32_t id = s_poly_id;
            s_poly_id = (s_poly_id >= 62u) ? 1u : (s_poly_id + 1u);
            fmt = POLY_ALPHA(s_last_alpha5) | POLY_CULL_NONE | POLY_ID(id);
        } else {
            fmt = s_last_poly_fmt;
        }
    } else {
        c = unpack_tint_alpha8(tint, alpha8);
        color_key = (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
        fmt = make_poly_fmt(c.a, visible);
        s_tint_cache_valid = true;
        s_last_tint = tint;
        s_last_opacity_q8 = alpha8;
        s_last_color4 = c;
        s_last_color_key = color_key;
        s_last_alpha5 = alpha8_to_alpha5(c.a);
        s_last_poly_fmt = fmt;
        s_last_visible = visible;
        if (!visible) {
            return;
        }
    }

    if (s_bound_gl_id != gl_id) {
        s_bound_gl_id = gl_id;
        s_in_quad_stream = false;
        glBindTexture(0, gl_id);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        s_in_quad_stream = false;
        glPolyFmt(fmt);
    }
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        s_in_quad_stream = false;
        glColor3b(c.r, c.g, c.b);
    }

    t16 s0, t0, s1, t1;
    if (u0 == 0.0f && v0 == 0.0f && u1 == 1.0f && v1 == 1.0f) {
        s0 = 0;
        t0 = 0;
        s1 = static_cast<t16>(std::clamp(used_w << 4, -32768, 32767));
        t1 = static_cast<t16>(std::clamp(used_h << 4, -32768, 32767));
    } else {
        const float scale_w = static_cast<float>(used_w << 4);
        const float scale_h = static_cast<float>(used_h << 4);
        s0 = to_t16_prescaled(u0 * scale_w);
        t0 = to_t16_prescaled(v0 * scale_h);
        s1 = to_t16_prescaled(u1 * scale_w);
        t1 = to_t16_prescaled(v1 * scale_h);
    }
    const v16 z = next_depth();

    if (!s_in_quad_stream) {
        GFX_BEGIN = GL_QUAD;
        s_in_quad_stream = true;
    }
    if (angle == 0.0) {
        emit_textured_quad_verts_packed(s0, t0, s1, t1, to_v16(fx), to_v16(fy), to_v16(fx2), to_v16(fy2), z);
    } else {
        emit_rotated_textured_quad(s0, t0, s1, t1, fx, fy, fdw, fdh, angle, z);
    }

    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
    s_last_texture_id = static_cast<std::uint32_t>(gl_id);
}

inline void touch_lru(CachedTexture &tex) noexcept {
    if (tex.last_used_frame != s_frame_seq) {
        tex.last_used_frame = s_frame_seq;
        const std::uint16_t idx = static_cast<std::uint16_t>(&tex - s_tex_slots);
        if (idx != s_tex_lru_head) {
            lru_unlink(idx);
            lru_push_front(idx);
        }
    }
}

inline CachedTexture *lookup_cached_tex(std::uint64_t key) noexcept {
    if (key == 0) {
        return nullptr;
    }
    if (s_last_cache_key == key && s_last_cache_tex != nullptr) {
        return s_last_cache_tex;
    }
    const std::uint16_t idx = find_tex_slot(key);
    if (idx == kLruNull) {
        return nullptr;
    }
    s_last_cache_key = key;
    s_last_cache_tex = &s_tex_slots[idx];
    return s_last_cache_tex;
}

} // namespace

bool dsi_gpu_font_atlas_size(int width, int height, int &upload_w, int &upload_h) noexcept {
    if (width <= 0 || height <= 0) {
        return false;
    }
    struct CacheEntry {
        int w = 0;
        int h = 0;
        int uw = 0;
        int uh = 0;
        bool ok = false;
    };
    static CacheEntry cache[8];
    static unsigned next_slot = 0;
    for (const auto &entry : cache) {
        if (entry.w == width && entry.h == height) {
            if (!entry.ok) {
                return false;
            }
            upload_w = entry.uw;
            upload_h = entry.uh;
            return true;
        }
    }
    int result_w = 0;
    int result_h = 0;
    bool ok = false;
    const int direct_tex_w = next_pow2_clamped(width, 8, 1024);
    const int direct_tex_h = next_pow2_clamped(height, 8, 1024);
    const std::size_t direct_bytes =
        (static_cast<std::size_t>(direct_tex_w) * static_cast<std::size_t>(direct_tex_h)) / 2u;
    if (width <= direct_tex_w && height <= direct_tex_h && direct_bytes <= kMaxSingleFontBytes) {
        result_w = width;
        result_h = height;
        ok = true;
    } else {
        double best_score = -1.0;
        for (int tw = 8; tw <= 1024; tw <<= 1) {
            for (int th = 8; th <= 1024; th <<= 1) {
                const std::size_t bytes = (static_cast<std::size_t>(tw) * static_cast<std::size_t>(th)) / 2u;
                if (bytes > kMaxSingleFontBytes) {
                    continue;
                }
                // Scale both axes uniformly so downscaled glyphs keep their aspect ratio.
                const double scale = std::min({1.0, static_cast<double>(tw) / static_cast<double>(width),
                                               static_cast<double>(th) / static_cast<double>(height)});
                const int uw = std::max(1, static_cast<int>(std::lround(width * scale)));
                const int uh = std::max(1, static_cast<int>(std::lround(height * scale)));
                if (uw > tw || uh > th) {
                    continue;
                }
                const double score = static_cast<double>(uw) * static_cast<double>(uh);
                if (score > best_score) {
                    best_score = score;
                    result_w = uw;
                    result_h = uh;
                    ok = true;
                }
            }
        }
    }
    cache[next_slot] = CacheEntry{width, height, result_w, result_h, ok};
    next_slot = (next_slot + 1u) & 7u;
    if (!ok) {
        return false;
    }
    upload_w = result_w;
    upload_h = result_h;
    return true;
}

void dsi_gpu_begin() {
    ensure_hw_initialized();
    if (!s_in_frame) {
        s_in_frame = true;
        s_poly_id = 1;
        s_current_depth = kMinDepthV16;
        s_frame_draw_calls = 0;
        s_flush_draw_calls = 0;
        s_bound_gl_id = -1;
        s_bound_poly_fmt = 0xFFFFFFFFu;
        s_bound_color = 0xFFFFFFFFu;
        s_in_quad_stream = false;
        static int s_mat_w = -1, s_mat_h = -1;
        if (s_mat_w != s_viewport_w || s_mat_h != s_viewport_h) {
            s_mat_w = s_viewport_w;
            s_mat_h = s_viewport_h;
            apply_matrices();
        }
        dsi_prof_begin_frame();
    }
}

void dsi_gpu_flush() {
    s_in_quad_stream = false;
    // Geometry commands are queued directly to GX FIFO; glFlush happens in present().
}

void dsi_gpu_presented() {
    dsi_prof_end_frame();
    s_in_frame = false;
    s_in_quad_stream = false;
    ++s_frame_seq;
    flush_pending_deletes();
    s_poly_id = 1;
    s_current_depth = kMinDepthV16;
}

[[gnu::section(".itcm"), gnu::target("arm")]]
void dsi_gpu_box(double x, double y, double width, double height, std::uint32_t rgba) {
    if (width <= 0.0 || height <= 0.0) {
        return;
    }
    const std::int32_t vw_q8 = s_viewport_w << 8;
    const std::int32_t vh_q8 = s_viewport_h << 8;
    const std::int32_t fx_q8 = static_cast<std::int32_t>(static_cast<float>(x) * 256.0f);
    const std::int32_t fy_q8 = static_cast<std::int32_t>(static_cast<float>(y) * 256.0f);
    const std::int32_t fw_q8 = static_cast<std::int32_t>(static_cast<float>(width) * 256.0f);
    const std::int32_t fh_q8 = static_cast<std::int32_t>(static_cast<float>(height) * 256.0f);
    const std::int32_t cx0_q8 = fx_q8 < 0 ? 0 : (fx_q8 > vw_q8 ? vw_q8 : fx_q8);
    const std::int32_t cy0_q8 = fy_q8 < 0 ? 0 : (fy_q8 > vh_q8 ? vh_q8 : fy_q8);
    const std::int32_t rx1_q8 = fx_q8 + fw_q8;
    const std::int32_t ry1_q8 = fy_q8 + fh_q8;
    const std::int32_t cx1_q8 = rx1_q8 < 0 ? 0 : (rx1_q8 > vw_q8 ? vw_q8 : rx1_q8);
    const std::int32_t cy1_q8 = ry1_q8 < 0 ? 0 : (ry1_q8 > vh_q8 ? vh_q8 : ry1_q8);
    if (cx1_q8 <= cx0_q8 || cy1_q8 <= cy0_q8) {
        return;
    }
    ensure_hw_initialized();
    const Color4 c = unpack_argb(rgba);
    if (s_frame_draw_calls == 0 && cx0_q8 <= 0 && cy0_q8 <= 0 &&
        cx1_q8 >= vw_q8 && cy1_q8 >= vh_q8 && c.a == 255) {
        glClearColor(c.r >> 3, c.g >> 3, c.b >> 3, 31);
    }
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible) {
        return;
    }

    if (s_bound_gl_id != 0) {
        s_bound_gl_id = 0;
        s_in_quad_stream = false;
        glBindTexture(0, 0);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        s_in_quad_stream = false;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        s_in_quad_stream = false;
        glColor3b(c.r, c.g, c.b);
    }

    const v16 x0 = to_v16_q8(cx0_q8);
    const v16 y0 = to_v16_q8(cy0_q8);
    const v16 x1 = to_v16_q8(cx1_q8);
    const v16 y1 = to_v16_q8(cy1_q8);
    const v16 z = next_depth();

    if (!s_in_quad_stream) {
        GFX_BEGIN = GL_QUAD;
        s_in_quad_stream = true;
    }
    emit_untextured_quad_verts_packed(x0, y0, x1, y0, x1, y1, x0, y1, z);

    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
}

void dsi_gpu_box_batch_begin() {}

void dsi_gpu_box_batch_end() {}

void dsi_gpu_triangle(double x1, double y1, double x2, double y2, double x3, double y3, std::uint32_t rgba) {
    ensure_hw_initialized();
    const Color4 c = unpack_argb(rgba);
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible) {
        return;
    }

    if (s_bound_gl_id != 0) {
        s_bound_gl_id = 0;
        glBindTexture(0, 0);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        glColor3b(c.r, c.g, c.b);
    }
    const v16 z = next_depth();
    s_in_quad_stream = false;

    gx_wait_fifo_space(8u);
    GFX_BEGIN = GL_TRIANGLES;
    GFX_FIFO = FIFO_COMMAND_PACK(FIFO_VERTEX16, FIFO_VERTEX_XY, FIFO_VERTEX_XY, FIFO_NOP);
    GFX_FIFO = pack_v16_pair(to_v16(x1), to_v16(y1));
    GFX_FIFO = static_cast<std::uint32_t>(static_cast<std::uint16_t>(z));
    GFX_FIFO = pack_v16_pair(to_v16(x2), to_v16(y2));
    GFX_FIFO = pack_v16_pair(to_v16(x3), to_v16(y3));

    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
}

void dsi_gpu_circle(double x, double y, double radius, bool outline, std::uint32_t rgba) {
    if (radius <= 0.0) {
        return;
    }
    ensure_hw_initialized();
    const Color4 c = unpack_argb(rgba);
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible) {
        return;
    }

    constexpr int kSegments = 16;
    static constexpr float kCos16[kSegments] = {
        1.0000000f,  0.9238795f,  0.7071068f,  0.3826834f,
        0.0000000f, -0.3826834f, -0.7071068f, -0.9238795f,
       -1.0000000f, -0.9238795f, -0.7071068f, -0.3826834f,
        0.0000000f,  0.3826834f,  0.7071068f,  0.9238795f,
    };
    static constexpr float kSin16[kSegments] = {
        0.0000000f,  0.3826834f,  0.7071068f,  0.9238795f,
        1.0000000f,  0.9238795f,  0.7071068f,  0.3826834f,
        0.0000000f, -0.3826834f, -0.7071068f, -0.9238795f,
       -1.0000000f, -0.9238795f, -0.7071068f, -0.3826834f,
    };
    if (s_bound_gl_id != 0) {
        s_bound_gl_id = 0;
        glBindTexture(0, 0);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        glColor3b(c.r, c.g, c.b);
    }
    const v16 z = next_depth();
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fr = static_cast<float>(radius);
    s_in_quad_stream = false;

    if (!outline) {
        const v16 cx = to_v16(fx);
        const v16 cy = to_v16(fy);
        glBegin(GL_TRIANGLES);
        for (int i = 0; i < kSegments; ++i) {
            const int j = (i + 1) & 15;
            glVertex3v16(cx, cy, z);
            glVertex3v16(to_v16(fx + fr * kCos16[i]), to_v16(fy + fr * kSin16[i]), z);
            glVertex3v16(to_v16(fx + fr * kCos16[j]), to_v16(fy + fr * kSin16[j]), z);
        }
        glEnd();
    } else {
        const float inner = std::max(0.0f, fr - 1.0f);
        GFX_BEGIN = GL_QUAD;
        for (int i = 0; i < kSegments; ++i) {
            const int j = (i + 1) & 15;
            const float c0 = kCos16[i];
            const float s0 = kSin16[i];
            const float c1 = kCos16[j];
            const float s1 = kSin16[j];
            emit_untextured_quad_verts_packed(to_v16(fx + inner * c0), to_v16(fy + inner * s0),
                                              to_v16(fx + fr * c0), to_v16(fy + fr * s0),
                                              to_v16(fx + fr * c1), to_v16(fy + fr * s1),
                                              to_v16(fx + inner * c1), to_v16(fy + inner * s1),
                                              z);
        }
    }

    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
}

void dsi_gpu_invalidate_cached_image(std::uint64_t key) {
    if (key == 0) {
        return;
    }
    const std::uint16_t idx = find_tex_slot(key);
    if (idx == kLruNull) {
        return;
    }
    const int gl_id = s_tex_slots[idx].gl_id;
    const bool immediate = (s_tex_slots[idx].last_used_frame + 2 <= s_frame_seq);
    remove_tex_slot(idx);
    if (gl_id > 0) {
        if (immediate) {
            int id = gl_id;
            glDeleteTextures(1, &id);
        } else {
            s_pending_delete_textures.push_back(gl_id);
        }
    }
}

bool dsi_gpu_has_cached_image(std::uint64_t key) {
    return lookup_cached_tex(key) != nullptr;
}

void dsi_gpu_preload_image(std::span<const std::uint32_t> pixels,
                           int stride,
                           int left,
                           int top,
                           int width,
                           int height,
                           std::uint64_t key) {
    if (key == 0) {
        return;
    }
    if (CachedTexture *existing = lookup_cached_tex(key)) {
        touch_lru(*existing);
        return;
    }

    int gl_id = 0;
    int tex_w = 0;
    int tex_h = 0;
    int used_w = 0;
    int used_h = 0;
    std::size_t bytes = 0;
    if (!upload_rgb5a1_texture(pixels, stride, left, top, width, height, gl_id, tex_w, tex_h, used_w, used_h, bytes)) {
        return;
    }

    insert_tex_slot(key, gl_id, tex_w, tex_h, width, height, used_w, used_h, bytes);
}

void dsi_gpu_preload_rgb5a1(std::span<const std::uint16_t> pixels,
                              int width,
                              int height,
                              std::uint64_t key) {
    if (key == 0 || width <= 0 || height <= 0 || pixels.size() < static_cast<std::size_t>(width) * height) {
        return;
    }
    if (CachedTexture *existing = lookup_cached_tex(key)) {
        touch_lru(*existing);
        return;
    }
    ensure_hw_initialized();

    int tex_w = next_pow2_clamped(width, 8, 512);
    int tex_h = next_pow2_clamped(height, 8, 512);
    while (static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h) * sizeof(std::uint16_t) > kMaxSingleTexBytes &&
           (tex_w > 8 || tex_h > 8)) {
        if (static_cast<std::uint64_t>(tex_w) * static_cast<std::uint64_t>(height) >=
                static_cast<std::uint64_t>(tex_h) * static_cast<std::uint64_t>(width) &&
            tex_w > 8) {
            tex_w >>= 1;
        } else if (tex_h > 8) {
            tex_h >>= 1;
        } else {
            tex_w >>= 1;
        }
    }

    int gl_id = 0;
    glGenTextures(1, &gl_id);
    if (gl_id <= 0) {
        return;
    }
    s_bound_gl_id = gl_id;
    s_in_quad_stream = false;
    glBindTexture(0, gl_id);

    const int used_w = (width > tex_w) ? tex_w : width;
    const int used_h = (height > tex_h) ? tex_h : height;
    const std::size_t tex_bytes =
        static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h) * sizeof(std::uint16_t);

    while (s_tex_lru_tail != kLruNull &&
           (s_tex_count >= kMaxCachedTextures || s_tex_vram_bytes + tex_bytes > kMaxTexVramBytes)) {
        if (!evict_one_stale_lru()) {
            evict_one_lru();
        }
    }

    const std::uint16_t *upload_ptr = pixels.data();
    if (used_w != tex_w || used_h != tex_h || used_w != width || used_h != height) {
        s_pad_buf.assign(static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h), 0u);
        if (s_pad_buf.data() == nullptr) {
            glDeleteTextures(1, &gl_id);
            return;
        }
        const bool resample_x = (used_w != width);
        const bool resample_y = (used_h != height);
        for (int dy = 0; dy < used_h; ++dy) {
            const int sy = resample_y ? static_cast<int>(div32(dy * height, used_h)) : dy;
            const std::uint16_t *src_row = pixels.data() + static_cast<std::size_t>(sy) * static_cast<std::size_t>(width);
            std::uint16_t *dst_row = s_pad_buf.data() + static_cast<std::size_t>(dy) * static_cast<std::size_t>(tex_w);
            if (!resample_x) {
                std::copy_n(src_row, used_w, dst_row);
            } else {
                for (int dx = 0; dx < used_w; ++dx) {
                    dst_row[dx] = src_row[div32(dx * width, used_w)];
                }
            }
        }
        upload_ptr = s_pad_buf.data();
    }

    const int size_x = to_ds_tex_size_enum(tex_w);
    const int size_y = to_ds_tex_size_enum(tex_h);

    // Lossless auto-paletting: if the image uses <= 15 unique opaque RGB15 colors
    // (plus transparent color 0), upload as 4bpp GL_RGB16 (4x smaller in VRAM!).
    if (s_tex_pal_bytes + 32u <= kMaxTexPalBytes) {
        alignas(32) static std::uint16_t pal16[16]{};
        std::memset(pal16, 0, sizeof(pal16));
        std::uint8_t pal_hash[64]{};
        int pal_count = 1; // slot 0 = transparent
        bool fits_pal16 = true;
        std::uint16_t last_c = 0;
        int last_idx = 0;
        const std::size_t row_stride = static_cast<std::size_t>(tex_w);
        for (int y = 0; y < used_h && fits_pal16; ++y) {
            const std::uint16_t *src_row = upload_ptr + static_cast<std::size_t>(y) * row_stride;
            for (int x = 0; x < used_w; ++x) {
                const std::uint16_t p = src_row[x];
                if ((p & 0x8000u) == 0u) {
                    continue;
                }
                const std::uint16_t c = static_cast<std::uint16_t>(p & 0x7FFFu);
                if (c == last_c && last_idx > 0) {
                    continue;
                }
                const unsigned h = (c ^ (c >> 5) ^ (c >> 10)) & 63u;
                int found = 0;
                const int hint = pal_hash[h];
                if (hint > 0 && pal16[hint] == c) {
                    found = hint;
                } else {
                    for (int k = 1; k < pal_count; ++k) {
                        if (pal16[k] == c) {
                            found = k;
                            break;
                        }
                    }
                    if (found == 0) {
                        if (pal_count >= 16) {
                            fits_pal16 = false;
                            break;
                        }
                        found = pal_count++;
                        pal16[found] = c;
                    }
                    pal_hash[h] = static_cast<std::uint8_t>(found);
                }
                last_c = c;
                last_idx = found;
            }
        }
        if (fits_pal16) {
            const std::size_t pal_tex_bytes =
                (static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h)) / 2u;
            s_auto_pal16_buf.assign(pal_tex_bytes, 0u);
            if (s_auto_pal16_buf.data() != nullptr) {
                const std::size_t dst_stride = static_cast<std::size_t>(tex_w) / 2u;
                last_c = 0;
                last_idx = 0;
                for (int y = 0; y < used_h; ++y) {
                    const std::uint16_t *src_row = upload_ptr + static_cast<std::size_t>(y) * row_stride;
                    std::uint8_t *dst_row = s_auto_pal16_buf.data() + static_cast<std::size_t>(y) * dst_stride;
                    for (int x = 0; x < used_w; ++x) {
                        const std::uint16_t p = src_row[x];
                        if ((p & 0x8000u) == 0u) {
                            continue;
                        }
                        const std::uint16_t c = static_cast<std::uint16_t>(p & 0x7FFFu);
                        int idx = 0;
                        if (c == last_c && last_idx > 0) {
                            idx = last_idx;
                        } else {
                            const unsigned h = (c ^ (c >> 5) ^ (c >> 10)) & 63u;
                            const int hint = pal_hash[h];
                            if (hint > 0 && pal16[hint] == c) {
                                idx = hint;
                            } else {
                                for (int k = 1; k < pal_count; ++k) {
                                    if (pal16[k] == c) {
                                        idx = k;
                                        break;
                                    }
                                }
                            }
                            last_c = c;
                            last_idx = idx;
                        }
                        dst_row[x >> 1] |= static_cast<std::uint8_t>((x & 1) ? (idx << 4) : idx);
                    }
                }
                while (s_tex_lru_tail != kLruNull &&
                       (s_tex_count >= kMaxCachedTextures || s_tex_vram_bytes + pal_tex_bytes > kMaxTexVramBytes)) {
                    if (!evict_one_stale_lru()) {
                        evict_one_lru();
                    }
                }
                DC_FlushRange(s_auto_pal16_buf.data(), pal_tex_bytes);
                int ok_pal = glTexImage2D(0, 0, GL_RGB16, size_x, size_y, 0,
                                          TEXGEN_OFF | GL_TEXTURE_COLOR0_TRANSPARENT, s_auto_pal16_buf.data());
                if (ok_pal == 0 && !s_pending_delete_textures.empty()) {
                    glDeleteTextures(static_cast<int>(s_pending_delete_textures.size()),
                                     s_pending_delete_textures.data());
                    s_pending_delete_textures.clear();
                    ok_pal = glTexImage2D(0, 0, GL_RGB16, size_x, size_y, 0,
                                          TEXGEN_OFF | GL_TEXTURE_COLOR0_TRANSPARENT, s_auto_pal16_buf.data());
                }
                for (int retry = 0; retry < 32 && ok_pal == 0 && s_tex_lru_tail != kLruNull; ++retry) {
                    if (!evict_one_stale_lru()) {
                        evict_one_lru(true);
                    }
                    ok_pal = glTexImage2D(0, 0, GL_RGB16, size_x, size_y, 0,
                                          TEXGEN_OFF | GL_TEXTURE_COLOR0_TRANSPARENT, s_auto_pal16_buf.data());
                }
                if (ok_pal != 0) {
                    DC_FlushRange(pal16, sizeof(pal16));
                    glColorTableEXT(0, 0, 16, 0, 0, pal16);
                    insert_tex_slot(key, gl_id, tex_w, tex_h, width, height, used_w, used_h, pal_tex_bytes, true);
                    return;
                }
            }
        }
    }

    DC_FlushRange(const_cast<std::uint16_t *>(upload_ptr), tex_bytes);
    int ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, upload_ptr);
    if (ok == 0 && !s_pending_delete_textures.empty()) {
        glDeleteTextures(static_cast<int>(s_pending_delete_textures.size()), s_pending_delete_textures.data());
        s_pending_delete_textures.clear();
        ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, upload_ptr);
    }
    if (ok == 0 && !s_prev_delete_textures.empty()) {
        glDeleteTextures(static_cast<int>(s_prev_delete_textures.size()), s_prev_delete_textures.data());
        s_prev_delete_textures.clear();
        ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, upload_ptr);
    }
    for (int retry = 0; retry < 32 && ok == 0 && s_tex_lru_tail != kLruNull; ++retry) {
        if (!evict_one_stale_lru()) {
            evict_one_lru(true);
        }
        ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, upload_ptr);
    }
    if (ok == 0) {
        glDeleteTextures(1, &gl_id);
        return;
    }

    insert_tex_slot(key, gl_id, tex_w, tex_h, width, height, used_w, used_h, tex_bytes);
}

void dsi_gpu_preload_font_rgb5a1(std::span<const std::uint16_t> pixels,
                                   int width,
                                   int height,
                                   std::uint64_t key) {
    if (key == 0 || width <= 0 || height <= 0 ||
        pixels.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) ||
        dsi_gpu_has_cached_image(key)) {
        return;
    }
    ensure_hw_initialized();

    const int tex_w = next_pow2_clamped(width, 8, 1024);
    const int tex_h = next_pow2_clamped(height, 8, 1024);
    const std::size_t tex_bytes = (static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h)) / 2u;
    if (width > tex_w || height > tex_h || tex_bytes > kMaxSingleTexBytes) {
        dsi_gpu_preload_rgb5a1(pixels, width, height, key);
        return;
    }

    int gl_id = 0;
    glGenTextures(1, &gl_id);
    if (gl_id <= 0) {
        dsi_gpu_preload_rgb5a1(pixels, width, height, key);
        return;
    }
    glBindTexture(0, gl_id);
    s_bound_gl_id = gl_id;
    s_in_quad_stream = false;

    while (s_tex_lru_tail != kLruNull &&
           (s_tex_count >= kMaxCachedTextures || s_tex_vram_bytes + tex_bytes > kMaxTexVramBytes)) {
        if (!evict_one_stale_lru()) {
            evict_one_lru();
        }
    }

    s_rgb16_buf.assign(tex_bytes, 0u);
    if (s_rgb16_buf.data() == nullptr) {
        glDeleteTextures(1, &gl_id);
        dsi_gpu_preload_rgb5a1(pixels, width, height, key);
        return;
    }
    const std::size_t row_bytes = static_cast<std::size_t>(tex_w) / 2u;
    for (int y = 0; y < height; ++y) {
        const std::uint16_t *src_row =
            pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        std::uint8_t *dst_row = s_rgb16_buf.data() + static_cast<std::size_t>(y) * row_bytes;
        for (int x = 0; x < width; ++x) {
            const std::uint16_t p = src_row[x];
            if ((p & 0x8000u) == 0u) {
                continue;
            }
            const int r = p & 31;
            const int g = (p >> 5) & 31;
            const int b = (p >> 10) & 31;
            const int lum = (r + g + g + b) >> 2;
            const std::uint8_t pal_idx = kLumToPal[std::clamp(lum, 0, 31)];
            dst_row[x >> 1] |= static_cast<std::uint8_t>((x & 1) ? (pal_idx << 4) : pal_idx);
        }
    }

    alignas(32) static std::uint16_t kFontPal16[16] = {
        RGB15(0, 0, 0),   RGB15(0, 0, 0),   RGB15(2, 2, 2),   RGB15(4, 4, 4),
        RGB15(7, 7, 7),   RGB15(9, 9, 9),   RGB15(11, 11, 11), RGB15(13, 13, 13),
        RGB15(15, 15, 15), RGB15(18, 18, 18), RGB15(20, 20, 20), RGB15(22, 22, 22),
        RGB15(24, 24, 24), RGB15(27, 27, 27), RGB15(29, 29, 29), RGB15(31, 31, 31),
    };
    const int size_x = to_ds_tex_size_enum(tex_w);
    const int size_y = to_ds_tex_size_enum(tex_h);
    DC_FlushRange(s_rgb16_buf.data(), tex_bytes);
    int ok = glTexImage2D(0, 0, GL_RGB16, size_x, size_y, 0, TEXGEN_OFF | GL_TEXTURE_COLOR0_TRANSPARENT,
                          s_rgb16_buf.data());
    for (int retry = 0; retry < 8 && ok == 0 && s_tex_lru_tail != kLruNull; ++retry) {
        if (!evict_one_stale_lru()) {
            evict_one_lru(true);
        }
        ok = glTexImage2D(0, 0, GL_RGB16, size_x, size_y, 0, TEXGEN_OFF | GL_TEXTURE_COLOR0_TRANSPARENT,
                          s_rgb16_buf.data());
    }
    s_rgb16_buf.release();
    if (ok == 0) {
        glDeleteTextures(1, &gl_id);
        dsi_gpu_preload_rgb5a1(pixels, width, height, key);
        return;
    }
    if (s_tex_pal_bytes + 32u > kMaxTexPalBytes) {
        glDeleteTextures(1, &gl_id);
        dsi_gpu_preload_rgb5a1(pixels, width, height, key);
        return;
    }
    DC_FlushRange(kFontPal16, sizeof(kFontPal16));
    glColorTableEXT(0, 0, 16, 0, 0, kFontPal16);

    insert_tex_slot(key, gl_id, tex_w, tex_h, width, height, width, height, tex_bytes, true);
}

void dsi_gpu_evict_scratch() noexcept {
    s_upload_buf.release();
    s_pad_buf.release();
    s_auto_pal16_buf.release();
    s_rgb16_buf.release();
}

std::uint32_t dsi_gpu_evict_generation() noexcept {
    return g_dsi_evict_gen;
}

void dsi_gpu_sincos_deg(float angle_deg, float &out_cos, float &out_sin) noexcept {
    const std::int32_t ds_angle = static_cast<std::int32_t>(angle_deg * (32768.0f / 360.0f));
    const std::int16_t a16 = static_cast<std::int16_t>(ds_angle & 32767);
    out_cos = static_cast<float>(cosLerp(a16)) * (1.0f / 4096.0f);
    out_sin = static_cast<float>(sinLerp(a16)) * (1.0f / 4096.0f);
}

void dsi_gpu_cache_stats(std::size_t &count, std::size_t &bytes, std::size_t &evicts) noexcept {
    count = s_tex_count;
    bytes = s_tex_vram_bytes;
    evicts = s_tex_evict_count;
}

DsiTexHandle dsi_gpu_resolve_cached_image(std::uint64_t key) {
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex) {
        return {};
    }
    touch_lru(*tex);
    return {tex->gl_id, tex->used_w, tex->used_h};
}

[[gnu::section(".itcm"), gnu::target("arm"), gnu::hot]]
void dsi_gpu_draw_sub_quad_ptr(const DsiSubQuadArgs *q) noexcept {
    const int gl_id = q->gl_id;
    const std::int32_t w_q8 = q->w_q8;
    const std::int32_t h_q8 = q->h_q8;
    const std::uint8_t alpha8 = q->alpha8;
    if (gl_id <= 0 || w_q8 == 0 || h_q8 == 0 || (s_blend_enabled && alpha8 == 0u)) {
        return;
    }
    const std::int32_t x_q8 = q->x_q8;
    const std::int32_t y_q8 = q->y_q8;
    const std::int32_t x2_q8 = x_q8 + w_q8;
    const std::int32_t y2_q8 = y_q8 + h_q8;
    const std::int32_t vw_q8 = s_viewport_w << 8;
    const std::int32_t vh_q8 = s_viewport_h << 8;
    const std::int32_t min_x = (w_q8 >= 0) ? x_q8 : x2_q8;
    const std::int32_t max_x = (w_q8 >= 0) ? x2_q8 : x_q8;
    const std::int32_t min_y = (h_q8 >= 0) ? y_q8 : y2_q8;
    const std::int32_t max_y = (h_q8 >= 0) ? y2_q8 : y_q8;
    if (max_x <= 0 || min_x >= vw_q8 || max_y <= 0 || min_y >= vh_q8) {
        return;
    }
    ensure_hw_initialized();
    const unsigned tint = q->tint;
    const std::uint32_t color_key = tint & 0xFFFFFFu;
    std::uint32_t fmt;
    if (alpha8 == 255u || !s_blend_enabled) [[likely]] {
        fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
    } else {
        const std::uint32_t alpha5 = alpha8_to_alpha5(alpha8);
        if (alpha5 == 0u)
            return;
        if (alpha5 < 31u) {
            const std::uint32_t id = s_poly_id;
            s_poly_id = (s_poly_id >= 62u) ? 1u : (s_poly_id + 1u);
            fmt = POLY_ALPHA(alpha5) | POLY_CULL_NONE | POLY_ID(id);
        } else {
            fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
        }
    }
    if (s_bound_gl_id != gl_id) {
        s_bound_gl_id = gl_id;
        s_in_quad_stream = false;
        glBindTexture(0, gl_id);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        s_in_quad_stream = false;
        glPolyFmt(fmt);
    }
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        s_in_quad_stream = false;
        glColor3b(static_cast<std::uint8_t>((tint >> 16) & 0xFFu),
                  static_cast<std::uint8_t>((tint >> 8) & 0xFFu),
                  static_cast<std::uint8_t>(tint & 0xFFu));
    }
    if (!s_in_quad_stream) {
        GFX_BEGIN = GL_QUAD;
        s_in_quad_stream = true;
    }
    const v16 z = next_depth();
    const bool inside = (min_x >= 0 && max_x <= vw_q8 && min_y >= 0 && max_y <= vh_q8);
    const v16 vx0 = inside ? static_cast<v16>((x_q8 + 4) >> 3) : to_v16_q8(x_q8);
    const v16 vy0 = inside ? static_cast<v16>((y_q8 + 4) >> 3) : to_v16_q8(y_q8);
    const v16 vx1 = inside ? static_cast<v16>((x2_q8 + 4) >> 3) : to_v16_q8(x2_q8);
    const v16 vy1 = inside ? static_cast<v16>((y2_q8 + 4) >> 3) : to_v16_q8(y2_q8);
    emit_textured_quad_verts_packed(q->s0_q4, q->t0_q4, q->s1_q4, q->t1_q4,
                                    vx0, vy0, vx1, vy1, z);
    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
    s_last_texture_id = static_cast<std::uint32_t>(gl_id);
}

[[gnu::section(".twl"), gnu::optimize("O3"), gnu::target("arm"), gnu::hot]]
void dsi_gpu_draw_static_tile_batch(const DsiStaticTileQuad *quads,
                                    std::size_t count,
                                    std::int32_t vx_q8,
                                    std::int32_t vy_q8,
                                    std::int32_t px_q8,
                                    std::int32_t py_q8,
                                    std::int32_t sx_q16,
                                    std::int32_t sy_q16,
                                    bool unit_scale) noexcept {
    if (!quads || count == 0u) {
        return;
    }
    ensure_hw_initialized();
    const std::int32_t vw_q8 = s_viewport_w << 8;
    const std::int32_t vh_q8 = s_viewport_h << 8;
    const std::int32_t ox_q8 = px_q8 - vx_q8;
    const std::int32_t oy_q8 = py_q8 - vy_q8;
    const std::int32_t vis_x0 = -ox_q8;
    const std::int32_t vis_x1 = vw_q8 - ox_q8;
    const std::int32_t vis_y0 = -oy_q8;
    const std::int32_t vis_y1 = vh_q8 - oy_q8;
    const bool blend_on = s_blend_enabled;
    int bound_gl = s_bound_gl_id;
    std::uint32_t bound_fmt = s_bound_poly_fmt;
    std::uint32_t bound_color = s_bound_color;
    bool in_stream = s_in_quad_stream;
    std::size_t drawn = 0u;
    int last_gl = -1;

    if (unit_scale) [[likely]] {
        for (std::size_t i = 0u; i < count; ++i) {
            const DsiStaticTileQuad &q = quads[i];
            const std::int32_t w_q8 = q.w_q8;
            const std::int32_t h_q8 = q.h_q8;
            const int gl_id = q.gl_id;
            const std::uint8_t alpha8 = q.alpha8;
            if (gl_id <= 0 || w_q8 == 0 || h_q8 == 0)
                continue;
            const std::int32_t rx2 = q.rx_q8 + w_q8;
            const std::int32_t rmin_x = (w_q8 >= 0) ? q.rx_q8 : rx2;
            const std::int32_t rmax_x = (w_q8 >= 0) ? rx2 : q.rx_q8;
            if (rmax_x <= vis_x0 || rmin_x >= vis_x1)
                continue;
            const std::int32_t ry2 = q.ry_q8 + h_q8;
            const std::int32_t rmin_y = (h_q8 >= 0) ? q.ry_q8 : ry2;
            const std::int32_t rmax_y = (h_q8 >= 0) ? ry2 : q.ry_q8;
            if (rmax_y <= vis_y0 || rmin_y >= vis_y1)
                continue;
            if (blend_on && alpha8 == 0u)
                continue;
            std::uint32_t fmt;
            if (alpha8 == 255u || !blend_on) [[likely]] {
                fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
            } else {
                const std::uint32_t alpha5 = alpha8_to_alpha5(alpha8);
                if (alpha5 == 0u)
                    continue;
                if (alpha5 < 31u) {
                    const std::uint32_t id = s_poly_id;
                    s_poly_id = (s_poly_id >= 62u) ? 1u : (s_poly_id + 1u);
                    fmt = POLY_ALPHA(alpha5) | POLY_CULL_NONE | POLY_ID(id);
                } else {
                    fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
                }
            }
            if (bound_gl != gl_id) {
                bound_gl = gl_id;
                in_stream = false;
                glBindTexture(0, gl_id);
            }
            if (bound_fmt != fmt) {
                bound_fmt = fmt;
                in_stream = false;
                glPolyFmt(fmt);
            }
            const unsigned tint = q.tint;
            const std::uint32_t color_key = tint & 0xFFFFFFu;
            if (bound_color != color_key) {
                bound_color = color_key;
                in_stream = false;
                glColor3b(static_cast<std::uint8_t>((tint >> 16) & 0xFFu),
                          static_cast<std::uint8_t>((tint >> 8) & 0xFFu),
                          static_cast<std::uint8_t>(tint & 0xFFu));
            }
            if (!in_stream) {
                GFX_BEGIN = GL_QUAD;
                in_stream = true;
            }
            const std::int32_t x_q8 = q.rx_q8 + ox_q8;
            const std::int32_t y_q8 = q.ry_q8 + oy_q8;
            const std::int32_t x2_q8 = rx2 + ox_q8;
            const std::int32_t y2_q8 = ry2 + oy_q8;
            const v16 z = next_depth();
            const bool inside = (rmin_x >= vis_x0 && rmax_x <= vis_x1 && rmin_y >= vis_y0 && rmax_y <= vis_y1);
            const v16 vx0 = inside ? static_cast<v16>((x_q8 + 4) >> 3) : to_v16_q8(x_q8);
            const v16 vy0 = inside ? static_cast<v16>((y_q8 + 4) >> 3) : to_v16_q8(y_q8);
            const v16 vx1 = inside ? static_cast<v16>((x2_q8 + 4) >> 3) : to_v16_q8(x2_q8);
            const v16 vy1 = inside ? static_cast<v16>((y2_q8 + 4) >> 3) : to_v16_q8(y2_q8);
            emit_textured_quad_verts_packed(q.s0_q4, q.t0_q4, q.s1_q4, q.t1_q4,
                                            vx0, vy0, vx1, vy1, z);
            ++drawn;
            last_gl = gl_id;
        }
    } else for (std::size_t i = 0u; i < count; ++i) {
        const DsiStaticTileQuad &q = quads[i];
        const int gl_id = q.gl_id;
        const std::uint8_t alpha8 = q.alpha8;
        if (gl_id <= 0 || q.w_q8 == 0 || q.h_q8 == 0 || (blend_on && alpha8 == 0u)) {
            continue;
        }
        const std::int32_t x_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(q.rx_q8 - vx_q8) * sx_q16) >> 16) + px_q8;
        const std::int32_t y_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(q.ry_q8 - vy_q8) * sy_q16) >> 16) + py_q8;
        const std::int32_t w_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(q.w_q8) * sx_q16) >> 16);
        const std::int32_t h_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(q.h_q8) * sy_q16) >> 16);
        if (w_q8 == 0 || h_q8 == 0) {
            continue;
        }
        const std::int32_t x2_q8 = x_q8 + w_q8;
        const std::int32_t y2_q8 = y_q8 + h_q8;
        const std::int32_t min_x = (w_q8 >= 0) ? x_q8 : x2_q8;
        const std::int32_t max_x = (w_q8 >= 0) ? x2_q8 : x_q8;
        const std::int32_t min_y = (h_q8 >= 0) ? y_q8 : y2_q8;
        const std::int32_t max_y = (h_q8 >= 0) ? y2_q8 : y_q8;
        if (max_x <= 0 || min_x >= vw_q8 || max_y <= 0 || min_y >= vh_q8) {
            continue;
        }
        std::uint32_t fmt;
        if (alpha8 == 255u || !blend_on) [[likely]] {
            fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
        } else {
            const std::uint32_t alpha5 = alpha8_to_alpha5(alpha8);
            if (alpha5 == 0u) {
                continue;
            }
            if (alpha5 < 31u) {
                const std::uint32_t id = s_poly_id;
                s_poly_id = (s_poly_id >= 62u) ? 1u : (s_poly_id + 1u);
                fmt = POLY_ALPHA(alpha5) | POLY_CULL_NONE | POLY_ID(id);
            } else {
                fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
            }
        }
        if (bound_gl != gl_id) {
            bound_gl = gl_id;
            in_stream = false;
            glBindTexture(0, gl_id);
        }
        if (bound_fmt != fmt) {
            bound_fmt = fmt;
            in_stream = false;
            glPolyFmt(fmt);
        }
        const unsigned tint = q.tint;
        const std::uint32_t color_key = tint & 0xFFFFFFu;
        if (bound_color != color_key) {
            bound_color = color_key;
            in_stream = false;
            glColor3b(static_cast<std::uint8_t>((tint >> 16) & 0xFFu),
                      static_cast<std::uint8_t>((tint >> 8) & 0xFFu),
                      static_cast<std::uint8_t>(tint & 0xFFu));
        }
        if (!in_stream) {
            GFX_BEGIN = GL_QUAD;
            in_stream = true;
        }
        const v16 z = next_depth();
        const bool inside = (min_x >= 0 && max_x <= vw_q8 && min_y >= 0 && max_y <= vh_q8);
        const v16 vx0 = inside ? static_cast<v16>((x_q8 + 4) >> 3) : to_v16_q8(x_q8);
        const v16 vy0 = inside ? static_cast<v16>((y_q8 + 4) >> 3) : to_v16_q8(y_q8);
        const v16 vx1 = inside ? static_cast<v16>((x2_q8 + 4) >> 3) : to_v16_q8(x2_q8);
        const v16 vy1 = inside ? static_cast<v16>((y2_q8 + 4) >> 3) : to_v16_q8(y2_q8);
        emit_textured_quad_verts_packed(q.s0_q4, q.t0_q4, q.s1_q4, q.t1_q4,
                                        vx0, vy0, vx1, vy1, z);
        ++drawn;
        last_gl = gl_id;
    }

    s_bound_gl_id = bound_gl;
    s_bound_poly_fmt = bound_fmt;
    s_bound_color = bound_color;
    s_in_quad_stream = in_stream;
    if (drawn > 0u) {
        s_frame_draw_calls += drawn;
        s_flush_draw_calls += drawn;
        s_last_texture_id = static_cast<std::uint32_t>(last_gl);
    }
}

[[gnu::section(".itcm"), gnu::target("arm")]]
void dsi_gpu_draw_sub_quad_fixed(int gl_id,
                                 std::int32_t x_q8,
                                 std::int32_t y_q8,
                                 std::int32_t w_q8,
                                 std::int32_t h_q8,
                                 std::int16_t s0_q4,
                                 std::int16_t t0_q4,
                                 std::int16_t s1_q4,
                                 std::int16_t t1_q4,
                                 unsigned tint,
                                 std::uint8_t alpha8) noexcept {
    if (gl_id <= 0 || w_q8 == 0 || h_q8 == 0 || (s_blend_enabled && alpha8 == 0)) {
        return;
    }
    const std::int32_t x2_q8 = x_q8 + w_q8;
    const std::int32_t y2_q8 = y_q8 + h_q8;
    const std::int32_t vw_q8 = s_viewport_w << 8;
    const std::int32_t vh_q8 = s_viewport_h << 8;
    const std::int32_t min_x = (w_q8 >= 0) ? x_q8 : x2_q8;
    const std::int32_t max_x = (w_q8 >= 0) ? x2_q8 : x_q8;
    const std::int32_t min_y = (h_q8 >= 0) ? y_q8 : y2_q8;
    const std::int32_t max_y = (h_q8 >= 0) ? y2_q8 : y_q8;
    if (max_x <= 0 || min_x >= vw_q8 || max_y <= 0 || min_y >= vh_q8) {
        return;
    }
    ensure_hw_initialized();
    const std::uint32_t color_key = tint & 0xFFFFFFu;
    std::uint32_t fmt;
    if (alpha8 == 255u || !s_blend_enabled) [[likely]] {
        fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
    } else {
        const std::uint32_t alpha5 = alpha8_to_alpha5(alpha8);
        if (alpha5 == 0u)
            return;
        if (alpha5 < 31u) {
            const std::uint32_t id = s_poly_id;
            s_poly_id = (s_poly_id >= 62u) ? 1u : (s_poly_id + 1u);
            fmt = POLY_ALPHA(alpha5) | POLY_CULL_NONE | POLY_ID(id);
        } else {
            fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
        }
    }
    if (s_bound_gl_id != gl_id) {
        s_bound_gl_id = gl_id;
        s_in_quad_stream = false;
        glBindTexture(0, gl_id);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        s_in_quad_stream = false;
        glPolyFmt(fmt);
    }
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        s_in_quad_stream = false;
        const std::uint8_t r = static_cast<std::uint8_t>((tint >> 16) & 0xFFu);
        const std::uint8_t g = static_cast<std::uint8_t>((tint >> 8) & 0xFFu);
        const std::uint8_t b = static_cast<std::uint8_t>(tint & 0xFFu);
        glColor3b(r, g, b);
    }
    // 24.8 fixed-point pixels -> v16 (1 pixel = 32 v16 units): x_v16 = x_q8 >> 3
    const v16 z = next_depth();
    const v16 vx0 = to_v16_q8(x_q8);
    const v16 vy0 = to_v16_q8(y_q8);
    const v16 vx1 = to_v16_q8(x2_q8);
    const v16 vy1 = to_v16_q8(y2_q8);
    if (!s_in_quad_stream) {
        GFX_BEGIN = GL_QUAD;
        s_in_quad_stream = true;
    }
    emit_textured_quad_verts_packed(s0_q4, t0_q4, s1_q4, t1_q4, vx0, vy0, vx1, vy1, z);
    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
    s_last_texture_id = static_cast<std::uint32_t>(gl_id);
}

void dsi_gpu_draw_sub_quads_fixed(int gl_id,
                                  const DsiSubQuad *quads,
                                  std::size_t count,
                                  unsigned tint,
                                  std::uint8_t alpha8) noexcept {
    if (gl_id <= 0 || !quads || count == 0) {
        return;
    }
    const std::uint32_t alpha5 = alpha8_to_alpha5(alpha8);
    if (s_blend_enabled && (alpha8 == 0u || alpha5 == 0u)) {
        return;
    }
    if (s_blend_enabled && alpha5 < 31u) {
        // Translucent quads need distinct per-polygon IDs for correct blending order.
        for (std::size_t i = 0; i < count; ++i) {
            const DsiSubQuad &q = quads[i];
            dsi_gpu_draw_sub_quad_fixed(gl_id, q.x_q8, q.y_q8, q.w_q8, q.h_q8, q.s0_q4, q.t0_q4,
                                        q.s1_q4, q.t1_q4, tint, alpha8);
        }
        return;
    }

    ensure_hw_initialized();
    const std::int32_t vw_q8 = s_viewport_w << 8;
    const std::int32_t vh_q8 = s_viewport_h << 8;
    bool began = false;
    for (std::size_t i = 0; i < count; ++i) {
        const DsiSubQuad &q = quads[i];
        if (q.w_q8 == 0 || q.h_q8 == 0) {
            continue;
        }
        const std::int32_t x2_q8 = q.x_q8 + q.w_q8;
        const std::int32_t y2_q8 = q.y_q8 + q.h_q8;
        const std::int32_t min_x = (q.w_q8 >= 0) ? q.x_q8 : x2_q8;
        const std::int32_t max_x = (q.w_q8 >= 0) ? x2_q8 : q.x_q8;
        const std::int32_t min_y = (q.h_q8 >= 0) ? q.y_q8 : y2_q8;
        const std::int32_t max_y = (q.h_q8 >= 0) ? y2_q8 : q.y_q8;
        if (max_x <= 0 || min_x >= vw_q8 || max_y <= 0 || min_y >= vh_q8) {
            continue;
        }
        if (!began) {
            const std::uint32_t fmt = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
            const std::uint32_t color_key = tint & 0xFFFFFFu;
            if (s_bound_gl_id != gl_id) {
                s_bound_gl_id = gl_id;
                s_in_quad_stream = false;
                glBindTexture(0, gl_id);
            }
            if (s_bound_poly_fmt != fmt) {
                s_bound_poly_fmt = fmt;
                s_in_quad_stream = false;
                glPolyFmt(fmt);
            }
            if (s_bound_color != color_key) {
                s_bound_color = color_key;
                s_in_quad_stream = false;
                const std::uint8_t r = static_cast<std::uint8_t>((tint >> 16) & 0xFFu);
                const std::uint8_t g = static_cast<std::uint8_t>((tint >> 8) & 0xFFu);
                const std::uint8_t b = static_cast<std::uint8_t>(tint & 0xFFu);
                glColor3b(r, g, b);
            }
            if (!s_in_quad_stream) {
                GFX_BEGIN = GL_QUAD;
                s_in_quad_stream = true;
            }
            began = true;
        }
        const v16 z = next_depth();
        emit_textured_quad_verts_packed(q.s0_q4, q.t0_q4, q.s1_q4, q.t1_q4,
                                        to_v16_q8(q.x_q8), to_v16_q8(q.y_q8),
                                        to_v16_q8(x2_q8), to_v16_q8(y2_q8), z);
        ++s_frame_draw_calls;
        ++s_flush_draw_calls;
        s_last_texture_id = static_cast<std::uint32_t>(gl_id);
    }
}

bool dsi_gpu_cached_image(int width,
                          int height,
                          double x,
                          double y,
                          double draw_width,
                          double draw_height,
                          double angle,
                          unsigned tint,
                          double opacity,
                          std::uint64_t key) {
    (void)width;
    (void)height;
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex)
        return false;
    touch_lru(*tex);
    draw_textured_quad_internal(tex->gl_id, tex->used_w, tex->used_h, x, y, draw_width,
                                draw_height, 0.0f, 0.0f, 1.0f, 1.0f, angle, tint, opacity);
    return true;
}

bool dsi_gpu_cached_sub_image(double x,
                              double y,
                              double dw,
                              double dh,
                              float u0,
                              float v0,
                              float u1,
                              float v1,
                              unsigned tint,
                              double opacity,
                              std::uint64_t key,
                              double angle) {
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex)
        return false;
    touch_lru(*tex);
    draw_textured_quad_internal(tex->gl_id, tex->used_w, tex->used_h, x, y, dw, dh, u0, v0, u1, v1,
                                angle, tint, opacity);
    return true;
}

void dsi_gpu_image(std::span<const std::uint32_t> pixels,
                   int stride,
                   int left,
                   int top,
                   int width,
                   int height,
                   double x,
                   double y,
                   double draw_width,
                   double draw_height,
                   double angle,
                   unsigned tint,
                   double opacity,
                   std::uint64_t key) {
    if (key != 0) {
        if (!dsi_gpu_has_cached_image(key)) {
            dsi_gpu_preload_image(pixels, stride, left, top, width, height, key);
        }
        (void)dsi_gpu_cached_image(width, height, x, y, draw_width, draw_height, angle, tint, opacity, key);
        return;
    }

    int gl_id = 0;
    int tex_w = 0;
    int tex_h = 0;
    int used_w = 0;
    int used_h = 0;
    std::size_t bytes = 0;
    if (!upload_rgb5a1_texture(pixels, stride, left, top, width, height, gl_id, tex_w, tex_h, used_w, used_h, bytes)) {
        return;
    }
    draw_textured_quad_internal(gl_id, used_w, used_h, x, y, draw_width, draw_height, 0.0f, 0.0f, 1.0f, 1.0f, angle,
                                tint, opacity);
    s_pending_delete_textures.push_back(gl_id);
}

void dsi_gpu_set_viewport(int width, int height) {
    const int nw = std::max(1, width);
    const int nh = std::max(1, height);
    if (nw == s_viewport_w && nh == s_viewport_h) {
        return;
    }
    s_viewport_w = nw;
    s_viewport_h = nh;
    s_viewport_wf = static_cast<float>(s_viewport_w);
    s_viewport_hf = static_cast<float>(s_viewport_h);
    if (s_hw_initialized) {
        glViewport(0, 0, 255, 191);
        apply_matrices();
    }
}

void dsi_gpu_set_blend_enable(bool enabled) {
    s_blend_enabled = enabled;
    s_tint_cache_valid = false;
    s_in_quad_stream = false;
    if (s_hw_initialized) {
        if (enabled) {
            glEnable(GL_BLEND);
        } else {
            glDisable(GL_BLEND);
        }
    }
}

void dsi_gpu_set_blend_mode(int src_rgb, int dst_rgb, int src_a, int dst_a, int eq_rgb, int eq_a) {
    (void)src_rgb;
    (void)dst_rgb;
    (void)src_a;
    (void)dst_a;
    (void)eq_rgb;
    (void)eq_a;
}

void dsi_gpu_set_alpha_test(bool enabled, float ref) {
    s_alpha_test_enabled = enabled;
    s_alpha_test_ref = ref;
    s_in_quad_stream = false;
    if (!s_hw_initialized) {
        return;
    }
    apply_alpha_test_hw();
}

void dsi_gpu_set_color_mask(bool r, bool g, bool b, bool a) {
    (void)r;
    (void)g;
    (void)b;
    (void)a;
}

void dsi_gpu_set_frame_number(std::size_t frame) {
    s_current_frame = frame;
}

std::size_t dsi_gpu_flush_draw_calls() {
    return s_flush_draw_calls;
}

std::size_t dsi_gpu_frame_draw_calls() {
    return s_frame_draw_calls;
}

std::uint32_t dsi_gpu_last_texture_id() {
    return s_last_texture_id;
}

std::vector<std::uint32_t> dsi_gpu_textures_used() {
    return s_textures_used;
}

std::uint32_t dsi_gpu_pixel(int x, int y) {
    (void)x;
    (void)y;
    return 0xff000000u;
}

std::uint32_t dsi_gpu_surface_pixel(std::uint32_t surface_id, int x, int y) {
    (void)surface_id;
    (void)x;
    (void)y;
    return 0xff000000u;
}

bool dsi_gpu_readback(int width, int height, std::span<std::uint32_t> pixels) noexcept {
    (void)width;
    (void)height;
    (void)pixels;
    return false;
}

std::uint32_t dsi_gpu_surface_create(int width, int height) {
    (void)width;
    (void)height;
    return 0u;
}

void dsi_gpu_surface_destroy(std::uint32_t surface_id) {
    (void)surface_id;
}

void dsi_gpu_surface_bind(std::uint32_t surface_id, int width, int height) {
    (void)surface_id;
    (void)width;
    (void)height;
}

void dsi_gpu_surface_clear(std::uint32_t argb) {
    (void)argb;
}

bool dsi_gpu_surface_draw(std::uint32_t surface_id,
                          double left,
                          double top,
                          double width,
                          double height,
                          double x,
                          double y,
                          double dw,
                          double dh,
                          double angle,
                          unsigned tint,
                          double opacity) {
    (void)surface_id;
    (void)left;
    (void)top;
    (void)width;
    (void)height;
    (void)x;
    (void)y;
    (void)dw;
    (void)dh;
    (void)angle;
    (void)tint;
    (void)opacity;
    return false;
}

} // namespace regml
#endif
