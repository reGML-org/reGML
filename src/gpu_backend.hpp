#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#if REGML_WII
#include "platform/wii/gpu.hpp"
#elif REGML_DSI
#include "platform/dsi/gpu.hpp"
#elif REGML_GLMODERN
#include "glmodern/gl_gpu.hpp"
#elif REGML_GX2
#include "gx2/gx2_gpu.hpp"
#endif

// Zero-overhead compile-time GPU backend dispatch.
// Every function inlines directly to the active platform backend with no vtable cost.
namespace regml::gpu {

#if REGML_WII || REGML_DSI || REGML_GLMODERN || REGML_GX2
inline constexpr bool available = true;
#else
inline constexpr bool available = false;
#endif

#if REGML_GLMODERN || REGML_GX2
inline constexpr bool has_shaders = true;
#else
inline constexpr bool has_shaders = false;
#endif

#if REGML_WII
#define REGML_GPU_DISPATCH(name) ::regml::wii_gpu_##name
#elif REGML_DSI
#define REGML_GPU_DISPATCH(name) ::regml::dsi_gpu_##name
#elif REGML_GLMODERN
#define REGML_GPU_DISPATCH(name) ::regml::glmodern::gl_gpu_##name
#elif REGML_GX2
#define REGML_GPU_DISPATCH(name) ::regml::gx2::gx2_gpu_##name
#endif

#ifdef REGML_GPU_DISPATCH

inline void begin() { REGML_GPU_DISPATCH(begin)(); }
inline void flush() { REGML_GPU_DISPATCH(flush)(); }
inline void presented() { REGML_GPU_DISPATCH(presented)(); }

inline void box(double x, double y, double w, double h, std::uint32_t rgba) {
    REGML_GPU_DISPATCH(box)(x, y, w, h, rgba);
}
inline void box_batch_begin() { REGML_GPU_DISPATCH(box_batch_begin)(); }
inline void box_batch_end() { REGML_GPU_DISPATCH(box_batch_end)(); }
inline void circle(double x, double y, double r, bool outline, std::uint32_t rgba) {
    REGML_GPU_DISPATCH(circle)(x, y, r, outline, rgba);
}
inline void triangle(double x1, double y1, double x2, double y2, double x3, double y3, std::uint32_t rgba) {
    REGML_GPU_DISPATCH(triangle)(x1, y1, x2, y2, x3, y3, rgba);
}

inline void image(std::span<const std::uint32_t> pixels,
                  int stride,
                  int left,
                  int top,
                  int width,
                  int height,
                  double x,
                  double y,
                  double dw,
                  double dh,
                  double angle,
                  unsigned tint,
                  double opacity,
                  std::uint64_t key = 0) {
    REGML_GPU_DISPATCH(image)(pixels, stride, left, top, width, height, x, y, dw, dh, angle, tint, opacity, key);
}

inline bool cached_image(int width,
                         int height,
                         double x,
                         double y,
                         double dw,
                         double dh,
                         double angle,
                         unsigned tint,
                         double opacity,
                         std::uint64_t key) {
    return REGML_GPU_DISPATCH(cached_image)(width, height, x, y, dw, dh, angle, tint, opacity, key);
}

inline bool cached_sub_image(double x,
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
                             double angle = 0.0) {
    return REGML_GPU_DISPATCH(cached_sub_image)(x, y, dw, dh, u0, v0, u1, v1, tint, opacity, key, angle);
}

inline bool has_cached_image(std::uint64_t key) { return REGML_GPU_DISPATCH(has_cached_image)(key); }

inline void preload_image(std::span<const std::uint32_t> pixels,
                          int stride,
                          int left,
                          int top,
                          int width,
                          int height,
                          std::uint64_t key) {
    REGML_GPU_DISPATCH(preload_image)(pixels, stride, left, top, width, height, key);
}

inline std::uint32_t pixel(int x, int y) { return REGML_GPU_DISPATCH(pixel)(x, y); }
inline std::uint32_t surface_pixel(std::uint32_t surface_id, int x, int y) {
    return REGML_GPU_DISPATCH(surface_pixel)(surface_id, x, y);
}
inline bool readback(int width, int height, std::span<std::uint32_t> pixels) noexcept {
    return REGML_GPU_DISPATCH(readback)(width, height, pixels);
}

inline void set_viewport(int width, int height) { REGML_GPU_DISPATCH(set_viewport)(width, height); }
inline void set_blend_enable(bool enabled) { REGML_GPU_DISPATCH(set_blend_enable)(enabled); }
inline void set_blend_mode(int src_rgb, int dst_rgb, int src_a, int dst_a, int eq_rgb = 0, int eq_a = 0) {
    REGML_GPU_DISPATCH(set_blend_mode)(src_rgb, dst_rgb, src_a, dst_a, eq_rgb, eq_a);
}
inline void set_alpha_test(bool enabled, float ref = 0.0f) { REGML_GPU_DISPATCH(set_alpha_test)(enabled, ref); }
inline void set_color_mask(bool r, bool g, bool b, bool a) { REGML_GPU_DISPATCH(set_color_mask)(r, g, b, a); }

inline void set_frame_number(std::size_t frame) { REGML_GPU_DISPATCH(set_frame_number)(frame); }
inline std::size_t flush_draw_calls() { return REGML_GPU_DISPATCH(flush_draw_calls)(); }
inline std::size_t frame_draw_calls() { return REGML_GPU_DISPATCH(frame_draw_calls)(); }
inline std::uint32_t last_texture_id() { return REGML_GPU_DISPATCH(last_texture_id)(); }
inline std::vector<std::uint32_t> textures_used() { return REGML_GPU_DISPATCH(textures_used)(); }

inline std::uint32_t surface_create(int width, int height) {
    return REGML_GPU_DISPATCH(surface_create)(width, height);
}
inline void surface_destroy(std::uint32_t surface_id) { REGML_GPU_DISPATCH(surface_destroy)(surface_id); }
inline void surface_bind(std::uint32_t surface_id, int width, int height) {
    REGML_GPU_DISPATCH(surface_bind)(surface_id, width, height);
}
inline void surface_clear(std::uint32_t argb) { REGML_GPU_DISPATCH(surface_clear)(argb); }
inline bool surface_draw(std::uint32_t surface_id,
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
    return REGML_GPU_DISPATCH(surface_draw)(surface_id, left, top, width, height, x, y, dw, dh, angle, tint, opacity);
}

#undef REGML_GPU_DISPATCH

#else

inline void begin() {}
inline void flush() {}
inline void presented() {}
inline void box(double, double, double, double, std::uint32_t) {}
inline void box_batch_begin() {}
inline void box_batch_end() {}
inline void circle(double, double, double, bool, std::uint32_t) {}
inline void triangle(double, double, double, double, double, double, std::uint32_t) {}
inline void image(std::span<const std::uint32_t>, int, int, int, int, int, double, double, double, double, double, unsigned, double, std::uint64_t = 0) {}
inline bool cached_image(int, int, double, double, double, double, double, unsigned, double, std::uint64_t) { return false; }
inline bool cached_sub_image(double, double, double, double, float, float, float, float, unsigned, double, std::uint64_t, double = 0.0) { return false; }
inline bool has_cached_image(std::uint64_t) { return false; }
inline void preload_image(std::span<const std::uint32_t>, int, int, int, int, int, std::uint64_t) {}
inline std::uint32_t pixel(int, int) { return 0; }
inline std::uint32_t surface_pixel(std::uint32_t, int, int) { return 0; }
inline bool readback(int, int, std::span<std::uint32_t>) noexcept { return false; }
inline void set_viewport(int, int) {}
inline void set_blend_enable(bool) {}
inline void set_blend_mode(int, int, int, int, int = 0, int = 0) {}
inline void set_alpha_test(bool, float = 0.0f) {}
inline void set_color_mask(bool, bool, bool, bool) {}
inline void set_frame_number(std::size_t) {}
inline std::size_t flush_draw_calls() { return 0; }
inline std::size_t frame_draw_calls() { return 0; }
inline std::uint32_t last_texture_id() { return 0; }
inline std::vector<std::uint32_t> textures_used() { return {}; }
inline std::uint32_t surface_create(int, int) { return 0; }
inline void surface_destroy(std::uint32_t) {}
inline void surface_bind(std::uint32_t, int, int) {}
inline void surface_clear(std::uint32_t) {}
inline bool surface_draw(std::uint32_t, double, double, double, double, double, double, double, double, double, unsigned, double) { return false; }

#endif

#if REGML_GLMODERN
inline bool shader_compile(int id, std::string_view name, std::string_view es_v, std::string_view es_f, std::string_view v, std::string_view f) {
    return ::regml::glmodern::gl_gpu_shader_compile(id, name, es_v, es_f, v, f);
}
inline bool shader_is_compiled(int id) { return ::regml::glmodern::gl_gpu_shader_is_compiled(id); }
inline void shader_set(int id) { ::regml::glmodern::gl_gpu_shader_set(id); }
inline void shader_set_uniform_f(int id, std::string_view name, std::span<const double> values) {
    ::regml::glmodern::gl_gpu_shader_set_uniform_f(id, name, values);
}
inline void shader_set_uniform_i(int id, std::string_view name, std::span<const double> values) {
    ::regml::glmodern::gl_gpu_shader_set_uniform_i(id, name, values);
}
inline void shader_bind_texture_stage(int id, std::string_view s, std::uint64_t k, std::span<const std::uint32_t> px, int w, int h, std::uint32_t sid) {
    ::regml::glmodern::gl_gpu_shader_bind_texture_stage(id, s, k, px, w, h, sid);
}
#elif REGML_GX2
inline bool shader_compile(int id, std::string_view name, std::string_view es_v, std::string_view es_f, std::string_view v, std::string_view f) {
    return ::regml::gx2::gx2_gpu_shader_compile(id, name, es_v, es_f, v, f);
}
inline bool shader_is_compiled(int id) { return ::regml::gx2::gx2_gpu_shader_is_compiled(id); }
inline void shader_set(int id) { ::regml::gx2::gx2_gpu_shader_set(id); }
inline void shader_set_uniform_f(int id, std::string_view name, std::span<const double> values) {
    ::regml::gx2::gx2_gpu_shader_set_uniform_f(id, name, values);
}
inline void shader_set_uniform_i(int id, std::string_view name, std::span<const double> values) {
    ::regml::gx2::gx2_gpu_shader_set_uniform_i(id, name, values);
}
inline void shader_bind_texture_stage(int id, std::string_view s, std::uint64_t k, std::span<const std::uint32_t> px, int w, int h, std::uint32_t sid) {
    ::regml::gx2::gx2_gpu_shader_bind_texture_stage(id, s, k, px, w, h, sid);
}
#else
inline bool shader_compile(int, std::string_view, std::string_view, std::string_view, std::string_view, std::string_view) { return false; }
inline bool shader_is_compiled(int) { return false; }
inline void shader_set(int) {}
inline void shader_set_uniform_f(int, std::string_view, std::span<const double>) {}
inline void shader_set_uniform_i(int, std::string_view, std::span<const double>) {}
inline void shader_bind_texture_stage(int, std::string_view, std::uint64_t, std::span<const std::uint32_t>, int, int, std::uint32_t) {}
#endif

} // namespace regml::gpu
