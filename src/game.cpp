#include "game.hpp"
#include "audio/sdl/audio.hpp"
#include "bit_cast.hpp"
#include "gmrt_ir.hpp"
#include "gmrt_project.hpp"
#include "gmrt_vm.hpp"
#include "gmrt_wad.hpp"
#include "hash.hpp"
#include "ini.hpp"
#include "instance_ptr.hpp"
#include "interpreter.hpp"
#include "json.hpp"
#include "linker.hpp"
#include "lookup.hpp"
#include "rendersoftware/assets.hpp"
#include "video/video_player.hpp"
#if REGML_WIIU
#include "platform/wiiu/paths.hpp"
#endif
#if REGML_GLMODERN
#include "glmodern/gl_gpu.hpp"
#endif
#if REGML_GX2
#include "gx2/gx2_gpu.hpp"
#endif
#if REGML_WII
#include "platform/wii/gpu.hpp"
#include "platform/wii/host.hpp"
#endif
#if REGML_DSI
#include "platform/dsi/aot.hpp"
#include "platform/dsi/gpu.hpp"
#include "platform/dsi/perf_log.hpp"
#include "platform/dsi/save_store.hpp"
#include <sys/stat.h>
#include <nds.h>
namespace regml {
std::uint64_t dsi_timer_ticks() noexcept;
[[gnu::noinline]]
bool dsi_text_cache_try_replay(int inst_id, std::uint64_t key, int cw, int ch,
                               const void *assets_ptr) noexcept;
void dsi_text_cache_begin_record(int inst_id, std::uint64_t key, int cw, int ch) noexcept;
void dsi_text_cache_end_record(bool ok, std::uint64_t post_key) noexcept;
bool dsi_draw_text_char_fast(const void *assets_ptr, const Canvas &canvas, int font,
                             std::uint8_t ch, std::uint64_t x_raw, std::uint64_t y_raw,
                             unsigned color, double alpha,
                             std::uint64_t sx_raw, std::uint64_t sy_raw) noexcept;
}
#endif
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <queue>
#include <random>
#include <sstream>
#include "flat_map.hpp"
#include <unordered_map>
#include <unordered_set>
#include <utility>

#if defined(__GNUC__) || defined(__clang__)
#define REGML_NOINLINE_LAMBDA __attribute__((noinline))
#else
#define REGML_NOINLINE_LAMBDA
#endif
#if REGML_WITH_SDL2
#include <SDL2/SDL.h>
#endif
namespace regml {
namespace {


template <class Map, class Key> auto heterogeneous_find(Map &map, const Key &key) {
    if constexpr (std::is_same_v<std::decay_t<Map>,
                                 FlatMap<typename Map::key_type, typename Map::mapped_type,
                                         typename Map::hasher, typename Map::key_equal>>) {
        return map.find(key);
    } else {
        const auto bucket_count = map.bucket_count();
        if (bucket_count == 0)
            return map.end();
        const auto bucket = map.hash_function()(key) % bucket_count;
        for (auto local = map.begin(bucket); local != map.end(bucket); ++local) {
            if (map.key_eq()(local->first, key))
                return map.find(local->first);
        }
        return map.end();
    }
}

bool has_device_prefix(std::string_view path) noexcept {
    const auto colon = path.find(':');
    const auto separator = path.find_first_of("/\\");
    return colon != std::string_view::npos && (separator == std::string_view::npos || colon < separator);
}

[[nodiscard]] inline Value narrow_real_to_value(double d) noexcept {
    if (std::isfinite(d) && !(d == 0.0 && std::signbit(d)) && d >= -2147483648.0 && d <= 2147483647.0) {
        const auto i = static_cast<std::int32_t>(d);
        if (static_cast<double>(i) == d)
            return Value{i};
    }
    return Value{d};
}

[[nodiscard]] inline Value narrow_i64_to_value(std::int64_t v) noexcept {
    if (v >= std::numeric_limits<std::int32_t>::min() &&
        v <= std::numeric_limits<std::int32_t>::max())
        return Value{static_cast<std::int32_t>(v)};
    return Value{static_cast<double>(v)};
}

[[nodiscard]] inline std::int32_t fast_i32_div_trunc(std::int32_t a, std::int32_t b) noexcept {
#if REGML_DSI
    return div32(a, b);
#else
    return a / b;
#endif
}

[[nodiscard]] inline std::int32_t fast_i32_mod_trunc(std::int32_t a, std::int32_t b) noexcept {
#if REGML_DSI
    return mod32(a, b);
#else
    return a % b;
#endif
}

[[nodiscard]] inline bool fast_i32_arith(Opcode op, std::int32_t ia, std::int32_t ib, Value &out) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    std::int32_t res = 0;
    if (op == Opcode::add) {
        if (!__builtin_add_overflow(ia, ib, &res)) {
            out = res;
            return true;
        }
        return false;
    }
    if (op == Opcode::sub) {
        if (!__builtin_sub_overflow(ia, ib, &res)) {
            out = res;
            return true;
        }
        return false;
    }
    if (op == Opcode::mul) {
        if (!__builtin_mul_overflow(ia, ib, &res)) {
            out = res;
            return true;
        }
        return false;
    }
#else
    if (op == Opcode::add || op == Opcode::sub || op == Opcode::mul) {
        const std::int64_t a = ia, b = ib;
        const std::int64_t r = (op == Opcode::add) ? (a + b) : (op == Opcode::sub) ? (a - b) : (a * b);
        if (r >= std::numeric_limits<std::int32_t>::min() &&
            r <= std::numeric_limits<std::int32_t>::max()) {
            out = static_cast<std::int32_t>(r);
            return true;
        }
        return false;
    }
#endif
    if (ib == 0 || (ia == std::numeric_limits<std::int32_t>::min() && ib == -1))
        return false;
    if (op == Opcode::rem) {
        out = fast_i32_div_trunc(ia, ib);
        return true;
    }
    if (op == Opcode::mod) {
        out = fast_i32_mod_trunc(ia, ib);
        return true;
    }
    if (op == Opcode::div) {
        const std::int32_t q = fast_i32_div_trunc(ia, ib);
        if (q * ib == ia) {
            out = q;
            return true;
        }
    }
    return false;
}

bool is_absolute_or_device_path(const std::filesystem::path &path, std::string_view raw) {
    return path.is_absolute() || has_device_prefix(raw);
}

struct GameChangeRequested {};

#if REGML_WII || REGML_LOW_MEMORY
constexpr bool build_instruction_index = false;
constexpr bool lazy_programs = true;
#else
constexpr bool build_instruction_index = true;
constexpr bool lazy_programs = false;
#endif
#if REGML_WIIU
void wiiu_load_trace(std::string_view stage) {
    static const bool enabled = std::filesystem::exists("/vol/external01/reGML/regml-trace.enabled");
    if (!enabled)
        return;
    static std::ofstream log("/vol/external01/reGML/regml-session-trace.log", std::ios::trunc);
    if (log) {
        log << stage << '\n';
        log.flush();
    }
}
#else
void wiiu_load_trace(std::string_view) {}
#endif
template <class Factory> auto load_stage(std::string_view name, Factory factory) {
#if REGML_WII
    struct MemoryReport {
        std::string_view name;
        ~MemoryReport() { report_wii_memory(name); }
    } report{name};
    report_wii_memory(name);
#endif
#if REGML_WIIU
    wiiu_load_trace(std::string("begin:") + std::string(name));
#endif
#if REGML_DSI
    std::printf("Stage: %.*s\n", static_cast<int>(name.size()), name.data());
    std::fflush(stdout);
#endif
    try {
        return factory();
    } catch (const std::bad_alloc &) {
#if REGML_WII
        report_wii_memory(name);
#endif
        throw Error(ErrorKind::io, "out of memory while loading " + std::string(name));
    }
}
[[gnu::noinline, gnu::cold]] int number_slow(const Value &v) {
    const auto n = value_number(v);
    if (!std::isfinite(n) || n < INT32_MIN || n > INT32_MAX)
        throw Error(ErrorKind::vm,
                    "integer value out of range: " + value_text(v) + " (expected " +
                        std::to_string(INT32_MIN) + " through " + std::to_string(INT32_MAX) + ")");
    return static_cast<int>(n);
}
int number(const Value &v) {
    if (v.is_int32())
        return v.as_int32();
    return number_slow(v);
}
[[gnu::noinline, gnu::cold]] std::uint32_t uint32_number_slow(const Value &v) {
    const auto n = value_number(v);
    if (!std::isfinite(n))
        throw Error(ErrorKind::vm,
                    "integer value out of range: " + value_text(v) + " (expected finite 32-bit integer)");
    if (n >= 0.0 && n <= static_cast<double>(UINT32_MAX))
        return static_cast<std::uint32_t>(n);
    if (n >= static_cast<double>(INT32_MIN) && n < 0.0)
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(n));
    throw Error(ErrorKind::vm,
                "integer value out of range: " + value_text(v) + " (expected " +
                    std::to_string(INT32_MIN) + " through " + std::to_string(UINT32_MAX) + ")");
}
std::uint32_t uint32_number(const Value &v) {
    if (v.is_int32())
        return static_cast<std::uint32_t>(v.as_int32());
    return uint32_number_slow(v);
}
int scope_number(const Value &v) {
    if (v.is_int32())
        return v.as_int32();
    const auto n = value_number(v);
    if (!std::isfinite(n) || n < INT32_MIN || n > INT32_MAX)
        return -4;
    return static_cast<int>(n);
}
std::filesystem::path default_save_root() {
#if REGML_WIIU
    return wiiu_save_directory();
#elif REGML_DSI
    return "sd:/reGML/saves";
#else
    return std::filesystem::current_path() / "build" / "saves";
#endif
}
std::string save_profile(const Package &package, const std::filesystem::path &package_path) {
    std::string profile;
    if (const auto &info = package.general_info(); info && info->name_pointer != 0)
        profile = package.string_pointer(info->name_pointer);
    if (profile.empty()) {
        profile = package_path.parent_path().filename().string();
        if (profile.empty())
            profile = package_path.stem().string();
    }
    std::string safe;
    safe.reserve(std::min<std::size_t>(profile.size(), 64));
    for (const unsigned char ch : profile) {
        if (safe.size() == 64)
            break;
        safe.push_back(std::isalnum(ch) || ch == '-' || ch == '_' ? static_cast<char>(ch) : '_');
    }
    return safe.empty() ? "game" : safe;
}
const std::array<std::array<std::string, 2>, 16> &argument_variable_names() {
    static const auto names = [] {
        std::array<std::array<std::string, 2>, 16> result;
        for (std::size_t i = 0; i < result.size(); ++i) {
            const auto suffix = std::to_string(i);
            result[i][0] = "argument" + suffix;
            result[i][1] = "argument[" + suffix + "]";
        }
        return result;
    }();
    return names;
}
Package load_game_package(const std::filesystem::path &path) {
    return Package::load(path);
}
struct Object {
    using EventKey = std::pair<int, int>;
    struct EventCode {
        EventKey key;
        std::vector<int> code;
    };
    struct EventOwner {
        EventKey key;
        int object = -1;
    };
    std::string_view name;
    int sprite = -1, mask = -1, parent = -1, depth = 0;
    bool visible = false, persistent = false, solid = false;
    bool has_collision_events = false, has_keyboard_events = false, has_outside_room_event = false, has_extra_draw_events = false, has_children = false;
    std::array<std::uint64_t, 4> held_key_mask{};
    std::array<std::uint64_t, 4> pressed_key_mask{};
    std::vector<EventCode> events;
    std::vector<EventOwner> event_owners;
    std::array<int, 3> step_owners{-1, -1, -1};
    std::array<int, 3> step_code{-1, -1, -1};
    int draw_owner = -1;
    int draw_code = -1;
};
constexpr int event_draw = 8;
constexpr int event_draw_normal = 0;
constexpr int event_draw_gui = 64;
constexpr int event_draw_begin = 72;
constexpr int event_draw_end = 73;
constexpr int event_draw_gui_begin = 74;
constexpr int event_draw_gui_end = 75;
constexpr int event_draw_pre = 76;
constexpr int event_draw_post = 77;
const Object::EventCode *find_event(const Object &object, Object::EventKey key) {
    const auto found = std::lower_bound(
        object.events.begin(), object.events.end(), key,
        [](const Object::EventCode &event, Object::EventKey target) { return event.key < target; });
    return found != object.events.end() && found->key == key ? &*found : nullptr;
}
int find_event_owner(const Object &object, Object::EventKey key) {
    const auto found = std::lower_bound(
        object.event_owners.begin(), object.event_owners.end(), key,
        [](const Object::EventOwner &event, Object::EventKey target) { return event.key < target; });
    return found != object.event_owners.end() && found->key == key ? found->object : -1;
}
struct Placement {
    int object = -1, id = 0, create = -1, precreate = -1;
    int layer = -1;
    double x = 0, y = 0, sx = 1, sy = 1, image_speed = 1, image_index = 0, rotation = 0;
    unsigned color = 0xffffffff;
};
struct LayerSprite {
    int id = 0, sprite = -1;
    std::string_view name;
    double x = 0, y = 0, sx = 1, sy = 1, frame = 0, speed = 1, rotation = 0;
    unsigned color = 0xffffffff;
    int speed_type = 1;
};
struct LayerBackground {
    int id = 0, sprite = -1;
    double frame = 0, speed = 1, sx = 1, sy = 1;
    unsigned color = 0xffffffff;
    bool visible = true, foreground = false, htiled = false, vtiled = false, stretch = false;
    int speed_type = 1;
};
struct RoomLayer {
    std::string name;
    int id = -1, depth = 0, type = 0, shader = -1;
    double x = 0, y = 0, origin_x = 0, origin_y = 0, hspeed = 0, vspeed = 0;
    bool visible = true;
    int tile_element_id = -1;
    int tile_set = -1, tile_width = 0, tile_height = 0;
    int tilemap_width = 0, tilemap_height = 0;
    Value begin_script = std::monostate{}, end_script = std::monostate{};
    std::vector<int> instances;
    std::vector<LayerSprite> sprites;
    std::vector<LayerBackground> backgrounds;
};
struct Background {
    int id = -1, x = 0, y = 0;
    bool foreground = false;
};
struct Tile {
    int id = -1, element_id = -1;
    int cell_x = -1, cell_y = -1;
    double x = 0, y = 0;
    int source_x = 0, source_y = 0, width = 0, height = 0, depth = 0;
    double sx = 1, sy = 1;
    unsigned color = 0xffffffff;
    int layer_id = -1;
    std::uint32_t transform = 0;
    std::uint32_t tile_data = 0;
    std::uint32_t tileset_index = 0;
    bool modern_tileset = false, sprite_tile = false, visible = true;
    mutable std::uint32_t layer_cache_version = 0;
    mutable std::uint32_t layer_global_cache_version = 0;
    mutable std::int32_t layer_cache_index = -2;
    mutable float cache_x = 0, cache_y = 0, cache_w = 0, cache_h = 0;
    mutable std::int32_t cache_ix = 0, cache_iy = 0, cache_iw = 0, cache_ih = 0;
    mutable bool cache_int_valid = false;
#if REGML_DSI
    mutable GameAssets::DsiTileCache dsi_cache{};
#endif
};
struct Room {
    std::size_t source_offset = 0;
    bool payload_loaded = false, has_layers = false;
    std::string_view name;
    int width = 640, height = 480, create = -1;
    double speed = 30;
    bool persistent = false;
    unsigned color = 0;
    std::vector<Placement> instances;
    std::vector<RoomLayer> layers;
    FlatMap<int, std::size_t> layer_indices;
    VariableStore views;
    std::vector<Background> backgrounds;
    std::vector<Tile> tiles;
    std::uint32_t layer_layout_version = 1;
};
using Matrix4 = std::array<double, 16>;
constexpr Matrix4 identity_matrix() {
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}
struct Camera {
    double x = 0, y = 0, width = 0, height = 0, angle = 0;
    double border_x = 0, border_y = 0, speed_x = -1, speed_y = -1;
    int target = -1;
    Matrix4 view_matrix = identity_matrix(), projection_matrix = identity_matrix();
};
struct PathPoint {
    double x = 0, y = 0, speed = 100, distance = 0;
};
struct Path {
    bool smooth = false, closed = false, valid = true;
    unsigned precision = 4;
    double length = 0;
    std::vector<PathPoint> control_points;
    std::vector<PathPoint> points;
};
struct MotionPlanningGrid {
    double x = 0, y = 0, cell_width = 1, cell_height = 1;
    int columns = 0, rows = 0;
    std::vector<std::uint8_t> blocked;
};
struct VertexPoint {
    double x = 0, y = 0, z = 0, u = 0, v = 0, alpha = 1;
    double nx = 0, ny = 0, nz = 0;
    unsigned color = 0xffffff;
};
struct VertexBufferData {
    std::vector<VertexPoint> vertices;
    std::vector<int> attributes;
    VertexPoint current;
    std::size_t next_attribute = 0;
    int format = 0;
    bool building = false;
};
struct DataGrid {
    int width = 0, height = 0;
    std::vector<Value> cells;
};
void rebuild_path(Path &path) {
    path.points.clear();
    path.length = 0;
    if (!path.valid || path.control_points.empty())
        return;

    std::vector<PathPoint> controls = path.control_points;
    if (path.closed && controls.size() > 1)
        controls.push_back(controls.front());

    if (path.smooth && controls.size() > 1) {
        const int subdivisions = static_cast<int>(std::clamp(path.precision, 1U, 8U) * 8U);
        path.points.reserve((controls.size() - 1) * static_cast<std::size_t>(subdivisions + 1) + 1);
        for (std::size_t segment = 0; segment + 1 < controls.size(); ++segment) {
            const auto &p1 = controls[segment];
            const auto &p2 = controls[segment + 1];
            const auto &p0 =
                segment ? controls[segment - 1] : (path.closed ? controls[controls.size() - 2] : p1);
            const auto &p3 =
                segment + 2 < controls.size() ? controls[segment + 2] : (path.closed ? controls[1] : p2);
            for (int sample = 0; sample < subdivisions; ++sample) {
                const double t = static_cast<double>(sample) / subdivisions, t2 = t * t, t3 = t2 * t;
                const double x =
                    0.5 * ((2 * p1.x) + (-p0.x + p2.x) * t + (2 * p0.x - 5 * p1.x + 4 * p2.x - p3.x) * t2 +
                           (-p0.x + 3 * p1.x - 3 * p2.x + p3.x) * t3);
                const double y =
                    0.5 * ((2 * p1.y) + (-p0.y + p2.y) * t + (2 * p0.y - 5 * p1.y + 4 * p2.y - p3.y) * t2 +
                           (-p0.y + 3 * p1.y - 3 * p2.y + p3.y) * t3);
                const double speed = p1.speed + (p2.speed - p1.speed) * t;
                path.points.push_back({x, y, speed, 0});
            }
        }
        path.points.push_back(controls.back());
    } else {
        path.points = std::move(controls);
    }

    for (std::size_t i = 0; i < path.points.size(); ++i) {
        if (i)
            path.length +=
                std::hypot(path.points[i].x - path.points[i - 1].x, path.points[i].y - path.points[i - 1].y);
        path.points[i].distance = path.length;
    }
}
struct SpatialCellMembership {
    std::uint64_t cell = 0;
    std::size_t slot = 0;
};
enum class BuiltinField : std::uint8_t {
    x = 0, y, xprevious, yprevious, hspeed, vspeed, friction, gravity, gravity_direction,
    speed, direction, path_index, visible, layer, depth, sprite_index, mask_index,
    image_index, image_speed, image_xscale, image_yscale, image_angle, image_blend, image_alpha,
    xstart, ystart, solid, persistent, object_index, id,
    alarm0, alarm1, alarm2, alarm3, alarm4, alarm5, alarm6, alarm7, alarm8, alarm9, alarm10, alarm11,
    none = 255
};

inline BuiltinField builtin_field_for_name(std::string_view name) noexcept {
    if (name.empty()) return BuiltinField::none;
    switch (name[0]) {
    case 'x':
        if (name == "x") return BuiltinField::x;
        if (name == "xprevious") return BuiltinField::xprevious;
        if (name == "xstart") return BuiltinField::xstart;
        break;
    case 'y':
        if (name == "y") return BuiltinField::y;
        if (name == "yprevious") return BuiltinField::yprevious;
        if (name == "ystart") return BuiltinField::ystart;
        break;
    case 'h':
        if (name == "hspeed") return BuiltinField::hspeed;
        break;
    case 'v':
        if (name == "vspeed") return BuiltinField::vspeed;
        if (name == "visible") return BuiltinField::visible;
        break;
    case 'f':
        if (name == "friction") return BuiltinField::friction;
        break;
    case 'g':
        if (name == "gravity") return BuiltinField::gravity;
        if (name == "gravity_direction") return BuiltinField::gravity_direction;
        break;
    case 's':
        if (name == "speed") return BuiltinField::speed;
        if (name == "sprite_index") return BuiltinField::sprite_index;
        if (name == "solid") return BuiltinField::solid;
        break;
    case 'd':
        if (name == "direction") return BuiltinField::direction;
        if (name == "depth") return BuiltinField::depth;
        break;
    case 'p':
        if (name == "path_index") return BuiltinField::path_index;
        if (name == "persistent") return BuiltinField::persistent;
        break;
    case 'l':
        if (name == "layer") return BuiltinField::layer;
        break;
    case 'm':
        if (name == "mask_index") return BuiltinField::mask_index;
        break;
    case 'i':
        if (name == "image_index") return BuiltinField::image_index;
        if (name == "image_speed") return BuiltinField::image_speed;
        if (name == "image_xscale") return BuiltinField::image_xscale;
        if (name == "image_yscale") return BuiltinField::image_yscale;
        if (name == "image_angle") return BuiltinField::image_angle;
        if (name == "image_blend") return BuiltinField::image_blend;
        if (name == "image_alpha") return BuiltinField::image_alpha;
        if (name == "id") return BuiltinField::id;
        break;
    case 'o':
        if (name == "object_index") return BuiltinField::object_index;
        break;
    case 'a':
        if (name.starts_with("alarm[") && name.ends_with("]")) {
            auto idx_str = name.substr(6, name.size() - 7);
            int idx = 0;
            const auto res = std::from_chars(idx_str.data(), idx_str.data() + idx_str.size(), idx);
            if (res.ec == std::errc() && res.ptr == idx_str.data() + idx_str.size() && idx >= 0 && idx < 12)
                return static_cast<BuiltinField>(static_cast<std::uint8_t>(BuiltinField::alarm0) + idx);
        }
        break;
    default:
        break;
    }
    return BuiltinField::none;
}

template <std::size_t Capacity>
struct SymbolVarCache {
    struct Entry {
        std::uint32_t symbol = Instruction::no_symbol;
        std::uint32_t engine_size = 0;
        Value *value = nullptr;
    };
    static_assert((Capacity & (Capacity - 1)) == 0);
    std::array<Entry, Capacity> entries{};
    void clear() noexcept { entries.fill(Entry{}); }
    [[nodiscard]] static std::size_t home(std::uint32_t symbol) noexcept {
        return ((symbol * 2654435761U) >> 16) & (Capacity - 1);
    }
    [[nodiscard]] Value *find(std::uint32_t symbol, std::uint32_t engine_size,
                              bool check_engine) const noexcept {
        const auto &entry = entries[home(symbol)];
        if (entry.value != nullptr && entry.symbol == symbol &&
            (!check_engine || entry.engine_size == engine_size))
            return entry.value;
        return nullptr;
    }
    void insert(std::uint32_t symbol, std::uint32_t engine_size, Value *value) noexcept {
        auto &entry = entries[home(symbol)];
        entry.symbol = symbol;
        entry.engine_size = engine_size;
        entry.value = value;
    }
};
struct Instance {
    int id = 0, object = 0;
    std::size_t references = 0;
    std::size_t spatial_order = 0;
    std::uint32_t spatial_query_generation = 0;
    bool alive : 1 = true, outside_room : 1 = false, deactivated : 1 = false, manual_depth : 1 = false;
    bool destroying : 1 = false, spatial_large : 1 = false, frame_visible : 1 = false, spatial_has_range : 1 = false;
    int spatial_sprite = -1;
    std::int32_t spatial_l = 0, spatial_r = 0, spatial_t = 0, spatial_b = 0;
    std::uint16_t active_alarm_mask = 0;
    struct BBoxCache {
        double left = 0, right = 0, top = 0, bottom = 0;
        double x = 0, y = 0, xscale = 1, yscale = 1, angle = 0;
        int sprite_id = -1;
        bool valid_box = false;
        bool populated = false;
    };
    mutable BBoxCache bbox_cache;
#if REGML_DSI
    mutable GameAssets::DsiSpriteCache dsi_sp_cache{};
#endif
    Value v_x{std::int32_t{0}}, v_y{std::int32_t{0}}, v_xprevious{std::int32_t{0}}, v_yprevious{std::int32_t{0}};
    Value v_hspeed{std::int32_t{0}}, v_vspeed{std::int32_t{0}}, v_friction{std::int32_t{0}}, v_gravity{std::int32_t{0}}, v_gravity_direction{std::int32_t{270}};
    Value v_speed{std::int32_t{0}}, v_direction{std::int32_t{0}}, v_path_index{std::int32_t{-1}};
    Value v_visible{std::int32_t{1}}, v_layer{std::int32_t{-1}}, v_depth{std::int32_t{0}};
    Value v_sprite_index{std::int32_t{-1}}, v_mask_index{std::int32_t{-1}};
    Value v_image_index{std::int32_t{0}}, v_image_speed{std::int32_t{1}}, v_image_xscale{std::int32_t{1}}, v_image_yscale{std::int32_t{1}};
    Value v_image_angle{std::int32_t{0}}, v_image_blend{std::int32_t{16777215}}, v_image_alpha{std::int32_t{1}};
    Value v_xstart{std::int32_t{0}}, v_ystart{std::int32_t{0}}, v_solid{std::int32_t{0}}, v_persistent{std::int32_t{0}};
    Value v_object_index{std::int32_t{0}}, v_id{std::int32_t{0}};
    std::array<Value, 12> v_alarm{
        Value{std::int32_t{-1}}, Value{std::int32_t{-1}}, Value{std::int32_t{-1}}, Value{std::int32_t{-1}},
        Value{std::int32_t{-1}}, Value{std::int32_t{-1}}, Value{std::int32_t{-1}}, Value{std::int32_t{-1}},
        Value{std::int32_t{-1}}, Value{std::int32_t{-1}}, Value{std::int32_t{-1}}, Value{std::int32_t{-1}}};
    VariableStore vars;
    SymbolVarCache<4> symbol_cache;
    std::vector<SpatialCellMembership> spatial_cells;

    Value *builtin_by_id(BuiltinField f) noexcept {
        switch (f) {
        case BuiltinField::x: return &v_x;
        case BuiltinField::y: return &v_y;
        case BuiltinField::xprevious: return &v_xprevious;
        case BuiltinField::yprevious: return &v_yprevious;
        case BuiltinField::hspeed: return &v_hspeed;
        case BuiltinField::vspeed: return &v_vspeed;
        case BuiltinField::friction: return &v_friction;
        case BuiltinField::gravity: return &v_gravity;
        case BuiltinField::gravity_direction: return &v_gravity_direction;
        case BuiltinField::speed: return &v_speed;
        case BuiltinField::direction: return &v_direction;
        case BuiltinField::path_index: return &v_path_index;
        case BuiltinField::visible: return &v_visible;
        case BuiltinField::layer: return &v_layer;
        case BuiltinField::depth: return &v_depth;
        case BuiltinField::sprite_index: return &v_sprite_index;
        case BuiltinField::mask_index: return &v_mask_index;
        case BuiltinField::image_index: return &v_image_index;
        case BuiltinField::image_speed: return &v_image_speed;
        case BuiltinField::image_xscale: return &v_image_xscale;
        case BuiltinField::image_yscale: return &v_image_yscale;
        case BuiltinField::image_angle: return &v_image_angle;
        case BuiltinField::image_blend: return &v_image_blend;
        case BuiltinField::image_alpha: return &v_image_alpha;
        case BuiltinField::xstart: return &v_xstart;
        case BuiltinField::ystart: return &v_ystart;
        case BuiltinField::solid: return &v_solid;
        case BuiltinField::persistent: return &v_persistent;
        case BuiltinField::object_index: return &v_object_index;
        case BuiltinField::id: return &v_id;
        case BuiltinField::alarm0: active_alarm_mask |= 1u << 0; return &v_alarm[0];
        case BuiltinField::alarm1: active_alarm_mask |= 1u << 1; return &v_alarm[1];
        case BuiltinField::alarm2: active_alarm_mask |= 1u << 2; return &v_alarm[2];
        case BuiltinField::alarm3: active_alarm_mask |= 1u << 3; return &v_alarm[3];
        case BuiltinField::alarm4: active_alarm_mask |= 1u << 4; return &v_alarm[4];
        case BuiltinField::alarm5: active_alarm_mask |= 1u << 5; return &v_alarm[5];
        case BuiltinField::alarm6: active_alarm_mask |= 1u << 6; return &v_alarm[6];
        case BuiltinField::alarm7: active_alarm_mask |= 1u << 7; return &v_alarm[7];
        case BuiltinField::alarm8: active_alarm_mask |= 1u << 8; return &v_alarm[8];
        case BuiltinField::alarm9: active_alarm_mask |= 1u << 9; return &v_alarm[9];
        case BuiltinField::alarm10: active_alarm_mask |= 1u << 10; return &v_alarm[10];
        case BuiltinField::alarm11: active_alarm_mask |= 1u << 11; return &v_alarm[11];
        default: return nullptr;
        }
    }
    Value *builtin_slot(std::string_view name) noexcept {
        return builtin_by_id(builtin_field_for_name(name));
    }
    Value &var_at(std::string_view name) {
        if (auto *p = builtin_slot(name)) return *p;
        return vars.at(name);
    }
    const Value &var_at(std::string_view name) const {
        if (auto *p = const_cast<Instance *>(this)->builtin_slot(name)) return *p;
        return vars.at(name);
    }
    Value *var_find(std::string_view name) noexcept {
        if (auto *p = builtin_slot(name)) return p;
        const auto it = vars.find(name);
        return it == vars.end() ? nullptr : &it->second;
    }
    const Value *var_find(std::string_view name) const noexcept {
        if (auto *p = const_cast<Instance *>(this)->builtin_slot(name)) return p;
        const auto it = vars.find(name);
        return it == vars.end() ? nullptr : &it->second;
    }
    Value &var_ref(std::string_view name) {
        if (auto *p = builtin_slot(name)) return *p;
        return vars[name];
    }
    void copy_builtins_from(const Instance &other) noexcept {
        v_x = other.v_x; v_y = other.v_y; v_xprevious = other.v_xprevious; v_yprevious = other.v_yprevious;
        v_hspeed = other.v_hspeed; v_vspeed = other.v_vspeed; v_friction = other.v_friction;
        v_gravity = other.v_gravity; v_gravity_direction = other.v_gravity_direction;
        v_speed = other.v_speed; v_direction = other.v_direction; v_path_index = other.v_path_index;
        v_visible = other.v_visible; v_layer = other.v_layer; v_depth = other.v_depth;
        v_sprite_index = other.v_sprite_index; v_mask_index = other.v_mask_index;
        v_image_index = other.v_image_index; v_image_speed = other.v_image_speed;
        v_image_xscale = other.v_image_xscale; v_image_yscale = other.v_image_yscale;
        v_image_angle = other.v_image_angle; v_image_blend = other.v_image_blend; v_image_alpha = other.v_image_alpha;
        v_xstart = other.v_xstart; v_ystart = other.v_ystart; v_solid = other.v_solid;
        v_persistent = other.v_persistent; v_object_index = other.v_object_index; v_id = other.v_id;
        v_alarm = other.v_alarm;
        active_alarm_mask = other.active_alarm_mask;
    }
    const Value &cached_or(const Value *cached, std::string_view key) const {
        return cached ? *cached : var_at(key);
    }
};
using InstancePtr = regml::IntrusivePtr<Instance>;
struct GameBuffer {
    std::vector<std::uint8_t> bytes;
    std::size_t position = 0;
    int type = 0;
};
struct ParticleTypeState {
    int sprite = -1, life_min = 60, life_max = 60, death_type = -1, death_count = 0;
    double direction_min = 0, direction_max = 360, speed_min = 0, speed_max = 0;
    double size_min = 1, size_max = 1, scale_x = 1, scale_y = 1, gravity = 0, gravity_direction = 270;
    std::array<double, 3> alpha{1, 1, 1};
    bool animated = false, stretch = false, random_start = false, additive = false;
};
struct ParticleState {
    int type = -1, life = 1, age = 0;
    double x = 0, y = 0, direction = 0, speed = 0, size = 1, image_index = 0;
};
struct ParticleSystemState {
    int depth = 0;
    bool automatic_draw = true, automatic_update = true;
    std::vector<ParticleState> particles;
};
struct ParticleEmitterState {
    int system = -1, shape = 0, distribution = 0, stream_type = -1, stream_count = 0;
    double x_min = 0, x_max = 0, y_min = 0, y_max = 0;
    bool relative = false;
};
struct AudioEmitterState {
    double x = 0, y = 0, z = 0, vx = 0, vy = 0, vz = 0, gain = 1, pitch = 1;
    double falloff_ref = 100, falloff_max = 100, falloff_factor = 1;
    std::unordered_map<int, std::array<double, 2>> voices;
};
#if REGML_WITH_SDL2 && !REGML_WEB
struct AudioRecorderInput {
    SDL_AudioDeviceID device = 0;
    SDL_AudioSpec format{};
    std::vector<Uint8> pending;
    std::uint64_t resample_phase = 0;
};
#endif
struct AnimationCurvePoint {
    double x = 0, value = 0, bezier_x0 = 0, bezier_y0 = 0, bezier_x1 = 0, bezier_y1 = 0;
};
struct AnimationCurveChannel {
    std::string_view name;
    int type = 0;
    std::uint32_t iterations = 0;
    std::vector<AnimationCurvePoint> points;
};
struct AnimationCurve {
    std::string_view name;
    std::vector<AnimationCurveChannel> channels;
};
struct GifFrame {
    std::vector<std::uint8_t> indices;
    std::uint16_t delay = 6;
};
struct GifCapture {
    int width = 0, height = 0;
    std::uint32_t clear_rgb = 0;
    std::size_t bytes = 0;
    std::vector<GifFrame> frames;
};
#if REGML_LOW_MEMORY
constexpr std::size_t gif_capture_limit = 4 * 1024 * 1024;
#else
constexpr std::size_t gif_capture_limit = 32 * 1024 * 1024;
#endif
std::uint8_t gif_palette_index(std::uint32_t rgb) {
    return static_cast<std::uint8_t>((((rgb >> 16) & 255) >> 5) << 5 | (((rgb >> 8) & 255) >> 5) << 2 |
                                     ((rgb & 255) >> 6));
}
std::vector<std::uint8_t> gif_lzw(std::span<const std::uint8_t> indices) {
    std::vector<std::uint8_t> output;
    if (indices.empty())
        return output;
    output.reserve(indices.size());
    std::uint32_t bit_buffer = 0;
    unsigned bit_count = 0;
    auto write_code = [&](std::uint16_t code) {
        bit_buffer |= static_cast<std::uint32_t>(code) << bit_count;
        bit_count += 9;
        while (bit_count >= 8) {
            output.push_back(static_cast<std::uint8_t>(bit_buffer));
            bit_buffer >>= 8;
            bit_count -= 8;
        }
    };
    constexpr std::uint16_t clear_code = 256, end_code = 257;
    FlatMap<std::uint32_t, std::uint16_t> dictionary;
    dictionary.reserve(260);
    std::uint16_t next_code = 258;
    write_code(clear_code);
    std::uint16_t prefix = indices.front();
    for (std::size_t i = 1; i < indices.size(); ++i) {
        const auto suffix = indices[i];
        const auto key = (static_cast<std::uint32_t>(prefix) << 8) | suffix;
        if (const auto found = dictionary.find(key); found != dictionary.end()) {
            prefix = found->second;
            continue;
        }
        write_code(prefix);
        if (next_code < 512) {
            dictionary.emplace(key, next_code++);
        } else {
            write_code(clear_code);
            dictionary.clear();
            next_code = 258;
        }
        prefix = suffix;
    }
    write_code(prefix);
    write_code(end_code);
    if (bit_count)
        output.push_back(static_cast<std::uint8_t>(bit_buffer));
    return output;
}
bool write_gif(const GifCapture &capture, const std::filesystem::path &path) {
    if (capture.width <= 0 || capture.height <= 0 || capture.frames.empty())
        return false;
    std::ofstream output(path, std::ios::binary);
    if (!output)
        return false;
    auto byte = [&](std::uint8_t value) { output.put(static_cast<char>(value)); };
    auto word = [&](std::uint16_t value) {
        byte(static_cast<std::uint8_t>(value));
        byte(static_cast<std::uint8_t>(value >> 8));
    };
    output.write("GIF89a", 6);
    word(static_cast<std::uint16_t>(capture.width));
    word(static_cast<std::uint16_t>(capture.height));
    byte(0xf7);
    byte(gif_palette_index(capture.clear_rgb));
    byte(0);
    for (unsigned index = 0; index < 256; ++index) {
        const auto red = ((index >> 5) & 7) * 255 / 7;
        const auto green = ((index >> 2) & 7) * 255 / 7;
        const auto blue = (index & 3) * 255 / 3;
        byte(static_cast<std::uint8_t>(red));
        byte(static_cast<std::uint8_t>(green));
        byte(static_cast<std::uint8_t>(blue));
    }
    byte(0x21);
    byte(0xff);
    byte(11);
    output.write("NETSCAPE2.0", 11);
    byte(3);
    byte(1);
    word(0);
    byte(0);
    for (const auto &frame : capture.frames) {
        if (frame.indices.size() != static_cast<std::size_t>(capture.width) * capture.height)
            return false;
        byte(0x21);
        byte(0xf9);
        byte(4);
        byte(4);
        word(frame.delay);
        byte(0);
        byte(0);
        byte(0x2c);
        word(0);
        word(0);
        word(static_cast<std::uint16_t>(capture.width));
        word(static_cast<std::uint16_t>(capture.height));
        byte(0);
        byte(8);
        const auto compressed = gif_lzw(frame.indices);
        for (std::size_t offset = 0; offset < compressed.size();) {
            const auto count = std::min<std::size_t>(255, compressed.size() - offset);
            byte(static_cast<std::uint8_t>(count));
            output.write(reinterpret_cast<const char *>(compressed.data() + offset),
                         static_cast<std::streamsize>(count));
            offset += count;
        }
        byte(0);
    }
    byte(0x3b);
    output.flush();
    return output.good();
}
ArrayPtr matrix_value(const Matrix4 &matrix) {
    ArrayPtr result(new ArrayValue);
    result->row_lengths[0] = 16;
    result->row0_length = 16;
    for (std::size_t i = 0; i < matrix.size(); ++i)
        result->elements[static_cast<std::int32_t>(i)] = matrix[i];
    return result;
}
Matrix4 matrix_from_value(const Value &value) {
    const auto array = value_get_if<ArrayPtr>(&value);
    if (!array || !*array)
        throw Error(ErrorKind::vm, "matrix argument must be a 16-element array");
    Matrix4 result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto *element = (*array)->elements.find(static_cast<std::int32_t>(i));
        if (!element)
            throw Error(ErrorKind::vm, "matrix argument must contain 16 values");
        result[i] = value_number(*element);
    }
    return result;
}
Matrix4 multiply_matrix(const Matrix4 &first, const Matrix4 &second) {
    Matrix4 result{};
    for (std::size_t column = 0; column < 4; ++column)
        for (std::size_t row = 0; row < 4; ++row)
            for (std::size_t inner = 0; inner < 4; ++inner)
                result[column * 4 + row] += second[inner * 4 + row] * first[column * 4 + inner];
    return result;
}
#if REGML_DSI
struct DsiVariableCacheEntry {
    VariableStore *store = nullptr;
    Value *value = nullptr;
    std::uint32_t symbol = Instruction::no_symbol;
    std::uint32_t generation = 0;
    std::uint32_t engine_size = 0;
    std::uint32_t store_generation = 0;
};
struct DsiFlatCacheEntry {
    Value *value = nullptr;
    std::uint32_t symbol = Instruction::no_symbol;
    std::int32_t index = 0;
    std::uint32_t engine_size = 0;
};
static_assert(sizeof(DsiVariableCacheEntry) == 24);
static_assert(sizeof(DsiFlatCacheEntry) == 16);
static_assert(sizeof(Value) == 8);

static constexpr std::size_t kDsiMaxLocalSlots = 128;
static constexpr std::size_t kDsiLocalSlotWords = (kDsiMaxLocalSlots + 63) / 64;
static constexpr std::size_t kDsiVarCacheSize = 256;
static constexpr std::size_t kDsiFlatCacheSize = 32;
static constexpr std::size_t kDsiBranchCacheSize = 32;

// Zero-wait-state DTCM backing storage for depth-0 (vm_scratch[0]).
// Added .dtcm.bss bytes: 1024 (local_slots) + 16 (present) + 3072 (var_cache) + 512 (flat_cache) = 4624 B.
// Raw byte arrays avoid non-zero static initializers/constructors and stay strictly in .dtcm.bss.
[[gnu::section(".dtcm.bss")]] alignas(Value) unsigned char dsi_dtcm_local_slots_storage[kDsiMaxLocalSlots * sizeof(Value)];
[[gnu::section(".dtcm.bss")]] alignas(8) std::uint64_t dsi_dtcm_local_slot_present[kDsiLocalSlotWords];
[[gnu::section(".dtcm.bss")]] alignas(DsiVariableCacheEntry) unsigned char dsi_dtcm_variable_cache_storage[kDsiVarCacheSize * sizeof(DsiVariableCacheEntry)];
[[gnu::section(".dtcm.bss")]] alignas(DsiFlatCacheEntry) unsigned char dsi_dtcm_flat_cache_storage[kDsiFlatCacheSize * sizeof(DsiFlatCacheEntry)];
#endif
} // namespace
struct GameSession::Impl {
#if REGML_DSI
    struct ProfileClock {
        using rep = std::int64_t;
        using period = std::ratio<1024, BUS_CLOCK>;
        using duration = std::chrono::duration<rep, period>;
        using time_point = std::chrono::time_point<ProfileClock>;
        static time_point now() noexcept {
            return time_point(duration(static_cast<rep>(dsi_timer_ticks())));
        }
    };
#else
    using ProfileClock = std::chrono::steady_clock;
#endif
    Package package;
    std::optional<GmrtProject> gmrt_project;
    LinkedPackage linked;
    GameAssets assets;
    GameAudio audio;
    struct ShaderResource {
        std::string_view name;
        std::array<std::string_view, 6> sources{};
    };
    struct ShaderUniform {
        int shader = -1;
        std::string name;
        bool sampler = false;
        std::vector<double> values;
    };
    std::vector<ShaderResource> shaders;
    std::vector<AnimationCurve> animation_curves;
    FlatMap<std::string, int> shader_uniform_ids;
    FlatMap<int, ShaderUniform> shader_uniforms;
    int next_shader_uniform = 1;
    std::map<std::pair<int, int>, int> sprite_texture_ids;
    FlatMap<int, std::pair<int, int>> sprite_textures;
    FlatMap<int, int> surface_texture_ids;
    FlatMap<int, int> texture_surfaces;
    std::unordered_set<std::string> loaded_texture_groups;
    std::unordered_map<int, int> shader_texture_stages;
    int next_sprite_texture = 1;
    int active_shader = -1;
    int shoujo_shader = -1, shoujo_time_uniform = -1, shoujo_width_uniform = -1;
    std::array<int, 3> shoujo_sampler_uniforms{-1, -1, -1};
    std::array<bool, 3> shoujo_texture_failed{};
    std::atomic<float> audio_master_gain{1.0f};
    Canvas canvas{640, 480, true};
    std::vector<Path> paths;
    int next_mp_grid_id = 0;
    std::unordered_map<int, MotionPlanningGrid> mp_grids;
    std::vector<Object> objects;
    struct GmrtCodeRef {
        std::size_t module = 0;
        std::size_t function = 0;
    };
    std::vector<GmrtModule> gmrt_modules;
    std::vector<GmrtCodeRef> gmrt_code_refs;
    FlatMap<std::string, GmrtCodeRef> gmrt_functions;
    FlatMap<std::string, StructPtr> gmrt_function_properties;
    FlatMap<const StructValue *, InstancePtr> gmrt_instance_values;
    StructPtr gmrt_global_value;
    struct CollisionRoute {
        int source = -1, target = -1;
    };
    FlatMap<std::uint64_t, CollisionRoute> collision_routes;
    std::vector<CollisionRoute> tick_collision_routes;
    std::vector<std::uint32_t> tick_collision_route_stamps;
    std::uint32_t tick_collision_route_generation = 0;
    struct CollisionGridEntry {
        std::uint64_t cell = 0;
        std::size_t instance_index = 0;
    };
    std::vector<CollisionGridEntry> collision_grid_entries;
    std::vector<std::size_t> collision_grid_large_instances, collision_query_indices;
    std::vector<std::uint32_t> collision_candidate_stamps;
    std::size_t collision_target_instance_count = 0;
    std::uint32_t collision_candidate_generation = 0;
    bool collision_grid_dirty = true;
    bool collision_pass_active = false;
    std::uint64_t collision_geometry_generation = 0;
    std::uint64_t world_geometry_generation = 0;
    std::uint64_t last_cg_world_gen = ~std::uint64_t{0};
    std::size_t last_cg_cnt = ~std::size_t{0};
    int last_cg_room = -9999;
    const void *last_cg_first = nullptr;
    std::vector<Room> rooms;
    std::unordered_map<int, Camera> cameras;
    std::array<Matrix4, 3> transform_matrices{identity_matrix(), identity_matrix(), identity_matrix()};
    int next_camera_id = 8, active_camera_id = 0;
    std::vector<int> order, scripts, global_initializers;
    FlatMap<std::string_view, int, VariableStoreHash, std::equal_to<>> code_ids;
    FlatMap<std::string, int, VariableStoreHash, std::equal_to<>> script_names;
    std::vector<InstancePtr> instances;
    std::vector<std::vector<std::size_t>> object_instance_indices;
    FlatMap<int, std::size_t> instance_id_indices;
    int min_instance_id = std::numeric_limits<int>::max();
    int max_instance_id = std::numeric_limits<int>::min();
    FlatMap<const VariableStore *, Instance *> instance_store_owners;
    std::vector<std::uint32_t> object_ancestry_stamps;
    std::uint32_t object_ancestry_generation = 0;
    bool object_instance_index_dirty = true;
    FlatMap<std::uint64_t, std::vector<Instance *>> spatial_grid;
    std::vector<Instance *> spatial_large_instances, spatial_query_candidates;
    std::uint32_t spatial_query_generation = 0;
    bool spatial_grid_built = false;
    std::vector<InstancePtr> tick_instances;
    std::vector<InstancePtr> frame_instances;
    std::vector<InstancePtr> collision_instances;
    std::vector<InstancePtr> target_fallback;
    std::vector<InstancePtr> placed_instances;
    struct DrawEntry {
        double depth;
        std::size_t order;
        const Instance *instance;
        bool manual_depth = false;
    };
    struct LayerVisualEntry {
        double depth = 0;
        std::size_t layer_index = 0, element_index = 0, order = 0;
        int layer_id = -1, element_id = -1;
        bool background = false;
    };
    struct ParticleVisualEntry {
        double depth = 0;
        int system = -1;
        std::size_t order = 0;
    };
    std::vector<DrawEntry> draw_entries;
    std::vector<LayerVisualEntry> layer_visuals;
    std::vector<ParticleVisualEntry> particle_visuals;
    std::vector<std::array<int, 3>> active_particle_streams;
    std::vector<int> automatic_particle_systems;
    std::vector<int> due_callbacks;
    std::vector<std::pair<LayerVisualEntry, double>> layer_visual_times;
    FlatMap<int, double> draw_object_times;
    struct SavedRoom {
        std::vector<InstancePtr> instances;
        VariableStore engine;
    };
    std::unordered_map<int, SavedRoom> saved_rooms;
    VariableStore globals, engine;
    std::vector<Value *> global_var_ptrs_;
    std::uint32_t global_var_ptrs_gen_ = 0xFFFFFFFFU;
    std::vector<Value *> engine_var_ptrs_;
    std::uint32_t engine_var_ptrs_gen_ = 0xFFFFFFFFU;
    FlatMap<int, StructPtr> static_structs;
    std::unordered_set<int> static_initialized;
    StructPtr ensure_static_struct(int code_id) {
        auto &entry = static_structs[code_id];
        if (!entry)
            entry = make_struct();
        return entry;
    }
    static const Value *find_struct_variable(const StructValue *structure, std::string_view name) {
        for (const StructValue *current = structure; current; current = current->static_parent.get()) {
            if (const auto found = current->variables.find(name); found != current->variables.end())
                return &found->second;
        }
        return nullptr;
    }
    KeyboardState held{}, pressed{}, previous_held{}, released{}, physical_held{}, cleared_until_release{};
    GamepadState gamepad{};
    double gamepad_axis_deadzone = 0.2;
    std::array<bool, 16> gamepad_previous{}, gamepad_released{};
    // ds maps can have any game data as keys, so they need their own storage
    // instead of sharing the bytecode name pool
    struct DynamicValue {
        Value stored = std::monostate{};

        DynamicValue() = default;
        explicit DynamicValue(const Value &value) : stored(value) {}

        Value to_value() const { return stored; }
    };
    struct DynamicMapKeyView {
        bool string_key;
        std::string_view value;
    };
    struct DynamicMapHash {
        using is_transparent = void;

        static constexpr std::size_t offset_basis() noexcept {
            if constexpr (sizeof(std::size_t) == 8)
                return static_cast<std::size_t>(14695981039346656037ULL);
            else
                return static_cast<std::size_t>(2166136261U);
        }

        static constexpr std::size_t prime() noexcept {
            if constexpr (sizeof(std::size_t) == 8)
                return static_cast<std::size_t>(1099511628211ULL);
            else
                return static_cast<std::size_t>(16777619U);
        }

        static std::size_t append(std::size_t hash, std::string_view value) noexcept {
            for (const auto ch : value) {
                hash ^= static_cast<unsigned char>(ch);
                hash *= prime();
            }
            return hash;
        }

        std::size_t operator()(std::string_view value) const noexcept {
            return append(offset_basis(), value);
        }

        std::size_t operator()(DynamicMapKeyView key) const noexcept {
            auto hash = append(offset_basis(), key.string_key ? "s:" : "n:");
            return append(hash, key.value);
        }
    };
    struct DynamicMapEqual {
        using is_transparent = void;

        bool operator()(std::string_view left, std::string_view right) const noexcept {
            return left == right;
        }

        bool operator()(std::string_view stored, DynamicMapKeyView query) const noexcept {
            return stored.size() == query.value.size() + 2 && stored[0] == (query.string_key ? 's' : 'n') &&
                   stored[1] == ':' && stored.substr(2) == query.value;
        }

        bool operator()(DynamicMapKeyView query, std::string_view stored) const noexcept {
            return (*this)(stored, query);
        }
    };
    struct DynamicMap {
        struct Entry {
            bool alive = false;
            bool string_key = false;
            std::variant<PackageString, std::shared_ptr<std::string>> key;
            DynamicValue second;

            [[nodiscard]] std::string_view key_view() const noexcept {
                if (const auto pkg = value_get_if<PackageString>(&key))
                    return pkg->value;
                const auto str = value_get_if<std::shared_ptr<std::string>>(&key);
                return (str && *str) ? std::string_view(**str) : std::string_view{};
            }
            [[nodiscard]] std::string prefixed_key() const {
                const auto kv = key_view();
                std::string out;
                out.reserve(kv.size() + 2);
                out.append(string_key ? "s:" : "n:");
                out.append(kv);
                return out;
            }
        };
        std::deque<Entry> entries;
        std::vector<std::int32_t> buckets;
        std::size_t live_count = 0;

        [[nodiscard]] std::size_t size() const noexcept { return live_count; }
        void clear() noexcept {
            entries.clear();
            buckets.clear();
            live_count = 0;
        }
        void rehash(std::size_t new_bucket_count) {
            if (live_count < entries.size()) {
                std::deque<Entry> compacted;
                for (auto &e : entries)
                    if (e.alive)
                        compacted.push_back(std::move(e));
                entries = std::move(compacted);
            }
            buckets.assign(new_bucket_count, -1);
            const std::size_t mask = new_bucket_count - 1;
            for (std::size_t idx = 0; idx < entries.size(); ++idx) {
                const std::size_t h = DynamicMapHash{}(DynamicMapKeyView{entries[idx].string_key, entries[idx].key_view()});
                std::size_t slot = h & mask;
                while (buckets[slot] >= 0)
                    slot = (slot + 1) & mask;
                buckets[slot] = static_cast<std::int32_t>(idx);
            }
        }
        [[nodiscard]] const Entry *find_entry(DynamicMapKeyView key) const noexcept {
            if (buckets.empty())
                return nullptr;
            const std::size_t mask = buckets.size() - 1;
            std::size_t slot = DynamicMapHash{}(key) & mask;
            for (;;) {
                const std::int32_t idx = buckets[slot];
                if (idx == -1)
                    return nullptr;
                if (idx >= 0) {
                    const auto &e = entries[static_cast<std::size_t>(idx)];
                    if (e.alive && e.string_key == key.string_key && e.key_view() == key.value)
                        return &e;
                }
                slot = (slot + 1) & mask;
            }
        }
        [[nodiscard]] Entry *find_entry(DynamicMapKeyView key) noexcept {
            return const_cast<Entry *>(static_cast<const DynamicMap *>(this)->find_entry(key));
        }
        bool set(DynamicMapKeyView key, const Value &value, bool only_if_absent, const Value *raw_key = nullptr) {
            if (auto *found = find_entry(key)) {
                if (!only_if_absent)
                    found->second = DynamicValue(value);
                return false;
            }
            if (buckets.empty() || (entries.size() + 1) * 4 >= buckets.size() * 3) {
                std::size_t next_cap = buckets.empty() ? 16 : buckets.size();
                if ((live_count + 1) * 4 >= next_cap * 3)
                    next_cap *= 2;
                rehash(next_cap);
            }
            Entry entry;
            entry.alive = true;
            entry.string_key = key.string_key;
            if (raw_key && value_holds<PackageString>(*raw_key))
                entry.key = value_get<PackageString>(*raw_key);
            else
                entry.key = std::make_shared<std::string>(key.value);
            entry.second = DynamicValue(value);
            const std::size_t new_idx = entries.size();
            entries.push_back(std::move(entry));
            const std::size_t mask = buckets.size() - 1;
            std::size_t slot = DynamicMapHash{}(key) & mask;
            while (buckets[slot] >= 0)
                slot = (slot + 1) & mask;
            buckets[slot] = static_cast<std::int32_t>(new_idx);
            ++live_count;
            return true;
        }
        std::size_t erase(DynamicMapKeyView key) noexcept {
            if (buckets.empty())
                return 0;
            const std::size_t mask = buckets.size() - 1;
            std::size_t slot = DynamicMapHash{}(key) & mask;
            for (;;) {
                const std::int32_t idx = buckets[slot];
                if (idx == -1)
                    return 0;
                if (idx >= 0) {
                    auto &e = entries[static_cast<std::size_t>(idx)];
                    if (e.alive && e.string_key == key.string_key && e.key_view() == key.value) {
                        e.alive = false;
                        e.key = PackageString{};
                        e.second = DynamicValue{};
                        buckets[slot] = -2;
                        --live_count;
                        return 1;
                    }
                }
                slot = (slot + 1) & mask;
            }
        }
    };
    std::unordered_map<int, DynamicMap> maps;
    std::unordered_map<int, std::vector<Value>> lists;
    std::unordered_map<int, std::vector<Value>> ds_queues, ds_stacks;
    std::unordered_map<int, DataGrid> ds_grids;
    struct PriorityItem {
        Value value;
        double priority = 0;
    };
    std::unordered_map<int, std::vector<PriorityItem>> priorities;
    std::unordered_map<int, GameBuffer> buffers;
    std::unordered_map<int, ParticleTypeState> particle_types;
    std::unordered_map<int, ParticleSystemState> particle_systems;
    std::unordered_map<int, ParticleEmitterState> particle_emitters;
    std::unordered_map<int, AudioEmitterState> audio_emitters;
#if REGML_WITH_SDL2 && !REGML_WEB
    std::unordered_map<int, AudioRecorderInput> audio_recorders;
    int next_audio_recording_channel = 1;
#endif
    std::array<double, 3> audio_listener_position{};
    std::array<double, 6> audio_listener_orientation{0, 0, 1, 0, -1, 0};
    int audio_falloff_model = 0;
    struct DelayedCall {
        int id = -1;
        std::size_t due_frame = 0, period_frames = 0;
        Value callback = std::monostate{};
        InstancePtr self, other;
        StructPtr struct_self;
        bool loop = false;
    };
    std::vector<DelayedCall> delayed_calls;
    std::unordered_map<int, Canvas> surfaces;
    int next_surface = 1, surface_target = 0;
    int app_surface_id = 0;
#if REGML_DSI
    int cached_surface_id = -1;
    int cached_surface_w = -1;
    int cached_surface_h = -1;
    inline void invalidate_surface_cache() noexcept { cached_surface_id = -1; }
#else
    inline void invalidate_surface_cache() noexcept {}
#endif
    bool application_surface_draw_enabled = true;
    std::vector<int> surface_target_stack;
    std::vector<std::array<double, 6>> surface_view_stack;
    VideoPlayer video_player;
    int video_surface = -1;
    bool video_start_event_sent = false;
    bool video_end_event_sent = false;
    bool surface_depth_disabled = false;
    std::unordered_map<int, GifCapture> gif_captures;
    int next_gif_id = 1;
    std::unordered_set<int> hidden_tile_layers;
    struct DrawLayerInfo {
        float x = 0, y = 0;
        std::int32_t ix = 0, iy = 0;
        bool visible = true;
        bool int_valid = false;
    };
    std::vector<DrawLayerInfo> draw_layers_cache;
    FlatMap<int, std::pair<double, double>> tile_layer_offsets;
    std::uint32_t tile_layer_global_version = 1;
    int next_layer_element_id = 1'000'000, next_dynamic_layer_id = 1'000'000;
    bool vertex_format_building = false, force_draw_depth = false;
    bool gpu_texture_repeat = false;
    bool gui_draw_active = false;
    bool primitive_building = false;
    int primitive_kind = 0;
    std::optional<std::pair<int, int>> primitive_texture;
    std::vector<VertexPoint> primitive_vertices;
    int next_vertex_format = 1, next_vertex_buffer = 1, active_vertex_buffer = -1, forced_depth = 0;
    std::vector<int> vertex_format_attributes;
    std::unordered_map<int, std::vector<int>> vertex_formats;
    std::unordered_map<int, VertexBufferData> vertex_buffers;
    int next_ds = 0;
    int next_buffer = 1, next_async_request = 1, next_delayed_call = 1;
    int next_particle_type = 1, next_particle_system = 1, next_particle_emitter = 1, next_audio_emitter = 1;
#if REGML_DSI
    struct DsiStdFile { int id = -1; std::FILE *fp = nullptr; };
    DsiStdFile dsi_std_files[8]{};
    [[gnu::section(".twl"), gnu::optimize("Os")]]
    std::FILE *find_std_file(int id) noexcept {
        for (auto &sf : dsi_std_files)
            if (sf.id == id)
                return sf.fp;
        return nullptr;
    }
    struct DsiRawTextFile {
        int id = -1;
        std::string name, buf;
        std::size_t pos = 0;
        bool write = false;
    };
    DsiRawTextFile dsi_raw_files[4]{};
    [[gnu::section(".twl"), gnu::optimize("Os")]]
    DsiRawTextFile *find_raw_file(int id) noexcept {
        for (auto &rf : dsi_raw_files)
            if (rf.id == id)
                return &rf;
        return nullptr;
    }
#else
    std::unordered_map<int, std::unique_ptr<std::fstream>> files;
#endif
    int next_file = 0;
    std::filesystem::path save_dir;
    IniFile ini;
    unsigned draw_color = 0xffffff;
    double draw_alpha = 1;
    std::array<bool, 4> color_write_enable{true, true, true, true};
    bool blend_enabled = true;
    int gpu_blend_mode = 0;
    std::array<int, 4> gpu_blend_factors{5, 6, 5, 6};
    std::array<int, 2> gpu_blend_equations{0, 0};
    bool alpha_test_enabled = false;
    unsigned alpha_test_reference = 0;
    double comparison_epsilon = 0.00001;
    int draw_font = -1, halign = 0, valign = 0;
    std::chrono::steady_clock::time_point start_time = std::chrono::steady_clock::now();
    std::size_t frame = 0, instruction_count = 0, depth = 0, event_budget = 0;
    std::array<std::size_t, 128> active_program_stack{};
    bool profile_tick_timing = false;
    double last_logic_ms = 0, last_draw_ms = 0;
    std::array<double, 6> last_draw_phases_ms{};
    double last_draw_depth_visual_ms = 0, last_draw_instance_body_ms = 0;
    std::string last_draw_object_hotspots;
    std::array<double, 3> last_draw_visual_kind_ms{};
    std::array<std::uint64_t, 3> last_draw_visual_kind_calls{};
    std::string last_draw_layer_hotspots;
    double last_draw_event_ms = 0, last_draw_builtin_ms = 0;
    std::array<double, 4> last_draw_builtin_categories{};
    double max_draw_builtin_call_ms = 0;
    std::string_view slowest_draw_builtin;
    std::string slowest_draw_builtin_details;
    std::size_t draw_event_depth = 0;
    int current_code = -1;
    std::size_t current_vm_address = 0;
    int current_room = -1, pending_room = -1, next_id = 200000, dsi_er_step = 0;
    std::mt19937 random{0x7265474d};
    bool game_started = false;
    struct EventFrame {
        int type = 0, subtype = 0, object = 0;
    };
    std::vector<EventFrame> event_stack;
    using BuiltinFn = Value (Impl::*)(std::string_view name,
                                      std::span<const Value> args,
                                      const InstancePtr &self,
                                      const InstancePtr &other,
                                      const StructPtr &struct_self);
    enum BuiltinFlags : int {
        kBuiltinNone = 0,
        kBuiltinFast = 1 << 0,
        kBuiltinAlias = 1 << 1,
        kBuiltinGroup = 1 << 2,
        kBuiltinGroupShift = 8,
    };
    struct BuiltinEntry {
        std::string_view name;
        BuiltinFn fn = nullptr;
        int argc = -1;
        int flags = kBuiltinNone;
    };
    struct BuiltinRegistry {
        std::vector<BuiltinEntry> entries;
        FlatMap<std::string_view, std::size_t> by_name;
        void register_builtin(std::string_view name, BuiltinFn fn, int argc = -1, int flags = kBuiltinNone) {
            const auto it = by_name.find(name);
            if (it != by_name.end()) {
                entries[it->second] = {name, fn, argc, flags};
                return;
            }
            const std::size_t idx = entries.size();
            entries.push_back({name, fn, argc, flags});
            by_name.emplace(name, idx);
        }
        [[nodiscard]] std::int32_t find_index(std::string_view name) const noexcept {
            const auto it = by_name.find(name);
            return it == by_name.end() ? -1 : static_cast<std::int32_t>(it->second);
        }
    };
    [[nodiscard]] static const BuiltinRegistry &builtin_registry() {
        static const BuiltinRegistry reg = [] {
            BuiltinRegistry r;
            auto register_builtin = [&](std::string_view name, BuiltinFn fn, int argc = -1,
                                        int flags = kBuiltinNone) {
                r.register_builtin(name, fn, argc, flags);
            };
            register_builtin("draw_text", &Impl::builtin_draw_text, 3, kBuiltinFast);
            register_builtin("draw_text_color", &Impl::builtin_draw_text_color, 8, kBuiltinFast);
            register_builtin("draw_text_colour", &Impl::builtin_draw_text_color, 8, kBuiltinFast | kBuiltinAlias);
            register_builtin("draw_text_transformed", &Impl::builtin_draw_text_transformed, 6, kBuiltinFast);
            register_builtin("draw_text_transformed_color", &Impl::builtin_draw_text_transformed_color, 11,
                             kBuiltinFast);
            register_builtin("draw_text_transformed_colour", &Impl::builtin_draw_text_transformed_color, 11,
                             kBuiltinFast | kBuiltinAlias);
            register_builtin("draw_sprite", &Impl::builtin_draw_sprite, 4, kBuiltinFast);
            register_builtin("draw_sprite_ext", &Impl::builtin_draw_sprite_ext, 9, kBuiltinFast);
            register_builtin("draw_self", &Impl::builtin_draw_self, 0, kBuiltinFast);
            register_builtin("draw_set_color", &Impl::builtin_draw_set_color, 1, kBuiltinFast);
            register_builtin("draw_set_colour", &Impl::builtin_draw_set_color, 1, kBuiltinFast | kBuiltinAlias);
            register_builtin("draw_set_alpha", &Impl::builtin_draw_set_alpha, 1, kBuiltinFast);
            register_builtin("draw_set_font", &Impl::builtin_draw_set_font, 1, kBuiltinFast);
            register_builtin("draw_rectangle", &Impl::builtin_draw_rectangle, 5, kBuiltinFast);
            register_builtin("draw_rectangle_color", &Impl::builtin_draw_rectangle_color, 9, kBuiltinFast);
            register_builtin("draw_rectangle_colour", &Impl::builtin_draw_rectangle_color, 9,
                             kBuiltinFast | kBuiltinAlias);
            register_builtin("string_char_at", &Impl::builtin_string_char_at, 2, kBuiltinFast);
            register_builtin("string_copy", &Impl::builtin_string_copy, 3, kBuiltinFast);
            register_builtin("string_pos", &Impl::builtin_string_pos, 2, kBuiltinFast);
            register_builtin("string_length", &Impl::builtin_string_length, 1, kBuiltinFast);
            register_builtin("string_byte_length", &Impl::builtin_string_length, 1, kBuiltinFast | kBuiltinAlias);
            register_builtin("strlen", &Impl::builtin_string_length, 1, kBuiltinFast | kBuiltinAlias);
            register_builtin("string_width", &Impl::builtin_string_width, 1, kBuiltinFast);
            register_builtin("string_height", &Impl::builtin_string_height, 1, kBuiltinFast);
            register_builtin("ord", &Impl::builtin_ord, 1, kBuiltinFast);
            register_builtin("chr", &Impl::builtin_chr, 1, kBuiltinFast);
            register_builtin("round", &Impl::builtin_round, 1, kBuiltinFast);
            register_builtin("floor", &Impl::builtin_floor, 1, kBuiltinFast);
            register_builtin("ceil", &Impl::builtin_ceil, 1, kBuiltinFast);
            register_builtin("ossafe_fill_rectangle", &Impl::builtin_ossafe_fill_rectangle, 4, kBuiltinFast);

            register_all_builtins(r);
#if REGML_DSI
            register_builtin("lengthdir_x", &Impl::builtin_fast_lengthdir_x, 2, kBuiltinFast);
            register_builtin("lengthdir_y", &Impl::builtin_fast_lengthdir_y, 2, kBuiltinFast);
            register_builtin("dsin", &Impl::builtin_fast_dsin, 1, kBuiltinFast);
            register_builtin("dcos", &Impl::builtin_fast_dcos, 1, kBuiltinFast);
            register_builtin("sin", &Impl::builtin_fast_sin, 1, kBuiltinFast);
            register_builtin("cos", &Impl::builtin_fast_cos, 1, kBuiltinFast);
            register_builtin("abs", &Impl::builtin_fast_abs, 1, kBuiltinFast);
            register_builtin("collision_line", &Impl::builtin_fast_collision_line, 7, kBuiltinFast);
            register_builtin("random", &Impl::builtin_fast_random, 1, kBuiltinFast);
            register_builtin("choose", &Impl::builtin_fast_choose, -1, kBuiltinFast);
            register_builtin("draw_sprite_part", &Impl::builtin_fast_draw_sprite_part, 8, kBuiltinFast);
            register_builtin("draw_sprite_part_ext", &Impl::builtin_fast_draw_sprite_part_ext, 12, kBuiltinFast);
            register_builtin("instance_exists", &Impl::builtin_fast_instance_exists, 1, kBuiltinFast);
            register_builtin("real", &Impl::builtin_h_real, 1, kBuiltinFast);
            register_builtin("sprite_get_width", &Impl::builtin_h_sprite_get_width, 1, kBuiltinFast);
            register_builtin("sprite_get_height", &Impl::builtin_h_sprite_get_width, 1, kBuiltinFast);
            register_builtin("sprite_get_xoffset", &Impl::builtin_h_sprite_get_width, 1, kBuiltinFast);
            register_builtin("sprite_get_yoffset", &Impl::builtin_h_sprite_get_width, 1, kBuiltinFast);
            register_builtin("surface_get_width", &Impl::builtin_h_surface_get_width, 1, kBuiltinFast);
            register_builtin("surface_get_height", &Impl::builtin_h_surface_get_width, 1, kBuiltinFast);
            register_builtin("collision_rectangle", &Impl::builtin_fast_collision_rectangle, 7, kBuiltinFast);
            register_builtin("collision_point", &Impl::builtin_h_collision_point, 5, kBuiltinFast);
            register_builtin("place_meeting", &Impl::builtin_h_place_meeting, 3, kBuiltinFast);
            register_builtin("instance_place", &Impl::builtin_h_place_meeting, 3, kBuiltinFast);
            register_builtin("event_user", &Impl::builtin_h_event_user, 1, kBuiltinFast);
            register_builtin("instance_create", &Impl::builtin_h_instance_create, 3, kBuiltinFast);
            register_builtin("instance_destroy", &Impl::builtin_h_instance_destroy, -1, kBuiltinFast);
            register_builtin("keyboard_check_direct", &Impl::builtin_h_keyboard_check, 1, kBuiltinFast);
            register_builtin("keyboard_check_pressed", &Impl::builtin_h_keyboard_check, 1, kBuiltinFast);
#endif
            return r;
        }();
        return reg;
    }
    enum class FastBuiltinId : std::uint8_t {
        none = 0,
        string_char_at,
        surface_get_width,
        surface_get_height,
        draw_set_font,
        draw_set_color,
        draw_set_alpha,
        ord,
        string_length,
        floor,
        round,
        real,
        random,
        abs,
        draw_text,
        draw_text_transformed,
    };
    struct LinkedFuncTarget {
        BuiltinFn builtin = nullptr;
        std::int32_t script_code = -1;
        std::int16_t builtin_index = -1;
        FastBuiltinId fast_id = FastBuiltinId::none;
    };
#if REGML_DSI
    static_assert(sizeof(LinkedFuncTarget) == 16);
#endif
    struct VarMeta {
        BuiltinField builtin_field = BuiltinField::none;
        bool alarm_array = false;
        std::uint8_t flags = 0;
        enum : std::uint8_t {
            f_read_se = 1 << 0,
            f_write_se = 1 << 1,
            f_geom_depth = 1 << 2,
            f_physics = 1 << 3,
            f_engine = 1 << 4,
            f_engine_cached = 1 << 5,
            f_arg = 1 << 6,
            f_u_or_tex = 1 << 7,
        };
        bool read_side_effect() const noexcept { return (flags & f_read_se) != 0; }
        bool write_side_effect() const noexcept { return (flags & f_write_se) != 0; }
        bool is_geometry_or_depth() const noexcept { return (flags & f_geom_depth) != 0; }
        bool is_physics_sync() const noexcept { return (flags & f_physics) != 0; }
        bool is_engine() const noexcept { return (flags & f_engine) != 0; }
        bool is_engine_cached() const noexcept { return (flags & f_engine_cached) != 0; }
        bool is_argument() const noexcept { return (flags & f_arg) != 0; }
        bool is_u_or_tex() const noexcept { return (flags & f_u_or_tex) != 0; }
        enum SpecialKind : std::uint8_t {
            sp_none,
            sp_undefined,
            sp_instance_count,
            sp_argument_count,
            sp_infinity,
            sp_bbox_left,
            sp_bbox_right,
            sp_bbox_top,
            sp_bbox_bottom,
            sp_sprite_width,
            sp_sprite_height,
            sp_sprite_xoffset,
            sp_sprite_yoffset,
            sp_image_number,
        };
        bool special_read = false;
        bool local_name = false;
        bool argument_digit_name = false;
        SpecialKind special_kind = sp_none;
    };
    std::vector<VarMeta> var_meta_;
    std::vector<LinkedFuncTarget> function_targets_;
    void init_function_targets() {
        const auto &reg = builtin_registry();
        function_targets_.assign(linked.functions.size(), LinkedFuncTarget{});
        for (std::size_t id = 0; id < linked.functions.size(); ++id) {
            const auto &name = linked.functions[id].name;
            const auto idx = reg.find_index(name);
            if (idx >= 0) {
                const auto &entry = reg.entries[static_cast<std::size_t>(idx)];
                function_targets_[id].builtin_index = static_cast<std::int16_t>(idx);
                if ((entry.flags & kBuiltinFast) != 0) {
                    const BuiltinFn fn = entry.fn;
                    function_targets_[id].builtin = fn;
#if REGML_DSI
                    FastBuiltinId fid = FastBuiltinId::none;
                    if (fn == &Impl::builtin_string_char_at) fid = FastBuiltinId::string_char_at;
                    else if (fn == &Impl::builtin_h_surface_get_width)
                        fid = (name == "surface_get_width") ? FastBuiltinId::surface_get_width
                                                            : FastBuiltinId::surface_get_height;
                    else if (fn == &Impl::builtin_draw_set_font) fid = FastBuiltinId::draw_set_font;
                    else if (fn == &Impl::builtin_draw_set_color) fid = FastBuiltinId::draw_set_color;
                    else if (fn == &Impl::builtin_draw_set_alpha) fid = FastBuiltinId::draw_set_alpha;
                    else if (fn == &Impl::builtin_ord) fid = FastBuiltinId::ord;
                    else if (fn == &Impl::builtin_string_length) fid = FastBuiltinId::string_length;
                    else if (fn == &Impl::builtin_floor) fid = FastBuiltinId::floor;
                    else if (fn == &Impl::builtin_round) fid = FastBuiltinId::round;
                    else if (fn == &Impl::builtin_h_real) fid = FastBuiltinId::real;
                    else if (fn == &Impl::builtin_fast_random) fid = FastBuiltinId::random;
                    else if (fn == &Impl::builtin_fast_abs) fid = FastBuiltinId::abs;
                    else if (fn == &Impl::builtin_draw_text) fid = FastBuiltinId::draw_text;
                    else if (fn == &Impl::builtin_draw_text_transformed) fid = FastBuiltinId::draw_text_transformed;
                    function_targets_[id].fast_id = fid;
#endif
                }
            } else if (const auto it = script_names.find(name);
                       it != script_names.end()) {
                function_targets_[id].script_code = it->second;
            }
        }
    }
    mutable std::vector<std::pair<int, double>> cached_hotspots_;
    mutable std::ostringstream cached_profile_stream_;
    int oom_skip_streak = 0;
    struct ProgramExecMeta {
        struct WarmVariable {
            std::uint32_t symbol = 0;
            std::int16_t scope = 0;
        };
        int code = -1;
        std::size_t instruction_count = 0;
        std::size_t last_used_frame = 0;
        std::size_t pins = 0;
        std::vector<DataType> stack_types;
        std::vector<std::uint32_t> branch_targets;
        std::vector<WarmVariable> warm_vars;
        static constexpr std::uint16_t kNoLocalSlot = 0xFFFF;
        struct SuperOp {
            enum class Kind : std::uint8_t {
                none = 0,
                push_i32_pop_local,
                push_local_pop_local,
                push_local_push_i32_addsub_pop,
                push_local_push_i32_cmp_branch,
                push_local_push_i32,
                push_i32_pop_var,
                push_var_pop_var,
                push_var_push_i32_addsub_pop,
                push_var_push_i32_cmp_branch,
                push_local_push_str_cmp_branch,
            };
            Kind kind = Kind::none;
            std::uint8_t aux = 0;
            std::uint16_t src_slot = kNoLocalSlot;
            std::uint16_t dst_slot = kNoLocalSlot;
            std::int32_t imm = 0;
            std::uint32_t target = 0;
        };
        struct StrChainSkip {
            std::uint64_t mask_lo = 0;
            std::uint64_t mask_hi = 0;
            std::uint32_t skip_target = 0;
            std::uint32_t insns_skipped = 0;
        };
        std::vector<std::uint16_t> local_slots;
        std::vector<SuperOp> super_ops;
        std::vector<StrChainSkip> str_chains;
        std::uint16_t local_slot_count = 0;
        bool needs_argument_map = false;
        bool needs_stack_types = false;
        std::array<std::array<std::uint16_t, 2>, 16> arg_slots{};
        std::array<std::array<std::uint32_t, 2>, 16> arg_symbols{};
    };
#if REGML_DSI
    std::array<ProgramExecMeta, 64> program_exec_meta{};
#else
    std::array<ProgramExecMeta, 64> program_exec_meta{};
#endif
    std::vector<std::int16_t> code_to_exec_meta_;
    std::size_t exec_meta_seq = 0;

#if REGML_DSI
    static void release_exec_meta_buffers(ProgramExecMeta &meta) noexcept {
        std::vector<DataType>{}.swap(meta.stack_types);
        std::vector<std::uint32_t>{}.swap(meta.branch_targets);
        std::vector<ProgramExecMeta::WarmVariable>{}.swap(meta.warm_vars);
        std::vector<std::uint16_t>{}.swap(meta.local_slots);
        std::vector<ProgramExecMeta::SuperOp>{}.swap(meta.super_ops);
        std::vector<ProgramExecMeta::StrChainSkip>{}.swap(meta.str_chains);
    }
    void evict_program_exec_meta() noexcept {
        for (auto &meta : program_exec_meta) {
            if (meta.pins != 0)
                continue;
            if (meta.code >= 0 && static_cast<std::size_t>(meta.code) < code_to_exec_meta_.size())
                code_to_exec_meta_[static_cast<std::size_t>(meta.code)] = -1;
            meta.code = -1;
            meta.instruction_count = 0;
            meta.last_used_frame = 0;
            meta.local_slot_count = 0;
            meta.needs_argument_map = false;
            meta.needs_stack_types = false;
            release_exec_meta_buffers(meta);
        }
    }
#endif

    [[nodiscard]] static DataType compute_stack_type(const Instruction &ins) noexcept {
        const auto opcode = ins.opcode();
        if (opcode == Opcode::call || opcode == Opcode::call_v || opcode == Opcode::extended)
            return DataType::variable;
        if (opcode == Opcode::cmp)
            return DataType::boolean;
        if (opcode == Opcode::neg || opcode == Opcode::bit_not)
            return ins.type2();
        if (opcode == Opcode::add || opcode == Opcode::sub || opcode == Opcode::mul ||
            opcode == Opcode::div || opcode == Opcode::rem || opcode == Opcode::mod) {
            const auto right_type = ins.type1;
            const auto left_type = ins.type2();
            if (right_type == DataType::variable || left_type == DataType::variable)
                return DataType::variable;
            if (opcode == Opcode::add && right_type == DataType::string && left_type == DataType::string)
                return DataType::string;
            if (right_type == DataType::real || left_type == DataType::real)
                return DataType::real;
            if (right_type == DataType::float32 || left_type == DataType::float32)
                return DataType::float32;
            if (right_type == DataType::int64 || left_type == DataType::int64)
                return DataType::int64;
            if (right_type == DataType::boolean && left_type == DataType::boolean)
                return DataType::boolean;
            return DataType::int32;
        }
        if (opcode == Opcode::bit_and || opcode == Opcode::bit_or || opcode == Opcode::bit_xor ||
            opcode == Opcode::shl || opcode == Opcode::shr) {
            const auto right_type = ins.type1;
            const auto left_type = ins.type2();
            if (right_type == DataType::variable || left_type == DataType::variable)
                return DataType::variable;
            if (right_type == DataType::boolean && left_type == DataType::boolean)
                return DataType::boolean;
            return DataType::int32;
        }
        return ins.type1;
    }
    ProgramExecMeta *ensure_program_exec_meta(int code, const Program &program) {
        const auto n = program.instructions.size();
        if (code < 0 || n == 0 || n > 16384) {
            return nullptr;
        }
        const auto ucode = static_cast<std::size_t>(code);
        if (ucode >= code_to_exec_meta_.size())
            code_to_exec_meta_.resize(ucode + 1, -1);
        auto compatible = [n](const ProgramExecMeta &entry, int wanted_code) noexcept {
            return entry.code == wanted_code && entry.instruction_count == n &&
                   entry.stack_types.size() == n;
        };
        const std::int16_t mapped = code_to_exec_meta_[ucode];
        if (mapped >= 0) {
            auto &entry = program_exec_meta[static_cast<std::size_t>(mapped)];
            if (compatible(entry, code)) {
                entry.last_used_frame = ++exec_meta_seq;
                return &entry;
            }
            code_to_exec_meta_[ucode] = -1;
        }
        std::size_t empty_idx = program_exec_meta.size();
        std::size_t lru_idx = program_exec_meta.size();
        std::size_t oldest_frame = std::numeric_limits<std::size_t>::max();
        for (std::size_t i = 0; i < program_exec_meta.size(); ++i) {
            auto &entry = program_exec_meta[i];
            if (entry.pins != 0)
                continue;
            if (entry.code < 0) {
                if (empty_idx == program_exec_meta.size())
                    empty_idx = i;
                break;
            } else if (entry.last_used_frame < oldest_frame) {
                oldest_frame = entry.last_used_frame;
                lru_idx = i;
            }
        }
        if (empty_idx != program_exec_meta.size())
            lru_idx = empty_idx;
        else if (lru_idx == program_exec_meta.size())
            return nullptr;
        auto &meta = program_exec_meta[lru_idx];
        if (meta.code >= 0 && static_cast<std::size_t>(meta.code) < code_to_exec_meta_.size())
            code_to_exec_meta_[static_cast<std::size_t>(meta.code)] = -1;
        meta.pins = 0;
        meta.code = code;
        code_to_exec_meta_[ucode] = static_cast<std::int16_t>(lru_idx);
        meta.instruction_count = n;
        meta.last_used_frame = ++exec_meta_seq;
#if REGML_DSI
        if (meta.super_ops.capacity() > n * 2 || meta.super_ops.capacity() > n + 256)
            release_exec_meta_buffers(meta);
        else if (meta.str_chains.capacity() > 8)
            std::vector<ProgramExecMeta::StrChainSkip>{}.swap(meta.str_chains);
        if (meta.warm_vars.capacity() != 0)
            std::vector<ProgramExecMeta::WarmVariable>{}.swap(meta.warm_vars);
#endif
        meta.stack_types.resize(n);
        meta.branch_targets.assign(n, std::numeric_limits<std::uint32_t>::max());
        meta.warm_vars.clear();
        meta.local_slots.assign(n, ProgramExecMeta::kNoLocalSlot);
        meta.super_ops.assign(n, ProgramExecMeta::SuperOp{});
        meta.str_chains.clear();
        meta.local_slot_count = 0;
        meta.needs_argument_map = false;
        meta.needs_stack_types = false;
        for (auto &entry : meta.arg_slots)
            entry = {ProgramExecMeta::kNoLocalSlot, ProgramExecMeta::kNoLocalSlot};
        for (auto &entry : meta.arg_symbols)
            entry = {Instruction::no_symbol, Instruction::no_symbol};
        auto instruction_is_variable_operand = [](const Instruction &ins) noexcept {
            const auto op = ins.opcode();
            if (op == Opcode::push_i || op == Opcode::push || op == Opcode::push_local ||
                op == Opcode::push_global || op == Opcode::push_builtin)
                return ins.type1 == DataType::variable;
            return op == Opcode::pop && ins.type1 != DataType::int16;
        };
        auto parse_argument_name = [](std::string_view name, int &index, int &variant) noexcept {
            if (!name.starts_with("argument"))
                return false;
            name.remove_prefix(8);
            if (name.empty())
                return false;
            if (name.front() == '[') {
                if (name.size() < 3 || name.back() != ']')
                    return false;
                name.remove_prefix(1);
                name.remove_suffix(1);
                variant = 1;
            } else {
                variant = 0;
            }
            if (name.empty())
                return false;
            int value = 0;
            for (const char ch : name) {
                if (ch < '0' || ch > '9')
                    return false;
                value = value * 10 + (ch - '0');
                if (value > 1000)
                    return false;
            }
            index = value;
            return true;
        };
        auto excluded_local_slot_name = [](std::string_view name) noexcept {
            if (name.empty())
                return true;
            if (name == "undefined" || name == "instance_count" || name == "argument_count" ||
                name == "image_number" || name == "infinity")
                return true;
            if (name.starts_with("bbox_") || name.starts_with("sprite_") ||
                name.starts_with("u_") || name.starts_with("tex_"))
                return true;
            return name.find('[') != std::string_view::npos;
        };
        struct LocalSlotEntry {
            std::string_view name;
            std::uint16_t slot = ProgramExecMeta::kNoLocalSlot;
        };
        std::vector<LocalSlotEntry> local_slots_by_name;
        local_slots_by_name.reserve(64);
        auto find_local_slot = [&](std::string_view name) noexcept -> std::uint16_t {
            for (const auto &entry : local_slots_by_name)
                if (entry.name == name)
                    return entry.slot;
            return ProgramExecMeta::kNoLocalSlot;
        };
        for (std::size_t i = 0; i < n; ++i) {
            const auto &ins = program.instructions[i];
            if (!instruction_is_variable_operand(ins) || ins.symbol_id == Instruction::no_symbol ||
                static_cast<std::size_t>(ins.symbol_id) >= linked.variables.size())
                continue;
            const auto kind = (ins.reference_value() >> 24) & 0xf8;
            const auto &name = linked.variables[ins.symbol_id].name;
            int argument_index = 0, argument_variant = 0;
            const bool argument_name = parse_argument_name(name, argument_index, argument_variant);
            if (name.starts_with("argument") && name != "argument_count" && !argument_name)
                meta.needs_argument_map = true;
            if (argument_name) {
                if (argument_index >= 16)
                    meta.needs_argument_map = true;
                if (kind != 0xa0) {
                    meta.needs_argument_map = true;
                    continue;
                }
            } else if (excluded_local_slot_name(name)) {
                continue;
            }
            bool local_candidate = false;
            if (kind == 0xa0) {
                const auto scope =
                    regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
                local_candidate = scope == -7 || argument_name;
            } else if (kind == 0 || kind == 0x10 || kind == 0x90) {
                local_candidate = true;
            }
            if (!local_candidate)
                continue;
            const bool already_slotted =
                find_local_slot(name) != ProgramExecMeta::kNoLocalSlot;
            if (already_slotted)
                continue;
            if (local_slots_by_name.size() >= VmScratch::kMaxLocalSlots) {
                if (argument_name)
                    meta.needs_argument_map = true;
                continue;
            }
            local_slots_by_name.push_back(
                {name, static_cast<std::uint16_t>(local_slots_by_name.size())});
        }
        meta.local_slot_count = static_cast<std::uint16_t>(local_slots_by_name.size());
        for (std::size_t i = 0; i < n; ++i) {
            const auto &ins = program.instructions[i];
            if (!instruction_is_variable_operand(ins) || ins.symbol_id == Instruction::no_symbol ||
                static_cast<std::size_t>(ins.symbol_id) >= linked.variables.size())
                continue;
            const auto &name = linked.variables[ins.symbol_id].name;
            const auto slot = find_local_slot(name);
            if (slot == ProgramExecMeta::kNoLocalSlot)
                continue;
            int argument_index = 0, argument_variant = 0;
            if (parse_argument_name(name, argument_index, argument_variant)) {
                if (argument_index >= 16) {
                    meta.needs_argument_map = true;
                    continue;
                }
                meta.arg_slots[static_cast<std::size_t>(argument_index)]
                              [static_cast<std::size_t>(argument_variant)] = slot;
                meta.arg_symbols[static_cast<std::size_t>(argument_index)]
                                [static_cast<std::size_t>(argument_variant)] = ins.symbol_id;
            }
            meta.local_slots[i] = slot;
        }
        if (meta.needs_argument_map) {
            for (auto &entry : meta.arg_slots)
                entry = {ProgramExecMeta::kNoLocalSlot, ProgramExecMeta::kNoLocalSlot};
            for (auto &entry : meta.arg_symbols)
                entry = {Instruction::no_symbol, Instruction::no_symbol};
            for (std::size_t i = 0; i < n; ++i) {
                const auto &ins = program.instructions[i];
                if (!instruction_is_variable_operand(ins) || ins.symbol_id == Instruction::no_symbol ||
                    static_cast<std::size_t>(ins.symbol_id) >= linked.variables.size())
                    continue;
                const auto &name = linked.variables[ins.symbol_id].name;
                if (name.starts_with("argument") && name != "argument_count")
                    meta.local_slots[i] = ProgramExecMeta::kNoLocalSlot;
            }
        }
        // Skip dead warm_vars scan/alloc/sort (never read).
        for (std::size_t i = 0; i < n; ++i) {
            const auto &ins = program.instructions[i];
            meta.stack_types[i] = compute_stack_type(ins);
            const auto op = ins.opcode();
            if (op == Opcode::dup &&
                (ins.extra() != 0 || ((ins.comparison() & 0x7f) >> 3) != 0 || ins.type1 == DataType::int16))
                meta.needs_stack_types = true;
            if ((op == Opcode::branch || op == Opcode::branch_true || op == Opcode::branch_false ||
                 op == Opcode::push_env || op == Opcode::pop_env) &&
                ins.has_branch_target()) {
                if (const auto t = program.instruction_at(ins.branch_target_value()))
                    meta.branch_targets[i] = static_cast<std::uint32_t>(*t);
            }
        }
        // Build branch-target mask so superinstructions never fuse across a jump target.
        std::vector<std::uint8_t> is_branch_target(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
            const auto t = meta.branch_targets[i];
            if (t < n)
                is_branch_target[t] = 1;
        }
        auto is_push_op = [](Opcode op) noexcept {
            return op == Opcode::push_i || op == Opcode::push || op == Opcode::push_local ||
                   op == Opcode::push_global || op == Opcode::push_builtin;
        };
        auto match_local_slot = [&](std::size_t idx, bool is_write, std::uint16_t &out_slot) noexcept -> bool {
            const auto &ins = program.instructions[idx];
            const auto op = ins.opcode();
            if (is_write) {
                if (op != Opcode::pop || ins.type1 == DataType::int16)
                    return false;
            } else {
                if (!is_push_op(op) || ins.type1 != DataType::variable)
                    return false;
            }
            const auto sym = ins.symbol_id;
            if (sym == Instruction::no_symbol || static_cast<std::size_t>(sym) >= linked.variables.size() ||
                static_cast<std::size_t>(sym) >= var_meta_.size())
                return false;
            const auto kind = (ins.reference_value() >> 24) & 0xf8;
            if (kind != 0xa0)
                return false;
            const auto scope = regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
            const auto &vm = var_meta_[sym];
            if (scope != -7 && !vm.local_name)
                return false;
            if (vm.is_argument() || vm.is_engine() || vm.special_read || vm.alarm_array ||
                vm.argument_digit_name || vm.read_side_effect())
                return false;
            const auto slot = meta.local_slots[idx];
            if (slot == ProgramExecMeta::kNoLocalSlot || slot >= VmScratch::kMaxLocalSlots)
                return false;
            out_slot = slot;
            return true;
        };
        auto match_scoped_var = [&](std::size_t idx, bool is_write, std::uint16_t &out_sym,
                                    bool &out_is_global) noexcept -> bool {
            const auto &ins = program.instructions[idx];
            const auto op = ins.opcode();
            if (is_write) {
                if (op != Opcode::pop || ins.type1 == DataType::int16)
                    return false;
            } else {
                if (!is_push_op(op) || ins.type1 != DataType::variable)
                    return false;
            }
            const auto sym = ins.symbol_id;
            if (sym == Instruction::no_symbol || sym >= 0xFFFFU ||
                static_cast<std::size_t>(sym) >= linked.variables.size() ||
                static_cast<std::size_t>(sym) >= var_meta_.size())
                return false;
            const auto kind = (ins.reference_value() >> 24) & 0xf8;
            if (kind != 0xa0)
                return false;
            const auto scope = regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
            if (scope != -1 && scope != -5)
                return false;
            const auto &vm = var_meta_[sym];
            if (vm.local_name || vm.is_argument() || vm.is_engine() || vm.special_read ||
                vm.alarm_array || vm.read_side_effect() || (is_write && vm.write_side_effect()))
                return false;
            out_sym = static_cast<std::uint16_t>(sym);
            out_is_global = (scope == -5);
            return true;
        };
        auto match_i32_push = [&](std::size_t idx, std::int32_t &out_imm) noexcept -> bool {
            const auto &ins = program.instructions[idx];
            if (!is_push_op(ins.opcode()) || ins.type1 == DataType::variable ||
                ins.type1 == DataType::string)
                return false;
            if (ins.symbol_id != Instruction::no_symbol)
                return false;
            if (ins.immediate_kind == Instruction::ImmediateKind::int32) {
                out_imm = ins.immediate_i32();
                return true;
            }
            if (ins.immediate_kind == Instruction::ImmediateKind::real64 ||
                ins.immediate_kind == Instruction::ImmediateKind::real32) {
                const double d = ins.immediate_real();
                if (std::isfinite(d) && !(d == 0.0 && std::signbit(d)) &&
                    d >= -2147483648.0 && d <= 2147483647.0) {
                    const auto iv = static_cast<std::int32_t>(d);
                    if (static_cast<double>(iv) == d) {
                        out_imm = iv;
                        return true;
                    }
                }
            }
            return false;
        };
        auto span_clear = [&](std::size_t start, std::size_t len) noexcept {
            for (std::size_t k = 1; k < len; ++k)
                if (is_branch_target[start + k])
                    return false;
            return true;
        };
        for (std::size_t i = 0; i < n; ) {
            std::uint16_t s0 = 0, s1 = 0;
            bool g0 = false, g1 = false;
            std::int32_t imm = 0;
            // 4-op: push_local + push_i32 + (add|sub) + pop_local
            if (i + 3 < n && span_clear(i, 4) && match_local_slot(i, false, s0) &&
                match_i32_push(i + 1, imm) && match_local_slot(i + 3, true, s1)) {
                const auto op2 = program.instructions[i + 2].opcode();
                if (op2 == Opcode::add || op2 == Opcode::sub) {
                    meta.super_ops[i] = {ProgramExecMeta::SuperOp::Kind::push_local_push_i32_addsub_pop,
                                         static_cast<std::uint8_t>(op2 == Opcode::sub ? 1 : 0),
                                         s0, s1, imm, 0};
                    i += 4;
                    continue;
                }
            }
            // 4-op: push_local + push_i32 + cmp + (branch_false|branch_true)
            if (i + 3 < n && span_clear(i, 4) && match_local_slot(i, false, s0) &&
                match_i32_push(i + 1, imm) && program.instructions[i + 2].opcode() == Opcode::cmp) {
                const auto op3 = program.instructions[i + 3].opcode();
                if (op3 == Opcode::branch_false || op3 == Opcode::branch_true) {
                    const auto cmp_code = static_cast<std::uint8_t>(program.instructions[i + 2].comparison());
                    meta.super_ops[i] = {
                        ProgramExecMeta::SuperOp::Kind::push_local_push_i32_cmp_branch,
                        static_cast<std::uint8_t>((cmp_code & 0x0fU) | (op3 == Opcode::branch_true ? 0x80U : 0U)),
                        s0, ProgramExecMeta::kNoLocalSlot, imm, meta.branch_targets[i + 3]};
                    i += 4;
                    continue;
                }
            }
            // 4-op: push_local + push.s + cmp + (branch_false|branch_true)
            if (i + 3 < n && span_clear(i, 4) && match_local_slot(i, false, s0)) {
                const auto &ins1 = program.instructions[i + 1];
                const auto op1 = ins1.opcode();
                const auto op2 = program.instructions[i + 2].opcode();
                const auto op3 = program.instructions[i + 3].opcode();
                if (is_push_op(op1) && ins1.type1 == DataType::string &&
                    ins1.reference_value() <= static_cast<std::uint32_t>(INT32_MAX) &&
                    op2 == Opcode::cmp &&
                    (op3 == Opcode::branch_false || op3 == Opcode::branch_true)) {
                    const auto cmp_code = static_cast<std::uint8_t>(program.instructions[i + 2].comparison());
                    const std::string_view lit = package.string_at(ins1.reference_value());
                    std::uint8_t aux = static_cast<std::uint8_t>(
                        (cmp_code & 0x0fU) | (op3 == Opcode::branch_true ? 0x80U : 0U));
                    std::int32_t lit_imm = static_cast<std::int32_t>(ins1.reference_value());
                    if (lit.size() == 1 && (cmp_code == 3 || cmp_code == 4)) {
                        aux |= 0x40U; // lit_imm stores raw single-byte literal (no string_at() at runtime)
                        lit_imm = static_cast<std::int32_t>(static_cast<unsigned char>(lit[0]));
                    }
                    meta.super_ops[i] = {
                        ProgramExecMeta::SuperOp::Kind::push_local_push_str_cmp_branch,
                        aux, s0, ProgramExecMeta::kNoLocalSlot,
                        lit_imm, meta.branch_targets[i + 3]};
                    i += 4;
                    continue;
                }
            }
            // 4-op: push_var(self|global) + push_i32 + (add|sub) + pop_var(self|global)
            if (i + 3 < n && span_clear(i, 4) && match_scoped_var(i, false, s0, g0) &&
                match_i32_push(i + 1, imm) && match_scoped_var(i + 3, true, s1, g1)) {
                const auto op2 = program.instructions[i + 2].opcode();
                if (op2 == Opcode::add || op2 == Opcode::sub) {
                    const std::uint8_t aux = static_cast<std::uint8_t>(
                        (op2 == Opcode::sub ? 1U : 0U) | (g0 ? 2U : 0U) | (g1 ? 4U : 0U));
                    meta.super_ops[i] = {ProgramExecMeta::SuperOp::Kind::push_var_push_i32_addsub_pop,
                                         aux, s0, s1, imm, 0};
                    i += 4;
                    continue;
                }
            }
            // 4-op: push_var(self|global) + push_i32 + cmp + (branch_false|branch_true)
            if (i + 3 < n && span_clear(i, 4) && match_scoped_var(i, false, s0, g0) &&
                match_i32_push(i + 1, imm) && program.instructions[i + 2].opcode() == Opcode::cmp) {
                const auto op3 = program.instructions[i + 3].opcode();
                if (op3 == Opcode::branch_false || op3 == Opcode::branch_true) {
                    const auto cmp_code = static_cast<std::uint8_t>(program.instructions[i + 2].comparison());
                    meta.super_ops[i] = {
                        ProgramExecMeta::SuperOp::Kind::push_var_push_i32_cmp_branch,
                        static_cast<std::uint8_t>((cmp_code & 0x0fU) | (g0 ? 0x40U : 0U) |
                                                  (op3 == Opcode::branch_true ? 0x80U : 0U)),
                        s0, ProgramExecMeta::kNoLocalSlot, imm, meta.branch_targets[i + 3]};
                    i += 4;
                    continue;
                }
            }
            // 2-op: push_i32 + pop_local
            if (i + 1 < n && span_clear(i, 2) && match_i32_push(i, imm) &&
                match_local_slot(i + 1, true, s1)) {
                meta.super_ops[i] = {ProgramExecMeta::SuperOp::Kind::push_i32_pop_local,
                                     0, ProgramExecMeta::kNoLocalSlot, s1, imm, 0};
                i += 2;
                continue;
            }
            // 2-op: push_local + pop_local
            if (i + 1 < n && span_clear(i, 2) && match_local_slot(i, false, s0) &&
                match_local_slot(i + 1, true, s1)) {
                meta.super_ops[i] = {ProgramExecMeta::SuperOp::Kind::push_local_pop_local,
                                     0, s0, s1, 0, 0};
                i += 2;
                continue;
            }
            // 2-op: push_i32 + pop_var(self|global)
            if (i + 1 < n && span_clear(i, 2) && match_i32_push(i, imm) &&
                match_scoped_var(i + 1, true, s1, g1)) {
                meta.super_ops[i] = {ProgramExecMeta::SuperOp::Kind::push_i32_pop_var,
                                     static_cast<std::uint8_t>(g1 ? 1U : 0U),
                                     ProgramExecMeta::kNoLocalSlot, s1, imm, 0};
                i += 2;
                continue;
            }
            // 2-op: push_var(self|global) + pop_var(self|global)
            if (i + 1 < n && span_clear(i, 2) && match_scoped_var(i, false, s0, g0) &&
                match_scoped_var(i + 1, true, s1, g1)) {
                meta.super_ops[i] = {ProgramExecMeta::SuperOp::Kind::push_var_pop_var,
                                     static_cast<std::uint8_t>((g0 ? 1U : 0U) | (g1 ? 2U : 0U)),
                                     s0, s1, 0, 0};
                i += 2;
                continue;
            }
            // 2-op: push_local + push_i32
            if (i + 1 < n && span_clear(i, 2) && match_local_slot(i, false, s0) &&
                match_i32_push(i + 1, imm)) {
                meta.super_ops[i] = {ProgramExecMeta::SuperOp::Kind::push_local_push_i32,
                                     static_cast<std::uint8_t>(program.instructions[i + 1].type1),
                                     s0, ProgramExecMeta::kNoLocalSlot, imm, 0};
                i += 2;
                continue;
            }
            ++i;
        }
        // Fuse consecutive single-byte ASCII equality `if (local == 'X')` chains into a 128-bit
        // skip bitmask so non-matching characters bypass the entire chain in one branch.
        for (std::size_t idx = 0; idx < n; ++idx) {
            auto &head = meta.super_ops[idx];
            if (head.kind != ProgramExecMeta::SuperOp::Kind::push_local_push_str_cmp_branch ||
                head.aux != (0x40U | 3U) || static_cast<std::uint32_t>(head.imm) >= 128U)
                continue;
            std::uint64_t mlo = 0, mhi = 0;
            std::uint32_t cur = static_cast<std::uint32_t>(idx);
            std::uint32_t count = 0;
            std::uint32_t end_target = head.target;
            while (cur < n && count < 64U) {
                const auto &s = meta.super_ops[cur];
                if (s.kind != ProgramExecMeta::SuperOp::Kind::push_local_push_str_cmp_branch ||
                    s.src_slot != head.src_slot || s.aux != (0x40U | 3U) ||
                    static_cast<std::uint32_t>(s.imm) >= 128U)
                    break;
                const unsigned ch = static_cast<unsigned>(s.imm);
                if (ch < 64U)
                    mlo |= (std::uint64_t{1} << ch);
                else
                    mhi |= (std::uint64_t{1} << (ch - 64U));
                end_target = s.target;
                ++count;
                if (end_target <= cur || end_target >= n)
                    break;
                cur = end_target;
            }
            if (count >= 3U && meta.str_chains.size() < ProgramExecMeta::kNoLocalSlot) {
                head.dst_slot = static_cast<std::uint16_t>(meta.str_chains.size());
                meta.str_chains.push_back({mlo, mhi, end_target, count * 4U});
            }
        }
        return &meta;
    }
    struct OtherEventCacheEntry {
        int obj = -1;
        int subtype = -1;
        int owner = -1;
        int code = -2;
    };
    std::array<OtherEventCacheEntry, 32> other_event_cache_{};
    int hottest_draw_code = -1;
    double hottest_draw_ms = 0;
#if REGML_DSI
    DsiAotRuntime dsi_aot;
#endif
    std::size_t hottest_draw_insns = 0;
    std::uint32_t shared_cache_generation = 0x80000001U;
    std::uint32_t store_death_epoch = 1;
    void bump_shared_cache_generation() noexcept {
        if (++shared_cache_generation == 0)
            shared_cache_generation = 0x80000001U;
    }
    struct VmScratch {
        VariableStore locals;
#if REGML_DSI
        using VariableCacheEntry = DsiVariableCacheEntry;
        using FlatCacheEntry = DsiFlatCacheEntry;
        static constexpr std::size_t kMaxLocalSlots = kDsiMaxLocalSlots;
        static constexpr std::size_t kLocalSlotWords = kDsiLocalSlotWords;
        static constexpr std::size_t kVarCacheSize = kDsiVarCacheSize;
        static constexpr std::size_t kVarCacheMask = kVarCacheSize - 1U;
        static constexpr std::size_t kFlatCacheSize = kDsiFlatCacheSize;
        static constexpr std::size_t kFlatCacheMask = kFlatCacheSize - 1U;
        static constexpr std::size_t kBranchCacheSize = kDsiBranchCacheSize;
        static constexpr std::size_t kBranchCacheMask = kBranchCacheSize - 1U;
#else
        struct VariableCacheEntry {
            VariableStore *store = nullptr;
            Value *value = nullptr;
            std::uint32_t symbol = Instruction::no_symbol;
            std::uint32_t generation = 0;
            std::uint32_t engine_size = 0;
            std::uint32_t store_generation = 0;
        };
        struct FlatCacheEntry {
            Value *value = nullptr;
            std::uint32_t symbol = Instruction::no_symbol;
            std::int32_t index = 0;
            std::uint32_t engine_size = 0;
        };
        static constexpr std::size_t kMaxLocalSlots = 256;
        static constexpr std::size_t kLocalSlotWords = (kMaxLocalSlots + 63) / 64;
        static constexpr std::size_t kVarCacheSize = 256;
        static constexpr std::size_t kVarCacheMask = kVarCacheSize - 1U;
        static constexpr std::size_t kFlatCacheSize = 128;
        static constexpr std::size_t kFlatCacheMask = kFlatCacheSize - 1U;
        static constexpr std::size_t kBranchCacheSize = 64;
        static constexpr std::size_t kBranchCacheMask = kBranchCacheSize - 1U;
#endif
        struct BranchCacheEntry {
            std::uint32_t offset = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t instruction_index = 0;
        };
        std::vector<Value> stack, arguments;
        std::size_t call_argument_count = 0;
        std::vector<InstancePtr> targets;
        std::vector<DataType> stack_types;
#if REGML_DSI
        Value *local_slots = nullptr;
        std::uint64_t *local_slot_present = nullptr;
        VariableCacheEntry *variable_cache = nullptr;
        FlatCacheEntry *flat_cache = nullptr;
        std::unique_ptr<Value[]> owned_local_slots;
        std::unique_ptr<std::uint64_t[]> owned_local_slot_present;
        std::unique_ptr<VariableCacheEntry[]> owned_variable_cache;
        std::unique_ptr<FlatCacheEntry[]> owned_flat_cache;
        bool dtcm_backed = false;
        void bind_dtcm() noexcept {
            dtcm_backed = true;
            local_slots = reinterpret_cast<Value *>(dsi_dtcm_local_slots_storage);
            local_slot_present = dsi_dtcm_local_slot_present;
            variable_cache = reinterpret_cast<VariableCacheEntry *>(dsi_dtcm_variable_cache_storage);
            flat_cache = reinterpret_cast<FlatCacheEntry *>(dsi_dtcm_flat_cache_storage);
            for (std::size_t i = 0; i < kMaxLocalSlots; ++i)
                new (&local_slots[i]) Value();
            std::fill_n(local_slot_present, kLocalSlotWords, std::uint64_t{0});
            for (std::size_t i = 0; i < kVarCacheSize; ++i)
                new (&variable_cache[i]) VariableCacheEntry{};
            for (std::size_t i = 0; i < kFlatCacheSize; ++i)
                new (&flat_cache[i]) FlatCacheEntry{};
        }
        void allocate_heap() {
            dtcm_backed = false;
            owned_local_slots = std::make_unique<Value[]>(kMaxLocalSlots);
            owned_local_slot_present = std::make_unique<std::uint64_t[]>(kLocalSlotWords);
            owned_variable_cache = std::make_unique<VariableCacheEntry[]>(kVarCacheSize);
            owned_flat_cache = std::make_unique<FlatCacheEntry[]>(kFlatCacheSize);
            local_slots = owned_local_slots.get();
            local_slot_present = owned_local_slot_present.get();
            variable_cache = owned_variable_cache.get();
            flat_cache = owned_flat_cache.get();
        }
        ~VmScratch() {
            if (dtcm_backed && local_slots) {
                for (std::size_t i = 0; i < kMaxLocalSlots; ++i)
                    local_slots[i].~Value();
            }
        }
#else
        std::array<Value, kMaxLocalSlots> local_slots{};
        std::array<std::uint64_t, kLocalSlotWords> local_slot_present{};
        std::array<VariableCacheEntry, kVarCacheSize> variable_cache{};
        std::array<FlatCacheEntry, kFlatCacheSize> flat_cache{};
#endif
        std::size_t local_slot_used = 0;
        std::array<BranchCacheEntry, kBranchCacheSize> branch_cache{};
        std::size_t branch_cache_code = std::numeric_limits<std::size_t>::max();
        std::uint32_t variable_cache_generation = 0;
        std::uint32_t variable_cache_death_epoch = 0;
        struct Environment {
            InstancePtr saved, saved_other;
            StructPtr saved_struct;
            std::vector<InstancePtr> choices;
            std::size_t index = 0;
            bool struct_scope = false;
        };
        std::vector<Environment> environments;
        std::size_t environment_count = 0;
#if REGML_DSI
        std::size_t stream_code = std::numeric_limits<std::size_t>::max();
        std::vector<std::uint8_t> stream_window;
        std::size_t stream_window_offset = 0;
        std::vector<Instruction> stream_cache;
        std::vector<std::uint64_t> jit_stack;
#endif
    };
    std::deque<VmScratch> vm_scratch;
    VmScratch &scratch_at(std::size_t idx) {
        while (idx >= vm_scratch.size()) {
#if REGML_DSI
            const bool use_dtcm = vm_scratch.empty();
            auto &s = vm_scratch.emplace_back();
            if (use_dtcm) {
                s.bind_dtcm();
            } else {
                try {
                    s.allocate_heap();
                } catch (...) {
                    vm_scratch.pop_back();
                    throw;
                }
            }
#else
            vm_scratch.emplace_back();
#endif
        }
        return vm_scratch[idx];
    }
#if REGML_DSI
    void shrink_vm_scratch(std::size_t active_depth) noexcept {
        for (std::size_t i = active_depth; i < vm_scratch.size(); ++i) {
            auto &s = vm_scratch[i];
            if (s.stack.capacity() > 64)
                std::vector<Value>{}.swap(s.stack);
            if (s.stack_types.capacity() > 64)
                std::vector<DataType>{}.swap(s.stack_types);
            if (s.arguments.capacity() > 32)
                std::vector<Value>{}.swap(s.arguments);
            if (s.targets.capacity() > 32)
                std::vector<InstancePtr>{}.swap(s.targets);
            if (s.environments.capacity() > 8)
                std::vector<VmScratch::Environment>{}.swap(s.environments);
            if (s.locals.empty() && s.locals.bucket_count() > 64) {
                VariableStore{}.swap(s.locals);
                if (++s.variable_cache_generation == 0) {
                    std::fill_n(&s.variable_cache[0], VmScratch::kVarCacheSize,
                                VmScratch::VariableCacheEntry{});
                    s.variable_cache_generation = 1;
                }
            }
            s.stream_code = std::numeric_limits<std::size_t>::max();
            s.stream_window_offset = 0;
            if (s.stream_window.capacity() != 0)
                std::vector<std::uint8_t>{}.swap(s.stream_window);
            if (s.stream_cache.capacity() != 0)
                std::vector<Instruction>{}.swap(s.stream_cache);
            if (s.jit_stack.capacity() != 0)
                std::vector<std::uint64_t>{}.swap(s.jit_stack);
        }
        if (active_depth == 0 && vm_scratch.size() > 8)
            vm_scratch.resize(8);
    }
#endif
    std::filesystem::path game_dir, package_path;
    std::optional<std::uint32_t> fixed_seed;
    std::optional<std::filesystem::path> pending_game_change;
    mutable std::unordered_map<std::string, std::vector<std::uint8_t>> load_chunks;
    void update_gui_transform() {
        const double width = engine.contains("gui_width") ? value_number(engine.at("gui_width"))
                                                          : static_cast<double>(render_width);
        const double height = engine.contains("gui_height") ? value_number(engine.at("gui_height"))
                                                            : static_cast<double>(render_height);
        const double scale_x = std::isfinite(width) && width > 0 ? canvas.logical_width() / width : 1.0;
        const double scale_y = std::isfinite(height) && height > 0 ? canvas.logical_height() / height : 1.0;
        assets.view(0, 0, scale_x, scale_y, 0, 0);
    }
    void bind_gpu_target(Canvas &target) {
#if REGML_WII
        if (!canvas.gpu_target())
            return;
        if (&target == &canvas) {
            wii_gpu_surface_bind(0, canvas.width(), canvas.height());
            return;
        }
        if (target.gpu_surface_id() == 0)
            target.enable_gpu_surface();
        if (target.gpu_surface_id() != 0)
            wii_gpu_surface_bind(target.gpu_surface_id(), target.width(), target.height());
#elif REGML_GLMODERN
        if (!canvas.gpu_target())
            return;
        if (&target == &canvas) {
            glmodern::gl_gpu_surface_bind(0, canvas.logical_width(), canvas.logical_height());
            return;
        }
        if (target.gpu_surface_id() == 0)
            target.enable_gpu_surface();
        if (target.gpu_surface_id() != 0)
            glmodern::gl_gpu_surface_bind(target.gpu_surface_id(), target.width(), target.height());
#elif REGML_GX2
        if (!canvas.gpu_target())
            return;
        if (&target == &canvas) {
            gx2::gx2_gpu_surface_bind(0, canvas.logical_width(), canvas.logical_height());
            return;
        }
        if (target.gpu_surface_id() == 0)
            target.enable_gpu_surface();
        if (target.gpu_surface_id() != 0)
            gx2::gx2_gpu_surface_bind(target.gpu_surface_id(), target.width(), target.height());
#elif REGML_DSI
        if (!canvas.gpu_target())
            return;
        if (&target == &canvas) {
            dsi_gpu_set_viewport(canvas.width(), canvas.height());
            return;
        }
        if (target.gpu_surface_id() == 0)
            target.enable_gpu_surface();
        if (target.gpu_surface_id() != 0)
            dsi_gpu_surface_bind(target.gpu_surface_id(), target.width(), target.height());
#else
        (void)target;
#endif
    }
    void init_var_meta() {
        var_meta_.resize(linked.variables.size());
        for (std::size_t vid = 0; vid < linked.variables.size(); ++vid) {
            const auto &sym = linked.variables[vid];
            auto &vm = var_meta_[vid];
            vm.builtin_field = builtin_field_for_name(sym.name);
            vm.alarm_array = sym.name == "alarm";
            std::uint8_t fl = 0;
            if (sym.read_side_effect) fl |= VarMeta::f_read_se;
            if (sym.write_side_effect) fl |= VarMeta::f_write_se;
            if (sym.name == "x" || sym.name == "y" || sym.name == "sprite_index" ||
                sym.name == "mask_index" || sym.name == "image_xscale" || sym.name == "image_yscale" ||
                sym.name == "image_angle" || sym.name == "image_index" ||
                sym.name == "depth" || sym.name == "layer")
                fl |= VarMeta::f_geom_depth;
            if (sym.name == "speed" || sym.name == "direction" ||
                sym.name == "hspeed" || sym.name == "vspeed")
                fl |= VarMeta::f_physics;
            if (sym.name.starts_with("argument") || sym.name == "undefined" || sym.name == "instance_count")
                fl |= VarMeta::f_arg;
            if (sym.name.starts_with("u_") || sym.name.starts_with("tex_"))
                fl |= VarMeta::f_u_or_tex;
            vm.local_name = sym.name.starts_with("argument") && sym.name != "argument_count";
            vm.argument_digit_name = sym.name.starts_with("argument") && sym.name.size() > 8 &&
                                     std::all_of(sym.name.begin() + 8, sym.name.end(),
                                                 [](unsigned char ch) { return ch >= '0' && ch <= '9'; });
            if (sym.name == "undefined") vm.special_kind = VarMeta::sp_undefined;
            else if (sym.name == "instance_count") vm.special_kind = VarMeta::sp_instance_count;
            else if (sym.name == "argument_count") vm.special_kind = VarMeta::sp_argument_count;
            else if (sym.name == "infinity") vm.special_kind = VarMeta::sp_infinity;
            else if (sym.name == "bbox_left") vm.special_kind = VarMeta::sp_bbox_left;
            else if (sym.name == "bbox_right") vm.special_kind = VarMeta::sp_bbox_right;
            else if (sym.name == "bbox_top") vm.special_kind = VarMeta::sp_bbox_top;
            else if (sym.name == "bbox_bottom") vm.special_kind = VarMeta::sp_bbox_bottom;
            else if (sym.name == "sprite_width") vm.special_kind = VarMeta::sp_sprite_width;
            else if (sym.name == "sprite_height") vm.special_kind = VarMeta::sp_sprite_height;
            else if (sym.name == "sprite_xoffset") vm.special_kind = VarMeta::sp_sprite_xoffset;
            else if (sym.name == "sprite_yoffset") vm.special_kind = VarMeta::sp_sprite_yoffset;
            else if (sym.name == "image_number") vm.special_kind = VarMeta::sp_image_number;
            vm.special_read = sym.name == "undefined" || sym.name == "instance_count" ||
                               sym.name.starts_with("bbox_") ||
                               sym.name == "sprite_width" || sym.name == "sprite_height" ||
                               sym.name == "sprite_xoffset" || sym.name == "sprite_yoffset" ||
                               sym.name == "image_number" || sym.name == "infinity";
            const bool dynamic_engine_name =
                sym.name == "room" || sym.name == "room_width" || sym.name == "room_height" ||
                sym.name == "room_speed" || sym.name == "room_persistent" ||
                sym.name == "event_type" || sym.name == "event_number" ||
                sym.name == "game_end" || sym.name == "gui_width" || sym.name == "gui_height" ||
                sym.name.starts_with("view_") || sym.name.starts_with("window_");
            if (engine.contains(sym.name) || dynamic_engine_name) {
                fl |= VarMeta::f_engine;
                if (sym.name != "event_type" && sym.name != "event_number" && sym.name != "async_load")
                    fl |= VarMeta::f_engine_cached;
            }
            vm.flags = fl;
        }
    }
    explicit Impl(const std::filesystem::path &path,
                  std::optional<std::uint32_t> seed,
                  const std::filesystem::path &save_directory,
                  const GamepadState &initial_gamepad = {},
                  std::string_view start_room = {},
                  std::size_t boot_frames = 0)
        : package(load_stage("package metadata", [&] { return load_game_package(path); })),
          gmrt_project(package.is_gmrt() ? std::optional<GmrtProject>(GmrtProject::load_for_wad(path))
                                         : std::nullopt),
          linked(load_stage("bytecode",
                            [&] {
                                if (package.is_gmrt())
                                    return LinkedPackage{};
                                return link_legacy_package(package, {}, false, build_instruction_index,
                                                           lazy_programs);
                            })),
          assets(load_stage("graphics metadata",
                            [&] {
                                if (gmrt_project)
                                    return GameAssets(package, *gmrt_project);
                                return GameAssets(package, path.parent_path());
                            })),
          audio(load_stage("audio metadata", [&] { return GameAudio(package, path.parent_path()); })),
          game_dir(path.parent_path()), package_path(path), fixed_seed(seed) {
        gamepad = initial_gamepad;
#if REGML_DSI
        if (!gmrt_project && dsi_aot_is_enabled()) {
            dsi_aot.load(package_path, static_cast<std::uint32_t>(package.size()));
        }
#endif
        if (gmrt_project) {
            const auto wad = load_stage("GMRT modules", [&] { return GmrtWad::load(path); });
            gmrt_modules.reserve(wad.modules().size());
            for (std::size_t i = 0; i < wad.modules().size(); ++i)
                gmrt_modules.push_back(
                    load_stage("GMIR module", [&] { return GmrtModule::parse(wad.read_module(i)); }));
            for (std::size_t module = 0; module < gmrt_modules.size(); ++module)
                for (std::size_t function = 0; function < gmrt_modules[module].functions.size(); ++function) {
                    const auto &entry = gmrt_modules[module].functions[function];
                    const GmrtCodeRef reference{module, function};
                    for (const auto *name : {&entry.global_name, &entry.symbol, &entry.alias})
                        if (!name->empty())
                            gmrt_functions.try_emplace(*name, reference);
                }
        }
        for (std::size_t i = 0; i < package.code().size(); ++i) {
            const auto name = package.code_name(i);
            if (!name.empty())
                code_ids.try_emplace(name, static_cast<int>(i));
        }
        if (seed)
            random.seed(*seed);
        if (!save_directory.empty())
            save_dir = save_directory;
        else
            save_dir = default_save_root() / save_profile(package, path);
        load_stage("world metadata", [&] {
            load_world();
            load_shaders();
            load_animation_curves();
            if (!load_chunks.empty())
            std::unordered_map<std::string, std::vector<std::uint8_t>>{}.swap(load_chunks);
            return true;
        });
        ArrayPtr object_depths(new ArrayValue);
        object_depths->row_lengths[0] = static_cast<std::int32_t>(objects.size());
        object_depths->row0_length = static_cast<std::int32_t>(objects.size());
        for (std::size_t i = 0; i < objects.size(); ++i)
            object_depths->elements[static_cast<int>(i)] = objects[i].depth;
        globals["__objectID2Depth"] = object_depths;
        // instructions already have the IDs they need, so we can drop these lookup maps now
        std::unordered_map<std::size_t, std::size_t>{}.swap(linked.variable_at);
        std::unordered_map<std::size_t, std::size_t>{}.swap(linked.function_at);
        constexpr std::int32_t os_type = 0;
        engine = {{"os_type", os_type},
                  {"os_version", std::int32_t{0}},
                  {"os_browser", std::int32_t{-1}},
                  {"debug_mode", std::int32_t{0}},
                  {"working_directory", game_dir.string() + "/"},
                  {"program_directory", game_dir.string() + "/"},
                  {"display_aa", std::int32_t{0}},
                  {"application_surface", std::int32_t{0}},
                  {"current_time", 0.0},
                  {"delta_time", 33333.0},
                  {"background_color", std::int32_t{0}},
                  {"tile_index_mask", std::int32_t{0x7ffff}},
                  {"tile_mirror", std::int32_t{1U << 28}},
                  {"tile_flip", std::int32_t{1U << 29}},
                  {"tile_rotate", std::int32_t{1U << 30}},
                  {"fps", 30.0},
                  {"fps_real", 30.0},
                  {"async_load", std::int32_t{-1}},
                  {"keyboard_key", std::int32_t{0}},
                  {"keyboard_lastkey", std::int32_t{0}},
                  {"keyboard_string", std::string{}},
                  {"mouse_x", 0.0},
                  {"mouse_y", 0.0},
                  {"mouse_button", std::int32_t{0}}};
        init_var_meta();
        init_function_targets();
        load_stage("global initialization", [&] {
#if REGML_DSI
            std::printf("glob count=%zu\n", global_initializers.size());
            std::fflush(stdout);
            for (std::size_t gi = 0; gi < global_initializers.size(); ++gi) {
                if ((gi & 127) == 0) {
                    std::printf("glob %zu/%zu\n", gi, global_initializers.size());
                    std::fflush(stdout);
                }
                execute(global_initializers[gi], {}, {});
                if ((gi & 15) == 15)
                    linked.release_programs();
            }
#else
            for (const int code : global_initializers)
                execute(code, {}, {});
#endif
            return true;
        });
#if REGML_DSI
        std::printf("Stage: ready\n");
        std::fflush(stdout);
#endif
        // A direct room start skips the game's title/menu flow, where Deltarune
        // normally initializes its language selection before room Create events.
        // Keep the debugging shortcut deterministic and usable with an empty save.
        if (!start_room.empty()) {
            if (!globals.contains("savedata")) {
                const int savedata = next_ds++;
                maps.try_emplace(savedata);
                globals["savedata"] = std::int32_t{savedata};
            }
            globals.try_emplace("savedata_async_id", std::int32_t{-1});
            globals.try_emplace("lang", std::string("en"));
            globals.try_emplace("debug", false);
#if REGML_WIIU || REGML_WII || REGML_DSI
            globals.try_emplace("is_console", true);
#else
            globals.try_emplace("is_console", false);
#endif
        }
        int initial_room = order.at(0);
        if (!start_room.empty()) {
            const auto lowercase = [](std::string_view value) {
                std::string result(value);
                std::transform(result.begin(), result.end(), result.begin(), [](unsigned char ch) {
                    return static_cast<char>(std::tolower(ch));
                });
                return result;
            };
            const auto requested = lowercase(start_room);
            std::vector<int> matches;
            bool exact_match = false;
            for (std::size_t i = 0; i < rooms.size(); ++i) {
                if (rooms[i].name.empty())
                    continue;
                const auto name = lowercase(rooms[i].name);
                if (name == requested) {
                    initial_room = static_cast<int>(i);
                    exact_match = true;
                    break;
                }
                if (name.find(requested) != std::string::npos)
                    matches.push_back(static_cast<int>(i));
            }
            if (!exact_match) {
                if (matches.size() == 1)
                    initial_room = matches.front();
                else {
                    std::string message = matches.empty()
                                              ? "no room name matches start room: " + std::string(start_room)
                                              : "start room is ambiguous; choose one of:";
                    for (const int id : matches) {
                        message += " ";
                        message += rooms[static_cast<std::size_t>(id)].name;
                        message += " (" + std::to_string(id) + ")";
                    }
                    throw Error(ErrorKind::usage, std::move(message));
                }
            }
        }
        load_stage("initial room", [&] {
            const int startup_room = order.at(0);
            enter(startup_room);
            if (initial_room != startup_room) {
                if (boot_frames > 0) {
                    const KeyboardState empty_keys{};
                    for (std::size_t f = 0; f < boot_frames; ++f) {
                        tick(empty_keys, empty_keys);
                        if (pending_game_change)
                            break;
                    }
                    pending_room = -1;
                    pending_game_change.reset();
                }
                // Deltarune creates font_map and its other localization maps
                // during the normal title flow. A direct start skips that
                // flow; initialize localization after startup-room setup and
                // before the requested room's Create/Draw events.
                if (!start_room.empty()) {
                    if (const auto localization = code_ids.find("gml_Script_scr_84_init_localization");
                        localization != code_ids.end()) {
                        globals["lang_loaded"] = std::string("__regml_direct_room_start__");
                        wiiu_load_trace("direct-start.localization.begin code=" +
                                        std::to_string(localization->second));
                        execute(localization->second, {}, {});
                        wiiu_load_trace(std::string("direct-start.localization.end font_map=") +
                                        (globals.contains("font_map") ? "1" : "0"));
                    }
                }
                enter(initial_room);
            }
            return true;
        });
    }
    ~Impl() {
#if REGML_WITH_SDL2 && !REGML_WEB
        for (auto &[channel, recorder] : audio_recorders) {
            (void)channel;
            if (recorder.device) {
                SDL_PauseAudioDevice(recorder.device, 1);
                SDL_CloseAudioDevice(recorder.device);
            }
        }
#endif
    }
    void load_shaders() {
        if (gmrt_project)
            return;
        const auto *chunk = package.find_chunk("SHDR");
        if (!chunk)
            return;
        const auto entries = list(chunk->data_offset, *chunk);
        shaders.reserve(entries.size());
        for (const auto offset : entries) {
            const auto shader_record = record(offset, *chunk, 32);
            ShaderResource shader;
            const auto name_pointer = shader_record.u32(0);
            if (name_pointer)
                shader.name = package.string_pointer(name_pointer);
            for (std::size_t source = 0; source < shader.sources.size(); ++source) {
                const auto source_pointer = shader_record.u32(8 + source * 4);
                if (source_pointer)
                    shader.sources[source] = package.string_pointer(source_pointer);
            }
            if (shader.name == "shd_shoujo")
                shoujo_shader = static_cast<int>(shaders.size());
            shaders.push_back(std::move(shader));
        }
        if (shoujo_shader >= 0) {
            shoujo_time_uniform = shader_uniform_handle(shoujo_shader, "time", false);
            shoujo_width_uniform = shader_uniform_handle(shoujo_shader, "appSurfWidth", false);
            shoujo_sampler_uniforms = {shader_uniform_handle(shoujo_shader, "texGradient", true),
                                       shader_uniform_handle(shoujo_shader, "texBubble", true),
                                       shader_uniform_handle(shoujo_shader, "texStars", true)};
        }
    }
    void load_animation_curves() {
        if (gmrt_project)
            return;
        const auto *chunk = package.find_chunk("ACRV");
        if (!chunk)
            return;
        if (chunk->size < 8)
            throw Error(ErrorKind::malformed, "ACRV chunk is truncated", chunk->data_offset);
        const auto version = record(chunk->data_offset, *chunk, 4).u32(0);
        if (version != 1)
            throw Error(ErrorKind::unsupported, "unsupported ACRV chunk version", chunk->data_offset);
        const auto entries = list(chunk->data_offset + 4, *chunk);
        animation_curves.reserve(entries.size());
        for (const auto entry : entries) {
            auto curve_record = record(entry, *chunk, chunk->data_offset + chunk->size - entry);
            curve_record.require(0, 12);
            AnimationCurve curve;
            const auto curve_name = curve_record.u32(0);
            if (curve_name)
                curve.name = package.string_pointer(curve_name);
            const auto channel_count = static_cast<std::size_t>(curve_record.u32(8));
            if (channel_count > 4096 || channel_count > (curve_record.size() - 12) / 16)
                throw Error(ErrorKind::malformed, "invalid ACRV channel count", entry + 8);
            curve.channels.reserve(channel_count);
            std::size_t offset = 12;
            for (std::size_t channel_index = 0; channel_index < channel_count; ++channel_index) {
                curve_record.require(offset, 16);
                AnimationCurveChannel channel;
                const auto channel_name = curve_record.u32(offset);
                if (channel_name)
                    channel.name = package.string_pointer(channel_name);
                channel.type = static_cast<int>(curve_record.u32(offset + 4));
                channel.iterations = curve_record.u32(offset + 8);
                const auto point_count = static_cast<std::size_t>(curve_record.u32(offset + 12));
                offset += 16;
                if (channel.type < 0 || channel.type > 2 || channel.iterations > 65536 ||
                    point_count > 65536 || point_count > (curve_record.size() - offset) / 24)
                    throw Error(ErrorKind::malformed, "invalid ACRV channel data", entry + offset - 4);
                channel.points.reserve(point_count);
                for (std::size_t point_index = 0; point_index < point_count; ++point_index) {
                    AnimationCurvePoint point;
                    point.x = regml::bit_cast<float>(curve_record.u32(offset));
                    point.value = regml::bit_cast<float>(curve_record.u32(offset + 4));
                    point.bezier_x0 = regml::bit_cast<float>(curve_record.u32(offset + 8));
                    point.bezier_y0 = regml::bit_cast<float>(curve_record.u32(offset + 12));
                    point.bezier_x1 = regml::bit_cast<float>(curve_record.u32(offset + 16));
                    point.bezier_y1 = regml::bit_cast<float>(curve_record.u32(offset + 20));
                    channel.points.push_back(point);
                    offset += 24;
                }
                curve.channels.push_back(std::move(channel));
            }
            animation_curves.push_back(std::move(curve));
        }
    }
    bool shader_source_has(int shader, std::string_view identifier) const {
        if (shader < 0 || static_cast<std::size_t>(shader) >= shaders.size() || identifier.empty())
            return false;
        const auto identifier_char = [](unsigned char ch) { return std::isalnum(ch) || ch == '_'; };
        for (const auto source : shaders[static_cast<std::size_t>(shader)].sources) {
            std::size_t offset = 0;
            while ((offset = source.find(identifier, offset)) != std::string::npos) {
                const bool left_boundary = offset == 0 || !identifier_char(source[offset - 1]);
                const auto end = offset + identifier.size();
                const bool right_boundary = end == source.size() || !identifier_char(source[end]);
                if (left_boundary && right_boundary)
                    return true;
                offset = end;
            }
        }
        return false;
    }
    int shader_uniform_handle(int shader, std::string_view name, bool sampler) {
        if (!shader_source_has(shader, name))
            return -1;
        std::string key = std::to_string(shader) + (sampler ? ":s:" : ":u:") + std::string(name);
        if (const auto found = shader_uniform_ids.find(key); found != shader_uniform_ids.end())
            return found->second;
        const int handle = next_shader_uniform++;
        shader_uniform_ids.emplace(std::move(key), handle);
        shader_uniforms.emplace(handle, ShaderUniform{shader, std::string(name), sampler, {}});
        return handle;
    }
    double shader_uniform_value(int handle, double fallback) const {
        const auto found = shader_uniforms.find(handle);
        return found == shader_uniforms.end() || found->second.values.empty() ? fallback
                                                                              : found->second.values.front();
    }
    int sprite_texture_handle(int sprite, double frame) {
        if (!assets.sprite_exists(sprite) || !std::isfinite(frame))
            return -1;
        const auto count = assets.sprite(sprite).frames.size();
        if (count == 0)
            return -1;
        const double floored = std::floor(frame);
        auto index = static_cast<long long>(std::fmod(floored, static_cast<double>(count)));
        if (index < 0)
            index += static_cast<long long>(count);
        const auto key = std::pair{sprite, static_cast<int>(index)};
        if (const auto found = sprite_texture_ids.find(key); found != sprite_texture_ids.end())
            return found->second;
        const int handle = next_sprite_texture++;
        sprite_texture_ids.emplace(key, handle);
        sprite_textures.emplace(handle, key);
        return handle;
    }
    bool surface_exists(int id) const { return id == 0 || surfaces.contains(id); }
    int surface_texture_handle(int surface) {
        if (!surface_exists(surface))
            return -1;
        if (const auto found = surface_texture_ids.find(surface); found != surface_texture_ids.end())
            return found->second;
        const int handle = next_sprite_texture++;
        surface_texture_ids.emplace(surface, handle);
        texture_surfaces.emplace(handle, surface);
        return handle;
    }
    void forget_surface_texture(int surface) {
        const auto found = surface_texture_ids.find(surface);
        if (found == surface_texture_ids.end())
            return;
        const int handle = found->second;
        texture_surfaces.erase(handle);
        surface_texture_ids.erase(found);
        std::erase_if(shader_texture_stages,
                      [&](const auto &stage) { return stage.second == handle; });
    }
    std::uint32_t sample_shader_stage(int sampler, double u, double v) {
        const auto slot = std::find(shoujo_sampler_uniforms.begin(), shoujo_sampler_uniforms.end(), sampler);
        if (slot == shoujo_sampler_uniforms.end())
            return 0;
        const auto slot_index = static_cast<std::size_t>(slot - shoujo_sampler_uniforms.begin());
        if (shoujo_texture_failed[slot_index])
            return 0;
        const auto stage = shader_texture_stages.find(sampler);
        if (stage == shader_texture_stages.end())
            return 0;
        const auto texture = sprite_textures.find(stage->second);
        if (texture == sprite_textures.end())
            return 0;
        try {
            return assets.sample_sprite(texture->second.first, texture->second.second, u, v);
        } catch (...) {
            shoujo_texture_failed[slot_index] = true;
            return 0;
        }
    }
    std::uint32_t shade_pixel(int x, int y, std::uint32_t rgba) {
        if (active_shader != shoujo_shader || (rgba >> 24) == 0)
            return rgba;
        const double width = shader_uniform_value(shoujo_width_uniform, canvas.logical_width());
        const double time = shader_uniform_value(shoujo_time_uniform, 0);
        if (!std::isfinite(width) || width <= 0 || !std::isfinite(time))
            return rgba;
        const auto fract = [](double value) { return value - std::floor(value); };
        const double frag_x = static_cast<double>(x), frag_y = static_cast<double>(y);
        const double gradient_x = fract(frag_x / width + time);
        auto gradient = sample_shader_stage(shoujo_sampler_uniforms[0], gradient_x, 0);
        const auto next_gradient =
            sample_shader_stage(shoujo_sampler_uniforms[0], gradient_x + 0.5 / 128.0, 0);
        const double mix_amount = fract(frag_x / (width / 128.0));
        std::array<double, 3> color{};
        for (std::size_t channel = 0; channel < color.size(); ++channel) {
            const unsigned shift = static_cast<unsigned>((2 - channel) * 8);
            color[channel] = ((gradient >> shift) & 255) * (1 - mix_amount) +
                             ((next_gradient >> shift) & 255) * mix_amount;
            color[channel] += std::fabs(-1.0 + fract(frag_x / width) * 2.0) * 127.5;
        }
        const double bubble_x = fract(frag_x / width * 4.0 + time * 1.25);
        const double bubble_y = fract(frag_y / width * 4.0 + time * 1.20);
        const auto bubble = sample_shader_stage(shoujo_sampler_uniforms[1], bubble_x, bubble_y);
        const double bubble2_x = fract(frag_x / width * 4.0 + time * 2.65);
        const double bubble2_y = fract(frag_y / width * 4.0 + time * 2.60);
        const auto bubble2 = sample_shader_stage(shoujo_sampler_uniforms[1], bubble2_x, bubble2_y);
        const double stars_x = fract(frag_x / width * 4.0 + time * 1.95);
        const double stars_y = fract(frag_y / width * 4.0 + time * 1.90);
        const auto stars = sample_shader_stage(shoujo_sampler_uniforms[2], stars_x, stars_y);
        for (std::size_t channel = 0; channel < color.size(); ++channel) {
            const unsigned shift = static_cast<unsigned>((2 - channel) * 8);
            color[channel] +=
                ((bubble >> shift) & 255) + ((bubble2 >> shift) & 255) * 0.15 + ((stars >> shift) & 255);
        }
        std::uint32_t result = rgba & 0xff000000;
        for (std::size_t channel = 0; channel < color.size(); ++channel) {
            const unsigned shift = static_cast<unsigned>((2 - channel) * 8);
            result |= static_cast<std::uint32_t>(std::clamp(std::lround(color[channel]), 0L, 255L)) << shift;
        }
        return result;
    }
    static std::uint32_t pixel_shader(void *context, int x, int y, std::uint32_t rgba) noexcept {
        auto &session = *static_cast<Impl *>(context);
        try {
            return session.shade_pixel(x, y, rgba);
        } catch (...) {
            return rgba;
        }
    }
    bool ensure_gpu_shader_compiled(int shader) {
#if REGML_WII || REGML_DSI
        (void)shader;
        return false;
#elif REGML_GLMODERN
        if (!canvas.gpu_target() || shader < 0 || static_cast<std::size_t>(shader) >= shaders.size())
            return false;
        if (glmodern::gl_gpu_shader_is_compiled(shader))
            return true;
        const auto &res = shaders[static_cast<std::size_t>(shader)];
        return glmodern::gl_gpu_shader_compile(shader, res.name, res.sources[0], res.sources[1],
                                               res.sources[2], res.sources[3]);
#elif REGML_GX2
        if (!canvas.gpu_target() || shader < 0 || static_cast<std::size_t>(shader) >= shaders.size())
            return false;
        if (gx2::gx2_gpu_shader_is_compiled(shader))
            return true;
        const auto &res = shaders[static_cast<std::size_t>(shader)];
        return gx2::gx2_gpu_shader_compile(shader, res.name, res.sources[0], res.sources[1],
                                           res.sources[2], res.sources[3]);
#else
        (void)shader;
        return false;
#endif
    }
    bool shader_is_supported(int shader) {
#if REGML_WII || REGML_DSI
        if (canvas.gpu_target())
            return false;
#elif REGML_GLMODERN || REGML_GX2
        if (canvas.gpu_target())
            return ensure_gpu_shader_compiled(shader);
#endif
        return shader == shoujo_shader && shader >= 0;
    }
    void configure_blend(Canvas &target) const noexcept {
        target.blend_mode(gpu_blend_factors[0], gpu_blend_factors[1], gpu_blend_factors[2],
                          gpu_blend_factors[3], gpu_blend_equations[0], gpu_blend_equations[1]);
    }
    void configure_blend() noexcept {
        configure_blend(canvas);
        for (auto &[id, surface] : surfaces) {
            (void)id;
            configure_blend(surface);
        }
    }
    void configure_shader(Canvas &target) {
#if REGML_WII || REGML_DSI
        if (target.gpu_target()) {
            target.pixel_shader(nullptr);
            return;
        }
#elif REGML_GLMODERN
        if (target.gpu_target()) {
            target.pixel_shader(nullptr);
            if (active_shader >= 0 && ensure_gpu_shader_compiled(active_shader)) {
                glmodern::gl_gpu_shader_set(active_shader);
                for (const auto &[handle, uniform] : shader_uniforms) {
                    (void)handle;
                    if (uniform.shader != active_shader || uniform.sampler || uniform.values.empty())
                        continue;
                    glmodern::gl_gpu_shader_set_uniform_f(active_shader, uniform.name, uniform.values);
                }
            } else {
                glmodern::gl_gpu_shader_set(-1);
            }
            return;
        }
#elif REGML_GX2
        if (target.gpu_target()) {
            target.pixel_shader(nullptr);
            if (active_shader >= 0 && ensure_gpu_shader_compiled(active_shader)) {
                gx2::gx2_gpu_shader_set(active_shader);
                for (const auto &[handle, uniform] : shader_uniforms) {
                    (void)handle;
                    if (uniform.shader != active_shader || uniform.sampler || uniform.values.empty())
                        continue;
                    gx2::gx2_gpu_shader_set_uniform_f(active_shader, uniform.name, uniform.values);
                }
            } else {
                gx2::gx2_gpu_shader_set(-1);
            }
            return;
        }
#endif
        if (shader_is_supported(active_shader) && !target.gpu_target())
            target.pixel_shader(&Impl::pixel_shader, this);
        else
            target.pixel_shader(nullptr);
    }
    void sync_target_draw_state(Canvas &target) {
        target.color(draw_color);
        target.alpha(draw_alpha);
        configure_blend(target);
        bind_gpu_target(target);
        configure_shader(target);
    }
    void set_shader_uniform_values(std::span<const Value> args) {
        if (args.size() < 2)
            return;
        const auto handle = number(args[0]);
        const auto found = shader_uniforms.find(handle);
        if (found == shader_uniforms.end() || found->second.sampler)
            return;
        auto &values = found->second.values;
        values.clear();
        if (const auto array = value_get_if<ArrayPtr>(&args[1]); array && *array) {
            const int offset = args.size() > 2 ? std::max(number(args[2]), 0) : 0;
            const auto row_length = (*array)->row_lengths.find(0);
            const int length =
                row_length == (*array)->row_lengths.end()
                    ? 0
                    : std::max<std::int32_t>(row_length->second - static_cast<std::int32_t>(offset), 0);
            values.reserve(static_cast<std::size_t>(length));
            for (int i = 0; i < length; ++i) {
                const auto *item = (*array)->elements.find(offset + i);
                values.push_back(item ? value_number(*item) : 0);
            }
            return;
        }
        values.reserve(args.size() - 1);
        for (std::size_t i = 1; i < args.size(); ++i)
            values.push_back(value_number(args[i]));
    }
    std::vector<std::size_t> list(std::size_t at, const Chunk &c) const {
        if (at < c.data_offset || at > c.data_offset + c.size || c.data_offset + c.size - at < 4)
            throw Error(ErrorKind::malformed, "resource list outside chunk", at);
#if REGML_DSI
        if (c.size > 1024 * 1024) {
            const auto hdr = package.read_bytes(at, 4);
            const auto count = static_cast<std::size_t>(BinaryView(hdr, at).u32(0));
            if (count > 1'000'000 || count > (c.data_offset + c.size - at - 4) / 4)
                throw Error(ErrorKind::malformed, "invalid resource list", at);
            const auto raw = package.read_bytes(at + 4, count * 4);
            const BinaryView data(raw, at + 4);
            std::vector<std::size_t> out;
            out.reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                const auto p = data.u32(i * 4);
                if (p < c.data_offset || p >= c.data_offset + c.size)
                    throw Error(ErrorKind::malformed, "resource pointer outside chunk", at + 4 + i * 4);
                out.push_back(p);
            }
            return out;
        }
#endif
        const auto &bytes = load_chunk(c);
        const BinaryView data(bytes, c.data_offset);
        const auto local = at - c.data_offset;
        const auto count = static_cast<std::size_t>(data.u32(local));
        if (count > 1'000'000 || count > (c.data_offset + c.size - at - 4) / 4)
            throw Error(ErrorKind::malformed, "invalid resource list", at);
        std::vector<std::size_t> out;
        for (std::size_t i = 0; i < count; ++i) {
            const auto p = data.u32(local + 4 + i * 4);
            if (p < c.data_offset || p >= c.data_offset + c.size)
                throw Error(ErrorKind::malformed, "resource pointer outside chunk", at + 4 + i * 4);
            out.push_back(p);
        }
        return out;
    }
    const std::vector<std::uint8_t> &load_chunk(const Chunk &c) const {
        const auto key = std::string(c.tag.data(), c.tag.size());
        auto [it, inserted] = load_chunks.try_emplace(key);
        if (inserted)
            it->second = package.read_bytes(c.data_offset, c.size);
        return it->second;
    }
    BinaryView record(std::size_t at, const Chunk &c, std::size_t length) const {
        if (at < c.data_offset || at > c.data_offset + c.size || length > c.data_offset + c.size - at)
            throw Error(ErrorKind::malformed, "resource record outside chunk", at);
#if REGML_DSI
        if (c.size > 1024 * 1024) {
            auto &slot = dsi_record_ring_[dsi_record_slot_];
            dsi_record_slot_ = (dsi_record_slot_ + 1) & 7;
            slot = package.read_bytes(at, length);
            return BinaryView(slot, at);
        }
#endif
        return BinaryView(load_chunk(c), c.data_offset).slice(at - c.data_offset, length);
    }
#if REGML_DSI
    mutable std::array<std::vector<std::uint8_t>, 8> dsi_record_ring_;
    mutable std::size_t dsi_record_slot_ = 0;
#endif
    void code_valid(int id, std::size_t offset) const {
        const auto code_count = linked.shared_code ? linked.code_to_program.size() : linked.programs.size();
        if (id < -1 || (id >= 0 && static_cast<std::size_t>(id) >= code_count))
            throw Error(ErrorKind::malformed,
                        "invalid resource code ID " + std::to_string(id) + " (entry count " +
                            std::to_string(code_count) + ")",
                        offset);
    }
    int gmrt_code_for(std::string_view name) {
        const auto found = gmrt_functions.find(std::string(name));
        if (found == gmrt_functions.end())
            return -1;
        gmrt_code_refs.push_back(found->second);
        return static_cast<int>(gmrt_code_refs.size() - 1);
    }
    void load_gmrt_world() {
        const auto &project = *gmrt_project;
        objects.resize(project.objects().size());
        for (std::size_t i = 0; i < project.objects().size(); ++i) {
            const auto &source = project.objects()[i];
            if (source.id < 0)
                continue;
            auto &object = objects[i];
            object.name = source.name;
            object.sprite = source.sprite;
            object.mask = source.mask;
            object.parent = source.parent;
            object.depth = source.depth;
            object.visible = source.visible;
            object.persistent = source.persistent;
            object.solid = source.solid;
            for (const auto &event : source.events) {
                const int code = gmrt_code_for(event.global_name);
                if (code < 0)
                    continue;
                const Object::EventKey key{event.type, event.number};
                const auto found =
                    std::find_if(object.events.begin(), object.events.end(),
                                 [key](const Object::EventCode &entry) { return entry.key == key; });
                if (found == object.events.end())
                    object.events.push_back({key, {code}});
                else
                    found->code.push_back(code);
            }
            std::sort(object.events.begin(), object.events.end(),
                      [](const Object::EventCode &left, const Object::EventCode &right) {
                          return left.key < right.key;
                      });
        }
        for (auto &object : objects) {
            const Object *definition = &object;
            for (std::size_t guard = 0; definition && guard < objects.size(); ++guard) {
                for (const auto &event : definition->events) {
                    object.has_collision_events |= event.key.first == 4;
                    if (event.key.first == 5 && event.key.second >= 0 && event.key.second < 256) {
                        object.has_keyboard_events = true;
                        object.held_key_mask[static_cast<std::size_t>(event.key.second) >> 6] |=
                            std::uint64_t{1} << (event.key.second & 63);
                    } else if (event.key.first == 9 && event.key.second >= 0 && event.key.second < 256) {
                        object.has_keyboard_events = true;
                        object.pressed_key_mask[static_cast<std::size_t>(event.key.second) >> 6] |=
                            std::uint64_t{1} << (event.key.second & 63);
                    }
                    object.has_outside_room_event |= (event.key.first == 7 && event.key.second == 0);
                    object.has_extra_draw_events |= (event.key.first == 8 && event.key.second != 0);
                    object.event_owners.push_back({event.key, static_cast<int>(definition - objects.data())});
                }
                const int parent = definition->parent;
                if (parent >= 0 && static_cast<std::size_t>(parent) < objects.size())
                    objects[static_cast<std::size_t>(parent)].has_children = true;
                definition = parent >= 0 && static_cast<std::size_t>(parent) < objects.size()
                                 ? &objects[static_cast<std::size_t>(parent)]
                                 : nullptr;
            }
            std::stable_sort(object.event_owners.begin(), object.event_owners.end(),
                             [](const Object::EventOwner &left, const Object::EventOwner &right) {
                                 return left.key < right.key;
                             });
            object.event_owners.erase(
                std::unique(object.event_owners.begin(), object.event_owners.end(),
                            [](const Object::EventOwner &left, const Object::EventOwner &right) {
                                return left.key == right.key;
                            }),
                object.event_owners.end());
            auto cache_single_code = [&](int owner_idx, int type, int subtype) -> int {
                if (owner_idx < 0)
                    return -1;
                const auto *ev = find_event(objects[static_cast<std::size_t>(owner_idx)], {type, subtype});
                if (!ev || ev->code.empty())
                    return -1;
                return ev->code.size() == 1 ? ev->code[0] : -2;
            };
            for (int step = 0; step < 3; ++step) {
                const int ow = find_event_owner(object, {3, step});
                object.step_owners[static_cast<std::size_t>(step)] = ow;
                object.step_code[static_cast<std::size_t>(step)] = cache_single_code(ow, 3, step);
            }
            object.draw_owner = find_event_owner(object, {8, 0});
            object.draw_code = cache_single_code(object.draw_owner, 8, 0);
        }
        rooms.resize(project.rooms().size());
        for (std::size_t i = 0; i < project.rooms().size(); ++i) {
            const auto &source = project.rooms()[i];
            if (source.id < 0)
                continue;
            auto &room = rooms[i];
            room.name = source.name;
            room.width = source.width;
            room.height = source.height;
            room.speed = source.speed;
            room.persistent = source.persistent;
            room.color = source.color;
            room.has_layers = !source.layers.empty();
            room.payload_loaded = true;
            room.views["view_enabled"] = std::int32_t{source.views_enabled};
            room.views["view_current"] = std::int32_t{0};
            for (int view = 0; view < 8; ++view) {
                const auto suffix = "[" + std::to_string(view) + "]";
                room.views["view_visible" + suffix] = std::int32_t{0};
                room.views["view_xview" + suffix] = std::int32_t{0};
                room.views["view_yview" + suffix] = std::int32_t{0};
                room.views["view_wview" + suffix] = std::int32_t{0};
                room.views["view_hview" + suffix] = std::int32_t{0};
                room.views["view_xport" + suffix] = std::int32_t{0};
                room.views["view_yport" + suffix] = std::int32_t{0};
                room.views["view_wport" + suffix] = std::int32_t{0};
                room.views["view_hport" + suffix] = std::int32_t{0};
                room.views["view_hborder" + suffix] = std::int32_t{0};
                room.views["view_vborder" + suffix] = std::int32_t{0};
                room.views["view_hspeed" + suffix] = std::int32_t{0};
                room.views["view_vspeed" + suffix] = std::int32_t{0};
                room.views["view_object" + suffix] = std::int32_t{-1};
            }
            for (const auto &entry : source.instances) {
                if (entry.object < 0 || static_cast<std::size_t>(entry.object) >= objects.size())
                    throw Error(ErrorKind::malformed, "GMRT room placement has an invalid object ID");
                Placement placement;
                placement.object = entry.object;
                placement.id = entry.id;
                placement.layer = entry.layer;
                placement.x = entry.x;
                placement.y = entry.y;
                placement.sx = entry.scale_x;
                placement.sy = entry.scale_y;
                placement.image_speed = entry.image_speed;
                placement.image_index = entry.image_index;
                placement.rotation = entry.rotation;
                placement.color = entry.color;
                room.instances.push_back(placement);
            }
            for (const auto &source_layer : source.layers) {
                RoomLayer layer;
                layer.name = source_layer.name;
                layer.id = source_layer.id;
                layer.depth = source_layer.depth;
                layer.type = source_layer.type;
                layer.x = source_layer.x;
                layer.y = source_layer.y;
                layer.origin_x = layer.type == 1 ? 0.0 : source_layer.x;
                layer.origin_y = layer.type == 1 ? 0.0 : source_layer.y;
                layer.visible = source_layer.visible;
                layer.instances = source_layer.instances;
                for (const auto &source_sprite : source_layer.sprites) {
                    LayerSprite sprite;
                    sprite.id = source_sprite.id;
                    sprite.sprite = source_sprite.sprite;
                    sprite.x = source_sprite.x;
                    sprite.y = source_sprite.y;
                    sprite.sx = source_sprite.scale_x;
                    sprite.sy = source_sprite.scale_y;
                    sprite.frame = source_sprite.frame;
                    sprite.speed = source_sprite.speed;
                    sprite.rotation = source_sprite.rotation;
                    sprite.color = source_sprite.color;
                    layer.sprites.push_back(sprite);
                }
                room.layers.push_back(std::move(layer));
                room.layer_indices.try_emplace(room.layers.back().id, room.layers.size() - 1);
            }
        }
        order = project.room_order();
    }
    void load_world() {
        if (gmrt_project) {
            load_gmrt_world();
            return;
        }
        const auto *sc = package.find_chunk("SCPT");
        const auto *ob = package.find_chunk("OBJT");
        const auto *ro = package.find_chunk("ROOM");
        const auto *ge = package.find_chunk("GEN8");
        if (!sc || !ob || !ro || !ge)
            throw Error(ErrorKind::unsupported, "game requires SCPT/OBJT/ROOM/GEN8 resources");
        if (const auto *glob = package.find_chunk("GLOB")) {
            if (glob->size < 4)
                throw Error(ErrorKind::malformed, "truncated global initializer table", glob->data_offset);
            const auto count = record(glob->data_offset, *glob, 4).u32(0);
            if (count > 1'000'000 || count > (glob->size - 4) / 4)
                throw Error(ErrorKind::malformed, "invalid global initializer table", glob->data_offset);
            global_initializers.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto entry_offset = glob->data_offset + 4 + static_cast<std::size_t>(i) * 4;
                const auto code = record(entry_offset, *glob, 4).i32(0);
                code_valid(code, entry_offset);
                if (code >= 0)
                    global_initializers.push_back(code);
            }
#if REGML_WII || REGML_LOW_MEMORY
            load_chunks.erase("GLOB");
#endif
        }
        const std::size_t object_field_shift = package.find_chunk("FEAT") ? 4 : 0;
        for (auto p : list(sc->data_offset, *sc)) {
            const auto r = record(p, *sc, 8);
            const auto name = std::string(package.string_pointer(r.u32(0)));
            auto id = r.i32(4);
            if (linked.shared_code && id < -1)
                id = static_cast<std::int32_t>(static_cast<std::uint32_t>(id) & 0x7fffffffU);
            code_valid(id, p + 4);
            scripts.push_back(id);
            script_names.emplace(name, id);
        }
#if REGML_WII || REGML_LOW_MEMORY
        load_chunks.erase("SCPT");
#endif
        if (const auto *chunk = package.find_chunk("PATH")) {
            for (auto p : list(chunk->data_offset, *chunk)) {
                const auto header = record(p, *chunk, 20);
                Path path;
                path.smooth = header.u32(4) != 0;
                path.closed = header.u32(8) != 0;
                path.precision = std::clamp<std::uint32_t>(header.u32(12), 1, 8);
                const auto count = header.u32(16);
                if (count > 65536)
                    throw Error(ErrorKind::malformed, "path point limit", p);
                const auto points = record(p + 20, *chunk, static_cast<std::size_t>(count) * 12);
                for (std::size_t j = 0; j < count; ++j) {
                    PathPoint point;
                    point.x = regml::bit_cast<float>(points.u32(j * 12));
                    point.y = regml::bit_cast<float>(points.u32(j * 12 + 4));
                    point.speed = regml::bit_cast<float>(points.u32(j * 12 + 8));
                    path.control_points.push_back(point);
                }
                rebuild_path(path);
                paths.push_back(std::move(path));
            }
#if REGML_WII || REGML_LOW_MEMORY
            load_chunks.erase("PATH");
#endif
        }
        for (auto p : list(ob->data_offset, *ob)) {
            auto r = record(p, *ob, 80 + object_field_shift);
            Object o;
            o.name = package.string_pointer(r.u32(0));
            o.sprite = r.i32(4);
            o.visible = r.u32(8) != 0;
            o.solid = r.u32(12 + object_field_shift) != 0;
            o.depth = r.i32(16 + object_field_shift);
            o.persistent = r.u32(20 + object_field_shift) != 0;
            o.parent = r.i32(24 + object_field_shift);
            o.mask = r.i32(28 + object_field_shift);
            const auto vertices = r.u32(64 + object_field_shift);
            if (vertices > 4096)
                throw Error(ErrorKind::unsupported, "physics vertices exceed limit",
                            p + 64 + object_field_shift);
            const auto groups =
                list(p + 80 + object_field_shift + static_cast<std::size_t>(vertices) * 8, *ob);
            for (std::size_t type = 0; type < groups.size(); ++type)
                for (auto e : list(groups[type], *ob)) {
                    const auto er = record(e, *ob, 8);
                    const auto subtype = er.i32(0);
                    for (auto a : list(e + 4, *ob)) {
                        const auto ar = record(a, *ob, 56);
                        const auto code = ar.i32(32);
                        code_valid(code, a + 32);
                        if (code >= 0) {
                            const Object::EventKey key{static_cast<int>(type), subtype};
                            const auto found = std::find_if(
                                o.events.begin(), o.events.end(),
                                [key](const Object::EventCode &entry) { return entry.key == key; });
                            if (found == o.events.end())
                                o.events.push_back({key, {code}});
                            else
                                found->code.push_back(code);
                        }
                    }
                }
            std::sort(o.events.begin(), o.events.end(),
                      [](const Object::EventCode &left, const Object::EventCode &right) {
                          return left.key < right.key;
                      });
            objects.push_back(std::move(o));
        }
#if REGML_WII || REGML_LOW_MEMORY
        load_chunks.erase("OBJT");
#endif
        for (auto &object : objects) {
            const Object *definition = &object;
            for (std::size_t guard = 0; definition && guard < objects.size(); ++guard) {
                for (const auto &event : definition->events) {
                    object.has_collision_events |= event.key.first == 4;
                    if (event.key.first == 5 && event.key.second >= 0 && event.key.second < 256) {
                        object.has_keyboard_events = true;
                        object.held_key_mask[static_cast<std::size_t>(event.key.second) >> 6] |=
                            std::uint64_t{1} << (event.key.second & 63);
                    } else if (event.key.first == 9 && event.key.second >= 0 && event.key.second < 256) {
                        object.has_keyboard_events = true;
                        object.pressed_key_mask[static_cast<std::size_t>(event.key.second) >> 6] |=
                            std::uint64_t{1} << (event.key.second & 63);
                    }
                    object.has_outside_room_event |= (event.key.first == 7 && event.key.second == 0);
                    object.has_extra_draw_events |= (event.key.first == 8 && event.key.second != 0);
                    object.event_owners.push_back({event.key, static_cast<int>(definition - objects.data())});
                }
                const int parent = definition->parent;
                if (parent >= 0 && static_cast<std::size_t>(parent) < objects.size())
                    objects[static_cast<std::size_t>(parent)].has_children = true;
                definition = parent >= 0 && static_cast<std::size_t>(parent) < objects.size()
                                 ? &objects[static_cast<std::size_t>(parent)]
                                 : nullptr;
            }
            std::stable_sort(object.event_owners.begin(), object.event_owners.end(),
                             [](const Object::EventOwner &left, const Object::EventOwner &right) {
                                 return left.key < right.key;
                             });
            object.event_owners.erase(
                std::unique(object.event_owners.begin(), object.event_owners.end(),
                            [](const Object::EventOwner &left, const Object::EventOwner &right) {
                                return left.key == right.key;
                            }),
                object.event_owners.end());
            auto cache_single_code = [&](int owner_idx, int type, int subtype) -> int {
                if (owner_idx < 0)
                    return -1;
                const auto *ev = find_event(objects[static_cast<std::size_t>(owner_idx)], {type, subtype});
                if (!ev || ev->code.empty())
                    return -1;
                return ev->code.size() == 1 ? ev->code[0] : -2;
            };
            for (int step = 0; step < 3; ++step) {
                const int ow = find_event_owner(object, {3, step});
                object.step_owners[static_cast<std::size_t>(step)] = ow;
                object.step_code[static_cast<std::size_t>(step)] = cache_single_code(ow, 3, step);
            }
            object.draw_owner = find_event_owner(object, {8, 0});
            object.draw_code = cache_single_code(object.draw_owner, 8, 0);
        }
#if REGML_DSI
        std::printf("world: OBJT=%zu, reading ROOM headers...\n", objects.size());
        std::fflush(stdout);
        const auto room_ptrs = [&] {
            const auto hdr = package.read_bytes(ro->data_offset, 4);
            const auto cnt = static_cast<std::size_t>(BinaryView(hdr, ro->data_offset).u32(0));
            if (cnt > 1'000'000 || cnt > (ro->size - 4) / 4)
                throw Error(ErrorKind::malformed, "invalid resource list", ro->data_offset);
            const auto raw = package.read_bytes(ro->data_offset + 4, cnt * 4);
            const BinaryView view(raw, ro->data_offset + 4);
            std::vector<std::size_t> out;
            out.reserve(cnt);
            for (std::size_t i = 0; i < cnt; ++i) {
                const auto ptr = view.u32(i * 4);
                if (ptr < ro->data_offset || ptr >= ro->data_offset + ro->size)
                    throw Error(ErrorKind::malformed, "resource pointer outside chunk", ro->data_offset + 4 + i * 4);
                out.push_back(ptr);
            }
            return out;
        }();
        for (auto p : room_ptrs) {
            if (p + 88 > ro->data_offset + ro->size)
                throw Error(ErrorKind::malformed, "resource record outside chunk", p);
            const auto r_bytes = package.read_bytes(p, 88);
            const BinaryView r(r_bytes, p);
#else
        for (auto p : list(ro->data_offset, *ro)) {
            const auto r = record(p, *ro, 88);
#endif
            Room room;
            room.name = package.string_pointer(r.u32(0));
            room.width = r.i32(8);
            room.height = r.i32(12);
            room.speed = r.i32(16);
            const bool modern_room = (r.u32(36) & (0x10000U | 0x20000U | 0x40000U)) != 0;
            if (modern_room && room.speed == 0)
                room.speed = package.general_info()->game_speed;
            room.color = r.u32(24);
            room.create = r.i32(32);
            code_valid(room.create, p + 32);
            room.persistent = r.u32(20) != 0;
            room.has_layers = modern_room;
            room.source_offset = p;
            if (!std::isfinite(room.speed) || room.speed < 1 || room.speed > 1000 || room.width < 1 ||
                room.height < 1)
                throw Error(ErrorKind::malformed, "invalid room dimensions/speed", p);
#if !REGML_LOW_MEMORY
            load_room_payload(room);
#endif
            rooms.push_back(std::move(room));
        }
        const auto gr = record(ge->data_offset, *ge, ge->size);
        const auto count = gr.u32(128);
        if (count == 0 || count > rooms.size())
            throw Error(ErrorKind::malformed, "invalid room order", ge->data_offset + 128);
        for (std::size_t i = 0; i < count; ++i) {
            const auto id = gr.i32(132 + i * 4);
            if (id < 0 || static_cast<std::size_t>(id) >= rooms.size())
                throw Error(ErrorKind::malformed, "invalid ordered room");
            order.push_back(id);
        }
        // world data is already in structs, so drop the old chunks and save some Wii RAM
        if (!load_chunks.empty())
            std::unordered_map<std::string, std::vector<std::uint8_t>>{}.swap(load_chunks);
    }
    [[gnu::section(".twl.text"), gnu::noinline, gnu::optimize("Os")]]
    void load_room_payload(Room &room) {
        if (room.payload_loaded)
            return;
        room.instances.clear();
        room.layers.clear();
        room.layer_indices.clear();
        room.views.clear();
        room.backgrounds.clear();
        room.tiles.clear();
        const auto *ro = package.find_chunk("ROOM");
        const auto p = room.source_offset;
#if REGML_DSI
        const std::size_t r_len = room.has_layers ? 96 : 88;
        if (p < ro->data_offset || p > ro->data_offset + ro->size || r_len > ro->data_offset + ro->size - p)
            throw Error(ErrorKind::malformed, "resource record outside chunk", p);
        const auto r_buf = package.read_bytes(p, r_len);
        const BinaryView r(r_buf, p);
#else
        const auto r = record(p, *ro, room.has_layers ? 96 : 88);
#endif
        room.views["view_enabled"] = std::int32_t{(r.u32(36) & 1) != 0};
        room.views["view_current"] = std::int32_t{0};
        const auto view_list = list(r.u32(44), *ro);
        const std::string_view fields[] = {"view_visible", "view_xview",   "view_yview",   "view_wview",
                                           "view_hview",   "view_xport",   "view_yport",   "view_wport",
                                           "view_hport",   "view_hborder", "view_vborder", "view_hspeed",
                                           "view_vspeed",  "view_object"};
        for (std::size_t v = 0; v < view_list.size(); ++v) {
            const auto vr = record(view_list[v], *ro, 56);
            for (std::size_t f = 0; f < 14; ++f)
                room.views[std::string(fields[f]) + "[" + std::to_string(v) + "]"] = vr.i32(f * 4);
        }
        room.instances.clear();
        const auto inst_list = list(r.u32(48), *ro);
        room.instances.reserve(inst_list.size());
        for (auto q : inst_list) {
            const auto ir = record(q, *ro, linked.shared_code ? 48 : 40);
            Placement placement;
            placement.x = ir.i32(0);
            placement.y = ir.i32(4);
            placement.object = ir.i32(8);
            placement.id = ir.i32(12);
            placement.create = ir.i32(16);
            placement.sx = regml::bit_cast<float>(ir.u32(20));
            placement.sy = regml::bit_cast<float>(ir.u32(24));
            if (linked.shared_code) {
                placement.image_speed = regml::bit_cast<float>(ir.u32(28));
                placement.image_index = ir.i32(32);
                placement.color = ir.u32(36);
                placement.rotation = regml::bit_cast<float>(ir.u32(40));
                placement.precreate = ir.i32(44);
            } else
                placement.precreate = ir.i32(36);
            if (placement.object < 0 || static_cast<std::size_t>(placement.object) >= objects.size())
                throw Error(ErrorKind::malformed, "invalid placed object", q + 8);
            code_valid(placement.create, q + 16);
            code_valid(placement.precreate, q + 36);
            room.instances.push_back(placement);
        }
        constexpr std::size_t layer_list_offset = 88;
        const bool has_layer_effects =
            package.find_chunk("FEDS") != nullptr || package.find_chunk("FEAT") != nullptr;
        if (room.has_layers && r.u32(layer_list_offset)) {
            FlatMap<int, int> instance_layers;
            for (const auto layer_offset : list(r.u32(layer_list_offset), *ro)) {
#if REGML_DSI
                const std::size_t h_len = has_layer_effects ? 56 : 36;
                if (layer_offset < ro->data_offset || layer_offset > ro->data_offset + ro->size ||
                    h_len > ro->data_offset + ro->size - layer_offset)
                    throw Error(ErrorKind::malformed, "resource record outside chunk", layer_offset);
                const auto h_buf = package.read_bytes(layer_offset, h_len);
                const BinaryView header(h_buf, layer_offset);
#else
                const auto header = record(layer_offset, *ro, has_layer_effects ? 56 : 36);
#endif
                RoomLayer layer;
                layer.name = package.string_pointer(header.u32(0));
                layer.id = static_cast<int>(header.u32(4));
                layer.type = static_cast<int>(header.u32(8));
                layer.depth = header.i32(12);
                layer.x = regml::bit_cast<float>(header.u32(16));
                layer.y = regml::bit_cast<float>(header.u32(20));
                layer.origin_x = layer.type == 1 ? 0.0 : layer.x;
                layer.origin_y = layer.type == 1 ? 0.0 : layer.y;
                layer.hspeed = regml::bit_cast<float>(header.u32(24));
                layer.vspeed = regml::bit_cast<float>(header.u32(28));
                layer.visible = header.u32(32) != 0;
                std::size_t layer_data_offset = layer_offset + 36;
                if (has_layer_effects) {
                    const auto effect_count = header.u32(44);
                    if (effect_count > 4096)
                        throw Error(ErrorKind::malformed, "room layer effect property limit",
                                    layer_offset + 44);
                    layer_data_offset = layer_offset + 48 + static_cast<std::size_t>(effect_count) * 12;
                    if (effect_count)
                        (void)record(layer_offset + 48, *ro, static_cast<std::size_t>(effect_count) * 12);
                }
                if (layer.type == 2) {
                    const auto data = record(layer_data_offset, *ro, 4);
                    const auto count = data.u32(0);
                    if (count > 1'000'000)
                        throw Error(ErrorKind::malformed, "room layer instance limit", layer_data_offset);
                    const auto ids = record(layer_data_offset, *ro, 4 + static_cast<std::size_t>(count) * 4);
                    layer.instances.reserve(count);
                    for (std::size_t i = 0; i < count; ++i) {
                        const int instance_id = static_cast<int>(ids.u32(4 + i * 4));
                        layer.instances.push_back(instance_id);
                        instance_layers[instance_id] = layer.id;
                    }
                } else if (layer.type == 3) {
                    const auto data = record(layer_data_offset, *ro, 8);
                    const auto legacy_tile_list = data.u32(0);
                    const auto sprite_list = data.u32(4);
                    if (legacy_tile_list) {
                        const auto legacy_tiles = list(legacy_tile_list, *ro);
                        for (const auto tile_offset : legacy_tiles) {
                            const auto tile_record = record(tile_offset, *ro, 48);
                            Tile tile;
                            tile.id = tile_record.i32(8);
                            tile.element_id = next_layer_element_id++;
                            tile.x = tile_record.i32(0);
                            tile.y = tile_record.i32(4);
                            tile.source_x = tile_record.i32(12);
                            tile.source_y = tile_record.i32(16);
                            tile.width = tile_record.i32(20);
                            tile.height = tile_record.i32(24);
                            tile.depth = layer.depth;
                            tile.sx = regml::bit_cast<float>(tile_record.u32(36));
                            tile.sy = regml::bit_cast<float>(tile_record.u32(40));
                            tile.color = tile_record.u32(44);
                            tile.layer_id = layer.id;
                            tile.sprite_tile = true;
                            room.tiles.push_back(std::move(tile));
                        }
                    }
                    if (sprite_list) {
                        const auto sprites = list(sprite_list, *ro);
                        layer.sprites.reserve(sprites.size());
                        for (const auto sprite_offset : sprites) {
                            const auto sprite_record = record(sprite_offset, *ro, 44);
                            LayerSprite sprite;
                            sprite.id = next_layer_element_id++;
                            sprite.name = package.string_pointer(sprite_record.u32(0));
                            sprite.sprite = sprite_record.i32(4);
                            sprite.x = sprite_record.i32(8);
                            sprite.y = sprite_record.i32(12);
                            sprite.sx = regml::bit_cast<float>(sprite_record.u32(16));
                            sprite.sy = regml::bit_cast<float>(sprite_record.u32(20));
                            sprite.color = sprite_record.u32(24);
                            sprite.speed = regml::bit_cast<float>(sprite_record.u32(28));
                            sprite.speed_type = sprite_record.i32(32);
                            sprite.frame = regml::bit_cast<float>(sprite_record.u32(36));
                            sprite.rotation = regml::bit_cast<float>(sprite_record.u32(40));
                            layer.sprites.push_back(sprite);
                        }
                    }
                } else if (layer.type == 1) {
                    const auto data = record(layer_data_offset, *ro, 40);
                    LayerBackground background;
                    background.id = next_layer_element_id++;
                    background.visible = data.u32(0) != 0;
                    background.foreground = data.u32(4) != 0;
                    background.sprite = data.i32(8);
                    background.htiled = data.u32(12) != 0;
                    background.vtiled = data.u32(16) != 0;
                    background.stretch = data.u32(20) != 0;
                    background.color = data.u32(24);
                    background.frame = regml::bit_cast<float>(data.u32(28));
                    background.speed = regml::bit_cast<float>(data.u32(32));
                    background.speed_type = data.i32(36);
                    layer.backgrounds.push_back(background);
                } else if (layer.type == 4) {
                    layer.tile_element_id = next_layer_element_id++;
                    const auto tile_header = record(layer_data_offset, *ro, 12);
                    const int tileset = tile_header.i32(0);
                    const auto columns = tile_header.u32(4), rows = tile_header.u32(8);
                    layer.tile_set = tileset;
                    layer.tilemap_width = static_cast<int>(columns);
                    layer.tilemap_height = static_cast<int>(rows);
                    if (const auto default_source = assets.background_tile_source(tileset, 1)) {
                        layer.tile_width = default_source->width;
                        layer.tile_height = default_source->height;
                    }
                    const auto cell_count = static_cast<std::uint64_t>(columns) * rows;
                    if (cell_count > 1'000'000)
                        throw Error(ErrorKind::malformed, "room tilemap cell limit", layer_data_offset);
                    const auto data =
                        record(layer_data_offset, *ro,
                               12 + static_cast<std::size_t>(cell_count) * sizeof(std::uint32_t));
                    for (std::uint32_t y = 0; y < rows; ++y)
                        for (std::uint32_t x = 0; x < columns; ++x) {
                            const auto tile = data.u32(12 + (static_cast<std::size_t>(y) * columns + x) * 4);
                            const auto tile_index = tile & 0x7ffffU;
                            if (tile_index == 0)
                                continue;
                            const auto source = assets.background_tile_source(tileset, tile_index);
                            if (!source)
                                continue;
                            Tile entry;
                            entry.id = tileset;
                            entry.element_id = layer.tile_element_id;
                            entry.cell_x = static_cast<int>(x);
                            entry.cell_y = static_cast<int>(y);
                            entry.tile_data = tile;
                            // Tile coordinates are layer-local; draw_tile() applies the layer
                            // position and origin when it renders the tile.
                            entry.x = static_cast<double>(x) * source->width;
                            entry.y = static_cast<double>(y) * source->height;
                            entry.source_x = source->x;
                            entry.source_y = source->y;
                            entry.width = source->width;
                            entry.height = source->height;
                            if (layer.tile_width == 0 || layer.tile_height == 0) {
                                layer.tile_width = source->width;
                                layer.tile_height = source->height;
                            }
                            entry.depth = layer.depth;
                            entry.layer_id = layer.id;
                            entry.transform = tile & ((1U << 28) | (1U << 29) | (1U << 30));
                            entry.tileset_index = tile_index;
                            entry.modern_tileset = true;
                            room.tiles.push_back(entry);
                        }
                }
                room.layers.push_back(std::move(layer));
                room.layer_indices.try_emplace(room.layers.back().id, room.layers.size() - 1);
            }
            for (auto &placement : room.instances)
                if (const auto found = instance_layers.find(placement.id); found != instance_layers.end())
                    placement.layer = found->second;
        }
        for (auto q : list(r.u32(40), *ro)) {
            const auto b = record(q, *ro, 40);
            if (b.i32(0) && b.i32(8) >= 0)
                room.backgrounds.push_back({b.i32(8), b.i32(12), b.i32(16), b.i32(4) != 0});
        }
        const auto tile_list = list(r.u32(52), *ro);
        if (!room.has_layers)
            room.tiles.clear();
        dsi_er_step = 11;
        if (room.tiles.capacity() < room.tiles.size() + tile_list.size())
            room.tiles.reserve(room.tiles.size() + tile_list.size());
        dsi_er_step = 12;
        bool tiles_sorted_desc = true;
        for (auto q : tile_list) {
            const auto t = record(q, *ro, 48);
            Tile tile;
            tile.id = t.i32(8);
            tile.element_id = next_layer_element_id++;
            tile.x = t.i32(0);
            tile.y = t.i32(4);
            tile.source_x = t.i32(12);
            tile.source_y = t.i32(16);
            tile.width = t.i32(20);
            tile.height = t.i32(24);
            tile.depth = t.i32(28);
            tile.sx = regml::bit_cast<float>(t.u32(36));
            tile.sy = regml::bit_cast<float>(t.u32(40));
            tile.color = t.u32(44);
            if (!room.tiles.empty() && room.tiles.back().depth < tile.depth)
                tiles_sorted_desc = false;
            room.tiles.push_back(tile);
        }
        if (!tiles_sorted_desc) {
            std::stable_sort(room.tiles.begin(), room.tiles.end(),
                             [](const Tile &a, const Tile &b) { return a.depth > b.depth; });
        }
        room.payload_loaded = true;
    }
    InstancePtr make(const Placement &p) {
        if (instances.size() >= 10000)
            throw Error(ErrorKind::vm, "instance limit reached");
        const auto &obj = objects.at(static_cast<std::size_t>(p.object));
        std::int32_t initial_depth = obj.depth;
        if (p.layer >= 0 && current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
            const auto &room = rooms[static_cast<std::size_t>(current_room)];
            if (const auto found = room.layer_indices.find(p.layer); found != room.layer_indices.end())
                initial_depth = room.layers[found->second].depth;
        }
        auto inst = InstancePtr(new Instance());
        inst->id = p.id;
        inst->object = p.object;
        inst->vars.reserve(8);
        const Value nx = narrow_real_to_value(p.x);
        const Value ny = narrow_real_to_value(p.y);
        inst->v_x = nx;
        inst->v_y = ny;
        inst->v_xprevious = nx;
        inst->v_yprevious = ny;
        inst->v_xstart = nx;
        inst->v_ystart = ny;
        inst->v_id = std::int32_t{p.id};
        inst->v_object_index = std::int32_t{p.object};
        inst->v_layer = std::int32_t{p.layer};
        inst->v_sprite_index = std::int32_t{obj.sprite};
        inst->v_mask_index = std::int32_t{obj.mask};
        inst->v_visible = std::int32_t{obj.visible};
        inst->v_persistent = std::int32_t{obj.persistent};
        inst->v_solid = std::int32_t{obj.solid};
        inst->v_depth = initial_depth;
        inst->v_image_index = narrow_real_to_value(p.image_index);
        inst->v_image_speed = narrow_real_to_value(p.image_speed);
        inst->v_image_xscale = narrow_real_to_value(p.sx);
        inst->v_image_yscale = narrow_real_to_value(p.sy);
        inst->v_image_angle = narrow_real_to_value(p.rotation);
        const auto alpha_byte = (p.color >> 24) & 0xffU;
        inst->v_image_alpha = (alpha_byte == 255U) ? Value{std::int32_t{1}}
                            : (alpha_byte == 0U) ? Value{std::int32_t{0}}
                            : Value{static_cast<double>(alpha_byte) / 255.0};
        inst->v_image_blend = static_cast<std::int32_t>(p.color & 0xffffffU);
        inst->v_hspeed = std::int32_t{0};
        inst->v_vspeed = std::int32_t{0};
        inst->v_speed = std::int32_t{0};
        inst->v_direction = std::int32_t{0};
        inst->v_friction = std::int32_t{0};
        inst->v_gravity = std::int32_t{0};
        inst->v_gravity_direction = std::int32_t{270};
        inst->v_path_index = std::int32_t{-1};
        inst->vars["path_position"] = std::int32_t{0};
        inst->vars["path_speed"] = std::int32_t{0};
        instances.push_back(inst);
        inst->spatial_order = instances.size() - 1;
        register_instance_store(inst);
        if (!object_instance_index_dirty && object_instance_indices.size() == objects.size()) {
            const auto index = instances.size() - 1;
            instance_id_indices.try_emplace(inst->id, index);
            if (inst->id < min_instance_id) min_instance_id = inst->id;
            if (inst->id > max_instance_id) max_instance_id = inst->id;
            add_instance_to_object_index(index);
        } else {
            object_instance_index_dirty = true;
        }
        if (spatial_grid_built)
            insert_spatial_instance(*inst);
        return inst;
    }
    struct Bounds {
        double left, right, top, bottom;
        bool valid;
    };
    static inline void fast_sincos_deg(double deg, double &out_cos, double &out_sin) noexcept {
#if REGML_DSI
        float c = 0.0f, s = 0.0f;
        dsi_gpu_sincos_deg(static_cast<float>(deg), c, s);
        out_cos = static_cast<double>(c);
        out_sin = static_cast<double>(s);
#else
        const double rad = deg * (3.141592653589793 / 180.0);
        out_cos = std::cos(rad);
        out_sin = std::sin(rad);
#endif
    }
    static inline double fast_wrap(double x, double period) noexcept {
        if (x >= 0.0 && x < period)
            return x;
        if (x >= period && x < period * 2.0)
            return x - period;
        if (x < 0.0 && x >= -period)
            return x + period;
        return std::fmod(std::fmod(x, period) + period, period);
    }
    static void update_polar_from_velocity(double h, double v, Value &speed_out, Value &dir_out) noexcept {
        if (h == 0.0 && v == 0.0) {
            speed_out = 0.0;
            return;
        }
        if (v == 0.0) {
            speed_out = std::fabs(h);
            dir_out = h > 0.0 ? 0.0 : 180.0;
            return;
        }
        if (h == 0.0) {
            speed_out = std::fabs(v);
            dir_out = v < 0.0 ? 90.0 : 270.0;
            return;
        }
#if REGML_DSI
        const float hf = static_cast<float>(h), vf = static_cast<float>(v);
        speed_out = static_cast<double>(std::sqrt(hf * hf + vf * vf));
        const float deg = std::atan2(-vf, hf) * 57.29577951308232f;
        dir_out = static_cast<double>(deg < 0.0f ? deg + 360.0f : deg);
#else
        speed_out = std::sqrt(h * h + v * v);
        const double deg = std::atan2(-v, h) * (180.0 / 3.141592653589793);
        dir_out = deg < 0.0 ? deg + 360.0 : deg;
#endif
    }
    [[gnu::noinline]] Bounds bounds_cold(const Instance &i, int id, double x, double y, double sx, double sy,
                                         double raw_angle, bool full_sprite) const {
        const auto &s = assets.sprite(id);
        const int left = full_sprite ? 0 : s.left, right = full_sprite ? s.width : s.right + 1,
                  top = full_sprite ? 0 : s.top, bottom = full_sprite ? s.height : s.bottom + 1;
        Bounds out;
        if (raw_angle == 0) {
            const double x1 = x + (left - s.ox) * sx, x2 = x + (right - s.ox) * sx,
                         y1 = y + (top - s.oy) * sy, y2 = y + (bottom - s.oy) * sy;
            out = (sx >= 0 && sy >= 0)
                      ? Bounds{x1, x2, y1, y2, true}
                      : Bounds{std::min(x1, x2), std::max(x1, x2), std::min(y1, y2), std::max(y1, y2), true};
        } else {
            double c = 1.0, sn = 0.0;
            fast_sincos_deg(raw_angle, c, sn);
            out = {INFINITY, -INFINITY, INFINITY, -INFINITY, true};
            for (double px : {double(left - s.ox), double(right - s.ox)})
                for (double py : {double(top - s.oy), double(bottom - s.oy)}) {
                    const double tx = x + px * sx * c + py * sy * sn, ty = y - px * sx * sn + py * sy * c;
                    out.left = std::min(out.left, tx);
                    out.right = std::max(out.right, tx);
                    out.top = std::min(out.top, ty);
                    out.bottom = std::max(out.bottom, ty);
                }
        }
        if (!full_sprite) {
            i.bbox_cache = {out.left, out.right, out.top, out.bottom, x, y, sx, sy, raw_angle, id, out.valid, true};
        }
        return out;
    }
    Bounds bounds(const Instance &i, double x, double y, bool full_sprite = false, int resolved_sprite = -2) const {
        int id = full_sprite ? -1 : (resolved_sprite != -2 ? resolved_sprite : number(i.v_mask_index));
        if (id < 0)
            id = number(i.v_sprite_index);
        if (id < 0)
            return {x, x, y, y, false};
        const double sx = value_number(i.v_image_xscale),
                     sy = value_number(i.v_image_yscale);
        const double raw_angle = value_number(i.v_image_angle);
        if (!full_sprite && i.bbox_cache.populated && i.bbox_cache.sprite_id == id &&
            i.bbox_cache.x == x && i.bbox_cache.y == y &&
            i.bbox_cache.xscale == sx && i.bbox_cache.yscale == sy && i.bbox_cache.angle == raw_angle) {
            return {i.bbox_cache.left, i.bbox_cache.right, i.bbox_cache.top, i.bbox_cache.bottom, i.bbox_cache.valid_box};
        }
        return bounds_cold(i, id, x, y, sx, sy, raw_angle, full_sprite);
    }
    Bounds bounds(const Instance &i, int resolved_sprite = -2) const {
        return bounds(i, value_number(i.v_x),
                      value_number(i.v_y), false, resolved_sprite);
    }
    int collision_sprite(const Instance &i) const {
        const int mask = number(i.v_mask_index);
        return mask >= 0 ? mask : number(i.v_sprite_index);
    }
    struct CollisionMask {
        const GameAssets::Sprite *sprite = nullptr;
        std::span<const std::uint8_t> pixels;
        std::size_t stride = 0;
        double x = 0, y = 0, sx = 1, sy = 1, inv_sx = 1, inv_sy = 1, c = 1, sn = 0;
    };
    CollisionMask collision_mask(const Instance &i, double x, double y) const {
        CollisionMask mask;
        const int id = collision_sprite(i);
        if (id < 0)
            return mask;
        const auto &sprite = assets.sprite(id);
        const double sx = value_number(i.v_image_xscale),
                     sy = value_number(i.v_image_yscale);
        if (sx == 0 || sy == 0)
            return mask;
        const double raw_angle = value_number(i.v_image_angle);
        mask.sprite = &sprite;
        mask.x = x;
        mask.y = y;
        mask.sx = sx;
        mask.sy = sy;
        mask.inv_sx = 1.0 / sx;
        mask.inv_sy = 1.0 / sy;
        if (raw_angle == 0.0) {
            mask.c = 1.0;
            mask.sn = 0.0;
        } else {
            fast_sincos_deg(raw_angle, mask.c, mask.sn);
        }
        if (sprite.precise && sprite.mask_count != 0) {
            const double frame = value_number(i.v_image_index);
            const auto count = static_cast<double>(sprite.mask_count);
            const auto index =
                static_cast<std::size_t>(fast_wrap(std::floor(frame), count));
            mask.pixels = assets.mask_frame(id, index);
            mask.stride = (static_cast<std::size_t>(sprite.width) + 7) / 8;
        }
        return mask;
    }
    static bool mask_contains(const CollisionMask &mask, double world_x, double world_y) {
        if (!mask.sprite)
            return false;
        const auto &sprite = *mask.sprite;
        const double dx = world_x - mask.x, dy = world_y - mask.y;
        const int px = static_cast<int>(std::floor(
            (mask.sn == 0.0 ? dx : (dx * mask.c - dy * mask.sn)) * mask.inv_sx + sprite.ox));
        const int py = static_cast<int>(std::floor(
            (mask.sn == 0.0 ? dy : (dx * mask.sn + dy * mask.c)) * mask.inv_sy + sprite.oy));
        if (px < sprite.left || px > sprite.right || py < sprite.top || py > sprite.bottom || px < 0 ||
            py < 0 || px >= sprite.width || py >= sprite.height)
            return false;
        if (mask.pixels.empty())
            return true;
        const auto byte =
            mask.pixels[static_cast<std::size_t>(py) * mask.stride + static_cast<std::size_t>(px) / 8];
        return (byte & (0x80U >> (px & 7))) != 0;
    }
    bool collides(const Instance &a, double x, double y, const Instance &b) const {
        const auto first = bounds(a, x, y), second = bounds(b);
        if (!first.valid || !second.valid || first.left >= second.right || first.right <= second.left ||
            first.top >= second.bottom || first.bottom <= second.top)
            return false;
        if (!assets.sprite(collision_sprite(a)).precise && !assets.sprite(collision_sprite(b)).precise)
            return true;
        const double bx = value_number(b.v_x),
                     by = value_number(b.v_y);
        const auto first_mask = collision_mask(a, x, y), second_mask = collision_mask(b, bx, by);
        const int left = static_cast<int>(std::floor(std::max(first.left, second.left))),
                  right = static_cast<int>(std::ceil(std::min(first.right, second.right))),
                  top = static_cast<int>(std::floor(std::max(first.top, second.top))),
                  bottom = static_cast<int>(std::ceil(std::min(first.bottom, second.bottom)));
        for (int py = top; py < bottom; ++py)
            for (int px = left; px < right; ++px)
                if (mask_contains(first_mask, px + 0.5, py + 0.5) &&
                    mask_contains(second_mask, px + 0.5, py + 0.5))
                    return true;
        return false;
    }
    static std::uint64_t collision_cell_key(std::int32_t x, std::int32_t y) noexcept {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
               static_cast<std::uint32_t>(y);
    }
    static bool collision_cell_coordinate(double coordinate, std::int32_t &cell) noexcept {
        const double value = std::floor(coordinate * (1.0 / 64.0));
        if (!std::isfinite(value) || value < std::numeric_limits<std::int32_t>::min() ||
            value > std::numeric_limits<std::int32_t>::max())
            return false;
        cell = static_cast<std::int32_t>(value);
        return true;
    }
    static bool collision_cell_range(const Bounds &box,
                                     std::int32_t &left,
                                     std::int32_t &right,
                                     std::int32_t &top,
                                     std::int32_t &bottom) noexcept {
        return collision_cell_coordinate(box.left, left) && collision_cell_coordinate(box.right, right) &&
               collision_cell_coordinate(box.top, top) && collision_cell_coordinate(box.bottom, bottom);
    }
    static bool collision_cell_count(std::int32_t left,
                                     std::int32_t right,
                                     std::int32_t top,
                                     std::int32_t bottom,
                                     std::size_t &count) noexcept {
        constexpr std::size_t max_cells = 256;
        const auto columns = static_cast<std::int64_t>(right) - left + 1;
        const auto rows = static_cast<std::int64_t>(bottom) - top + 1;
        if (columns <= 0 || rows <= 0 || columns > static_cast<std::int64_t>(max_cells) ||
            rows > static_cast<std::int64_t>(max_cells) ||
            columns * rows > static_cast<std::int64_t>(max_cells))
            return false;
        count = static_cast<std::size_t>(columns * rows);
        return true;
    }
#if REGML_DSI
    [[gnu::section(".twl"), gnu::optimize("Os")]]
#endif
    void remove_spatial_instance(Instance &instance) {
        for (const auto &membership : instance.spatial_cells) {
            const auto found = spatial_grid.find(membership.cell);
            if (found == spatial_grid.end())
                continue;
            auto &bucket = found->second;
            std::size_t slot = membership.slot;
            if (slot >= bucket.size() || bucket[slot] != &instance) {
                const auto entry = std::find(bucket.begin(), bucket.end(), &instance);
                if (entry == bucket.end())
                    continue;
                slot = static_cast<std::size_t>(entry - bucket.begin());
            }
            const auto last = bucket.size() - 1;
            if (slot != last) {
                auto *moved = bucket[last];
                bucket[slot] = moved;
                for (auto &moved_membership : moved->spatial_cells)
                    if (moved_membership.cell == membership.cell) {
                        moved_membership.slot = slot;
                        break;
                    }
            }
            bucket.pop_back();
            if (bucket.empty())
                spatial_grid.erase(found);
        }
        instance.spatial_cells.clear();
        if (instance.spatial_large) {
            const auto found =
                std::find(spatial_large_instances.begin(), spatial_large_instances.end(), &instance);
            if (found != spatial_large_instances.end())
                spatial_large_instances.erase(found);
            instance.spatial_large = false;
        }
    }
#if REGML_DSI
    [[gnu::section(".twl"), gnu::optimize("Os")]]
#endif
    void insert_spatial_instance(Instance &instance) {
        instance.spatial_cells.clear();
        instance.spatial_large = false;
        instance.spatial_has_range = false;
        if (!instance.alive)
            return;
        const int sprite = collision_sprite(instance);
        if (sprite < 0)
            return;
        if (!assets.sprite_exists(sprite)) {
            instance.spatial_large = true;
            spatial_large_instances.push_back(&instance);
            return;
        }
        const auto box = bounds(instance, sprite);
        if (!box.valid)
            return;
        std::int32_t left = 0, right = 0, top = 0, bottom = 0;
        std::size_t cell_count = 0;
        if (!collision_cell_range(box, left, right, top, bottom) ||
            !collision_cell_count(left, right, top, bottom, cell_count)) {
            instance.spatial_large = true;
            spatial_large_instances.push_back(&instance);
            return;
        }
        instance.spatial_has_range = true;
        instance.spatial_sprite = sprite;
        instance.spatial_l = left;
        instance.spatial_r = right;
        instance.spatial_t = top;
        instance.spatial_b = bottom;
        instance.spatial_cells.reserve(cell_count);
        for (std::int64_t y = top; y <= bottom; ++y)
            for (std::int64_t x = left; x <= right; ++x) {
                const auto cell =
                    collision_cell_key(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y));
                auto &bucket = spatial_grid[cell];
                instance.spatial_cells.push_back({cell, bucket.size()});
                bucket.push_back(&instance);
            }
    }
    void update_spatial_instance(Instance &instance) {
#if REGML_DSI
        dsi_update_spatial_instance_twl(instance);
#else
        remove_spatial_instance(instance);
        insert_spatial_instance(instance);
#endif
    }
#if REGML_DSI
    [[gnu::section(".twl"), gnu::optimize("Os")]]
#endif
    void rebuild_spatial_grid() {
        spatial_grid_built = false;
        spatial_grid.clear();
        spatial_large_instances.clear();
        spatial_query_candidates.clear();
        for (std::size_t index = 0; index < instances.size(); ++index) {
            auto &instance = *instances[index];
            instance.spatial_cells.clear();
            instance.spatial_large = false;
            instance.spatial_order = index;
            instance.spatial_query_generation = 0;
        }
        for (const auto &instance : instances)
            insert_spatial_instance(*instance);
        spatial_grid_built = true;
    }
    bool collect_spatial_candidates(const Bounds &box, const Bounds *additional_box = nullptr) {
        spatial_query_candidates.clear();
        if (gmrt_project || instances.size() < 48)
            return false;
        if (!spatial_grid_built)
            rebuild_spatial_grid();
        if (++spatial_query_generation == 0) {
            for (const auto &instance : instances)
                instance->spatial_query_generation = 0;
            ++spatial_query_generation;
        }
        const auto add_candidate = [&](Instance *instance) {
            if (instance->spatial_query_generation != spatial_query_generation) {
                instance->spatial_query_generation = spatial_query_generation;
                spatial_query_candidates.push_back(instance);
            }
        };
        const auto append_box = [&](const Bounds &query) {
            if (!query.valid)
                return true;
            std::int32_t left = 0, right = 0, top = 0, bottom = 0;
            std::size_t cell_count = 0;
            if (!collision_cell_range(query, left, right, top, bottom) ||
                !collision_cell_count(left, right, top, bottom, cell_count))
                return false;
            (void)cell_count;
            for (auto *instance : spatial_large_instances)
                add_candidate(instance);
            for (std::int64_t y = top; y <= bottom; ++y)
                for (std::int64_t x = left; x <= right; ++x) {
                    const auto key =
                        collision_cell_key(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y));
                    const auto found = spatial_grid.find(key);
                    if (found != spatial_grid.end())
                        for (auto *instance : found->second)
                            add_candidate(instance);
                }
            return true;
        };
        if (!append_box(box) || (additional_box && !append_box(*additional_box)))
            return false;
        std::sort(spatial_query_candidates.begin(), spatial_query_candidates.end(),
                  [](const Instance *left, const Instance *right) {
                      return left->spatial_order < right->spatial_order;
                  });
        return true;
    }
    static bool spatial_geometry_variable(std::string_view name) noexcept {
        return name == "x" || name == "y" || name == "sprite_index" || name == "mask_index" ||
               name == "image_xscale" || name == "image_yscale" || name == "image_angle";
    }
    [[gnu::noinline]] Value *lookup_or_create_store_var_slow(std::uint32_t symbol_id,
                                                             VariableStore *store,
                                                             Instance *inst,
                                                             bool create,
                                                             bool check_engine) {
        if (symbol_id >= linked.variables.size())
            return nullptr;
        if (inst && symbol_id < var_meta_.size()) {
            const auto bf = var_meta_[symbol_id].builtin_field;
            if (bf != BuiltinField::none)
                return inst->builtin_by_id(bf);
        }
        const bool is_global = (!inst && store == &globals);
        const auto name = linked.variables[symbol_id].name;
        Value *value = nullptr;
        const auto it = store->find(name);
        if (it != store->end()) {
            value = &it->second;
        } else if (create) {
            value = &store->try_emplace(name).first->second;
        }
        if (value) {
            if (is_global) {
                const auto ggen = globals.generation();
                if (global_var_ptrs_gen_ != ggen || global_var_ptrs_.size() != linked.variables.size()) {
                    global_var_ptrs_.assign(linked.variables.size(), nullptr);
                    global_var_ptrs_gen_ = ggen;
                }
                global_var_ptrs_[symbol_id] = value;
            } else if (inst) {
                const auto new_tag = store->generation() ^ (check_engine ? (engine.generation() * 0x9e3779b1U) : 0U);
                inst->symbol_cache.insert(symbol_id, new_tag, value);
            }
        }
        return value;
    }
#if REGML_DSI
    [[gnu::section(".itcm"), gnu::noinline, gnu::target("arm")]]
#endif
    [[nodiscard]] Value *lookup_or_create_store_var(std::uint32_t symbol_id,
                                                   VariableStore *store,
                                                   Instance *inst,
                                                   bool create,
                                                   bool check_engine) {
        if (!inst && store == &globals) {
            if (global_var_ptrs_gen_ == globals.generation() && symbol_id < global_var_ptrs_.size()) {
                if (Value *cached = global_var_ptrs_[symbol_id])
                    return cached;
            }
        } else if (inst) {
            const auto cache_tag = store->generation() ^ (check_engine ? (engine.generation() * 0x9e3779b1U) : 0U);
            if (Value *cached = inst->symbol_cache.find(symbol_id, cache_tag, true))
                return cached;
        }
        return lookup_or_create_store_var_slow(symbol_id, store, inst, create, check_engine);
    }
    [[gnu::noinline]] Value *lookup_engine_var_slow(std::uint32_t symbol_id, bool create) {
        if (symbol_id >= linked.variables.size())
            return nullptr;
        const auto name = linked.variables[symbol_id].name;
        Value *value = nullptr;
        const auto it = engine.find(name);
        if (it != engine.end()) {
            value = &it->second;
        } else if (create) {
            value = &engine.emplace(name, Value{}).first->second;
        }
        if (value) {
            const auto new_egen = engine.generation();
            if (engine_var_ptrs_gen_ != new_egen || engine_var_ptrs_.size() != linked.variables.size()) {
                engine_var_ptrs_.assign(linked.variables.size(), nullptr);
                engine_var_ptrs_gen_ = new_egen;
            }
            engine_var_ptrs_[symbol_id] = value;
        }
        return value;
    }
#if REGML_DSI
    [[gnu::section(".itcm"), gnu::noinline, gnu::target("arm")]]
#endif
    [[nodiscard]] Value *lookup_engine_var(std::uint32_t symbol_id, bool create) {
        if (engine_var_ptrs_gen_ == engine.generation() && symbol_id < engine_var_ptrs_.size()) {
            if (Value *cached = engine_var_ptrs_[symbol_id])
                return cached;
        }
        return lookup_engine_var_slow(symbol_id, create);
    }
#if REGML_DSI
    struct DsiAotCallEnv {
        Impl *impl;
        const Program *program;
        const ProgramExecMeta *meta;
        VmScratch *scratch;
        InstancePtr self_cur;
        InstancePtr other_cur;
        int code;
        std::size_t saved_env_count;
        const aot::AotHostTable *host = nullptr;
    };

    struct DsiVarMissCacheEntry {
        const VariableStore *store = nullptr;
        std::uint32_t symbol = Instruction::no_symbol;
        std::uint32_t store_size = 0;
        std::uint32_t store_gen = 0;
        std::uint32_t death_epoch = 0;
        std::int32_t def_val = 0;
    };
    static constexpr std::size_t kDsiVarMissCacheSize = 16;
    std::array<DsiVarMissCacheEntry, kDsiVarMissCacheSize> var_miss_cache_{};

    [[gnu::section(".twl.text"), gnu::noinline, gnu::optimize("Os")]]
    static bool dsi_try_sprite_prop(Impl *impl, const Instance *inst,
                                    std::string_view name, std::uint64_t *out) noexcept {
        if (!inst) return false;
        const bool is_w = (name == "sprite_width");
        const bool is_h = !is_w && (name == "sprite_height");
        const bool is_xo = !is_w && !is_h && (name == "sprite_xoffset");
        const bool is_yo = !is_w && !is_h && !is_xo && (name == "sprite_yoffset");
        const bool is_in = !is_w && !is_h && !is_xo && !is_yo && (name == "image_number");
        if (!is_w && !is_h && !is_xo && !is_yo && !is_in) return false;
        const int id = number(inst->v_sprite_index);
        double res = 0.0;
        if (impl->assets.sprite_exists(id)) {
            const auto &spr = impl->assets.sprite(id);
            if (is_w) res = static_cast<double>(spr.width) * value_number(inst->v_image_xscale);
            else if (is_h) res = static_cast<double>(spr.height) * value_number(inst->v_image_yscale);
            else if (is_xo) res = static_cast<double>(spr.ox) * value_number(inst->v_image_xscale);
            else if (is_yo) res = static_cast<double>(spr.oy) * value_number(inst->v_image_yscale);
            else res = static_cast<double>(spr.frames.size());
        }
        new (out) Value(narrow_real_to_value(res));
        return true;
    }

    [[gnu::section(".twl.text"), gnu::noinline, gnu::optimize("Os")]]
    static void dsi_emit_missing_target(std::string_view name, std::uint64_t *out) noexcept {
        Value mv = missing_target_builtin_default(name);
        if (mv.is_monostate()) {
            const std::int32_t def = (name.starts_with("u_") || name.starts_with("tex_")) ? -1 : 0;
            *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(def);
        } else {
            new (out) Value(std::move(mv));
        }
    }

    [[gnu::section(".twl"), gnu::noinline, gnu::cold, gnu::optimize("Os")]]
    static int dsi_aot_get_var_slow(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                    std::uint64_t *out) noexcept {
        try {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const auto &ins = e.program->instructions[insn_idx];
            const auto sym = ins.symbol_id;
            if (sym == Instruction::no_symbol || sym >= e.impl->linked.variables.size())
                return 0;
            const auto scope = regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
            const auto &name = e.impl->linked.variables[sym].name;
            if (name == "instance_count") {
                *out = (std::uint64_t{0xFFF80001u} << 32) |
                       static_cast<std::uint32_t>(static_cast<std::int32_t>(e.impl->instances.size()));
                return 1;
            }
            const bool is_bltn_op = (ins.opcode() == Opcode::push_builtin);
            if (scope == -7) {
                const auto it = e.scratch->locals.find(name);
                if (it == e.scratch->locals.end()) {
                    *out = Value::kNanBoxPrefix | Value::kTagImm | Value::kImmInt32Subtag;
                    return 1;
                }
                const std::uint64_t raw = *reinterpret_cast<const std::uint64_t *>(&it->second);
                if (static_cast<std::uint32_t>(raw >> 32) < 0xFFF90000u) *out = raw;
                else new (out) Value(it->second);
                return 1;
            }
            VariableStore *store = &e.impl->engine;
            Instance *inst = nullptr;
            bool cache_ok = true;
            if (scope == -5) {
                store = &e.impl->globals;
            } else if (scope == -1 || scope == -6) {
                if (e.self_cur) { inst = e.self_cur.get(); store = &inst->vars; }
                else if (is_bltn_op) { store = &e.impl->engine; }
                else { store = &e.impl->globals; }
            } else if (scope == -2) {
                if (!e.other_cur) { dsi_emit_missing_target(name, out); return 1; }
                inst = e.other_cur.get();
                store = &inst->vars;
            } else if (scope == -4) {
                dsi_emit_missing_target(name, out);
                return 1;
            } else if (scope >= 0 || scope == -3) {
                cache_ok = false;
                e.impl->visit_target_candidates(scope, [&](const InstancePtr &t) {
                    if (t->alive && !t->deactivated) {
                        inst = t.get();
                        return true;
                    }
                    return false;
                });
                if (!inst) {
                    dsi_emit_missing_target(name, out);
                    return 1;
                }
                store = &inst->vars;
            }
            if (inst && dsi_try_sprite_prop(e.impl, inst, name, out))
                return 1;
            Value *found = e.impl->lookup_or_create_store_var(sym, store, inst, false, inst != nullptr);
            if (!found && is_bltn_op && inst && store != &e.impl->engine) {
                const auto eit = e.impl->engine.find(name);
                if (eit != e.impl->engine.end()) {
                    const std::uint64_t raw = *reinterpret_cast<const std::uint64_t *>(&eit->second);
                    if (static_cast<std::uint32_t>(raw >> 32) < 0xFFF90000u) *out = raw;
                    else new (out) Value(eit->second);
                    return 1;
                }
            }
            if (found && cache_ok) {
                e.scratch->variable_cache[sym & VmScratch::kVarCacheMask] = {
                    store, found, sym, e.scratch->variable_cache_generation,
                    e.impl->engine.generation(), store->generation()};
            }
            if (!found) {
                const std::int32_t def = (name.starts_with("u_") || name.starts_with("tex_")) ? -1 : 0;
                if (cache_ok && !(is_bltn_op && inst)) {
                    e.impl->var_miss_cache_[sym & (kDsiVarMissCacheSize - 1)] = {
                        store, sym, static_cast<std::uint32_t>(store->size()),
                        store->generation(), e.impl->store_death_epoch, def};
                }
                *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(def);
            } else {
                const std::uint64_t raw = *reinterpret_cast<const std::uint64_t *>(found);
                if (static_cast<std::uint32_t>(raw >> 32) < 0xFFF90000u)
                    *out = raw;
                else
                    new (out) Value(*found);
            }
            return 1;
        } catch (...) {
            return 0;
        }
    }

    [[gnu::section(".itcm"), gnu::target("arm"), gnu::noinline]]
    static int dsi_aot_get_var_itcm(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                    std::uint64_t *out) noexcept {
        const auto &ins = static_cast<const Instruction *>(ctx->insns)[insn_idx];
        const auto sym = ins.symbol_id;
        const auto scope = static_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
        VariableStore *store;
        if (scope == -1 || scope == -6) {
            if (!ctx->self_store)
                return dsi_aot_get_var_slow(ctx, insn_idx, out);
            store = static_cast<VariableStore *>(const_cast<void *>(ctx->self_store));
        } else if (scope == -5) {
            store = static_cast<VariableStore *>(const_cast<void *>(ctx->global_store));
        } else if (scope == -2) {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            if (!e.other_cur)
                return dsi_aot_get_var_slow(ctx, insn_idx, out);
            store = &e.other_cur.get()->vars;
        } else {
            // pos scopes r objects/ids... do not dump them into engine or every battle box becomes (5,5)-(0,0)
            return dsi_aot_get_var_slow(ctx, insn_idx, out);
        }
        auto *vc_base = const_cast<VmScratch::VariableCacheEntry *>(
            static_cast<const VmScratch::VariableCacheEntry *>(ctx->var_cache));
        const auto &vc = vc_base[sym & VmScratch::kVarCacheMask];
        if (vc.store == store && vc.symbol == sym &&
            vc.generation == ctx->var_cache_gen &&
            vc.engine_size == *ctx->engine_gen_ptr &&
            vc.store_generation == store->generation()) {
            const std::uint64_t raw = *reinterpret_cast<const std::uint64_t *>(vc.value);
            if (static_cast<std::uint32_t>(raw >> 32) < 0xFFF90000u) {
                *out = raw;
                return 1;
            }
            new (out) Value(*vc.value);
            return 1;
        }
        auto *impl = static_cast<DsiAotCallEnv *>(ctx->env)->impl;
        const auto &mc = impl->var_miss_cache_[sym & (kDsiVarMissCacheSize - 1)];
        if (mc.store == store && mc.symbol == sym &&
            mc.death_epoch == impl->store_death_epoch &&
            mc.store_size == static_cast<std::uint32_t>(store->size()) &&
            mc.store_gen == store->generation()) {
            *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(mc.def_val);
            return 1;
        }
        return dsi_aot_get_var_slow(ctx, insn_idx, out);
    }

    [[gnu::section(".twl"), gnu::noinline, gnu::cold, gnu::optimize("Os")]]
    static int dsi_aot_set_var_slow(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                    const std::uint64_t *in) noexcept {
        try {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const auto &ins = e.program->instructions[insn_idx];
            const auto sym = ins.symbol_id;
            if (sym == Instruction::no_symbol || sym >= e.impl->linked.variables.size())
                return 0;
            const auto scope = regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
            const auto &sym_info = e.impl->linked.variables[sym];
            const auto &name = sym_info.name;
            auto apply_inst_write = [&](Instance *target) {
                Value *sp = e.impl->lookup_or_create_store_var(sym, &target->vars, target, true, true);
                if (!sp) return;
                const std::uint64_t in_raw = *in;
                const std::uint64_t dst_raw = *reinterpret_cast<const std::uint64_t *>(sp);
                if (static_cast<std::uint32_t>(in_raw >> 32) < 0xFFF90000u &&
                    static_cast<std::uint32_t>(dst_raw >> 32) < 0xFFF90000u) {
                    *reinterpret_cast<std::uint64_t *>(sp) = in_raw;
                } else {
                    *sp = *reinterpret_cast<const Value *>(in);
                }
                if (sym_info.write_side_effect) {
                    if (name == "speed" || name == "direction") {
                        double c = 1.0, s = 0.0;
                        fast_sincos_deg(value_number(target->v_direction), c, s);
                        const double spd = value_number(target->v_speed);
                        target->v_hspeed = spd * c;
                        target->v_vspeed = -spd * s;
                    } else if (name == "hspeed" || name == "vspeed") {
                        const double h = value_number(target->v_hspeed);
                        const double v = value_number(target->v_vspeed);
                        update_polar_from_velocity(h, v, target->v_speed, target->v_direction);
                    }
                    e.impl->note_instance_geometry_write_inst(target, name);
                }
            };
            if (scope == -4) return 1;
            if (scope >= 0 || scope == -3) {
                e.impl->visit_target_candidates(scope, [&](const InstancePtr &target) {
                    if (target->alive && !target->deactivated) {
                        apply_inst_write(target.get());
                        return scope >= 100000;
                    }
                    return false;
                });
                return 1;
            }
            VariableStore *store = &e.impl->engine;
            Instance *inst = nullptr;
            if (scope == -1 || scope == -6) {
                if (e.self_cur) { inst = e.self_cur.get(); store = &inst->vars; }
                else if (ins.opcode() == Opcode::pop && scope == -1) { store = &e.impl->globals; }
            } else if (scope == -5) {
                store = &e.impl->globals;
            } else if (scope == -2) {
                if (!e.other_cur) return 1;
                inst = e.other_cur.get();
                store = &inst->vars;
            } else if (scope == -7) {
                store = &e.scratch->locals;
            }
            Value *slot_ptr = nullptr;
            if (store != &e.scratch->locals) {
                auto &vc = e.scratch->variable_cache[sym & VmScratch::kVarCacheMask];
                if (vc.store == store && vc.symbol == sym &&
                    vc.generation == e.scratch->variable_cache_generation &&
                    vc.engine_size == e.impl->engine.generation() &&
                    vc.store_generation == store->generation()) {
                    slot_ptr = vc.value;
                } else {
                    slot_ptr = e.impl->lookup_or_create_store_var(sym, store, inst, true, inst != nullptr);
                    if (slot_ptr)
                        vc = {store, slot_ptr, sym, e.scratch->variable_cache_generation,
                              e.impl->engine.generation(), store->generation()};
                }
            } else {
                slot_ptr = &(*store)[e.impl->linked.variables[sym].name];
            }
            if (!slot_ptr)
                return 0;
            const std::uint64_t in_raw = *in;
            const std::uint64_t dst_raw = *reinterpret_cast<const std::uint64_t *>(slot_ptr);
            if (static_cast<std::uint32_t>(in_raw >> 32) < 0xFFF90000u &&
                static_cast<std::uint32_t>(dst_raw >> 32) < 0xFFF90000u) {
                *reinterpret_cast<std::uint64_t *>(slot_ptr) = in_raw;
            } else {
                *slot_ptr = *reinterpret_cast<const Value *>(in);
            }
            if (store == &e.impl->engine) {
                if (e.impl->linked.variables[sym].name == "room")
                    e.impl->pending_room = number(*reinterpret_cast<const Value *>(in));
            } else if (inst && e.impl->linked.variables[sym].write_side_effect) {
                const auto &name = e.impl->linked.variables[sym].name;
                if (name == "speed" || name == "direction") {
                    double c = 1.0, s = 0.0;
                    fast_sincos_deg(value_number(inst->v_direction), c, s);
                    const double spd = value_number(inst->v_speed);
                    inst->v_hspeed = spd * c;
                    inst->v_vspeed = -spd * s;
                } else if (name == "hspeed" || name == "vspeed") {
                    const double h = value_number(inst->v_hspeed);
                    const double v = value_number(inst->v_vspeed);
                    update_polar_from_velocity(h, v, inst->v_speed, inst->v_direction);
                }
                e.impl->note_instance_geometry_write_inst(inst, name);
            }
            return 1;
        } catch (...) {
            return 0;
        }
    }

    [[gnu::section(".itcm"), gnu::target("arm"), gnu::noinline]]
    static int dsi_aot_set_var_itcm(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                    const std::uint64_t *in) noexcept {
        auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
        const auto &ins = e.program->instructions[insn_idx];
        const auto sym = ins.symbol_id;
        const auto scope = static_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
        VariableStore *store = &e.impl->engine;
        Instance *inst = nullptr;
        if (scope == -1 || scope == -6) {
            if (!e.self_cur) return dsi_aot_set_var_slow(ctx, insn_idx, in);
            inst = e.self_cur.get();
            store = &inst->vars;
        } else if (scope == -5) {
            store = &e.impl->globals;
        } else if (scope == -2) {
            if (!e.other_cur) return 1;
            inst = e.other_cur.get();
            store = &inst->vars;
        } else {
            return dsi_aot_set_var_slow(ctx, insn_idx, in);
        }
        if (store == &e.impl->engine)
            return dsi_aot_set_var_slow(ctx, insn_idx, in);
        auto &vc = e.scratch->variable_cache[sym & VmScratch::kVarCacheMask];
        if (vc.store == store && vc.symbol == sym &&
            vc.generation == e.scratch->variable_cache_generation &&
            vc.engine_size == e.impl->engine.generation() &&
            vc.store_generation == store->generation()) {
            if (inst && e.impl->linked.variables[sym].write_side_effect)
                return dsi_aot_set_var_slow(ctx, insn_idx, in);
            Value *slot_ptr = vc.value;
            const std::uint64_t in_raw = *in;
            const std::uint64_t dst_raw = *reinterpret_cast<const std::uint64_t *>(slot_ptr);
            if (static_cast<std::uint32_t>(in_raw >> 32) < 0xFFF90000u &&
                static_cast<std::uint32_t>(dst_raw >> 32) < 0xFFF90000u) {
                *reinterpret_cast<std::uint64_t *>(slot_ptr) = in_raw;
                return 1;
            }
        }
        return dsi_aot_set_var_slow(ctx, insn_idx, in);
    }

    [[gnu::section(".twl"), gnu::noinline, gnu::cold, gnu::optimize("Os")]]
    static int dsi_aot_binop_val_slow(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                      const std::uint64_t *a, const std::uint64_t *b,
                                      std::uint64_t *out) noexcept {
        try {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const auto op = e.program->instructions[insn_idx].opcode();
            const std::uint32_t ha = static_cast<std::uint32_t>((*a) >> 32);
            const std::uint32_t hb = static_cast<std::uint32_t>((*b) >> 32);
            Value left(*reinterpret_cast<const Value *>(a));
            Value right(*reinterpret_cast<const Value *>(b));
            if (ha >= 0xFFF90000u) {
                reinterpret_cast<Value *>(const_cast<std::uint64_t *>(a))->~Value();
                new (const_cast<std::uint64_t *>(a)) Value();
            }
            if (hb >= 0xFFF90000u) {
                reinterpret_cast<Value *>(const_cast<std::uint64_t *>(b))->~Value();
                new (const_cast<std::uint64_t *>(b)) Value();
            }
            Value res;
            if (op == Opcode::add && (left.is_string() || right.is_string())) {
                std::string s = left.is_string() ? std::string(value_string_view(left)) : std::to_string(value_number(left));
                s += right.is_string() ? std::string(value_string_view(right)) : std::to_string(value_number(right));
                res = Value(std::move(s));
            } else {
                const double da = value_number(left);
                const double db = value_number(right);
                switch (op) {
                case Opcode::add: res = narrow_real_to_value(da + db); break;
                case Opcode::sub: res = narrow_real_to_value(da - db); break;
                case Opcode::mul: res = narrow_real_to_value(da * db); break;
                case Opcode::div: res = narrow_real_to_value(db == 0.0 ? 0.0 : da / db); break;
                case Opcode::rem:
                    if (db == 0.0) return 0;
                    res = narrow_real_to_value(std::trunc(da / db));
                    break;
                case Opcode::mod:
                    if (db == 0.0) return 0;
                    res = narrow_real_to_value(std::fmod(da, db));
                    break;
                case Opcode::bit_and: res = Value(static_cast<std::int32_t>(number(left) & number(right))); break;
                case Opcode::bit_or: res = Value(static_cast<std::int32_t>(number(left) | number(right))); break;
                case Opcode::bit_xor: res = Value(static_cast<std::int32_t>(number(left) ^ number(right))); break;
                case Opcode::shl:
                    res = Value(regml::bit_cast<std::int32_t>(
                        static_cast<std::uint32_t>(number(left)) << (static_cast<unsigned>(number(right)) & 31)));
                    break;
                case Opcode::shr:
                    res = Value(static_cast<std::int32_t>(number(left) >> (static_cast<unsigned>(number(right)) & 31)));
                    break;
                default: return 0;
                }
            }
            new (out) Value(std::move(res));
            return 1;
        } catch (...) {
            return 0;
        }
    }

    [[gnu::section(".itcm"), gnu::target("arm"), gnu::noinline]]
    static int dsi_aot_binop_val_itcm(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                      const std::uint64_t *a, const std::uint64_t *b,
                                      std::uint64_t *out) noexcept {
        const std::uint64_t ra = *a;
        const std::uint64_t rb = *b;
        const std::uint32_t ha = static_cast<std::uint32_t>(ra >> 32);
        const std::uint32_t hb = static_cast<std::uint32_t>(rb >> 32);
        if (ha == 0xFFF80001u && hb == 0xFFF80001u) {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const auto op = e.program->instructions[insn_idx].opcode();
            const std::int32_t ia = static_cast<std::int32_t>(ra);
            const std::int32_t ib = static_cast<std::int32_t>(rb);
            std::int32_t ri = 0;
            switch (op) {
            case Opcode::add:
                if (__builtin_add_overflow(ia, ib, &ri)) [[unlikely]]
                    return dsi_aot_binop_val_slow(ctx, insn_idx, a, b, out);
                break;
            case Opcode::sub:
                if (__builtin_sub_overflow(ia, ib, &ri)) [[unlikely]]
                    return dsi_aot_binop_val_slow(ctx, insn_idx, a, b, out);
                break;
            case Opcode::mul:
                if (__builtin_mul_overflow(ia, ib, &ri)) [[unlikely]]
                    return dsi_aot_binop_val_slow(ctx, insn_idx, a, b, out);
                break;
            case Opcode::div:
                if (ib == 2) {
                    if ((ia & 1) == 0) {
                        ri = ia >> 1;
                    } else {
                        const std::uint32_t sign = static_cast<std::uint32_t>(ia) & 0x80000000u;
                        const std::uint32_t mag = sign ? (0u - static_cast<std::uint32_t>(ia))
                                                       : static_cast<std::uint32_t>(ia);
                        const int lz = __builtin_clz(mag);
                        const std::uint32_t exp = static_cast<std::uint32_t>((1022 + 31) - lz);
                        const std::uint32_t frac = (mag << lz) & 0x7FFFFFFFu;
                        const std::uint32_t hi = sign | (exp << 20) | (frac >> 11);
                        const std::uint32_t lo = frac << 21;
                        *out = (static_cast<std::uint64_t>(hi) << 32) | lo;
                        return 1;
                    }
                } else if (ib != 0 && !(ia == INT32_MIN && ib == -1)) {
                    const std::int32_t q = ia / ib;
                    if (q * ib == ia) {
                        ri = q;
                    } else {
                        const double dr = static_cast<double>(ia) / static_cast<double>(ib);
                        *out = regml::bit_cast<std::uint64_t>(dr);
                        return 1;
                    }
                } else {
                    return dsi_aot_binop_val_slow(ctx, insn_idx, a, b, out);
                }
                break;
            case Opcode::rem:
                if (ib == 0) return 0;
                if (!(ia == INT32_MIN && ib == -1)) ri = ia / ib;
                else return dsi_aot_binop_val_slow(ctx, insn_idx, a, b, out);
                break;
            case Opcode::mod:
                if (ib == 0) return 0;
                if (!(ia == INT32_MIN && ib == -1)) ri = ia % ib;
                else return dsi_aot_binop_val_slow(ctx, insn_idx, a, b, out);
                break;
            case Opcode::bit_and: ri = ia & ib; break;
            case Opcode::bit_or: ri = ia | ib; break;
            case Opcode::bit_xor: ri = ia ^ ib; break;
            case Opcode::shl:
                ri = regml::bit_cast<std::int32_t>(
                    static_cast<std::uint32_t>(ia) << (static_cast<unsigned>(ib) & 31));
                break;
            case Opcode::shr:
                ri = ia >> (static_cast<unsigned>(ib) & 31);
                break;
            default:
                return 0;
            }
            *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(ri);
            return 1;
        }
        return dsi_aot_binop_val_slow(ctx, insn_idx, a, b, out);
    }

    [[gnu::section(".twl"), gnu::noinline, gnu::cold, gnu::optimize("Os")]]
    static int dsi_aot_cmp_val_slow(aot::AotCtx *ctx, std::uint32_t cmp_op,
                                    const std::uint64_t *a, const std::uint64_t *b,
                                    std::int32_t *out_bool) noexcept {
        try {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const std::uint32_t ha = static_cast<std::uint32_t>((*a) >> 32);
            const std::uint32_t hb = static_cast<std::uint32_t>((*b) >> 32);
            Value left(*reinterpret_cast<const Value *>(a));
            Value right(*reinterpret_cast<const Value *>(b));
            if (ha >= 0xFFF90000u) {
                reinterpret_cast<Value *>(const_cast<std::uint64_t *>(a))->~Value();
                new (const_cast<std::uint64_t *>(a)) Value();
            }
            if (hb >= 0xFFF90000u) {
                reinterpret_cast<Value *>(const_cast<std::uint64_t *>(b))->~Value();
                new (const_cast<std::uint64_t *>(b)) Value();
            }
            bool r = false;
            if (left.is_string() && right.is_string()) {
                const int c = value_string_view(left).compare(value_string_view(right));
                switch (cmp_op) {
                case 1: r = c < 0; break;
                case 2: r = c <= 0; break;
                case 3: r = c == 0; break;
                case 4: r = c != 0; break;
                case 5: r = c >= 0; break;
                case 6: r = c > 0; break;
                default: r = false; break;
                }
            } else {
                r = compare_numbers(value_number(left), value_number(right),
                                    static_cast<std::uint8_t>(cmp_op),
                                    e.impl->comparison_epsilon);
            }
            *out_bool = r ? 1 : 0;
            return 1;
        } catch (...) {
            return 0;
        }
    }

    [[gnu::section(".itcm"), gnu::target("arm"), gnu::noinline]]
    static int dsi_aot_cmp_val_itcm(aot::AotCtx *ctx, std::uint32_t cmp_op,
                                    const std::uint64_t *a, const std::uint64_t *b,
                                    std::int32_t *out_bool) noexcept {
        const std::uint64_t ra = *a;
        const std::uint64_t rb = *b;
        const std::uint32_t ha = static_cast<std::uint32_t>(ra >> 32);
        const std::uint32_t hb = static_cast<std::uint32_t>(rb >> 32);
        if (ha == 0xFFF80001u && hb == 0xFFF80001u) {
            const std::int32_t ia = static_cast<std::int32_t>(ra);
            const std::int32_t ib = static_cast<std::int32_t>(rb);
            bool r = false;
            switch (cmp_op) {
            case 1: r = ia < ib; break;
            case 2: r = ia <= ib; break;
            case 3: r = ia == ib; break;
            case 4: r = ia != ib; break;
            case 5: r = ia >= ib; break;
            case 6: r = ia > ib; break;
            default: r = false; break;
            }
            *out_bool = r ? 1 : 0;
            return 1;
        }
        return dsi_aot_cmp_val_slow(ctx, cmp_op, a, b, out_bool);
    }

    [[gnu::section(".twl"), gnu::noinline, gnu::cold, gnu::optimize("Os")]]
    static int dsi_aot_conv_val_slow(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                     const std::uint64_t *a, std::uint64_t *out) noexcept {
        try {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const auto &ins = e.program->instructions[insn_idx];
            const std::uint32_t ha = static_cast<std::uint32_t>((*a) >> 32);
            const auto t2 = ins.type2();
            Value v(*reinterpret_cast<const Value *>(a));
            if (ha >= 0xFFF90000u) {
                reinterpret_cast<Value *>(const_cast<std::uint64_t *>(a))->~Value();
                new (const_cast<std::uint64_t *>(a)) Value();
            }
            Value res;
            switch (t2) {
            case DataType::boolean: res = Value(value_number(v) > 0.5); break;
            case DataType::int32:
            case DataType::int16: res = Value(static_cast<std::int32_t>(number(v))); break;
            case DataType::real:
            case DataType::float32: res = narrow_real_to_value(value_number(v)); break;
            case DataType::string:
                res = Value(v.is_string() ? std::string(value_string_view(v)) : std::to_string(value_number(v)));
                break;
            default: res = std::move(v); break;
            }
            new (out) Value(std::move(res));
            return 1;
        } catch (...) {
            return 0;
        }
    }

    [[gnu::section(".itcm"), gnu::target("arm"), gnu::noinline]]
    static int dsi_aot_conv_val_itcm(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                     const std::uint64_t *a, std::uint64_t *out) noexcept {
        auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
        const auto t2 = e.program->instructions[insn_idx].type2();
        const std::uint64_t ra = *a;
        const std::uint32_t ha = static_cast<std::uint32_t>(ra >> 32);
        if (t2 == DataType::real || t2 == DataType::float32) {
            if (ha <= 0xFFF80001u) { *out = ra; return 1; }
        } else if (t2 == DataType::int32 || t2 == DataType::int16) {
            if (ha == 0xFFF80001u) { *out = ra; return 1; }
        } else if (t2 == DataType::boolean) {
            if (ha == 0xFFF80001u) {
                *out = (static_cast<std::int32_t>(ra) > 0) ? Value::kImmTrue : Value::kImmFalse;
                return 1;
            }
        }
        return dsi_aot_conv_val_slow(ctx, insn_idx, a, out);
    }

    [[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
    static bool dsi_tc_compute_key(Instance *inst, double draw_alpha,
                                   std::uint64_t &out_key) noexcept {
        if (!inst || !inst->alive)
            return false;
        if (const auto it_sh = inst->vars.find("shake"); it_sh != inst->vars.end()) {
            const double shk = value_number(it_sh->second);
            if (shk > 0.0 && shk != 38.0) return false;
        }
        const auto it_mf = inst->vars.find("myfont");
        const auto it_mc = inst->vars.find("mycolor");
        if (it_mf == inst->vars.end() || it_mc == inst->vars.end())
            return false;
        auto mix = [](std::uint64_t h, std::uint64_t v) noexcept {
            v ^= v >> 30; v *= 0xbf58476d1ce4e5b9ULL;
            v ^= v >> 27; v *= 0x94d049bb133111ebULL;
            v ^= v >> 31; return h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
        };
        auto hash_val = [&](std::uint64_t h, const Value &v) noexcept {
            if (v.is_int32())
                return mix(h, static_cast<std::uint64_t>(static_cast<std::int64_t>(v.as_int32())));
            if (v.is_double())
                return mix(h, regml::bit_cast<std::uint64_t>(v.as_double()));
            if (v.is_pkg_string()) {
                std::uint64_t sh = 14695981039346656037ULL;
                for (unsigned char c : v.as_pkg_string().value) { sh ^= c; sh *= 1099511628211ULL; }
                return mix(h, sh);
            }
            if (const auto *st = value_get_if<std::string>(&v)) {
                std::uint64_t sh = 14695981039346656037ULL;
                for (unsigned char c : *st) { sh ^= c; sh *= 1099511628211ULL; }
                return mix(h, sh);
            }
            return mix(h, 0xA5A5A5A5ULL);
        };
        std::uint64_t key = mix(static_cast<std::uint64_t>(inst->object), 0xC11C11ULL);
        key = mix(key, regml::bit_cast<std::uint64_t>(value_number(inst->v_x)));
        key = mix(key, regml::bit_cast<std::uint64_t>(value_number(inst->v_y)));
        key = mix(key, regml::bit_cast<std::uint64_t>(draw_alpha));
        key = mix(key, regml::bit_cast<std::uint64_t>(value_number(inst->v_image_alpha)));
        key = hash_val(key, it_mf->second);
        key = hash_val(key, it_mc->second);
        for (std::string_view nm : {"stringpos", "mystring", "originalstring", "writingx", "writingy", "stringlen"}) {
            if (const auto it = inst->vars.find(nm); it != inst->vars.end())
                key = hash_val(key, it->second);
        }
        out_key = key;
        return true;
    }
    [[gnu::section(".twl.text"), gnu::noinline, gnu::optimize("Os")]]
    static bool dsi_quads_safe_to_sort(const DsiStaticTileQuad *quads, std::size_t n, bool use_chunk) noexcept {
        if (n <= 1) return false;
        if (n <= 32) {
            for (std::size_t i = 0; i < n; ++i) {
                const auto &a = quads[i];
                if (a.gl_id <= 0 || a.w_q8 == 0 || a.h_q8 == 0) continue;
                const std::int32_t ax0 = a.w_q8 >= 0 ? a.rx_q8 : a.rx_q8 + a.w_q8;
                const std::int32_t ax1 = a.w_q8 >= 0 ? a.rx_q8 + a.w_q8 : a.rx_q8;
                const std::int32_t ay0 = a.h_q8 >= 0 ? a.ry_q8 : a.ry_q8 + a.h_q8;
                const std::int32_t ay1 = a.h_q8 >= 0 ? a.ry_q8 + a.h_q8 : a.ry_q8;
                const std::int32_t ac = use_chunk ? ((a.rx_q8 + (a.w_q8 >> 1)) >> 16) : 0;
                for (std::size_t j = i + 1; j < n; ++j) {
                    const auto &b = quads[j];
                    if (b.gl_id <= 0 || b.w_q8 == 0 || b.h_q8 == 0) continue;
                    const std::int32_t bc = use_chunk ? ((b.rx_q8 + (b.w_q8 >> 1)) >> 16) : 0;
                    if (ac == bc && a.gl_id == b.gl_id && a.tint == b.tint) continue;
                    const std::int32_t bx0 = b.w_q8 >= 0 ? b.rx_q8 : b.rx_q8 + b.w_q8;
                    const std::int32_t bx1 = b.w_q8 >= 0 ? b.rx_q8 + b.w_q8 : b.rx_q8;
                    if (ax0 >= bx1 || bx0 >= ax1) continue;
                    const std::int32_t by0 = b.h_q8 >= 0 ? b.ry_q8 : b.ry_q8 + b.h_q8;
                    const std::int32_t by1 = b.h_q8 >= 0 ? b.ry_q8 + b.h_q8 : b.ry_q8;
                    if (ay0 < by1 && by0 < ay1) return false;
                }
            }
            return true;
        }
        struct SpanItem { std::int32_t x0, x1, y0, y1, ch, gl; unsigned tint; };
        std::vector<SpanItem> items;
        items.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            const auto &q = quads[i];
            if (q.gl_id <= 0 || q.w_q8 == 0 || q.h_q8 == 0) continue;
            const std::int32_t x0 = q.w_q8 >= 0 ? q.rx_q8 : q.rx_q8 + q.w_q8;
            const std::int32_t x1 = q.w_q8 >= 0 ? q.rx_q8 + q.w_q8 : q.rx_q8;
            const std::int32_t y0 = q.h_q8 >= 0 ? q.ry_q8 : q.ry_q8 + q.h_q8;
            const std::int32_t y1 = q.h_q8 >= 0 ? q.ry_q8 + q.h_q8 : q.ry_q8;
            const std::int32_t ch = use_chunk ? ((q.rx_q8 + (q.w_q8 >> 1)) >> 16) : 0;
            items.push_back({x0, x1, y0, y1, ch, q.gl_id, q.tint});
        }
        std::sort(items.begin(), items.end(), [](const SpanItem &a, const SpanItem &b) {
            return a.x0 < b.x0;
        });
        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto &a = items[i];
            for (std::size_t j = i + 1; j < items.size() && items[j].x0 < a.x1; ++j) {
                const auto &b = items[j];
                if (a.ch == b.ch && a.gl == b.gl && a.tint == b.tint) continue;
                if (a.y0 < b.y1 && b.y0 < a.y1) return false;
            }
        }
        return true;
    }
    [[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
    static bool dsi_cull_sprite_offscreen(const GameAssets::Sprite &sp, double dx, double dy,
                                          double sx, double sy, double ang,
                                          double vx, double vy, double vw, double vh) noexcept {
        const double asx = std::abs(sx), asy = std::abs(sy);
        if (ang == 0.0) {
            const double w = asx * static_cast<double>(sp.width);
            const double h = asy * static_cast<double>(sp.height);
            const double ox_l = -static_cast<double>(sp.ox) * sx;
            const double oy_l = -static_cast<double>(sp.oy) * sy;
            const double x0 = (sx < 0.0) ? (dx + ox_l - w) : (dx + ox_l);
            const double y0 = (sy < 0.0) ? (dy + oy_l - h) : (dy + oy_l);
            const double x1 = x0 + w;
            const double y1 = y0 + h;
            return (x1 < vx || x0 > vx + vw || y1 < vy || y0 > vy + vh);
        }
        const double mx = static_cast<double>(std::max(sp.ox, sp.width - sp.ox)) * asx;
        const double my = static_cast<double>(std::max(sp.oy, sp.height - sp.oy)) * asy;
        const double rad = std::hypot(mx, my);
        return (dx + rad < vx || dx - rad > vx + vw || dy + rad < vy || dy - rad > vy + vh);
    }
    [[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
    void dsi_update_spatial_instance_twl(Instance &instance) {
        if (!spatial_grid_built)
            return;
        if (instance.alive && instance.spatial_has_range) {
            const int sp = collision_sprite(instance);
            if (sp == instance.spatial_sprite && sp >= 0 && assets.sprite_exists(sp)) {
                const auto box = bounds(instance, sp);
                std::int32_t l = 0, r = 0, t = 0, b = 0;
                if (box.valid && collision_cell_range(box, l, r, t, b) &&
                    l == instance.spatial_l && r == instance.spatial_r &&
                    t == instance.spatial_t && b == instance.spatial_b)
                    return;
            }
        }
        remove_spatial_instance(instance);
        insert_spatial_instance(instance);
    }
    [[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
    static bool dsi_aot_draw_text_fast(Impl *impl, const std::uint64_t *args, std::uint32_t argc) noexcept {
        const std::uint64_t rs = (argc == 3) ? args[0] : args[3];
        const std::uint32_t hs = static_cast<std::uint32_t>(rs >> 32);
        if (hs == 0xFFF80003u)
            return true;
        if (hs != 0xFFF80004u)
            return false;
        const unsigned char ch_u = static_cast<unsigned char>(rs & 0xFFu);
        if (ch_u == ' ')
            return true;
        if (impl->halign == 0 && impl->valign == 0 && impl->surface_target == 0) {
            const bool ang_zero = (argc == 3) ||
                                  (args[0] == (std::uint64_t{0xFFF80001u} << 32)) ||
                                  ((args[0] << 1) == 0);
            if (ang_zero) {
                constexpr std::uint64_t kImmInt1 = (std::uint64_t{0xFFF80001u} << 32) | 1u;
                const std::uint64_t sx_raw = (argc == 6) ? args[2] : kImmInt1;
                const std::uint64_t sy_raw = (argc == 6) ? args[1] : kImmInt1;
                if (dsi_draw_text_char_fast(&impl->assets, impl->canvas, impl->draw_font,
                                            ch_u, args[argc - 1], args[argc - 2],
                                            impl->draw_color, impl->draw_alpha, sx_raw, sy_raw))
                    return true;
            }
        }
        auto to_num = [] [[gnu::always_inline]] (std::uint64_t raw) noexcept -> double {
            const std::uint32_t h = static_cast<std::uint32_t>(raw >> 32);
            return (h == 0xFFF80001u) ? static_cast<double>(static_cast<std::int32_t>(raw))
                                      : regml::bit_cast<double>(raw);
        };
        for (std::uint32_t k = 0; k < argc; ++k) {
            if (k != argc - 3 && static_cast<std::uint32_t>(args[k] >> 32) > 0xFFF80001u)
                return false;
        }
        const char ch = static_cast<char>(ch_u);
        const double x = to_num(args[argc - 1]);
        const double y = to_num(args[argc - 2]);
        const double sx = (argc == 6) ? to_num(args[2]) : 1.0;
        const double sy = (argc == 6) ? to_num(args[1]) : 1.0;
        const double ang = (argc == 6) ? to_num(args[0]) : 0.0;
        impl->assets.draw_text(impl->surface_target == 0 ? impl->canvas : impl->fast_builtin_canvas(),
                               impl->draw_font,
                               x, y, std::string_view(&ch, 1),
                               impl->draw_color, impl->draw_alpha, impl->halign, impl->valign,
                               sx, sy, ang);
        return true;
    }

    [[gnu::noinline, gnu::cold, gnu::optimize("Os")]]
    static std::int32_t dsi_aot_surface_dim_miss(Impl *impl, int id, bool want_w) noexcept {
        const auto sit = impl->surfaces.find(id);
        if (sit == impl->surfaces.end())
            return -1;
        impl->cached_surface_id = id;
        impl->cached_surface_w = sit->second.width();
        impl->cached_surface_h = sit->second.height();
        return want_w ? impl->cached_surface_w : impl->cached_surface_h;
    }

    [[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
    static int dsi_aot_call_fn_slow(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                    std::uint64_t *args, std::uint32_t argc,
                                    std::uint64_t *out) noexcept {
        try {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const auto &ins = e.program->instructions[insn_idx];
            if (ins.symbol_id == Instruction::no_symbol ||
                ins.symbol_id >= e.impl->function_targets_.size())
                return 0;
            const auto &target = e.impl->function_targets_[ins.symbol_id];
            auto release_arg = [](std::uint64_t *slot) noexcept {
                if (static_cast<std::uint32_t>((*slot) >> 32) >= 0xFFF90000u) {
                    reinterpret_cast<Value *>(slot)->~Value();
                    new (slot) Value();
                }
            };
            if (target.script_code >= 0 && argc <= 4 && e.host &&
                !e.impl->gmrt_project && e.impl->depth < 127) {
                const int sub_code = target.script_code;
                struct SubAotCache {
                    const Impl *owner = nullptr;
                    int code = -1;
                    const DsiAotEntryRuntime *entry = nullptr;
                    const Program *prog = nullptr;
                    ProgramExecMeta *meta = nullptr;
                };
                static SubAotCache s_sub_cache[2]{};
                auto &sc = s_sub_cache[sub_code & 1];
                const DsiAotEntryRuntime *sub_entry = nullptr;
                const Program *sub_prog_ptr = nullptr;
                ProgramExecMeta *sub_meta = nullptr;
                if (sc.owner == e.impl && sc.code == sub_code && sc.entry &&
                    sc.prog && !sc.prog->instructions.empty() && sc.meta &&
                    sc.meta->code == sub_code &&
                    sc.entry->expected_local_count == sc.meta->local_slot_count) {
                    sub_entry = sc.entry;
                    sub_prog_ptr = sc.prog;
                    sub_meta = sc.meta;
                } else if (const auto *found_e = e.impl->dsi_aot.find_entry(static_cast<std::uint32_t>(sub_code))) {
                    const auto &sub_skel = e.impl->linked.program_skeleton(static_cast<std::size_t>(sub_code));
                    if (found_e->hash_state == 0) {
                        const auto raw_cb = e.impl->package.code_bytes(static_cast<std::size_t>(sub_code));
                        const auto h = aot::fnv1a64(raw_cb.data(), raw_cb.size());
                        found_e->hash_state = (h == found_e->bytecode_hash) ? 1 : 2;
                    }
                    if (sub_skel.byte_length > 0 && sub_skel.byte_length <= 32768 &&
                        found_e->hash_state == 1 &&
                        e.impl->package.code()[static_cast<std::size_t>(sub_code)].entry_offset == 0) {
                        const auto &sp_ref = e.impl->linked.program(e.impl->package, static_cast<std::size_t>(sub_code));
                        auto *sm = e.impl->ensure_program_exec_meta(sub_code, sp_ref);
                        if (sm && !sm->needs_argument_map &&
                            sm->local_slot_count <= VmScratch::kMaxLocalSlots &&
                            found_e->expected_local_count == sm->local_slot_count) {
                            sub_entry = found_e;
                            sub_prog_ptr = &sp_ref;
                            sub_meta = sm;
                            sc = {e.impl, sub_code, found_e, &sp_ref, sm};
                        }
                    }
                }
                if (sub_entry) {
                    const auto &sub_prog = *sub_prog_ptr;
                    const std::size_t saved_depth = e.impl->depth;
                    e.impl->depth = saved_depth + 1;
                    auto &sub_scratch = e.impl->scratch_at(saved_depth);
                    sub_scratch.local_slot_used = 0;
                    sub_scratch.call_argument_count = argc;
                    for (std::uint32_t ai = 0; ai < argc; ++ai) {
                        const std::uint64_t raw_a = args[argc - 1 - ai];
                        for (std::size_t v = 0; v < 2; ++v) {
                            const auto sl = sub_meta->arg_slots[ai][v];
                            if (sl == ProgramExecMeta::kNoLocalSlot) continue;
                            if (static_cast<std::uint32_t>(raw_a >> 32) < 0xFFF90000u)
                                *reinterpret_cast<std::uint64_t *>(&sub_scratch.local_slots[sl]) = raw_a;
                            else
                                sub_scratch.local_slots[sl] = *reinterpret_cast<const Value *>(&args[argc - 1 - ai]);
                            sub_scratch.local_slot_present[sl >> 6] |= (std::uint64_t{1} << (sl & 63));
                            if (static_cast<std::size_t>(sl) + 1 > sub_scratch.local_slot_used)
                                sub_scratch.local_slot_used = static_cast<std::size_t>(sl) + 1;
                        }
                    }
                    if (sub_scratch.variable_cache_death_epoch != e.impl->store_death_epoch ||
                        sub_scratch.variable_cache_generation == 0) {
                        sub_scratch.variable_cache_death_epoch = e.impl->store_death_epoch;
                        if (++sub_scratch.variable_cache_generation == 0) {
                            std::fill_n(&sub_scratch.variable_cache[0], VmScratch::kVarCacheSize,
                                        VmScratch::VariableCacheEntry{});
                            sub_scratch.variable_cache_generation = 1;
                        }
                    }
                    DsiAotCallEnv sub_env{e.impl, &sub_prog, sub_meta, &sub_scratch,
                                          e.self_cur, e.other_cur, sub_code,
                                          sub_scratch.environment_count, e.host};
                    aot::AotCtx sub_ctx{};
                    sub_ctx.local_slots = reinterpret_cast<std::uint64_t *>(sub_scratch.local_slots);
                    sub_ctx.local_present = sub_scratch.local_slot_present;
                    sub_ctx.budget = static_cast<std::uint32_t>(e.impl->event_budget);
                    sub_ctx.env = &sub_env;
                    sub_ctx.insns = sub_prog.instructions.data();
                    sub_ctx.var_cache = sub_scratch.variable_cache;
                    sub_ctx.var_cache_gen = sub_scratch.variable_cache_generation;
                    sub_ctx.engine_gen_ptr = e.impl->engine.generation_ptr();
                    sub_ctx.self_store = e.self_cur ? &e.self_cur->vars : nullptr;
                    sub_ctx.self_gen_ptr = e.self_cur ? e.self_cur->vars.generation_ptr() : nullptr;
                    sub_ctx.global_store = &e.impl->globals;
                    sub_ctx.global_gen_ptr = e.impl->globals.generation_ptr();
                    const std::uint32_t sub_res = sub_entry->fn(e.host, &sub_ctx, 0);
                    if (sub_scratch.local_slot_used != 0) {
                        const std::size_t used = sub_scratch.local_slot_used;
                        for (std::size_t li = 0; li < used; ++li) {
                            auto *slot_raw = reinterpret_cast<std::uint64_t *>(&sub_scratch.local_slots[li]);
                            if (static_cast<std::uint32_t>((*slot_raw) >> 32) < 0xFFF90000u)
                                *slot_raw = Value::kImmMonostate;
                            else
                                sub_scratch.local_slots[li] = std::monostate{};
                        }
                        const std::size_t words = (used + 63) >> 6;
                        for (std::size_t wi = 0; wi < words; ++wi)
                            sub_scratch.local_slot_present[wi] = 0;
                        sub_scratch.local_slot_used = 0;
                    }
                    e.impl->depth = saved_depth;
                    if (sub_res == aot::kDone) {
                        for (std::uint32_t ai = 0; ai < argc; ++ai)
                            release_arg(&args[ai]);
                        extern std::uint32_t g_dsi_aot_ok;
                        ++g_dsi_aot_ok;
                        e.impl->instruction_count += sub_entry->compiled_ops;
                        e.impl->event_budget += sub_entry->compiled_ops;
                        *out = Value::kImmMonostate;
                        return 1;
                    }

                }
            }
            auto &call_args = e.scratch->arguments;
            const std::size_t saved_argc = call_args.size();
            for (std::uint32_t i = 0; i < argc; ++i)
                call_args.emplace_back(*reinterpret_cast<const Value *>(&args[argc - 1 - i]));
            for (std::uint32_t i = 0; i < argc; ++i)
                release_arg(&args[i]);
            std::span<const Value> arg_span(call_args.data() + saved_argc, argc);
            Value res;
            if (target.script_code >= 0) {
                res = e.impl->execute(target.script_code, e.self_cur, arg_span, e.other_cur, {});
            } else if (target.builtin) {
                const auto &fn_name = e.impl->linked.functions[ins.symbol_id].name;
                res = (e.impl->*target.builtin)(fn_name, arg_span, e.self_cur, e.other_cur, {});
            } else {
                const auto &fn_name = e.impl->linked.functions[ins.symbol_id].name;
                res = e.impl->call(fn_name, arg_span, e.self_cur, e.other_cur, {}, target.builtin_index);
            }
            call_args.resize(saved_argc);
            new (out) Value(std::move(res));
            return 1;
        } catch (...) {
            return 0;
        }
    }

    [[gnu::noinline, gnu::optimize("Os")]]
    static int dsi_aot_call_fn_fast(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                    std::uint64_t *args, std::uint32_t argc,
                                    std::uint64_t *out) noexcept {
        auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
        const auto &ins = static_cast<const Instruction *>(ctx->insns)[insn_idx];
        const auto sym = ins.symbol_id;
        if (sym >= e.impl->function_targets_.size())
            return 0;
        const auto &target = e.impl->function_targets_[sym];
        const FastBuiltinId fid = target.fast_id;
        if (fid == FastBuiltinId::none)
            return dsi_aot_call_fn_slow(ctx, insn_idx, args, argc, out);
        switch (fid) {
        case FastBuiltinId::string_char_at: {
            if (argc != 2) break;
            const std::uint64_t raw1 = args[1];
            const std::uint32_t hi1 = static_cast<std::uint32_t>(raw1 >> 32);
            const std::uint64_t raw0 = args[0];
            const std::uint32_t hi0 = static_cast<std::uint32_t>(raw0 >> 32);
            std::int32_t raw_idx;
            if (hi0 == 0xFFF80001u)
                raw_idx = static_cast<std::int32_t>(raw0);
            else if (hi0 < 0xFFF80000u)
                raw_idx = static_cast<std::int32_t>(regml::bit_cast<double>(raw0));
            else
                break;
            const int at = raw_idx > 1 ? raw_idx - 1 : 0;
            if (hi1 == 0xFFF80003u) {
                *out = Value::kImmPkgEmpty;
                return 1;
            }
            if (hi1 == 0xFFF80004u) {
                *out = (at == 0) ? raw1 : Value::kImmPkgEmpty;
                return 1;
            }
            const std::uint32_t tag1 = hi1 & 0xFFFF0000u;
            if (tag1 == 0xFFF90000u || tag1 == 0xFFFA0000u) {
                const std::string_view sv =
                    (tag1 == 0xFFF90000u)
                        ? reinterpret_cast<const Value *>(&args[1])->as_heap_string()
                        : reinterpret_cast<const PkgStringBox *>(
                              static_cast<std::uintptr_t>(raw1 & Value::kPayloadMask))->value;
                const std::uint64_t packed =
                    (at >= 0 && static_cast<std::size_t>(at) < sv.size())
                        ? (Value::kNanBoxPrefix | Value::kTagImm | Value::kImmPkgCharSubtag |
                           static_cast<unsigned char>(sv[static_cast<std::size_t>(at)]))
                        : Value::kImmPkgEmpty;
                reinterpret_cast<Value *>(&args[1])->~Value();
                args[1] = Value::kImmMonostate;
                *out = packed;
                return 1;
            }
            break;
        }
        case FastBuiltinId::surface_get_width:
        case FastBuiltinId::surface_get_height: {
            if (argc != 1) break;
            const std::uint64_t raw0 = args[0];
            const std::uint32_t hi0 = static_cast<std::uint32_t>(raw0 >> 32);
            int raw_id;
            if (hi0 == 0xFFF80001u)
                raw_id = static_cast<int>(static_cast<std::int32_t>(raw0));
            else if (hi0 < 0xFFF80000u)
                raw_id = static_cast<int>(regml::bit_cast<double>(raw0));
            else
                break;
            const int id = (raw_id == 0 && e.impl->app_surface_id != 0) ? e.impl->app_surface_id : raw_id;
            const bool want_w = (fid == FastBuiltinId::surface_get_width);
            std::int32_t dim;
            if (id == 0) {
                dim = want_w ? e.impl->canvas.logical_width() : e.impl->canvas.logical_height();
            } else if (id == e.impl->cached_surface_id) {
                dim = want_w ? e.impl->cached_surface_w : e.impl->cached_surface_h;
            } else {
                dim = dsi_aot_surface_dim_miss(e.impl, id, want_w);
            }
            *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(dim);
            return 1;
        }
        case FastBuiltinId::draw_set_font:
            if (argc == 1 && static_cast<std::uint32_t>(args[0] >> 32) == 0xFFF80001u) {
                e.impl->draw_font = static_cast<int>(static_cast<std::int32_t>(args[0]));
                *out = Value::kImmMonostate;
                return 1;
            }
            break;
        case FastBuiltinId::draw_set_color:
            if (argc == 1 && static_cast<std::uint32_t>(args[0] >> 32) == 0xFFF80001u) {
                const unsigned c = static_cast<unsigned>(static_cast<std::int32_t>(args[0])) & 0xFFFFFFu;
                if (e.impl->draw_color != c) {
                    e.impl->draw_color = c;
                    (e.impl->surface_target == 0 ? e.impl->canvas : e.impl->fast_builtin_canvas()).color(c);
                }
                *out = Value::kImmMonostate;
                return 1;
            }
            break;
        case FastBuiltinId::draw_set_alpha:
            if (argc == 1) {
                const std::uint64_t raw0 = args[0];
                const std::uint32_t hi0 = static_cast<std::uint32_t>(raw0 >> 32);
                if (hi0 <= 0xFFF80001u) {
                    const double next_alpha = (hi0 == 0xFFF80001u)
                                                  ? static_cast<double>(static_cast<std::int32_t>(raw0))
                                                  : regml::bit_cast<double>(raw0);
                    if (e.impl->draw_alpha != next_alpha) {
                        e.impl->draw_alpha = next_alpha;
                        (e.impl->surface_target == 0 ? e.impl->canvas : e.impl->fast_builtin_canvas()).alpha(next_alpha);
                    }
                    *out = Value::kImmMonostate;
                    return 1;
                }
            }
            break;
        case FastBuiltinId::ord: {
            if (argc != 1) break;
            const std::uint64_t raw0 = args[0];
            const std::uint32_t hi0 = static_cast<std::uint32_t>(raw0 >> 32);
            if (hi0 == 0xFFF80003u || hi0 == 0xFFF80004u) {
                const std::int32_t ch = (hi0 == 0xFFF80004u) ? static_cast<std::int32_t>(raw0 & 0xFFu) : 0;
                *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(ch);
                return 1;
            }
            const std::uint32_t tag0 = hi0 & 0xFFFF0000u;
            if (tag0 == 0xFFF90000u || tag0 == 0xFFFA0000u) {
                const auto sv =
                    (tag0 == 0xFFF90000u)
                        ? reinterpret_cast<const Value *>(&args[0])->as_heap_string()
                        : reinterpret_cast<const PkgStringBox *>(
                              static_cast<std::uintptr_t>(raw0 & Value::kPayloadMask))->value;
                const std::int32_t ch = sv.empty() ? 0 : static_cast<std::int32_t>(static_cast<unsigned char>(sv[0]));
                reinterpret_cast<Value *>(&args[0])->~Value();
                args[0] = Value::kImmMonostate;
                *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(ch);
                return 1;
            }
            break;
        }
        case FastBuiltinId::string_length: {
            if (argc != 1) break;
            const std::uint64_t raw0 = args[0];
            const std::uint32_t hi0 = static_cast<std::uint32_t>(raw0 >> 32);
            if (hi0 == 0xFFF80003u || hi0 == 0xFFF80004u) {
                const std::int32_t len = (hi0 == 0xFFF80004u) ? 1 : 0;
                *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(len);
                return 1;
            }
            const std::uint32_t tag0 = hi0 & 0xFFFF0000u;
            if (tag0 == 0xFFF90000u || tag0 == 0xFFFA0000u) {
                const auto sv =
                    (tag0 == 0xFFF90000u)
                        ? reinterpret_cast<const Value *>(&args[0])->as_heap_string()
                        : reinterpret_cast<const PkgStringBox *>(
                              static_cast<std::uintptr_t>(raw0 & Value::kPayloadMask))->value;
                const std::int32_t len = static_cast<std::int32_t>(sv.size());
                reinterpret_cast<Value *>(&args[0])->~Value();
                args[0] = Value::kImmMonostate;
                *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(len);
                return 1;
            }
            break;
        }
        case FastBuiltinId::floor:
        case FastBuiltinId::round:
        case FastBuiltinId::real: {
            if (argc != 1) break;
            const std::uint64_t raw0 = args[0];
            const std::uint32_t hi0 = static_cast<std::uint32_t>(raw0 >> 32);
            if (hi0 == 0xFFF80001u) {
                *out = raw0;
                return 1;
            }
            if (hi0 < 0xFFF80000u && fid != FastBuiltinId::real) {
                const double d0 = regml::bit_cast<double>(raw0);
                const double dv = (fid == FastBuiltinId::floor) ? std::floor(d0) : std::rint(d0);
                new (out) Value(narrow_real_to_value(dv));
                return 1;
            }
            break;
        }
        case FastBuiltinId::random: {
            if (argc != 1) break;
            const std::uint64_t raw0 = args[0];
            const std::uint32_t hi0 = static_cast<std::uint32_t>(raw0 >> 32);
            if (hi0 <= 0xFFF80001u) {
                if (raw0 == (std::uint64_t{0xFFF80001u} << 32)) {
                    *out = raw0;
                    return 1;
                }
                const double max_v = (hi0 == 0xFFF80001u)
                                         ? static_cast<double>(static_cast<std::int32_t>(raw0))
                                         : regml::bit_cast<double>(raw0);
                if (max_v == 0.0) {
                    *out = std::uint64_t{0xFFF80001u} << 32;
                    return 1;
                }
                const double u = static_cast<double>(e.impl->random()) * 0x1p-32;
                *out = regml::bit_cast<std::uint64_t>(max_v * u);
                return 1;
            }
            break;
        }
        case FastBuiltinId::abs:
            if (argc == 1 && static_cast<std::uint32_t>(args[0] >> 32) == 0xFFF80001u) {
                const std::int32_t iv = static_cast<std::int32_t>(args[0]);
                if (iv == INT32_MIN) break;
                const std::int32_t av = (iv < 0) ? -iv : iv;
                *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(av);
                return 1;
            }
            break;
        case FastBuiltinId::draw_text:
            if (argc == 3 && dsi_aot_draw_text_fast(e.impl, args, 3)) {
                *out = Value::kImmMonostate;
                return 1;
            }
            break;
        case FastBuiltinId::draw_text_transformed:
            if (argc == 6 && dsi_aot_draw_text_fast(e.impl, args, 6)) {
                *out = Value::kImmMonostate;
                return 1;
            }
            break;
        case FastBuiltinId::none:
            break;
        }
        return dsi_aot_call_fn_slow(ctx, insn_idx, args, argc, out);
    }

    [[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
    static int dsi_aot_get_var_ext(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                   std::uint64_t *base, std::uint32_t addr_argc,
                                   std::uint64_t *out) noexcept {
        try {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const auto &ins = e.program->instructions[insn_idx];
            const auto sym = ins.symbol_id;
            if (sym == Instruction::no_symbol || sym >= e.impl->linked.variables.size())
                return 0;
            if (addr_argc != 1 && addr_argc != 2)
                return 0;
            const std::uint64_t raw_sc = base[0];
            const std::uint32_t hi_sc = static_cast<std::uint32_t>(raw_sc >> 32);
            const int sc = (hi_sc == 0xFFF80001u)
                               ? static_cast<std::int32_t>(raw_sc)
                               : scope_number(*reinterpret_cast<const Value *>(&base[0]));
            int arr_i = 0;
            if (addr_argc == 2) {
                const std::uint64_t raw_idx = base[1];
                const std::uint32_t hi_idx = static_cast<std::uint32_t>(raw_idx >> 32);
                arr_i = (hi_idx == 0xFFF80001u)
                            ? static_cast<std::int32_t>(raw_idx)
                            : number(*reinterpret_cast<const Value *>(&base[1]));
                if (hi_idx >= 0xFFF90000u) {
                    reinterpret_cast<Value *>(&base[1])->~Value();
                    new (&base[1]) Value();
                }
            }
            if (hi_sc >= 0xFFF90000u) {
                reinterpret_cast<Value *>(&base[0])->~Value();
                new (&base[0]) Value();
            }
            if (sc == -9)
                return 0;
            const auto &name = e.impl->linked.variables[sym].name;
            VariableStore *store = &e.impl->engine;
            Instance *inst = nullptr;
            bool ext_cache_ok = true;
            if (sc == -7) store = &e.scratch->locals;
            else if (sc == -5) store = &e.impl->globals;
            else if (sc == -2) {
                if (!e.other_cur) { dsi_emit_missing_target(name, out); return 1; }
                inst = e.other_cur.get();
                store = &inst->vars;
            } else if (sc == -1 || sc == -6) {
                if (e.self_cur) { inst = e.self_cur.get(); store = &inst->vars; }
                else { dsi_emit_missing_target(name, out); return 1; }
            } else if (sc == -4) {
                dsi_emit_missing_target(name, out);
                return 1;
            } else if (sc >= 0 || sc == -3) {
                ext_cache_ok = false;
                e.impl->visit_target_candidates(sc, [&](const InstancePtr &t) {
                    if (t->alive && !t->deactivated) {
                        inst = t.get();
                        return true;
                    }
                    return false;
                });
                if (!inst) {
                    dsi_emit_missing_target(name, out);
                    return 1;
                }
                store = &inst->vars;
            }
            auto emit_val = [out](const Value &v) noexcept {
                const std::uint64_t raw = *reinterpret_cast<const std::uint64_t *>(&v);
                if (static_cast<std::uint32_t>(raw >> 32) < 0xFFF90000u)
                    *out = raw;
                else
                    new (out) Value(v);
            };
            if (addr_argc == 1 && inst) {
                if (dsi_try_sprite_prop(e.impl, inst, name, out))
                    return 1;
                if (sym < e.impl->var_meta_.size()) {
                    const auto bf = e.impl->var_meta_[sym].builtin_field;
                    if (bf != BuiltinField::none) {
                        emit_val(*inst->builtin_by_id(bf));
                        return 1;
                    }
                }
            }
            if (addr_argc == 2) {
                if (name == "alarm") {
                    if (inst && arr_i >= 0 && arr_i < 12) {
                        emit_val(inst->v_alarm[arr_i]);
                        return 1;
                    }
                    *out = Value::kNanBoxPrefix | Value::kTagImm | Value::kImmInt32Subtag;
                    return 1;
                }
                if (name.starts_with("view_") && arr_i >= 0 && arr_i < 8 && name.size() < 44) {
                    const std::uint32_t eng_gen = e.impl->engine.generation();
                    auto &fc = e.scratch->flat_cache
                        [((sym * 2654435761U) ^ (static_cast<std::uint32_t>(arr_i) * 40503U)) &
                         VmScratch::kFlatCacheMask];
                    if (fc.value && fc.symbol == sym && fc.index == arr_i && fc.engine_size == eng_gen) {
                        emit_val(*fc.value);
                        return 1;
                    }
                    char key_buf[48];
                    std::memcpy(key_buf, name.data(), name.size());
                    key_buf[name.size()] = '[';
                    key_buf[name.size() + 1] = static_cast<char>('0' + arr_i);
                    key_buf[name.size() + 2] = ']';
                    const auto vit = e.impl->engine.find(std::string_view(key_buf, name.size() + 3));
                    if (vit != e.impl->engine.end()) {
                        fc = {&vit->second, sym, arr_i, eng_gen};
                        emit_val(vit->second);
                        return 1;
                    }
                }
            }
            Value *slot = nullptr;
            if (store != &e.scratch->locals) {
                auto &vc = e.scratch->variable_cache[sym & VmScratch::kVarCacheMask];
                const std::uint32_t eng_gen = e.impl->engine.generation();
                const std::uint32_t st_gen = store->generation();
                if (vc.store == store && vc.symbol == sym &&
                    vc.generation == e.scratch->variable_cache_generation &&
                    vc.engine_size == eng_gen &&
                    vc.store_generation == st_gen) {
                    slot = vc.value;
                } else {
                    const auto it = store->find(name);
                    if (it != store->end()) {
                        slot = &it->second;
                        if (ext_cache_ok)
                            vc = {store, slot, sym, e.scratch->variable_cache_generation, eng_gen, st_gen};
                    }
                }
            } else {
                const auto it = store->find(name);
                if (it != store->end())
                    slot = &it->second;
            }
            if (addr_argc == 2) {
                if (slot && slot->is_array() && arr_i >= 0) {
                    if (ArrayValue *arr = slot->raw_array()) {
                        if (const auto *found_el = arr->elements.find(arr_i)) {
                            emit_val(*found_el);
                            return 1;
                        }
                    }
                }
                *out = Value::kNanBoxPrefix | Value::kTagImm | Value::kImmInt32Subtag;
                return 1;
            }
            if (!slot) {
                *out = Value::kNanBoxPrefix | Value::kTagImm | Value::kImmInt32Subtag;
                return 1;
            }
            emit_val(*slot);
            return 1;
        } catch (...) {
            return 0;
        }
    }

    [[gnu::section(".twl.text"), gnu::noinline, gnu::optimize("Os")]]
    static int dsi_aot_set_var_ext(aot::AotCtx *ctx, std::uint32_t insn_idx,
                                   std::uint64_t *base, std::uint32_t pop_count) noexcept {
        try {
            auto &e = *static_cast<DsiAotCallEnv *>(ctx->env);
            const auto &ins = e.program->instructions[insn_idx];
            const auto sym = ins.symbol_id;
            if (sym == Instruction::no_symbol || sym >= e.impl->linked.variables.size())
                return 0;
            Value val, scope_v, idx_v;
            const bool var_type = (ins.type1 == DataType::variable);
            if (pop_count == 3) {
                if (var_type) {
                    val = *reinterpret_cast<const Value *>(&base[0]);
                    scope_v = *reinterpret_cast<const Value *>(&base[1]);
                    idx_v = *reinterpret_cast<const Value *>(&base[2]);
                } else {
                    scope_v = *reinterpret_cast<const Value *>(&base[0]);
                    idx_v = *reinterpret_cast<const Value *>(&base[1]);
                    val = *reinterpret_cast<const Value *>(&base[2]);
                }
            } else if (pop_count == 2) {
                if (var_type) {
                    val = *reinterpret_cast<const Value *>(&base[0]);
                    scope_v = *reinterpret_cast<const Value *>(&base[1]);
                } else {
                    scope_v = *reinterpret_cast<const Value *>(&base[0]);
                    val = *reinterpret_cast<const Value *>(&base[1]);
                }
            } else {
                return 0;
            }
            for (std::uint32_t k = 0; k < pop_count; ++k) {
                reinterpret_cast<Value *>(&base[k])->~Value();
                new (&base[k]) Value();
            }
            const int sc = scope_number(scope_v);
            if (sc == -9)
                return 0;
            const auto &sym_info = e.impl->linked.variables[sym];
            const auto &name = sym_info.name;
            if (pop_count == 3 && sc != -7 && name.starts_with("view_")) {
                const int arr_i = number(idx_v);
                if (arr_i >= 0 && arr_i < 8) {
                    e.impl->engine[std::string(name) + "[" + std::to_string(arr_i) + "]"] = val;
                    return 1;
                }
            }
            const auto bf = (sym < e.impl->var_meta_.size())
                                ? e.impl->var_meta_[sym].builtin_field
                                : BuiltinField::none;
            auto write_inst = [&](Instance *target) {
                if (pop_count == 3) {
                    const int arr_i = number(idx_v);
                    if (name == "alarm") {
                        if (arr_i >= 0 && arr_i < 12) {
                            target->v_alarm[arr_i] = val;
                            target->active_alarm_mask |= static_cast<std::uint16_t>(1u << arr_i);
                        }
                        return;
                    }
                    auto &slot = target->vars[name];
                    if (!slot.is_array())
                        slot = ArrayPtr(new ArrayValue);
                    if (arr_i >= 0) {
                        if (ArrayValue *arr = slot.raw_array())
                            arr->elements[arr_i] = val;
                    }
                    return;
                }
                if (bf != BuiltinField::none) {
                    *target->builtin_by_id(bf) = val;
                    if (sym_info.write_side_effect) {
                        if (name == "speed" || name == "direction") {
                            double c = 1.0, sn = 0.0;
                            fast_sincos_deg(value_number(target->v_direction), c, sn);
                            const double spd = value_number(target->v_speed);
                            target->v_hspeed = spd * c;
                            target->v_vspeed = -spd * sn;
                        } else if (name == "hspeed" || name == "vspeed") {
                            const double h = value_number(target->v_hspeed);
                            const double v = value_number(target->v_vspeed);
                            update_polar_from_velocity(h, v, target->v_speed, target->v_direction);
                        }
                        e.impl->note_instance_geometry_write_inst(target, name);
                    }
                    return;
                }
                target->vars[name] = val;
            };
            if (sc >= 100000) {
                e.impl->visit_target_candidates(sc, [&](const InstancePtr &target) {
                    if (target->alive && !target->deactivated) {
                        write_inst(target.get());
                        return true;
                    }
                    return false;
                });
                return 1;
            }
            if (sc == -4)
                return 1;
            if (sc >= 0 || sc == -3) {
                e.impl->visit_target_candidates(sc, [&](const InstancePtr &target) {
                    if (target->alive && !target->deactivated)
                        write_inst(target.get());
                    return false;
                });
                return 1;
            }
            if (sc == -2) {
                if (e.other_cur)
                    write_inst(e.other_cur.get());
                return 1;
            }
            if (sc == -1 || sc == -6) {
                if (e.self_cur)
                    write_inst(e.self_cur.get());
                return 1;
            }
            VariableStore *store = (sc == -7) ? &e.scratch->locals
                                 : (sc == -5) ? &e.impl->globals
                                              : &e.impl->engine;
            if (pop_count == 3) {
                const int arr_i = number(idx_v);
                if (store == &e.impl->engine && name.starts_with("view_") && arr_i >= 0 && arr_i < 8) {
                    e.impl->engine[std::string(name) + "[" + std::to_string(arr_i) + "]"] = val;
                    return 1;
                }
                auto &slot = (*store)[name];
                if (!slot.is_array())
                    slot = ArrayPtr(new ArrayValue);
                if (arr_i >= 0) {
                    if (ArrayValue *arr = slot.raw_array())
                        arr->elements[arr_i] = val;
                }
            } else {
                (*store)[name] = val;
                if (store == &e.impl->engine && name == "room")
                    e.impl->pending_room = number(val);
            }
            return 1;
        } catch (...) {
            return 0;
        }
    }
#endif
    void note_instance_geometry_write_inst(Instance *inst, std::string_view name) {
        if (spatial_geometry_variable(name)) {
            note_collision_geometry_change();
            if (spatial_grid_built) {
                if (inst && inst->alive)
                    update_spatial_instance(*inst);
                else
                    spatial_grid_built = false;
            }
        } else if (name == "image_index") {
            note_collision_geometry_change();
        }
    }
    void note_instance_geometry_write(const VariableStore *store, std::string_view name) {
        if (spatial_geometry_variable(name)) {
            note_collision_geometry_change();
            if (spatial_grid_built) {
                if (store) {
                    if (const auto it = instance_store_owners.find(store);
                        it != instance_store_owners.end() && it->second && it->second->alive) {
                        update_spatial_instance(*it->second);
                        return;
                    }
                }
                spatial_grid_built = false;
            }
        } else if (name == "image_index") {
            note_collision_geometry_change();
        }
    }
    void note_collision_geometry_change() noexcept {
        ++world_geometry_generation;
        if (collision_pass_active)
            ++collision_geometry_generation;
    }
    void rebuild_collision_grid() {
        collision_target_instance_count = 0;
        collision_grid_entries.clear();
        collision_grid_large_instances.clear();
        bool entries_sorted = true;
        for (std::size_t index = 0; index < collision_instances.size(); ++index) {
            const auto &instance = collision_instances[index];
            if (!instance->alive || instance->object < 0 ||
                static_cast<std::size_t>(instance->object) >= objects.size())
                continue;
            ++collision_target_instance_count;
            const auto box = bounds(*instance);
            if (!box.valid)
                continue;
            std::int32_t left = 0, right = 0, top = 0, bottom = 0;
            std::size_t cell_count = 0;
            if (!collision_cell_range(box, left, right, top, bottom) ||
                !collision_cell_count(left, right, top, bottom, cell_count)) {
                collision_grid_large_instances.push_back(index);
                continue;
            }
            (void)cell_count;
            for (std::int64_t y = top; y <= bottom; ++y)
                for (std::int64_t x = left; x <= right; ++x) {
                    const std::uint64_t key =
                        collision_cell_key(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y));
                    if (entries_sorted && !collision_grid_entries.empty()) {
                        const auto &prev = collision_grid_entries.back();
                        if (key < prev.cell || (key == prev.cell && index < prev.instance_index))
                            entries_sorted = false;
                    }
                    collision_grid_entries.push_back({key, index});
                }
        }
        if (!entries_sorted) {
            std::sort(collision_grid_entries.begin(), collision_grid_entries.end(),
                      [](const CollisionGridEntry &left, const CollisionGridEntry &right) {
                          return left.cell != right.cell ? left.cell < right.cell
                                                         : left.instance_index < right.instance_index;
                      });
        }
        collision_candidate_stamps.resize(collision_instances.size());
        collision_grid_dirty = false;
    }
    bool collect_collision_candidates(const Bounds &box) {
        collision_query_indices.clear();
        if (!box.valid)
            return true;

        std::int32_t left = 0, right = 0, top = 0, bottom = 0;
        std::size_t cell_count = 0;
        if (!collision_cell_range(box, left, right, top, bottom) ||
            !collision_cell_count(left, right, top, bottom, cell_count))
            return false;
        (void)cell_count;
        if (++collision_candidate_generation == 0) {
            std::fill(collision_candidate_stamps.begin(), collision_candidate_stamps.end(), 0);
            ++collision_candidate_generation;
        }
        const auto add_candidate = [&](std::size_t index) {
            if (collision_candidate_stamps[index] != collision_candidate_generation) {
                collision_candidate_stamps[index] = collision_candidate_generation;
                collision_query_indices.push_back(index);
            }
        };
        for (const auto index : collision_grid_large_instances)
            add_candidate(index);
        for (std::int64_t y = top; y <= bottom; ++y)
            for (std::int64_t x = left; x <= right; ++x) {
                const auto key =
                    collision_cell_key(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y));
                const auto first = std::lower_bound(
                    collision_grid_entries.begin(), collision_grid_entries.end(), key,
                    [](const CollisionGridEntry &entry, std::uint64_t cell) { return entry.cell < cell; });
                for (auto entry = first; entry != collision_grid_entries.end() && entry->cell == key; ++entry)
                    add_candidate(entry->instance_index);
            }
        std::sort(collision_query_indices.begin(), collision_query_indices.end());
        return true;
    }
    bool matches(const Instance &i, int object) const {
        if (object == -3 || object == i.id)
            return true;
        int n = i.object;
        for (std::size_t guard = 0;
             n >= 0 && static_cast<std::size_t>(n) < objects.size() && guard < objects.size(); ++guard) {
            if (n == object)
                return true;
            n = objects[static_cast<std::size_t>(n)].parent;
        }
        return false;
    }
    void add_instance_to_object_index(std::size_t instance_index) {
        if (object_ancestry_stamps.size() != objects.size()) {
            object_ancestry_stamps.assign(objects.size(), 0);
            object_ancestry_generation = 0;
        }
        if (++object_ancestry_generation == 0) {
            std::fill(object_ancestry_stamps.begin(), object_ancestry_stamps.end(), 0);
            ++object_ancestry_generation;
        }
        int object = instances[instance_index]->object;
        for (std::size_t guard = 0;
             object >= 0 && static_cast<std::size_t>(object) < objects.size() && guard < objects.size();
             ++guard) {
            const auto index = static_cast<std::size_t>(object);
            if (object_ancestry_stamps[index] == object_ancestry_generation)
                break;
            object_ancestry_stamps[index] = object_ancestry_generation;
            object_instance_indices[index].push_back(instance_index);
            const int parent = objects[index].parent;
            if (parent == object)
                break;
            object = parent;
        }
    }
    void rebuild_object_instance_index() {
        object_instance_indices.resize(objects.size());
        for (auto &indices : object_instance_indices)
            indices.clear();
        instance_id_indices.clear();
        instance_id_indices.reserve(instances.size());
        min_instance_id = std::numeric_limits<int>::max();
        max_instance_id = std::numeric_limits<int>::min();
        for (std::size_t index = 0; index < instances.size(); ++index) {
            const int iid = instances[index]->id;
            instance_id_indices.try_emplace(iid, index);
            if (iid < min_instance_id) min_instance_id = iid;
            if (iid > max_instance_id) max_instance_id = iid;
            add_instance_to_object_index(index);
        }
        object_instance_index_dirty = false;
    }
    void ensure_object_instance_index() {
        if (object_instance_index_dirty || object_instance_indices.size() != objects.size())
            rebuild_object_instance_index();
    }
    InstancePtr find_alive_instance_by_id(int id) {
        ensure_object_instance_index();
        const auto found = instance_id_indices.find(id);
        if (found != instance_id_indices.end() && found->second < instances.size() &&
            instances[found->second]->id == id && instances[found->second]->alive)
            return instances[found->second];
        // IDs are unique in GameMaker. Keep a fallback for malformed projects that
        // assign the same explicit ID to more than one live placement.
        for (const auto &instance : instances)
            if (instance->alive && instance->id == id)
                return instance;
        return {};
    }
    InstancePtr find_first_alive_exact_object(int object) {
        ensure_object_instance_index();
        if (object < 0 || static_cast<std::size_t>(object) >= object_instance_indices.size())
            return {};
        for (const auto index : object_instance_indices[static_cast<std::size_t>(object)])
            if (instances[index]->alive && instances[index]->object == object)
                return instances[index];
        return {};
    }
    template <typename Visitor> bool visit_target_candidates(int target, Visitor &&visitor) {
        if (target == -3) {
            for (const auto &instance : instances)
                if (visitor(instance))
                    return true;
            return false;
        }
        ensure_object_instance_index();
        const std::vector<std::size_t> *object_instances = nullptr;
        if (target >= 0 && static_cast<std::size_t>(target) < object_instance_indices.size())
            object_instances = &object_instance_indices[static_cast<std::size_t>(target)];
        const auto id_it = (target >= min_instance_id && target <= max_instance_id)
                               ? instance_id_indices.find(target)
                               : instance_id_indices.end();
        const bool has_id = id_it != instance_id_indices.end();
        const std::size_t id_index = has_id ? id_it->second : 0;
        bool id_emitted = false;
        const auto emit_id_if_before = [&](std::size_t index) {
            if (has_id && !id_emitted && id_index < index) {
                id_emitted = true;
                return visitor(instances[id_index]);
            }
            return false;
        };
        if (object_instances) {
            for (const auto index : *object_instances) {
                if (emit_id_if_before(index))
                    return true;
                if (has_id && index == id_index)
                    id_emitted = true;
                if (visitor(instances[index]))
                    return true;
            }
        }
        if (has_id && !id_emitted && visitor(instances[id_index]))
            return true;
        return false;
    }
    void register_instance_store(const InstancePtr &instance) {
        if (instance)
            instance_store_owners.insert_or_assign(&instance->vars, instance.get());
    }
    void unregister_instance_store(const InstancePtr &instance) {
        if (instance)
            instance_store_owners.erase(&instance->vars);
    }
    std::vector<InstancePtr> &targets(int target, const InstancePtr &self, const InstancePtr &other) {
        auto &out = depth == 0 ? target_fallback : scratch_at(depth - 1).targets;
        out.clear();
        if (target == -1) {
            if (self)
                out.push_back(self);
            return out;
        }
        if (target == -2) {
            if (other && other->alive)
                out.push_back(other);
            return out;
        }
        if (out.capacity() < std::min(instances.size(), std::size_t{64}))
            out.reserve(std::min(instances.size(), std::size_t{64}));
        visit_target_candidates(target, [&](const InstancePtr &instance) {
            if (instance->alive && !instance->deactivated)
                out.push_back(instance);
            return false;
        });
        return out;
    }
    bool visit_active_targets_cb(int target, const InstancePtr &self, const InstancePtr &other,
                                 bool (*cb)(const InstancePtr &, void *), void *ctx) {
        if (target == -1)
            return self ? cb(self, ctx) : false;
        if (target == -2)
            return (other && other->alive) ? cb(other, ctx) : false;
        if (target == -3) {
            for (const auto &instance : instances)
                if (instance->alive && !instance->deactivated && cb(instance, ctx))
                    return true;
            return false;
        }
        ensure_object_instance_index();
        const std::vector<std::size_t> *object_instances = nullptr;
        if (target >= 0 && static_cast<std::size_t>(target) < object_instance_indices.size())
            object_instances = &object_instance_indices[static_cast<std::size_t>(target)];
        const auto id_it = (target >= min_instance_id && target <= max_instance_id)
                               ? instance_id_indices.find(target)
                               : instance_id_indices.end();
        const bool has_id = id_it != instance_id_indices.end();
        const std::size_t id_index = has_id ? id_it->second : 0;
        bool id_emitted = false;
        if (object_instances) {
            for (const auto index : *object_instances) {
                if (has_id && !id_emitted && id_index < index) {
                    id_emitted = true;
                    const auto &inst = instances[id_index];
                    if (inst->alive && !inst->deactivated && cb(inst, ctx))
                        return true;
                }
                if (has_id && index == id_index)
                    id_emitted = true;
                const auto &inst = instances[index];
                if (inst->alive && !inst->deactivated && cb(inst, ctx))
                    return true;
            }
        }
        if (has_id && !id_emitted) {
            const auto &inst = instances[id_index];
            if (inst->alive && !inst->deactivated && cb(inst, ctx))
                return true;
        }
        return false;
    }
    template <typename Visitor>
    bool visit_active_targets(int target, const InstancePtr &self, const InstancePtr &other, Visitor &&visitor) {
        return visit_active_targets_cb(
            target, self, other,
            [](const InstancePtr &instance, void *ctx) -> bool {
                return (*static_cast<Visitor *>(ctx))(instance);
            },
            &visitor);
    }
    Instance *first_target(int target, const InstancePtr &self, const InstancePtr &other) {
        if (target == -1)
            return self.get();
        if (target == -2)
            return other && other->alive ? other.get() : nullptr;
        Instance *found = nullptr;
        visit_target_candidates(target, [&](const InstancePtr &instance) {
            if (instance->alive && !instance->deactivated) {
                found = instance.get();
                return true;
            }
            return false;
        });
        return found;
    }
    Instance *first_target_for_variable(int target, const InstancePtr &self, const InstancePtr &other) {
        if (target == -1)
            return self.get();
        if (target == -2)
            return other.get();
        // instance_destroy marks an instance dead immediately, but GameMaker keeps
        // its variables available until the calling event unwinds.  Destroyed
        // instances remain in this vector until the end of the frame, so allow a
        // direct variable read to resolve that pending instance during nested
        // event/script calls.
        Instance *first_alive = nullptr;
        Instance *first_any = nullptr;
        Instance *first_active = nullptr;
        visit_target_candidates(target, [&](const InstancePtr &instance) {
            if (!first_any)
                first_any = instance.get();
            if (!instance->alive)
                return false;
            if (!first_alive)
                first_alive = instance.get();
            if (!instance->deactivated) {
                first_active = instance.get();
                return true;
            }
            return false;
        });
        return first_active ? first_active : (first_alive ? first_alive : first_any);
    }
    /// Default scalar value when reading a built-in numeric instance property
    /// from a missing or `noone` target so arithmetic on it stays numeric.
    static Value missing_target_builtin_default(std::string_view name) {
        if (name == "id")
            return std::int32_t{-4};
        if (name == "sprite_index" || name == "mask_index" || name == "path_index" || name == "timeline_index" ||
            name == "object_index" || name == "layer" || name == "alarm")
            return std::int32_t{-1};
        if (name == "image_xscale" || name == "image_yscale" || name == "image_alpha" || name == "path_scale" ||
            name == "timeline_speed")
            return 1.0;
        if (name == "image_blend")
            return std::int32_t{0xffffff};
        if (name == "gravity_direction")
            return 270.0;
        static constexpr std::array<std::string_view, 25> zero_builtins = {
            "x",          "y",           "xprevious",   "yprevious",        "xstart",         "ystart",
            "hspeed",     "vspeed",      "speed",       "direction",        "friction",       "gravity",
            "depth",      "visible",     "solid",       "persistent",       "image_index",    "image_speed",
            "image_angle","path_position","path_speed", "path_orientation", "path_endaction", "timeline_position",
            "image_number"};
        if (std::find(zero_builtins.begin(), zero_builtins.end(), name) != zero_builtins.end())
            return 0.0;
        return std::monostate{};
    }
    CollisionRoute collision_event(int source, int target) {
        const auto key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(source)) << 32) |
                         static_cast<std::uint32_t>(target);
        if (const auto found = collision_routes.find(key); found != collision_routes.end())
            return found->second;
        const auto remember = [&](CollisionRoute route) {
            if (collision_routes.size() < 65536)
                collision_routes.emplace(key, route);
            return route;
        };
        for (std::size_t guard = 0;
             source >= 0 && static_cast<std::size_t>(source) < objects.size() && guard < objects.size();
             ++guard) {
            int other = target;
            for (std::size_t tg = 0;
                 other >= 0 && static_cast<std::size_t>(other) < objects.size() && tg < objects.size();
                 ++tg) {
                if (find_event(objects[static_cast<std::size_t>(source)], {4, other}))
                    return remember({source, other});
                other = objects[static_cast<std::size_t>(other)].parent;
            }
            source = objects[static_cast<std::size_t>(source)].parent;
        }
        return remember({});
    }
    void event(const InstancePtr &inst, int type, int subtype, int object = -1, const InstancePtr &other = {}) {
        const bool profile_draw_event = profile_tick_timing && type == 8;
        const auto draw_event_start =
            profile_draw_event ? ProfileClock::now() : ProfileClock::time_point{};
        struct DrawEventProfileGuard {
            double &total;
            std::size_t &depth;
            bool enabled;
            ProfileClock::time_point start;
            DrawEventProfileGuard(double &total_value,
                                  std::size_t &depth_value,
                                  bool is_enabled,
                                  ProfileClock::time_point start_value)
                : total(total_value), depth(depth_value), enabled(is_enabled), start(start_value) {
                if (enabled)
                    ++depth;
            }
            ~DrawEventProfileGuard() {
                if (enabled) {
                    --depth;
                    total +=
                        std::chrono::duration<double, std::milli>(ProfileClock::now() - start)
                            .count();
                }
            }
        } draw_event_profile_guard{last_draw_event_ms, draw_event_depth, profile_draw_event,
                                   draw_event_start};
        if (!inst || !inst->alive || inst->deactivated)
            return;
        // In ordinary event execution, GML's `other` resolves to the current
        // scope. Collision and nested-scope events pass their explicit target.
        const InstancePtr &effective_other = other ? other : inst;
        const int start = object < 0 ? inst->object : object;
        if (start < 0 || static_cast<std::size_t>(start) >= objects.size())
            return;
        const auto &definition = objects[static_cast<std::size_t>(start)];
        int owner = -1;
        int fast_code = -2;
        if (type == 3 && subtype >= 0 && subtype < 3) {
            owner = definition.step_owners[static_cast<std::size_t>(subtype)];
            fast_code = definition.step_code[static_cast<std::size_t>(subtype)];
        } else if (type == 8 && subtype == 0) {
            owner = definition.draw_owner;
            fast_code = definition.draw_code;
        } else if (type == 7 && subtype >= 0 && subtype < 64) {
            const std::size_t slot = (static_cast<std::size_t>(start) * 31u + static_cast<std::size_t>(subtype)) & 31u;
            auto &entry = other_event_cache_[slot];
            if (entry.obj == start && entry.subtype == subtype) {
                owner = entry.owner;
                fast_code = entry.code;
            } else {
                owner = find_event_owner(definition, {type, subtype});
                int resolved_code = -2;
                if (owner >= 0) {
                    if (const auto *ec = find_event(objects[static_cast<std::size_t>(owner)], {type, subtype});
                        ec && ec->code.size() == 1)
                        resolved_code = ec->code[0];
                }
                entry = OtherEventCacheEntry{start, subtype, owner, resolved_code};
                fast_code = resolved_code;
            }
        } else {
            owner = find_event_owner(definition, {type, subtype});
        }
        if (owner < 0)
            return;
#if !REGML_WIIU
        if (fast_code >= 0) {
            event_stack.push_back({type, subtype, owner});
            struct Guard {
                std::vector<EventFrame> &frames;
                ~Guard() { frames.pop_back(); }
            } guard{event_stack};
            execute(fast_code, inst, {}, effective_other);
            return;
        }
#endif
        const auto *event_code = find_event(objects[static_cast<std::size_t>(owner)], {type, subtype});
        if (!event_code)
            throw Error(ErrorKind::vm, "event owner has no matching event code");
#if REGML_WIIU
        for (const auto entry : event_code->code)
            wiiu_load_trace(std::string("event-code object=") + std::string(definition.name) +
                            " owner=" + std::string(objects[static_cast<std::size_t>(owner)].name) +
                            " code=" + std::to_string(entry) +
                            " name=" + std::string(package.code_name(static_cast<std::size_t>(entry))));
#endif
        event_stack.push_back({type, subtype, owner});
        struct Guard {
            std::vector<EventFrame> &frames;
            ~Guard() { frames.pop_back(); }
        } guard{event_stack};
        for (const auto entry : event_code->code)
            execute(entry, inst, {}, effective_other);
    }
    void dispatch_video_async_event(std::string_view event_type) {
        const int map_id = next_ds++;
        auto [async_map, inserted] = maps.try_emplace(map_id);
        (void)inserted;
        async_map->second.set({true, "type"}, Value{std::string(event_type)}, false);

        const Value previous_async_load = engine.at("async_load");
        engine["async_load"] = std::int32_t{map_id};
        const auto event_targets = instances;
        try {
            for (const auto &target : event_targets) {
                if (target->alive &&
                    find_event_owner(objects[static_cast<std::size_t>(target->object)], {7, 70}) >= 0)
                    event(target, 7, 70);
            }
        } catch (...) {
            engine["async_load"] = previous_async_load;
            maps.erase(map_id);
            throw;
        }
        engine["async_load"] = previous_async_load;
        maps.erase(map_id);
    }
    int audio_recorder_count() const {
#if REGML_WITH_SDL2 && !REGML_WEB
        if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
            return 0;
        return std::max(0, SDL_GetNumAudioDevices(SDL_TRUE));
#else
        return 0;
#endif
    }
#if REGML_WITH_SDL2 && !REGML_WEB
    static void recorder_callback(void *context, Uint8 *stream, int length) noexcept {
        auto *recorder = static_cast<AudioRecorderInput *>(context);
        if (!recorder || length <= 0)
            return;
        constexpr std::size_t max_pending = 128 * 1024;
        const auto available = max_pending - std::min(max_pending, recorder->pending.size());
        const auto count = std::min<std::size_t>(available, static_cast<std::size_t>(length));
        const auto frame_bytes = std::max<unsigned>(1, recorder->format.channels) * sizeof(std::int16_t);
        const auto aligned_count = count - count % frame_bytes;
        if (!aligned_count)
            return;
        try {
            recorder->pending.insert(recorder->pending.end(), stream, stream + aligned_count);
        } catch (...) {
        }
    }
#endif
    void service_audio_recorders() {
#if REGML_WITH_SDL2 && !REGML_WEB
        if (audio_recorders.empty())
            return;
        std::vector<int> channels;
        channels.reserve(audio_recorders.size());
        for (const auto &[channel, recorder] : audio_recorders) {
            (void)recorder;
            channels.push_back(channel);
        }
        for (const auto channel : channels) {
            const auto found = audio_recorders.find(channel);
            if (found == audio_recorders.end() || !found->second.device)
                continue;
            auto &recorder = found->second;
            std::vector<Uint8> raw;
            SDL_LockAudioDevice(recorder.device);
            try {
                raw = recorder.pending;
                recorder.pending.clear();
            } catch (...) {
                SDL_UnlockAudioDevice(recorder.device);
                throw;
            }
            SDL_UnlockAudioDevice(recorder.device);
            if (raw.empty() || recorder.format.freq <= 0 || recorder.format.channels == 0)
                continue;
            const auto frame_bytes =
                static_cast<std::size_t>(recorder.format.channels) * sizeof(std::int16_t);
            const auto input_frames = raw.size() / frame_bytes;
            const auto *input = reinterpret_cast<const std::int16_t *>(raw.data());
            std::vector<std::int16_t> mono;
            mono.reserve(input_frames * 16000 / static_cast<std::size_t>(recorder.format.freq) + 2);
            for (std::size_t frame = 0; frame < input_frames; ++frame) {
                std::int32_t sum = 0;
                for (unsigned channel_index = 0; channel_index < recorder.format.channels; ++channel_index)
                    sum += input[frame * recorder.format.channels + channel_index];
                const auto sample = static_cast<std::int16_t>(sum / recorder.format.channels);
                recorder.resample_phase += 16000;
                while (recorder.resample_phase >= static_cast<std::uint64_t>(recorder.format.freq)) {
                    recorder.resample_phase -= static_cast<std::uint64_t>(recorder.format.freq);
                    mono.push_back(sample);
                }
            }
            if (mono.empty())
                continue;
            const int buffer_id = next_buffer++;
            GameBuffer audio_buffer;
            audio_buffer.bytes.resize(mono.size() * sizeof(std::int16_t));
            for (std::size_t sample = 0; sample < mono.size(); ++sample) {
                const auto encoded = static_cast<std::uint16_t>(mono[sample]);
                audio_buffer.bytes[sample * 2] = static_cast<std::uint8_t>(encoded);
                audio_buffer.bytes[sample * 2 + 1] = static_cast<std::uint8_t>(encoded >> 8);
            }
            buffers.emplace(buffer_id, std::move(audio_buffer));
            const int map_id = next_ds++;
            auto [async_map, inserted] = maps.try_emplace(map_id);
            (void)inserted;
            async_map->second.set({true, "buffer_id"}, Value{std::int32_t{buffer_id}}, false);
            async_map->second.set({true, "channel_index"}, Value{std::int32_t{channel}}, false);
            async_map->second.set({true, "data_len"}, Value{static_cast<double>(mono.size() * 2)}, false);
            const auto previous_async_load = engine.at("async_load");
            engine["async_load"] = std::int32_t{map_id};
            const auto event_targets = instances;
            try {
                for (const auto &target : event_targets)
                    if (target->alive &&
                        find_event_owner(objects[static_cast<std::size_t>(target->object)], {7, 73}) >= 0)
                        event(target, 7, 73);
            } catch (...) {
                engine["async_load"] = previous_async_load;
                maps.erase(map_id);
                buffers.erase(buffer_id);
                throw;
            }
            engine["async_load"] = previous_async_load;
            maps.erase(map_id);
            buffers.erase(buffer_id);
        }
#endif
    }
    void enter(int id) {
#if REGML_WIIU
        wiiu_load_trace(std::string("enter.begin room=") + std::to_string(id));
#endif
        if (id < 0 || static_cast<std::size_t>(id) >= rooms.size())
            throw Error(ErrorKind::vm, "room ID out of range");
        if (depth == 0) {
#if REGML_DSI
            if (linked.lazy_programs && linked.decoded_program_bytes > 768 * 1024)
                linked.release_programs();
#else
            linked.release_programs();
#endif
        }
        tick_instances.assign(instances.begin(), instances.end());
        const auto &previous = tick_instances;
        for (auto &i : previous)
            if (i->alive)
                event(i, 7, 5);
        if (current_room >= 0) {
            if (number(engine.at("room_persistent")) != 0) {
                SavedRoom saved;
                for (const auto &i : instances)
                    if (i->alive && number(i->var_at("persistent")) == 0)
                        saved.instances.push_back(i);
                for (const auto &[key, value] : engine)
                    if (key.starts_with("view_") || key == "room_width" || key == "room_height" ||
                        key == "room_speed" || key == "room_persistent")
                        saved.engine[key] = value;
                saved_rooms[current_room] = std::move(saved);
            } else
                saved_rooms.erase(current_room);
        }
        object_instance_index_dirty = true;
        spatial_grid_built = false;
        std::erase_if(instances, [&](const auto &i) {
            const bool remove = !i->alive || number(i->var_at("persistent")) == 0;
            if (remove)
                unregister_instance_store(i);
            return remove;
        });
        ++store_death_epoch;
        bump_shared_cache_generation();
#if REGML_LOW_MEMORY
        // only the current room needs its placements, views, and tiles loaded
        if (current_room >= 0) {
            auto &previous_room = rooms[static_cast<std::size_t>(current_room)];
            std::vector<Placement>{}.swap(previous_room.instances);
            std::vector<RoomLayer>{}.swap(previous_room.layers);
            FlatMap<int, std::size_t>{}.swap(previous_room.layer_indices);
            VariableStore{}.swap(previous_room.views);
            std::vector<Background>{}.swap(previous_room.backgrounds);
            std::vector<Tile>{}.swap(previous_room.tiles);
            previous_room.payload_loaded = false;
        }
        wiiu_load_trace("room-payload.begin");
#if REGML_DSI
        // stop fucking EVERY cache on room swap unless ram is rather tight?
        if (static_cast<std::size_t>(mallinfo().fordblks) < 768u * 1024u) {
            if (depth == 0)
                linked.release_programs();
            else
                linked.release_programs(std::span<const std::size_t>(active_program_stack.data(), depth));
            evict_program_exec_meta();
            shrink_vm_scratch(depth);
            assets.evict_cpu_caches();
        }
#endif
        std::vector<InstancePtr>{}.swap(tick_instances);
        dsi_er_step = 1;
        load_room_payload(rooms[static_cast<std::size_t>(id)]);
        dsi_er_step = 2;
        wiiu_load_trace("room-payload.end");
        if (!load_chunks.empty())
            std::unordered_map<std::string, std::vector<std::uint8_t>>{}.swap(load_chunks);
#endif
        current_room = id;
        pending_room = -1;
        const auto &room = rooms[static_cast<std::size_t>(id)];
        engine["room"] = std::int32_t{id};
        engine["room_width"] = std::int32_t{room.width};
        engine["room_height"] = std::int32_t{room.height};
        engine["room_speed"] = room.speed;
        engine["room_persistent"] = std::int32_t{room.persistent};
        for (const auto &[key, value] : room.views)
            engine[key] = value;
        for (int view = 0; view < 8; ++view) {
            const auto suffix = "[" + std::to_string(view) + "]";
            engine["view_camera" + suffix] = std::int32_t{view};
            auto &camera = cameras[view];
            auto view_number = [&](std::string_view field, double fallback = 0.0) {
                const auto found = engine.find(std::string(field) + suffix);
                return found == engine.end() ? fallback : value_number(found->second);
            };
            camera.x = view_number("view_xview");
            camera.y = view_number("view_yview");
            camera.width = view_number("view_wview");
            camera.height = view_number("view_hview");
            camera.angle = 0;
            camera.border_x = view_number("view_hborder");
            camera.border_y = view_number("view_vborder");
            camera.speed_x = view_number("view_hspeed");
            camera.speed_y = view_number("view_vspeed");
            camera.target = static_cast<int>(view_number("view_object", -1));
            if (!engine.contains("view_surface_id" + suffix))
                engine["view_surface_id" + suffix] = std::int32_t{-1};
        }
        event_budget = 0;
        placed_instances.clear();
#if REGML_DSI
        if (placed_instances.capacity() > room.instances.size() * 2 + 64)
            std::vector<InstancePtr>{}.swap(placed_instances);
#endif
        if (placed_instances.capacity() < room.instances.size())
            placed_instances.reserve(room.instances.size());
        if (instances.size() < 10000)
            instances.reserve(std::min<std::size_t>(10000, instances.size() + room.instances.size()));
        const auto saved = saved_rooms.find(id);
        if (saved != saved_rooms.end()) {
            instances.insert(instances.end(), saved->second.instances.begin(), saved->second.instances.end());
            for (const auto &instance : saved->second.instances)
                register_instance_store(instance);
            for (const auto &[key, value] : saved->second.engine)
                engine[key] = value;
            saved_rooms.erase(saved);
        } else {
            wiiu_load_trace("room-instances.begin");
            dsi_er_step = 3;
            for (const auto &p : room.instances)
                placed_instances.push_back(make(p));
            dsi_er_step = 4;
            wiiu_load_trace("room-events.begin");
            for (std::size_t i = 0; i < placed_instances.size(); ++i) {
                const auto &p = room.instances[i];
#if REGML_WIIU
                const auto instance_stage =
                    std::string("instance=") + std::to_string(i) + " object=" + std::to_string(p.object);
                wiiu_load_trace(instance_stage + " event14.begin");
#endif
                event(placed_instances[i], 14, 0);
#if REGML_WIIU
                wiiu_load_trace(instance_stage + " event14.end");
#endif
                if (p.precreate >= 0) {
#if REGML_WIIU
                    wiiu_load_trace(instance_stage + " precreate=" + std::to_string(p.precreate));
#endif
                    execute(p.precreate, placed_instances[i], {});
#if REGML_WIIU
                    wiiu_load_trace(instance_stage + " precreate.end");
#endif
                }
#if REGML_WIIU
                wiiu_load_trace(instance_stage + " create-event.begin");
#endif
                event(placed_instances[i], 0, 0);
#if REGML_WIIU
                wiiu_load_trace(instance_stage + " create-event.end");
#endif
                if (p.create >= 0) {
#if REGML_WIIU
                    wiiu_load_trace(instance_stage + " create=" + std::to_string(p.create));
#endif
                    execute(p.create, placed_instances[i], {});
#if REGML_WIIU
                    wiiu_load_trace(instance_stage + " create.end");
#endif
                }
            }
            if (room.create >= 0 && !placed_instances.empty())
                execute(room.create, placed_instances[0], {});
            wiiu_load_trace("room-events.end");
        }
        tick_instances.assign(instances.begin(), instances.end());
        const auto &snapshot = tick_instances;
        if (!game_started) {
            game_started = true;
            for (auto &i : snapshot)
                event(i, 7, 2);
        }
        for (auto &i : snapshot)
            event(i, 7, 4);
        wiiu_load_trace("enter.end");
#if REGML_DSI
        regml::dsi_perf_log_printf("ROOM id=%d name=%.*s inst=%zu tiles=%zu fr=%zu\n",
                                   id, static_cast<int>(room.name.size()), room.name.data(),
                                   instances.size(), room.tiles.size(),
                                   static_cast<std::size_t>(mallinfo().fordblks));
        regml::dsi_perf_log_flush();
#endif
        dsi_er_step = 0;
        std::cout << "Entered room " << id << ": " << room.name << " (" << instances.size() << " instances)"
                  << std::endl;
    }
    [[gnu::always_inline]] static inline bool itcm_scalar_num(const Value &v, double &out) noexcept {
        if (v.is_int32()) { out = static_cast<double>(v.as_int32()); return true; }
        if (v.is_double()) { out = v.as_double(); return true; }
        if (v.is_bool()) { out = v.as_bool() ? 1.0 : 0.0; return true; }
        return false;
    }
    [[gnu::always_inline]] static inline Value *itcm_lookup_cached(
        VmScratch &scratch, std::uint32_t var_gen, std::uint32_t sym_id,
        VariableStore *target_store, std::uint32_t engine_gen, bool check_engine = false) noexcept {
        const auto &vc = scratch.variable_cache[sym_id & VmScratch::kVarCacheMask];
        if (vc.generation == var_gen && vc.symbol == sym_id && vc.store == target_store && vc.value != nullptr &&
            vc.store_generation == target_store->generation() &&
            (!check_engine || vc.engine_size == engine_gen))
            return vc.value;
        return nullptr;
    }
    [[gnu::noinline, gnu::cold, gnu::optimize("Os")]] [[noreturn]] static void throw_event_budget_exhausted(std::uint32_t offset) {
        throw Error(ErrorKind::vm, "event instruction budget exhausted", offset);
    }
    [[gnu::noinline]] static Value concat_strings_slow(std::string_view a, std::string_view b) {
        std::string result;
        result.reserve(a.size() + b.size());
        result.append(a).append(b);
        return Value{std::move(result)};
    }
    [[gnu::always_inline]] static void inline_i32_mul(std::int32_t a, std::int32_t b, Value &out) noexcept {
        std::int32_t r = 0;
        if (!__builtin_mul_overflow(a, b, &r)) [[likely]]
            out = Value::from_raw_bits(Value::kNanBoxPrefix | Value::kTagImm | Value::kImmInt32Subtag | static_cast<std::uint32_t>(r));
        else
            out = Value(static_cast<double>(a) * static_cast<double>(b));
    }
    [[gnu::always_inline]] static void inline_i32_addsub(bool is_sub, std::int32_t a, std::int32_t b, Value &out) noexcept {
        std::int32_t r = 0;
        const bool ov = is_sub ? __builtin_sub_overflow(a, b, &r) : __builtin_add_overflow(a, b, &r);
        if (!ov) [[likely]]
            out = Value::from_raw_bits(Value::kNanBoxPrefix | Value::kTagImm | Value::kImmInt32Subtag | static_cast<std::uint32_t>(r));
        else
            out = Value(is_sub ? (static_cast<double>(a) - static_cast<double>(b)) : (static_cast<double>(a) + static_cast<double>(b)));
    }
#if REGML_DSI
    [[gnu::section(".itcm"), gnu::noinline, gnu::target("arm")]]
#endif
    bool execute_fast_itcm(int code,
                           const Program &program,
                           const ProgramExecMeta &exec_meta,
                           VmScratch &scratch,
                           InstancePtr &self,
                           InstancePtr &other,
                           StructPtr &struct_self,
                           std::size_t &pc,
                           std::size_t &instruction_index_out,
                           DataType &current_stack_type,
                           std::size_t &executed_in_code_out,
                           Value &out_result) {
        (void)code;
        std::size_t instruction_index = instruction_index_out;
        std::size_t executed_in_code = executed_in_code_out;
        std::size_t local_eb = event_budget;
        auto &stack = scratch.stack;
        auto &stack_types = scratch.stack_types;
        auto &locals = scratch.locals;
        auto *const local_slots = &scratch.local_slots[0];
        auto *const local_slot_present = &scratch.local_slot_present[0];
        const auto *ins_arr = program.instructions.data();
        const std::size_t n_ins = program.instructions.size();
        const auto *branch_targets = exec_meta.branch_targets.data();
        const auto *vm_arr = var_meta_.data();
        const std::size_t vm_count = var_meta_.size();
        const auto *fn_targets = function_targets_.data();
        const std::size_t fn_target_count = function_targets_.size();
        const std::uint32_t var_gen = scratch.variable_cache_generation;

        auto scalar_num = [](const Value &v, double &out) noexcept -> bool {
            return itcm_scalar_num(v, out);
        };

        auto small_int = [](const Value &v, int &out) noexcept -> bool {
            if (v.is_int32()) { out = v.as_int32(); return true; }
            if (v.is_double()) {
                const double d = v.as_double();
                if (std::isfinite(d) && d >= -2147483648.0 && d <= 2147483647.0) {
                    const int i = static_cast<int>(d);
                    if (static_cast<double>(i) == d) { out = i; return true; }
                }
            }
            return false;
        };

        auto lookup_cached_var = [&](std::uint32_t sym_id, VariableStore *target_store,
                                     bool check_engine = false) noexcept -> Value * {
            return itcm_lookup_cached(scratch, var_gen, sym_id, target_store, engine.generation(), check_engine);
        };
        auto get_var = [&](std::uint32_t sym_id, VariableStore *target_store, Instance *target_inst,
                           bool create, bool check_engine) -> Value * {
            if (Value *cached = lookup_cached_var(sym_id, target_store, check_engine))
                return cached;
            Value *resolved = lookup_or_create_store_var(sym_id, target_store, target_inst, create,
                                                         check_engine);
            if (resolved) {
                scratch.variable_cache[sym_id & VmScratch::kVarCacheMask] = {
                    target_store, resolved, sym_id, var_gen,
                    engine.generation(), target_store->generation()};
            }
            return resolved;
        };
        auto get_engine_indexed = [&](std::uint32_t sym_id, int index, bool create) -> Value * {
            const auto engine_gen = engine.generation();
            auto &entry = scratch.flat_cache
                [((sym_id * 2654435761U) ^ (static_cast<std::uint32_t>(index) * 40503U)) & VmScratch::kFlatCacheMask];
            if (entry.value && entry.symbol == sym_id && entry.index == index &&
                entry.engine_size == engine_gen)
                return entry.value;
            const auto base = linked.variables[sym_id].name;
            std::string key;
            key.reserve(base.size() + 14);
            key.append(base);
            key.push_back('[');
            char digits[16];
            const auto converted = std::to_chars(digits, digits + sizeof(digits), index);
            key.append(digits, converted.ptr);
            key.push_back(']');
            Value *value = nullptr;
            const auto found = engine.find(key);
            if (found != engine.end())
                value = &found->second;
            else if (create)
                value = &engine.emplace(key, Value{}).first->second;
            if (value)
                entry = {value, sym_id, index, engine.generation()};
            return value;
        };
        auto missing_default = [&](const VarMeta &vm, std::uint32_t sym_id) -> Value {
            return vm.is_u_or_tex() ? Value{std::int32_t{-1}} : Value{std::int32_t{0}};
        };
        auto read_instance_value = [&](Instance *inst, std::uint32_t sym_id, const VarMeta &vm) -> Value {
            if (vm.builtin_field != BuiltinField::none)
                return *inst->builtin_by_id(vm.builtin_field);
            if (const Value *vp = get_var(sym_id, &inst->vars, inst, false, true))
                return *vp;
            return missing_default(vm, sym_id);
        };
        auto write_instance_value = [&](Instance *inst, std::uint32_t sym_id, const VarMeta &vm,
                                        const Value &value) -> bool {
            const auto &name = linked.variables[sym_id].name;
            if (vm.builtin_field != BuiltinField::none) {
                *inst->builtin_by_id(vm.builtin_field) = value;
                if (vm.is_physics_sync()) {
                    if (name == "speed" || name == "direction") {
                        double c = 1.0, s = 0.0;
                        fast_sincos_deg(value_number(inst->v_direction), c, s);
                        const double spd = value_number(inst->v_speed);
                        inst->v_hspeed = spd * c;
                        inst->v_vspeed = -spd * s;
                    } else if (name == "hspeed" || name == "vspeed") {
                        update_polar_from_velocity(value_number(inst->v_hspeed), value_number(inst->v_vspeed),
                                                   inst->v_speed, inst->v_direction);
                    }
                }
                if (vm.is_geometry_or_depth()) {
                    note_instance_geometry_write_inst(inst, name);
                    if (vm.builtin_field == BuiltinField::depth)
                        inst->manual_depth = true;
                    else if (vm.builtin_field == BuiltinField::layer)
                        inst->manual_depth = false;
                }
                return true;
            }
            if (Value *vp = get_var(sym_id, &inst->vars, inst, true, true)) {
                *vp = value;
                return true;
            }
            return false;
        };
        auto read_scope_value = [&](std::uint32_t sym_id, int scope, const VarMeta &vm, Value &out) -> bool {
            const auto &name = linked.variables[sym_id].name;
            if (scope == -5) {
                if (const Value *vp = get_var(sym_id, &globals, nullptr, false, false))
                    out = *vp;
                else
                    out = missing_default(vm, sym_id);
                return true;
            }
            if (scope == -7 || vm.local_name) {
                if (const Value *vp = lookup_cached_var(sym_id, &locals))
                    out = *vp;
                else
                    out = vm.argument_digit_name ? Value{std::monostate{}} : Value{std::int32_t{0}};
                return true;
            }
            if (vm.is_engine()) {
                if (const Value *vp = lookup_engine_var(sym_id, false))
                    out = *vp;
                else
                    out = missing_default(vm, sym_id);
                return true;
            }
            if (scope == -1 && !self) {
                if (const Value *vp = get_var(sym_id, &globals, nullptr, false, false))
                    out = *vp;
                else
                    out = missing_default(vm, sym_id);
                return true;
            }
            if ((scope == -1 || scope == -6) && self) {
                out = read_instance_value(self.get(), sym_id, vm);
                return true;
            }
            if (scope == -2) {
                if (other)
                    out = read_instance_value(other.get(), sym_id, vm);
                else
                    out = missing_target_builtin_default(name);
                return true;
            }
            if (scope >= 0) {
                if (Instance *found = first_target_for_variable(scope, self, other))
                    out = read_instance_value(found, sym_id, vm);
                else
                    out = missing_target_builtin_default(name);
                return true;
            }
            return false;
        };
        auto write_scope_value = [&](std::uint32_t sym_id, int scope, const VarMeta &vm,
                                     const Value &value) -> bool {
            const auto &name = linked.variables[sym_id].name;
            if (scope == -5) {
                Value *vp = get_var(sym_id, &globals, nullptr, true, false);
                if (!vp)
                    return false;
                *vp = value;
                return true;
            }
            if (scope == -7 || vm.local_name) {
                if (Value *vp = get_var(sym_id, &locals, nullptr, true, false)) {
                    *vp = value;
                    return true;
                }
                return false;
            }
            if (vm.is_engine()) {
                Value *vp = lookup_engine_var(sym_id, true);
                if (!vp)
                    return false;
                *vp = value;
                if (name == "room")
                    pending_room = number(*vp);
                return true;
            }
            if (scope == -1 && !self) {
                Value *vp = get_var(sym_id, &globals, nullptr, true, false);
                if (!vp)
                    return false;
                *vp = value;
                return true;
            }
            if ((scope == -1 || scope == -6) && self)
                return write_instance_value(self.get(), sym_id, vm, value);
            if (scope == -2) {
                if (other)
                    return write_instance_value(other.get(), sym_id, vm, value);
                return true;
            }
            if (scope >= 0) {
                visit_target_candidates(scope, [&](const InstancePtr &inst) {
                    if (inst->alive && !inst->deactivated)
                        write_instance_value(inst.get(), sym_id, vm, value);
                    return false;
                });
                return true;
            }
            return false;
        };
        auto fast_read_scoped = [&](std::uint32_t sym_id, int scope, const VarMeta &vm,
                                    Value &out) -> bool {
            if (scope == -1 && self) {
                if (vm.builtin_field != BuiltinField::none) {
                    out = *self->builtin_by_id(vm.builtin_field);
                    return true;
                }
                if (!vm.is_engine() && !vm.local_name) {
                    if (const Value *vp = itcm_lookup_cached(scratch, var_gen, sym_id, &self->vars,
                                                             engine.generation(), true)) {
                        out = *vp;
                        return true;
                    }
                }
            } else if (scope == -5) {
                if (const Value *vp = itcm_lookup_cached(scratch, var_gen, sym_id, &globals, 0, false)) {
                    out = *vp;
                    return true;
                }
            }
            return read_scope_value(sym_id, scope, vm, out);
        };
        auto fast_write_scoped = [&](std::uint32_t sym_id, int scope, const VarMeta &vm,
                                     const Value &value) -> bool {
            if (scope == -1 && self) {
                if (vm.builtin_field == BuiltinField::none && !vm.is_engine() && !vm.local_name) {
                    if (Value *vp = itcm_lookup_cached(scratch, var_gen, sym_id, &self->vars,
                                                       engine.generation(), true)) {
                        *vp = value;
                        return true;
                    }
                }
            } else if (scope == -5) {
                if (Value *vp = itcm_lookup_cached(scratch, var_gen, sym_id, &globals, 0, false)) {
                    *vp = value;
                    return true;
                }
            }
            return write_scope_value(sym_id, scope, vm, value);
        };
        auto slot_present = [&](std::uint16_t slot) noexcept -> bool {
            return slot < VmScratch::kMaxLocalSlots &&
                   (local_slot_present[slot >> 6] & (std::uint64_t{1} << (slot & 63))) != 0;
        };
        auto slot_mark_present = [&](std::uint16_t slot) {
            local_slot_present[slot >> 6] |= std::uint64_t{1} << (slot & 63);
            if (static_cast<std::size_t>(slot) + 1 > scratch.local_slot_used)
                scratch.local_slot_used = static_cast<std::size_t>(slot) + 1;
        };

        const bool track_types = exec_meta.needs_stack_types;
        auto bail = [&](int bail_line = __builtin_LINE()) {
            (void)bail_line;
            if (instruction_index < n_ins) {
                pc = ins_arr[instruction_index].offset;
                if (instruction_index < exec_meta.stack_types.size())
                    current_stack_type = exec_meta.stack_types[instruction_index];
            } else {
                pc = program.byte_length;
            }
            if (!track_types) stack_types.assign(stack.size(), DataType::variable);
            instruction_index_out = instruction_index;
            executed_in_code_out = executed_in_code;
            event_budget = local_eb;
            return false;
        };

        auto pop_value = [&]() noexcept -> Value {
            Value value = std::move(stack.back());
            stack.pop_back();
            if (track_types) stack_types.pop_back();
            return value;
        };

        const auto *super_arr = exec_meta.super_ops.size() == n_ins ? exec_meta.super_ops.data() : nullptr;
        while (instruction_index < n_ins) {
            if (super_arr) {
                const auto &sup = super_arr[instruction_index];
                if (sup.kind != ProgramExecMeta::SuperOp::Kind::none) {
                    using SK = ProgramExecMeta::SuperOp::Kind;
                    if (sup.kind == SK::push_i32_pop_local) {
                        local_slots[sup.dst_slot] = sup.imm;
                        slot_mark_present(sup.dst_slot);
                        instruction_index += 2;
                        executed_in_code += 2;
                        local_eb += 2;
                        continue;
                    }
                    if (sup.kind == SK::push_local_pop_local) {
                        local_slots[sup.dst_slot] =
                            slot_present(sup.src_slot) ? local_slots[sup.src_slot] : Value{std::int32_t{0}};
                        slot_mark_present(sup.dst_slot);
                        instruction_index += 2;
                        executed_in_code += 2;
                        local_eb += 2;
                        continue;
                    }
                    if (sup.kind == SK::push_local_push_i32_addsub_pop) {
                        const bool present = slot_present(sup.src_slot);
                        if (!present || local_slots[sup.src_slot].is_int32()) {
                            const std::int32_t ia = present ? local_slots[sup.src_slot].as_int32() : 0;
                            Value res;
                            inline_i32_addsub(sup.aux == 1, ia, sup.imm, res);
                            {
                                local_slots[sup.dst_slot] = res;
                                slot_mark_present(sup.dst_slot);
                                instruction_index += 4;
                                executed_in_code += 4;
                                local_eb += 4;
                                continue;
                            }
                        }
                    } else if (sup.kind == SK::push_local_push_i32_cmp_branch) {
                        const bool present = slot_present(sup.src_slot);
                        if (!present || local_slots[sup.src_slot].is_int32()) {
                            const std::int32_t ia = present ? local_slots[sup.src_slot].as_int32() : 0;
                            const std::int32_t ib = sup.imm;
                            const auto c = sup.aux & 0x0fU;
                            const bool cmp_res = (c == 1 ? ia < ib : c == 2 ? ia <= ib : c == 3 ? ia == ib :
                                                  c == 4 ? ia != ib : c == 5 ? ia >= ib : ia > ib);
                            const bool take = (sup.aux & 0x80U) ? cmp_res : !cmp_res;
                            executed_in_code += 4;
                            local_eb += 4;
                            if (take && sup.target >= n_ins) {
                                out_result = std::monostate{};
                                { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                            }
                            if (take && sup.target <= instruction_index && local_eb > 20'000'000) [[unlikely]] {
                                pc = ins_arr[instruction_index].offset;
                                { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; throw_event_budget_exhausted(program.origin + pc); }
                            }
                            instruction_index = take ? sup.target : (instruction_index + 4);
                            continue;
                        }
                    } else if (sup.kind == SK::push_local_push_i32 && stack.size() + 2 <= 4096) {
                        if (slot_present(sup.src_slot))
                            stack.push_back(local_slots[sup.src_slot]);
                        else
                            stack.emplace_back(std::int32_t{0});
                        stack.emplace_back(sup.imm);
                        if (track_types) stack_types.push_back(DataType::variable);
                        if (track_types) stack_types.push_back(static_cast<DataType>(sup.aux));
                        instruction_index += 2;
                        executed_in_code += 2;
                        local_eb += 2;
                        continue;
                    } else if (sup.kind == SK::push_i32_pop_var) {
                        if (fast_write_scoped(sup.dst_slot, (sup.aux & 1U) ? -5 : -1,
                                              vm_arr[sup.dst_slot], Value{sup.imm})) {
                            instruction_index += 2;
                            executed_in_code += 2;
                            local_eb += 2;
                            continue;
                        }
                    } else if (sup.kind == SK::push_var_pop_var) {
                        Value v;
                        if (fast_read_scoped(sup.src_slot, (sup.aux & 1U) ? -5 : -1,
                                             vm_arr[sup.src_slot], v) &&
                            fast_write_scoped(sup.dst_slot, (sup.aux & 2U) ? -5 : -1,
                                              vm_arr[sup.dst_slot], v)) {
                            instruction_index += 2;
                            executed_in_code += 2;
                            local_eb += 2;
                            continue;
                        }
                    } else if (sup.kind == SK::push_var_push_i32_addsub_pop) {
                        Value lhs;
                        if (fast_read_scoped(sup.src_slot, (sup.aux & 2U) ? -5 : -1,
                                             vm_arr[sup.src_slot], lhs) && lhs.is_int32()) {
                            Value res;
                            inline_i32_addsub((sup.aux & 1U) != 0, lhs.as_int32(), sup.imm, res);
                            if (fast_write_scoped(sup.dst_slot, (sup.aux & 4U) ? -5 : -1,
                                                  vm_arr[sup.dst_slot], res)) {
                                instruction_index += 4;
                                executed_in_code += 4;
                                local_eb += 4;
                                continue;
                            }
                        }
                    } else if (sup.kind == SK::push_var_push_i32_cmp_branch) {
                        Value lhs;
                        if (fast_read_scoped(sup.src_slot, (sup.aux & 0x40U) ? -5 : -1,
                                             vm_arr[sup.src_slot], lhs) && lhs.is_int32()) {
                            const std::int32_t ia = lhs.as_int32();
                            const std::int32_t ib = sup.imm;
                            const auto c = sup.aux & 0x0fU;
                            const bool cmp_res = (c == 1 ? ia < ib : c == 2 ? ia <= ib : c == 3 ? ia == ib :
                                                  c == 4 ? ia != ib : c == 5 ? ia >= ib : ia > ib);
                            const bool take = (sup.aux & 0x80U) ? cmp_res : !cmp_res;
                            executed_in_code += 4;
                            local_eb += 4;
                            if (take && sup.target >= n_ins) {
                                out_result = std::monostate{};
                                { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                            }
                            if (take && sup.target <= instruction_index && local_eb > 20'000'000) [[unlikely]] {
                                pc = ins_arr[instruction_index].offset;
                                { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; throw_event_budget_exhausted(program.origin + pc); }
                            }
                            instruction_index = take ? sup.target : (instruction_index + 4);
                            continue;
                        }
                    } else if (sup.kind == SK::push_local_push_str_cmp_branch) {
                        const bool present = slot_present(sup.src_slot);
                        if (present) {
                            const Value &lv = local_slots[sup.src_slot];
                            const std::uint64_t lb = lv.raw_bits();
                            const auto c = sup.aux & 0x0fU;
                            const bool is_byte_lit = (sup.aux & 0x40U) != 0U;
                            constexpr std::uint32_t kPkgCharHi =
                                static_cast<std::uint32_t>((Value::kNanBoxPrefix | Value::kTagImm | Value::kImmPkgCharSubtag) >> 32);
                            if (is_byte_lit && static_cast<std::uint32_t>(lb >> 32) == kPkgCharHi) {
                                const unsigned ch = static_cast<unsigned char>(lb);
                                if (sup.dst_slot != ProgramExecMeta::kNoLocalSlot && ch < 128U) {
                                    const auto &chain = exec_meta.str_chains[sup.dst_slot];
                                    const std::uint64_t word = (ch < 64U) ? chain.mask_lo : chain.mask_hi;
                                    if (((word >> (ch & 63U)) & std::uint64_t{1}) == 0U) {
                                        executed_in_code += chain.insns_skipped;
                                        local_eb += chain.insns_skipped;
                                        if (chain.skip_target >= n_ins) {
                                            out_result = std::monostate{};
                                            { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                                        }
                                        instruction_index = chain.skip_target;
                                        continue;
                                    }
                                }
                                const bool eq = (ch == static_cast<unsigned>(sup.imm));
                                const bool cmp_res = (c == 3) ? eq : !eq;
                                const bool take = (sup.aux & 0x80U) ? cmp_res : !cmp_res;
                                executed_in_code += 4;
                                local_eb += 4;
                                if (take && sup.target >= n_ins) {
                                    out_result = std::monostate{};
                                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                                }
                                if (take && sup.target <= instruction_index && local_eb > 20'000'000) [[unlikely]] {
                                    pc = ins_arr[instruction_index].offset;
                                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; throw_event_budget_exhausted(program.origin + pc); }
                                }
                                instruction_index = take ? sup.target : (instruction_index + 4);
                                continue;
                            }
                            if (value_is_string(lv)) {
                                const std::string_view a = value_string_view(lv);
                                bool cmp_res = false;
                                if (is_byte_lit) {
                                    const bool eq = (a.size() == 1 &&
                                                     static_cast<unsigned char>(a[0]) == static_cast<unsigned>(sup.imm));
                                    cmp_res = (c == 3) ? eq : !eq;
                                } else {
                                    const std::string_view b = package.string_at(static_cast<std::uint32_t>(sup.imm));
                                    if (a.size() == 1 && b.size() == 1 && (c == 3 || c == 4)) {
                                        cmp_res = (c == 3) ? (a[0] == b[0]) : (a[0] != b[0]);
                                    } else {
                                        const int cr = a.compare(b);
                                        cmp_res = (c == 1 ? cr < 0 : c == 2 ? cr <= 0 : c == 3 ? cr == 0 :
                                                   c == 4 ? cr != 0 : c == 5 ? cr >= 0 : cr > 0);
                                    }
                                }
                                const bool take = (sup.aux & 0x80U) ? cmp_res : !cmp_res;
                                executed_in_code += 4;
                                local_eb += 4;
                                if (take && sup.target >= n_ins) {
                                    out_result = std::monostate{};
                                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                                }
                                if (take && sup.target <= instruction_index && local_eb > 20'000'000) [[unlikely]] {
                                    pc = ins_arr[instruction_index].offset;
                                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; throw_event_budget_exhausted(program.origin + pc); }
                                }
                                instruction_index = take ? sup.target : (instruction_index + 4);
                                continue;
                            }
                        }
                    }
                }
            }
            const auto &ins = ins_arr[instruction_index];
            const auto opcode = ins.opcode();
            switch (opcode) {
            case Opcode::push_i:
            case Opcode::push:
            case Opcode::push_local:
            case Opcode::push_global:
            case Opcode::push_builtin: {
                if (stack.size() >= 4096)
                    return bail();
                if (ins.type1 == DataType::variable) {
                    const auto kind = (ins.reference_value() >> 24) & 0xf8;
                    const auto sym = ins.symbol_id;
                    if (kind == 0 && sym < vm_count && stack.size() >= 2) {
                        const auto &vm = vm_arr[sym];
                        const auto &array_base_name = linked.variables[sym].name;
                        const bool argument_array_ok = vm.local_name && array_base_name == "argument";
                        int index = 0, scope = 0;
                        const auto sz = stack.size();
                        if (vm.alarm_array) {
                            if (!small_int(stack[sz - 1], index) || index < 0 || index >= 12 ||
                                !small_int(stack[sz - 2], scope))
                                return bail();
                            Instance *ai = (scope == -1 || scope == -6) ? self.get()
                                         : (scope == -2) ? other.get() : nullptr;
                            if (!ai)
                                return bail();
                            stack[sz - 2] = ai->v_alarm[index];
                            stack.pop_back();
                            if (track_types) stack_types.pop_back();
                            if (track_types) stack_types.back() = DataType::variable;
                            current_stack_type = DataType::variable;
                            ++instruction_index;
                            ++executed_in_code;
                            ++local_eb;
                            continue;
                        }
                        if (vm.read_side_effect() || (vm.is_argument() && !argument_array_ok) ||
                            vm.special_read ||
                            !small_int(stack[sz - 1], index) || index < 0 ||
                            index >= 32000 * 32000 || !small_int(stack[sz - 2], scope) ||
                            scope == -9 || scope == -16)
                            return bail();
                        const auto &base_name = array_base_name;
                        if (scope != -7 && base_name.starts_with("view_")) {
                            if (Value *flat = get_engine_indexed(sym, index, false)) {
                                auto &dst = stack[sz - 2];
                                dst = *flat;
                                stack.pop_back();
                                if (track_types) stack_types.pop_back();
                                if (track_types) stack_types.back() = DataType::variable;
                                current_stack_type = DataType::variable;
                                ++instruction_index;
                                ++executed_in_code;
                                ++local_eb;
                                continue;
                            }
                            return bail();
                        }
                        if (vm.is_engine())
                            return bail();
                        Value *base = nullptr;
                        const auto array_local_slot =
                            instruction_index < exec_meta.local_slots.size()
                                ? exec_meta.local_slots[instruction_index]
                                : ProgramExecMeta::kNoLocalSlot;
                        const bool local_target =
                            (scope == -7 || vm.local_name) && scope != -5 && scope != -16;
                        bool scope_has_no_target = false;
                        bool handled_flat_argument = false;
                        if (local_target) {
                            if (array_local_slot != ProgramExecMeta::kNoLocalSlot) {
                                if (slot_present(array_local_slot))
                                    base = &local_slots[array_local_slot];
                            } else if (argument_array_ok) {
                                char keybuf[64];
                                const auto len = base_name.size();
                                if (len + 14 <= sizeof(keybuf)) {
                                    std::memcpy(keybuf, base_name.data(), len);
                                    char *out = keybuf + len;
                                    *out++ = '[';
                                    const auto conv = std::to_chars(out, keybuf + sizeof(keybuf) - 1, index);
                                    out = conv.ptr;
                                    *out++ = ']';
                                    const std::string_view key(keybuf, static_cast<std::size_t>(out - keybuf));
                                    const auto found = locals.find(key);
                                    auto &dst = stack[sz - 2];
                                    if (found != locals.end())
                                        dst = found->second;
                                    else
                                        dst = std::monostate{};
                                    stack.pop_back();
                                    if (track_types) stack_types.pop_back();
                                    if (track_types) stack_types.back() = DataType::variable;
                                    current_stack_type = DataType::variable;
                                    ++instruction_index;
                                    ++executed_in_code;
                                    ++local_eb;
                                    handled_flat_argument = true;
                                } else {
                                    return bail();
                                }
                            } else {
                                base = lookup_cached_var(sym, &locals);
                            }
                        } else if ((scope == -1 || scope == -6) && self) {
                            base = get_var(sym, &self->vars, self.get(), false, true);
                        } else if (scope == -2) {
                            if (other)
                                base = get_var(sym, &other->vars, other.get(), false, true);
                            else
                                scope_has_no_target = true;
                        } else if (scope == -5 || (scope == -1 && !self)) {
                            base = get_var(sym, &globals, nullptr, false, false);
                        } else if (scope >= 0) {
                            if (Instance *found = first_target_for_variable(scope, self, other))
                                base = get_var(sym, &found->vars, found, false, true);
                            else
                                scope_has_no_target = true;
                        } else {
                            return bail();
                        }
                        if (handled_flat_argument)
                            continue;
                        auto &dst = stack[sz - 2];
                        if (scope_has_no_target) {
                            dst = missing_target_builtin_default(base_name);
                        } else if (!base) {
                            dst = std::monostate{};
                        } else {
                            if (!base->is_array() || !base->raw_array())
                                return bail();
                            const auto &arr = *base->raw_array();
                            if (index >= 0 && index < 32000 && arr.row0_length > 0) {
                                if (index >= arr.row0_length) {
                                    dst = std::monostate{};
                                } else if (const Value *elem = arr.elements.find(index)) {
                                    dst = *elem;
                                } else {
                                    dst = std::int32_t{0};
                                }
                            } else {
                                const std::int32_t row = (index < 32000) ? 0 : (index / 32000);
                                const std::int32_t col = (index < 32000) ? index : (index % 32000);
                                const auto len_it = arr.row_lengths.find(row);
                                if (len_it == arr.row_lengths.end() || col >= len_it->second) {
                                    dst = std::monostate{};
                                } else if (const Value *elem = arr.elements.find(index)) {
                                    dst = *elem;
                                } else {
                                    dst = std::int32_t{0};
                                }
                            }
                        }
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        continue;
                    }
                    if (kind == 0x80) {
                        if (sym >= vm_count || stack.empty())
                            return bail();
                        const auto &vm = vm_arr[sym];
                        if (vm.local_name || vm.is_argument() || vm.special_read)
                            return bail();
                        int dyn_scope = 0;
                        if (!small_int(stack.back(), dyn_scope) || dyn_scope == -9)
                            return bail();
                        Value result;
                        if (!read_scope_value(sym, dyn_scope, vm, result))
                            return bail();
                        stack.back() = std::move(result);
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                    if (kind != 0xa0 || sym >= vm_count)
                        return bail();
                    const auto scope = regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
                    const auto &vm = vm_arr[sym];
                    if (scope == -16 ||
                        (vm.is_argument() && !vm.local_name &&
                         vm.special_kind != VarMeta::sp_argument_count))
                        return bail();
                    if (vm.special_kind != VarMeta::sp_none) {
                        if (scope == -9)
                            return bail();
                        Value result;
                        bool ok = true;
                        switch (vm.special_kind) {
                        case VarMeta::sp_bbox_left:
                        case VarMeta::sp_bbox_right:
                        case VarMeta::sp_bbox_top:
                        case VarMeta::sp_bbox_bottom: {
                            double computed = 0.0;
                            if (Instance *found = first_target_for_variable(scope, self, other)) {
                                const auto b = bounds(*found);
                                if (vm.special_kind == VarMeta::sp_bbox_left)
                                    computed = std::floor(b.left);
                                else if (vm.special_kind == VarMeta::sp_bbox_right)
                                    computed = std::ceil(b.right) - 1;
                                else if (vm.special_kind == VarMeta::sp_bbox_top)
                                    computed = std::floor(b.top);
                                else
                                    computed = std::ceil(b.bottom) - 1;
                            }
                            result = computed;
                            break;
                        }
                        case VarMeta::sp_sprite_width:
                        case VarMeta::sp_sprite_height:
                        case VarMeta::sp_sprite_xoffset:
                        case VarMeta::sp_sprite_yoffset:
                        case VarMeta::sp_image_number: {
                            double computed = 0.0;
                            if (Instance *found = first_target_for_variable(scope, self, other)) {
                                const int sprite_id = number(found->var_at("sprite_index"));
                                if (assets.sprite_exists(sprite_id)) {
                                    const auto &sprite = assets.sprite(sprite_id);
                                    if (vm.special_kind == VarMeta::sp_sprite_width)
                                        computed = static_cast<double>(sprite.width) *
                                                   value_number(found->var_at("image_xscale"));
                                    else if (vm.special_kind == VarMeta::sp_sprite_height)
                                        computed = static_cast<double>(sprite.height) *
                                                   value_number(found->var_at("image_yscale"));
                                    else if (vm.special_kind == VarMeta::sp_sprite_xoffset)
                                        computed = static_cast<double>(sprite.ox) *
                                                   value_number(found->var_at("image_xscale"));
                                    else if (vm.special_kind == VarMeta::sp_sprite_yoffset)
                                        computed = static_cast<double>(sprite.oy) *
                                                   value_number(found->var_at("image_yscale"));
                                    else
                                        computed = static_cast<double>(sprite.frames.size());
                                }
                            }
                            result = computed;
                            break;
                        }
                        case VarMeta::sp_argument_count: {
                            if (scope == -5) {
                                if (const Value *vp = get_var(sym, &globals, nullptr, false, false))
                                    result = *vp;
                                else
                                    result = std::int32_t{0};
                            } else {
                                const auto name = linked.variables[sym].name;
                                const auto found = locals.find(name);
                                if (found != locals.end())
                                    result = found->second;
                                else
                                    result = static_cast<std::int32_t>(scratch.call_argument_count);
                            }
                            break;
                        }
                        case VarMeta::sp_undefined:
                            result = std::monostate{};
                            break;
                        case VarMeta::sp_instance_count:
                            result = static_cast<std::int32_t>(instances.size());
                            break;
                        case VarMeta::sp_infinity:
                            result = std::numeric_limits<double>::infinity();
                            break;
                        default:
                            ok = false;
                            break;
                        }
                        if (!ok)
                            return bail();
                        stack.push_back(std::move(result));
                        if (track_types) stack_types.push_back(DataType::variable);
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                    const auto local_slot =
                        instruction_index < exec_meta.local_slots.size()
                            ? exec_meta.local_slots[instruction_index]
                            : ProgramExecMeta::kNoLocalSlot;
                    const bool local_target = scope == -7 || vm.local_name;
                    if (local_target) {
                        if (local_slot != ProgramExecMeta::kNoLocalSlot) {
                            if (slot_present(local_slot))
                                stack.push_back(local_slots[local_slot]);
                            else if (vm.argument_digit_name)
                                stack.emplace_back(std::monostate{});
                            else
                                stack.emplace_back(std::int32_t{0});
                        } else if (const Value *vp = lookup_cached_var(sym, &locals)) {
                            stack.push_back(*vp);
                        } else {
                            return bail();
                        }
                    } else {
                        Value result;
                        if (!fast_read_scoped(sym, scope, vm, result))
                            return bail();
                        stack.push_back(std::move(result));
                    }
                    if (track_types) stack_types.push_back(DataType::variable);
                    current_stack_type = DataType::variable;
                } else if (ins.type1 == DataType::string) {
                    stack.emplace_back(PackageString{package.string_at(ins.reference_value())});
                    if (track_types) stack_types.push_back(DataType::string);
                    current_stack_type = DataType::string;
                } else if (ins.immediate_kind == Instruction::ImmediateKind::int32 &&
                           ins.symbol_id != Instruction::no_symbol) {
                    stack.emplace_back(FunctionReference{ins.symbol_id});
                    if (track_types) stack_types.push_back(DataType::variable);
                    current_stack_type = DataType::variable;
                } else if (ins.immediate_kind == Instruction::ImmediateKind::int32) {
                    stack.emplace_back(ins.immediate_i32());
                    if (track_types) stack_types.push_back(ins.type1);
                    current_stack_type = ins.type1;
                } else if (ins.immediate_kind == Instruction::ImmediateKind::real64 ||
                           ins.immediate_kind == Instruction::ImmediateKind::real32) {
                    stack.emplace_back(narrow_real_to_value(ins.immediate_real()));
                    if (track_types) stack_types.push_back(ins.type1);
                    current_stack_type = ins.type1;
                } else if (ins.immediate_kind == Instruction::ImmediateKind::int64) {
                    stack.emplace_back(narrow_i64_to_value(ins.immediate_i64()));
                    if (track_types) stack_types.push_back(ins.type1);
                    current_stack_type = ins.type1;
                } else {
                    return bail();
                }
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::pop: {
                const auto kind = (ins.reference_value() >> 24) & 0xf8;
                const auto sym = ins.symbol_id;
                if (ins.type1 != DataType::int16 && kind == 0 && sym < vm_count && stack.size() >= 3) {
                    const auto &vm = vm_arr[sym];
                    if (vm.alarm_array) {
                        const auto sz = stack.size();
                        const bool value_below = (ins.type1 == DataType::variable);
                        Value &val = stack[value_below ? sz - 3 : sz - 1];
                        const Value &scope_val = stack[value_below ? sz - 2 : sz - 3];
                        const Value &idx_val = stack[value_below ? sz - 1 : sz - 2];
                        int index = 0, scope = 0;
                        if (!small_int(idx_val, index) || index < 0 || index >= 12 ||
                            !small_int(scope_val, scope))
                            return bail();
                        Instance *ai = (scope == -1 || scope == -6) ? self.get()
                                     : (scope == -2) ? other.get() : nullptr;
                        if (!ai)
                            return bail();
                        ai->v_alarm[index] = std::move(val);
                        ai->active_alarm_mask |= (1u << index);
                        stack.pop_back();
                        stack.pop_back();
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        if (track_types) stack_types.pop_back();
                        if (track_types) stack_types.pop_back();
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                    if (vm.write_side_effect())
                        return bail();
                    const auto sz = stack.size();
                    const bool value_below = (ins.type1 == DataType::variable);
                    Value &val = stack[value_below ? sz - 3 : sz - 1];
                    const Value &scope_val = stack[value_below ? sz - 2 : sz - 3];
                    const Value &idx_val = stack[value_below ? sz - 1 : sz - 2];
                    int index = 0, scope = 0;
                    if (!small_int(idx_val, index) || index < 0 || index >= 32000 * 32000 ||
                        !small_int(scope_val, scope) || scope == -9)
                        return bail();
                    const auto &base_name = linked.variables[sym].name;
                    if (scope != -7 && base_name.starts_with("view_")) {
                        if (Value *flat = get_engine_indexed(sym, index, false)) {
                            *flat = std::move(val);
                            stack.pop_back();
                            stack.pop_back();
                            stack.pop_back();
                            if (track_types) stack_types.pop_back();
                            if (track_types) stack_types.pop_back();
                            if (track_types) stack_types.pop_back();
                            ++instruction_index;
                            ++executed_in_code;
                            ++local_eb;
                            break;
                        }
                        return bail();
                    }
                    if (vm.is_engine())
                        return bail();
                    if (scope >= 0)
                        return bail();
                    Value *base = nullptr;
                    const auto array_local_slot =
                        instruction_index < exec_meta.local_slots.size()
                            ? exec_meta.local_slots[instruction_index]
                            : ProgramExecMeta::kNoLocalSlot;
                    const bool local_target = scope == -7 || vm.local_name;
                    bool no_target = false;
                    if (local_target) {
                        if (array_local_slot != ProgramExecMeta::kNoLocalSlot) {
                            if (!slot_present(array_local_slot)) {
                                local_slots[array_local_slot] = ArrayPtr(new ArrayValue);
                                slot_mark_present(array_local_slot);
                            }
                            base = &local_slots[array_local_slot];
                        } else {
                            base = get_var(sym, &locals, nullptr, true, false);
                        }
                    } else if ((scope == -1 || scope == -6) && self) {
                        base = get_var(sym, &self->vars, self.get(), true, true);
                    } else if (scope == -2) {
                        if (other)
                            base = get_var(sym, &other->vars, other.get(), true, true);
                        else
                            no_target = true;
                    } else if (scope == -5 || (scope == -1 && !self)) {
                        base = get_var(sym, &globals, nullptr, true, false);
                    } else {
                        return bail();
                    }
                    if (no_target) {
                        stack.pop_back();
                        stack.pop_back();
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        if (track_types) stack_types.pop_back();
                        if (track_types) stack_types.pop_back();
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                    if (!base)
                        return bail();
                    if (!base->is_array() || !base->raw_array())
                        *base = ArrayPtr(new ArrayValue);
                    ArrayValue *arr_raw = base->raw_array();
                    if (arr_raw->elements.size() >= 1'000'000)
                        return bail();
                    if (arr_raw->ref_count() > 1) {
                        ArrayPtr copy(new ArrayValue(*arr_raw));
                        arr_raw = copy.get();
                        *base = std::move(copy);
                    }
                    arr_raw->elements[index] = std::move(val);
                    if (index >= 0 && index < 32000) {
                        if (index + 1 > arr_raw->row0_length) {
                            auto &length = arr_raw->row_lengths[0];
                            length = std::max<std::int32_t>(length, index + 1);
                            arr_raw->row0_length = length;
                        }
                    } else {
                        const std::int32_t row = index / 32000;
                        const std::int32_t col = index % 32000;
                        auto &length = arr_raw->row_lengths[row];
                        length = std::max<std::int32_t>(length, col + 1);
                    }
                    stack.pop_back();
                    stack.pop_back();
                    stack.pop_back();
                    if (track_types) stack_types.pop_back();
                    if (track_types) stack_types.pop_back();
                    if (track_types) stack_types.pop_back();
                    ++instruction_index;
                    ++executed_in_code;
                    ++local_eb;
                    break;
                }
                if (kind == 0x80 && ins.type1 != DataType::int16 && sym < vm_count &&
                    stack.size() >= 2) {
                    const auto &vm = vm_arr[sym];
                    if (vm.is_argument() || vm.special_read)
                        return bail();
                    const auto sz = stack.size();
                    const bool value_below = (ins.type1 == DataType::variable);
                    const Value &value = stack[value_below ? sz - 2 : sz - 1];
                    const Value &scope_val = stack[value_below ? sz - 1 : sz - 2];
                    int scope = 0;
                    if (!small_int(scope_val, scope) || scope == -9)
                        return bail();
                    if (!write_scope_value(sym, scope, vm, value))
                        return bail();
                    stack.pop_back();
                    stack.pop_back();
                    if (track_types) stack_types.pop_back();
                    if (track_types) stack_types.pop_back();
                    ++instruction_index;
                    ++executed_in_code;
                    ++local_eb;
                    break;
                }
                if (ins.type1 == DataType::int16 || stack.empty() ||
                    kind != 0xa0 || sym >= vm_count)
                    return bail();
                const auto scope = regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
                const auto &vm = vm_arr[sym];
                if (vm.is_argument() && !vm.local_name)
                    return bail();
                const auto local_slot =
                    instruction_index < exec_meta.local_slots.size()
                        ? exec_meta.local_slots[instruction_index]
                        : ProgramExecMeta::kNoLocalSlot;
                const bool local_target = scope == -7 || vm.local_name;
                if (local_target) {
                    if (local_slot != ProgramExecMeta::kNoLocalSlot) {
                        local_slots[local_slot] = std::move(stack.back());
                        slot_mark_present(local_slot);
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                    } else if (Value *vp = lookup_cached_var(sym, &locals)) {
                        *vp = std::move(stack.back());
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                    } else {
                        return bail();
                    }
                } else {
                    if (!fast_write_scoped(sym, scope, vm, stack.back()))
                        return bail();
                    stack.pop_back();
                    if (track_types) stack_types.pop_back();
                }
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::popz: {
                if (stack.empty()) { return bail(); }
                stack.pop_back();
                if (track_types) stack_types.pop_back();
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::dup: {
                if (stack.empty() || stack.size() >= 4096) {
                    return bail();
                }
                const auto swap_size = static_cast<std::size_t>((ins.comparison() & 0x7f) >> 3);
                const auto extra = static_cast<std::size_t>(ins.extra());
                if (ins.type1 == DataType::int16 || swap_size != 0 || extra > 3) {
                    return bail();
                }
                if (extra == 0) {
                    stack.push_back(stack.back());
                    if (track_types) stack_types.push_back(stack_types.back());
                } else {
                    const auto type_size = [](DataType value) noexcept -> std::size_t {
                        switch (value) {
                        case DataType::real:
                        case DataType::int64:
                            return 8;
                        case DataType::float32:
                        case DataType::int32:
                        case DataType::boolean:
                        case DataType::string:
                        case DataType::int16:
                            return 4;
                        case DataType::variable:
                            return 16;
                        }
                        return 0;
                    };
                    std::size_t bytes = (extra + 1) * type_size(ins.type1);
                    std::size_t dup_count = 0;
                    while (bytes > 0 && dup_count < stack.size()) {
                        const auto sz = type_size(stack_types[stack.size() - dup_count - 1]);
                        if (sz == 0)
                            return bail();
                        bytes = (sz >= bytes) ? 0 : (bytes - sz);
                        ++dup_count;
                    }
                    if (bytes != 0 || dup_count > 4096 - stack.size())
                        return bail();
                    const std::size_t first = stack.size() - dup_count;
                    const std::size_t orig = stack.size();
                    for (std::size_t i = first; i < orig; ++i) {
                        stack.push_back(stack[i]);
                        if (track_types) stack_types.push_back(stack_types[i]);
                    }
                }
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::conv: {
                if (stack.empty()) { return bail(); }
                const auto t2 = ins.type2();
                auto &top = stack.back();
                if ((t2 == DataType::int32 && top.is_int32()) ||
                    (t2 == DataType::real && (top.is_int32() || top.is_double()))) {
                    if (track_types) stack_types.back() = t2;
                    current_stack_type = t2;
                    ++instruction_index;
                    ++executed_in_code;
                    ++local_eb;
                    break;
                }
                if (t2 == DataType::boolean) {
                    top = value_truthy(top);
                } else if (t2 == DataType::int32 || t2 == DataType::real) {
                    double val = 0;
                    if (!scalar_num(top, val)) { return bail(); }
                    if (t2 == DataType::int32) {
                        if (!std::isfinite(val) || val < INT32_MIN || val > INT32_MAX) { return bail(); }
                        top = static_cast<std::int32_t>(val);
                    } else {
                        top = val;
                    }
                }
                if (track_types) stack_types.back() = t2;
                current_stack_type = t2;
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::neg: {
                if (stack.empty()) { return bail(); }
                auto &v = stack.back();
                if (v.is_int32() && v.as_int32() != INT32_MIN) {
                    v = static_cast<std::int32_t>(-v.as_int32());
                } else {
                    double d = 0;
                    if (!scalar_num(v, d)) { return bail(); }
                    v = -d;
                }
                if (track_types) stack_types.back() = DataType::variable;
                current_stack_type = DataType::variable;
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::bit_not: {
                if (stack.empty()) { return bail(); }
                auto &v = stack.back();
                if (ins.type1 == DataType::boolean || v.is_bool()) {
                    v = !value_truthy(v);
                } else if (v.is_int32()) {
                    v = static_cast<std::int32_t>(~v.as_int32());
                } else {
                    { return bail(); }
                }
                if (track_types) stack_types.back() = DataType::variable;
                current_stack_type = DataType::variable;
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::bit_and:
            case Opcode::bit_or:
            case Opcode::bit_xor:
            case Opcode::shl:
            case Opcode::shr: {
                if (stack.size() < 2) { return bail(); }
                const auto sz = stack.size();
                const auto &l = stack[sz - 2];
                const auto &r = stack[sz - 1];
                if (!l.is_int32() || !r.is_int32()) { return bail(); }
                const std::int32_t a = l.as_int32(), b = r.as_int32();
                if ((opcode == Opcode::shl || opcode == Opcode::shr) && (b < 0 || b >= 32))
                    { return bail(); }
                const std::int32_t res =
                    opcode == Opcode::bit_and ? (a & b)
                    : opcode == Opcode::bit_or ? (a | b)
                    : opcode == Opcode::bit_xor ? (a ^ b)
                    : opcode == Opcode::shl ? static_cast<std::int32_t>(static_cast<std::uint32_t>(a) << b)
                                            : (a >> b);
                stack.pop_back();
                if (track_types) stack_types.pop_back();
                stack.back() = res;
                if (track_types) stack_types.back() = DataType::variable;
                current_stack_type = DataType::variable;
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::add:
            case Opcode::sub:
            case Opcode::mul:
            case Opcode::div:
            case Opcode::rem:
            case Opcode::mod:
            case Opcode::cmp: {
                if (stack.size() < 2) { return bail(); }
                const auto sz = stack.size();
                const auto &l = stack[sz - 2];
                const auto &r = stack[sz - 1];
                if (l.is_int32() && r.is_int32()) {
                    const std::int32_t ia = l.as_int32(), ib = r.as_int32();
                    if (opcode == Opcode::cmp) {
                        const auto c = ins.comparison();
                        const bool res = (c == 1 ? ia < ib : c == 2 ? ia <= ib : c == 3 ? ia == ib :
                                          c == 4 ? ia != ib : c == 5 ? ia >= ib : ia > ib);
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        stack.back() = res;
                        if (track_types) stack_types.back() = DataType::boolean;
                        current_stack_type = DataType::boolean;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                    if (opcode == Opcode::add || opcode == Opcode::sub || opcode == Opcode::mul) {
                        Value res;
                        if (opcode == Opcode::mul)
                            inline_i32_mul(ia, ib, res);
                        else
                            inline_i32_addsub(opcode == Opcode::sub, ia, ib, res);
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        stack.back() = std::move(res);
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                    Value res;
                    if (fast_i32_arith(opcode, ia, ib, res)) {
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        stack.back() = res;
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                }
                if (opcode == Opcode::cmp) {
                    constexpr std::uint32_t kPkgCharHi =
                        static_cast<std::uint32_t>((Value::kNanBoxPrefix | Value::kTagImm | Value::kImmPkgCharSubtag) >> 32);
                    const std::uint64_t lb = l.raw_bits(), rb = r.raw_bits();
                    const auto cmp = ins.comparison();
                    if (static_cast<std::uint32_t>(lb >> 32) == kPkgCharHi &&
                        static_cast<std::uint32_t>(rb >> 32) == kPkgCharHi && (cmp == 3 || cmp == 4)) {
                        const bool eq = (static_cast<std::uint32_t>(lb) == static_cast<std::uint32_t>(rb));
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        stack.back() = (cmp == 3) ? eq : !eq;
                        if (track_types) stack_types.back() = DataType::boolean;
                        current_stack_type = DataType::boolean;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                }
                if (value_is_string(l) && value_is_string(r)) {
                    const auto a = value_string_view(l);
                    const auto b = value_string_view(r);
                    if (opcode == Opcode::add) {
                        if (a.size() + b.size() > 1'048'576)
                            { return bail(); }
                        Value res = concat_strings_slow(a, b);
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        stack.back() = std::move(res);
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                    if (opcode == Opcode::cmp) {
                        const auto cmp = ins.comparison();
                        bool res = false;
                        if (a.size() == 1 && b.size() == 1 && (cmp == 3 || cmp == 4)) {
                            res = (cmp == 3) ? (a[0] == b[0]) : (a[0] != b[0]);
                        } else {
                            const int c = a.compare(b);
                            res = cmp == 1   ? c < 0
                                : cmp == 2   ? c <= 0
                                : cmp == 3   ? c == 0
                                : cmp == 4   ? c != 0
                                : cmp == 5   ? c >= 0
                                             : c > 0;
                        }
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        stack.back() = res;
                        if (track_types) stack_types.back() = DataType::boolean;
                        current_stack_type = DataType::boolean;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                }
                double a = 0, b = 0;
                if (!scalar_num(l, a) || !scalar_num(r, b)) {
                    if (value_is_string(l) || value_is_string(r) || l.is_monostate() || r.is_monostate())
                        return bail();
                }
                if ((opcode == Opcode::div || opcode == Opcode::rem || opcode == Opcode::mod) &&
                    b == 0.0)
                    { return bail(); }
                Value res;
                if (opcode == Opcode::add) res = a + b;
                else if (opcode == Opcode::sub) res = a - b;
                else if (opcode == Opcode::mul) res = a * b;
                else if (opcode == Opcode::div) {
                    if (b == 2.0) res = a * 0.5;
                    else if (b == 4.0) res = a * 0.25;
                    else if (b == 8.0) res = a * 0.125;
                    else if (b == 16.0) res = a * 0.0625;
                    else if (b == -2.0) res = a * -0.5;
                    else res = a / b;
                }
                else if (opcode == Opcode::rem) res = std::trunc(a / b);
                else if (opcode == Opcode::mod) res = std::fmod(a, b);
                else res = compare_numbers(a, b, ins.comparison(), comparison_epsilon);
                stack.pop_back();
                if (track_types) stack_types.pop_back();
                stack.back() = std::move(res);
                const DataType dt = (opcode == Opcode::cmp) ? DataType::boolean : DataType::variable;
                if (track_types) stack_types.back() = dt;
                current_stack_type = dt;
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::branch: {
                const auto bt = branch_targets[instruction_index];
                if (bt >= n_ins) {
                    out_result = std::monostate{};
                    ++executed_in_code;
                    ++local_eb;
                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                }
                if (bt <= instruction_index && local_eb > 20'000'000) [[unlikely]] {
                    pc = ins_arr[instruction_index].offset;
                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; throw_event_budget_exhausted(program.origin + pc); }
                }
                instruction_index = bt;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::branch_true:
            case Opcode::branch_false: {
                if (stack.empty()) { return bail(); }
                const auto bt = branch_targets[instruction_index];
                const Value &bv = stack.back();
                bool cond = false;
                if (bv.is_bool())
                    cond = bv.as_bool();
                else if (bv.is_int32())
                    cond = bv.as_int32() > 0;
                else if (bv.is_double())
                    cond = bv.as_double() > 0.5;
                else
                    cond = value_truthy(bv);
                stack.pop_back();
                if (track_types) stack_types.pop_back();
                const bool take = (opcode == Opcode::branch_true) ? cond : !cond;
                if (take && bt >= n_ins) {
                    out_result = std::monostate{};
                    ++executed_in_code;
                    ++local_eb;
                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                }
                if (take && bt <= instruction_index && local_eb > 20'000'000) [[unlikely]] {
                    pc = ins_arr[instruction_index].offset;
                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; throw_event_budget_exhausted(program.origin + pc); }
                }
                instruction_index = take ? bt : (instruction_index + 1);
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::call: {
                if (local_eb > 20'000'000) [[unlikely]] {
                    pc = ins_arr[instruction_index].offset;
                    { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; throw_event_budget_exhausted(program.origin + pc); }
                }
                if (ins.symbol_id == Instruction::no_symbol ||
                    static_cast<std::size_t>(ins.symbol_id) >= fn_target_count)
                    return bail();
                const auto count = static_cast<std::size_t>(ins.word & 0xffff);
                if (count > stack.size() || stack.size() - count >= 4096)
                    return bail();
                const auto &target = fn_targets[ins.symbol_id];
                if (target.builtin == &Impl::builtin_string_char_at && count == 2) {
                    const Value &sval = stack[stack.size() - 1];
                    const Value &ival = stack[stack.size() - 2];
                    if (sval.is_string() && ival.is_int32()) {
                        const std::string_view sv = sval.as_string_view();
                        const int raw_idx = ival.as_int32();
                        const int at = raw_idx > 1 ? raw_idx - 1 : 0;
                        Value result = (at >= 0 && static_cast<std::size_t>(at) < sv.size())
                                           ? Value::from_raw_bits(
                                                 Value::kNanBoxPrefix | Value::kTagImm | Value::kImmPkgCharSubtag |
                                                 static_cast<unsigned char>(sv[static_cast<std::size_t>(at)]))
                                           : Value::from_raw_bits(Value::kImmPkgEmpty);
                        stack.pop_back();
                        if (track_types) stack_types.pop_back();
                        stack.back() = std::move(result);
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                } else if (target.builtin == &Impl::builtin_string_length && count == 1) {
                    const Value &sval = stack.back();
                    if (sval.is_string()) {
                        stack.back() = Value(static_cast<std::int32_t>(sval.as_string_view().size()));
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                } else if (target.builtin == &Impl::builtin_ord && count == 1) {
                    const Value &sval = stack.back();
                    if (sval.is_string()) {
                        const std::string_view sv = sval.as_string_view();
                        stack.back() = Value(static_cast<std::int32_t>(
                            sv.empty() ? 0 : static_cast<unsigned char>(sv[0])));
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
#if REGML_DSI
                } else if (target.builtin == &Impl::builtin_fast_abs && count == 1 && stack.back().is_int32()) {
                    const std::int32_t v = stack.back().as_int32();
                    if (v != INT32_MIN) {
                        stack.back() = Value(v < 0 ? -v : v);
                        if (track_types) stack_types.back() = DataType::variable;
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
#endif
                } else if ((target.builtin == &Impl::builtin_round ||
                            target.builtin == &Impl::builtin_floor ||
                            target.builtin == &Impl::builtin_ceil) &&
                           count == 1 && stack.back().is_int32()) {
                    if (track_types) stack_types.back() = DataType::variable;
                    current_stack_type = DataType::variable;
                    ++instruction_index;
                    ++executed_in_code;
                    ++local_eb;
                    break;
                }
#if REGML_DSI
                if (count > 0 && target.builtin) {
                    Value fast_res;
                    if (try_dispatch_direct_stack_builtin(
                            target.builtin, stack.data() + (stack.size() - count),
                            count, self, other, fast_res)) {
                        for (std::size_t i = 0; i < count; ++i) {
                            stack.pop_back();
                            if (track_types) stack_types.pop_back();
                        }
                        stack.push_back(std::move(fast_res));
                        if (track_types) stack_types.push_back(DataType::variable);
                        current_stack_type = DataType::variable;
                        ++instruction_index;
                        ++executed_in_code;
                        ++local_eb;
                        break;
                    }
                }
#endif
                if (count <= 1) {
                    const std::span<const Value> direct_args =
                        (count == 1) ? std::span<const Value>(&stack.back(), 1) : std::span<const Value>{};
                    Value result;
                    event_budget = local_eb;
                    if (target.script_code >= 0) {
                        result = execute(target.script_code, self, direct_args, other, struct_self);
                    } else if (target.builtin) {
                        const auto &name =
                            linked.functions[static_cast<std::size_t>(ins.symbol_id)].name;
                        result = (this->*target.builtin)(name, direct_args, self, other, struct_self);
                    } else {
                        const auto &name =
                            linked.functions[static_cast<std::size_t>(ins.symbol_id)].name;
                        result = call(name, direct_args, self, other, struct_self, target.builtin_index);
                    }
                    local_eb = event_budget;
                    if (count == 1) {
                        stack.back() = std::move(result);
                        if (track_types) stack_types.back() = DataType::variable;
                    } else {
                        stack.push_back(std::move(result));
                        if (track_types) stack_types.push_back(DataType::variable);
                    }
                    current_stack_type = DataType::variable;
                    ++instruction_index;
                    ++executed_in_code;
                    ++local_eb;
                    break;
                }
                auto &args = scratch.arguments;
                args.clear();
                if (args.capacity() < count)
                    args.reserve(count);
                for (std::size_t i = 0; i < count; ++i) {
                    args.push_back(std::move(stack.back()));
                    stack.pop_back();
                    if (track_types) stack_types.pop_back();
                }
                Value result;
                event_budget = local_eb;
                if (target.script_code >= 0) {
                    result = execute(target.script_code, self, args, other, struct_self);
                } else if (target.builtin) {
                    const auto &name =
                        linked.functions[static_cast<std::size_t>(ins.symbol_id)].name;
                    result = (this->*target.builtin)(name, args, self, other, struct_self);
                } else {
                    const auto &name =
                        linked.functions[static_cast<std::size_t>(ins.symbol_id)].name;
                    result = call(name, args, self, other, struct_self, target.builtin_index);
                }
                local_eb = event_budget;
                args.clear();
                stack.push_back(std::move(result));
                if (track_types) stack_types.push_back(DataType::variable);
                current_stack_type = DataType::variable;
                ++instruction_index;
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::call_v:
            case Opcode::extended:
                return bail();
            case Opcode::ret: {
                if (stack.empty())
                    { return bail(); }
                out_result = pop_value();
                ++executed_in_code;
                ++local_eb;
                { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
            }
            case Opcode::exit: {
                out_result = std::int32_t{0};
                ++executed_in_code;
                ++local_eb;
                { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
            }
            case Opcode::push_env: {
                auto &environments = scratch.environments;
                auto &environment_count = scratch.environment_count;
                if (stack.empty())
                    return bail();
                const int scope = scope_number(stack.back());
                if (scope == -9)
                    return bail();
                if (environment_count == environments.size())
                    environments.emplace_back();
                auto &environment = environments[environment_count];
                environment.saved = self;
                environment.saved_other = other;
                environment.saved_struct = struct_self;
                environment.index = 0;
                environment.struct_scope = false;
                environment.choices.clear();
                if (scope == -1) {
                    if (self)
                        environment.choices.push_back(self);
                } else if (scope == -2) {
                    if (other && other->alive)
                        environment.choices.push_back(other);
                } else {
                    visit_target_candidates(scope, [&](const InstancePtr &instance) {
                        if (instance->alive && !instance->deactivated)
                            environment.choices.push_back(instance);
                        return false;
                    });
                }
                stack.pop_back();
                if (track_types) stack_types.pop_back();
                if (environment.choices.empty()) {
                    environment.saved.reset();
                    environment.saved_other.reset();
                    environment.saved_struct = {};
                    const auto bt = branch_targets[instruction_index];
                    std::size_t dest = bt == std::numeric_limits<std::uint32_t>::max()
                                           ? n_ins
                                           : static_cast<std::size_t>(bt);
                    if (dest < n_ins && ins_arr[dest].opcode() == Opcode::pop_env)
                        ++dest;
                    if (dest >= n_ins) {
                        out_result = std::monostate{};
                        ++executed_in_code;
                        ++local_eb;
                        { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                    }
                    instruction_index = dest;
                } else {
                    ++environment_count;
                    other = self;
                    self = environment.choices[0];
                    struct_self = {};
                    ++instruction_index;
                }
                ++executed_in_code;
                ++local_eb;
                break;
            }
            case Opcode::pop_env: {
                auto &environments = scratch.environments;
                auto &environment_count = scratch.environment_count;
                if (environment_count == 0)
                    return bail();
                auto &environment = environments[environment_count - 1];
                if (environment.struct_scope) {
                    self = environment.saved;
                    other = environment.saved_other;
                    struct_self = environment.saved_struct;
                    --environment_count;
                    environment.saved.reset();
                    environment.saved_other.reset();
                    environment.saved_struct = {};
                    environment.struct_scope = false;
                    ++instruction_index;
                } else if (!ins.environment_exit() && ++environment.index < environment.choices.size()) {
                    self = environment.choices[environment.index];
                    struct_self = {};
                    const auto bt = branch_targets[instruction_index];
                    if (bt == std::numeric_limits<std::uint32_t>::max()) {
                        out_result = std::monostate{};
                        ++executed_in_code;
                        ++local_eb;
                        { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
                    }
                    instruction_index = bt;
                } else {
                    self = environment.saved;
                    other = environment.saved_other;
                    struct_self = environment.saved_struct;
                    --environment_count;
                    environment.choices.clear();
                    if (environment.choices.capacity() > 256) {
                        std::vector<InstancePtr>{}.swap(environment.choices);
                    }
                    environment.saved.reset();
                    environment.saved_other.reset();
                    environment.saved_struct = {};
                    ++instruction_index;
                }
                ++executed_in_code;
                ++local_eb;
                break;
            }
            default:
                { return bail(); }
            }
        }
        out_result = std::monostate{};
        { instruction_index_out = instruction_index; executed_in_code_out = executed_in_code; event_budget = local_eb; return true; }
    }
    Value execute(int code,
                  InstancePtr self,
                  std::span<const Value> arguments,
                  InstancePtr other = {},
                  StructPtr struct_self = {}) {
        if (code < 0)
            return std::monostate{};
        current_code = code;
#if REGML_WII
        if (frame == 0 && depth < 4)
            report_wii_memory(package.code_name(static_cast<std::size_t>(code)));
#endif
        if (depth >= 128)
            throw Error(ErrorKind::vm, "script call depth exceeded");
#if REGML_WIIU
        static std::size_t wiiu_trace_calls = 0;
        if (depth < 6 && event_budget < 10000 && wiiu_trace_calls < 200) {
            ++wiiu_trace_calls;
            wiiu_load_trace(std::string("execute-entry depth=") + std::to_string(depth) +
                            " code=" + std::string(package.code_name(static_cast<std::size_t>(code))));
        }
#endif
        ++depth;
        const auto program_index = gmrt_project ? std::numeric_limits<std::size_t>::max()
                                                : (linked.shared_code ? linked.code_to_program.at(code)
                                                                      : static_cast<std::size_t>(code));
        active_program_stack[depth - 1] = program_index;
        struct Guard {
            std::size_t &depth;
            LinkedPackage &linked;
            std::array<std::size_t, 128> &active_programs;
            ~Guard() {
                --depth;
#if REGML_DSI
                if (linked.lazy_programs &&
                    ((depth == 0 && linked.decoded_program_bytes > 768 * 1024) ||
                     linked.decoded_program_bytes > 1024 * 1024))
                    linked.release_programs(std::span<const std::size_t>(active_programs.data(), depth));
#else
                if (depth == 0)
                    linked.release_programs();
                else if (linked.lazy_programs && linked.decoded_program_bytes > 1024 * 1024)
                    linked.release_programs(std::span<const std::size_t>(active_programs.data(), depth));
#endif
            }
        } guard{depth, linked, active_program_stack};
        if (gmrt_project) {
            auto &target_scratch = scratch_at(depth - 1).targets;
            struct TargetScratchGuard {
                std::vector<InstancePtr> &targets;
                ~TargetScratchGuard() { targets.clear(); }
            } target_scratch_guard{target_scratch};
            if (static_cast<std::size_t>(code) >= gmrt_code_refs.size())
                throw Error(ErrorKind::vm, "GMIR code reference is out of range");
            const auto reference = gmrt_code_refs[static_cast<std::size_t>(code)];
            std::vector<StructPtr> handles;
            auto instance_value = [&](const InstancePtr &instance) -> Value {
                if (!instance)
                    return std::monostate{};
                auto handle = make_struct();
                gmrt_instance_values.insert_or_assign(handle.get(), instance);
                handles.push_back(std::move(handle));
                return handles.back();
            };
            const Value self_value = instance_value(self);
            const Value other_value = instance_value(other);
            struct HandleGuard {
                FlatMap<const StructValue *, InstancePtr> &map;
                std::vector<StructPtr> &handles;
                ~HandleGuard() {
                    for (const auto &handle : handles)
                        map.erase(handle.get());
                }
            } handle_guard{gmrt_instance_values, handles};
            if (!gmrt_global_value)
                gmrt_global_value = make_struct();
            GmrtExecutionContext context;
            context.self = self_value;
            context.other = other_value;
            context.scope = self_value;
            context.globals = gmrt_global_value;
            context.arguments.assign(arguments.begin(), arguments.end());
            std::vector<std::string> recent_gmrt_instructions;
            GmrtVmOptions vm_options;
            if (std::getenv("REGML_GMRT_DEBUG"))
                vm_options.trace = [&](const GmrtFunction &function, const GmrtBlock &,
                                       const GmrtInstruction &instruction, std::span<const Value> registers) {
                    std::string text = function.global_name.empty() ? function.symbol : function.global_name;
                    text += " " + std::string(gmrt_opcode_name(instruction.opcode));
                    for (const auto operand : instruction.arguments)
                        text += " " + std::to_string(operand);
                    if (instruction.opcode == 19 && instruction.arguments.size() > 1 &&
                        instruction.arguments[1] < function.constants.size()) {
                        const auto &constant = function.constants[instruction.arguments[1]];
                        text += " const-kind=" + std::to_string(static_cast<unsigned>(constant.kind));
                        if (const auto *constant_text = value_get_if<std::string>(&constant.value))
                            text += ":" + *constant_text;
                        if (const auto constant_number = value_get_if<std::int32_t>(&constant.value))
                            text += ":" + std::to_string(*constant_number);
                        if (const auto constant_real = value_get_if<double>(&constant.value))
                            text += ":" + std::to_string(*constant_real);
                    }
                    if (instruction.opcode == 0 && instruction.arguments.size() >= 3 &&
                        instruction.arguments[1] < registers.size() &&
                        instruction.arguments[2] < registers.size()) {
                        const auto &left = registers[instruction.arguments[1]];
                        const auto &right = registers[instruction.arguments[2]];
                        text +=
                            " values=" + std::to_string(left.index()) + "," + std::to_string(right.index());
                        if (value_is_string(left))
                            text += ":" + std::string(value_string_view(left));
                        if (value_is_string(right))
                            text += ":" + std::string(value_string_view(right));
                    }
                    recent_gmrt_instructions.push_back(std::move(text));
                    if (recent_gmrt_instructions.size() > 8)
                        recent_gmrt_instructions.erase(recent_gmrt_instructions.begin());
                };
            auto instance_for_value = [&](const Value &value) -> InstancePtr {
                const auto handle = value_get_if<StructPtr>(&value);
                if (!handle || !*handle)
                    return {};
                const auto found = gmrt_instance_values.find(handle->get());
                return found == gmrt_instance_values.end() ? InstancePtr{} : found->second;
            };
            auto struct_for_value = [&](const Value &value) -> StructPtr {
                const auto structure = value_get_if<StructPtr>(&value);
                if (!structure || !*structure || structure->get() == gmrt_global_value.get() ||
                    gmrt_instance_values.contains(structure->get()))
                    return {};
                return *structure;
            };
            auto resolve_gmrt_global = [&](std::string_view name) -> Value {
                if (const int id = gmrt_project->asset_index(name); id >= 0)
                    return static_cast<std::int32_t>(id);
                if (name == "noone")
                    return std::int32_t{-4};
                if (name == "all")
                    return std::int32_t{-3};
                if (name == "gamespeed_fps")
                    return std::int32_t{0};
                if (name == "os_android")
                    return std::int32_t{1};
                if (name == "os_ios")
                    return std::int32_t{2};
                if (name == "os_gxgames")
                    return std::int32_t{3};
                if (name == "browser_not_a_browser")
                    return std::int32_t{0};
                if (name == "vk_enter")
                    return std::int32_t{13};
                if (name == "vk_space")
                    return std::int32_t{32};
                if (name == "vk_escape")
                    return std::int32_t{27};
                if (name == "vk_left")
                    return std::int32_t{37};
                if (name == "vk_up")
                    return std::int32_t{38};
                if (name == "vk_right")
                    return std::int32_t{39};
                if (name == "vk_nokey") return std::int32_t{0};
                if (name == "vk_anykey") return std::int32_t{1};
                if (name == "vk_backspace") return std::int32_t{8};
                if (name == "vk_tab") return std::int32_t{9};
                if (name == "vk_shift") return std::int32_t{16};
                if (name == "vk_control") return std::int32_t{17};
                if (name == "vk_alt") return std::int32_t{18};
                if (name == "vk_pause") return std::int32_t{19};
                if (name == "vk_pageup") return std::int32_t{33};
                if (name == "vk_pagedown") return std::int32_t{34};
                if (name == "vk_end") return std::int32_t{35};
                if (name == "vk_home") return std::int32_t{36};
                if (name == "vk_down")
                    return std::int32_t{40};
                if (name == "vk_printscreen") return std::int32_t{44};
                if (name == "vk_insert") return std::int32_t{45};
                if (name == "vk_delete") return std::int32_t{46};
                if (name == "vk_numpad0") return std::int32_t{96};
                if (name == "vk_numpad1") return std::int32_t{97};
                if (name == "vk_numpad2") return std::int32_t{98};
                if (name == "vk_numpad3") return std::int32_t{99};
                if (name == "vk_numpad4") return std::int32_t{100};
                if (name == "vk_numpad5") return std::int32_t{101};
                if (name == "vk_numpad6") return std::int32_t{102};
                if (name == "vk_numpad7") return std::int32_t{103};
                if (name == "vk_numpad8") return std::int32_t{104};
                if (name == "vk_numpad9") return std::int32_t{105};
                if (name == "vk_multiply") return std::int32_t{106};
                if (name == "vk_add") return std::int32_t{107};
                if (name == "vk_subtract") return std::int32_t{109};
                if (name == "vk_decimal") return std::int32_t{110};
                if (name == "vk_divide") return std::int32_t{111};
                if (name == "vk_f1") return std::int32_t{112};
                if (name == "vk_f2") return std::int32_t{113};
                if (name == "vk_f3") return std::int32_t{114};
                if (name == "vk_f4") return std::int32_t{115};
                if (name == "vk_f5") return std::int32_t{116};
                if (name == "vk_f6") return std::int32_t{117};
                if (name == "vk_f7") return std::int32_t{118};
                if (name == "vk_f8") return std::int32_t{119};
                if (name == "vk_f9") return std::int32_t{120};
                if (name == "vk_f10") return std::int32_t{121};
                if (name == "vk_f11") return std::int32_t{122};
                if (name == "vk_f12") return std::int32_t{123};
                if (name == "vk_lshift") return std::int32_t{160};
                if (name == "vk_rshift") return std::int32_t{161};
                if (name == "vk_lcontrol") return std::int32_t{162};
                if (name == "vk_rcontrol") return std::int32_t{163};
                if (name == "vk_lalt") return std::int32_t{164};
                if (name == "vk_ralt") return std::int32_t{165};
                if (name == "gp_face1") return std::int32_t{32769};
                if (name == "gp_face2") return std::int32_t{32770};
                if (name == "gp_face3") return std::int32_t{32771};
                if (name == "gp_face4") return std::int32_t{32772};
                if (name == "gp_shoulderl") return std::int32_t{32773};
                if (name == "gp_shoulderr") return std::int32_t{32774};
                if (name == "gp_shoulderlb") return std::int32_t{32775};
                if (name == "gp_shoulderrb") return std::int32_t{32776};
                if (name == "gp_select") return std::int32_t{32777};
                if (name == "gp_start") return std::int32_t{32778};
                if (name == "gp_stickl") return std::int32_t{32779};
                if (name == "gp_stickr") return std::int32_t{32780};
                if (name == "gp_padu") return std::int32_t{32781};
                if (name == "gp_padd") return std::int32_t{32782};
                if (name == "gp_padl") return std::int32_t{32783};
                if (name == "gp_padr") return std::int32_t{32784};
                if (name == "gp_axislh") return std::int32_t{32785};
                if (name == "gp_axislv") return std::int32_t{32786};
                if (name == "gp_axisrh") return std::int32_t{32787};
                if (name == "gp_axisrv") return std::int32_t{32788};
                if (name == "mb_left")
                    return std::int32_t{1};
                if (name == "c_white")
                    return std::int32_t{0xffffff};
                if (name == "c_black")
                    return std::int32_t{0};
                if (name == "c_red")
                    return std::int32_t{0xff0000};
                if (name == "c_aqua")
                    return std::int32_t{0xffff00};
                if (name == "pr_pointlist")
                    return std::int32_t{1};
                if (name == "pr_linelist")
                    return std::int32_t{2};
                if (name == "pr_linestrip")
                    return std::int32_t{3};
                if (name == "pr_trianglelist")
                    return std::int32_t{4};
                if (name == "pr_trianglestrip")
                    return std::int32_t{5};
                if (name == "pr_trianglefan")
                    return std::int32_t{6};
                if (name == "pi")
                    return 3.141592653589793;
                if (name == "infinity")
                    return std::numeric_limits<double>::infinity();
                return std::monostate{};
            };
            context.resolve_global = [&](std::string_view name) -> Value {
                auto value = resolve_gmrt_global(name);
                return value_holds<std::monostate>(value) ? Value{std::string(name)} : value;
            };
            context.get_property = [&](const Value &object, std::string_view name) -> Value {
                if (const auto *function = value_get_if<std::string>(&object);
                    function && gmrt_functions.contains(*function)) {
                    const auto properties = gmrt_function_properties.find(*function);
                    if (properties == gmrt_function_properties.end())
                        return std::monostate{};
                    const auto property = properties->second->variables.find(name);
                    return property == properties->second->variables.end() ? Value(std::monostate{})
                                                                           : property->second;
                }
                if (const auto structure = value_get_if<StructPtr>(&object); structure && *structure) {
                    if (structure->get() == gmrt_global_value.get()) {
                        if (const auto found = globals.find(name); found != globals.end())
                            return found->second;
                        return resolve_gmrt_global(name);
                    }
                    if (const auto found = gmrt_instance_values.find(structure->get());
                        found != gmrt_instance_values.end()) {
                        const auto variable = found->second->vars.find(name);
                        Value value = std::monostate{};
                        if (variable != found->second->vars.end())
                            value = variable->second;
                        else if (const auto builtin = engine.find(name); builtin != engine.end())
                            value = builtin->second;
                        else
                            value = resolve_gmrt_global(name);
                        return value;
                    }
                }
                if (const auto structure = value_get_if<StructPtr>(&object); structure && *structure) {
                    const auto found = (*structure)->variables.find(name);
                    return found == (*structure)->variables.end() ? Value(std::monostate{}) : found->second;
                }
                return std::monostate{};
            };
            context.set_property = [&](const Value &object, std::string_view name, const Value &value) {
                if (const auto *function = value_get_if<std::string>(&object);
                    function && gmrt_functions.contains(*function)) {
                    auto &properties = gmrt_function_properties[*function];
                    if (!properties)
                        properties = make_struct();
                    properties->variables[name] = value;
                    return;
                }
                if (const auto structure = value_get_if<StructPtr>(&object); structure && *structure) {
                    if (structure->get() == gmrt_global_value.get()) {
                        globals[name] = value;
                        gmrt_global_value->variables[name] = value;
                        return;
                    }
                    if (const auto found = gmrt_instance_values.find(structure->get());
                        found != gmrt_instance_values.end()) {
                        found->second->var_ref(name) = value;
                        if (name == "depth")
                            found->second->manual_depth = true;
                        else if (name == "layer")
                            found->second->manual_depth = false;
                        return;
                    }
                    (*structure)->variables[name] = value;
                }
            };
            context.call = [&](std::string_view name, std::uint16_t, const Value &call_self,
                               const Value &call_other, const Value &scope,
                               std::span<const Value> call_arguments) -> Value {
                try {
                    return call(name, call_arguments, instance_for_value(call_self),
                                instance_for_value(call_other), struct_for_value(scope));
                } catch (const Error &error) {
                    std::string message =
                        "GMIR builtin " + std::string(name) + ": " + error.what() + " (argument types";
                    for (const auto &argument : call_arguments)
                        message += " " + std::to_string(argument.index());
                    message += ")";
                    message += " at";
                    for (const auto &instruction : recent_gmrt_instructions)
                        message += "\n  " + instruction;
                    throw Error(error.kind(), std::move(message), error.offset());
                } catch (const std::exception &error) {
                    throw Error(ErrorKind::vm, "GMIR builtin " + std::string(name) + ": " + error.what());
                }
            };
            GmrtVmResult result;
            try {
                result = execute_gmrt(gmrt_modules, reference.module, reference.function, std::move(context),
                                      std::move(vm_options));
            } catch (const Error &error) {
                std::string message =
                    "GMIR " + gmrt_modules.at(reference.module).functions.at(reference.function).global_name +
                    ": " + error.what() + " at";
                for (const auto &instruction : recent_gmrt_instructions)
                    message += "\n  " + instruction;
                throw Error(error.kind(), std::move(message), error.offset());
            } catch (const std::exception &error) {
                std::string message =
                    "GMIR " + gmrt_modules.at(reference.module).functions.at(reference.function).global_name +
                    ": " + error.what() + " at";
                for (const auto &instruction : recent_gmrt_instructions)
                    message += "\n  " + instruction;
                throw Error(ErrorKind::vm, std::move(message));
            }
            instruction_count += result.instructions_executed;
            return result.returned;
        }
#if REGML_DSI
        const auto &skel = linked.program_skeleton(static_cast<std::size_t>(code));
        const bool streamed = skel.byte_length > 32768;
        const auto &program =
            streamed ? skel : linked.program(package, static_cast<std::size_t>(code));
        auto &scratch_ref = scratch_at(depth - 1);
        if (streamed) {
            if (scratch_ref.stream_cache.size() != 512) {
                scratch_ref.stream_cache.resize(512);
                scratch_ref.stream_code = std::numeric_limits<std::size_t>::max();
            }
            if (scratch_ref.stream_code != static_cast<std::size_t>(code)) {
                scratch_ref.stream_code = static_cast<std::size_t>(code);
                for (auto &entry : scratch_ref.stream_cache)
                    entry.offset = std::numeric_limits<std::uint32_t>::max();
                scratch_ref.stream_window_offset = 0;
                scratch_ref.stream_window.clear();
            }
        }
        auto fetch_streamed = [&](std::size_t at) -> const Instruction & {
            auto &slot = scratch_ref.stream_cache[(at >> 2) & 511];
            if (slot.offset != at)
                slot = linked.decode_streamed_instruction(package, static_cast<std::size_t>(code), at,
                                                          scratch_ref.stream_window,
                                                          scratch_ref.stream_window_offset);
            return slot;
        };
#else
        constexpr bool streamed = false;
        const auto &program = linked.program(package, static_cast<std::size_t>(code));
#endif
        if (program.byte_length == 0)
            return std::monostate{};
#if REGML_DSI
        auto &scratch = scratch_ref;
#else
        auto &scratch = scratch_at(depth - 1);
#endif
        auto &locals = scratch.locals;
        if (locals.bucket_count() < 16)
            locals.reserve(16);
        scratch.local_slot_used = 0;
        struct ScratchGuard {
            VmScratch &scratch;
            ~ScratchGuard() {
                if (!scratch.locals.empty())
                    scratch.locals.clear();
                if (scratch.local_slot_used != 0) {
                    const std::size_t used = scratch.local_slot_used;
                    for (std::size_t i = 0; i < used; ++i)
                        scratch.local_slots[i] = std::monostate{};
                    const std::size_t words = (used + 63) >> 6;
                    for (std::size_t w = 0; w < words; ++w)
                        scratch.local_slot_present[w] = 0;
                    scratch.local_slot_used = 0;
                }
                scratch.stack.clear();
                scratch.stack_types.clear();
                scratch.arguments.clear();
                scratch.targets.clear();
                for (std::size_t i = 0; i < scratch.environment_count; ++i) {
                    auto &environment = scratch.environments[i];
                    environment.choices.clear();
                    if (environment.choices.capacity() > 256)
                        std::vector<InstancePtr>{}.swap(environment.choices);
                    environment.saved.reset();
                    environment.saved_other.reset();
                    environment.saved_struct = {};
                    environment.struct_scope = false;
                }
                scratch.environment_count = 0;
            }
        } scratch_guard{scratch};
        auto *exec_meta = streamed ? nullptr : ensure_program_exec_meta(code, program);
        struct ExecMetaPinGuard {
            ProgramExecMeta *meta;
            ~ExecMetaPinGuard() {
                if (meta)
                    --meta->pins;
            }
        } exec_meta_pin_guard{nullptr};
        if (exec_meta) {
            ++exec_meta->pins;
            exec_meta_pin_guard.meta = exec_meta;
        }
        scratch.call_argument_count = arguments.size();
        if (!arguments.empty()) {
            if (!exec_meta || exec_meta->needs_argument_map) {
                locals.reserve(arguments.size() * 2);
                const auto &argument_names = argument_variable_names();
                for (std::size_t i = 0; i < arguments.size(); ++i) {
                    if (i < argument_names.size()) {
                        const auto &names = argument_names[i];
                        locals.try_emplace(std::string_view(names[0]), arguments[i]);
                        locals.try_emplace(std::string_view(names[1]), arguments[i]);
                    } else {
                        locals["argument" + std::to_string(i)] = arguments[i];
                        locals["argument[" + std::to_string(i) + "]"] = arguments[i];
                    }
                }
            } else {
                const auto count = std::min<std::size_t>(arguments.size(), 16);
                for (std::size_t i = 0; i < count; ++i) {
                    for (std::size_t variant = 0; variant < 2; ++variant) {
                        const auto slot = exec_meta->arg_slots[i][variant];
                        if (slot == ProgramExecMeta::kNoLocalSlot)
                            continue;
                        scratch.local_slots[slot] = arguments[i];
                        scratch.local_slot_present[slot >> 6] |=
                            std::uint64_t{1} << (slot & 63);
                        if (static_cast<std::size_t>(slot) + 1 > scratch.local_slot_used)
                            scratch.local_slot_used = static_cast<std::size_t>(slot) + 1;
                    }
                }
            }
        }
        auto &stack = scratch.stack;
        auto &stack_types = scratch.stack_types;
        if (stack.capacity() < 32)
            stack.reserve(32);
        if (stack_types.capacity() < 32)
            stack_types.reserve(32);
        if (scratch.variable_cache_death_epoch != store_death_epoch ||
            scratch.variable_cache_generation == 0) {
            scratch.variable_cache_death_epoch = store_death_epoch;
            if (++scratch.variable_cache_generation == 0) {
                std::fill_n(&scratch.variable_cache[0], VmScratch::kVarCacheSize,
                            VmScratch::VariableCacheEntry{});
                scratch.variable_cache_generation = 1;
            }
        }
        const auto variable_cache_generation = scratch.variable_cache_generation;
        std::size_t pc = package.code()[static_cast<std::size_t>(code)].entry_offset;
        std::size_t instruction_index = 0;
        if (!streamed) {
            if (pc == 0 && !program.instructions.empty()) {
                instruction_index = 0;
            } else {
                const auto entry_instruction = program.instruction_at(pc);
                if (!entry_instruction)
                    throw Error(ErrorKind::vm, "code entry is not an instruction boundary", program.origin + pc);
                instruction_index = *entry_instruction;
            }
        } else if (pc >= program.byte_length) {
            throw Error(ErrorKind::vm, "code entry is out of range", program.origin + pc);
        }
        const auto instruction_at = [&](std::size_t offset) -> std::optional<std::size_t> {
            if constexpr (build_instruction_index) {
                return program.instruction_at(offset);
            } else {
                if (scratch.branch_cache_code != static_cast<std::size_t>(code)) {
                    scratch.branch_cache.fill(VmScratch::BranchCacheEntry{});
                    scratch.branch_cache_code = static_cast<std::size_t>(code);
                }
                if (offset > std::numeric_limits<std::uint32_t>::max())
                    return program.instruction_at(offset);
                const auto cache_offset = static_cast<std::uint32_t>(offset);
                auto &cached = scratch.branch_cache[(offset >> 2) & VmScratch::kBranchCacheMask];
                if (cached.offset == cache_offset)
                    return cached.instruction_index;
                const auto found = program.instruction_at(offset);
                if (found)
                    cached = {cache_offset, static_cast<std::uint32_t>(*found)};
                return found;
            }
        };
        auto &environments = scratch.environments;
        auto &environment_count = scratch.environment_count;
        DataType current_stack_type = DataType::variable;
        auto pop_entry = [&]() {
            if (stack.empty())
                throw Error(ErrorKind::vm, "native VM stack underflow", program.origin + pc);
            auto v = std::move(stack.back());
            stack.pop_back();
            const auto type = stack_types.back();
            stack_types.pop_back();
            return std::pair<Value, DataType>{std::move(v), type};
        };
        auto pop = [&]() {
            if (stack.empty())
                throw Error(ErrorKind::vm, "native VM stack underflow", program.origin + pc);
            auto value = std::move(stack.back());
            stack.pop_back();
            stack_types.pop_back();
            return value;
        };
        auto push = [&](Value v, std::optional<DataType> type = std::nullopt) {
            if (stack.size() >= 4096)
                throw Error(ErrorKind::vm, "native VM stack limit", program.origin + pc);
            stack.push_back(std::move(v));
            stack_types.push_back(type.value_or(current_stack_type));
        };
        std::size_t executed_in_code = 0;
        struct HottestGuard {
            Impl &impl;
            int code;
            std::size_t insns;
            bool active;
            std::uint64_t start;
            ~HottestGuard() {
                if (!active)
                    return;
#if REGML_DSI
                const double ms = static_cast<double>(dsi_timer_ticks() - start) *
                                  (1000.0 / (static_cast<double>(BUS_CLOCK) / 1024.0));
#else
                const double ms = 0.0;
#endif
                if (ms > impl.hottest_draw_ms) {
                    impl.hottest_draw_ms = ms;
                    impl.hottest_draw_code = code;
                    impl.hottest_draw_insns = insns;
                }
            }
        } hottest_guard{
            *this, code, streamed ? 0 : program.instructions.size(),
            profile_tick_timing && depth == 1 && !event_stack.empty() && event_stack.back().type == 8,
#if REGML_DSI
            (profile_tick_timing && depth == 1 && !event_stack.empty() && event_stack.back().type == 8)
                ? dsi_timer_ticks() : std::uint64_t{0}
#else
            0
#endif
        };
        struct InstructionCountGuard {
            std::size_t &total;
            std::size_t &executed;
            ~InstructionCountGuard() { total += executed; }
        } instruction_count_guard{instruction_count, executed_in_code};
        std::size_t last_instruction_pc = pc;
        try {
#if REGML_DSI
            if (!streamed && exec_meta && !struct_self && pc == 0 && dsi_aot.active() &&
                exec_meta->local_slot_count <= VmScratch::kMaxLocalSlots) {
                extern std::uint32_t g_dsi_aot_state;
                if (g_dsi_aot_state == 0) g_dsi_aot_state = 1;
                if (const auto *aot_entry = dsi_aot.find_entry(static_cast<std::uint32_t>(code))) {
                    if (aot_entry->hash_state == 0) {
                        const auto raw_cb = package.code_bytes(static_cast<std::size_t>(code));
                        const auto h = aot::fnv1a64(raw_cb.data(), raw_cb.size());
                        aot_entry->hash_state = (h == aot_entry->bytecode_hash) ? 1 : 2;
                    }
                    if (aot_entry->hash_state != 1) {
                        g_dsi_aot_state = 2;
                    } else if (aot_entry->expected_local_count != exec_meta->local_slot_count) {
                        g_dsi_aot_state = 3;
                    } else {
                        g_dsi_aot_state = 4;
                        static_assert(sizeof(Value) == sizeof(std::uint64_t));
                        using AotCallEnv = DsiAotCallEnv;
                        AotCallEnv aot_env{this, &program, exec_meta, &scratch, self, other, code, scratch.environment_count, nullptr};
                        static const aot::AotHostTable kHost = []() {
                            aot::AotHostTable t{};
                            t.abi_version = aot::kAbiVersion;
                            t.i32_div = [](std::int32_t a, std::int32_t b, std::int32_t *out) -> int {
                                if (b == 0 || (a == std::numeric_limits<std::int32_t>::min() && b == -1))
                                    return 0;
                                *out = a / b;
                                return 1;
                            };
                            t.i32_mod = [](std::int32_t a, std::int32_t b, std::int32_t *out) -> int {
                                if (b == 0 || (a == std::numeric_limits<std::int32_t>::min() && b == -1))
                                    return 0;
                                *out = a % b;
                                return 1;
                            };
                            t.val_copy = [](std::uint64_t *dst, const std::uint64_t *src) {
                                new (dst) Value(*reinterpret_cast<const Value *>(src));
                            };
                            t.val_release = [](std::uint64_t *v) {
                                reinterpret_cast<Value *>(v)->~Value();
                                new (v) Value();
                            };
                            t.to_truthy = [](const std::uint64_t *v) -> int {
                                return value_number(*reinterpret_cast<const Value *>(v)) > 0.5 ? 1 : 0;
                            };
                            t.load_const = [](aot::AotCtx *ctx, std::uint32_t insn_idx,
                                              std::uint64_t *out) -> int {
                                try {
                                    auto &e = *static_cast<AotCallEnv *>(ctx->env);
                                    const auto &ins = e.program->instructions[insn_idx];
                                    Value res;
                                    if (ins.type1 == DataType::string)
                                        res = PackageString{e.impl->package.string_at(ins.reference_value())};
                                    else if (ins.immediate_kind == Instruction::ImmediateKind::int32 &&
                                             ins.symbol_id != Instruction::no_symbol)
                                        res = FunctionReference{ins.symbol_id};
                                    else if (ins.immediate_kind == Instruction::ImmediateKind::int32)
                                        res = ins.immediate_i32();
                                    else if (ins.immediate_kind == Instruction::ImmediateKind::real64 ||
                                             ins.immediate_kind == Instruction::ImmediateKind::real32)
                                        res = narrow_real_to_value(ins.immediate_real());
                                    else if (ins.immediate_kind == Instruction::ImmediateKind::int64)
                                        res = narrow_i64_to_value(ins.immediate_i64());
                                    else
                                        return 0;
                                    new (out) Value(std::move(res));
                                    return 1;
                                } catch (...) {
                                    return 0;
                                }
                            };
                            t.get_var = &Impl::dsi_aot_get_var_itcm;
                            t.set_var = &Impl::dsi_aot_set_var_itcm;
                            t.load_local = [](aot::AotCtx *ctx, std::uint32_t slot,
                                              std::uint32_t insn_idx, std::uint64_t *out) -> int {
                                try {
                                    if (slot >= VmScratch::kMaxLocalSlots)
                                        return 0;
                                    const std::size_t wi = slot >> 6;
                                    const std::uint64_t bit = std::uint64_t{1} << (slot & 63);
                                    if ((ctx->local_present[wi] & bit) != 0) {
                                        new (out) Value(*reinterpret_cast<const Value *>(&ctx->local_slots[slot]));
                                        return 1;
                                    }
                                    new (out) Value(std::int32_t{0});
                                    (void)insn_idx;
                                    return 1;
                                } catch (...) {
                                    return 0;
                                }
                            };
                            t.store_local = [](aot::AotCtx *ctx, std::uint32_t slot,
                                               const std::uint64_t *in) -> int {
                                try {
                                    if (slot >= VmScratch::kMaxLocalSlots)
                                        return 0;
                                    *reinterpret_cast<Value *>(&ctx->local_slots[slot]) =
                                        *reinterpret_cast<const Value *>(in);
                                    ctx->local_present[slot >> 6] |= (std::uint64_t{1} << (slot & 63));
                                    return 1;
                                } catch (...) {
                                    return 0;
                                }
                            };
                            t.binop_val = &Impl::dsi_aot_binop_val_itcm;
                            t.unary_val = [](aot::AotCtx *ctx, std::uint32_t insn_idx,
                                              const std::uint64_t *a, std::uint64_t *out) -> int {
                                try {
                                    auto &e = *static_cast<AotCallEnv *>(ctx->env);
                                    const auto &ins = e.program->instructions[insn_idx];
                                    const std::uint64_t ra = *a;
                                    const std::uint32_t ha = static_cast<std::uint32_t>(ra >> 32);
                                    if (ha == 0xFFF80001u) {
                                        const std::int32_t ia = static_cast<std::int32_t>(ra);
                                        if (ins.opcode() == Opcode::neg) {
                                            if (ia != INT32_MIN) {
                                                *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(-ia);
                                                return 1;
                                            }
                                        } else if (ins.type1 == DataType::boolean) {
                                            *out = (ia > 0) ? Value::kImmFalse : Value::kImmTrue;
                                            return 1;
                                        } else {
                                            *out = (std::uint64_t{0xFFF80001u} << 32) | static_cast<std::uint32_t>(~ia);
                                            return 1;
                                        }
                                    }
                                    Value v(*reinterpret_cast<const Value *>(a));
                                    if (ha >= 0xFFF90000u) {
                                        reinterpret_cast<Value *>(const_cast<std::uint64_t *>(a))->~Value();
                                        new (const_cast<std::uint64_t *>(a)) Value();
                                    }
                                    Value res;
                                    if (ins.opcode() == Opcode::neg)
                                        res = narrow_real_to_value(-value_number(v));
                                    else if (ins.type1 == DataType::boolean)
                                        res = Value(!(value_number(v) > 0.5));
                                    else
                                        res = Value(static_cast<std::int32_t>(~number(v)));
                                    new (out) Value(std::move(res));
                                    return 1;
                                } catch (...) {
                                    return 0;
                                }
                            };
                            t.conv_val = &Impl::dsi_aot_conv_val_itcm;
                            t.cmp_val = &Impl::dsi_aot_cmp_val_itcm;
                            t.call_fn = &Impl::dsi_aot_call_fn_fast;
                            t.get_var_ext = &Impl::dsi_aot_get_var_ext;
                            t.set_var_ext = &Impl::dsi_aot_set_var_ext;
                            t.push_env = [](aot::AotCtx *ctx, std::uint64_t *scope_val,
                                            std::int32_t *out_skip) -> int {
                                try {
                                    auto &e = *static_cast<AotCallEnv *>(ctx->env);
                                    const Value sv = *reinterpret_cast<const Value *>(scope_val);
                                    reinterpret_cast<Value *>(scope_val)->~Value();
                                    new (scope_val) Value();
                                    const int scope = scope_number(sv);
                                    if (scope == -9)
                                        return 0;
                                    auto &envs = e.scratch->environments;
                                    auto &ec = e.scratch->environment_count;
                                    if (ec == envs.size())
                                        envs.emplace_back();
                                    auto &env = envs[ec];
                                    env.saved = e.self_cur;
                                    env.saved_other = e.other_cur;
                                    env.saved_struct = {};
                                    env.index = 0;
                                    env.struct_scope = false;
                                    env.choices.clear();
                                    if (scope == -1) {
                                        if (e.self_cur)
                                            env.choices.push_back(e.self_cur);
                                    } else if (scope == -2) {
                                        if (e.other_cur && e.other_cur->alive)
                                            env.choices.push_back(e.other_cur);
                                    } else {
                                        e.impl->visit_target_candidates(scope, [&](const InstancePtr &inst) {
                                            if (inst->alive && !inst->deactivated)
                                                env.choices.push_back(inst);
                                            return false;
                                        });
                                    }
                                    if (env.choices.empty()) {
                                        env.saved.reset();
                                        env.saved_other.reset();
                                        *out_skip = 1;
                                    } else {
                                        ++ec;
                                        e.other_cur = e.self_cur;
                                        e.self_cur = env.choices[0];
                                        ctx->self_store = e.self_cur ? &e.self_cur->vars : nullptr;
                                        ctx->self_gen_ptr = e.self_cur ? e.self_cur->vars.generation_ptr() : nullptr;
                                        *out_skip = 0;
                                    }
                                    return 1;
                                } catch (...) {
                                    return 0;
                                }
                            };
                            t.pop_env = [](aot::AotCtx *ctx, std::uint32_t insn_idx,
                                           std::int32_t *out_again) -> int {
                                try {
                                    auto &e = *static_cast<AotCallEnv *>(ctx->env);
                                    const auto &ins = e.program->instructions[insn_idx];
                                    auto &envs = e.scratch->environments;
                                    auto &ec = e.scratch->environment_count;
                                    if (ec == 0)
                                        return 0;
                                    auto &env = envs[ec - 1];
                                    if (!ins.environment_exit() && ++env.index < env.choices.size()) {
                                        e.self_cur = env.choices[env.index];
                                        ctx->self_store = e.self_cur ? &e.self_cur->vars : nullptr;
                                        ctx->self_gen_ptr = e.self_cur ? e.self_cur->vars.generation_ptr() : nullptr;
                                        *out_again = 1;
                                    } else {
                                        e.self_cur = env.saved;
                                        e.other_cur = env.saved_other;
                                        ctx->self_store = e.self_cur ? &e.self_cur->vars : nullptr;
                                        ctx->self_gen_ptr = e.self_cur ? e.self_cur->vars.generation_ptr() : nullptr;
                                        --ec;
                                        env.choices.clear();
                                        if (env.choices.capacity() > 256)
                                            std::vector<InstancePtr>{}.swap(env.choices);
                                        env.saved.reset();
                                        env.saved_other.reset();
                                        *out_again = 0;
                                    }
                                    return 1;
                                } catch (...) {
                                    return 0;
                                }
                            };
                            return t;
                        }();
                        aot_env.host = &kHost;
                        static_assert(sizeof(Instruction) == 24);
                        static_assert(offsetof(Instruction, symbol_id) == 16);
                        aot::AotCtx aot_ctx{};
                        aot_ctx.local_slots = reinterpret_cast<std::uint64_t *>(scratch.local_slots);
                        aot_ctx.local_present = scratch.local_slot_present;
                        aot_ctx.gml_pc = 0;
                        aot_ctx.budget = static_cast<std::uint32_t>(event_budget);
                        aot_ctx.env = &aot_env;
                        aot_ctx.insns = program.instructions.data();
                        aot_ctx.var_cache = scratch.variable_cache;
                        aot_ctx.var_cache_gen = scratch.variable_cache_generation;
                        aot_ctx.engine_gen_ptr = engine.generation_ptr();
                        aot_ctx.self_store = self ? &self->vars : nullptr;
                        aot_ctx.self_gen_ptr = self ? self->vars.generation_ptr() : nullptr;
                        aot_ctx.global_store = &globals;
                        aot_ctx.global_gen_ptr = globals.generation_ptr();
                        const std::uint32_t aot_res = aot_entry->fn(&kHost, &aot_ctx, 0);
                        if (aot_res == aot::kDone) {
                            while (scratch.environment_count > aot_env.saved_env_count) {
                                --scratch.environment_count;
                                auto &env = scratch.environments[scratch.environment_count];
                                env.choices.clear();
                                env.saved.reset();
                                env.saved_other.reset();
                            }
#if REGML_DSI
                            extern std::uint32_t g_dsi_aot_ok;
                            ++g_dsi_aot_ok;
#endif
                            executed_in_code += aot_entry->compiled_ops;
                            event_budget += aot_entry->compiled_ops;
                            return std::monostate{};
                        }
#if REGML_DSI
                        extern std::uint32_t g_dsi_aot_deopt;
                        ++g_dsi_aot_deopt;
#endif
                        self = aot_env.self_cur;
                        other = aot_env.other_cur;
                        const std::uint32_t deopt_pc = aot_res >> 8;
                        const auto reason = static_cast<std::uint8_t>(aot_res & 0xFFu);
                        if (aot_ctx.eval_sp > 0 &&
                            static_cast<std::size_t>(aot_ctx.eval_sp) <= aot::kMaxEvalStack) {
                            if (reason == aot::kDeoptHostError || reason == aot::kDeoptOom ||
                                reason == aot::kDeoptDivZero) {
                                for (std::int32_t si = 0; si < aot_ctx.eval_sp; ++si) {
                                    reinterpret_cast<Value *>(&aot_ctx.eval_stack[si])->~Value();
                                    new (&aot_ctx.eval_stack[si]) Value();
                                }
                            } else {
                                for (std::int32_t si = 0; si < aot_ctx.eval_sp; ++si) {
                                    Value v = std::move(*reinterpret_cast<Value *>(&aot_ctx.eval_stack[si]));
                                    reinterpret_cast<Value *>(&aot_ctx.eval_stack[si])->~Value();
                                    new (&aot_ctx.eval_stack[si]) Value();
                                    stack.push_back(std::move(v));
                                    stack_types.push_back(DataType::variable);
                                }
                            }
                        }
                        pc = deopt_pc;
                        if (const auto resume_idx = program.instruction_at(pc))
                            instruction_index = *resume_idx;
                    }
                }
            }
#endif
            while (pc < program.byte_length) {
                if (!streamed && exec_meta && !struct_self) {
                    Value fast_result;
                    if (execute_fast_itcm(code, program, *exec_meta, scratch, self, other, struct_self,
                                          pc, instruction_index, current_stack_type, executed_in_code, fast_result)) {
                        return fast_result;
                    }
                    if (pc >= program.byte_length)
                        break;
                }
                last_instruction_pc = pc;
                ++event_budget;
                // Check the runaway-event budget in batches to keep the guard
                // cheaper in the opcode loop. Overshoot is bounded to 63 ops.
                if ((event_budget & 63U) == 0 && event_budget > 20'000'000)
                    throw Error(ErrorKind::vm, "event instruction budget exhausted", program.origin + pc);
                ++executed_in_code;
#if REGML_DSI
                const auto &ins = streamed ? fetch_streamed(pc) : program.instructions[instruction_index];
#else
                const auto &ins = program.instructions[instruction_index];
#endif
                const auto opcode = ins.opcode();
#if REGML_WIIU
                if (!event_stack.empty() && event_stack.back().type == 8 && (executed_in_code & 63U) == 0)
                    wiiu_load_trace(std::string("draw-vm-progress code=") +
                                    std::string(package.code_name(static_cast<std::size_t>(code))) +
                                    " executed=" + std::to_string(executed_in_code) +
                                    " pc=" + std::to_string(pc) + " opcode=" +
                                    std::string(opcode_name(opcode)));
                if (code == 44 && executed_in_code <= 120)
                    wiiu_load_trace(std::string("launch-param-step pc=") + std::to_string(pc) +
                                    " opcode=" + std::string(opcode_name(opcode)));
                if (event_budget % 1000 == 0)
                    wiiu_load_trace(
                        std::string("instruction-progress count=") + std::to_string(event_budget) +
                        " code=" + std::string(package.code_name(static_cast<std::size_t>(code))) +
                        " pc=" + std::to_string(pc) + " opcode=" + std::string(opcode_name(opcode)));
#endif
                current_stack_type = (exec_meta && exec_meta->code == code) ? exec_meta->stack_types[instruction_index] : compute_stack_type(ins);
                std::size_t next = pc + ins.size;
                const auto local_slot =
                    (exec_meta && exec_meta->code == code &&
                     instruction_index < exec_meta->local_slots.size())
                        ? exec_meta->local_slots[instruction_index]
                        : ProgramExecMeta::kNoLocalSlot;
                auto local_slot_present = [&](std::uint16_t slot) noexcept -> bool {
                    return slot < VmScratch::kMaxLocalSlots &&
                           (scratch.local_slot_present[slot >> 6] &
                            (std::uint64_t{1} << (slot & 63))) != 0;
                };
                auto local_slot_write = [&](std::uint16_t slot, const Value &new_value) {
                    scratch.local_slots[slot] = new_value;
                    scratch.local_slot_present[slot >> 6] |=
                        std::uint64_t{1} << (slot & 63);
                    if (static_cast<std::size_t>(slot) + 1 > scratch.local_slot_used)
                        scratch.local_slot_used = static_cast<std::size_t>(slot) + 1;
                };
                auto variable = [&](bool writing, const Value &value = std::monostate{}) -> Value {
                    const auto id = static_cast<std::size_t>(ins.symbol_id);
                    const auto kind = (ins.reference_value() >> 24) & 0xf8;
                    const int encoded_scope =
                        regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
                    const bool side_effect_variable =
                        ins.symbol_id != Instruction::no_symbol &&
                        (writing ? linked.variables[id].write_side_effect : linked.variables[id].read_side_effect);
                    if (ins.symbol_id != Instruction::no_symbol && !side_effect_variable && kind == 0xa0) {
                        auto &cached = scratch.variable_cache[id & VmScratch::kVarCacheMask];
                        if (cached.generation == variable_cache_generation && cached.symbol == id &&
                            cached.value) {
                            if (encoded_scope == -7 && cached.store == &locals &&
                                cached.store_generation == locals.generation() &&
                                local_slot == ProgramExecMeta::kNoLocalSlot) {
                                if (writing) {
                                    *cached.value = value;
                                    return value;
                                }
                                return *cached.value;
                            }
                            if (!struct_self && self && (encoded_scope == -1 || encoded_scope == -6)) {
                                if (cached.store == &self->vars &&
                                    cached.store_generation == self->vars.generation() &&
                                    cached.engine_size == engine.generation()) {
                                    if (writing) {
                                        *cached.value = value;
                                        note_instance_geometry_write(&self->vars, linked.variables[id].name);
                                        return value;
                                    }
                                    return *cached.value;
                                }
                                if (cached.store == &engine &&
                                    cached.store_generation == engine.generation()) {
                                    if (writing) {
                                        *cached.value = value;
                                        return value;
                                    }
                                    return *cached.value;
                                }
                            }
                        }
                    }
                    const auto &symbol = linked.variables[id];
                    std::string_view name = symbol.name;
                    int array_index = -1;
                    std::array<char, 96> indexed_buffer{};
                    std::string indexed_heap;
                    auto build_indexed_name = [&]() -> std::string_view {
                        if (array_index < 0)
                            return symbol.name;
                        if (symbol.name.size() + 16 <= indexed_buffer.size()) {
                            char *out = indexed_buffer.data();
                            for (const char ch : symbol.name)
                                *out++ = ch;
                            *out++ = '[';
                            const auto res = std::to_chars(out, indexed_buffer.data() + indexed_buffer.size() - 1,
                                                           array_index);
                            out = res.ptr;
                            *out++ = ']';
                            return std::string_view(indexed_buffer.data(),
                                                    static_cast<std::size_t>(out - indexed_buffer.data()));
                        }
                        indexed_heap.assign(symbol.name);
                        indexed_heap.push_back('[');
                        char digits[16];
                        const auto res = std::to_chars(digits, digits + sizeof(digits), array_index);
                        indexed_heap.append(digits, res.ptr);
                        indexed_heap.push_back(']');
                        return indexed_heap;
                    };
#if REGML_WIIU
                    if (code == 44 && pc == 24)
                        wiiu_load_trace(std::string("local-store symbol=") + std::to_string(id) + " length=" +
                                        std::to_string(name.size()) + " name=" + std::string(name));
#endif
                    int scope = encoded_scope;
                    StructPtr explicit_struct;
                    if (kind == 0 || kind == 0x10 || kind == 0x90) {
                        array_index = number(pop());
                        if (array_index < 0 || array_index >= 32000 * 32000)
                            throw Error(ErrorKind::vm, "array index out of range");
                        scope = scope_number(pop());
                        name = build_indexed_name();
                    } else if (kind == 0x80)
                        scope = scope_number(pop());
                    else if (kind == 0xe0)
                        scope = static_cast<int>(static_cast<std::uint16_t>(ins.word)) + 100000;
                    else if (kind != 0xa0)
                        throw Error(ErrorKind::unsupported,
                                    "unsupported variable reference kind " + std::to_string(kind));
                    if (!writing && array_index < 0 && opcode == Opcode::push_builtin && name == "infinity")
                        return std::numeric_limits<double>::infinity();
                    if (scope == -9) {
                        const auto receiver = pop();
                        if (const auto object = value_get_if<StructPtr>(&receiver))
                            explicit_struct = *object;
                        else if (const auto callable = value_get_if<CallablePtr>(&receiver);
                                 callable && *callable) {
                            if (!(*callable)->properties)
                                (*callable)->properties = make_struct();
                            explicit_struct = (*callable)->properties;
                        } else {
                            scope = scope_number(receiver);
                        }
                    }
                    if (!explicit_struct && !struct_self && !writing && array_index < 0 &&
                        name.starts_with("bbox_")) {
                        const auto *found = first_target_for_variable(scope, self, other);
                        if (!found)
                            return 0.0;
                        const auto b = bounds(*found);
                        if (name == "bbox_left")
                            return std::floor(b.left);
                        if (name == "bbox_right")
                            return std::ceil(b.right) - 1;
                        if (name == "bbox_top")
                            return std::floor(b.top);
                        if (name == "bbox_bottom")
                            return std::ceil(b.bottom) - 1;
                    }
                    if (!explicit_struct && !struct_self && !writing && array_index < 0 &&
                        (name == "sprite_width" || name == "sprite_height" || name == "sprite_xoffset" ||
                         name == "sprite_yoffset" || name == "image_number")) {
                        const auto *found = first_target_for_variable(scope, self, other);
                        if (!found)
                            return 0.0;
                        const int id = number(found->var_at("sprite_index"));
                        if (!assets.sprite_exists(id))
                            return 0.0;
                        const auto &spr = assets.sprite(id);
                        if (name == "sprite_width")
                            return static_cast<double>(spr.width) *
                                   value_number(found->var_at("image_xscale"));
                        if (name == "sprite_height")
                            return static_cast<double>(spr.height) *
                                   value_number(found->var_at("image_yscale"));
                        if (name == "sprite_xoffset")
                            return static_cast<double>(spr.ox) *
                                   value_number(found->var_at("image_xscale"));
                        if (name == "sprite_yoffset")
                            return static_cast<double>(spr.oy) *
                                   value_number(found->var_at("image_yscale"));
                        return static_cast<double>(spr.frames.size());
                    }
                    VariableStore *store = nullptr;
                    Instance *store_inst = nullptr;
                    bool multi_target = false;
                    const bool struct_scope = scope == -1 || scope == -6;
                    const bool struct_store = explicit_struct || (struct_self && struct_scope);
                    const bool static_store = scope == -16;
                    if (explicit_struct)
                        store = &explicit_struct->variables;
                    else if (struct_self && struct_scope)
                        store = &struct_self->variables;
                    else if (scope == -5)
                        store = &globals;
                    else if (static_store)
                        store = &ensure_static_struct(code)->variables;
                    else if (scope == -7 || name.starts_with("argument"))
                        store = &locals;
                    else if (engine.contains(name) || (kind == 0xa0 && opcode == Opcode::push_builtin &&
                                                       (!self || (!self->builtin_slot(name) && !self->vars.contains(name)))))
                        store = &engine;
                    // Global-script initializers run without an instance. Their implicit
                    // self-scope writes still initialize globals (including script
                    // function values such as `console`).
                    else if (scope == -1 && !self)
                        store = &globals;
                    else if ((scope == -1 || scope == -6) && self) {
                        store = &self->vars;
                        store_inst = self.get();
                    } else if (scope == -2 && other) {
                        store = &other->vars;
                        store_inst = other.get();
                    } else {
                        multi_target = writing;
                        if (!writing) {
                            auto *found = first_target_for_variable(scope, self, other);
                            if (!found)
                                return missing_target_builtin_default(symbol.name);
                            store = &found->vars;
                            store_inst = found;
                        }
                    }
                    auto access = [&](VariableStore *store, Instance *target_inst = nullptr) -> Value {
                        auto ensure_indexed_name = [&]() -> std::string_view { return name; };
                        if (target_inst) {
                            if (auto *slot = target_inst->builtin_slot(name)) {
                                if (writing) {
                                    *slot = value;
                                    note_instance_geometry_write(store, name);
                                    if (name == "depth")
                                        target_inst->manual_depth = true;
                                    else if (name == "layer")
                                        target_inst->manual_depth = false;
                                    if (name == "speed" || name == "direction") {
                                        double c = 1.0, s = 0.0;
                                        fast_sincos_deg(value_number(target_inst->v_direction), c, s);
                                        const double spd = value_number(target_inst->v_speed);
                                        target_inst->v_hspeed = spd * c;
                                        target_inst->v_vspeed = -spd * s;
                                    } else if (name == "hspeed" || name == "vspeed") {
                                        update_polar_from_velocity(value_number(target_inst->v_hspeed),
                                                                   value_number(target_inst->v_vspeed),
                                                                   target_inst->v_speed, target_inst->v_direction);
                                    }
                                    return value;
                                }
                                return *slot;
                            }
                        }
                        if (!writing && array_index < 0 && name == "undefined")
                            return std::monostate{};
                        const bool slot_has_value =
                            store == &locals && local_slot != ProgramExecMeta::kNoLocalSlot &&
                            local_slot_present(local_slot);
                        if (!writing && array_index < 0 && store == &locals && name == "argument_count" &&
                            !locals.contains(name))
                            return static_cast<std::int32_t>(arguments.size());
                        if (!writing && array_index < 0 && store == &locals && !slot_has_value &&
                            !locals.contains(name) && name.starts_with("argument") && name.size() > 8 &&
                            std::all_of(name.begin() + 8, name.end(),
                                        [](unsigned char ch) { return std::isdigit(ch) != 0; }))
                            return std::monostate{};
                        if (store == &locals && !slot_has_value) {
                            if (array_index >= 0 && name.starts_with("argument[")) {
                                const auto iname = ensure_indexed_name();
                                const auto flat = store->find(iname);
                                if (flat != store->end()) {
                                    if (writing)
                                        flat->second = value;
                                    return writing ? value : flat->second;
                                }
                                if (!writing && kind != 0x90)
                                    return std::monostate{};
                            } else if (array_index < 0 && name.starts_with("argument[") &&
                                       store->contains(name)) {
                                if (writing)
                                    (*store)[name] = value;
                                return store->at(name);
                            }
                        }
                        if (array_index >= 0) {
                            Value *base_value = nullptr;
                            const bool slot_backed =
                                store == &locals && local_slot != ProgramExecMeta::kNoLocalSlot;
                            if (slot_backed) {
                                if (local_slot_present(local_slot)) {
                                    base_value = &scratch.local_slots[local_slot];
                                } else if (!writing && kind != 0x90) {
                                    return std::monostate{};
                                } else {
                                    local_slot_write(local_slot, ArrayPtr(new ArrayValue));
                                    base_value = &scratch.local_slots[local_slot];
                                }
                            } else {
                                const bool cache_array_base =
                                    !multi_target && !explicit_struct && !struct_store && !static_store &&
                                    store != &engine && (target_inst != nullptr || store == &globals);
                                VariableStore::iterator base;
                                bool has_base = false;
                                if (cache_array_base) {
                                    if (Value *cached_base = lookup_or_create_store_var(
                                            static_cast<std::uint32_t>(id), store, target_inst, false,
                                            target_inst != nullptr)) {
                                        base_value = cached_base;
                                        has_base = true;
                                    }
                                } else {
                                    base = store->find(symbol.name);
                                    if (base != store->end()) {
                                        base_value = &base->second;
                                        has_base = true;
                                    }
                                }
                                if (!has_base) {
                                    const auto flat_name = ensure_indexed_name();
                                    if (const auto flat = store->find(flat_name); flat != store->end()) {
                                        if (writing)
                                            flat->second = value;
                                        return writing ? value : flat->second;
                                    }
                                    if (!writing && kind != 0x90)
                                        return std::monostate{};
                                    if (cache_array_base) {
                                        base_value = lookup_or_create_store_var(
                                            static_cast<std::uint32_t>(id), store, target_inst, true,
                                            target_inst != nullptr);
                                        if (!base_value)
                                            return std::monostate{};
                                    } else {
                                        base = store->emplace(symbol.name, ArrayPtr(new ArrayValue)).first;
                                        base_value = &base->second;
                                    }
                                }
                            }
                            auto array = value_get_if<ArrayPtr>(base_value);
                            if ((writing || kind == 0x90) && (!array || !*array)) {
                                *base_value = ArrayPtr(new ArrayValue);
                                array = value_get_if<ArrayPtr>(base_value);
                            }
                            if (!array || !*array)
                                throw Error(ErrorKind::vm,
                                            "indexed variable is not an array: " + std::string(symbol.name));
                            const int row = array_index / 32000, col = array_index % 32000;
                            if (kind == 0x90) {
                                if (array->use_count() > 2) {
                                    *base_value = ArrayPtr(new ArrayValue(**array));
                                    array = value_get_if<ArrayPtr>(base_value);
                                }
                                auto *element = (*array)->elements.find(array_index);
                                if (!element || !value_holds<ArrayPtr>(*element) ||
                                    !value_get<ArrayPtr>(*element)) {
                                    (*array)->elements[array_index] = ArrayPtr(new ArrayValue);
                                    auto &length = (*array)->row_lengths[row];
                                    length =
                                        std::max<std::int32_t>(length, static_cast<std::int32_t>(col + 1));
                                    if (row == 0) (*array)->row0_length = length;
                                }
                                return (*array)->elements.at(array_index);
                            }
                            if (writing) {
                                if (array->use_count() > 2) {
                                    *base_value = ArrayPtr(new ArrayValue(**array));
                                    array = value_get_if<ArrayPtr>(base_value);
                                }
                                if ((*array)->elements.size() >= 1'000'000)
                                    throw Error(ErrorKind::vm, "array element limit reached");
                                (*array)->elements[array_index] = value;
                                auto &length = (*array)->row_lengths[row];
                                length = std::max<std::int32_t>(length, static_cast<std::int32_t>(col + 1));
                                if (row == 0) (*array)->row0_length = length;
                                return value;
                            }
                            const auto length = (*array)->row_lengths.find(row);
                            if (length == (*array)->row_lengths.end() || col >= length->second)
                                return std::monostate{};
                            const auto *element = (*array)->elements.find(array_index);
                            return element ? *element : Value{std::int32_t{0}};
                        }
                        if (store == &locals && local_slot != ProgramExecMeta::kNoLocalSlot) {
                            if (writing) {
                                local_slot_write(local_slot, value);
                                return value;
                            }
                            if (!local_slot_present(local_slot))
                                return std::int32_t{0};
                            return scratch.local_slots[local_slot];
                        }
                        const bool cacheable =
                            !multi_target && !explicit_struct && name != "depth" && name != "layer" &&
                            (store != &engine || (name != "event_type" && name != "event_number"));
                        auto &cached = scratch.variable_cache[id & VmScratch::kVarCacheMask];
                        const bool cache_hit = cacheable && cached.generation == variable_cache_generation &&
                                               cached.symbol == id && cached.store == store &&
                                               cached.store_generation == store->generation() && cached.value;
                        const bool cached_store_target =
                            !multi_target && !explicit_struct && !struct_store && !static_store &&
                            (store_inst != nullptr || store == &globals);
                        if (writing) {
                            Value *destination_pointer = nullptr;
                            if (cache_hit) {
                                destination_pointer = cached.value;
                            } else if (cached_store_target) {
                                destination_pointer = lookup_or_create_store_var(
                                    static_cast<std::uint32_t>(id), store, store_inst, true,
                                    store_inst != nullptr);
                            } else if (store == &locals) {
#if REGML_WIIU
                                if (code == 44 && pc == 24)
                                    wiiu_load_trace("local-store.insert.begin");
#endif
                                destination_pointer = &store->try_emplace(name).first->second;
#if REGML_WIIU
                                if (code == 44 && pc == 24)
                                    wiiu_load_trace("local-store.insert.end");
#endif
                            } else {
                                destination_pointer = &(*store)[name];
                            }
                            Value &destination = *destination_pointer;
                            destination = value;
                            if (!struct_store && !static_store && store != &engine && store != &globals &&
                                store != &locals)
                                note_instance_geometry_write(store, name);
                            if (!struct_store && !static_store && store != &engine && store != &globals &&
                                store != &locals && (name == "depth" || name == "layer")) {
                                const bool manual_depth = name == "depth";
                                bool marked = false;
                                auto mark_instance = [&](const InstancePtr &instance) {
                                    if (instance && &instance->vars == store) {
                                        instance->manual_depth = manual_depth;
                                        marked = true;
                                    }
                                };
                                mark_instance(self);
                                mark_instance(other);
                                if (!marked)
                                    if (const auto found = instance_store_owners.find(store);
                                        found != instance_store_owners.end())
                                        found->second->manual_depth = manual_depth;
                            }
                            if (cacheable)
                                cached = {store, &destination, static_cast<std::uint32_t>(id),
                                          variable_cache_generation,
                                          engine.generation(), store->generation()};
                            if (store == &engine && name == "room")
                                pending_room = number(value);
                            if (target_inst) {
                                if (name == "speed" || name == "direction") {
                                    double c = 1.0, s = 0.0;
                                    fast_sincos_deg(value_number(target_inst->v_direction), c, s);
                                    const double speed = value_number(target_inst->v_speed);
                                    target_inst->v_hspeed = speed * c;
                                    target_inst->v_vspeed = -speed * s;
                                }
                                if (name == "hspeed" || name == "vspeed") {
                                    const double h = value_number(target_inst->v_hspeed),
                                                 v = value_number(target_inst->v_vspeed);
                                    update_polar_from_velocity(h, v, target_inst->v_speed, target_inst->v_direction);
                                }
                            }
                            return value;
                        }
                        if (name == "instance_count")
                            return static_cast<std::int32_t>(instances.size());
                        Value *found_value = cache_hit ? cached.value : nullptr;
                        if (!found_value) {
                            if (cached_store_target) {
                                found_value = lookup_or_create_store_var(
                                    static_cast<std::uint32_t>(id), store, store_inst, false,
                                    store_inst != nullptr);
                            } else {
                                const auto it = store->find(name);
                                if (it != store->end())
                                    found_value = &it->second;
                            }
                            if (found_value && cacheable)
                                cached = {store, found_value, static_cast<std::uint32_t>(id),
                                          variable_cache_generation,
                                          engine.generation(), store->generation()};
                        }
                        if (!found_value && struct_store) {
                            const StructValue *struct_target =
                                explicit_struct ? explicit_struct.get() : struct_self.get();
                            if (const auto *inherited =
                                    find_struct_variable(struct_target->static_parent.get(), name))
                                return *inherited;
                        }
                        if (!found_value && (name.starts_with("u_") || name.starts_with("tex_")))
                            return std::int32_t{-1};
                        if (!found_value)
                            return std::int32_t{0};
                        return *found_value;
                    };
                    if (multi_target) {
                        bool found = false;
                        visit_target_candidates(scope, [&](const InstancePtr &target) {
                            if (target->alive && !target->deactivated) {
                                access(&target->vars, target.get());
                                found = true;
                            }
                            return false;
                        });
                        if (!found)
                            return value;
                        return value;
                    }
                    return access(store, store_inst);
                };
                switch (opcode) {
                case Opcode::push_i:
                case Opcode::push:
                case Opcode::push_local:
                case Opcode::push_global:
                case Opcode::push_builtin:
                    if (ins.type1 == DataType::variable)
                        push(variable(false), ins.type1);
                    else if (ins.type1 == DataType::string)
                        push(PackageString{package.string_at(ins.reference_value())}, ins.type1);
                    else if (ins.immediate_kind == Instruction::ImmediateKind::int32 &&
                             ins.symbol_id != Instruction::no_symbol)
                        push(FunctionReference{ins.symbol_id}, DataType::variable);
                    else if (ins.immediate_kind == Instruction::ImmediateKind::int32)
                        push(ins.immediate_i32(), ins.type1);
                    else if (ins.immediate_kind == Instruction::ImmediateKind::real64)
                        push(narrow_real_to_value(ins.immediate_real()), ins.type1);
                    else if (ins.immediate_kind == Instruction::ImmediateKind::real32)
                        push(narrow_real_to_value(ins.immediate_real()), ins.type1);
                    else if (ins.immediate_kind == Instruction::ImmediateKind::int64)
                        push(narrow_i64_to_value(ins.immediate_i64()), ins.type1);
                    else
                        throw Error(ErrorKind::unsupported, "unsupported native push");
                    break;
                case Opcode::pop: {
                    if (ins.type1 == DataType::int16)
                        throw Error(ErrorKind::unsupported, "native stack swap pending");
                    // store.v.* leaves the value on top of scope/index; store.*.v puts it underneath
                    if (ins.type1 != DataType::variable) {
                        auto v = pop();
                        variable(true, v);
                    } else {
                        const auto kind = (ins.reference_value() >> 24) & 0xf8;
                        std::array<std::pair<Value, DataType>, 3> address;
                        std::size_t address_count = 0;
                        if (kind == 0) {
                            address[1] = pop_entry();
                            address[0] = pop_entry();
                            address_count = 2;
                            if (scope_number(address[0].first) == -9) {
                                address[2] = pop_entry();
                                address_count = 3;
                            }
                        } else if (kind == 0x80) {
                            address[0] = pop_entry();
                            address_count = 1;
                            if (scope_number(address[0].first) == -9) {
                                address[1] = pop_entry();
                                address_count = 2;
                            }
                        }
                        auto v = pop();
                        if (kind == 0x80) {
                            if (address_count == 2)
                                push(std::move(address[1].first), address[1].second);
                            if (address_count > 0)
                                push(std::move(address[0].first), address[0].second);
                        } else if (kind == 0) {
                            if (address_count == 3)
                                push(std::move(address[2].first), address[2].second);
                            if (address_count > 1)
                                push(std::move(address[0].first), address[0].second);
                            if (address_count > 0)
                                push(std::move(address[1].first), address[1].second);
                        } else {
                            for (std::size_t i = 0; i < address_count; ++i)
                                push(std::move(address[i].first), address[i].second);
                        }
                        variable(true, v);
                    }
                    break;
                }
                case Opcode::conv: {
                    auto v = pop();
                    if (ins.type2() == DataType::int32)
                        push(static_cast<std::int32_t>(number(v)), ins.type2());
                    else if (ins.type2() == DataType::real)
                        push(value_number(v), ins.type2());
                    else if (ins.type2() == DataType::boolean)
                        push(value_truthy(v), ins.type2());
                    else
                        push(v, ins.type2());
                    break;
                }
                case Opcode::dup: {
                    auto type = ins.type1;
                    auto duplicate_size = static_cast<std::size_t>(ins.extra());
                    auto swap_size = static_cast<std::size_t>((ins.comparison() & 0x7f) >> 3);
                    if (type == DataType::int16) {
                        type = DataType::variable;
                        std::swap(duplicate_size, swap_size);
                    }
                    const auto type_size = [](DataType value) -> std::size_t {
                        switch (value) {
                        case DataType::real:
                        case DataType::int64:
                            return 8;
                        case DataType::float32:
                        case DataType::int32:
                        case DataType::boolean:
                        case DataType::string:
                        case DataType::int16:
                            return 4;
                        case DataType::variable:
                            return 16;
                        }
                        return 0;
                    };
                    auto entries_for_size = [&](std::size_t end, std::size_t bytes) {
                        std::size_t count = 0;
                        while (bytes > 0 && count < end) {
                            const auto size = type_size(stack_types[end - count - 1]);
                            if (size == 0)
                                throw Error(ErrorKind::vm, "DUP stack size mismatch", program.origin + pc);
                            // The host stack stores one complete Value per slot. Newer
                            // GameMaker bytecode can request a byte span that ends inside
                            // a host slot, so round up to the containing value instead of
                            // aborting the whole event on a size-boundary mismatch.
                            bytes = size >= bytes ? 0 : bytes - size;
                            ++count;
                        }
                        if (bytes != 0) {
                            throw Error(ErrorKind::vm, "DUP stack underflow", program.origin + pc);
                        }
                        return count;
                    };
                    if (swap_size != 0) {
                        const auto top_count =
                            entries_for_size(stack.size(), duplicate_size * type_size(type));
                        const auto bottom_count =
                            entries_for_size(stack.size() - top_count, swap_size * type_size(type));
                        const auto first = stack.size() - top_count - bottom_count;
                        std::rotate(stack.begin() + static_cast<std::ptrdiff_t>(first),
                                    stack.begin() + static_cast<std::ptrdiff_t>(first + bottom_count),
                                    stack.end());
                        std::rotate(stack_types.begin() + static_cast<std::ptrdiff_t>(first),
                                    stack_types.begin() + static_cast<std::ptrdiff_t>(first + bottom_count),
                                    stack_types.end());
                    } else {
                        const auto duplicate_count =
                            entries_for_size(stack.size(), (duplicate_size + 1) * type_size(type));
                        const auto original_size = stack.size();
                        if (duplicate_count > 4096 - original_size)
                            throw Error(ErrorKind::vm, "native VM stack limit", program.origin + pc);
                        const auto first = original_size - duplicate_count;
                        stack.reserve(original_size + duplicate_count);
                        stack_types.reserve(original_size + duplicate_count);
                        for (std::size_t i = first; i < original_size; ++i) {
                            Value duplicate = stack[i];
                            push(std::move(duplicate), stack_types[i]);
                        }
                    }
                    break;
                }
                case Opcode::popz:
                    pop();
                    break;
                case Opcode::add:
                case Opcode::sub:
                case Opcode::mul:
                case Opcode::div:
                case Opcode::rem:
                case Opcode::mod:
                case Opcode::cmp:
                case Opcode::bit_and:
                case Opcode::bit_or:
                case Opcode::bit_xor:
                case Opcode::shl:
                case Opcode::shr: {
                    const auto right = pop(), left = pop();
                    if (opcode == Opcode::cmp && (value_holds<std::monostate>(left) ||
                                                  value_holds<std::monostate>(right))) {
                        const bool equal = value_holds<std::monostate>(left) &&
                                           value_holds<std::monostate>(right);
                        if (ins.comparison() == 3)
                            push(equal);
                        else if (ins.comparison() == 4)
                            push(!equal);
                        else
                            push(false);
                        break;
                    }
                    if (value_is_string(left) && value_is_string(right)) {
                        const auto a = value_string_view(left);
                        const auto b = value_string_view(right);
                        if (opcode == Opcode::add) {
                            if (a.size() + b.size() > 1'048'576)
                                throw Error(ErrorKind::vm, "string limit");
                            std::string result;
                            result.reserve(a.size() + b.size());
                            result.append(a).append(b);
                            push(std::move(result));
                        } else if (opcode == Opcode::cmp) {
                            const int c = a.compare(b);
                            push(ins.comparison() == 1   ? c < 0
                                 : ins.comparison() == 2 ? c <= 0
                                 : ins.comparison() == 3 ? c == 0
                                 : ins.comparison() == 4 ? c != 0
                                 : ins.comparison() == 5 ? c >= 0
                                                         : c > 0);
                        } else
                            throw Error(ErrorKind::unsupported, "string arithmetic");
                        break;
                    }
                    if (opcode == Opcode::cmp && (value_is_string(left) || value_is_string(right))) {
                        const auto is_numeric = [](const Value &value) {
                            return value_holds<std::int32_t>(value) ||
                                   value_holds<double>(value) ||
                                   value_holds<bool>(value);
                        };
                        auto try_parse_real = [](std::string_view sv, double &out) noexcept -> bool {
                            while (!sv.empty() &&
                                   (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' ||
                                    sv.front() == '\n'))
                                sv.remove_prefix(1);
                            while (!sv.empty() &&
                                   (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' ||
                                    sv.back() == '\n'))
                                sv.remove_suffix(1);
                            if (sv.empty())
                                return false;
                            std::string s(sv);
                            char *end = nullptr;
                            out = std::strtod(s.c_str(), &end);
                            return end == s.c_str() + s.size() && std::isfinite(out);
                        };
                        const Value &str_val = value_is_string(left) ? left : right;
                        const Value &other_val = value_is_string(left) ? right : left;
                        double parsed = 0.0;
                        if (is_numeric(other_val) && try_parse_real(value_string_view(str_val), parsed)) {
                            const double a = value_is_string(left) ? parsed : value_number(left);
                            const double b = value_is_string(right) ? parsed : value_number(right);
                            push(compare_numbers(a, b, ins.comparison(), comparison_epsilon));
                        } else {
                            push(ins.comparison() == 4);
                        }
                        break;
                    }
                    if (opcode == Opcode::cmp && (ins.comparison() == 3 || ins.comparison() == 4)) {
                        const auto is_numeric = [](const Value &value) {
                            return value_holds<std::int32_t>(value) ||
                                   value_holds<double>(value) ||
                                   value_holds<bool>(value);
                        };
                        bool equal = false;
                        if (is_numeric(left) && is_numeric(right)) {
                            equal = compare_numbers(value_number(left), value_number(right), 3,
                                                    comparison_epsilon);
                        } else if (const auto array_left = value_get_if<ArrayPtr>(&left)) {
                            if (const auto array_right = value_get_if<ArrayPtr>(&right))
                                equal = array_left->get() == array_right->get();
                        } else if (const auto function_left = value_get_if<FunctionReference>(&left)) {
                            if (const auto function_right = value_get_if<FunctionReference>(&right))
                                equal = function_left->symbol_id == function_right->symbol_id;
                        } else if (const auto callable_left = value_get_if<CallablePtr>(&left)) {
                            if (const auto callable_right = value_get_if<CallablePtr>(&right))
                                equal = callable_left->get() == callable_right->get();
                        } else if (const auto struct_left = value_get_if<StructPtr>(&left)) {
                            if (const auto struct_right = value_get_if<StructPtr>(&right))
                                equal = struct_left->get() == struct_right->get();
                        }
                        push(ins.comparison() == 3 ? equal : !equal);
                        break;
                    }
                    if (left.is_int32() && right.is_int32()) {
                        const std::int32_t ia = left.as_int32(), ib = right.as_int32();
                        if (opcode == Opcode::cmp) {
                            const auto c = ins.comparison();
                            push(c == 1 ? ia < ib : c == 2 ? ia <= ib : c == 3 ? ia == ib :
                                 c == 4 ? ia != ib : c == 5 ? ia >= ib : ia > ib);
                            break;
                        }
                        Value fast_res;
                        if (fast_i32_arith(opcode, ia, ib, fast_res)) {
                            push(fast_res);
                            break;
                        }
                    }
                    const double a = value_number(left), b = value_number(right);
                    switch (opcode) {
                    case Opcode::add:
                        push(a + b);
                        break;
                    case Opcode::sub:
                        push(a - b);
                        break;
                    case Opcode::mul:
                        push(a * b);
                        break;
                    case Opcode::div:
                        push(b == 0 ? 0.0 : a / b);
                        break;
                    case Opcode::rem:
                        if (b == 0)
                            throw Error(ErrorKind::vm, "integer division by zero");
                        push(std::trunc(a / b));
                        break;
                    case Opcode::mod:
                        if (b == 0)
                            throw Error(ErrorKind::vm, "modulo by zero");
                        push(std::fmod(a, b));
                        break;
                    case Opcode::cmp:
                        push(compare_numbers(a, b, ins.comparison(), comparison_epsilon));
                        break;
                    case Opcode::bit_and:
                        push(static_cast<std::int32_t>(number(left) & number(right)));
                        break;
                    case Opcode::bit_or:
                        push(static_cast<std::int32_t>(number(left) | number(right)));
                        break;
                    case Opcode::bit_xor:
                        push(static_cast<std::int32_t>(number(left) ^ number(right)));
                        break;
                    case Opcode::shl:
                        push(regml::bit_cast<std::int32_t>(static_cast<std::uint32_t>(number(left))
                                                           << (static_cast<unsigned>(number(right)) & 31)));
                        break;
                    case Opcode::shr:
                        push(static_cast<std::int32_t>(number(left) >>
                                                       (static_cast<unsigned>(number(right)) & 31)));
                        break;
                    default:
                        break;
                    }
                    break;
                }
                case Opcode::neg:
                    push(-value_number(pop()));
                    break;
                case Opcode::bit_not:
                    if (ins.type1 == DataType::boolean)
                        push(!(value_number(pop()) > 0.5));
                    else
                        push(static_cast<std::int32_t>(~number(pop())));
                    break;
                case Opcode::call: {
                    const auto count = static_cast<std::size_t>(ins.word & 0xffff);
                    auto &args = scratch.arguments;
                    args.clear();
                    if (count > stack.size())
                        throw Error(ErrorKind::vm, "call argument stack underflow", program.origin + pc);
                    args.reserve(count);
                    for (std::size_t i = 0; i < count; ++i)
                        args.push_back(pop());
                    Value result;
                    std::int32_t resolved_builtin_idx = -1;
                    if (ins.symbol_id != Instruction::no_symbol &&
                        static_cast<std::size_t>(ins.symbol_id) < function_targets_.size()) {
                        const auto &target = function_targets_[ins.symbol_id];
                        if (target.script_code >= 0) {
                            result = execute(target.script_code, self, args, other, struct_self);
                            args.clear();
                            push(std::move(result));
                            break;
                        }
                        if (target.builtin) {
                            const auto &name =
                                linked.functions[static_cast<std::size_t>(ins.symbol_id)].name;
                            result = (this->*target.builtin)(name, args, self, other, struct_self);
                            args.clear();
                            push(std::move(result));
                            break;
                        }
                        resolved_builtin_idx = target.builtin_index;
                    }
                    const auto &name = linked.functions.at(static_cast<std::size_t>(ins.symbol_id)).name;
                    result = call(name, args, self, other, struct_self, resolved_builtin_idx);
                    args.clear();
                    push(std::move(result));
                    break;
                }
                case Opcode::call_v: {
                    const auto count = static_cast<std::size_t>(ins.word & 0xff);
                    if (stack.size() < count + 2)
                        throw Error(ErrorKind::vm, "CALLV argument stack underflow", program.origin + pc);
                    const auto function = pop();
                    const auto receiver = pop();
                    auto &args = scratch.arguments;
                    args.clear();
                    args.reserve(count);
                    for (std::size_t i = 0; i < count; ++i)
                        args.push_back(pop());
                    Value result;
                    if (const auto callable = value_get_if<CallablePtr>(&function)) {
                        if (!*callable || !(*callable)->invoke)
                            throw Error(ErrorKind::vm, "CALLV received an empty callable",
                                        program.origin + pc);
                        if (!(*callable)->bound && (*callable)->symbol_id != Instruction::no_symbol) {
                            if (const auto object = value_get_if<StructPtr>(&receiver))
                                result =
                                    invoke_function((*callable)->symbol_id, args, {}, other, *object);
                            else
                                result = invoke_function((*callable)->symbol_id, args,
                                                         instance_for_value(receiver, self, other), other);
                        } else {
                            const auto caller = instance_for_value(receiver, self, other);
                            result =
                                (*callable)->invoke(args, caller ? std::optional<int>{caller->id} : std::nullopt);
                        }
                    } else if (const auto reference = value_get_if<FunctionReference>(&function)) {
                        if (const auto object = value_get_if<StructPtr>(&receiver))
                            result = invoke_function(reference->symbol_id, args, {}, other, *object);
                        else
                            result = invoke_function(reference->symbol_id, args,
                                                     instance_for_value(receiver, self, other), other);
                    } else {
                        throw Error(ErrorKind::unsupported, "CALLV requires a function value",
                                    program.origin + pc);
                    }
                    args.clear();
                    push(std::move(result));
                    break;
                }
                case Opcode::ret:
                    return pop();
                case Opcode::exit:
                    return std::int32_t{0};
                case Opcode::branch:
                    if (exec_meta && exec_meta->code == code) {
                        const auto t = exec_meta->branch_targets[instruction_index];
                        if (t != std::numeric_limits<std::uint32_t>::max()) {
                            pc = ins.branch_target_value();
                            instruction_index = t;
                            continue;
                        }
                    }
                    next = ins.branch_target_value();
                    break;
                case Opcode::branch_true:
                case Opcode::branch_false: {
                    const bool condition = value_truthy(pop());
                    if (condition == (opcode == Opcode::branch_true)) {
                        if (exec_meta && exec_meta->code == code) {
                            const auto t = exec_meta->branch_targets[instruction_index];
                            if (t != std::numeric_limits<std::uint32_t>::max()) {
                                pc = ins.branch_target_value();
                                instruction_index = t;
                                continue;
                            }
                        }
                        next = ins.branch_target_value();
                    }
                    break;
                }
                case Opcode::push_env: {
                    const int scope = scope_number(pop());
                    int target = scope;
                    StructPtr struct_target;
                    bool target_is_struct = false;
                    if (scope == -9) {
                        Value target_value = pop();
                        if (const auto value = value_get_if<StructPtr>(&target_value)) {
                            struct_target = *value;
                            target_is_struct = true;
                        } else if (value_holds<std::monostate>(target_value)) {
                            // `with (undefined)` has no instances to visit. Several games use
                            // undefined as the empty value for an optional instance handle.
                            target = -4;
                        } else {
                            // `with` accepts a numeric instance ID, but arbitrary numeric
                            // sentinels are valid expressions too. An ID outside the VM's
                            // 32-bit instance/object range cannot match anything, so treat it
                            // like noone instead of aborting the enclosing event.
                            const double target_number = value_number(target_value);
                            target = std::isfinite(target_number) && target_number >= INT32_MIN &&
                                             target_number <= INT32_MAX
                                         ? static_cast<int>(target_number)
                                         : -4;
                        }
                    }
                    if (environment_count == environments.size())
                        environments.emplace_back();
                    auto &environment = environments[environment_count];
                    environment.saved = self;
                    environment.saved_other = other;
                    environment.saved_struct = struct_self;
                    environment.index = 0;
                    environment.struct_scope = false;
                    environment.choices.clear();
                    if (target_is_struct) {
                        if (struct_target) {
                            if (code == 8376 && std::getenv("REGML_TRACE_PARTICLE_SCOPE")) {
                                static std::size_t particle_scope_traces = 0;
                                if (particle_scope_traces++ < 32) {
                                    std::cerr << "particle struct scope pc=" << std::hex
                                              << (program.origin + pc) << std::dec;
                                    constexpr std::string_view fields[] = {"timer",
                                                                           "x",
                                                                           "y",
                                                                           "hspeed",
                                                                           "vspeed",
                                                                           "gravity",
                                                                           "friction",
                                                                           "image_index",
                                                                           "image_speed",
                                                                           "image_alpha",
                                                                           "fadeout_speed",
                                                                           "sprite_index",
                                                                           "animation_mode",
                                                                           "lifetime",
                                                                           "particle_step_func"};
                                    for (const auto field : fields) {
                                        const auto value = struct_target->variables.find(field);
                                        std::cerr << " " << field << '='
                                                  << (value == struct_target->variables.end()
                                                          ? "<missing>"
                                                          : value_text(value->second));
                                    }
                                    std::cerr << '\n';
                                }
                            }
                            environment.struct_scope = true;
                            ++environment_count;
                            other = self;
                            self.reset();
                            struct_self = std::move(struct_target);
                        } else {
                            environment.saved.reset();
                            environment.saved_other.reset();
                            environment.saved_struct = {};
                            next = ins.branch_target_value();
#if REGML_DSI
                            if (streamed) {
                                if (next < program.byte_length) {
                                    const auto &end = fetch_streamed(next);
                                    if (end.opcode() == Opcode::pop_env)
                                        next += end.size;
                                }
                            } else
#endif
                            if (const auto found = instruction_at(next)) {
                                const auto &end = program.instructions.at(*found);
                                if (end.opcode() == Opcode::pop_env)
                                    next += end.size;
                            }
                        }
                        break;
                    }
                    if (target == -1) {
                        if (self)
                            environment.choices.push_back(self);
                    } else if (target == -2) {
                        if (other && other->alive)
                            environment.choices.push_back(other);
                    } else {
                        visit_target_candidates(target, [&](const InstancePtr &instance) {
                            if (instance->alive && !instance->deactivated)
                                environment.choices.push_back(instance);
                            return false;
                        });
                    }
                    if (environment.choices.empty()) {
                        environment.saved.reset();
                        environment.saved_other.reset();
                        environment.saved_struct = {};
                        next = ins.branch_target_value();
#if REGML_DSI
                        if (streamed) {
                            if (next < program.byte_length) {
                                const auto &end = fetch_streamed(next);
                                if (end.opcode() == Opcode::pop_env)
                                    next += end.size;
                            }
                        } else
#endif
                        if (const auto found = instruction_at(next)) {
                            const auto &end = program.instructions.at(*found);
                            if (end.opcode() == Opcode::pop_env)
                                next += end.size;
                        }
                    } else {
                        ++environment_count;
                        other = self;
                        self = environment.choices[0];
                        struct_self = {};
                    }
                    break;
                }
                case Opcode::pop_env: {
                    if (environment_count == 0)
                        throw Error(ErrorKind::vm, "environment underflow");
                    auto &e = environments[environment_count - 1];
                    if (e.struct_scope) {
                        self = e.saved;
                        other = e.saved_other;
                        struct_self = e.saved_struct;
                        --environment_count;
                        e.saved.reset();
                        e.saved_other.reset();
                        e.saved_struct = {};
                        e.struct_scope = false;
                        break;
                    }
                    if (!ins.environment_exit() && ++e.index < e.choices.size()) {
                        self = e.choices[e.index];
                        struct_self = {};
                        next = ins.branch_target_value();
                    } else {
                        self = e.saved;
                        other = e.saved_other;
                        struct_self = e.saved_struct;
                        --environment_count;
                        e.choices.clear();
                        if (e.choices.capacity() > 64)
                            std::vector<InstancePtr>{}.swap(e.choices);
                        e.saved.reset();
                        e.saved_other.reset();
                        e.saved_struct = {};
                    }
                    break;
                }
                case Opcode::extended: {
                    const auto sub = regml::bit_cast<std::int16_t>(static_cast<std::uint16_t>(ins.word));
                    if (sub == -11) {
                        if (ins.immediate_kind != Instruction::ImmediateKind::int32)
                            throw Error(ErrorKind::malformed, "pushref has no 32-bit reference");
                        if (ins.symbol_id != Instruction::no_symbol)
                            push(FunctionReference{ins.symbol_id});
                        else
                            push(ins.immediate_i32());
                    } else if (sub == -1) {
                        if (stack.empty() || number(stack.back()) < 0 || number(stack.back()) >= 32000)
                            throw Error(ErrorKind::vm, "legacy two-dimensional array index out of range");
                    } else if (sub == -2 || sub == -4) {
                        const auto index = number(pop());
                        const auto array_value = pop();
                        const auto array = value_get_if<ArrayPtr>(&array_value);
                        if (index < 0 || index >= 32000 * 32000)
                            throw Error(ErrorKind::vm, "invalid multi-dimensional array access");
                        if (!array || !*array) {
                            if (sub == -2) {
                                push(std::monostate{});
                                break;
                            }
                            throw Error(ErrorKind::vm, "invalid multi-dimensional array access");
                        }
                        auto *found = (*array)->elements.find(index);
                        if (sub == -2) {
                            push(found ? *found : Value{std::monostate{}});
                        } else {
                            if (!found || !value_holds<ArrayPtr>(*found) ||
                                !value_get<ArrayPtr>(*found)) {
                                (*array)->elements[index] = ArrayPtr(new ArrayValue);
                                auto &length = (*array)->row_lengths[index / 32000];
                                length = std::max<std::int32_t>(length,
                                                                static_cast<std::int32_t>(index % 32000 + 1));
                                if (index < 32000) (*array)->row0_length = length;
                            }
                            push((*array)->elements.at(index));
                        }
                    } else if (sub == -3) {
                        const auto index = number(pop());
                        const auto array_value = pop();
                        const auto value = pop();
                        const auto array = value_get_if<ArrayPtr>(&array_value);
                        if (!array || !*array || index < 0 || index >= 32000 * 32000)
                            throw Error(ErrorKind::vm, "invalid multi-dimensional array assignment");
                        (*array)->elements[index] = value;
                        auto &length = (*array)->row_lengths[index / 32000];
                        length = std::max<std::int32_t>(length, static_cast<std::int32_t>(index % 32000 + 1));
                        if (index < 32000) (*array)->row0_length = length;
                    } else if (sub == -5) {
                        (void)pop();
                    } else if (sub == -6) {
                        push(static_initialized.contains(code));
                    } else if (sub == -7) {
                        static_initialized.insert(code);
                    } else if (sub == -8 || sub == -9) {
                        // The VM owns array values through reference-counted ArrayPtr values, so
                        // savearef/restorearef's temporary GC roots need no extra bookkeeping.
                    } else if (sub == -10) {
                        const Value value = pop();
                        push(value);
                        push(value_holds<std::monostate>(value));
                    } else
                        throw Error(ErrorKind::unsupported,
                                    "native extended opcode pending: " + std::to_string(sub));
                    break;
                }
                default:
                    throw Error(ErrorKind::unsupported,
                                "native opcode pending: " + std::string(opcode_name(opcode)));
                }
                if (!streamed) {
                    if (next != pc + ins.size && next != program.byte_length) {
                        const auto target = instruction_at(next);
                        if (!target)
                            throw Error(ErrorKind::vm, "program counter is not an instruction boundary",
                                        program.origin + next);
                        instruction_index = *target;
                    } else {
                        ++instruction_index;
                    }
                }
                pc = next;
            }
            current_code = code;
            current_vm_address = program.origin + last_instruction_pc;
        } catch (const Error &e) {
            if (!e.offset() ||
                (*e.offset() >= program.origin && *e.offset() < program.origin + program.byte_length))
                current_code = code;
            current_vm_address = e.offset().value_or(program.origin + pc);
            std::string error_text = e.what();
            if ((error_text.find("numeric argument requires a scalar number") != std::string::npos ||
                 error_text.find("integer value out of range") != std::string::npos)) {
                const auto absolute_offset = e.offset().value_or(program.origin + last_instruction_pc);
                auto instruction_pc = last_instruction_pc;
                if (absolute_offset >= program.origin &&
                    absolute_offset < program.origin + program.byte_length)
                    instruction_pc = absolute_offset - program.origin;
                error_text += " [instruction pc=" + std::to_string(instruction_pc);
                if (const auto instruction_index = program.instruction_at(instruction_pc))
                    error_text += " opcode=" +
                                  std::string(opcode_name(program.instructions[*instruction_index].opcode()));
                error_text += "]";
            }
#if REGML_WIIU
            wiiu_load_trace(std::string("vm-error code=") +
                            std::string(package.code_name(static_cast<std::size_t>(code))) +
                            " pc=" + std::to_string(last_instruction_pc) + " error=" + e.what());
#endif
            throw Error(e.kind(),
                        std::move(error_text) + " in " +
                            std::string(package.code_name(static_cast<std::size_t>(code))),
                        e.offset().value_or(program.origin + pc));
        } catch (const std::bad_alloc &) {
            current_code = code;
            current_vm_address = program.origin + pc;
#if REGML_DSI
            evict_program_exec_meta();
            shrink_vm_scratch(depth);
            assets.evict_cpu_caches();
            linked.release_programs(std::span<const std::size_t>(active_program_stack.data(), depth));
#endif
#if REGML_WIIU
            wiiu_load_trace(std::string("vm-bad-alloc code=") +
                            std::string(package.code_name(static_cast<std::size_t>(code))) +
                            " pc=" + std::to_string(last_instruction_pc));
#endif
            throw Error(ErrorKind::io,
                        "out of memory in " + std::string(package.code_name(static_cast<std::size_t>(code))),
                        program.origin + pc);
        } catch (const std::out_of_range &e) {
            current_code = code;
            current_vm_address = program.origin + pc;
#if REGML_WIIU
            wiiu_load_trace(std::string("vm-host-lookup-error code=") +
                            std::string(package.code_name(static_cast<std::size_t>(code))) +
                            " pc=" + std::to_string(last_instruction_pc) + " error=" + e.what());
#endif
            throw Error(ErrorKind::vm,
                        std::string("host lookup failed: ") + e.what() + " in " +
                            std::string(package.code_name(static_cast<std::size_t>(code))),
                        program.origin + pc);
        }
        return std::monostate{};
    }
    [[gnu::section(".twl.text"), gnu::noinline, gnu::optimize("Os")]]
    bool prepare_save_directory() const {
#if REGML_DSI
        if (dsi_raw_save_active())
            return true;
        struct stat st{};
        const auto s = save_dir.string();
        if (::stat(s.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
            return true;
        const auto parent = save_dir.parent_path().string();
        if (!parent.empty())
            ::mkdir(parent.c_str(), 0777);
        ::mkdir(s.c_str(), 0777);
        return ::stat(s.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#else
        std::error_code error;
        if (std::filesystem::is_directory(save_dir, error))
            return true;
        error.clear();
        std::filesystem::create_directories(save_dir, error);
        if (error)
            return false;
        return std::filesystem::is_directory(save_dir, error) && !error;
#endif
    }
    InstancePtr instance_for_value(const Value &value, InstancePtr self, InstancePtr other) {
        // A struct can be the receiver of a method call, but it is never an
        // instance id. Callers that need struct context handle it separately.
        if (value_holds<StructPtr>(value))
            return {};
        const auto id = static_cast<int>(value_number(value));
        if (id == -1)
            return self;
        if (id == -2)
            return other;
        return find_alive_instance_by_id(id);
    }
    Value invoke_function(std::uint32_t symbol_id,
                          std::span<const Value> args,
                          InstancePtr self,
                          InstancePtr other,
                          StructPtr struct_self = {}) {
        if (symbol_id >= linked.functions.size())
            throw Error(ErrorKind::vm, "function reference is out of range");
        const auto &name = linked.functions[symbol_id].name;
#if REGML_WIIU
        wiiu_load_trace(std::string("invoke-function id=") + std::to_string(symbol_id) + " name=" + std::string(name));
#endif
        if (const auto found = code_ids.find(name); found != code_ids.end())
            return execute(found->second, self, args, other, std::move(struct_self));
        return call(name, args, self, other, std::move(struct_self));
    }
    void emit_particles(int system_id, int emitter_id, int type_id, int requested) {
        auto &system = particle_systems.at(system_id);
        const auto &emitter = particle_emitters.at(emitter_id);
        const auto &type = particle_types.at(type_id);
        if (emitter.system != system_id)
            throw Error(ErrorKind::vm, "particle emitter belongs to a different system");
        int count = requested;
        if (emitter.relative) {
            const double area = std::fabs((emitter.x_max - emitter.x_min) * (emitter.y_max - emitter.y_min));
            count = static_cast<int>(
                std::clamp(std::ceil(area * std::max(0, requested) / 100.0 / 256.0), 0.0, 10'000.0));
        } else if (count < 0) {
            std::uniform_int_distribution<int> chance(1, std::min(100'000, -count));
            count = chance(random) == 1 ? 1 : 0;
        }
        if (count <= 0)
            return;
        count = std::min(count, 10'000);
        if (system.particles.size() + static_cast<std::size_t>(count) > 50'000)
            throw Error(ErrorKind::vm, "particle system exceeds 50000 active particles");
        std::uniform_real_distribution<double> unit_random(0.0, 1.0);
        auto random_between = [&](double minimum, double maximum) {
            if (minimum > maximum)
                std::swap(minimum, maximum);
            return std::uniform_real_distribution<double>(minimum, maximum)(random);
        };
        auto shaped_unit = [&](int distribution) {
            const double u = unit_random(random);
            if (distribution == 1)
                return (u + unit_random(random)) * 0.5;
            if (distribution == 2)
                return 1.0 - (u + unit_random(random)) * 0.5;
            return u;
        };
        for (int i = 0; i < count; ++i) {
            double x = emitter.x_min + (emitter.x_max - emitter.x_min) * shaped_unit(emitter.distribution);
            double y = emitter.y_min + (emitter.y_max - emitter.y_min) * shaped_unit(emitter.distribution);
            if (emitter.shape == 1 || emitter.shape == 2) {
                const double angle = unit_random(random) * 2 * 3.141592653589793;
                const double u = unit_random(random);
                const double v = unit_random(random);
                double radius = emitter.distribution == 1   ? (u + v) * 0.5
                                : emitter.distribution == 2 ? 1.0 - (u + v) * 0.5
                                                            : std::sqrt(u);
                if (emitter.shape == 2)
                    radius = shaped_unit(emitter.distribution);
                const double rx = (emitter.x_max - emitter.x_min) * 0.5;
                const double ry = (emitter.y_max - emitter.y_min) * 0.5;
                x = (emitter.x_min + emitter.x_max) * 0.5 + rx * radius * std::cos(angle);
                y = (emitter.y_min + emitter.y_max) * 0.5 + ry * radius * std::sin(angle);
            } else if (emitter.shape == 3) {
                const double t = shaped_unit(emitter.distribution);
                x = emitter.x_min + (emitter.x_max - emitter.x_min) * t;
                y = emitter.y_min + (emitter.y_max - emitter.y_min) * t;
            }
            ParticleState particle;
            particle.type = type_id;
            particle.life =
                std::max(1, static_cast<int>(std::round(random_between(type.life_min, type.life_max))));
            particle.x = x;
            particle.y = y;
            particle.direction = random_between(type.direction_min, type.direction_max);
            particle.speed = random_between(type.speed_min, type.speed_max);
            particle.size = random_between(type.size_min, type.size_max);
            if (type.random_start && type.sprite >= 0 && assets.sprite_exists(type.sprite)) {
                const auto frame_count = assets.sprite(type.sprite).frames.size();
                if (frame_count)
                    particle.image_index = random_between(0, static_cast<double>(frame_count));
            }
            system.particles.push_back(particle);
        }
    }
    static unsigned lerp_color(unsigned first, unsigned second, double t) {
        const double clamped = std::clamp(t, 0.0, 1.0);
        unsigned result = 0;
        for (unsigned shift : {0U, 8U, 16U}) {
            const double a = static_cast<double>((first >> shift) & 255U);
            const double b = static_cast<double>((second >> shift) & 255U);
            result |= static_cast<unsigned>(std::lround(a + (b - a) * clamped)) << shift;
        }
        return result;
    }
    void submit_primitive_vertices(Canvas &target_canvas,
                                   std::span<const VertexPoint> vertices,
                                   std::size_t begin,
                                   std::size_t count,
                                   int primitive,
                                   std::optional<std::pair<int, int>> texture) {
        auto triangle = [&](const VertexPoint &a, const VertexPoint &b, const VertexPoint &c) {
            const auto point_a = assets.transform_point(a.x, a.y);
            const auto point_b = assets.transform_point(b.x, b.y);
            const auto point_c = assets.transform_point(c.x, c.y);
            if (target_canvas.gpu_target()) {
                const auto channel = [&](unsigned shift) {
                    return (((a.color >> shift) & 255U) + ((b.color >> shift) & 255U) +
                            ((c.color >> shift) & 255U)) /
                           3U;
                };
                const unsigned tint = channel(0) | (channel(8) << 8) | (channel(16) << 16);
                target_canvas.color(tint);
                target_canvas.alpha((a.alpha + b.alpha + c.alpha) / 3.0);
                target_canvas.triangle(point_a[0], point_a[1], point_b[0], point_b[1], point_c[0],
                                       point_c[1], false);
                target_canvas.color(draw_color);
                target_canvas.alpha(draw_alpha);
                return;
            }
            const double scale = target_canvas.render_scale();
            const double ax = point_a[0] * scale, ay = point_a[1] * scale;
            const double bx = point_b[0] * scale, by = point_b[1] * scale;
            const double cx = point_c[0] * scale, cy = point_c[1] * scale;
            const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
            if (std::fabs(area) < 1e-12)
                return;
            const int left =
                static_cast<int>(std::clamp(std::floor(std::min({ax, bx, cx})), 0.0,
                                            static_cast<double>(target_canvas.width())));
            const int right =
                static_cast<int>(std::clamp(std::ceil(std::max({ax, bx, cx})), 0.0,
                                            static_cast<double>(target_canvas.width())));
            const int top =
                static_cast<int>(std::clamp(std::floor(std::min({ay, by, cy})), 0.0,
                                            static_cast<double>(target_canvas.height())));
            const int bottom =
                static_cast<int>(std::clamp(std::ceil(std::max({ay, by, cy})), 0.0,
                                            static_cast<double>(target_canvas.height())));
            std::array<double, 8> uvs{};
            if (texture)
                uvs = assets.sprite_uvs(texture->first, texture->second);
            for (int py = top; py < bottom; ++py)
                for (int px = left; px < right; ++px) {
                    const double x = px + 0.5, y = py + 0.5;
                    const double wa = ((bx - x) * (cy - y) - (by - y) * (cx - x)) / area;
                    const double wb = ((cx - x) * (ay - y) - (cy - y) * (ax - x)) / area;
                    const double wc = 1.0 - wa - wb;
                    if (wa < 0 || wb < 0 || wc < 0)
                        continue;
                    const auto channel = [&](unsigned shift) {
                        return static_cast<unsigned>(
                            std::clamp(std::lround(wa * ((a.color >> shift) & 255U) +
                                                   wb * ((b.color >> shift) & 255U) +
                                                   wc * ((c.color >> shift) & 255U)),
                                       0L, 255L));
                    };
                    const unsigned tint = channel(0) | (channel(8) << 8) | (channel(16) << 16);
                    const double alpha =
                        std::clamp(wa * a.alpha + wb * b.alpha + wc * c.alpha, 0.0, 1.0);
                    std::uint32_t sample = 0xffffffffU;
                    if (texture) {
                        const double u = wa * a.u + wb * b.u + wc * c.u;
                        const double v = wa * a.v + wb * b.v + wc * c.v;
                        const double tw = uvs[2] - uvs[0], th = uvs[3] - uvs[1];
                        const double local_u =
                            tw != 0 ? (uvs[4] + (u - uvs[0]) / tw *
                                                    (assets.sprite(texture->first).width * uvs[6])) /
                                          assets.sprite(texture->first).width
                                    : 0;
                        const double local_v =
                            th != 0 ? (uvs[5] + (v - uvs[1]) / th *
                                                    (assets.sprite(texture->first).height * uvs[7])) /
                                          assets.sprite(texture->first).height
                                    : 0;
                        sample = assets.sample_sprite(texture->first, texture->second, local_u,
                                                      local_v, false);
                    }
                    target_canvas.rgba_pixel(px, py, sample, tint, alpha);
                }
        };
        if (primitive == 1) {
            for (std::size_t index = begin; index < begin + count; ++index) {
                target_canvas.color(vertices[index].color);
                target_canvas.alpha(vertices[index].alpha);
                assets.rectangle(target_canvas, vertices[index].x, vertices[index].y,
                                 vertices[index].x + 1, vertices[index].y + 1, false);
            }
            target_canvas.color(draw_color);
            target_canvas.alpha(draw_alpha);
        } else if (primitive == 2 || primitive == 3) {
            const std::size_t stride = primitive == 2 ? 2 : 1;
            for (std::size_t index = begin; index + 1 < begin + count; index += stride) {
                target_canvas.color(vertices[index].color);
                target_canvas.alpha(vertices[index].alpha);
                assets.draw_line(target_canvas, vertices[index].x, vertices[index].y,
                                 vertices[index + 1].x, vertices[index + 1].y);
            }
            target_canvas.color(draw_color);
            target_canvas.alpha(draw_alpha);
        } else if (primitive == 4) {
            for (std::size_t index = begin; index + 2 < begin + count; index += 3)
                triangle(vertices[index], vertices[index + 1], vertices[index + 2]);
        } else if (primitive == 5) {
            for (std::size_t index = begin; index + 2 < begin + count; ++index)
                triangle(vertices[index], vertices[index + 1], vertices[index + 2]);
        } else if (primitive == 6 && count > 2) {
            for (std::size_t index = begin + 1; index + 1 < begin + count; ++index)
                triangle(vertices[begin], vertices[index], vertices[index + 1]);
        }
    }
    static double builtin_arg_number(std::span<const Value> args, std::size_t i) {
        if (i >= args.size())
            throw Error(ErrorKind::vm, "missing built-in argument");
        const auto &arg = args[i];
        if (const auto iv = value_get_if<std::int32_t>(&arg))
            return static_cast<double>(*iv);
        if (const auto dv = value_get_if<double>(&arg))
            return *dv;
        if (const auto bv = value_get_if<bool>(&arg))
            return *bv ? 1.0 : 0.0;
        return value_number(arg);
    }
    template <class Fn>
    static decltype(auto) builtin_with_text(std::span<const Value> args, std::size_t i, Fn &&fn) {
        if (i >= args.size())
            throw Error(ErrorKind::vm, "missing built-in argument");
        if (value_is_string(args[i]))
            return fn(value_string_view(args[i]));
        std::string storage = value_text(args[i]);
        return fn(std::string_view(storage));
    }
    Canvas &fast_builtin_canvas() {
        if (surface_target == 0)
            return this->canvas;
        while (surface_target != 0) {
            const auto found = surfaces.find(surface_target);
            if (found != surfaces.end())
                return found->second;
            surface_target = surface_target_stack.empty() ? 0 : surface_target_stack.back();
            if (!surface_target_stack.empty())
                surface_target_stack.pop_back();
        }
        return this->canvas;
    }
    static unsigned builtin_avg_colors(std::span<const Value> args, std::size_t first, std::size_t count) {
        std::array<unsigned, 3> channels{};
        for (std::size_t i = 0; i < count; ++i) {
            const unsigned color = static_cast<unsigned>(builtin_arg_number(args, first + i));
            channels[0] += (color >> 16) & 255;
            channels[1] += (color >> 8) & 255;
            channels[2] += color & 255;
        }
        return ((channels[0] / count) << 16) | ((channels[1] / count) << 8) | (channels[2] / count);
    }
    Value builtin_draw_text(std::string_view, std::span<const Value> args, const InstancePtr &, const InstancePtr &,
                            const StructPtr &) {
        builtin_with_text(args, 2, [&](std::string_view sv) {
            assets.draw_text(fast_builtin_canvas(), draw_font, builtin_arg_number(args, 0),
                             builtin_arg_number(args, 1), sv, draw_color, draw_alpha, halign, valign);
        });
        return std::monostate{};
    }
    Value builtin_draw_text_color(std::string_view, std::span<const Value> args, const InstancePtr &,
                                  const InstancePtr &, const StructPtr &) {
        const unsigned color = static_cast<unsigned>(
            (builtin_arg_number(args, 3) + builtin_arg_number(args, 4) + builtin_arg_number(args, 5) +
             builtin_arg_number(args, 6)) /
            4);
        builtin_with_text(args, 2, [&](std::string_view sv) {
            assets.draw_text(fast_builtin_canvas(), draw_font, builtin_arg_number(args, 0),
                             builtin_arg_number(args, 1), sv, color, builtin_arg_number(args, 7), halign, valign);
        });
        return std::monostate{};
    }
    Value builtin_draw_text_transformed(std::string_view, std::span<const Value> args, const InstancePtr &,
                                        const InstancePtr &, const StructPtr &) {
        builtin_with_text(args, 2, [&](std::string_view sv) {
            assets.draw_text(fast_builtin_canvas(), draw_font, builtin_arg_number(args, 0),
                             builtin_arg_number(args, 1), sv, draw_color, draw_alpha, halign, valign,
                             builtin_arg_number(args, 3), builtin_arg_number(args, 4), builtin_arg_number(args, 5));
        });
        return std::monostate{};
    }
    Value builtin_draw_text_transformed_color(std::string_view, std::span<const Value> args, const InstancePtr &,
                                              const InstancePtr &, const StructPtr &) {
        const unsigned color = builtin_avg_colors(args, 6, 4);
        builtin_with_text(args, 2, [&](std::string_view sv) {
            assets.draw_text(fast_builtin_canvas(), draw_font, builtin_arg_number(args, 0),
                             builtin_arg_number(args, 1), sv, color, builtin_arg_number(args, 10), halign, valign,
                             builtin_arg_number(args, 3), builtin_arg_number(args, 4), builtin_arg_number(args, 5));
        });
        return std::monostate{};
    }
    Value builtin_draw_sprite(std::string_view, std::span<const Value> args, const InstancePtr &self,
                              const InstancePtr &, const StructPtr &) {
        const auto f = builtin_arg_number(args, 1) < 0 ? value_number(self->v_image_index)
                                                       : builtin_arg_number(args, 1);
        assets.draw_sprite(fast_builtin_canvas(), static_cast<int>(builtin_arg_number(args, 0)), f,
                           builtin_arg_number(args, 2), builtin_arg_number(args, 3), 1, 1, 0, 0xffffff, draw_alpha);
        return std::monostate{};
    }
    Value builtin_draw_sprite_ext(std::string_view, std::span<const Value> args, const InstancePtr &self,
                                  const InstancePtr &, const StructPtr &) {
        assets.draw_sprite(fast_builtin_canvas(), static_cast<int>(builtin_arg_number(args, 0)),
                           builtin_arg_number(args, 1) < 0 ? value_number(self->v_image_index)
                                                           : builtin_arg_number(args, 1),
                           builtin_arg_number(args, 2), builtin_arg_number(args, 3), builtin_arg_number(args, 4),
                           builtin_arg_number(args, 5), builtin_arg_number(args, 6),
                           static_cast<unsigned>(builtin_arg_number(args, 7)), builtin_arg_number(args, 8));
        return std::monostate{};
    }
    Value builtin_draw_self(std::string_view, std::span<const Value>, const InstancePtr &self, const InstancePtr &,
                            const StructPtr &) {
        const int sprite = static_cast<int>(value_number(self->v_sprite_index));
        if (sprite >= 0)
            assets.draw_sprite(fast_builtin_canvas(), sprite, value_number(self->v_image_index),
                               value_number(self->v_x), value_number(self->v_y),
                               value_number(self->v_image_xscale),
                               value_number(self->v_image_yscale),
                               value_number(self->v_image_angle),
                               static_cast<unsigned>(value_number(self->v_image_blend)),
                               value_number(self->v_image_alpha));
        return std::monostate{};
    }
    Value builtin_draw_set_color(std::string_view, std::span<const Value> args, const InstancePtr &,
                                 const InstancePtr &, const StructPtr &) {
        const auto next_color = static_cast<unsigned>(builtin_arg_number(args, 0));
        if (draw_color != next_color) {
            draw_color = next_color;
            fast_builtin_canvas().color(draw_color);
        }
        return std::monostate{};
    }
    Value builtin_draw_set_alpha(std::string_view, std::span<const Value> args, const InstancePtr &,
                                 const InstancePtr &, const StructPtr &) {
        const double next_alpha = builtin_arg_number(args, 0);
        if (draw_alpha != next_alpha) {
            draw_alpha = next_alpha;
            fast_builtin_canvas().alpha(draw_alpha);
        }
        return std::monostate{};
    }
    Value builtin_draw_set_font(std::string_view, std::span<const Value> args, const InstancePtr &,
                                const InstancePtr &, const StructPtr &) {
        draw_font = static_cast<int>(builtin_arg_number(args, 0));
        return std::monostate{};
    }
    Value builtin_draw_rectangle(std::string_view, std::span<const Value> args, const InstancePtr &,
                                 const InstancePtr &, const StructPtr &) {
        assets.rectangle(fast_builtin_canvas(), builtin_arg_number(args, 0), builtin_arg_number(args, 1),
                         builtin_arg_number(args, 2), builtin_arg_number(args, 3), builtin_arg_number(args, 4) != 0);
        return std::monostate{};
    }
    Value builtin_draw_rectangle_color(std::string_view, std::span<const Value> args, const InstancePtr &,
                                       const InstancePtr &, const StructPtr &) {
        draw_color = builtin_avg_colors(args, 4, 4);
        fast_builtin_canvas().color(draw_color);
        assets.rectangle(fast_builtin_canvas(), builtin_arg_number(args, 0), builtin_arg_number(args, 1),
                         builtin_arg_number(args, 2), builtin_arg_number(args, 3), builtin_arg_number(args, 8) != 0);
        return std::monostate{};
    }
    Value builtin_string_char_at(std::string_view, std::span<const Value> args, const InstancePtr &,
                                 const InstancePtr &, const StructPtr &) {
        return builtin_with_text(args, 0, [&](std::string_view str) -> Value {
            const int raw_idx = (args.size() > 1 && args[1].is_int32())
                                    ? args[1].as_int32()
                                    : static_cast<int>(builtin_arg_number(args, 1));
            const int at = raw_idx > 1 ? raw_idx - 1 : 0;
            if (at < 0 || static_cast<std::size_t>(at) >= str.size())
                return PackageString{std::string_view{}};
            const unsigned char ch = static_cast<unsigned char>(str[static_cast<std::size_t>(at)]);
            if (ch < 128) {
                static constexpr std::array<char, 128> kAscii = [] {
                    std::array<char, 128> table{};
                    for (std::size_t i = 0; i < 128; ++i)
                        table[i] = static_cast<char>(i);
                    return table;
                }();
                return PackageString{std::string_view(&kAscii[ch], 1)};
            }
            return std::string(1, static_cast<char>(ch));
        });
    }
    Value builtin_string_copy(std::string_view, std::span<const Value> args, const InstancePtr &, const InstancePtr &,
                              const StructPtr &) {
        return builtin_with_text(args, 0, [&](std::string_view s) -> Value {
            const int start = std::max(0, static_cast<int>(builtin_arg_number(args, 1)) - 1);
            const int count = std::max(0, static_cast<int>(builtin_arg_number(args, 2)));
            if (static_cast<std::size_t>(start) >= s.size() || count == 0)
                return PackageString{std::string_view{}};
            const auto slice = s.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(count));
            if (value_holds<PackageString>(args[0]))
                return PackageString{slice};
            return std::string(slice);
        });
    }
    Value builtin_string_pos(std::string_view, std::span<const Value> args, const InstancePtr &, const InstancePtr &,
                             const StructPtr &) {
        return builtin_with_text(args, 0, [&](std::string_view needle) -> Value {
            if (needle.empty())
                return std::int32_t{0};
            return builtin_with_text(args, 1, [&](std::string_view haystack) -> Value {
                const auto found = haystack.find(needle);
                return static_cast<std::int32_t>(found == std::string_view::npos ? 0 : found + 1);
            });
        });
    }
    Value builtin_string_length(std::string_view, std::span<const Value> args, const InstancePtr &,
                                const InstancePtr &, const StructPtr &) {
        return builtin_with_text(args, 0, [](std::string_view str) -> Value {
            return static_cast<std::int32_t>(str.size());
        });
    }
    Value builtin_string_width(std::string_view, std::span<const Value> args, const InstancePtr &,
                               const InstancePtr &, const StructPtr &) {
        return builtin_with_text(args, 0, [&](std::string_view str) -> Value {
            return assets.text_width(draw_font, str);
        });
    }
    Value builtin_string_height(std::string_view, std::span<const Value>, const InstancePtr &, const InstancePtr &,
                                const StructPtr &) {
        return assets.text_height(draw_font);
    }
    Value builtin_ord(std::string_view, std::span<const Value> args, const InstancePtr &, const InstancePtr &,
                      const StructPtr &) {
        return builtin_with_text(args, 0, [](std::string_view str) -> Value {
            return static_cast<std::int32_t>(str.empty() ? 0 : static_cast<unsigned char>(str[0]));
        });
    }
    Value builtin_chr(std::string_view, std::span<const Value> args, const InstancePtr &, const InstancePtr &,
                      const StructPtr &) {
        const unsigned char ch = static_cast<unsigned char>(static_cast<int>(builtin_arg_number(args, 0)));
        if (ch < 128) {
            return Value::from_raw_bits(Value::kNanBoxPrefix | Value::kTagImm | Value::kImmPkgCharSubtag | ch);
        }
        return std::string(1, static_cast<char>(ch));
    }
    Value builtin_round(std::string_view, std::span<const Value> args, const InstancePtr &, const InstancePtr &,
                        const StructPtr &) {
        if (!args.empty()) {
            if (const auto iv = value_get_if<std::int32_t>(&args[0]))
                return *iv;
        }
        const double r = std::nearbyint(builtin_arg_number(args, 0));
        if (std::isfinite(r) && r >= -2147483648.0 && r <= 2147483647.0)
            return static_cast<std::int32_t>(r);
        return r;
    }
    Value builtin_floor(std::string_view, std::span<const Value> args, const InstancePtr &, const InstancePtr &,
                        const StructPtr &) {
        if (!args.empty()) {
            if (const auto iv = value_get_if<std::int32_t>(&args[0]))
                return *iv;
        }
        const double r = std::floor(builtin_arg_number(args, 0));
        if (std::isfinite(r) && r >= -2147483648.0 && r <= 2147483647.0)
            return static_cast<std::int32_t>(r);
        return r;
    }
    Value builtin_ceil(std::string_view, std::span<const Value> args, const InstancePtr &, const InstancePtr &,
                       const StructPtr &) {
        if (!args.empty()) {
            if (const auto iv = value_get_if<std::int32_t>(&args[0]))
                return *iv;
        }
        const double r = std::ceil(builtin_arg_number(args, 0));
        if (std::isfinite(r) && r >= -2147483648.0 && r <= 2147483647.0)
            return static_cast<std::int32_t>(r);
        return r;
    }
#if REGML_DSI
    [[gnu::noinline, gnu::optimize("Os")]] bool try_dispatch_direct_stack_builtin(
        BuiltinFn fn, const Value *base, std::size_t count,
        const InstancePtr &self, const InstancePtr &other, Value &out) {
        if (fn == &Impl::builtin_draw_text_transformed && count == 6) {
            if (!base[3].is_string()) [[unlikely]] return false;
            for (std::size_t i = 0; i < 6; ++i)
                if (i != 3 && !base[i].is_int32() && !base[i].is_double()) [[unlikely]] return false;
            const auto arg = [base](std::size_t i) noexcept { return value_number(base[5 - i]); };
            assets.draw_text(fast_builtin_canvas(), draw_font, arg(0), arg(1),
                             base[3].as_string_view(), draw_color, draw_alpha, halign, valign,
                             arg(3), arg(4), arg(5));
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_h_real && count == 1) {
            const Value &v = base[0];
            if (v.is_string()) {
                const std::string_view sv = v.as_string_view();
                if (sv.size() == 1 && sv[0] >= '0' && sv[0] <= '9') {
                    out = static_cast<std::int32_t>(sv[0] - '0');
                    return true;
                }
                if (sv.empty()) {
                    out = std::int32_t{0};
                    return true;
                }
                return false;
            }
            if (v.is_int32() || v.is_double()) {
                out = v;
                return true;
            }
            return false;
        }
        if (fn == &Impl::builtin_string_width && count == 1) {
            if (!base[0].is_string()) [[unlikely]] return false;
            out = narrow_real_to_value(assets.text_width(draw_font, base[0].as_string_view()));
            return true;
        }
        if (fn == &Impl::builtin_draw_set_font && count == 1) {
            if (!base[0].is_int32() && !base[0].is_double()) [[unlikely]] return false;
            draw_font = static_cast<int>(value_number(base[0]));
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_draw_set_alpha && count == 1) {
            if (!base[0].is_int32() && !base[0].is_double()) [[unlikely]] return false;
            const double next_alpha = value_number(base[0]);
            if (draw_alpha != next_alpha) {
                draw_alpha = next_alpha;
                fast_builtin_canvas().alpha(draw_alpha);
            }
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_draw_set_color && count == 1) {
            if (!base[0].is_int32() && !base[0].is_double()) [[unlikely]] return false;
            const auto next_color = static_cast<unsigned>(value_number(base[0]));
            if (draw_color != next_color) {
                draw_color = next_color;
                fast_builtin_canvas().color(draw_color);
            }
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_fast_random && count == 1) {
            if (!base[0].is_int32() && !base[0].is_double()) [[unlikely]] return false;
            const float u = static_cast<float>(next_fast_u32() >> 8) * (1.0f / 16777216.0f);
            out = static_cast<double>(u) * value_number(base[0]);
            return true;
        }
        if (fn == &Impl::builtin_draw_sprite_ext && count == 9) {
            for (std::size_t i = 0; i < 9; ++i)
                if (!base[i].is_int32() && !base[i].is_double()) [[unlikely]] return false;
            const auto arg = [base](std::size_t i) noexcept { return value_number(base[8 - i]); };
            const double subimg = arg(1);
            assets.draw_sprite(fast_builtin_canvas(), static_cast<int>(arg(0)),
                               subimg < 0 ? value_number(self->v_image_index) : subimg,
                               arg(2), arg(3), arg(4), arg(5), arg(6),
                               static_cast<unsigned>(arg(7)), arg(8));
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_draw_sprite && count == 4) {
            for (std::size_t i = 0; i < 4; ++i)
                if (!base[i].is_int32() && !base[i].is_double()) [[unlikely]] return false;
            const auto arg = [base](std::size_t i) noexcept { return value_number(base[3 - i]); };
            const double subimg = arg(1);
            assets.draw_sprite(fast_builtin_canvas(), static_cast<int>(arg(0)),
                               subimg < 0 ? value_number(self->v_image_index) : subimg,
                               arg(2), arg(3), 1, 1, 0, 0xffffff, draw_alpha);
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_floor && count == 1) {
            if (!base[0].is_double()) [[unlikely]] return false;
            const double r = std::floor(base[0].as_double());
            out = (std::isfinite(r) && r >= -2147483648.0 && r <= 2147483647.0)
                      ? Value{static_cast<std::int32_t>(r)}
                      : Value{r};
            return true;
        }
        if (fn == &Impl::builtin_round && count == 1) {
            if (!base[0].is_double()) [[unlikely]] return false;
            const double r = std::nearbyint(base[0].as_double());
            out = (std::isfinite(r) && r >= -2147483648.0 && r <= 2147483647.0)
                      ? Value{static_cast<std::int32_t>(r)}
                      : Value{r};
            return true;
        }
        if (fn == &Impl::builtin_fast_draw_sprite_part_ext && count == 12) {
            for (std::size_t i = 0; i < 12; ++i)
                if (!base[i].is_int32() && !base[i].is_double()) [[unlikely]] return false;
            const auto arg = [base](std::size_t i) noexcept { return value_number(base[11 - i]); };
            const double subimg = arg(1);
            assets.draw_sprite_part(fast_builtin_canvas(), static_cast<int>(arg(0)),
                                    subimg < 0 ? value_number(self->v_image_index) : subimg,
                                    arg(2), arg(3), arg(4), arg(5), arg(6), arg(7),
                                    arg(8), arg(9), static_cast<unsigned>(arg(10)), arg(11));
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_fast_draw_sprite_part && count == 8) {
            for (std::size_t i = 0; i < 8; ++i)
                if (!base[i].is_int32() && !base[i].is_double()) [[unlikely]] return false;
            const auto arg = [base](std::size_t i) noexcept { return value_number(base[7 - i]); };
            const double subimg = arg(1);
            assets.draw_sprite_part(fast_builtin_canvas(), static_cast<int>(arg(0)),
                                    subimg < 0 ? value_number(self->v_image_index) : subimg,
                                    arg(2), arg(3), arg(4), arg(5), arg(6), arg(7),
                                    1, 1, 0xffffff, draw_alpha);
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_draw_rectangle && count == 5) {
            for (std::size_t i = 0; i < 5; ++i)
                if (!base[i].is_int32() && !base[i].is_double()) [[unlikely]] return false;
            const auto arg = [base](std::size_t i) noexcept { return value_number(base[4 - i]); };
            assets.rectangle(fast_builtin_canvas(), arg(0), arg(1), arg(2), arg(3), arg(4) != 0.0);
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_fast_sin && count == 1) {
            if (!base[0].is_int32() && !base[0].is_double()) [[unlikely]] return false;
            float c = 0.0f, s = 0.0f;
            constexpr float kRadToDeg = 57.29577951308232f;
            dsi_gpu_sincos_deg(static_cast<float>(value_number(base[0])) * kRadToDeg, c, s);
            out = static_cast<double>(s);
            return true;
        }
        if (fn == &Impl::builtin_fast_cos && count == 1) {
            if (!base[0].is_int32() && !base[0].is_double()) [[unlikely]] return false;
            float c = 0.0f, s = 0.0f;
            constexpr float kRadToDeg = 57.29577951308232f;
            dsi_gpu_sincos_deg(static_cast<float>(value_number(base[0])) * kRadToDeg, c, s);
            out = static_cast<double>(c);
            return true;
        }
        if (fn == &Impl::builtin_fast_abs && count == 1) {
            if (!base[0].is_double()) [[unlikely]] return false;
            out = std::fabs(base[0].as_double());
            return true;
        }
        if (fn == &Impl::builtin_ossafe_fill_rectangle && count == 4) {
            for (std::size_t i = 0; i < 4; ++i)
                if (!base[i].is_int32() && !base[i].is_double()) [[unlikely]] return false;
            const auto arg = [base](std::size_t i) noexcept { return value_number(base[3 - i]); };
            assets.rectangle(fast_builtin_canvas(), arg(0), arg(1), arg(2), arg(3), false);
            out = std::monostate{};
            return true;
        }
        if (fn == &Impl::builtin_fast_collision_rectangle && count == 7) {
            for (std::size_t i = 0; i < 7; ++i)
                if (!base[i].is_int32() && !base[i].is_double()) [[unlikely]] return false;
            const auto arg = [base](std::size_t i) noexcept { return static_cast<float>(value_number(base[6 - i])); };
            const float x1 = arg(0), y1 = arg(1), x2 = arg(2), y2 = arg(3);
            const int object = static_cast<int>(arg(4));
            const bool exclude = arg(6) != 0.0f;
            const float min_x = x1 < x2 ? x1 : x2;
            const float max_x = x1 < x2 ? x2 : x1;
            const float min_y = y1 < y2 ? y1 : y2;
            const float max_y = y1 < y2 ? y2 : y1;
            if (object >= 0 && object < min_instance_id) {
                ensure_object_instance_index();
                if (static_cast<std::size_t>(object) < object_instance_indices.size()) {
                    for (const auto index : object_instance_indices[static_cast<std::size_t>(object)]) {
                        const auto &inst = instances[index];
                        if (!inst->alive || inst->deactivated || (exclude && inst == self))
                            continue;
                        const auto b = bounds(*inst);
                        if (!b.valid)
                            continue;
                        if (max_x >= static_cast<float>(b.left) && min_x < static_cast<float>(b.right) &&
                            max_y >= static_cast<float>(b.top) && min_y < static_cast<float>(b.bottom)) {
                            out = std::int32_t{inst->id};
                            return true;
                        }
                    }
                }
                out = std::int32_t{-4};
                return true;
            }
            out = collision_rectangle_fallback(min_x, max_x, min_y, max_y, object, exclude, self, other);
            return true;
        }
        return false;
    }
#endif
    Value builtin_ossafe_fill_rectangle(std::string_view, std::span<const Value> args, const InstancePtr &,
                                        const InstancePtr &, const StructPtr &) {
        assets.rectangle(fast_builtin_canvas(), builtin_arg_number(args, 0), builtin_arg_number(args, 1),
                         builtin_arg_number(args, 2), builtin_arg_number(args, 3), false);
        return std::monostate{};
    }
#if REGML_DSI
    Value builtin_fast_lengthdir_x(std::string_view, std::span<const Value> args, const InstancePtr &,
                                   const InstancePtr &, const StructPtr &) {
        float c = 0.0f, s = 0.0f;
        dsi_gpu_sincos_deg(static_cast<float>(builtin_arg_number(args, 1)), c, s);
        return static_cast<double>(static_cast<float>(builtin_arg_number(args, 0)) * c);
    }
    Value builtin_fast_lengthdir_y(std::string_view, std::span<const Value> args, const InstancePtr &,
                                   const InstancePtr &, const StructPtr &) {
        float c = 0.0f, s = 0.0f;
        dsi_gpu_sincos_deg(static_cast<float>(builtin_arg_number(args, 1)), c, s);
        return static_cast<double>(-static_cast<float>(builtin_arg_number(args, 0)) * s);
    }
    Value builtin_fast_dsin(std::string_view, std::span<const Value> args, const InstancePtr &,
                            const InstancePtr &, const StructPtr &) {
        float c = 0.0f, s = 0.0f;
        dsi_gpu_sincos_deg(static_cast<float>(builtin_arg_number(args, 0)), c, s);
        return static_cast<double>(s);
    }
    Value builtin_fast_dcos(std::string_view, std::span<const Value> args, const InstancePtr &,
                            const InstancePtr &, const StructPtr &) {
        float c = 0.0f, s = 0.0f;
        dsi_gpu_sincos_deg(static_cast<float>(builtin_arg_number(args, 0)), c, s);
        return static_cast<double>(c);
    }
    Value builtin_fast_sin(std::string_view, std::span<const Value> args, const InstancePtr &,
                           const InstancePtr &, const StructPtr &) {
        float c = 0.0f, s = 0.0f;
        constexpr float kRadToDeg = 57.29577951308232f;
        dsi_gpu_sincos_deg(static_cast<float>(builtin_arg_number(args, 0)) * kRadToDeg, c, s);
        return static_cast<double>(s);
    }
    Value builtin_fast_cos(std::string_view, std::span<const Value> args, const InstancePtr &,
                           const InstancePtr &, const StructPtr &) {
        float c = 0.0f, s = 0.0f;
        constexpr float kRadToDeg = 57.29577951308232f;
        dsi_gpu_sincos_deg(static_cast<float>(builtin_arg_number(args, 0)) * kRadToDeg, c, s);
        return static_cast<double>(c);
    }
    Value builtin_fast_abs(std::string_view, std::span<const Value> args, const InstancePtr &,
                           const InstancePtr &, const StructPtr &) {
        if (!args.empty()) {
            if (const auto iv = value_get_if<std::int32_t>(&args[0])) {
                const std::int32_t v = *iv;
                if (v != INT32_MIN)
                    return v < 0 ? -v : v;
            }
        }
        return std::fabs(builtin_arg_number(args, 0));
    }
    [[gnu::noinline, gnu::optimize("Os")]] std::int32_t collision_rectangle_fallback(
        float min_x, float max_x, float min_y, float max_y, int object, bool exclude,
        const InstancePtr &self, const InstancePtr &other) {
        std::int32_t hit = -4;
        visit_active_targets(object, self, other, [&](const InstancePtr &i) {
            if (exclude && i == self)
                return false;
            const auto b = bounds(*i);
            if (!b.valid)
                return false;
            if (max_x >= static_cast<float>(b.left) && min_x < static_cast<float>(b.right) &&
                max_y >= static_cast<float>(b.top) && min_y < static_cast<float>(b.bottom)) {
                hit = std::int32_t{i->id};
                return true;
            }
            return false;
        });
        return hit;
    }
    [[gnu::optimize("Os")]] Value builtin_fast_collision_rectangle(std::string_view, std::span<const Value> args,
                                           const InstancePtr &self, const InstancePtr &other,
                                           const StructPtr &) {
        const float x1 = static_cast<float>(builtin_arg_number(args, 0));
        const float y1 = static_cast<float>(builtin_arg_number(args, 1));
        const float x2 = static_cast<float>(builtin_arg_number(args, 2));
        const float y2 = static_cast<float>(builtin_arg_number(args, 3));
        const int object = static_cast<int>(builtin_arg_number(args, 4));
        const bool exclude = builtin_arg_number(args, 6) != 0.0;
        const float min_x = x1 < x2 ? x1 : x2;
        const float max_x = x1 < x2 ? x2 : x1;
        const float min_y = y1 < y2 ? y1 : y2;
        const float max_y = y1 < y2 ? y2 : y1;
        if (object >= 0 && object < min_instance_id) {
            ensure_object_instance_index();
            if (static_cast<std::size_t>(object) < object_instance_indices.size()) {
                for (const auto index : object_instance_indices[static_cast<std::size_t>(object)]) {
                    const auto &inst = instances[index];
                    if (!inst->alive || inst->deactivated || (exclude && inst == self))
                        continue;
                    const auto b = bounds(*inst);
                    if (!b.valid)
                        continue;
                    if (max_x >= static_cast<float>(b.left) && min_x < static_cast<float>(b.right) &&
                        max_y >= static_cast<float>(b.top) && min_y < static_cast<float>(b.bottom))
                        return std::int32_t{inst->id};
                }
            }
            return std::int32_t{-4};
        }
        return collision_rectangle_fallback(min_x, max_x, min_y, max_y, object, exclude, self, other);
    }
    Value builtin_fast_collision_line(std::string_view, std::span<const Value> args, const InstancePtr &self,
                                      const InstancePtr &other, const StructPtr &) {
        const float x0 = static_cast<float>(builtin_arg_number(args, 0));
        const float y0 = static_cast<float>(builtin_arg_number(args, 1));
        const float x1 = static_cast<float>(builtin_arg_number(args, 2));
        const float y1 = static_cast<float>(builtin_arg_number(args, 3));
        const float min_x = x0 < x1 ? x0 : x1;
        const float max_x = x0 < x1 ? x1 : x0;
        const float min_y = y0 < y1 ? y0 : y1;
        const float max_y = y0 < y1 ? y1 : y0;
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const bool exclude = builtin_arg_number(args, 6) != 0.0;
        std::int32_t hit = -4;
        visit_active_targets(static_cast<int>(builtin_arg_number(args, 4)), self, other,
                             [&](const InstancePtr &i) {
            if (exclude && i == self)
                return false;
            const auto b = bounds(*i);
            if (!b.valid)
                return false;
            const float bl = static_cast<float>(b.left);
            const float br = static_cast<float>(b.right);
            const float bt = static_cast<float>(b.top);
            const float bb = static_cast<float>(b.bottom);
            if (max_x < bl || min_x > br || max_y < bt || min_y > bb)
                return false;
            float lo = 0.0f, hi = 1.0f;
            if (dx == 0.0f) {
                if (x0 < bl || x0 >= br)
                    return false;
            } else {
                const float inv_dx = 1.0f / dx;
                float a = (bl - x0) * inv_dx;
                float z = (br - x0) * inv_dx;
                if (a > z) {
                    const float t = a;
                    a = z;
                    z = t;
                }
                if (a > lo) lo = a;
                if (z < hi) hi = z;
                if (lo > hi)
                    return false;
            }
            if (dy == 0.0f) {
                if (y0 < bt || y0 >= bb)
                    return false;
            } else {
                const float inv_dy = 1.0f / dy;
                float a = (bt - y0) * inv_dy;
                float z = (bb - y0) * inv_dy;
                if (a > z) {
                    const float t = a;
                    a = z;
                    z = t;
                }
                if (a > lo) lo = a;
                if (z < hi) hi = z;
                if (lo > hi)
                    return false;
            }
            hit = std::int32_t{i->id};
            return true;
        });
        return hit;
    }
    std::uint32_t fast_rng_state_ = 0x9E3779B9U;
    std::uint32_t next_fast_u32() noexcept {
        std::uint32_t s = fast_rng_state_;
        if (s == 0) s = 0x9E3779B9U;
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        fast_rng_state_ = s;
        return s;
    }
    Value builtin_fast_random(std::string_view, std::span<const Value> args, const InstancePtr &,
                              const InstancePtr &, const StructPtr &) {
        const float u = static_cast<float>(next_fast_u32() >> 8) * (1.0f / 16777216.0f);
        return static_cast<double>(u) * builtin_arg_number(args, 0);
    }
    Value builtin_fast_choose(std::string_view, std::span<const Value> args, const InstancePtr &,
                              const InstancePtr &, const StructPtr &) {
        if (args.empty())
            return std::monostate{};
        if (args.size() == 1)
            return args[0];
        const std::uint32_t idx = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(next_fast_u32()) * static_cast<std::uint64_t>(args.size())) >> 32);
        return args[idx];
    }
    Value builtin_fast_draw_sprite_part(std::string_view, std::span<const Value> args,
                                        const InstancePtr &self, const InstancePtr &, const StructPtr &) {
        const double subimg = builtin_arg_number(args, 1);
        assets.draw_sprite_part(fast_builtin_canvas(), static_cast<int>(builtin_arg_number(args, 0)),
                                subimg < 0 ? value_number(self->v_image_index) : subimg,
                                builtin_arg_number(args, 2), builtin_arg_number(args, 3),
                                builtin_arg_number(args, 4), builtin_arg_number(args, 5),
                                builtin_arg_number(args, 6), builtin_arg_number(args, 7),
                                1, 1, 0xffffff, draw_alpha);
        return std::monostate{};
    }
    Value builtin_fast_draw_sprite_part_ext(std::string_view, std::span<const Value> args,
                                            const InstancePtr &self, const InstancePtr &, const StructPtr &) {
        const double subimg = builtin_arg_number(args, 1);
        assets.draw_sprite_part(fast_builtin_canvas(), static_cast<int>(builtin_arg_number(args, 0)),
                                subimg < 0 ? value_number(self->v_image_index) : subimg,
                                builtin_arg_number(args, 2), builtin_arg_number(args, 3),
                                builtin_arg_number(args, 4), builtin_arg_number(args, 5),
                                builtin_arg_number(args, 6), builtin_arg_number(args, 7),
                                builtin_arg_number(args, 8), builtin_arg_number(args, 9),
                                static_cast<unsigned>(builtin_arg_number(args, 10)),
                                builtin_arg_number(args, 11));
        return std::monostate{};
    }
    Value builtin_fast_instance_exists(std::string_view, std::span<const Value> args,
                                       const InstancePtr &self, const InstancePtr &other, const StructPtr &) {
        if (args.empty())
            throw Error(ErrorKind::vm, "instance_exists requires an instance or object id");
        if (const auto structure = value_get_if<StructPtr>(&args[0])) {
            if (!*structure)
                return false;
            const auto found = gmrt_instance_values.find(structure->get());
            return found != gmrt_instance_values.end() && found->second && found->second->alive;
        }
        if (value_holds<CallablePtr>(args[0]) || value_holds<ArrayPtr>(args[0]))
            return false;
        return first_target(static_cast<int>(builtin_arg_number(args, 0)), self, other) != nullptr;
    }
#endif
#include "game_builtins.hpp"
    Value call(std::string_view name,
               std::span<const Value> args,
               InstancePtr self,
               InstancePtr other,
               StructPtr struct_self = {},
               std::int32_t resolved_builtin_index = -1) {
        int draw_builtin_category = -1;
        if (profile_tick_timing && draw_event_depth != 0) {
            if (name.starts_with("draw_text"))
                draw_builtin_category = 0;
            else if (name.starts_with("draw_sprite") || name.starts_with("draw_background") ||
                     name.starts_with("draw_surface") || name.starts_with("draw_tile") || name == "draw_self")
                draw_builtin_category = 1;
            else if (name.starts_with("draw_"))
                draw_builtin_category = 2;
            else if (name.starts_with("surface_"))
                draw_builtin_category = 3;
        }
        const bool profile_draw_builtin = draw_builtin_category >= 0;
        const auto draw_builtin_start =
            profile_draw_builtin ? ProfileClock::now() : ProfileClock::time_point{};
        const std::string_view draw_object_name =
            (profile_draw_builtin && self && self->object >= 0 &&
             static_cast<std::size_t>(self->object) < objects.size())
                ? std::string_view(objects[static_cast<std::size_t>(self->object)].name)
                : std::string_view{};
        struct DrawBuiltinProfileGuard {
            double &total;
            std::array<double, 4> &categories;
            double &maximum;
            std::string_view &slowest_name;
            std::string &slowest_details;
            int category;
            bool enabled;
            ProfileClock::time_point start;
            std::string_view name;
            std::span<const Value> arguments;
            const std::unordered_map<int, Canvas> &surfaces;
            const Canvas &canvas;
            const GameAssets &assets;
            int surface_target;
            std::string_view object_name;
            ~DrawBuiltinProfileGuard() {
                if (enabled) {
                    const double elapsed =
                        std::chrono::duration<double, std::milli>(ProfileClock::now() - start)
                            .count();
                    total += elapsed;
                    categories[static_cast<std::size_t>(category)] += elapsed;
                    if (elapsed > maximum) {
                        maximum = elapsed;
                        slowest_name = name;
                        slowest_details.clear();
                        if (name == "draw_sprite_ext") {
                            const auto scalar = [&](std::size_t index) {
                                if (index >= arguments.size())
                                    return 0.0;
                                if (const auto value = value_get_if<std::int32_t>(&arguments[index]))
                                    return static_cast<double>(*value);
                                if (const auto value = value_get_if<double>(&arguments[index]))
                                    return *value;
                                if (const auto value = value_get_if<bool>(&arguments[index]))
                                    return *value ? 1.0 : 0.0;
                                return 0.0;
                            };
                            const int sprite_id = static_cast<int>(scalar(0));
                            std::ostringstream details;
                            details << std::fixed << std::setprecision(2) << "object=" << object_name
                                    << ";sprite=" << sprite_id;
                            if (assets.sprite_exists(sprite_id)) {
                                const auto &sprite = assets.sprite(sprite_id);
                                details << ':' << sprite.name << ';' << sprite.width << 'x' << sprite.height;
                            }
                            details << ";x=" << scalar(2) << ";y=" << scalar(3) << ";sx=" << scalar(4)
                                    << ";sy=" << scalar(5) << ";angle=" << scalar(6) << ";tint=" << scalar(7)
                                    << ";opacity=" << scalar(8);
                            slowest_details = details.str();
                        } else if (name == "draw_surface_ext") {
                            const auto scalar = [&](std::size_t index) {
                                if (index >= arguments.size())
                                    return 0.0;
                                if (const auto value = value_get_if<std::int32_t>(&arguments[index]))
                                    return static_cast<double>(*value);
                                if (const auto value = value_get_if<double>(&arguments[index]))
                                    return *value;
                                if (const auto value = value_get_if<bool>(&arguments[index]))
                                    return *value ? 1.0 : 0.0;
                                return 0.0;
                            };
                            const int surface_id = static_cast<int>(scalar(0));
                            const Canvas *source = surface_id == 0 ? &canvas : nullptr;
                            if (!source) {
                                if (const auto found = surfaces.find(surface_id); found != surfaces.end())
                                    source = &found->second;
                            }
                            const Canvas *target = &canvas;
                            if (surface_target != 0) {
                                if (const auto found = surfaces.find(surface_target); found != surfaces.end())
                                    target = &found->second;
                            }
                            std::ostringstream details;
                            details << std::fixed << std::setprecision(2) << "surface_id=" << surface_id
                                    << ";x=" << scalar(1) << ";y=" << scalar(2) << ";sx=" << scalar(3)
                                    << ";sy=" << scalar(4) << ";angle=" << scalar(5) << ";tint=" << scalar(6)
                                    << ";opacity=" << scalar(7);
                            if (source)
                                details << ";source=" << source->width() << 'x' << source->height();
                            details << ";target=" << target->width() << 'x' << target->height()
                                    << ";render_scale=" << target->render_scale()
                                    << ";pixel_shader=" << target->pixel_shader_active();
                            slowest_details = details.str();
                        } else if (name == "draw_text_ext_transformed" ||
                                   name == "draw_text_ext_transformed_color" ||
                                   name == "draw_text_ext_transformed_colour") {
                            const auto scalar = [&](std::size_t index) {
                                if (index >= arguments.size())
                                    return 0.0;
                                if (const auto value = value_get_if<std::int32_t>(&arguments[index]))
                                    return static_cast<double>(*value);
                                if (const auto value = value_get_if<double>(&arguments[index]))
                                    return *value;
                                if (const auto value = value_get_if<bool>(&arguments[index]))
                                    return *value ? 1.0 : 0.0;
                                return 0.0;
                            };
                            std::size_t text_bytes = 0;
                            if (arguments.size() > 2) {
                                if (const auto *value = value_get_if<std::string>(&arguments[2]))
                                    text_bytes = value->size();
                            }
                            std::ostringstream details;
                            details << std::fixed << std::setprecision(2) << "text_bytes=" << text_bytes
                                    << ";sx=" << scalar(5) << ";sy=" << scalar(6) << ";angle=" << scalar(7)
                                    << ";line_height=" << scalar(3) << ";max_width=" << scalar(4);
                            slowest_details = details.str();
                        }
                    }
                }
            }
        } draw_builtin_profile_guard{last_draw_builtin_ms,
                                     last_draw_builtin_categories,
                                     max_draw_builtin_call_ms,
                                     slowest_draw_builtin,
                                     slowest_draw_builtin_details,
                                     draw_builtin_category,
                                     profile_draw_builtin,
                                     draw_builtin_start,
                                     name,
                                     args,
                                     surfaces,
                                     canvas,
                                     assets,
                                     surface_target,
                                     draw_object_name};
        const auto &reg = builtin_registry();
        if (resolved_builtin_index < 0)
            resolved_builtin_index = reg.find_index(name);
        if (resolved_builtin_index >= 0) {
            const auto &entry = reg.entries[static_cast<std::size_t>(resolved_builtin_index)];
            if ((entry.flags & kBuiltinFast) == 0)
                configure_shader(builtin_current_canvas());
            return (this->*entry.fn)(name, args, self, other, struct_self);
        }
        if (const auto it = script_names.find(name); it != script_names.end())
            return execute(it->second, self, args, other, struct_self);
        if (gmrt_project && name.starts_with("audio_")) {
            if (name == "audio_play_sound" || name == "audio_create_stream")
                return std::int32_t{-1};
            if (name == "audio_is_playing")
                return false;
            if (name == "audio_is_paused")
                return false;
            if (name == "audio_sound_get_gain" || name == "audio_sound_get_pitch" ||
                name == "audio_sound_length" || name == "audio_sound_get_track_position")
                return 0.0;
            return std::monostate{};
        }
        if (name.starts_with("shader_set_uniform_")) {
            set_shader_uniform_values(args);
#if REGML_WII || REGML_DSI
            // Wii GX uses fixed-function TEV and does not execute GLSL uniforms.
#elif REGML_GLMODERN
            if (this->canvas.gpu_target() && active_shader >= 0 && !args.empty()) {
                const auto handle = number(args[0]);
                if (const auto found = shader_uniforms.find(handle);
                    found != shader_uniforms.end() && !found->second.sampler &&
                    found->second.shader == active_shader) {
                    if (name.starts_with("shader_set_uniform_i"))
                        glmodern::gl_gpu_shader_set_uniform_i(active_shader, found->second.name,
                                                              found->second.values);
                    else
                        glmodern::gl_gpu_shader_set_uniform_f(active_shader, found->second.name,
                                                              found->second.values);
                }
            }
#elif REGML_GX2
            if (this->canvas.gpu_target() && active_shader >= 0 && !args.empty()) {
                const auto handle = number(args[0]);
                if (const auto found = shader_uniforms.find(handle);
                    found != shader_uniforms.end() && !found->second.sampler &&
                    found->second.shader == active_shader) {
                    if (name.starts_with("shader_set_uniform_i"))
                        gx2::gx2_gpu_shader_set_uniform_i(active_shader, found->second.name,
                                                          found->second.values);
                    else
                        gx2::gx2_gpu_shader_set_uniform_f(active_shader, found->second.name,
                                                          found->second.values);
                }
            }
#endif
            return std::monostate{};
        }
        throw Error(ErrorKind::unsupported, "engine built-in pending: " + std::string(name));
    }
    std::vector<std::uint32_t> extra_draw_indices_;
    [[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
    void run_extra_draw_event(const std::vector<InstancePtr> &snap, int subtype) {
        for (const std::uint32_t idx : extra_draw_indices_) {
            const auto &i = snap[idx];
            if (i->alive && !i->deactivated && i->frame_visible)
                event(i, event_draw, subtype);
        }
    }
    void tick(const KeyboardState &input, const KeyboardState &edges) {
#if REGML_DSI
        extern std::uint64_t g_dsi_lg_ticks, g_dsi_dr_ticks;
        const std::uint64_t dsi_lg_t0 = dsi_timer_ticks();
        std::uint64_t dsi_dr_t0 = dsi_lg_t0;
#endif
        const auto profile_start = profile_tick_timing ? ProfileClock::now() : ProfileClock::time_point{};
        auto draw_start = ProfileClock::time_point{};
        last_logic_ms = last_draw_ms = 0;
        last_draw_phases_ms.fill(0);
        last_draw_depth_visual_ms = last_draw_instance_body_ms = 0;
        last_draw_object_hotspots.clear();
        last_draw_visual_kind_ms.fill(0);
        last_draw_visual_kind_calls.fill(0);
        last_draw_layer_hotspots.clear();
        last_draw_event_ms = 0;
        last_draw_builtin_ms = 0;
        last_draw_builtin_categories.fill(0);
        max_draw_builtin_call_ms = 0;
        slowest_draw_builtin = {};
        slowest_draw_builtin_details.clear();
        hottest_draw_code = -1;
        hottest_draw_ms = 0;
        hottest_draw_insns = 0;
        draw_event_depth = 0;
        const char *allocation_stage = "audio service";
        try {
            audio.service();
            const bool kb_unchanged = (input == previous_held) && (edges == KeyboardState{}) &&
                                      (cleared_until_release == KeyboardState{});
            if (kb_unchanged) {
                physical_held = input;
                held = input;
                pressed = edges;
                released.fill(false);
            } else {
                physical_held = input;
                held = input;
                pressed = edges;
                for (std::size_t k = 0; k < 256; ++k) {
                    if (!physical_held[k])
                        cleared_until_release[k] = false;
                    if (cleared_until_release[k]) {
                        held[k] = false;
                        pressed[k] = false;
                        released[k] = false;
                    } else {
                        pressed[k] = pressed[k] || (held[k] && !previous_held[k]);
                        released[k] = !held[k] && previous_held[k];
                    }
                }
                previous_held = held;
                std::int32_t active_key = 0;
                for (std::size_t k = 2; k < 256; ++k) {
                    if (pressed[k]) {
                        active_key = static_cast<std::int32_t>(k);
                        engine["keyboard_lastkey"] = active_key;
                        break;
                    }
                    if (active_key == 0 && held[k])
                        active_key = static_cast<std::int32_t>(k);
                }
                engine["keyboard_key"] = active_key;
            }
            for (std::size_t k = 0; k < gamepad.buttons.size(); ++k) {
                gamepad.pressed[k] = gamepad.pressed[k] || (gamepad.buttons[k] && !gamepad_previous[k]);
                gamepad_released[k] = !gamepad.buttons[k] && gamepad_previous[k];
            }
            gamepad_previous = gamepad.buttons;
            struct GamepadPressedGuard {
                GamepadState &gp;
                ~GamepadPressedGuard() { gp.pressed.fill(false); }
            } gamepad_pressed_guard{gamepad};
            event_budget = 0;
            allocation_stage = "audio recording events";
            service_audio_recorders();
            allocation_stage = "room entry";
            if (pending_room >= 0) {
                std::vector<InstancePtr>{}.swap(frame_instances);
                std::vector<InstancePtr>{}.swap(collision_instances);
                for (int transitions = 0; pending_room >= 0 && transitions < 16; ++transitions)
                    enter(pending_room);
            }
            auto sync_inst_vec = [](std::vector<InstancePtr> &dst, const std::vector<InstancePtr> &src) {
                bool same = (dst.size() == src.size());
                if (same) {
                    const std::size_t n = src.size();
                    for (std::size_t idx = 0; idx < n; ++idx) {
                        if (dst[idx].get() != src[idx].get()) {
                            same = false;
                            break;
                        }
                    }
                }
                if (!same)
                    dst.assign(src.begin(), src.end());
            };
            sync_inst_vec(frame_instances, instances);
            const auto &snapshot = frame_instances;
            allocation_stage = "step and alarm events";
            bool any_active_alarms = false;
            bool any_step_events = false;
            bool any_outside_room = false;
            bool any_collision_listeners_in_snapshot = false;
            bool any_end_step_events = false;
            bool any_needs_motion_or_kb = false;
            bool any_begin_step_ran = false;
            bool any_alarm_ran = false;
            bool any_step_ran = false;
            static std::vector<std::uint32_t> s_alarm_idx, s_step_idx, s_end_step_idx;
            s_alarm_idx.clear();
            s_step_idx.clear();
            s_end_step_idx.clear();
            const auto step_obj_count = objects.size();
            for (std::size_t si = 0; si < snapshot.size(); ++si) {
                auto &i = snapshot[si];
                if (!i->alive)
                    continue;
                const bool valid_obj = i->object >= 0 && static_cast<std::size_t>(i->object) < step_obj_count;
                if (i->deactivated) {
                    if (valid_obj) {
                        const auto &obj = objects[static_cast<std::size_t>(i->object)];
                        any_outside_room |= obj.has_outside_room_event;
                        any_collision_listeners_in_snapshot |= obj.has_collision_events;
                    }
                    continue;
                }
                if (valid_obj && objects[static_cast<std::size_t>(i->object)].step_owners[1] >= 0) {
                    any_begin_step_ran = true;
                    event(i, 3, 1);
                }
                if (i->alive) {
                    if (i->v_xprevious.raw_bits() != i->v_x.raw_bits())
                        i->v_xprevious = i->v_x;
                    if (i->v_yprevious.raw_bits() != i->v_y.raw_bits())
                        i->v_yprevious = i->v_y;
                    if (!i->deactivated && i->active_alarm_mask != 0) {
                        any_active_alarms = true;
                        s_alarm_idx.push_back(static_cast<std::uint32_t>(si));
                    }
                    const bool alive_valid_obj =
                        i->object >= 0 && static_cast<std::size_t>(i->object) < step_obj_count;
                    if (alive_valid_obj) {
                        const auto &obj = objects[static_cast<std::size_t>(i->object)];
                        if (!i->deactivated) {
                            if (obj.step_owners[0] >= 0) {
                                any_step_events = true;
                                s_step_idx.push_back(static_cast<std::uint32_t>(si));
                            }
                            if (obj.step_owners[2] >= 0) {
                                any_end_step_events = true;
                                s_end_step_idx.push_back(static_cast<std::uint32_t>(si));
                            }
                            if (obj.has_keyboard_events ||
                                !(i->v_hspeed.is_int32() && i->v_hspeed.as_int32() == 0 &&
                                  i->v_vspeed.is_int32() && i->v_vspeed.as_int32() == 0 &&
                                  i->v_friction.is_int32() && i->v_friction.as_int32() == 0 &&
                                  i->v_gravity.is_int32() && i->v_gravity.as_int32() == 0 &&
                                  i->v_path_index.is_int32() && i->v_path_index.as_int32() < 0))
                                any_needs_motion_or_kb = true;
                        }
                        any_outside_room |= obj.has_outside_room_event;
                        any_collision_listeners_in_snapshot |= obj.has_collision_events;
                    }
                }
            }
            if (any_active_alarms || any_begin_step_ran) {
                const bool use_alarm_idx = !any_begin_step_ran;
                const std::size_t al_n = use_alarm_idx ? s_alarm_idx.size() : snapshot.size();
                for (std::size_t ai = 0; ai < al_n; ++ai) {
                    const auto &i = snapshot[use_alarm_idx ? static_cast<std::size_t>(s_alarm_idx[ai]) : ai];
                    if (!i->alive || i->deactivated || i->active_alarm_mask == 0)
                        continue;
                    for (int a = 0; a < 12; ++a) {
                        auto &v = i->v_alarm[static_cast<std::size_t>(a)];
                        const auto timer = number(v);
                        if (timer > 0) {
                            v = std::int32_t{timer - 1};
                            if (timer == 1) {
                                any_alarm_ran = true;
                                event(i, 2, a);
                            }
                        }
                    }
                    std::uint16_t next_mask = 0;
                    for (int a = 0; a < 12; ++a)
                        if (number(i->v_alarm[static_cast<std::size_t>(a)]) > 0)
                            next_mask |= static_cast<std::uint16_t>(1u << a);
                    i->active_alarm_mask = next_mask;
                }
            }
            if (any_step_events && !any_begin_step_ran && !any_alarm_ran) {
                for (const std::uint32_t si : s_step_idx) {
                    auto &i = snapshot[si];
                    if (i->alive && !i->deactivated) {
                        any_step_ran = true;
                        event(i, 3, 0);
                    }
                }
            } else if (any_step_events || any_begin_step_ran || any_alarm_ran) {
                for (auto &i : snapshot) {
                    if (!i->alive || i->deactivated)
                        continue;
                    if (i->object >= 0 && static_cast<std::size_t>(i->object) < objects.size() &&
                        objects[static_cast<std::size_t>(i->object)].step_owners[0] >= 0) {
                        any_step_ran = true;
                        event(i, 3, 0);
                    }
                }
            }
            bool any_events_ran = any_begin_step_ran || any_alarm_ran || any_step_ran;
            std::array<std::uint64_t, 4> held_mask{}, pressed_mask{};
            bool any_key_active = false;
            for (std::size_t k = 0; k < 256; ++k) {
                if (held[k]) {
                    held_mask[k >> 6] |= std::uint64_t{1} << (k & 63);
                    any_key_active = true;
                }
                if (pressed[k]) {
                    pressed_mask[k >> 6] |= std::uint64_t{1} << (k & 63);
                    any_key_active = true;
                }
            }
            auto dispatch_masked_keys = [&](const InstancePtr &inst, const Object &obj) {
                for (std::size_t w = 0; w < 4; ++w) {
                    std::uint64_t hm = held_mask[w] & obj.held_key_mask[w];
                    std::uint64_t pm = pressed_mask[w] & obj.pressed_key_mask[w];
                    while (hm | pm) {
                        std::uint64_t both = hm | pm;
                        const int bit = __builtin_ctzll(both);
                        const std::uint64_t bmask = std::uint64_t{1} << bit;
                        const int key = static_cast<int>((w << 6) | static_cast<std::size_t>(bit));
                        if (hm & bmask) {
                            any_events_ran = true;
                            event(inst, 5, key);
                            hm &= ~bmask;
                        }
                        if (pm & bmask) {
                            any_events_ran = true;
                            event(inst, 9, key);
                            pm &= ~bmask;
                        }
                    }
                }
            };
            if (any_events_ran || any_needs_motion_or_kb)
            for (auto &i : snapshot)
                if (i->alive && !i->deactivated) {
                    auto &x_var = i->v_x;
                    auto &y_var = i->v_y;
                    const bool is_static_body =
                        i->v_hspeed.is_int32() && i->v_hspeed.as_int32() == 0 &&
                        i->v_vspeed.is_int32() && i->v_vspeed.as_int32() == 0 &&
                        i->v_friction.is_int32() && i->v_friction.as_int32() == 0 &&
                        i->v_gravity.is_int32() && i->v_gravity.as_int32() == 0 &&
                        i->v_path_index.is_int32() && i->v_path_index.as_int32() < 0;
                    if (is_static_body) {
                        if (any_key_active) {
                            const auto &kobj = objects[static_cast<std::size_t>(i->object)];
                            if (kobj.has_keyboard_events)
                                dispatch_masked_keys(i, kobj);
                        }
                        continue;
                    }
                    const double spatial_x_before = value_number(x_var);
                    const double spatial_y_before = value_number(y_var);
                    double h = value_number(i->v_hspeed), v = value_number(i->v_vspeed);
                    const double friction = value_number(i->v_friction);
                    bool vel_changed = false;
                    if (friction != 0 && (h != 0 || v != 0)) {
                        const double speed = (h == 0.0) ? std::fabs(v) : (v == 0.0) ? std::fabs(h) : std::sqrt(h * h + v * v);
                        const double next = std::max(0.0, speed - friction);
                        const double scale = next / speed;
                        h *= scale;
                        v *= scale;
                        vel_changed = true;
                    }
                    const double gravity = value_number(i->v_gravity);
                    if (gravity != 0) {
                        const double direction = value_number(i->v_gravity_direction);
                        if (direction == 0 || direction == 360)
                            h += gravity;
                        else if (direction == 90)
                            v -= gravity;
                        else if (direction == 180)
                            h -= gravity;
                        else if (direction == 270)
                            v += gravity;
                        else {
                            double c = 1.0, s = 0.0;
                            fast_sincos_deg(direction, c, s);
                            h += gravity * c;
                            v -= gravity * s;
                        }
                        vel_changed = true;
                    }
                    if (vel_changed) {
                        i->v_hspeed = h;
                        i->v_vspeed = v;
                        update_polar_from_velocity(h, v, i->v_speed, i->v_direction);
                    }
                    const int path_id = number(i->v_path_index);
                    if (path_id >= 0) {
                        const auto &path = paths.at(static_cast<std::size_t>(path_id));
                        if (path.length > 0) {
                            const double scale = value_number(i->var_at("path_scale"));
                            double position = value_number(i->var_at("path_position")),
                                   distance = position * path.length;
                            auto sample = [&](double d) {
                                auto next = std::lower_bound(path.points.begin() + 1, path.points.end(), d,
                                                             [](const PathPoint &point, double target) {
                                                                 return point.distance < target;
                                                             });
                                if (next == path.points.end())
                                    return path.points.back();
                                const auto &before = *(next - 1);
                                const double length = next->distance - before.distance,
                                             t = length > 0 ? (d - before.distance) / length : 0;
                                return PathPoint{before.x + (next->x - before.x) * t,
                                                 before.y + (next->y - before.y) * t,
                                                 before.speed + (next->speed - before.speed) * t, d};
                            };
                            const auto before = sample(distance);
                            distance += value_number(i->var_at("path_speed")) * before.speed / 100 /
                                        std::max(std::fabs(scale), 0.000001);
                            const bool ended = distance < 0 || distance >= path.length;
                            const int action = number(i->var_at("path_endaction"));
                            double continuation_x = 0, continuation_y = 0;
                            if (ended) {
                                if (action == 1 || action == 2) {
                                    if (action == 2) {
                                        // continue starts the next pass from the endpoint's offset
                                        const double cycles = std::floor(distance / path.length);
                                        continuation_x =
                                            (path.points.back().x - path.points.front().x) * scale * cycles;
                                        continuation_y =
                                            (path.points.back().y - path.points.front().y) * scale * cycles;
                                        i->vars["path_xstart"] =
                                            value_number(i->var_at("path_xstart")) + continuation_x;
                                        i->vars["path_ystart"] =
                                            value_number(i->var_at("path_ystart")) + continuation_y;
                                    }
                                    distance = fast_wrap(distance, path.length);
                                } else if (action == 3) {
                                    distance = std::clamp(distance, 0.0, path.length);
                                    i->vars["path_speed"] = -value_number(i->var_at("path_speed"));
                                } else {
                                    distance = std::clamp(distance, 0.0, path.length);
                                    i->v_path_index = std::int32_t{-1};
                                }
                            }
                            const auto point = sample(distance);
                            const double dx = (point.x - before.x) * scale + continuation_x,
                                         dy = (point.y - before.y) * scale + continuation_y;
                            if (dx != 0 || dy != 0)
                                i->v_direction =
                                    std::fmod(std::atan2(-dy, dx) * 180 / 3.141592653589793 + 360, 360);
                            i->vars["path_positionprevious"] = position;
                            i->vars["path_position"] = distance / path.length;
                            x_var = value_number(i->var_at("path_xstart")) + point.x * scale;
                            y_var = value_number(i->var_at("path_ystart")) + point.y * scale;
                            h = 0;
                            v = 0;
                            if (ended) {
                                any_events_ran = true;
                                event(i, 7, 8);
                            }
                        }
                    }
                    const double next_x = value_number(x_var) + h;
                    const double next_y = value_number(y_var) + v;
                    if (h != 0)
                        x_var = narrow_real_to_value(next_x);
                    if (v != 0)
                        y_var = narrow_real_to_value(next_y);
                    if (next_x != spatial_x_before || next_y != spatial_y_before) {
                        note_collision_geometry_change();
                        update_spatial_instance(*i);
                    }
                    if (any_key_active) {
                        const auto &kobj = objects[static_cast<std::size_t>(i->object)];
                        if (kobj.has_keyboard_events)
                            dispatch_masked_keys(i, kobj);
                    }
                }
            // fire once after the whole sprite leaves the room
            if (any_outside_room || any_events_ran) {
                const double room_width = value_number(engine.at("room_width")),
                             room_height = value_number(engine.at("room_height"));
                allocation_stage = "outside-room checks";
                for (const auto &i : snapshot)
                    if (i->alive && i->object >= 0 && static_cast<std::size_t>(i->object) < objects.size() &&
                        objects[static_cast<std::size_t>(i->object)].has_outside_room_event) {
                        const double ix = value_number(i->v_x), iy = value_number(i->v_y);
                        const bool outside =
                            number(i->v_sprite_index) < 0
                                ? (ix < 0 || ix > room_width || iy < 0 || iy > room_height)
                                : [&]() {
                                      const auto b = bounds(*i, ix, iy, true);
                                      return b.valid
                                                 ? (b.right <= 0 || b.left >= room_width || b.bottom <= 0 ||
                                                    b.top >= room_height)
                                                 : (b.left < 0 || b.left > room_width || b.top < 0 ||
                                                    b.top > room_height);
                                  }();
                        const bool entered = outside && !i->outside_room;
                        i->outside_room = outside;
                        if (entered) {
                            any_events_ran = true;
                            event(i, 7, 0);
                        }
                    }
            }
            // skip the geometry work when the pair has no collision handler
            allocation_stage = "collision checks";
            // Instances created during Begin Step / Step must be eligible for
            // this frame's collision pass. The per-frame event snapshot above
            // intentionally excludes them from Step and alarm processing, but
            // GameMaker checks collisions after Step and movement. In particular,
            // one-step attack hitboxes created during Step can be destroyed by
            // their alarm on the following frame.
            bool any_collision_listeners = any_collision_listeners_in_snapshot;
            if (any_events_ran || instances.size() != snapshot.size()) {
                any_collision_listeners = false;
                for (const auto &i : instances) {
                    if (i->alive && i->object >= 0 && static_cast<std::size_t>(i->object) < objects.size() &&
                        objects[static_cast<std::size_t>(i->object)].has_collision_events) {
                        any_collision_listeners = true;
                        break;
                    }
                }
            }
            if (!any_collision_listeners) {
                collision_instances.clear();
                collision_grid_dirty = true;
                last_cg_cnt = 0;
                last_cg_first = nullptr;
            } else {
                sync_inst_vec(collision_instances, instances);
                if (tick_collision_routes.size() != objects.size()) {
                    tick_collision_routes.resize(objects.size());
                    tick_collision_route_stamps.assign(objects.size(), 0);
                    tick_collision_route_generation = 0;
                }
                const void *cur_cg_first = collision_instances.empty() ? nullptr : collision_instances.front().get();
                if (world_geometry_generation != last_cg_world_gen ||
                    collision_instances.size() != last_cg_cnt ||
                    current_room != last_cg_room ||
                    cur_cg_first != last_cg_first) {
                    collision_grid_dirty = true;
                    last_cg_world_gen = world_geometry_generation;
                    last_cg_cnt = collision_instances.size();
                    last_cg_room = current_room;
                    last_cg_first = cur_cg_first;
                }
            }
            static std::vector<std::uint32_t> s_obj_inst_head;
            static std::vector<std::uint32_t> s_obj_inst_next;
            static std::vector<std::uint32_t> s_obj_inst_count;
            static std::vector<std::uint32_t> s_obj_inst_touched;
            static std::vector<std::uint32_t> s_direct_targets;
            if (!collision_instances.empty() && !objects.empty()) {
                if (s_obj_inst_head.size() != objects.size()) {
                    s_obj_inst_head.assign(objects.size(), 0xFFFFFFFFu);
                    s_obj_inst_count.assign(objects.size(), 0u);
                    s_obj_inst_touched.clear();
                } else {
                    for (const std::uint32_t oid : s_obj_inst_touched) {
                        s_obj_inst_head[oid] = 0xFFFFFFFFu;
                        s_obj_inst_count[oid] = 0u;
                    }
                    s_obj_inst_touched.clear();
                }
                s_obj_inst_next.resize(collision_instances.size());
                for (std::size_t ci = collision_instances.size(); ci-- > 0;) {
                    const auto &inst = collision_instances[ci];
                    if (inst->alive && inst->object >= 0 &&
                        static_cast<std::size_t>(inst->object) < objects.size()) {
                        const auto oid = static_cast<std::size_t>(inst->object);
                        if (s_obj_inst_count[oid] == 0u)
                            s_obj_inst_touched.push_back(static_cast<std::uint32_t>(oid));
                        s_obj_inst_next[ci] = s_obj_inst_head[oid];
                        s_obj_inst_head[oid] = static_cast<std::uint32_t>(ci);
                        ++s_obj_inst_count[oid];
                    }
                }
            }
            for (const auto &i : collision_instances) {
                if (!i->alive || i->object < 0 || static_cast<std::size_t>(i->object) >= objects.size() ||
                    !objects[static_cast<std::size_t>(i->object)].has_collision_events)
                    continue;
                const bool use_spatial_for_col = (!gmrt_project && collision_instances.size() >= 48 &&
                                                  collision_instances.size() == instances.size());
                if (!use_spatial_for_col) {
                    if (collision_grid_dirty)
                        rebuild_collision_grid();
                    if (collision_target_instance_count == 0)
                        continue;
                }
                if (++tick_collision_route_generation == 0) {
                    std::fill(tick_collision_route_stamps.begin(), tick_collision_route_stamps.end(), 0);
                    ++tick_collision_route_generation;
                }
                const auto route_generation = tick_collision_route_generation;
                const auto process_pair = [&](std::size_t target_index,
                                              bool use_route_cache) -> std::pair<bool, bool> {
                    const auto &j = collision_instances[target_index];
                    if (!j->alive || j->deactivated || i == j || j->object < 0 ||
                        static_cast<std::size_t>(j->object) >= objects.size())
                        return {false, false};

                    CollisionRoute route;
                    const auto target_object = static_cast<std::size_t>(j->object);
                    if (use_route_cache) {
                        if (tick_collision_route_stamps[target_object] != route_generation) {
                            tick_collision_routes[target_object] = collision_event(i->object, j->object);
                            tick_collision_route_stamps[target_object] = route_generation;
                        }
                        route = tick_collision_routes[target_object];
                    } else {
                        route = collision_event(i->object, j->object);
                    }
                    if (route.source < 0)
                        return {false, false};
                    if (!collides(*i, value_number(i->v_x), value_number(i->v_y), *j))
                        return {false, false};

                    const double other_x = value_number(j->v_x);
                    const double other_y = value_number(j->v_y);
                    const double other_step_x = other_x - value_number(j->v_xprevious);
                    const double other_step_y = other_y - value_number(j->v_yprevious);
                    const auto geometry_before = collision_geometry_generation;
                    {
                        struct CollisionPassGuard {
                            bool &active;
                            bool previous;
                            explicit CollisionPassGuard(bool &active_value)
                                : active(active_value), previous(active_value) {
                                active = true;
                            }
                            ~CollisionPassGuard() { active = previous; }
                        } collision_pass_guard{collision_pass_active};
                        event(i, 4, route.target, route.source, j);
                    }
                    bool geometry_changed =
                        gmrt_project.has_value() || collision_geometry_generation != geometry_before;
                    bool target_repositioned = false;
                    if (j->alive) {
                        // Collision code can move `other` by the same amount it already moved
                        // this step. The collision runs after Step, so don't count that
                        // movement twice.
                        const double pushed_x = value_number(j->v_x) - other_x;
                        const double pushed_y = value_number(j->v_y) - other_y;
                        if (other_step_x != 0 && std::fabs(pushed_x - other_step_x) < 1e-9) {
                            j->v_x = value_number(j->v_x) - other_step_x;
                            geometry_changed = true;
                            target_repositioned = true;
                        }
                        if (other_step_y != 0 && std::fabs(pushed_y - other_step_y) < 1e-9) {
                            j->v_y = value_number(j->v_y) - other_step_y;
                            geometry_changed = true;
                            target_repositioned = true;
                        }
                    }
                    if (target_repositioned) {
                        ++world_geometry_generation;
                        update_spatial_instance(*j);
                    }
                    if (geometry_changed)
                        collision_grid_dirty = true;
                    return {true, geometry_changed};
                };

                if (!collision_instances.empty() && !objects.empty()) {
                    const auto &lobj = objects[static_cast<std::size_t>(i->object)];
                    std::size_t target_total = 0;
                    bool can_direct = true;
                    s_direct_targets.clear();
                    for (const auto &eo : lobj.event_owners) {
                        if (eo.key.first != 4)
                            continue;
                        const int tid = eo.key.second;
                        if (tid < 0 || static_cast<std::size_t>(tid) >= objects.size())
                            continue;
                        if (objects[static_cast<std::size_t>(tid)].has_children) {
                            can_direct = false;
                            break;
                        }
                        const auto cnt = s_obj_inst_count[static_cast<std::size_t>(tid)];
                        if (cnt == 0)
                            continue;
                        target_total += cnt;
                        if (target_total > 8) {
                            can_direct = false;
                            break;
                        }
                        std::uint32_t cur = s_obj_inst_head[static_cast<std::size_t>(tid)];
                        while (cur != 0xFFFFFFFFu) {
                            s_direct_targets.push_back(cur);
                            cur = s_obj_inst_next[cur];
                        }
                    }
                    if (can_direct) {
                        if (target_total == 0)
                            continue;
                        for (const std::uint32_t ti : s_direct_targets) {
                            const auto [fired, geom_changed] = process_pair(ti, true);
                            if (geom_changed || !i->alive)
                                break;
                            (void)fired;
                        }
                        continue;
                    }
                }
                const auto source_bounds = bounds(*i);
                if (use_spatial_for_col) {
                    if (!collect_spatial_candidates(source_bounds)) {
                        for (std::size_t target_index = 0; target_index < collision_instances.size();
                             ++target_index)
                            process_pair(target_index, false);
                        continue;
                    }
                    collision_query_indices.clear();
                    for (Instance *cand : spatial_query_candidates) {
                        if (cand && cand->spatial_order < collision_instances.size() &&
                            collision_instances[cand->spatial_order].get() == cand)
                            collision_query_indices.push_back(cand->spatial_order);
                    }
                } else {
                    if (!collect_collision_candidates(source_bounds)) {
                        for (std::size_t target_index = 0; target_index < collision_instances.size();
                             ++target_index)
                            process_pair(target_index, false);
                        continue;
                    }
                }

                for (const auto target_index : collision_query_indices) {
                    const auto [collided, geometry_changed] = process_pair(target_index, true);
                    if (!collided)
                        continue;
                    if (geometry_changed) {
                        // An event changed collision geometry. Recheck the untouched suffix
                        // in original instance order, since the spatial snapshot is stale.
                        for (std::size_t remaining = target_index + 1; remaining < collision_instances.size();
                             ++remaining)
                            process_pair(remaining, false);
                        break;
                    }
                }
            }
            allocation_stage = "end-step events";
            if (any_end_step_events && !any_events_ran) {
                for (const std::uint32_t si : s_end_step_idx) {
                    const auto &i = snapshot[si];
                    if (i->alive && !i->deactivated)
                        event(i, 3, 2);
                }
            } else if (any_end_step_events || any_events_ran) {
                for (const auto &i : snapshot) {
                    if (!i->alive || i->deactivated)
                        continue;
                    if (i->object >= 0 && static_cast<std::size_t>(i->object) < objects.size() &&
                        objects[static_cast<std::size_t>(i->object)].step_owners[2] >= 0)
                        event(i, 3, 2);
                }
            }
            allocation_stage = "particle updates";
            if (!particle_emitters.empty()) {
                active_particle_streams.clear();
                active_particle_streams.reserve(particle_emitters.size());
                for (const auto &[id, emitter] : particle_emitters)
                    if (emitter.stream_type >= 0 && emitter.stream_count != 0)
                        active_particle_streams.push_back({emitter.system, id, emitter.stream_type});
                for (const auto &stream : active_particle_streams) {
                    const auto emitter = particle_emitters.find(stream[1]);
                    if (emitter != particle_emitters.end())
                        emit_particles(stream[0], stream[1], stream[2], emitter->second.stream_count);
                }
            }
            if (!particle_systems.empty()) {
                automatic_particle_systems.clear();
                automatic_particle_systems.reserve(particle_systems.size());
                for (const auto &[id, system] : particle_systems)
                    if (system.automatic_update)
                        automatic_particle_systems.push_back(id);
                for (const int id : automatic_particle_systems) {
                    const std::array<Value, 1> update_args{std::int32_t{id}};
                    call("part_system_update", update_args, {}, {});
                }
            }
            allocation_stage = "delayed callbacks";
            if (!delayed_calls.empty()) {
                const std::size_t completed_frame = frame + 1;
                due_callbacks.clear();
                for (const auto &timer : delayed_calls)
                    if (timer.due_frame <= completed_frame)
                        due_callbacks.push_back(timer.id);
                for (const int timer_id : due_callbacks) {
                    const auto found =
                        std::find_if(delayed_calls.begin(), delayed_calls.end(),
                                     [timer_id](const DelayedCall &timer) { return timer.id == timer_id; });
                    if (found == delayed_calls.end())
                        continue;
                    const auto timer = *found;
                    if (found->loop)
                        found->due_frame += found->period_frames;
                    else
                        delayed_calls.erase(found);
                    if (const auto function = value_get_if<FunctionReference>(&timer.callback))
                        invoke_function(function->symbol_id, std::span<const Value>{}, timer.self, timer.other,
                                        timer.struct_self);
                    else if (const auto callable = value_get_if<CallablePtr>(&timer.callback);
                             callable && *callable && (*callable)->invoke)
                        (*callable)->invoke(std::span<const Value>{},
                                            timer.self ? std::optional<int>{timer.self->id} : std::nullopt);
                    else
                        throw Error(ErrorKind::vm, "call_later callback is no longer callable");
                }
            }
            if (number(engine.at("view_enabled")) != 0 && number(engine.at("view_visible[0]")) != 0) {
                const int target = number(engine.at("view_object[0]"));
                const double vw = value_number(engine.at("view_wview[0]")),
                             vh = value_number(engine.at("view_hview[0]"));
                if (target >= 0 && vw > 0 && vh > 0) {
                    auto tracked = find_alive_instance_by_id(target);
                    if (!tracked)
                        tracked = find_first_alive_exact_object(target);
                    if (tracked) {
                        const auto &room = rooms.at(static_cast<std::size_t>(current_room));
                                                auto follow = [&](const char *view_key, const char *speed_key,
                                          const Value *pos_val, double extent, double border,
                                          double room_extent) {
                            double origin = value_number(engine.at(view_key));
                            const double pos = value_number(*pos_val);
                            double desired = origin;
                            // Keep a non-empty dead zone. Borders larger than half the
                            // view make the left and right follow conditions overlap;
                            // with a full-view border they alternately snap the camera
                            // one viewport up and down each frame.
                            const double safe_border = std::clamp(border, 0.0, extent * 0.5);
                            if (pos < origin + safe_border)
                                desired = pos - safe_border;
                            else if (pos > origin + extent - safe_border)
                                desired = pos - extent + safe_border;
                            const double rate = value_number(engine.at(speed_key));
                            if (rate < 0)
                                origin = desired;
                            else
                                origin += std::clamp(desired - origin, -rate, rate);
                            const double maximum = std::max(0.0, room_extent - extent);
                            origin = std::clamp(origin, 0.0, maximum);
                            engine[view_key] = origin;
                        };
                        follow("view_xview[0]", "view_hspeed[0]", &tracked->v_x, vw,
                               value_number(engine.at("view_hborder[0]")), room.width);
                        follow("view_yview[0]", "view_vspeed[0]", &tracked->v_y, vh,
                               value_number(engine.at("view_vborder[0]")), room.height);
                    }
                }
            }
            allocation_stage = "room view setup";
#if REGML_DSI
            dsi_dr_t0 = dsi_timer_ticks();
            g_dsi_lg_ticks = dsi_dr_t0 - dsi_lg_t0;
#endif
            if (profile_tick_timing) {
                draw_start = ProfileClock::now();
                last_logic_ms = std::chrono::duration<double, std::milli>(draw_start - profile_start).count();
            }
            const auto clear_color = rooms.at(static_cast<std::size_t>(current_room)).color;
#if REGML_WII
            if (frame == 0)
                report_wii_memory("frame0-draw");
            if (canvas.gpu_target()) {
                wii_gpu_set_frame_number(frame);
                wii_gpu_set_viewport(canvas.width(), canvas.height());
            }
#elif REGML_DSI
            if (canvas.gpu_target()) {
                dsi_gpu_set_frame_number(frame);
                dsi_gpu_set_viewport(canvas.width(), canvas.height());
            }
#endif
            bind_gpu_target(canvas);
            canvas.clear(clear_color);
            static std::uint32_t s_dv_gen = 0xFFFFFFFFu;
            static Value *s_dv_en = nullptr, *s_dv_vis = nullptr;
            static Value *s_dv_x = nullptr, *s_dv_y = nullptr, *s_dv_w = nullptr, *s_dv_h = nullptr;
            static Value *s_dv_xp = nullptr, *s_dv_yp = nullptr, *s_dv_wp = nullptr, *s_dv_hp = nullptr;
            auto refresh_dv_cache = [&]() {
                const std::uint32_t cur_eg = engine.generation();
                if (s_dv_gen == cur_eg)
                    return;
                s_dv_gen = cur_eg;
                auto ptr_of = [&](const char *k) -> Value * {
                    const auto it = engine.find(k);
                    return (it != engine.end()) ? &it->second : nullptr;
                };
                s_dv_en = ptr_of("view_enabled");
                s_dv_vis = ptr_of("view_visible[0]");
                s_dv_x = ptr_of("view_xview[0]");
                s_dv_y = ptr_of("view_yview[0]");
                s_dv_w = ptr_of("view_wview[0]");
                s_dv_h = ptr_of("view_hview[0]");
                s_dv_xp = ptr_of("view_xport[0]");
                s_dv_yp = ptr_of("view_yport[0]");
                s_dv_wp = ptr_of("view_wport[0]");
                s_dv_hp = ptr_of("view_hport[0]");
            };
            refresh_dv_cache();
            if (s_dv_en && number(*s_dv_en) != 0 && s_dv_vis && number(*s_dv_vis) != 0) {
                const auto w = value_number(*s_dv_w),
                           h = value_number(*s_dv_h);
                if (w <= 0 || h <= 0)
                    throw Error(ErrorKind::vm, "invalid view dimensions");
                const double port_x = value_number(*s_dv_xp);
                const double port_y = value_number(*s_dv_yp);
                const double port_width = value_number(*s_dv_wp);
                double port_height = value_number(*s_dv_hp);
                const double screen_width = canvas.logical_width();
                const double screen_height = canvas.logical_height();
                if (port_x == 0 && port_y == 0 && std::fabs(port_width - screen_width) < 0.5 &&
                    port_height < screen_height && std::fabs(w / h - screen_width / screen_height) < 0.001) {
                    port_height = screen_height;
                    *s_dv_hp = port_height;
                }
                const double surface_scale_x = port_width > 0 ? canvas.logical_width() / port_width : 1.0;
                const double surface_scale_y = port_height > 0 ? canvas.logical_height() / port_height : 1.0;
                assets.view(value_number(*s_dv_x),
                            value_number(*s_dv_y), port_width / w * surface_scale_x,
                            port_height / h * surface_scale_y, port_x * surface_scale_x,
                            port_y * surface_scale_y);
            } else {
                const auto &active_room = rooms.at(static_cast<std::size_t>(current_room));
                const double scale_x =
                    static_cast<double>(canvas.logical_width()) / std::max(1, active_room.width);
                const double scale_y =
                    static_cast<double>(canvas.logical_height()) / std::max(1, active_room.height);
                assets.view(0, 0, scale_x, scale_y, 0, 0);
            }
            auto draw_phase_start = profile_tick_timing ? ProfileClock::now() : ProfileClock::time_point{};
            if (profile_tick_timing)
                last_draw_phases_ms[0] =
                    std::chrono::duration<double, std::milli>(draw_phase_start - draw_start).count();
            auto &room = rooms.at(static_cast<std::size_t>(current_room));
            extra_draw_indices_.clear();
            for (std::size_t idx = 0; idx < snapshot.size(); ++idx) {
                const auto &i = snapshot[idx];
                const bool fv = i->alive && !i->deactivated && number(i->v_visible) != 0;
                i->frame_visible = fv;
                if (fv && i->object >= 0 && static_cast<std::size_t>(i->object) < objects.size() &&
                    objects[static_cast<std::size_t>(i->object)].has_extra_draw_events)
                    extra_draw_indices_.push_back(static_cast<std::uint32_t>(idx));
            }
            const bool any_extra_draw = !extra_draw_indices_.empty();
            allocation_stage = "pre-draw events";
            if (any_extra_draw) run_extra_draw_event(snapshot, event_draw_pre);
            if (app_surface_id != 0 && surfaces.contains(app_surface_id)) {
                surface_target = app_surface_id;
                bind_gpu_target(surfaces.at(app_surface_id));
                surfaces.at(app_surface_id).clear(clear_color);
            }
            allocation_stage = "draw begin events";
            if (any_extra_draw) run_extra_draw_event(snapshot, event_draw_begin);
            for (auto &layer : room.layers) {
                layer.x += layer.hspeed;
                layer.y += layer.vspeed;
            }
            if (profile_tick_timing) {
                const auto now = ProfileClock::now();
                last_draw_phases_ms[1] =
                    std::chrono::duration<double, std::milli>(now - draw_phase_start).count();
                draw_phase_start = now;
            }
            allocation_stage = "background and tile drawing";
            auto &bg_canvas = (surface_target != 0 && surfaces.contains(surface_target))
                                  ? surfaces.at(surface_target)
                                  : canvas;
            for (const auto &b : room.backgrounds)
                if (!b.foreground)
                    assets.draw_background(bg_canvas, b.id, b.x, b.y);
            double view_x = 0, view_y = 0, view_w = room.width, view_h = room.height;
            refresh_dv_cache();
            if (s_dv_en && value_number(*s_dv_en) != 0 && s_dv_vis && value_number(*s_dv_vis) != 0) {
                if (s_dv_x) view_x = value_number(*s_dv_x);
                if (s_dv_y) view_y = value_number(*s_dv_y);
                if (s_dv_w) view_w = value_number(*s_dv_w);
                if (s_dv_h) view_h = value_number(*s_dv_h);
            }
            const bool view_active = (&bg_canvas == &canvas) && (surface_target == 0 || surface_target == app_surface_id) && view_w > 0 && view_h > 0;
            struct DrawLayerInfo {
                float x = 0, y = 0;
                bool visible = true;
            };
            static std::vector<DrawLayerInfo> draw_layers;
            draw_layers.resize(room.layers.size());
            for (std::size_t li = 0; li < room.layers.size(); ++li) {
                const auto &layer = room.layers[li];
                draw_layers[li].x = static_cast<float>(layer.x - layer.origin_x);
                draw_layers[li].y = static_cast<float>(layer.y - layer.origin_y);
                draw_layers[li].visible = layer.visible;
            }
            const float view_x0 = static_cast<float>(view_x), view_y0 = static_cast<float>(view_y);
            const float view_x1 = static_cast<float>(view_x + view_w);
            const float view_y1 = static_cast<float>(view_y + view_h);
            auto draw_tile = [&](const Tile &t) {
                if (!t.visible)
                    return;
                const auto layer_id = t.layer_id < 0 ? t.id : t.layer_id;
                if (!hidden_tile_layers.empty() && hidden_tile_layers.contains(layer_id))
                    return;
                if (t.layer_cache_version != room.layer_layout_version ||
                    t.layer_global_cache_version != tile_layer_global_version) {
                    const auto found = room.layer_indices.find(t.layer_id);
                    t.layer_cache_index = found == room.layer_indices.end()
                                              ? -1
                                              : static_cast<std::int32_t>(found->second);
                    double ox = 0, oy = 0;
                    if (!tile_layer_offsets.empty()) {
                        const auto offset = tile_layer_offsets.find(layer_id);
                        if (offset != tile_layer_offsets.end()) {
                            ox = offset->second.first;
                            oy = offset->second.second;
                        }
                    }
                    t.cache_x = static_cast<float>(t.x + ox);
                    t.cache_y = static_cast<float>(t.y + oy);
                    t.cache_w = static_cast<float>(t.sx * static_cast<double>(t.width));
                    t.cache_h = static_cast<float>(t.sy * static_cast<double>(t.height));
                    t.layer_cache_version = room.layer_layout_version;
                    t.layer_global_cache_version = tile_layer_global_version;
                }
                float layer_x = 0, layer_y = 0;
                if (t.layer_cache_index >= 0) {
                    const auto &info = draw_layers[static_cast<std::size_t>(t.layer_cache_index)];
                    if (!info.visible)
                        return;
                    layer_x = info.x;
                    layer_y = info.y;
                }
                const float x0 = t.cache_x + layer_x;
                const float y0 = t.cache_y + layer_y;
                if (view_active) {
                    const float x1 = x0 + t.cache_w;
                    const float y1 = y0 + t.cache_h;
                    const float min_x = x0 < x1 ? x0 : x1;
                    const float max_x = x0 < x1 ? x1 : x0;
                    const float min_y = y0 < y1 ? y0 : y1;
                    const float max_y = y0 < y1 ? y1 : y0;
                    if (max_x < view_x0 || min_x > view_x1 || max_y < view_y0 || min_y > view_y1)
                        return;
                }
                int source_x = t.source_x, source_y = t.source_y;
                if (t.modern_tileset) {
                    const auto elapsed_us = static_cast<std::uint64_t>(
                        std::max(0.0, value_number(engine["current_time"])) * 1000.0);
                    const auto source = assets.background_tile_source(t.id, t.tileset_index, elapsed_us);
                    if (!source)
                        return;
                    source_x = source->x;
                    source_y = source->y;
                }
                if (t.sprite_tile) {
                    assets.draw_sprite_part(bg_canvas, t.id, 0, source_x, source_y, t.width, t.height,
                                            static_cast<double>(x0), static_cast<double>(y0), t.sx, t.sy,
                                            t.color & 0xffffffU, static_cast<double>(t.color >> 24) / 255.0);
                } else {
#if REGML_DSI
                    assets.draw_tile_dsi_cached(bg_canvas, t.dsi_cache, t.id, source_x, source_y,
                                                t.width, t.height, x0, y0, t.sx, t.sy,
                                                t.color, t.transform);
#else
                    assets.draw_tile(bg_canvas, t.id, source_x, source_y, t.width, t.height,
                                     static_cast<double>(x0), static_cast<double>(y0), t.sx, t.sy,
                                     t.color, t.transform);
#endif
                }
            };
            std::size_t layer_visual_count = 0;
            for (const auto &layer : room.layers)
                if (layer.visible)
                    layer_visual_count += layer.sprites.size() + layer.backgrounds.size();
            layer_visuals.clear();
            if (layer_visual_count > 0) {
                layer_visuals.reserve(layer_visual_count);
            std::size_t layer_visual_order = 0;
            for (std::size_t layer_index = 0; layer_index < room.layers.size(); ++layer_index) {
                const auto &layer = room.layers[layer_index];
                if (!layer.visible)
                    continue;
                for (std::size_t element_index = 0; element_index < layer.sprites.size(); ++element_index) {
                    const auto &sprite = layer.sprites[element_index];
                    layer_visuals.push_back({static_cast<double>(layer.depth), layer_index, element_index,
                                             layer_visual_order++, layer.id, sprite.id, false});
                }
                for (std::size_t element_index = 0; element_index < layer.backgrounds.size();
                     ++element_index) {
                    const auto &background = layer.backgrounds[element_index];
                    layer_visuals.push_back({background.foreground ? std::numeric_limits<double>::lowest()
                                                                   : static_cast<double>(layer.depth),
                                             layer_index, element_index, layer_visual_order++, layer.id,
                                             background.id, true});
                }
            }
            if (layer_visuals.size() > 1)
                std::sort(layer_visuals.begin(), layer_visuals.end(), [](const auto &left, const auto &right) {
                    return left.depth != right.depth ? left.depth > right.depth : left.order < right.order;
                });
            }
            particle_visuals.clear();
            if (!particle_systems.empty()) {
                particle_visuals.reserve(particle_systems.size());
                std::size_t particle_visual_order = 0;
                for (const auto &[id, system] : particle_systems)
                    if (system.automatic_draw)
                        particle_visuals.push_back(
                            {static_cast<double>(system.depth), id, particle_visual_order++});
                if (particle_visuals.size() > 1)
                    std::sort(
                        particle_visuals.begin(), particle_visuals.end(), [](const auto &left, const auto &right) {
                            return left.depth != right.depth ? left.depth > right.depth : left.order < right.order;
                        });
            }
            if (profile_tick_timing) {
                const auto now = ProfileClock::now();
                last_draw_phases_ms[2] =
                    std::chrono::duration<double, std::milli>(now - draw_phase_start).count();
                draw_phase_start = now;
            }
            auto draw_layer_visual = [&](const LayerVisualEntry &entry) {
                std::size_t layer_index = entry.layer_index;
                if (layer_index >= room.layers.size() || room.layers[layer_index].id != entry.layer_id) {
                    const auto found = room.layer_indices.find(entry.layer_id);
                    if (found == room.layer_indices.end())
                        return;
                    layer_index = found->second;
                }
                auto &layer = room.layers[layer_index];
                if (!layer.visible)
                    return;
                const double ox = layer.x - layer.origin_x, oy = layer.y - layer.origin_y;
                if (entry.background) {
                    LayerBackground *background = nullptr;
                    if (entry.element_index < layer.backgrounds.size() &&
                        layer.backgrounds[entry.element_index].id == entry.element_id) {
                        background = &layer.backgrounds[entry.element_index];
                    } else {
                        const auto found = std::find_if(
                            layer.backgrounds.begin(), layer.backgrounds.end(),
                            [&](const LayerBackground &item) { return item.id == entry.element_id; });
                        if (found != layer.backgrounds.end())
                            background = &*found;
                    }
                    if (!background || !background->visible || !assets.sprite_exists(background->sprite))
                        return;
                    const auto &sprite = assets.sprite(background->sprite);
                    if (sprite.width <= 0 || sprite.height <= 0)
                        return;
                    double sx = background->sx, sy = background->sy;
                    if (background->stretch) {
                        sx *= static_cast<double>(room.width) / sprite.width;
                        sy *= static_cast<double>(room.height) / sprite.height;
                    }
                    const double step_x = sprite.width * sx, step_y = sprite.height * sy;
                    if (!std::isfinite(step_x) || !std::isfinite(step_y) || step_x == 0 || step_y == 0)
                        return;
                    const double stride_x = std::fabs(step_x), stride_y = std::fabs(step_y);
                    double x = ox, y = oy;
                    if (background->htiled)
                        x -= std::ceil(std::max(x, 0.0) / stride_x) * stride_x;
                    if (background->vtiled)
                        y -= std::ceil(std::max(y, 0.0) / stride_y) * stride_y;
                    const auto tile_count = [](double extent, double origin, double stride) {
                        const double count = std::ceil(std::max(0.0, extent - origin) / stride);
                        if (!std::isfinite(count) || count >= 256)
                            return 256;
                        return std::clamp(static_cast<int>(count), 1, 256);
                    };
                    const int columns = background->htiled ? tile_count(room.width, x, stride_x) : 1;
                    const int rows = background->vtiled ? tile_count(room.height, y, stride_y) : 1;
                    const auto tint = background->color & 0xffffffU;
                    const double alpha = static_cast<double>(background->color >> 24) / 255.0;
                    for (int row = 0; row < rows && row * columns < 4096; ++row)
                        for (int column = 0; column < columns && row * columns + column < 4096; ++column)
                            assets.draw_sprite(bg_canvas, background->sprite, background->frame,
                                               x + column * stride_x, y + row * stride_y, sx, sy, 0, tint,
                                               alpha);
                    const double frame_count = static_cast<double>(sprite.frames.size());
                    if (frame_count > 0) {
                        const double fps = value_number(engine.at("room_speed"));
                        const double advance =
                            background->speed_type == 0 ? background->speed / fps : background->speed;
                        background->frame = std::fmod(
                            std::fmod(background->frame + advance, frame_count) + frame_count, frame_count);
                    }
                    return;
                }
                LayerSprite *sprite_entry = nullptr;
                if (entry.element_index < layer.sprites.size() &&
                    layer.sprites[entry.element_index].id == entry.element_id) {
                    sprite_entry = &layer.sprites[entry.element_index];
                } else {
                    const auto found =
                        std::find_if(layer.sprites.begin(), layer.sprites.end(),
                                     [&](const LayerSprite &item) { return item.id == entry.element_id; });
                    if (found != layer.sprites.end())
                        sprite_entry = &*found;
                }
                if (!sprite_entry || !assets.sprite_exists(sprite_entry->sprite))
                    return;
                auto &sprite = *sprite_entry;
                assets.draw_sprite(bg_canvas, sprite.sprite, sprite.frame, sprite.x + ox, sprite.y + oy,
                                   sprite.sx, sprite.sy, sprite.rotation, sprite.color & 0xffffffU,
                                   static_cast<double>(sprite.color >> 24) / 255.0);
                const double frame_count = static_cast<double>(assets.sprite(sprite.sprite).frames.size());
                if (frame_count > 0 && sprite.speed != 0) {
                    const double fps = value_number(engine.at("room_speed"));
                    const double advance = sprite.speed_type == 0 ? sprite.speed / fps : sprite.speed;
                    sprite.frame =
                        std::fmod(std::fmod(sprite.frame + advance, frame_count) + frame_count, frame_count);
                }
            };
            auto run_layer_script = [&](const Value &script, const InstancePtr &context) {
                if (value_holds<std::monostate>(script))
                    return;
                const auto old_event_type = engine.find("event_type");
                const auto old_event_number = engine.find("event_number");
                const std::optional<Value> saved_event_type =
                    old_event_type == engine.end() ? std::nullopt
                                                   : std::optional<Value>{old_event_type->second};
                const std::optional<Value> saved_event_number =
                    old_event_number == engine.end() ? std::nullopt
                                                     : std::optional<Value>{old_event_number->second};
                engine["event_type"] = std::int32_t{8};
                engine["event_number"] = std::int32_t{0};
                if (const auto callable = value_get_if<CallablePtr>(&script);
                    callable && *callable && (*callable)->invoke)
                    (*callable)->invoke(std::span<const Value>{},
                                        context ? std::optional<int>{context->id} : std::nullopt);
                else if (const auto function = value_get_if<FunctionReference>(&script))
                    invoke_function(function->symbol_id, std::span<const Value>{}, context, {});
                if (saved_event_type)
                    engine["event_type"] = *saved_event_type;
                else
                    engine.erase("event_type");
                if (saved_event_number)
                    engine["event_number"] = *saved_event_number;
                else
                    engine.erase("event_number");
            };
            std::size_t tile = 0;
            std::size_t layer_visual = 0;
            std::size_t particle_visual = 0;
            allocation_stage = "draw-list allocation";
            auto instance_draw_depth = [&](const InstancePtr &instance) {
                                if (!instance->manual_depth && !room.layers.empty()) {
                    const int layer_id = number(instance->v_layer);
                    if (const auto layer = room.layer_indices.find(layer_id);
                        layer != room.layer_indices.end())
                        return static_cast<double>(room.layers[layer->second].depth);
                }
                return value_number(instance->v_depth);
            };
            bool rebuild_draw_order = draw_entries.size() != snapshot.size();
            bool resort_draw_order = false;
            if (!rebuild_draw_order) {
                for (auto &entry : draw_entries) {
                    if (entry.order >= snapshot.size() || entry.instance != snapshot[entry.order].get()) {
                        rebuild_draw_order = true;
                        break;
                    }
                    const auto &instance = snapshot[entry.order];
                    const double depth = instance_draw_depth(instance);
                    resort_draw_order |= entry.depth != depth || entry.manual_depth != instance->manual_depth;
                    entry.depth = depth;
                    entry.manual_depth = instance->manual_depth;
                }
            }
            if (rebuild_draw_order) {
                draw_entries.clear();
                if (draw_entries.capacity() < snapshot.size())
                    draw_entries.reserve(snapshot.size());
                for (std::size_t index = 0; index < snapshot.size(); ++index) {
                    const auto &instance = snapshot[index];
                    draw_entries.push_back(
                        {instance_draw_depth(instance), index, instance.get(), instance->manual_depth});
                }
                resort_draw_order = true;
            }
            if (resort_draw_order)
                std::sort(draw_entries.begin(), draw_entries.end(), [](const auto &a, const auto &b) {
                    if (a.depth != b.depth)
                        return a.depth > b.depth;
                    if (a.manual_depth != b.manual_depth)
                        return a.manual_depth;
                    return a.order < b.order;
                });
            if (profile_tick_timing) {
                const auto now = ProfileClock::now();
                last_draw_phases_ms[3] =
                    std::chrono::duration<double, std::milli>(now - draw_phase_start).count();
                draw_phase_start = now;
            }
            allocation_stage = "instance draw calls";
            std::array<std::uint64_t, 3> visual_kind_ticks{};
            std::uint64_t depth_visual_ticks = 0;
            auto profile_visual_call = [&](std::size_t category, auto &&draw) {
                if (!profile_tick_timing) {
                    draw();
                    return;
                }
                const auto start = ProfileClock::now();
                draw();
                visual_kind_ticks[category] +=
                    static_cast<std::uint64_t>((ProfileClock::now() - start).count());
                ++last_draw_visual_kind_calls[category];
            };
            layer_visual_times.clear();
            if (profile_tick_timing)
                layer_visual_times.reserve(layer_visuals.size());
            auto profile_layer_visual = [&](const LayerVisualEntry &entry) {
                if (!profile_tick_timing) {
                    draw_layer_visual(entry);
                    return;
                }
                const auto start = ProfileClock::now();
                draw_layer_visual(entry);
                const auto elapsed_ticks =
                    static_cast<std::uint64_t>((ProfileClock::now() - start).count());
                visual_kind_ticks[1] += elapsed_ticks;
                const double elapsed =
                    std::chrono::duration<double, std::milli>(
                        ProfileClock::duration(static_cast<ProfileClock::rep>(elapsed_ticks)))
                        .count();
                ++last_draw_visual_kind_calls[1];
                layer_visual_times.emplace_back(entry, elapsed);
            };
#if REGML_DSI
            struct DsiTileChunk {
                std::int32_t min_x_q8 = 0, max_x_q8 = 0;
                std::uint32_t begin = 0, count = 0;
            };
            struct DsiTileBand {
                std::uint32_t tile_begin = 0, tile_end = 0;
                std::uint32_t chunk_begin = 0, chunk_end = 0;
            };
            struct DsiTileBatchState {
                int room_id = -1;
                std::size_t tile_count = 0;
                std::uint32_t layer_ver = 0;
                std::uint32_t global_ver = 0;
                std::uint32_t cache_gen = 0;
                std::uint32_t evict_gen = 0;
                bool valid = false;
                std::vector<DsiStaticTileQuad> quads;
                std::vector<DsiTileChunk> chunks;
                std::vector<DsiTileBand> bands;
            };
            static DsiTileBatchState s_tile_batch;
            std::int32_t dsi_vx_q8 = 0, dsi_vy_q8 = 0, dsi_px_q8 = 0, dsi_py_q8 = 0;
            std::int32_t dsi_sx_q16 = 65536, dsi_sy_q16 = 65536;
            bool dsi_unit_scale = true;
            std::uint32_t dsi_cache_gen = 0, dsi_evict_gen = 0;
            bool use_dsi_tile_batch = false;
            const bool dsi_gpu_bg = bg_canvas.gpu_target();
            if (dsi_gpu_bg) {
                assets.get_dsi_view_params(bg_canvas, dsi_vx_q8, dsi_vy_q8, dsi_px_q8, dsi_py_q8,
                                           dsi_sx_q16, dsi_sy_q16, dsi_unit_scale,
                                           dsi_cache_gen, dsi_evict_gen);
            }
            if (dsi_gpu_bg && !room.tiles.empty() && hidden_tile_layers.empty() &&
                room.layers.empty() && tile_layer_offsets.empty()) {
                if (!s_tile_batch.valid ||
                    s_tile_batch.room_id != number(engine.at("room")) ||
                    s_tile_batch.tile_count != room.tiles.size() ||
                    s_tile_batch.layer_ver != room.layer_layout_version ||
                    s_tile_batch.global_ver != tile_layer_global_version ||
                    s_tile_batch.cache_gen != dsi_cache_gen ||
                    s_tile_batch.evict_gen != dsi_evict_gen) {
                    s_tile_batch.room_id = number(engine.at("room"));
                    s_tile_batch.tile_count = room.tiles.size();
                    s_tile_batch.layer_ver = room.layer_layout_version;
                    s_tile_batch.global_ver = tile_layer_global_version;
                    s_tile_batch.cache_gen = dsi_cache_gen;
                    s_tile_batch.evict_gen = dsi_evict_gen;
                    s_tile_batch.quads.resize(room.tiles.size());
                    bool all_ok = true;
                    for (std::size_t ti = 0; ti < room.tiles.size(); ++ti) {
                        const auto &t = room.tiles[ti];
                        auto &q = s_tile_batch.quads[ti];
                        if (!t.visible) {
                            q = DsiStaticTileQuad{};
                            continue;
                        }
                        if (t.sprite_tile || t.modern_tileset) {
                            all_ok = false;
                            break;
                        }
                        const int src_x = t.source_x;
                        const int src_y = t.source_y;
                        const float x0 = static_cast<float>(t.x);
                        const float y0 = static_cast<float>(t.y);
                        if (!assets.build_dsi_static_tile_quad(
                                bg_canvas, t.dsi_cache, t.id, src_x, src_y,
                                t.width, t.height, x0, y0, t.sx, t.sy,
                                t.color, t.transform, q)) {
                            all_ok = false;
                            break;
                        }
                    }
                    s_tile_batch.chunks.clear();
                    s_tile_batch.bands.clear();
                    if (all_ok && room.tiles.size() > 1) {
                        std::size_t rs = 0;
                        while (rs < room.tiles.size()) {
                            std::size_t re = rs + 1;
                            const double d = room.tiles[rs].depth;
                            bool all_opaque = (s_tile_batch.quads[rs].alpha8 == 255u);
                            while (re < room.tiles.size() && room.tiles[re].depth == d) {
                                all_opaque &= (s_tile_batch.quads[re].alpha8 == 255u);
                                ++re;
                            }
                            // do not reorder overlapping tiles. ruins10 doorway oh my goddddddddddddddd
                            if (all_opaque && re - rs > 1 &&
                                dsi_quads_safe_to_sort(s_tile_batch.quads.data() + rs, re - rs, true)) {
                                auto chunk_of = [](const DsiStaticTileQuad &q) -> std::int32_t {
                                    return (q.rx_q8 + (q.w_q8 >> 1)) >> 16;
                                };
                                std::sort(s_tile_batch.quads.begin() + static_cast<std::ptrdiff_t>(rs),
                                          s_tile_batch.quads.begin() + static_cast<std::ptrdiff_t>(re),
                                          [&](const DsiStaticTileQuad &a, const DsiStaticTileQuad &b) {
                                              const auto ca = chunk_of(a), cb = chunk_of(b);
                                              if (ca != cb) return ca < cb;
                                              if (a.gl_id != b.gl_id) return a.gl_id < b.gl_id;
                                              return a.tint < b.tint;
                                          });
                                const std::uint32_t c_begin = static_cast<std::uint32_t>(s_tile_batch.chunks.size());
                                std::size_t cs = rs;
                                while (cs < re) {
                                    const auto cid = chunk_of(s_tile_batch.quads[cs]);
                                    std::int32_t minx = 0x7FFFFFFF, maxx = -0x7FFFFFFF;
                                    std::size_t ce = cs;
                                    while (ce < re && chunk_of(s_tile_batch.quads[ce]) == cid) {
                                        const auto &q = s_tile_batch.quads[ce];
                                        if (q.gl_id > 0 && q.w_q8 != 0) {
                                            const std::int32_t x2 = q.rx_q8 + q.w_q8;
                                            const std::int32_t lx = q.w_q8 >= 0 ? q.rx_q8 : x2;
                                            const std::int32_t rx = q.w_q8 >= 0 ? x2 : q.rx_q8;
                                            if (lx < minx) minx = lx;
                                            if (rx > maxx) maxx = rx;
                                        }
                                        ++ce;
                                    }
                                    s_tile_batch.chunks.push_back({minx, maxx, static_cast<std::uint32_t>(cs),
                                                                   static_cast<std::uint32_t>(ce - cs)});
                                    cs = ce;
                                }
                                s_tile_batch.bands.push_back({static_cast<std::uint32_t>(rs),
                                                              static_cast<std::uint32_t>(re),
                                                              c_begin,
                                                              static_cast<std::uint32_t>(s_tile_batch.chunks.size())});
                            }
                            rs = re;
                        }
                    }
                    s_tile_batch.valid = all_ok;
                }
                use_dsi_tile_batch = s_tile_batch.valid;
            }
#endif
            auto draw_world_before = [&](double depth) {
                if (tile >= room.tiles.size() && layer_visual >= layer_visuals.size() &&
                    particle_visual >= particle_visuals.size())
                    return;
                const auto visual_start =
                    profile_tick_timing ? ProfileClock::now() : ProfileClock::time_point{};
                while ((tile < room.tiles.size() && room.tiles[tile].depth >= depth) ||
                       (layer_visual < layer_visuals.size() && layer_visuals[layer_visual].depth >= depth) ||
                       (particle_visual < particle_visuals.size() &&
                        particle_visuals[particle_visual].depth >= depth)) {
                    if (tile < room.tiles.size() && room.tiles[tile].depth >= depth &&
                        (layer_visual >= layer_visuals.size() ||
                         room.tiles[tile].depth >= layer_visuals[layer_visual].depth) &&
                        (particle_visual >= particle_visuals.size() ||
                         room.tiles[tile].depth >= particle_visuals[particle_visual].depth)) {
#if REGML_DSI
                        if (use_dsi_tile_batch) {
                            const std::size_t t_start = tile;
                            while (tile < room.tiles.size() && room.tiles[tile].depth >= depth &&
                                   (layer_visual >= layer_visuals.size() ||
                                    room.tiles[tile].depth >= layer_visuals[layer_visual].depth) &&
                                   (particle_visual >= particle_visuals.size() ||
                                    room.tiles[tile].depth >= particle_visuals[particle_visual].depth)) {
                                ++tile;
                            }
                            profile_visual_call(0, [&] {
                                if (dsi_unit_scale && !s_tile_batch.bands.empty()) {
                                    const std::int32_t vw_q8 = bg_canvas.width() << 8;
                                    const std::int32_t ox_q8 = dsi_px_q8 - dsi_vx_q8;
                                    const std::int32_t vis_x0 = -ox_q8;
                                    const std::int32_t vis_x1 = vw_q8 - ox_q8;
                                    std::size_t cur = t_start;
                                    const std::size_t end_t = tile;
                                    for (const auto &band : s_tile_batch.bands) {
                                        if (band.tile_end <= cur) continue;
                                        if (band.tile_begin >= end_t) break;
                                        if (band.tile_begin > cur) {
                                            dsi_gpu_draw_static_tile_batch(
                                                s_tile_batch.quads.data() + cur, band.tile_begin - cur,
                                                dsi_vx_q8, dsi_vy_q8, dsi_px_q8, dsi_py_q8,
                                                dsi_sx_q16, dsi_sy_q16, true);
                                        }
                                        if (band.tile_begin >= cur && band.tile_end <= end_t) {
                                            for (std::uint32_t ci = band.chunk_begin; ci < band.chunk_end; ++ci) {
                                                const auto &ch = s_tile_batch.chunks[ci];
                                                if (ch.max_x_q8 <= vis_x0 || ch.min_x_q8 >= vis_x1)
                                                    continue;
                                                dsi_gpu_draw_static_tile_batch(
                                                    s_tile_batch.quads.data() + ch.begin, ch.count,
                                                    dsi_vx_q8, dsi_vy_q8, dsi_px_q8, dsi_py_q8,
                                                    dsi_sx_q16, dsi_sy_q16, true);
                                            }
                                            cur = band.tile_end;
                                        } else {
                                            const std::size_t seg_end = std::min<std::size_t>(band.tile_end, end_t);
                                            dsi_gpu_draw_static_tile_batch(
                                                s_tile_batch.quads.data() + cur, seg_end - cur,
                                                dsi_vx_q8, dsi_vy_q8, dsi_px_q8, dsi_py_q8,
                                                dsi_sx_q16, dsi_sy_q16, true);
                                            cur = seg_end;
                                        }
                                    }
                                    if (cur < end_t) {
                                        dsi_gpu_draw_static_tile_batch(
                                            s_tile_batch.quads.data() + cur, end_t - cur,
                                            dsi_vx_q8, dsi_vy_q8, dsi_px_q8, dsi_py_q8,
                                            dsi_sx_q16, dsi_sy_q16, true);
                                    }
                                } else {
                                    dsi_gpu_draw_static_tile_batch(
                                        s_tile_batch.quads.data() + t_start, tile - t_start,
                                        dsi_vx_q8, dsi_vy_q8, dsi_px_q8, dsi_py_q8,
                                        dsi_sx_q16, dsi_sy_q16, dsi_unit_scale);
                                }
                            });
                        } else
#endif
                        {
                            profile_visual_call(0, [&] { draw_tile(room.tiles[tile++]); });
                        }
                    }
                    else if (layer_visual < layer_visuals.size() &&
                             layer_visuals[layer_visual].depth >= depth &&
                             (particle_visual >= particle_visuals.size() ||
                              layer_visuals[layer_visual].depth >= particle_visuals[particle_visual].depth))
                        profile_layer_visual(layer_visuals[layer_visual++]);
                    else {
                        const int system_id = particle_visuals[particle_visual++].system;
                        if (particle_systems.contains(system_id)) {
                            const std::array<Value, 1> draw_args{std::int32_t{system_id}};
                            profile_visual_call(2, [&] { call("part_system_drawit", draw_args, {}, {}); });
                        }
                    }
                }
                if (profile_tick_timing)
                    depth_visual_ticks +=
                        static_cast<std::uint64_t>((ProfileClock::now() - visual_start).count());
            };
#if REGML_DSI
            static std::vector<DsiStaticTileQuad> s_inst_batch;
            s_inst_batch.clear();
            auto flush_inst_batch = [&]() {
                if (!s_inst_batch.empty()) {
                    if (s_inst_batch.size() > 1) {
                        bool all_opaque = true;
                        for (const auto &iq : s_inst_batch) {
                            if (iq.alpha8 != 255u) { all_opaque = false; break; }
                        }
                        if (all_opaque && dsi_quads_safe_to_sort(s_inst_batch.data(), s_inst_batch.size(), false)) {
                            std::sort(s_inst_batch.begin(), s_inst_batch.end(),
                                      [](const DsiStaticTileQuad &a, const DsiStaticTileQuad &b) {
                                          if (a.gl_id != b.gl_id) return a.gl_id < b.gl_id;
                                          return a.tint < b.tint;
                                      });
                        }
                    }
                    dsi_gpu_draw_static_tile_batch(
                        s_inst_batch.data(), s_inst_batch.size(),
                        dsi_vx_q8, dsi_vy_q8, dsi_px_q8, dsi_py_q8,
                        dsi_sx_q16, dsi_sy_q16, dsi_unit_scale);
                    s_inst_batch.clear();
                }
            };
#endif
            draw_object_times.clear();
            if (profile_tick_timing)
                draw_object_times.reserve(draw_entries.size());
            for (auto &entry : draw_entries) {
                const auto &i = snapshot[entry.order];
                if (i->alive && !i->deactivated && i->frame_visible) {
                                        const int previous_shader = active_shader;
                    const RoomLayer *draw_layer = nullptr;
                    if (!room.layers.empty()) {
                        const auto layer_id = static_cast<int>(number(i->v_layer));
                        const auto layer = room.layer_indices.find(layer_id);
                        if (layer != room.layer_indices.end())
                            draw_layer = &room.layers[layer->second];
                    }
                    const bool apply_layer_shader = draw_layer && draw_layer->shader >= 0;
                    if (apply_layer_shader) {
                        active_shader = draw_layer->shader;
                        configure_shader(bg_canvas);
                    }
                    if (draw_layer) {
#if REGML_DSI
                        flush_inst_batch();
#endif
                        run_layer_script(draw_layer->begin_script, i);
                    }
                    if (tile < room.tiles.size() && room.tiles[tile].depth >= entry.depth ||
                        layer_visual < layer_visuals.size() && layer_visuals[layer_visual].depth >= entry.depth ||
                        particle_visual < particle_visuals.size() && particle_visuals[particle_visual].depth >= entry.depth) {
#if REGML_DSI
                        flush_inst_batch();
#endif
                        draw_world_before(entry.depth);
                    }
                    const auto object_draw_start =
                        profile_tick_timing ? ProfileClock::now() : ProfileClock::time_point{};
                    int animated_sprite = -1;
                    double old_index = 0;
                    if (objects[static_cast<std::size_t>(i->object)].draw_owner >= 0) {
#if REGML_DSI
                        flush_inst_batch();
#endif
                        allocation_stage = "instance draw event";
#if REGML_DSI
                        bool tc_replayed = false;
                        bool tc_rec = false;
                        std::uint64_t tc_key = 0;
                        if (surface_target == 0 && !apply_layer_shader &&
                            dsi_tc_compute_key(i.get(), draw_alpha, tc_key)) {
                            if (dsi_text_cache_try_replay(i->id, tc_key, bg_canvas.width(), bg_canvas.height(), &assets)) {
                                tc_replayed = true;
                            } else {
                                dsi_text_cache_begin_record(i->id, tc_key, bg_canvas.width(), bg_canvas.height());
                                tc_rec = true;
                            }
                        }
                        if (!tc_replayed) {
                            event(i, event_draw, event_draw_normal);
                            if (tc_rec) {
                                std::uint64_t post_key = 0;
                                const bool post_ok = dsi_tc_compute_key(i.get(), draw_alpha, post_key);
                                dsi_text_cache_end_record(post_ok && i->alive, post_key);
                            }
                        }

#else
                        event(i, event_draw, event_draw_normal);
#endif
                        animated_sprite = number(i->v_sprite_index);
                        old_index = value_number(i->v_image_index);
                    } else {
                        animated_sprite = number(i->v_sprite_index);
                        const bool idx_is_i32 = i->v_image_index.is_int32();
                        old_index = idx_is_i32 ? 0.0 : value_number(i->v_image_index);
                        allocation_stage = "instance auto draw_sprite";
                        if (animated_sprite >= 0) {
#if REGML_DSI
                            constexpr std::uint64_t kOneDoubleBits = 0x3FF0000000000000ULL;
                            const bool fast_int_xy = !draw_layer && i->v_x.is_int32() && i->v_y.is_int32();
                            const bool fast_ang_zero =
                                (i->v_image_angle.is_int32() && i->v_image_angle.as_int32() == 0) ||
                                (i->v_image_angle.raw_bits() == 0ULL);
                            const std::uint64_t sx_bits_fast =
                                (i->v_image_xscale.is_int32() && i->v_image_xscale.as_int32() == 1)
                                    ? kOneDoubleBits
                                    : (i->v_image_xscale.is_int32() ? 0ULL : i->v_image_xscale.raw_bits());
                            const std::uint64_t sy_bits_fast =
                                (i->v_image_yscale.is_int32() && i->v_image_yscale.as_int32() == 1)
                                    ? kOneDoubleBits
                                    : (i->v_image_yscale.is_int32() ? 0ULL : i->v_image_yscale.raw_bits());
                            const std::uint64_t alpha_bits_fast =
                                (i->v_image_alpha.is_int32() && i->v_image_alpha.as_int32() == 1)
                                    ? kOneDoubleBits
                                    : (i->v_image_alpha.is_int32() ? 0ULL : i->v_image_alpha.raw_bits());
                            const std::uint32_t fast_fidx =
                                idx_is_i32 ? static_cast<std::uint32_t>(i->v_image_index.as_int32())
                                           : (std::isfinite(old_index) && old_index >= 0.0 && old_index < 2147483648.0
                                                  ? static_cast<std::uint32_t>(old_index)
                                                  : 0xFFFFFFFFu);
                            const bool fast_idx_ok =
                                idx_is_i32 ? (i->v_image_index.as_int32() >= 0) : (fast_fidx != 0xFFFFFFFFu);
                            auto &sc = i->dsi_sp_cache;
                            const unsigned iblend = i->v_image_blend.is_int32()
                                                        ? static_cast<unsigned>(i->v_image_blend.as_int32())
                                                        : static_cast<unsigned>(uint32_number(i->v_image_blend));
                            if (dsi_gpu_bg && fast_ang_zero && sc.valid &&
                                sc.sprite_id == animated_sprite &&
                                sc.cache_gen == dsi_cache_gen &&
                                sc.evict_gen == dsi_evict_gen &&
                                sc.color == iblend &&
                                fast_idx_ok && sc.frame_idx == fast_fidx &&
                                sx_bits_fast != 0ULL && sy_bits_fast != 0ULL && alpha_bits_fast != 0ULL &&
                                sc.sx_bits == sx_bits_fast &&
                                sc.sy_bits == sy_bits_fast &&
                                sc.alpha_bits == alpha_bits_fast) {
                                DsiStaticTileQuad q;
                                q.gl_id = sc.gl_id;
                                if (fast_int_xy) {
                                    q.rx_q8 = (i->v_x.as_int32() << 8) + sc.dx_off_q8;
                                    q.ry_q8 = (i->v_y.as_int32() << 8) + sc.dy_off_q8;
                                } else {
                                    const float fx = static_cast<float>(
                                        value_number(i->v_x) + (draw_layer ? draw_layer->x - draw_layer->origin_x : 0));
                                    const float fy = static_cast<float>(
                                        value_number(i->v_y) + (draw_layer ? draw_layer->y - draw_layer->origin_y : 0));
                                    q.rx_q8 = static_cast<std::int32_t>(fx * 256.0f + (fx >= 0.0f ? 0.5f : -0.5f)) + sc.dx_off_q8;
                                    q.ry_q8 = static_cast<std::int32_t>(fy * 256.0f + (fy >= 0.0f ? 0.5f : -0.5f)) + sc.dy_off_q8;
                                }
                                q.w_q8 = sc.dw_q8;
                                q.h_q8 = sc.dh_q8;
                                q.s0_q4 = sc.s0;
                                q.t0_q4 = sc.t0;
                                q.s1_q4 = sc.s1;
                                q.t1_q4 = sc.t1;
                                q.tint = sc.tint;
                                q.alpha8 = sc.a8;
                                s_inst_batch.push_back(q);
                            } else {
                                if (idx_is_i32)
                                    old_index = static_cast<double>(i->v_image_index.as_int32());
                                const double dx = value_number(i->v_x) +
                                                  (draw_layer ? draw_layer->x - draw_layer->origin_x : 0);
                                const double dy = value_number(i->v_y) +
                                                  (draw_layer ? draw_layer->y - draw_layer->origin_y : 0);
                                const double sx = value_number(i->v_image_xscale);
                                const double sy = value_number(i->v_image_yscale);
                                const double ang = fast_ang_zero ? 0.0 : value_number(i->v_image_angle);
                                bool on_screen = true;
                                if (!(ang == 0.0 && sc.valid && sc.sprite_id == animated_sprite) &&
                                    view_active && assets.sprite_exists(animated_sprite)) {
                                    on_screen = !dsi_cull_sprite_offscreen(
                                        assets.sprite(animated_sprite), dx, dy, sx, sy, ang,
                                        view_x, view_y, view_w, view_h);
                                }
                                if (on_screen) {
                                    const double ialpha = value_number(i->v_image_alpha);
                                    flush_inst_batch();
                                    assets.draw_sprite_dsi_cached(bg_canvas, sc, animated_sprite, old_index,
                                                                  dx, dy, sx, sy, ang, iblend, ialpha);
                                }
                            }
#else
                            if (idx_is_i32)
                                old_index = static_cast<double>(i->v_image_index.as_int32());
                            const double dx = value_number(i->v_x) +
                                              (draw_layer ? draw_layer->x - draw_layer->origin_x : 0);
                            const double dy = value_number(i->v_y) +
                                              (draw_layer ? draw_layer->y - draw_layer->origin_y : 0);
                            const double sx = value_number(i->v_image_xscale);
                            const double sy = value_number(i->v_image_yscale);
                            const double ang = value_number(i->v_image_angle);
                            assets.draw_sprite(bg_canvas, animated_sprite, old_index,
                                               dx, dy, sx, sy, ang,
                                               static_cast<unsigned>(uint32_number(i->v_image_blend)),
                                               value_number(i->v_image_alpha));
#endif
                        }
                    }
                    if (animated_sprite >= 0 &&
                        !(i->v_image_speed.is_int32() && i->v_image_speed.as_int32() == 0)) {
                        const int animated_object = i->object;
                        const double image_speed = value_number(i->v_image_speed);
                        if (image_speed != 0) {
                            if (i->v_image_index.is_int32())
                                old_index = static_cast<double>(i->v_image_index.as_int32());
                        const auto frame_count = assets.sprite(animated_sprite).frames.size();
                        if (frame_count) {
                            const double count = static_cast<double>(frame_count),
                                         next_index = old_index + image_speed;
                            const bool ended =
                                (image_speed > 0 && old_index < count && next_index >= count) ||
                                (image_speed < 0 && old_index >= 0 && next_index < 0);
                            i->v_image_index = next_index;
                            if (ended)
                                event(i, 7, 7);
                            if (i->alive && i->object == animated_object &&
                                number(i->v_sprite_index) == animated_sprite &&
                                value_number(i->v_image_index) == next_index) {
                                double wrapped = next_index;
                                if (wrapped >= count)
                                    wrapped -= count;
                                else if (wrapped < 0.0)
                                    wrapped += count;
                                if (wrapped < 0.0 || wrapped >= count)
                                    wrapped = std::fmod(std::fmod(next_index, count) + count, count);
                                i->v_image_index = wrapped;
                            }
                        }
                        }
                    }
                    if (draw_layer)
                        run_layer_script(draw_layer->end_script, i);
                    if (apply_layer_shader) {
                        active_shader = previous_shader;
                        configure_shader(bg_canvas);
                    }
                    if (profile_tick_timing) {
                        const double elapsed =
                            std::chrono::duration<double, std::milli>(ProfileClock::now() - object_draw_start)
                                .count();
                        last_draw_instance_body_ms += elapsed;
                        draw_object_times[i->object] += elapsed;
                    }
                }
            }
#if REGML_DSI
            flush_inst_batch();
#endif
            auto trailing_visual_start =
                profile_tick_timing ? ProfileClock::now() : ProfileClock::time_point{};
            draw_world_before(std::numeric_limits<double>::lowest());
            while (layer_visual < layer_visuals.size())
                profile_layer_visual(layer_visuals[layer_visual++]);
            for (const auto &b : room.backgrounds)
                if (b.foreground)
                    assets.draw_background(bg_canvas, b.id, b.x, b.y);
            if (profile_tick_timing) {
                depth_visual_ticks +=
                    static_cast<std::uint64_t>((ProfileClock::now() - trailing_visual_start).count());
                for (std::size_t category = 0; category < visual_kind_ticks.size(); ++category)
                    last_draw_visual_kind_ms[category] =
                        std::chrono::duration<double, std::milli>(
                            ProfileClock::duration(static_cast<ProfileClock::rep>(visual_kind_ticks[category])))
                            .count();
                last_draw_depth_visual_ms =
                    std::chrono::duration<double, std::milli>(
                        ProfileClock::duration(static_cast<ProfileClock::rep>(depth_visual_ticks)))
                        .count();
            }
            if (profile_tick_timing && !draw_object_times.empty()) {
                auto &hotspots = cached_hotspots_;
                hotspots.assign(draw_object_times.begin(), draw_object_times.end());
                const auto hotspot_count = std::min<std::size_t>(10, hotspots.size());
                std::partial_sort(
                    hotspots.begin(), hotspots.begin() + hotspot_count, hotspots.end(),
                    [](const auto &left, const auto &right) { return left.second > right.second; });
                auto &details = cached_profile_stream_;
                details.str("");
                details.clear();
                details << std::fixed << std::setprecision(3);
                for (std::size_t index = 0; index < hotspot_count; ++index) {
                    if (index)
                        details << ';';
                    const int object_id = hotspots[index].first;
                    const std::string_view object_name =
                        object_id >= 0 && static_cast<std::size_t>(object_id) < objects.size()
                            ? std::string_view(objects[static_cast<std::size_t>(object_id)].name)
                            : std::string_view("<invalid>");
                    details << object_name << '=' << hotspots[index].second << "ms";
                }
                last_draw_object_hotspots = details.str();
            }
            if (profile_tick_timing && !layer_visual_times.empty()) {
                std::sort(layer_visual_times.begin(), layer_visual_times.end(),
                          [](const auto &left, const auto &right) { return left.second > right.second; });
                auto &details = cached_profile_stream_;
                details.str("");
                details.clear();
                details << std::fixed << std::setprecision(3);
                for (std::size_t index = 0; index < layer_visual_times.size(); ++index) {
                    if (index)
                        details << ';';
                    const auto &[entry, elapsed] = layer_visual_times[index];
                    const auto &layer = room.layers[entry.layer_index];
                    int sprite_id = -1;
                    if (entry.background) {
                        const LayerBackground *background = nullptr;
                        if (entry.element_index < layer.backgrounds.size() &&
                            layer.backgrounds[entry.element_index].id == entry.element_id)
                            background = &layer.backgrounds[entry.element_index];
                        else if (const auto found = std::find_if(
                                     layer.backgrounds.begin(), layer.backgrounds.end(),
                                     [&](const auto &item) { return item.id == entry.element_id; });
                                 found != layer.backgrounds.end())
                            background = &*found;
                        if (background)
                            sprite_id = background->sprite;
                    } else {
                        const LayerSprite *sprite = nullptr;
                        if (entry.element_index < layer.sprites.size() &&
                            layer.sprites[entry.element_index].id == entry.element_id)
                            sprite = &layer.sprites[entry.element_index];
                        else if (const auto found = std::find_if(
                                     layer.sprites.begin(), layer.sprites.end(),
                                     [&](const auto &item) { return item.id == entry.element_id; });
                                 found != layer.sprites.end())
                            sprite = &*found;
                        if (sprite)
                            sprite_id = sprite->sprite;
                    }
                    details << "layer" << entry.layer_id << ':'
                            << (entry.background ? "background" : "sprite") << entry.element_id;
                    if (sprite_id >= 0 && assets.sprite_exists(sprite_id)) {
                        const auto &sprite = assets.sprite(sprite_id);
                        details << "[" << sprite.name << ':' << sprite.width << 'x' << sprite.height << ']';
                    }
                    details << '=' << elapsed << "ms";
                }
                last_draw_layer_hotspots = details.str();
            }
            if (profile_tick_timing) {
                const auto now = ProfileClock::now();
                last_draw_phases_ms[4] =
                    std::chrono::duration<double, std::milli>(now - draw_phase_start).count();
                draw_phase_start = now;
            }
            allocation_stage = "draw end events";
            if (any_extra_draw) run_extra_draw_event(snapshot, event_draw_end);
            if (app_surface_id != 0) {
                surface_target = 0;
                surface_target_stack.clear();
                bind_gpu_target(canvas);
                if (application_surface_draw_enabled && surfaces.contains(app_surface_id))
                    canvas.draw_surface(surfaces.at(app_surface_id), 0, 0, 1, 1, 0, 0xffffff, 1.0);
            }
            assets.view(0, 0, 1, 1, 0, 0);
            allocation_stage = "post-draw events";
            if (any_extra_draw) run_extra_draw_event(snapshot, event_draw_post);
            allocation_stage = "GUI draw begin events";
            gui_draw_active = true;
            update_gui_transform();
            if (any_extra_draw) run_extra_draw_event(snapshot, event_draw_gui_begin);
            allocation_stage = "GUI draw events";
            if (any_extra_draw) run_extra_draw_event(snapshot, event_draw_gui);
            allocation_stage = "GUI draw end events";
            if (any_extra_draw) run_extra_draw_event(snapshot, event_draw_gui_end);
            gui_draw_active = false;
            assets.view(0, 0, 1, 1, 0, 0);
#if REGML_DSI
            g_dsi_dr_ticks = dsi_timer_ticks() - dsi_dr_t0;
#endif
            if (profile_tick_timing) {
                const auto now = ProfileClock::now();
                last_draw_phases_ms[5] =
                    std::chrono::duration<double, std::milli>(now - draw_phase_start).count();
                last_draw_ms = std::chrono::duration<double, std::milli>(now - draw_start).count();
            }
            const auto instance_count_before_cleanup = instances.size();
            std::erase_if(instances, [&](const auto &i) {
                if (!i->alive) {
                    unregister_instance_store(i);
                    return true;
                }
                return false;
            });
            if (instances.size() != instance_count_before_cleanup) {
                object_instance_index_dirty = true;
                spatial_grid_built = false;
                ++store_death_epoch;
            }
            ++frame;
            oom_skip_streak = 0;
            engine["current_time"] = static_cast<double>(frame) * 1000.0 / value_number(engine["room_speed"]);
        } catch (const GameChangeRequested &) {
            return;
        } catch (const std::bad_alloc &) {
#if REGML_WII || REGML_DSI
#if REGML_DSI
            evict_program_exec_meta();
            shrink_vm_scratch(depth);
#endif
            linked.release_programs();
            assets.evict_cpu_caches();
            if (!load_chunks.empty())
            std::unordered_map<std::string, std::vector<std::uint8_t>>{}.swap(load_chunks);
#if REGML_DSI
            if (++oom_skip_streak <= 4) {
                const std::size_t oom_fr = static_cast<std::size_t>(mallinfo().fordblks);
                std::size_t oom_blk = 0;
                for (std::size_t kb = 1024; kb >= 16; kb >>= 1) {
                    if (void *tp = std::malloc(kb * 1024u)) {
                        oom_blk = kb;
                        std::free(tp);
                        break;
                    }
                }
                char oom_msg[96];
                std::snprintf(oom_msg, sizeof(oom_msg), "OOM %s f=%zu r=%d>%d s=%d fr=%zu b=%zuK\n",
                              allocation_stage, frame, current_room, pending_room, dsi_er_step, oom_fr, oom_blk);
                std::fputs(oom_msg, stdout);
                std::fflush(stdout);
                regml::dsi_perf_log_printf("%s", oom_msg);
                regml::dsi_perf_log_flush();
                return;
            }
#endif
#if REGML_WII
            report_wii_memory(allocation_stage);
#endif
#endif
            throw Error(ErrorKind::io, "out of memory during " + std::string(allocation_stage));
        } catch (const std::exception &error) {
            throw Error(ErrorKind::vm,
                        "host error during " + std::string(allocation_stage) + ": " + error.what());
        }
    }
};
GameSession::GameSession(const std::filesystem::path &path,
                         std::optional<std::uint32_t> seed,
                         const std::filesystem::path &save_directory,
                         const GamepadState &gamepad,
                         std::string_view start_room,
                         std::size_t boot_frames)
    : impl_(std::make_unique<Impl>(path, seed, save_directory, gamepad, start_room, boot_frames)) {}
GameSession::~GameSession() = default;
void GameSession::set_gamepad_state(const GamepadState &state) {
    impl_->gamepad = state;
}
void GameSession::tick(const KeyboardState &h, const KeyboardState &p) {
    impl_->tick(h, p);
    if (impl_->pending_game_change) {
        const auto path = std::move(*impl_->pending_game_change);
        const auto seed = impl_->fixed_seed;
        const auto save_directory = impl_->save_dir;
        const auto profile = impl_->profile_tick_timing;
        const auto gamepad = impl_->gamepad;
        const bool was_gpu = impl_->canvas.gpu_target();
#if REGML_WII
        if (was_gpu) {
            wii_gpu_flush();
            wii_gpu_presented();
        }
#elif REGML_GLMODERN
        if (was_gpu) {
            glmodern::gl_gpu_flush();
            glmodern::gl_gpu_presented();
        }
#elif REGML_GX2
        if (was_gpu) {
            gx2::gx2_gpu_flush();
            gx2::gx2_gpu_presented();
        }
#elif REGML_DSI
        if (was_gpu) {
            dsi_gpu_flush();
            dsi_gpu_presented();
        }
#endif
        std::unique_ptr<Impl> old;
        {
            std::lock_guard lock(audio_mutex_);
            old = std::move(impl_);
        }
        old.reset();
        auto next = std::make_unique<Impl>(path, seed, save_directory, gamepad);
        next->profile_tick_timing = profile;
        next->canvas.profile_text(profile);
#if REGML_WII || REGML_GLMODERN || REGML_GX2 || REGML_DSI
        if (was_gpu)
            next->canvas.gpu_target(true);
#else
        (void)was_gpu;
#endif
        {
            std::lock_guard lock(audio_mutex_);
            impl_ = std::move(next);
        }
    }
}
void GameSession::profile_tick(bool enabled) noexcept {
    impl_->profile_tick_timing = enabled;
    impl_->canvas.profile_text(enabled);
}
GameSession::TickProfile GameSession::take_tick_profile() noexcept {
    TickProfile profile{impl_->last_logic_ms, impl_->last_draw_ms};
    profile.draw_setup_ms = impl_->last_draw_phases_ms[0];
    profile.draw_pre_event_ms = impl_->last_draw_phases_ms[1];
    profile.draw_world_setup_ms = impl_->last_draw_phases_ms[2];
    profile.draw_list_ms = impl_->last_draw_phases_ms[3];
    profile.draw_world_ms = impl_->last_draw_phases_ms[4];
    profile.draw_finish_ms = impl_->last_draw_phases_ms[5];
    profile.draw_depth_visual_ms = impl_->last_draw_depth_visual_ms;
    profile.draw_instance_body_ms = impl_->last_draw_instance_body_ms;
    profile.draw_object_hotspots = impl_->last_draw_object_hotspots;
    profile.draw_tile_ms = impl_->last_draw_visual_kind_ms[0];
    profile.draw_layer_visual_ms = impl_->last_draw_visual_kind_ms[1];
    profile.draw_particle_ms = impl_->last_draw_visual_kind_ms[2];
    profile.draw_tile_calls = impl_->last_draw_visual_kind_calls[0];
    profile.draw_layer_visual_calls = impl_->last_draw_visual_kind_calls[1];
    profile.draw_particle_calls = impl_->last_draw_visual_kind_calls[2];
    profile.draw_layer_hotspots = impl_->last_draw_layer_hotspots;
    profile.draw_event_ms = impl_->last_draw_event_ms;
    profile.draw_builtin_ms = impl_->last_draw_builtin_ms;
    profile.draw_text_builtin_ms = impl_->last_draw_builtin_categories[0];
    profile.draw_image_builtin_ms = impl_->last_draw_builtin_categories[1];
    profile.draw_primitive_builtin_ms = impl_->last_draw_builtin_categories[2];
    profile.draw_other_builtin_ms = impl_->last_draw_builtin_categories[3];
    profile.max_draw_builtin_call_ms = impl_->max_draw_builtin_call_ms;
    profile.slowest_draw_builtin = impl_->slowest_draw_builtin;
    profile.slowest_draw_builtin_details = impl_->slowest_draw_builtin_details;
    profile.hottest_draw_code = impl_->hottest_draw_code;
    profile.hottest_draw_ms = impl_->hottest_draw_ms;
    profile.hottest_draw_insns = impl_->hottest_draw_insns;
    profile.text_ms = impl_->canvas.take_text_profile_ms();
    return profile;
}
[[gnu::section(".twl"), gnu::optimize("Os")]]
void GameSession::text_input(std::string_view text) {
    auto &kb = impl_->engine.at("keyboard_string");
    if (!kb.is_string())
        return;
    std::string typed(kb.as_string_view());
    for (const unsigned char character : text) {
        if (character == '\b') {
            if (!typed.empty()) {
                typed.pop_back();
                while (!typed.empty() && (static_cast<unsigned char>(typed.back()) & 0xc0) == 0x80)
                    typed.pop_back();
            }
        } else if (character == '\r') {
            typed.push_back('\n');
        } else if (character >= 32) {
            typed.push_back(static_cast<char>(character));
        }
        impl_->engine["keyboard_lastkey"] = static_cast<std::int32_t>(character);
    }
    kb = std::move(typed);
}
const Canvas &GameSession::canvas() const {
    return impl_->canvas;
}
Canvas &GameSession::canvas() {
    return impl_->canvas;
}
std::size_t GameSession::frames() const {
    return impl_->frame;
}
std::size_t GameSession::instructions() const {
    return impl_->instruction_count;
}
std::string GameSession::room_name() const {
    return std::string(impl_->rooms.at(static_cast<std::size_t>(impl_->current_room)).name);
}
std::string_view GameSession::vm_code_name() const {
    if (impl_->current_code < 0)
        return {};
    return impl_->package.code_name(static_cast<std::size_t>(impl_->current_code));
}
std::size_t GameSession::vm_address() const {
    return impl_->current_vm_address;
}
void GameSession::mix_audio(std::span<float> output, double playback_rate) noexcept {
    std::lock_guard lock(audio_mutex_);
    if (!impl_)
        return;
    impl_->audio.mix(output, playback_rate);
    impl_->video_player.mix_audio(output, playback_rate);
    const auto master_gain = static_cast<float>(impl_->audio_master_gain.load(std::memory_order_relaxed));
    for (auto &sample : output)
        sample = std::clamp(sample * master_gain, -1.0f, 1.0f);
}
double GameSession::speed() const {
    return value_number(impl_->engine.at("room_speed"));
}
bool GameSession::fullscreen() const {
    const auto it = impl_->engine.find("window_fullscreen");
    return it != impl_->engine.end() && value_number(it->second) != 0;
}
std::vector<GameSession::InstanceState> GameSession::instance_states() const {
    std::vector<InstanceState> result;
    for (const auto &i : impl_->instances)
        if (i->alive)
            result.push_back(
                {i->id, std::string(impl_->objects.at(static_cast<std::size_t>(i->object)).name), i->vars});
    return result;
}
#if REGML_DSI
GameAudio &GameSession::dsi_audio() noexcept {
    return impl_->audio;
}
double GameSession::dsi_audio_master_gain() const noexcept {
    return impl_->audio_master_gain.load(std::memory_order_relaxed);
}
#endif
} // namespace regml
