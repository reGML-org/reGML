#pragma once

#include <cstdint>

#if REGML_DSI
#include "platform/dsi/gpu.hpp"

namespace regml::dsi::draw {

struct ViewCache {
    std::uint32_t view_gen = 0;
    std::uint64_t rsc_bits = 0xFFFFFFFFFFFFFFFFULL;
    std::int32_t vx_q8 = 0, vy_q8 = 0;
    std::int32_t px_q8 = 0, py_q8 = 0;
    std::int32_t sx_q16 = 0, sy_q16 = 0;
    bool unit_scale = false;
};

struct QuadMemo {
    std::uint64_t x_bits = 0, y_bits = 0;
    std::uint32_t view_gen = 0;
    std::int32_t rx_q8 = 0, ry_q8 = 0;
    std::int32_t dx_q8 = 0, dy_q8 = 0, dw_q8 = 0, dh_q8 = 0;
    std::uint8_t valid = 0;
};

[[gnu::section(".twl"), gnu::optimize("O3"), gnu::target("arm"), gnu::hot]]
inline void sync_view(ViewCache &vc,
                      std::uint32_t view_gen,
                      double rsc,
                      double view_x, double view_y,
                      double port_x, double port_y,
                      double view_sx, double view_sy) noexcept {
    std::uint64_t rsc_bits = 0;
    __builtin_memcpy(&rsc_bits, &rsc, 8);
    if (vc.view_gen == view_gen && vc.rsc_bits == rsc_bits)
        return;
    vc.view_gen = view_gen;
    vc.rsc_bits = rsc_bits;
    vc.vx_q8 = static_cast<std::int32_t>(view_x * 256.0 + (view_x >= 0.0 ? 0.5 : -0.5));
    vc.vy_q8 = static_cast<std::int32_t>(view_y * 256.0 + (view_y >= 0.0 ? 0.5 : -0.5));
    vc.px_q8 = static_cast<std::int32_t>(port_x * rsc * 256.0 + (port_x >= 0.0 ? 0.5 : -0.5));
    vc.py_q8 = static_cast<std::int32_t>(port_y * rsc * 256.0 + (port_y >= 0.0 ? 0.5 : -0.5));
    vc.sx_q16 = static_cast<std::int32_t>(view_sx * rsc * 65536.0 + 0.5);
    vc.sy_q16 = static_cast<std::int32_t>(view_sy * rsc * 65536.0 + 0.5);
    vc.unit_scale = (vc.sx_q16 == 65536 && vc.sy_q16 == 65536);
}

[[gnu::section(".twl"), gnu::optimize("O3"), gnu::target("arm"), gnu::hot]]
inline void emit_quad_cached(const ViewCache &vc,
                             QuadMemo &memo,
                             std::uint64_t x_bits,
                             std::uint64_t y_bits,
                             double x, double y,
                             std::int32_t dx_off_q8,
                             std::int32_t dy_off_q8,
                             std::int32_t base_dw_q8,
                             std::int32_t base_dh_q8,
                             int gl_id,
                             std::int16_t s0, std::int16_t t0,
                             std::int16_t s1, std::int16_t t1,
                             unsigned tint, std::uint8_t a8) noexcept {
    if (memo.valid && memo.view_gen == vc.view_gen &&
        memo.x_bits == x_bits && memo.y_bits == y_bits) {
        const DsiSubQuadArgs args{gl_id, memo.dx_q8, memo.dy_q8, memo.dw_q8, memo.dh_q8,
                                  s0, t0, s1, t1, tint, a8};
        dsi_gpu_draw_sub_quad_ptr(&args);
        return;
    }
    std::int32_t rx_q8, ry_q8;
    if (memo.valid && memo.x_bits == x_bits && memo.y_bits == y_bits) {
        rx_q8 = memo.rx_q8;
        ry_q8 = memo.ry_q8;
    } else {
        const float fx = static_cast<float>(x);
        const float fy = static_cast<float>(y);
        rx_q8 = static_cast<std::int32_t>(fx * 256.0f + (fx >= 0.0f ? 0.5f : -0.5f)) + dx_off_q8;
        ry_q8 = static_cast<std::int32_t>(fy * 256.0f + (fy >= 0.0f ? 0.5f : -0.5f)) + dy_off_q8;
        memo.x_bits = x_bits;
        memo.y_bits = y_bits;
        memo.rx_q8 = rx_q8;
        memo.ry_q8 = ry_q8;
    }
    std::int32_t dx_q8, dy_q8, dw_q8, dh_q8;
    if (vc.unit_scale) {
        dx_q8 = rx_q8 - vc.vx_q8 + vc.px_q8;
        dy_q8 = ry_q8 - vc.vy_q8 + vc.py_q8;
        dw_q8 = base_dw_q8;
        dh_q8 = base_dh_q8;
    } else {
        dx_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(rx_q8 - vc.vx_q8) * vc.sx_q16) >> 16) + vc.px_q8;
        dy_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(ry_q8 - vc.vy_q8) * vc.sy_q16) >> 16) + vc.py_q8;
        dw_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(base_dw_q8) * vc.sx_q16) >> 16);
        dh_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(base_dh_q8) * vc.sy_q16) >> 16);
    }
    memo.view_gen = vc.view_gen;
    memo.dx_q8 = dx_q8;
    memo.dy_q8 = dy_q8;
    memo.dw_q8 = dw_q8;
    memo.dh_q8 = dh_q8;
    memo.valid = 1;
    const DsiSubQuadArgs args{gl_id, dx_q8, dy_q8, dw_q8, dh_q8,
                              s0, t0, s1, t1, tint, a8};
    dsi_gpu_draw_sub_quad_ptr(&args);
}

[[gnu::section(".twl"), gnu::optimize("O3"), gnu::target("arm"), gnu::hot]]
inline void emit_quad_cached_f(const ViewCache &vc,
                               QuadMemo &memo,
                               float x, float y,
                               std::int32_t dx_off_q8,
                               std::int32_t dy_off_q8,
                               std::int32_t base_dw_q8,
                               std::int32_t base_dh_q8,
                               int gl_id,
                               std::int16_t s0, std::int16_t t0,
                               std::int16_t s1, std::int16_t t1,
                               unsigned tint, std::uint8_t a8) noexcept {
    std::uint32_t x_bits = 0, y_bits = 0;
    __builtin_memcpy(&x_bits, &x, 4);
    __builtin_memcpy(&y_bits, &y, 4);
    if (memo.valid && memo.view_gen == vc.view_gen &&
        static_cast<std::uint32_t>(memo.x_bits) == x_bits &&
        static_cast<std::uint32_t>(memo.y_bits) == y_bits) {
        const DsiSubQuadArgs args{gl_id, memo.dx_q8, memo.dy_q8, memo.dw_q8, memo.dh_q8,
                                  s0, t0, s1, t1, tint, a8};
        dsi_gpu_draw_sub_quad_ptr(&args);
        return;
    }
    std::int32_t rx_q8, ry_q8;
    if (memo.valid &&
        static_cast<std::uint32_t>(memo.x_bits) == x_bits &&
        static_cast<std::uint32_t>(memo.y_bits) == y_bits) {
        rx_q8 = memo.rx_q8;
        ry_q8 = memo.ry_q8;
    } else {
        rx_q8 = static_cast<std::int32_t>(x * 256.0f + (x >= 0.0f ? 0.5f : -0.5f)) + dx_off_q8;
        ry_q8 = static_cast<std::int32_t>(y * 256.0f + (y >= 0.0f ? 0.5f : -0.5f)) + dy_off_q8;
        memo.x_bits = x_bits;
        memo.y_bits = y_bits;
        memo.rx_q8 = rx_q8;
        memo.ry_q8 = ry_q8;
    }
    std::int32_t dx_q8, dy_q8, dw_q8, dh_q8;
    if (vc.unit_scale) {
        dx_q8 = rx_q8 - vc.vx_q8 + vc.px_q8;
        dy_q8 = ry_q8 - vc.vy_q8 + vc.py_q8;
        dw_q8 = base_dw_q8;
        dh_q8 = base_dh_q8;
    } else {
        dx_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(rx_q8 - vc.vx_q8) * vc.sx_q16) >> 16) + vc.px_q8;
        dy_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(ry_q8 - vc.vy_q8) * vc.sy_q16) >> 16) + vc.py_q8;
        dw_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(base_dw_q8) * vc.sx_q16) >> 16);
        dh_q8 = static_cast<std::int32_t>((static_cast<std::int64_t>(base_dh_q8) * vc.sy_q16) >> 16);
    }
    memo.view_gen = vc.view_gen;
    memo.dx_q8 = dx_q8;
    memo.dy_q8 = dy_q8;
    memo.dw_q8 = dw_q8;
    memo.dh_q8 = dh_q8;
    memo.valid = 1;
    const DsiSubQuadArgs args{gl_id, dx_q8, dy_q8, dw_q8, dh_q8,
                              s0, t0, s1, t1, tint, a8};
    dsi_gpu_draw_sub_quad_ptr(&args);
}

} // namespace regml::dsi::draw
#endif
