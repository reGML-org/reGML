#ifndef REGML_TWL
#if REGML_DSI
#define REGML_TWL __attribute__((section(".twl.text")))
#define REGML_TWL_RODATA __attribute__((section(".twl.rodata")))
#else
#define REGML_TWL
#define REGML_TWL_RODATA
#endif
#endif
    double builtin_n(std::string_view name, std::span<const Value> args, std::size_t i) {
        if (i >= args.size())
            throw Error(ErrorKind::vm, "missing built-in argument");
        const auto &argument = args[i];
        if (value_holds<std::int32_t>(argument) || value_holds<double>(argument) ||
            value_holds<bool>(argument))
            return value_number(argument);
        if (value_holds<std::monostate>(argument))
            return 0.0;
        if (value_is_string(argument)) {
            const std::string source(value_string_view(argument));
            char *end = nullptr;
            errno = 0;
            const double converted = std::strtod(source.c_str(), &end);
            while (end && *end && std::isspace(static_cast<unsigned char>(*end)))
                ++end;
            if (end == source.c_str() || !end || *end || errno == ERANGE || !std::isfinite(converted))
                throw Error(ErrorKind::vm, "cannot convert string argument " + std::to_string(i) +
                                               " to a number for " + std::string(name));
            return converted;
        }
        if (const auto structure = value_get_if<StructPtr>(&argument); structure && *structure) {
            if (const auto instance = gmrt_instance_values.find(structure->get());
                instance != gmrt_instance_values.end() && instance->second && instance->second->alive)
                return static_cast<double>(instance->second->id);
        }
        throw Error(ErrorKind::vm, "numeric argument " + std::to_string(i) + " to " + std::string(name) +
                                       " cannot convert " + value_text(argument) + " to a number");
    }
    static std::string builtin_text(std::span<const Value> args, std::size_t i) {
        if (i >= args.size())
            throw Error(ErrorKind::vm, "missing built-in argument");
        return value_text(args[i]);
    }
    static std::string_view builtin_text_view(std::span<const Value> args, std::size_t i, std::string &storage) {
        if (i >= args.size())
            throw Error(ErrorKind::vm, "missing built-in argument");
        if (value_is_string(args[i]))
            return value_string_view(args[i]);
        storage = value_text(args[i]);
        return storage;
    }
    RoomLayer *builtin_find_layer(int id) {
        if (current_room < 0 || static_cast<std::size_t>(current_room) >= rooms.size())
            return nullptr;
        auto &current = rooms[static_cast<std::size_t>(current_room)];
        const auto found = current.layer_indices.find(id);
        return found == current.layer_indices.end() ? nullptr : &current.layers[found->second];
    }
    int builtin_layer_id_argument(std::span<const Value> args, std::size_t index) {
        if (index >= args.size())
            throw Error(ErrorKind::vm, "missing built-in argument");
        if (value_is_string(args[index])) {
            const auto layer_name = value_text(args[index]);
            if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
                const auto &current = rooms[static_cast<std::size_t>(current_room)];
                const auto found =
                    std::find_if(current.layers.begin(), current.layers.end(),
                                 [&](const RoomLayer &layer) { return layer.name == layer_name; });
                if (found != current.layers.end())
                    return found->id;
            }
            return -1;
        }
        return number(args[index]);
    }
    std::pair<RoomLayer *, LayerSprite *> builtin_find_layer_sprite(int id) {
        if (current_room < 0 || static_cast<std::size_t>(current_room) >= rooms.size())
            return {};
        auto &current = rooms[static_cast<std::size_t>(current_room)];
        for (auto &layer : current.layers)
            for (auto &sprite : layer.sprites)
                if (sprite.id == id)
                    return {&layer, &sprite};
        return {};
    }
    std::pair<RoomLayer *, LayerBackground *> builtin_find_layer_background(int id) {
        if (current_room < 0 || static_cast<std::size_t>(current_room) >= rooms.size())
            return {};
        auto &current = rooms[static_cast<std::size_t>(current_room)];
        for (auto &layer : current.layers)
            for (auto &background : layer.backgrounds)
                if (background.id == id)
                    return {&layer, &background};
        return {};
    }
    std::pair<RoomLayer *, Tile *> builtin_find_layer_tile(int id) {
        if (current_room < 0 || static_cast<std::size_t>(current_room) >= rooms.size())
            return {};
        auto &current = rooms[static_cast<std::size_t>(current_room)];
        for (auto &tile : current.tiles) {
            if (tile.element_id != id)
                continue;
            RoomLayer *layer = nullptr;
            if (const auto found = current.layer_indices.find(tile.layer_id);
                found != current.layer_indices.end())
                layer = &current.layers[found->second];
            return {layer, &tile};
        }
        return {};
    }
    RoomLayer *builtin_find_tilemap_layer(int id) {
        if (current_room < 0 || static_cast<std::size_t>(current_room) >= rooms.size())
            return nullptr;
        auto &current = rooms[static_cast<std::size_t>(current_room)];
        const auto found =
            std::find_if(current.layers.begin(), current.layers.end(),
                         [&](const RoomLayer &layer) { return layer.tile_element_id == id; });
        return found == current.layers.end() ? nullptr : &*found;
    }
    static void builtin_move_layer(RoomLayer &layer, double x, double y) {
        layer.x = x;
        layer.y = y;
    }
    static std::string builtin_view_suffix(int view) { return "[" + std::to_string(view) + "]"; }
    Value builtin_view_value(std::string_view field, int view, Value fallback = std::monostate{}) {
        const auto key = std::string(field) + builtin_view_suffix(view);
        const auto found = engine.find(key);
        return found == engine.end() ? fallback : found->second;
    }
    int builtin_view_index(std::string_view name, std::span<const Value> args, std::size_t argument = 0) {
        const int view = static_cast<int>(builtin_n(name, args, argument));
        if (view < 0 || view >= 8)
            throw Error(ErrorKind::vm, "view index out of range");
        return view;
    }
    Camera &builtin_camera_for_id(int id) {
        auto &camera = cameras.try_emplace(id).first->second;
        for (int view = 0; view < 8; ++view) {
            if (number(builtin_view_value("view_camera", view, std::int32_t{view})) != id)
                continue;
            camera.x = value_number(builtin_view_value("view_xview", view));
            camera.y = value_number(builtin_view_value("view_yview", view));
            camera.width = value_number(builtin_view_value("view_wview", view));
            camera.height = value_number(builtin_view_value("view_hview", view));
            camera.border_x = value_number(builtin_view_value("view_hborder", view));
            camera.border_y = value_number(builtin_view_value("view_vborder", view));
            camera.speed_x = value_number(builtin_view_value("view_hspeed", view, -1.0));
            camera.speed_y = value_number(builtin_view_value("view_vspeed", view, -1.0));
            camera.target = static_cast<int>(value_number(builtin_view_value("view_object", view, -1.0)));
            break;
        }
        return camera;
    }
    int builtin_camera_for_view(int view) {
        const auto key = "view_camera" + builtin_view_suffix(view);
        const auto found = engine.find(key);
        const int id = found == engine.end() ? view : number(found->second);
        engine[key] = std::int32_t{id};
        (void)builtin_camera_for_id(id);
        return id;
    }
    void builtin_sync_camera_to_views(int id) {
        const auto found = cameras.find(id);
        if (found == cameras.end())
            return;
        const auto &camera = found->second;
        for (int view = 0; view < 8; ++view) {
            if (number(builtin_view_value("view_camera", view, std::int32_t{view})) != id)
                continue;
            const auto suffix = builtin_view_suffix(view);
            engine["view_xview" + suffix] = camera.x;
            engine["view_yview" + suffix] = camera.y;
            engine["view_wview" + suffix] = camera.width;
            engine["view_hview" + suffix] = camera.height;
            engine["view_hborder" + suffix] = camera.border_x;
            engine["view_vborder" + suffix] = camera.border_y;
            engine["view_hspeed" + suffix] = camera.speed_x;
            engine["view_vspeed" + suffix] = camera.speed_y;
            engine["view_object" + suffix] = std::int32_t{camera.target};
        }
    }
    static ArrayPtr builtin_make_id_array(const std::vector<int> &ids) {
        ArrayPtr result(new ArrayValue);
        result->row_lengths[0] = static_cast<std::int32_t>(ids.size());
        for (std::size_t i = 0; i < ids.size(); ++i)
            result->elements[static_cast<int>(i)] = std::int32_t{ids[i]};
        return result;
    }
    void builtin_set_velocity(const InstancePtr &self, std::string_view component, double value) {
        self->vars[std::string(component)] = value;
        const double h = value_number(self->var_at("hspeed")), v = value_number(self->var_at("vspeed"));
        self->var_ref("speed") = std::hypot(h, v);
        if (h != 0 || v != 0)
            self->var_ref("direction") = std::fmod(std::atan2(-v, h) * 180 / 3.141592653589793 + 360, 360);
    }
    Canvas &builtin_current_canvas() {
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
    unsigned builtin_average_color_arguments(std::string_view name, std::span<const Value> args, std::size_t first,
                                             std::size_t count) {
        std::array<unsigned, 3> channels{};
        for (std::size_t i = 0; i < count; ++i) {
            const unsigned color = static_cast<unsigned>(builtin_n(name, args, first + i));
            channels[0] += (color >> 16) & 255;
            channels[1] += (color >> 8) & 255;
            channels[2] += color & 255;
        }
        return ((channels[0] / count) << 16) | ((channels[1] / count) << 8) | (channels[2] / count);
    }
    void builtin_update_particles(ParticleSystemState &system) {
        std::erase_if(system.particles, [&](ParticleState &particle) {
            const auto type = particle_types.find(particle.type);
            if (type == particle_types.end() || particle.life <= 0)
                return true;
            const auto &settings = type->second;
            const double gravity_angle = settings.gravity_direction * 3.141592653589793 / 180.0;
            double vx = particle.speed * std::cos(particle.direction * 3.141592653589793 / 180.0);
            double vy = -particle.speed * std::sin(particle.direction * 3.141592653589793 / 180.0);
            vx += settings.gravity * std::cos(gravity_angle);
            vy -= settings.gravity * std::sin(gravity_angle);
            particle.speed = std::hypot(vx, vy);
            if (particle.speed > 0)
                particle.direction = std::atan2(-vy, vx) * 180.0 / 3.141592653589793;
            particle.x += vx;
            particle.y += vy;
            ++particle.age;
            if (settings.animated)
                particle.image_index += 1;
            return particle.age >= particle.life;
        });
    }
    void builtin_draw_particles(ParticleSystemState &system) {
        const auto previous_color = draw_color;
        const double previous_alpha = draw_alpha;
        for (const auto &particle : system.particles) {
            const auto type = particle_types.find(particle.type);
            if (type == particle_types.end())
                continue;
            const auto &settings = type->second;
            const double t = std::clamp(static_cast<double>(particle.age) /
                                            static_cast<double>(std::max(1, particle.life)),
                                        0.0, 1.0);
            const double alpha =
                t < 0.5 ? settings.alpha[0] + (settings.alpha[1] - settings.alpha[0]) * (t * 2)
                        : settings.alpha[1] + (settings.alpha[2] - settings.alpha[1]) * ((t - 0.5) * 2);
            const int sprite = settings.sprite;
            if (sprite >= 0 && assets.sprite_exists(sprite)) {
                const auto count = assets.sprite(sprite).frames.size();
                const double image =
                    count ? std::fmod(std::max(0.0, particle.image_index), static_cast<double>(count)) : 0;
                const double sx = particle.size * settings.scale_x;
                const double sy =
                    (settings.stretch ? std::max(0.25, particle.speed) : particle.size) * settings.scale_y;
                assets.draw_sprite(builtin_current_canvas(), sprite, image, particle.x, particle.y, sx, sy, 0,
                                   0xffffff, alpha);
            } else {
                builtin_current_canvas().color(0xffffff);
                builtin_current_canvas().alpha(alpha);
                assets.draw_circle(
                    builtin_current_canvas(), particle.x, particle.y,
                    std::max(1.0, particle.size * std::max(settings.scale_x, settings.scale_y) * 2), false);
            }
        }
        draw_color = previous_color;
        draw_alpha = previous_alpha;
        builtin_current_canvas().color(previous_color);
        builtin_current_canvas().alpha(previous_alpha);
    }
Value builtin_h_game_change(std::string_view, std::span<const Value> args, const InstancePtr &,
                                const InstancePtr &, const StructPtr &) {
#if REGML_DSI
        std::string req;
        for (const auto &a : args) {
            if (!req.empty()) req += " | ";
            req += value_text(a);
        }
        const auto q = req.find('?');
        const std::string_view head = q == std::string::npos ? std::string_view(req) : std::string_view(req).substr(0, q);
        const std::filesystem::path base = game_dir.empty() ? std::filesystem::current_path() : game_dir;
        for (const auto &p : {base / head / "data.win", base.parent_path() / head / "data.win",
                              base / "chapter1_windows/data.win", base.parent_path() / "chapter1_windows/data.win"}) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(p, ec) && !ec) {
                pending_game_change = p;
                throw GameChangeRequested{};
            }
        }
        throw Error(ErrorKind::io, "game_change package not found for " + req);
#else
        auto to_lower = [](std::string s) {
            for (char &ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return s;
        };
        auto strip_query_and_switches = [&](std::string s) {
            if (const auto q = s.find('?'); q != std::string::npos) s.erase(q);
            for (const char *tok : {" -game", " launcher", " switch"}) {
                const std::string low_s = to_lower(s);
                if (const auto pos = low_s.find(tok); pos != std::string::npos && pos > 0) s.erase(pos);
            }
            return s;
        };
        auto clean_path = [&](std::string path) {
            path = strip_query_and_switches(std::move(path));
            const auto first = path.find_first_not_of(" \t\r\n\"'");
            if (first == std::string::npos) return std::string{};
            path.erase(0, first);
            const auto last = path.find_last_not_of(" \t\r\n\"'");
            path.resize(last + 1);
            if (to_lower(path).starts_with("rom:")) path.erase(0, 4);
            if (to_lower(path).starts_with("-game")) {
                path.erase(0, 5);
                const auto start = path.find_first_not_of(" \t");
                if (start == std::string::npos) return std::string{};
                path.erase(0, start);
            }
            while (!path.empty() && (path.back() == '"' || path.back() == '\'' || path.back() == ')' ||
                                     path.back() == ',' || path.back() == ' '))
                path.pop_back();
            return path;
        };
        std::string request;
        std::vector<std::string> values;
        values.reserve(args.size());
        for (const auto &arg : args) {
            values.push_back(value_text(arg));
            if (!request.empty()) request += " | ";
            request += values.back();
        }
        std::vector<std::filesystem::path> roots;
        auto add_root = [&](std::filesystem::path r) {
            if (r.empty()) return;
            r = r.lexically_normal();
            if (std::find(roots.begin(), roots.end(), r) == roots.end()) roots.push_back(std::move(r));
        };
        auto base = game_dir.empty() ? std::filesystem::current_path() : game_dir;
        add_root(base);
        if (!base.parent_path().empty()) add_root(base.parent_path());
        if (to_lower(base.filename().string()).starts_with("chapter") && !base.parent_path().empty())
            base = base.parent_path();
        add_root(base);
        const auto norm_pkg = package_path.lexically_normal();
        std::vector<std::filesystem::path> candidates;
        auto add_candidate = [&](const std::filesystem::path &rel_or_path) {
            if (rel_or_path.empty()) return;
            auto push_norm = [&](std::filesystem::path p) {
                p = p.lexically_normal();
                if (p != norm_pkg && std::find(candidates.begin(), candidates.end(), p) == candidates.end())
                    candidates.push_back(std::move(p));
            };
            if (rel_or_path.is_absolute()) {
                push_norm(rel_or_path);
                for (const auto &r : roots) push_norm(r / rel_or_path.relative_path());
            } else {
                for (const auto &r : roots) push_norm(r / rel_or_path);
            }
        };
        std::optional<std::filesystem::path> working_directory, launch_package;
        std::optional<unsigned> chapter;
        for (const auto &value : values) {
            const std::string cleaned = clean_path(value), lower = to_lower(cleaned);
            if (const auto marker = lower.find("chapter"); marker != std::string::npos) {
                std::size_t end = cleaned.find_first_of(" \t\r\n\"'?", marker);
                if (end == std::string::npos) end = cleaned.size();
                std::string chapter_path = clean_path(cleaned.substr(marker, end - marker));
                const auto digit = chapter_path.find_first_of("0123456789");
                if (digit != std::string::npos && !chapter) chapter = static_cast<unsigned>(chapter_path[digit] - '0');
                if (!chapter_path.empty()) {
                    std::filesystem::path requested_path(chapter_path);
                    add_candidate(requested_path);
                    add_candidate(to_lower(chapter_path));
                    if (requested_path.has_extension()) working_directory = requested_path.parent_path();
                    else {
                        add_candidate(requested_path / "data.win");
                        add_candidate(requested_path / "game.win");
                        add_candidate(std::filesystem::path(to_lower(chapter_path)) / "data.win");
                        working_directory = requested_path;
                    }
                }
            } else if (!cleaned.empty() && !working_directory) working_directory = std::filesystem::path(cleaned);
            if (lower.find("-game") != std::string::npos) {
                std::string pkg = clean_path(cleaned.substr(lower.find("-game")));
                if (!pkg.empty()) {
                    if (const auto sp = pkg.find_first_of(" \t\r\n"); sp != std::string::npos) pkg.resize(sp);
                    launch_package = std::filesystem::path(pkg);
                    add_candidate(*launch_package);
                    add_candidate(to_lower(pkg));
                }
            }
        }
        if (working_directory) {
            const auto pkg_name = launch_package ? launch_package->filename() : std::filesystem::path("data.win");
            add_candidate(*working_directory / pkg_name);
            add_candidate(*working_directory / "data.win");
        }
        if (chapter) {
            const std::string num = std::to_string(*chapter);
            for (const char *prefix : {"chapter", "CHAPTER"})
                for (const char *suffix : {"_windows", "_WINDOWS", "_switch", "_mac", "_ps4", "_ps5", ""}) {
                    const std::filesystem::path dir(std::string(prefix) + num + suffix);
                    add_candidate(dir / "data.win");
                    add_candidate(dir / "game.win");
                }
        }
        std::error_code error;
        const auto target = std::find_if(candidates.begin(), candidates.end(), [&](const auto &path) {
            error.clear();
            return std::filesystem::is_regular_file(path, error) && !error;
        });
        if (target == candidates.end()) {
            std::string tried;
            for (const auto &c : candidates) {
                if (!tried.empty()) tried += ", ";
                tried += c.string();
            }
            throw Error(ErrorKind::io, "game_change package not found for " + request + " (tried: " + tried + ")");
        }
        pending_game_change = *target;
        throw GameChangeRequested{};
#endif
    }    

REGML_TWL Value builtin_h_tilemap_get_cell_at_pixel(std::string_view name, std::span<const Value> args,
                                              const InstancePtr &, const InstancePtr &, const StructPtr &) {
        auto *layer = builtin_find_tilemap_layer(static_cast<int>(builtin_n(name, args, 0)));
        if (!layer || layer->tile_width <= 0 || layer->tile_height <= 0)
            return std::int32_t{0};
        auto &offset = tile_layer_offsets[layer->id];
        const double map_x = layer->x - layer->origin_x + offset.first;
        const double map_y = layer->y - layer->origin_y + offset.second;
        const bool x_axis = name == "tilemap_get_cell_x_at_pixel";
        const double pixel = builtin_n(name, args, x_axis ? 1 : 2);
        const double map = x_axis ? map_x : map_y;
        const int tile_size = x_axis ? layer->tile_width : layer->tile_height;
        return static_cast<std::int32_t>(std::floor((pixel - map) / tile_size));
    }
    Value builtin_h_This(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (struct_self)
                    return struct_self;
                return self ? Value{static_cast<std::int32_t>(self->id)} : Value{std::int32_t{-1}};
    }
    Value builtin_h_NullObject(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::monostate{};
    }
    Value builtin_h_try_hook(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::monostate{};
    }
    Value builtin_h_NewGMLArray(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() > 32000)
                    throw Error(ErrorKind::vm, "array literal exceeds the one-dimensional array limit");
                ArrayPtr array(new ArrayValue);
                array->elements.reserve_dense(args.size());
                for (std::size_t i = 0; i < args.size(); ++i)
                    array->elements[static_cast<std::int32_t>(i)] = args[i];
                array->row_lengths[0] = static_cast<std::int32_t>(args.size());
                return array;
    }
    Value builtin_h_GML_HasOwnProperty(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() != 2 || !value_is_string(args[1]))
                    throw Error(ErrorKind::vm, "@@GML_HasOwnProperty@@ requires a value and property name");
                const auto property_name = value_string_view(args[1]);
                if (const auto structure = value_get_if<StructPtr>(&args[0]); structure && *structure) {
                    if (structure->get() == gmrt_global_value.get())
                        return gmrt_global_value->variables.contains(property_name);
                    if (const auto instance = gmrt_instance_values.find(structure->get());
                        instance != gmrt_instance_values.end())
                        return instance->second->vars.contains(property_name);
                    return (*structure)->variables.contains(property_name);
                }
                if (const auto callable = value_get_if<CallablePtr>(&args[0]); callable && *callable)
                    return (*callable)->properties &&
                           (*callable)->properties->variables.contains(property_name);
                if (const auto array = value_get_if<ArrayPtr>(&args[0]); array && *array) {
                    const auto &elements = (*array)->elements;
                    if (property_name == "length")
                        return true;
                    int index = -1;
                    const auto parsed = std::from_chars(property_name.data(),
                                                        property_name.data() + property_name.size(), index);
                    return parsed.ec == std::errc{} &&
                           parsed.ptr == property_name.data() + property_name.size() && index >= 0 &&
                           elements.contains(index);
                }
                return false;
    }
    Value builtin_h_method(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "method requires a receiver and function");
                std::uint32_t symbol_id = Instruction::no_symbol;
                CallablePtr existing_callable;
                if (const auto function = value_get_if<FunctionReference>(&args[1]))
                    symbol_id = function->symbol_id;
                else if (const auto callable = value_get_if<CallablePtr>(&args[1]); callable && *callable) {
                    existing_callable = *callable;
                    symbol_id = existing_callable->symbol_id;
                }
                if (symbol_id == Instruction::no_symbol && (!existing_callable || !existing_callable->invoke))
                    throw Error(ErrorKind::unsupported, "method requires a function or callable value");
                InstancePtr target;
                StructPtr target_struct;
                bool bound = false;
                if (const auto value = value_get_if<StructPtr>(&args[0])) {
                    target_struct = *value;
                    bound = static_cast<bool>(target_struct);
                } else if (value_holds<std::int32_t>(args[0])) {
                    const std::int32_t scope_target = value_get<std::int32_t>(args[0]);
                    if (scope_target == -16 || scope_target == -4) {
                        bound = false;
                    } else if (struct_self && scope_target == -1) {
                        target_struct = struct_self;
                        bound = true;
                    } else {
                        target = instance_for_value(args[0], self, other);
                        bound = static_cast<bool>(target);
                    }
                } else if (!value_holds<std::monostate>(args[0])) {
                    target = instance_for_value(args[0], self, other);
                    bound = static_cast<bool>(target);
                }
                auto callable = make_callable();
                callable->symbol_id = symbol_id;
                callable->bound_struct = target_struct;
                callable->bound = bound;
                if (symbol_id != Instruction::no_symbol)
                    callable->invoke = [this, symbol_id, target, target_struct](
                                           std::span<const Value> call_args, std::optional<int> other_id) {
                        InstancePtr call_other;
                        if (other_id)
                            call_other = find_alive_instance_by_id(*other_id);
                        return invoke_function(symbol_id, call_args, target, call_other, target_struct);
                    };
                else
                    callable->invoke = [existing_callable](std::span<const Value> call_args,
                                                           std::optional<int> other_id) {
                        return existing_callable->invoke(call_args, other_id);
                    };
                return callable;
    }
    Value builtin_h_NewGMLObject(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "@@NewGMLObject@@ requires a constructor");
                std::uint32_t symbol_id = Instruction::no_symbol;
                if (const auto reference = value_get_if<FunctionReference>(&args[0]))
                    symbol_id = reference->symbol_id;
                else if (const auto callable = value_get_if<CallablePtr>(&args[0]); callable && *callable)
                    symbol_id = (*callable)->symbol_id;
                if (symbol_id == Instruction::no_symbol)
                    throw Error(ErrorKind::unsupported, "@@NewGMLObject@@ requires a constructor function");
                const auto &constructor_name = linked.functions[symbol_id].name;
#if REGML_WIIU
                wiiu_load_trace(std::string("new-object symbol=") + std::to_string(symbol_id) +
                                " name=" + std::string(constructor_name));
#endif
                auto object = make_struct();
#if REGML_WIIU
                wiiu_load_trace("new-object.allocated");
#endif
                if (const auto code = code_ids.find(constructor_name); code != code_ids.end()) {
#if REGML_WIIU
                    wiiu_load_trace(std::string("new-object.execute-code=") + std::to_string(code->second));
#endif
                    object->static_parent = ensure_static_struct(code->second);
                    execute(code->second, {}, args.subspan(1), other, object);
                } else if (const auto script = heterogeneous_find(script_names, constructor_name);
                           script != script_names.end()) {
#if REGML_WIIU
                    wiiu_load_trace(std::string("new-object.execute-script=") +
                                    std::to_string(script->second));
#endif
                    object->static_parent = ensure_static_struct(script->second);
                    execute(script->second, {}, args.subspan(1), other, object);
                } else {
#if REGML_WIIU
                    wiiu_load_trace("new-object.call-fallback");
#endif
                    call(constructor_name, args.subspan(1), {}, other, object);
                }
#if REGML_WIIU
                wiiu_load_trace("new-object.complete");
#endif
                return object;
    }
    Value builtin_h_audio_destroy_stream(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::int32_t{audio.destroy_stream(static_cast<int>(n(0))) ? 1 : -1};
    }
    Value builtin_h_Other(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{other ? other->id : -1};
    }
    Value builtin_h_GetInstance(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    return std::int32_t{-1};
                auto instance = instance_for_value(args[0], self, other);
                if (!instance) {
                    if (const auto object = value_get_if<std::int32_t>(&args[0]);
                        object && *object >= 0 && static_cast<std::size_t>(*object) < objects.size())
                        instance.reset(first_target(*object, self, other));
                }
                return std::int32_t{instance ? instance->id : -1};
    }
    Value builtin_external_define(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        if (gmrt_project) return std::int32_t{-1};
        if (const auto it = heterogeneous_find(script_names, name); it != script_names.end()) return execute(it->second, self, args, other, struct_self);
        throw Error(ErrorKind::unsupported, "engine built-in pending: " + std::string(name));
    }
    Value builtin_external_call(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        if (gmrt_project) return 0.0;
        if (const auto it = heterogeneous_find(script_names, name); it != script_names.end()) return execute(it->second, self, args, other, struct_self);
        throw Error(ErrorKind::unsupported, "engine built-in pending: " + std::string(name));
    }
    Value builtin_h_script_execute(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "script_execute requires a script or function");
                if (const auto function = value_get_if<FunctionReference>(&args[0]))
                    return invoke_function(function->symbol_id, args.subspan(1), self, other, struct_self);
                if (const auto callable = value_get_if<CallablePtr>(&args[0])) {
                    if (!*callable || !(*callable)->invoke)
                        throw Error(ErrorKind::vm, "script_execute received an empty callable");
                    if (!(*callable)->bound && (*callable)->symbol_id != Instruction::no_symbol)
                        return invoke_function((*callable)->symbol_id, args.subspan(1), self, other,
                                               struct_self);
                    return (*callable)->invoke(args.subspan(1),
                                               self ? std::optional<int>{self->id} : std::nullopt);
                }
                const auto id = static_cast<std::size_t>(n(0));
                if (id >= scripts.size())
                    throw Error(ErrorKind::vm, "script ID out of range");
                return execute(scripts[id], self, args.subspan(1), other, struct_self);
    }
    Value builtin_h_call_later(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3)
                    throw Error(ErrorKind::vm, "call_later requires a period, unit and callback");
                const double period = n(0);
                const int unit = static_cast<int>(n(1));
                if (unit != 0 && unit != 1)
                    throw Error(ErrorKind::vm, "call_later received an invalid time unit");
                if (!value_holds<FunctionReference>(args[2]) &&
                    !value_holds<CallablePtr>(args[2]))
                    throw Error(ErrorKind::vm, "call_later callback must be a method or script function");
                double room_speed = 30;
                if (const auto speed = engine.find("room_speed"); speed != engine.end())
                    room_speed = value_number(speed->second);
                if (!std::isfinite(room_speed) || room_speed <= 0)
                    room_speed = 30;
                const double requested_frames =
                    unit == 1 ? std::floor(period) : std::ceil(period * room_speed);
                const auto delay = static_cast<std::size_t>(std::clamp(requested_frames, 1.0, 100'000'000.0));
                const int id = next_delayed_call++;
                delayed_calls.push_back({id, frame + delay, delay, args[2], self, other, struct_self,
                                         args.size() > 3 && value_number(args[3]) != 0});
                return std::int32_t{id};
    }
    Value builtin_h_call_cancel(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "call_cancel requires a time-source handle");
                const int id = number(args[0]);
                std::erase_if(delayed_calls, [id](const DelayedCall &timer) { return timer.id == id; });
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_system_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_particle_system++;
                particle_systems.try_emplace(id);
                return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_part_system_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return particle_systems.contains(number(args[0]));
    }
    REGML_TWL Value builtin_h_part_system_destroy_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                particle_systems.clear();
                particle_emitters.clear();
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_system_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                particle_systems.erase(id);
                std::erase_if(particle_emitters,
                              [id](const auto &entry) { return entry.second.system == id; });
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_system_update(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto update_particles = [&](ParticleSystemState &system) { builtin_update_particles(system); };
        auto draw_particles = [&](ParticleSystemState &system) { builtin_draw_particles(system); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                auto &system = particle_systems.at(id);
                if (name == "part_system_update")
                    update_particles(system);
                else if (name == "part_system_drawit")
                    draw_particles(system);
                else if (name == "part_system_depth") {
                    if (args.size() > 1)
                        system.depth = number(args[1]);
                    else
                        return std::int32_t{system.depth};
                } else if (name == "part_system_automatic_draw")
                    system.automatic_draw = value_number(args[1]) != 0;
                else
                    system.automatic_update = value_number(args[1]) != 0;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_type_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_particle_type++;
                particle_types.try_emplace(id);
                return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_part_type_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return particle_types.contains(number(args[0]));
    }
    REGML_TWL Value builtin_h_part_type_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                particle_types.erase(number(args[0]));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_type_sprite(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &type = particle_types.at(number(args[0]));
                if (name == "part_type_sprite") {
                    type.sprite = number(args[1]);
                    type.animated = value_number(args[2]) != 0;
                    type.stretch = value_number(args[3]) != 0;
                    type.random_start = value_number(args[4]) != 0;
                } else if (name == "part_type_direction") {
                    type.direction_min = n(1);
                    type.direction_max = n(2);
                } else if (name == "part_type_speed") {
                    type.speed_min = n(1);
                    type.speed_max = n(2);
                } else if (name == "part_type_life") {
                    type.life_min = std::max(1, number(args[1]));
                    type.life_max = std::max(type.life_min, number(args[2]));
                } else if (name == "part_type_size") {
                    type.size_min = n(1);
                    type.size_max = n(2);
                } else if (name == "part_type_scale") {
                    type.scale_x = n(1);
                    type.scale_y = n(2);
                } else if (name == "part_type_gravity") {
                    type.gravity = n(1);
                    type.gravity_direction = n(2);
                } else if (name == "part_type_alpha3") {
                    type.alpha = {n(1), n(2), n(3)};
                } else if (name == "part_type_blend")
                    type.additive = value_number(args[1]) != 0;
                else {
                    type.death_type = number(args[1]);
                    type.death_count = number(args[2]);
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_emitter_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int system = number(args[0]);
                if (!particle_systems.contains(system))
                    throw Error(ErrorKind::vm, "part_emitter_create received an invalid particle system");
                const int id = next_particle_emitter++;
                particle_emitters.emplace(id, ParticleEmitterState{system});
                return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_part_emitter_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int system = number(args[0]), id = number(args[1]);
                const auto emitter = particle_emitters.find(id);
                return emitter != particle_emitters.end() && emitter->second.system == system;
    }
    REGML_TWL Value builtin_h_part_emitter_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int system = number(args[0]), id = number(args[1]);
                const auto emitter = particle_emitters.find(id);
                if (emitter != particle_emitters.end() && emitter->second.system == system)
                    particle_emitters.erase(emitter);
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_emitter_destroy_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int system = number(args[0]);
                std::erase_if(particle_emitters,
                              [system](const auto &entry) { return entry.second.system == system; });
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_emitter_region(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int system = number(args[0]), id = number(args[1]);
                auto &emitter = particle_emitters.at(id);
                if (emitter.system != system)
                    throw Error(ErrorKind::vm, "particle emitter belongs to a different system");
                emitter.x_min = n(2);
                emitter.x_max = n(3);
                emitter.y_min = n(4);
                emitter.y_max = n(5);
                emitter.shape = number(args[6]);
                emitter.distribution = number(args[7]);
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_emitter_relative(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int system_id = number(args[0]), emitter_id = number(args[1]);
                auto &emitter = particle_emitters.at(emitter_id);
                if (emitter.system != system_id)
                    throw Error(ErrorKind::vm, "particle emitter belongs to a different system");
                emitter.relative = value_number(args[2]) != 0;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_part_emitter_burst(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int system_id = number(args[0]), emitter_id = number(args[1]),
                          type_id = number(args[2]);
                const int requested = number(args[3]);
                auto &emitter = particle_emitters.at(emitter_id);
                if (!particle_systems.contains(system_id) || emitter.system != system_id ||
                    !particle_types.contains(type_id))
                    throw Error(ErrorKind::vm, "particle emitter call used an invalid resource");
                if (name == "part_emitter_stream") {
                    emitter.stream_type = requested == 0 ? -1 : type_id;
                    emitter.stream_count = requested;
                } else
                    emit_particles(system_id, emitter_id, type_id, requested);
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_os_get_language(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::string("en");
    }
    Value builtin_h_clipboard_set_text(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "clipboard_set_text requires text");
#if REGML_WITH_SDL2 && !REGML_WEB
                const auto clipboard_text = value_text(args[0]);
                SDL_SetClipboardText(clipboard_text.c_str());
#endif
                return std::monostate{};
    }
    Value builtin_h_application_get_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                ArrayPtr position(new ArrayValue);
                position->row_lengths[0] = 4;
                position->elements[0] = 0;
                position->elements[1] = 0;
                position->elements[2] = this->canvas.logical_width();
                position->elements[3] = this->canvas.logical_height();
                return position;
    }
    REGML_TWL Value builtin_h_date_current_datetime(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto now = std::chrono::system_clock::now().time_since_epoch();
                return std::chrono::duration<double>(now).count() / 86400.0 + 25569.0;
    }
    REGML_TWL Value builtin_h_date_second_span(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double seconds = std::fabs(n(0) - n(1)) * 86400.0;
                return std::isfinite(seconds) ? std::floor(seconds + 1e-6) : 0.0;
    }
    REGML_TWL Value builtin_h_date_get_year(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double serial = n(0);
                if (!std::isfinite(serial) || std::fabs(serial) > 3'000'000.0)
                    return std::int32_t{0};
                const auto epoch = std::chrono::sys_days{std::chrono::year{1899} / std::chrono::December /
                                                         std::chrono::day{30}};
                const auto timestamp = epoch + std::chrono::duration<double>{serial * 86400.0};
                const auto day = std::chrono::floor<std::chrono::days>(timestamp);
                const std::chrono::year_month_day calendar{day};
                const auto seconds =
                    std::chrono::duration_cast<std::chrono::seconds>(timestamp - day).count();
                if (name == "date_get_year")
                    return static_cast<std::int32_t>(static_cast<int>(calendar.year()));
                if (name == "date_get_month")
                    return static_cast<std::int32_t>(static_cast<unsigned>(calendar.month()));
                if (name == "date_get_day")
                    return static_cast<std::int32_t>(static_cast<unsigned>(calendar.day()));
                if (name == "date_get_hour")
                    return static_cast<std::int32_t>(seconds / 3600);
                if (name == "date_get_minute")
                    return static_cast<std::int32_t>((seconds / 60) % 60);
                return static_cast<std::int32_t>(seconds % 60);
    }
    REGML_TWL Value builtin_h_os_get_region(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::string("US");
    }
    Value builtin_h_parameter_count(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{0};
    }
    Value builtin_h_parameter_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::string{};
    }
    REGML_TWL Value builtin_h_environment_get_variable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const std::string variable = text(0);
                const char *value = std::getenv(variable.c_str());
                return std::string(value ? value : "");
    }
    REGML_TWL Value builtin_h_os_get_info(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto info = make_struct();
#if REGML_DSI
                info->variables["platform"] = std::string("Nintendo DSi");
#elif defined(_WIN32)
                info->variables["platform"] = std::string("Windows");
#elif defined(__APPLE__)
                info->variables["platform"] = std::string("macOS");
#elif defined(__linux__)
                info->variables["platform"] = std::string("Linux");
#else
                info->variables["platform"] = std::string("Unknown");
#endif
                info->variables["device"] = std::string("Desktop");
                info->variables["version"] = std::string("reGML");
                info->variables["language"] = std::string("en");
                return info;
    }
    Value builtin_h_show_message(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::cerr << text(0) << '\n';
                return std::monostate{};
    }
    Value builtin_h_show_error(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto message = text(0);
                std::cerr << "Game error: " << message << '\n';
                if (args.size() > 1 && n(1) != 0)
                    throw Error(ErrorKind::vm, message);
                return std::monostate{};
    }
    Value builtin_h_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return text(0);
    }
    Value builtin_h_real(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (value_is_string(args[0])) {
                    // older runners treat an empty string like zero
                    if (text(0).empty())
                        return 0.0;
                    try {
                        return std::stod(text(0));
                    } catch (const std::exception &) {
                        throw Error(ErrorKind::vm, "real conversion requires numeric string");
                    }
                }
                return n(0);
    }
    Value builtin_h_is_method(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return !args.empty() && value_holds<CallablePtr>(args[0]) &&
                       static_cast<bool>(value_get<CallablePtr>(args[0]));
    }
    Value builtin_h_is_undefined(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "is_undefined argument missing");
                return value_holds<std::monostate>(args[0]);
    }
    Value builtin_h_is_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return value_is_string(args[0]);
    }
    Value builtin_h_is_array(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return value_holds<ArrayPtr>(args[0]);
    }
    Value builtin_h_is_struct(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return value_holds<StructPtr>(args[0]);
    }
    Value builtin_h_asset_get_index(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto requested = text(0);
                if (gmrt_project)
                    return static_cast<std::int32_t>(gmrt_project->asset_index(requested));
                for (std::size_t i = 0; i < objects.size(); ++i)
                    if (objects[i].name == requested)
                        return static_cast<std::int32_t>(i);
                for (std::size_t i = 0; i < rooms.size(); ++i)
                    if (rooms[i].name == requested)
                        return static_cast<std::int32_t>(i);
                for (std::size_t i = 0; i < assets.sprite_count(); ++i)
                    if (assets.sprite_name(static_cast<int>(i)) == requested)
                        return static_cast<std::int32_t>(i);
                if (const auto sound = audio.find_sound_id(requested))
                    return static_cast<std::int32_t>(*sound);
                return std::int32_t{-1};
    }
    Value builtin_h_asset_get_tags(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "missing built-in argument");
                std::optional<std::uint32_t> handle;
                const auto make_handle = [](std::uint32_t type, std::size_t index) {
                    return (type << 24) | (static_cast<std::uint32_t>(index) & 0x00ffffffU);
                };
                if (value_is_string(args[0])) {
                    const auto requested = text(0);
                    for (std::size_t i = 0; i < objects.size() && !handle; ++i)
                        if (objects[i].name == requested)
                            handle = make_handle(1, i);
                    for (std::size_t i = 0; i < assets.sprite_count() && !handle; ++i)
                        if (assets.sprite_name(static_cast<int>(i)) == requested)
                            handle = make_handle(2, i);
                    for (std::size_t i = 0; i < rooms.size() && !handle; ++i)
                        if (rooms[i].name == requested)
                            handle = make_handle(3, i);
                    if (const auto sound = audio.find_sound_id(requested); sound && !handle)
                        handle = make_handle(4, static_cast<std::size_t>(*sound));
                    for (const auto &[script_name, script_id] : script_names)
                        if (script_name == requested && !handle) {
                            handle = make_handle(6, static_cast<std::size_t>(script_id));
                            break;
                        }
                } else {
                    const auto raw_index = n(0);
                    if (std::isfinite(raw_index) && raw_index >= 0 && std::trunc(raw_index) == raw_index) {
                        if (args.size() > 1) {
                            const auto raw_type = n(1);
                            if (std::isfinite(raw_type) && raw_type >= 0 && raw_type <= 255 &&
                                std::trunc(raw_type) == raw_type && raw_index <= 0x00ffffff)
                                handle = make_handle(static_cast<std::uint32_t>(raw_type),
                                                     static_cast<std::size_t>(raw_index));
                        } else if (raw_index <= std::numeric_limits<std::uint32_t>::max()) {
                            handle = static_cast<std::uint32_t>(raw_index);
                        }
                    }
                }
                ArrayPtr result(new ArrayValue);
                if (handle) {
                    const auto tags = package.asset_tags(*handle);
                    result->row_lengths[0] = static_cast<std::int32_t>(tags.size());
                    for (std::size_t i = 0; i < tags.size(); ++i)
                        result->elements[static_cast<std::int32_t>(i)] = std::string(tags[i]);
                }
                return result;
    }
    Value builtin_h_script_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                if (gmrt_project)
                    return gmrt_project->asset_exists(id, 6);
                return id >= 0 && static_cast<std::size_t>(id) < scripts.size();
    }
    Value builtin_h_room_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto id = static_cast<int>(n(0));
                if (id < 0)
                    return false;
                if (name == "room_exists")
                    return static_cast<std::size_t>(id) < rooms.size() &&
                           !rooms[static_cast<std::size_t>(id)].name.empty();
                return static_cast<std::size_t>(id) < objects.size() &&
                       !objects[static_cast<std::size_t>(id)].name.empty();
    }
    Value builtin_h_object_get_sprite(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                return id >= 0 && static_cast<std::size_t>(id) < objects.size()
                           ? Value{std::int32_t{objects[static_cast<std::size_t>(id)].sprite}}
                           : Value{std::int32_t{-1}};
    }
    Value builtin_h_object_get_persistent(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                if (id < 0 || static_cast<std::size_t>(id) >= objects.size())
                    return name == "object_get_persistent" ? Value{false} : Value{std::monostate{}};
                auto &object = objects[static_cast<std::size_t>(id)];
                if (name == "object_set_persistent") {
                    if (args.size() < 2)
                        throw Error(ErrorKind::vm, "object_set_persistent requires an object and a value");
                    object.persistent = value_number(args[1]) != 0;
                    return std::monostate{};
                }
                return object.persistent;
    }
    Value builtin_h_object_get_name(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                return id >= 0 && static_cast<std::size_t>(id) < objects.size()
                           ? Value{std::string(objects[static_cast<std::size_t>(id)].name)}
                           : Value{std::string{}};
    }
    Value builtin_h_object_get_parent(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                if (id < 0 || static_cast<std::size_t>(id) >= objects.size())
                    return std::int32_t{-1};
                const int parent = objects[static_cast<std::size_t>(id)].parent;
                return std::int32_t{parent < 0 ? -100 : parent};
    }
    Value builtin_h_object_is_ancestor(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int child = number(args[0]), ancestor = number(args[1]);
                if (child < 0 || ancestor < 0 || static_cast<std::size_t>(child) >= objects.size() ||
                    static_cast<std::size_t>(ancestor) >= objects.size())
                    return false;
                int parent = objects[static_cast<std::size_t>(child)].parent;
                for (std::size_t depth = 0;
                     parent >= 0 && static_cast<std::size_t>(parent) < objects.size() &&
                     depth < objects.size();
                     ++depth) {
                    if (parent == ancestor)
                        return true;
                    parent = objects[static_cast<std::size_t>(parent)].parent;
                }
                return false;
    }
    Value builtin_h_variable_instance_get_names(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::vector<std::string> names;
                const auto append_names = [&](const auto &variables) {
                    names.reserve(variables.size());
                    for (const auto &[key, value] : variables) {
                        (void)value;
                        names.emplace_back(key);
                    }
                };
                if (name == "variable_struct_get_names") {
                    if (const auto structure = value_get_if<StructPtr>(&args[0]); structure && *structure) {
                        if (const auto instance = gmrt_instance_values.find(structure->get());
                            instance != gmrt_instance_values.end())
                            append_names(instance->second->vars);
                        else
                            append_names((*structure)->variables);
                    } else if (const auto callable = value_get_if<CallablePtr>(&args[0]);
                               callable && *callable && (*callable)->properties)
                        append_names((*callable)->properties->variables);
                } else if (value_is_string(args[0]) && value_text(args[0]) == "global") {
                    append_names(globals);
                } else if (const auto *instance = first_target_for_variable(number(args[0]), self, other)) {
                    append_names(instance->vars);
                }
                std::sort(names.begin(), names.end());
                ArrayPtr result(new ArrayValue);
                result->row_lengths[0] = static_cast<std::int32_t>(names.size());
                result->elements.reserve_dense(names.size());
                for (std::size_t i = 0; i < names.size(); ++i)
                    result->elements[static_cast<std::int32_t>(i)] = std::move(names[i]);
                return result;
    }
    Value builtin_h_tile_get_index(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                constexpr std::uint32_t index_mask = 0x7ffffU;
                constexpr std::uint32_t mirror_mask = 1U << 28;
                constexpr std::uint32_t flip_mask = 1U << 29;
                constexpr std::uint32_t rotate_mask = 1U << 30;
                auto tile = static_cast<std::uint32_t>(number(args[0]));
                if (name == "tile_get_index")
                    return static_cast<std::int32_t>(tile & index_mask);
                if (name == "tile_get_empty")
                    return (tile & index_mask) == 0;
                if (name == "tile_get_flip")
                    return (tile & flip_mask) != 0;
                if (name == "tile_get_mirror")
                    return (tile & mirror_mask) != 0;
                if (name == "tile_get_rotate")
                    return (tile & rotate_mask) != 0;
                if (name == "tile_set_index")
                    tile = (tile & ~index_mask) | (static_cast<std::uint32_t>(number(args[1])) & index_mask);
                else if (name == "tile_set_empty")
                    tile &= ~index_mask;
                else {
                    const std::uint32_t mask = name == "tile_set_flip"     ? flip_mask
                                               : name == "tile_set_mirror" ? mirror_mask
                                                                           : rotate_mask;
                    if (n(1) != 0)
                        tile |= mask;
                    else
                        tile &= ~mask;
                }
                return static_cast<std::int32_t>(tile);
    }
    Value builtin_h_variable_struct_get(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2 || !value_is_string(args[1]))
                    throw Error(ErrorKind::vm, std::string(name) + " requires a struct and string name");
                const auto key = value_string_view(args[1]);
                const Value *value = nullptr;
                if (const auto structure = value_get_if<StructPtr>(&args[0]); structure && *structure) {
                    if (const auto instance = gmrt_instance_values.find(structure->get());
                        instance != gmrt_instance_values.end()) {
                        const auto found = instance->second->vars.find(key);
                        if (found != instance->second->vars.end())
                            value = &found->second;
                    } else {
                        value = find_struct_variable(structure->get(), key);
                    }
                } else if (const auto callable = value_get_if<CallablePtr>(&args[0]);
                           callable && *callable && (*callable)->properties) {
                    const auto found = (*callable)->properties->variables.find(key);
                    if (found != (*callable)->properties->variables.end())
                        value = &found->second;
                }
                if (name == "variable_struct_exists" || name == "variable_instance_exists")
                    return value != nullptr;
                return value ? *value : Value{std::monostate{}};
    }
    Value builtin_h_variable_struct_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3 || !value_is_string(args[1]))
                    throw Error(ErrorKind::vm, "variable_struct_set requires a struct, name, and value");
                const auto key = value_string_view(args[1]);
                if (const auto structure = value_get_if<StructPtr>(&args[0]); structure && *structure) {
                    (*structure)->variables[key] = args[2];
                    return std::monostate{};
                }
                if (const auto callable = value_get_if<CallablePtr>(&args[0]); callable && *callable) {
                    if (!(*callable)->properties)
                        (*callable)->properties = make_struct();
                    (*callable)->properties->variables[key] = args[2];
                    return std::monostate{};
                }
                throw Error(ErrorKind::vm, "variable_struct_set received a non-struct value");
    }
    Value builtin_h_array_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int length = number(n(0));
                if (length < 0 || length > 32000)
                    throw Error(ErrorKind::vm, "array_create length must be between 0 and 32000");
                ArrayPtr result(new ArrayValue);
                result->row_lengths[0] = length;
                result->elements.reserve_dense(static_cast<std::size_t>(length));
                const Value initial = args.size() > 1 ? args[1] : Value{std::int32_t{0}};
                for (int i = 0; i < length; ++i)
                    result->elements.emplace(i, initial);
                return result;
    }
    Value builtin_h_array_length(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto array = value_get_if<ArrayPtr>(&args[0]);
                if (!array || !*array)
                    return std::int32_t{0};
                if (const auto found = (*array)->row_lengths.find(0); found != (*array)->row_lengths.end())
                    return found->second;
                std::int32_t length = 0;
                (*array)->elements.for_each([&](std::int32_t index, const Value &) {
                    if (index >= 0 && index < 32000)
                        length = std::max<std::int32_t>(length, index + 1);
                });
                return length;
    }
    Value builtin_h_array_height_2d(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto array = value_get_if<ArrayPtr>(&args[0]);
                if (!array || !*array)
                    return std::int32_t{0};
                std::int32_t height = 0;
                for (const auto &[row, length] : (*array)->row_lengths) {
                    (void)length;
                    if (row >= 0 && row < 32000)
                        height = std::max(height, row + 1);
                }
                return height;
    }
    Value builtin_h_array_length_2d(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto array = value_get_if<ArrayPtr>(&args[0]);
                const int row = number(args[1]);
                if (!array || !*array || row < 0 || row >= 32000)
                    return std::int32_t{0};
                if (const auto found = (*array)->row_lengths.find(row); found != (*array)->row_lengths.end())
                    return found->second;
                std::int32_t length = 0;
                (*array)->elements.for_each([&](std::int32_t index, const Value &) {
                    if (index >= row * 32000 && index < (row + 1) * 32000)
                        length = std::max(length, index - row * 32000 + 1);
                });
                return length;
    }
    Value builtin_h_array_get(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "array_get requires an array and index");
                const auto array = value_get_if<ArrayPtr>(&args[0]);
                const int index = number(args[1]);
                if (!array || !*array || index < 0 || index >= 32000 * 32000)
                    return std::monostate{};
                const auto *found = (*array)->elements.find(index);
                return found ? *found : Value{std::monostate{}};
    }
    Value builtin_h_array_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3)
                    throw Error(ErrorKind::vm, "array_set requires an array, index, and value");
                const auto array = value_get_if<ArrayPtr>(&args[0]);
                const int index = number(args[1]);
                if (!array || !*array || index < 0 || index >= 32000 * 32000)
                    throw Error(ErrorKind::vm, "array_set received an invalid array or index");
                (*array)->elements[index] = args[2];
                const int row = index / 32000;
                const int col = index % 32000;
                auto &length = (*array)->row_lengths[row];
                length = std::max<std::int32_t>(length, static_cast<std::int32_t>(col + 1));
                return std::monostate{};
    }
    Value builtin_h_array_push(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "array_push requires an array and at least one value");
                auto array = value_get_if<ArrayPtr>(&args[0]);
                if (!array || !*array)
                    throw Error(ErrorKind::vm, "array_push requires an array");
                auto &elements = (*array)->elements;
                auto &length = (*array)->row_lengths[0];
                if (length == 0) {
                    elements.for_each([&](std::int32_t index, const Value &) {
                        if (index >= 0 && index < 32000)
                            length = std::max<std::int32_t>(length, index + 1);
                    });
                }
                if (args.size() - 1 > static_cast<std::size_t>(32000 - length))
                    throw Error(ErrorKind::vm, "array_push exceeds the one-dimensional array limit");
                for (std::size_t i = 1; i < args.size(); ++i)
                    elements[length++] = args[i];
                return std::monostate{};
    }
    Value builtin_h_array_pop(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "array_pop requires an array");
                auto array = value_get_if<ArrayPtr>(&args[0]);
                if (!array || !*array)
                    throw Error(ErrorKind::vm, "array_pop requires an array");
                auto &length = (*array)->row_lengths[0];
                if (length == 0)
                    (*array)->elements.for_each([&](std::int32_t index, const Value &) {
                        if (index >= 0 && index < 32000)
                            length = std::max(length, index + 1);
                    });
                if (length <= 0)
                    return std::monostate{};
                const int last = --length;
                const auto *value = (*array)->elements.find(last);
                const Value result = value ? *value : Value{std::monostate{}};
                (*array)->elements.erase(last);
                return result;
    }
    Value builtin_h_array_resize(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, std::string(name) + " requires an array");
                auto array = value_get_if<ArrayPtr>(&args[0]);
                if (!array || !*array)
                    throw Error(ErrorKind::vm, std::string(name) + " requires an array");
                auto &elements = (*array)->elements;
                auto &length = (*array)->row_lengths[0];
                if (length == 0)
                    elements.for_each([&](std::int32_t index, const Value &) {
                        if (index >= 0 && index < 32000)
                            length = std::max(length, index + 1);
                    });
                if (name == "array_resize") {
                    if (args.size() < 2)
                        throw Error(ErrorKind::vm, "array_resize requires a new length");
                    const int new_length = number(n(1));
                    if (new_length < 0 || new_length > 32000)
                        throw Error(ErrorKind::vm, "array_resize length must be between 0 and 32000");
                    if (new_length < length)
                        for (int i = new_length; i < length; ++i)
                            elements.erase(i);
                    else if (new_length > length) {
                        elements.reserve_dense(static_cast<std::size_t>(new_length));
                        for (int i = length; i < new_length; ++i)
                            elements[i] = std::int32_t{0};
                    }
                    length = new_length;
                    return std::monostate{};
                }
                if (name == "array_insert") {
                    if (args.size() < 3)
                        throw Error(ErrorKind::vm, "array_insert requires at least one value");
                    const std::int32_t raw_index = number(n(1));
                    const std::int32_t index =
                        std::max<std::int32_t>(0, raw_index < 0 ? length + raw_index : raw_index);
                    const auto insertion_count = args.size() - 2;
                    if (insertion_count > 32000 ||
                        static_cast<std::size_t>(std::max<std::int32_t>(length, index)) + insertion_count >
                            32000)
                        throw Error(ErrorKind::vm, "array_insert exceeds the one-dimensional array limit");
                    const std::int32_t old_length = length;
                    const std::int32_t new_length = std::max<std::int32_t>(old_length, index) +
                                                    static_cast<std::int32_t>(insertion_count);
                    std::vector<Value> contents(static_cast<std::size_t>(new_length), Value{std::int32_t{0}});
                    for (int destination = 0; destination < index && destination < old_length; ++destination)
                        if (const auto *value = elements.find(destination))
                            contents[static_cast<std::size_t>(destination)] = *value;
                    for (std::size_t inserted = 0; inserted < insertion_count; ++inserted)
                        contents[static_cast<std::size_t>(index) + inserted] = args[inserted + 2];
                    for (int source = index; source < old_length; ++source)
                        if (const auto *value = elements.find(source))
                            contents[static_cast<std::size_t>(source) + insertion_count] = *value;
                    for (int i = 0; i < std::max(old_length, new_length); ++i)
                        elements.erase(i);
                    elements.reserve_dense(static_cast<std::size_t>(new_length));
                    for (int i = 0; i < new_length; ++i)
                        elements[i] = std::move(contents[static_cast<std::size_t>(i)]);
                    length = new_length;
                    return std::monostate{};
                }
                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "array_sort requires a sort mode or comparator");
                std::vector<Value> contents(static_cast<std::size_t>(length), Value{std::int32_t{0}});
                bool all_strings = length != 0;
                for (int i = 0; i < length; ++i) {
                    if (const auto *value = elements.find(i)) {
                        contents[static_cast<std::size_t>(i)] = *value;
                        all_strings = all_strings && value_is_string(*value);
                    } else
                        all_strings = false;
                }
                const auto function = value_get_if<FunctionReference>(&args[1]);
                const auto callable = value_get_if<CallablePtr>(&args[1]);
                if (function || (callable && *callable)) {
                    auto compare = [&](const Value &left, const Value &right) {
                        const std::array<Value, 2> compare_args{left, right};
                        Value result;
                        if (function)
                            result =
                                invoke_function(function->symbol_id, compare_args, self, other, struct_self);
                        else if (!(*callable)->bound && (*callable)->symbol_id != Instruction::no_symbol)
                            result = invoke_function((*callable)->symbol_id, compare_args, self, other,
                                                     struct_self);
                        else if ((*callable)->invoke)
                            result = (*callable)->invoke(compare_args,
                                                         self ? std::optional<int>{self->id} : std::nullopt);
                        else if ((*callable)->symbol_id != Instruction::no_symbol)
                            result = invoke_function((*callable)->symbol_id, compare_args,
                                                     (*callable)->bound_struct ? InstancePtr{} : self, other,
                                                     (*callable)->bound_struct ? (*callable)->bound_struct
                                                                               : struct_self);
                        return value_number(result) < 0;
                    };
                    std::stable_sort(contents.begin(), contents.end(), compare);
                } else {
                    auto less = [&](const Value &left, const Value &right) {
                        if (all_strings)
                            return value_string_view(left) < value_string_view(right);
                        return value_number(left) < value_number(right);
                    };
                    std::stable_sort(contents.begin(), contents.end(), less);
                    const bool ascending = value_holds<bool>(args[1]) ? value_get<bool>(args[1])
                                                                                 : value_number(args[1]) != 0;
                    if (!ascending)
                        std::reverse(contents.begin(), contents.end());
                }
                for (int i = 0; i < length; ++i)
                    elements[i] = std::move(contents[static_cast<std::size_t>(i)]);
                return std::monostate{};
    }
    Value builtin_h_array_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() != 3)
                    throw Error(ErrorKind::vm, "array_delete requires an array, index, and count");
                auto array = value_get_if<ArrayPtr>(&args[0]);
                if (!array || !*array)
                    throw Error(ErrorKind::vm, "array_delete requires an array");
                auto &elements = (*array)->elements;
                auto &length = (*array)->row_lengths[0];
                if (length == 0)
                    elements.for_each([&](std::int32_t element_index, const Value &) {
                        if (element_index >= 0 && element_index < 32000)
                            length = std::max(length, element_index + 1);
                    });
                const int index = number(args[1]);
                const int count = number(args[2]);
                if (index < 0 || count < 0)
                    throw Error(ErrorKind::vm, "array_delete index and count must be nonnegative");
                if (index >= length || count == 0)
                    return *array;
                const int removed = static_cast<int>(std::min<std::int64_t>(count, length - index));
                const int new_length = length - removed;
                for (int destination = index; destination < new_length; ++destination) {
                    const auto *source = elements.find(destination + removed);
                    if (!source)
                        elements.erase(destination);
                    else {
                        const Value value = *source;
                        elements[destination] = value;
                    }
                }
                for (int element_index = new_length; element_index < length; ++element_index)
                    elements.erase(element_index);
                length = new_length;
                return *array;
    }
    Value builtin_h_array_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 5)
                    throw Error(ErrorKind::vm, "array_copy requires destination, destination index, source, "
                                               "source index, and length");
                auto destination = value_get_if<ArrayPtr>(&args[0]);
                const auto source = value_get_if<ArrayPtr>(&args[2]);
                if (!destination || !*destination || !source || !*source)
                    throw Error(ErrorKind::vm, "array_copy requires valid arrays");
                auto array_length = [](const ArrayPtr &array) {
                    if (const auto found = array->row_lengths.find(0); found != array->row_lengths.end())
                        return found->second;
                    std::int32_t length = 0;
                    array->elements.for_each([&](std::int32_t index, const Value &) {
                        if (index >= 0 && index < 32000)
                            length = std::max(length, index + 1);
                    });
                    return length;
                };
                auto &target = **destination;
                const auto &input = **source;
                const int destination_length = array_length(*destination);
                const int source_length = array_length(*source);
                const int raw_destination_index = number(args[1]);
                const int raw_source_index = number(args[3]);
                const int raw_count = number(args[4]);
                const long long count = raw_count < 0 ? -static_cast<long long>(raw_count) : raw_count;
                if (count == 0)
                    return std::monostate{};
                long long destination_index =
                    raw_destination_index < 0
                        ? static_cast<long long>(destination_length) + raw_destination_index
                        : raw_destination_index;
                destination_index = std::max<long long>(0, destination_index);
                const long long source_index = raw_source_index < 0
                                                   ? static_cast<long long>(source_length) + raw_source_index
                                                   : raw_source_index;
                const long long source_step = raw_count < 0 ? -1 : 1;
                const long long new_length =
                    std::max<long long>(destination_length, destination_index + count);
                if (count > 32000 || new_length > 32000)
                    throw Error(ErrorKind::vm, "array_copy exceeds the one-dimensional array limit");
                const long long last_source = source_index + (count - 1) * source_step;
                if (source_index < 0 || source_index >= source_length || last_source < 0 ||
                    last_source >= source_length)
                    throw Error(ErrorKind::vm, "array_copy source range is out of bounds");
                std::vector<Value> copied;
                copied.reserve(static_cast<std::size_t>(count));
                for (long long index = 0; index < count; ++index) {
                    const auto *value =
                        input.elements.find(static_cast<std::int32_t>(source_index + index * source_step));
                    copied.push_back(value ? *value : Value{std::int32_t{0}});
                }
                for (int index = destination_length; index < destination_index; ++index)
                    target.elements[index] = std::int32_t{0};
                for (long long index = 0; index < count; ++index)
                    target.elements[static_cast<std::int32_t>(destination_index + index)] =
                        std::move(copied[static_cast<std::size_t>(index)]);
                target.row_lengths[0] = static_cast<std::int32_t>(new_length);
                return std::monostate{};
    }
    Value builtin_h_is_real(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return !value_is_string(args[0]) && !value_holds<std::monostate>(args[0]);
    }
    Value builtin_h_string_upper(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto str = text(0);
                for (auto &c : str)
                    c = static_cast<char>(name == "string_upper"
                                              ? std::toupper(static_cast<unsigned char>(c))
                                              : std::tolower(static_cast<unsigned char>(c)));
                return str;
    }
    Value builtin_h_string_digits(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool keep_digits = name != "string_letters";
                const bool keep_letters = name != "string_digits";
                std::string result;
                const auto source = text(0);
                result.reserve(source.size());
                for (const unsigned char character : source) {
                    const bool is_digit = character >= '0' && character <= '9';
                    const bool is_letter =
                        (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z');
                    if ((keep_digits && is_digit) || (keep_letters && is_letter))
                        result.push_back(static_cast<char>(character));
                }
                return result;
    }
    Value builtin_h_string_starts_with(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return text(0).starts_with(text(1));
    }
    Value builtin_h_string_count(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto needle = text(0), source = text(1);
                if (needle.empty())
                    return 0.0;
                std::size_t count = 0, offset = 0;
                while ((offset = source.find(needle, offset)) != std::string::npos) {
                    ++count;
                    offset += needle.size();
                }
                return static_cast<double>(count);
    }
    Value builtin_h_string_trim_start(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::string result = text(0);
                if (args.size() > 1) {
                    const auto substrings = value_get_if<ArrayPtr>(&args[1]);
                    if (substrings && *substrings) {
                        std::int32_t length = 0;
                        if (const auto found = (*substrings)->row_lengths.find(0);
                            found != (*substrings)->row_lengths.end())
                            length = found->second;
                        else
                            (*substrings)->elements.for_each([&](std::int32_t index, const Value &) {
                                if (index >= 0 && index < 32000)
                                    length = std::max(length, index + 1);
                            });
                        bool removed = true;
                        while (removed) {
                            removed = false;
                            for (int i = 0; i < length; ++i) {
                                const auto *entry = (*substrings)->elements.find(i);
                                if (!entry || !value_is_string(*entry))
                                    continue;
                                const auto prefix = value_text(*entry);
                                if (!prefix.empty() && result.starts_with(prefix)) {
                                    result.erase(0, prefix.size());
                                    removed = true;
                                    break;
                                }
                            }
                        }
                        return result;
                    }
                }
                constexpr std::string_view whitespace = " \t\r\n\f\v";
                const auto first = result.find_first_not_of(whitespace);
                if (first == std::string::npos)
                    result.clear();
                else if (first != 0)
                    result.erase(0, first);
                return result;
    }
    Value builtin_h_string_format(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3)
                    throw Error(ErrorKind::vm, "string_format requires a value, width, and decimal count");
                const int width = std::clamp(static_cast<int>(n(1)), 0, 128);
                const int decimals = std::clamp(static_cast<int>(n(2)), 0, 18);
                std::ostringstream output;
                output << std::fixed << std::setprecision(decimals) << std::setw(width) << n(0);
                return output.str();
    }
    Value builtin_h_is_numeric(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (value_holds<std::int32_t>(args[0]) ||
                    value_holds<double>(args[0]) || value_holds<bool>(args[0]))
                    return true;
                const auto value = text(0);
                const auto first = value.find_first_not_of(" \t\r\n");
                if (first == std::string::npos)
                    return false;
                char *end = nullptr;
                std::strtod(value.c_str() + first, &end);
                if (!end || end == value.c_str() + first)
                    return false;
                const auto last = value.find_last_not_of(" \t\r\n");
                return end == value.c_str() + last + 1;
    }
    Value builtin_h_string_hash_to_newline(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto str = text(0);
                std::replace(str.begin(), str.end(), '#', '\n');
                return str;
    }
    Value builtin_h_string_split(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const std::string source = text(0), delimiter = text(1);
                const int max_splits = args.size() > 2 ? number(n(2)) : -1;
                ArrayPtr result(new ArrayValue);
                if (max_splits >= 0)
                    result->elements.reserve_dense(static_cast<std::size_t>(max_splits) + 1);
                int count = 0;
                std::size_t start = 0;
                while ((max_splits < 0 || count < max_splits) && !delimiter.empty()) {
                    const auto found = source.find(delimiter, start);
                    if (found == std::string::npos)
                        break;
                    result->elements[count++] = source.substr(start, found - start);
                    start = found + delimiter.size();
                }
                if (delimiter.empty()) {
                    for (std::size_t i = 0; i < source.size() && (max_splits < 0 || count < max_splits); ++i)
                        result->elements[count++] = source.substr(i, 1);
                    start = source.size();
                }
                result->elements[count++] = source.substr(start);
                result->row_lengths[0] = count;
                return result;
    }
    Value builtin_h_string_replace_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto str = text(0);
                const auto from = text(1), to = text(2);
                if (from.empty())
                    return str;
                std::size_t at = 0;
                while ((at = str.find(from, at)) != std::string::npos) {
                    str.replace(at, from.size(), to);
                    at += to.size();
                    if (str.size() > 1'048'576)
                        throw Error(ErrorKind::vm, "string replacement exceeds limit");
                    if (name == "string_replace")
                        break;
                }
                return str;
    }
    Value builtin_h_string_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto str = text(0);
                const int at = std::max(0, static_cast<int>(n(1)) - 1);
                if (static_cast<std::size_t>(at) < str.size())
                    str.erase(static_cast<std::size_t>(at), static_cast<std::size_t>(std::max(0.0, n(2))));
                return str;
    }
    Value builtin_h_string_insert(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto str = text(1);
                const auto at =
                    static_cast<std::size_t>(std::clamp(n(2) - 1, 0.0, static_cast<double>(str.size())));
                str.insert(at, text(0));
                return str;
    }
    Value builtin_h_string_repeat(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto count = std::clamp(static_cast<int>(n(1)), 0, 1'000'000);
                const auto source = text(0);
                if (source.size() * static_cast<std::size_t>(count) > 16 * 1024 * 1024)
                    throw Error(ErrorKind::vm, "string_repeat result exceeds limit");
                std::string result;
                result.reserve(source.size() * static_cast<std::size_t>(count));
                for (int i = 0; i < count; ++i)
                    result += source;
                return result;
    }
    Value builtin_h_variable_global_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return globals.contains(text(0));
    }
    Value builtin_h_variable_instance_get(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *found = first_target_for_variable(static_cast<int>(n(0)), self, other);
                if (!found)
                    return std::monostate{};
                const auto variable = found->vars.find(text(1));
                return variable == found->vars.end() ? Value{std::monostate{}} : variable->second;
    }
    Value builtin_h_variable_instance_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto *found = first_target_for_variable(static_cast<int>(n(0)), self, other);
                if (found) {
                    const auto variable_name = text(1);
                    found->var_ref(variable_name) = args[2];
                    note_instance_geometry_write(&found->vars, variable_name);
                    if (variable_name == "depth")
                        found->manual_depth = true;
                    else if (variable_name == "layer")
                        found->manual_depth = false;
                }
                return std::monostate{};
    }
    Value builtin_h_variable_global_get(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return globals.at(text(0));
    }
    Value builtin_h_variable_global_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                globals[text(0)] = args[1];
                return std::monostate{};
    }
    Value builtin_h_ds_priority_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_ds++;
                priorities[id] = {};
                return std::int32_t{id};
    }
    Value builtin_h_ds_priority_add(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                priorities.at(static_cast<int>(n(0))).push_back({args[1], n(2)});
                return std::monostate{};
    }
    Value builtin_h_ds_priority_clear(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                priorities.at(static_cast<int>(n(0))).clear();
                return std::monostate{};
    }
    Value builtin_h_ds_priority_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                priorities.erase(static_cast<int>(n(0)));
                return std::monostate{};
    }
    Value builtin_h_ds_priority_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                priorities.at(static_cast<int>(n(0))) = priorities.at(static_cast<int>(n(1)));
                return std::monostate{};
    }
    Value builtin_h_ds_priority_empty(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return priorities.at(static_cast<int>(n(0))).empty();
    }
    Value builtin_h_ds_priority_delete_min(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &queue = priorities.at(static_cast<int>(n(0)));
                if (queue.empty())
                    return std::int32_t{0};
                const auto found =
                    name == "ds_priority_delete_min"
                        ? std::min_element(
                              queue.begin(), queue.end(),
                              [](const auto &a, const auto &b) { return a.priority < b.priority; })
                        : std::max_element(queue.begin(), queue.end(), [](const auto &a, const auto &b) {
                              return a.priority < b.priority;
                          });
                Value value = found->value;
                queue.erase(found);
                return value;
    }
    Value builtin_h_ds_map_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_ds++;
                maps.try_emplace(id);
                return std::int32_t{id};
    }
    Value builtin_h_ds_map_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &map = maps.at(static_cast<int>(n(0)));
                const bool string_key = value_is_string(args[1]);
                std::string key_storage;
                const auto key_value = text_view(1, key_storage);
                const bool inserted = map.set({string_key, key_value}, args[2], name == "ds_map_add", &args[1]);
                if (name == "ds_map_add")
                    return inserted;
                return true;
    }
    Value builtin_h_ds_map_add_list(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3)
                    throw Error(ErrorKind::vm, std::string(name) + " requires a map, key, and list");
                const auto &list = lists.at(number(args[2]));
                ArrayPtr nested(new ArrayValue);
                nested->row_lengths[0] = static_cast<std::int32_t>(list.size());
                for (std::size_t index = 0; index < list.size(); ++index)
                    nested->elements[static_cast<std::int32_t>(index)] = list[index];
                auto &map = maps.at(number(args[0]));
                std::string key_storage;
                const auto key = text_view(1, key_storage);
                map.set({true, key}, nested, name == "ds_map_add_list", &args[1]);
                return std::monostate{};
    }
    Value builtin_h_ds_map_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &map = maps.at(static_cast<int>(n(0)));
                std::string key_storage;
                const DynamicMapKeyView key{value_is_string(args[1]), text_view(1, key_storage)};
                const auto *it = map.find_entry(key);
                if (name == "ds_map_exists")
                    return it != nullptr;
                return it == nullptr ? Value{std::monostate{}} : it->second.to_value();
    }
    Value builtin_h_ds_map_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                maps.erase(static_cast<int>(n(0)));
                return std::monostate{};
    }
    Value builtin_h_ds_map_clear(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                maps.at(number(args[0])).clear();
                return std::monostate{};
    }
    Value builtin_h_ds_map_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &map = maps.at(static_cast<int>(n(0)));
                std::string key_storage;
                return map.erase({value_is_string(args[1]), text_view(1, key_storage)}) != 0;
    }
    Value builtin_h_ds_map_size(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return static_cast<std::int32_t>(maps.at(static_cast<int>(n(0))).size());
    }
    Value builtin_h_ds_map_keys_to_array(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &map = maps.at(static_cast<int>(n(0)));
                std::vector<std::string> keys;
                keys.reserve(map.size());
                for (const auto &entry : map.entries) {
                    if (entry.alive)
                        keys.emplace_back(entry.prefixed_key());
                }
                std::sort(keys.begin(), keys.end());
                ArrayPtr result(new ArrayValue);
                result->row_lengths[0] = static_cast<std::int32_t>(keys.size());
                for (std::size_t i = 0; i < keys.size(); ++i) {
                    if (keys[i].starts_with("s:"))
                        result->elements[static_cast<std::int32_t>(i)] = keys[i].substr(2);
                    else {
                        try {
                            result->elements[static_cast<std::int32_t>(i)] = std::stod(keys[i].substr(2));
                        } catch (...) {
                            result->elements[static_cast<std::int32_t>(i)] = std::int32_t{0};
                        }
                    }
                }
                return result;
    }
    Value builtin_h_ds_map_find_first(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (name == "ds_map_find_next" && args.size() < 2)
                    throw Error(ErrorKind::vm, "ds_map_find_next requires a map ID and key");
                const auto &map = maps.at(static_cast<int>(n(0)));
                std::vector<std::string> keys;
                keys.reserve(map.size());
                for (const auto &entry : map.entries) {
                    if (entry.alive)
                        keys.emplace_back(entry.prefixed_key());
                }
                std::sort(keys.begin(), keys.end());
                auto key_value = [](const std::string &key) -> Value {
                    if (key.starts_with("s:"))
                        return key.substr(2);
                    try {
                        return std::stod(key.substr(2));
                    } catch (...) {
                        return std::int32_t{0};
                    }
                };
                if (name == "ds_map_find_first")
                    return keys.empty() ? Value{std::int32_t{-1}} : key_value(keys.front());
                const std::string current = (value_is_string(args[1]) ? "s:" : "n:") + text(1);
                const auto found = std::find(keys.begin(), keys.end(), current);
                return found == keys.end() || found + 1 == keys.end() ? Value{std::int32_t{-1}}
                                                                      : key_value(*(found + 1));
    }
    REGML_TWL Value builtin_h_json_encode(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &map = maps.at(static_cast<int>(n(0)));
                JsonObject object;
                object.reserve(map.size());
                for (const auto &entry : map.entries) {
                    if (!entry.alive)
                        continue;
                    const auto decoded = entry.second.to_value();
                    JsonValue serialized;
                    if (value_is_string(decoded))
                        serialized = std::string(value_string_view(decoded));
                    else if (const auto boolean = value_get_if<bool>(&decoded))
                        serialized = *boolean;
                    else if (value_holds<std::monostate>(decoded))
                        serialized = std::monostate{};
                    else if (const auto array = value_get_if<ArrayPtr>(&decoded); array && *array) {
                        JsonValue::Array values;
                        int length = 0;
                        if (const auto found = (*array)->row_lengths.find(0);
                            found != (*array)->row_lengths.end())
                            length = found->second;
                        values.reserve(static_cast<std::size_t>(std::max(0, length)));
                        for (int index = 0; index < length; ++index) {
                            const auto *element = (*array)->elements.find(index);
                            const Value item = element ? *element : Value{std::int32_t{0}};
                            if (value_is_string(item))
                                values.emplace_back(std::string(value_string_view(item)));
                            else if (const auto item_boolean = value_get_if<bool>(&item))
                                values.emplace_back(*item_boolean);
                            else if (value_holds<std::monostate>(item))
                                values.emplace_back(std::monostate{});
                            else
                                values.emplace_back(JsonNumber{value_text(item)});
                        }
                        serialized = std::move(values);
                    } else
                        serialized = JsonNumber{value_text(decoded)};
                    object.emplace_back(std::string(entry.key_view()), std::move(serialized));
                }
                return json_encode(object);
    }
    REGML_TWL Value builtin_h_json_decode(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_ds++;
                auto &map = maps[id];
                for (auto &[key, decoded] : json_decode(text(0))) {
                    Value value = std::monostate{};
                    if (const auto *string = value_get_if<std::string>(&decoded.value))
                        value = *string;
                    else if (const auto boolean = value_get_if<bool>(&decoded.value))
                        value = *boolean;
                    else if (const auto number = value_get_if<JsonNumber>(&decoded.value)) {
                        try {
                            value = std::stod(number->text);
                        } catch (...) {
                            value = number->text;
                        }
                    }
                    map.set({true, std::move(key)}, value, false);
                }
                return std::int32_t{id};
    }
    Value builtin_h_ds_list_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_ds++;
                lists[id] = {};
                return std::int32_t{id};
    }
    Value builtin_h_ds_list_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_ds++;
                lists[id] = lists.at(number(args[0]));
                return std::int32_t{id};
    }
    Value builtin_h_ds_queue_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_ds++;
                (name == "ds_queue_create" ? ds_queues : ds_stacks)[id] = {};
                return std::int32_t{id};
    }
    Value builtin_h_ds_grid_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int width = number(args[0]), height = number(args[1]);
                if (width <= 0 || height <= 0 || width > 32000 || height > 32000 ||
                    static_cast<std::uint64_t>(width) * height > 1'000'000)
                    throw Error(ErrorKind::vm, "ds_grid_create dimensions are out of range");
                const int id = next_ds++;
                DataGrid grid;
                grid.width = width;
                grid.height = height;
                grid.cells.assign(static_cast<std::size_t>(width) * height, std::int32_t{0});
                ds_grids.emplace(id, std::move(grid));
                return std::int32_t{id};
    }
    Value builtin_h_ds_list_add(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &list = lists.at(static_cast<int>(n(0)));
                list.insert(list.end(), args.begin() + 1, args.end());
                return std::monostate{};
    }
    Value builtin_h_ds_list_clear(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                lists.at(static_cast<int>(n(0))).clear();
                return std::monostate{};
    }
    Value builtin_h_ds_list_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &list = lists.at(static_cast<int>(n(0)));
                const auto position = static_cast<long long>(std::floor(n(1)));
                if (name == "ds_list_delete") {
                    if (position >= 0 && static_cast<std::size_t>(position) < list.size())
                        list.erase(list.begin() + position);
                } else if (name == "ds_list_insert") {
                    if (args.size() < 3)
                        throw Error(ErrorKind::vm, "ds_list_insert requires a value");
                    const auto index =
                        static_cast<std::size_t>(std::clamp<long long>(position, 0, list.size()));
                    list.insert(list.begin() + static_cast<std::ptrdiff_t>(index), args[2]);
                } else if (args.size() >= 3 && position >= 0 &&
                           static_cast<std::size_t>(position) < list.size()) {
                    list[static_cast<std::size_t>(position)] = args[2];
                }
                return std::monostate{};
    }
    Value builtin_h_ds_list_find_index(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "ds_list_find_index requires a value");
                const auto &list = lists.at(static_cast<int>(n(0)));
                const auto &wanted = args[1];
                const auto equal = [&](const Value &value) {
                    if (value_is_string(value) && value_is_string(wanted))
                        return value_string_view(value) == value_string_view(wanted);
                    const bool value_numeric = value_holds<std::int32_t>(value) ||
                                               value_holds<double>(value) ||
                                               value_holds<bool>(value);
                    const bool wanted_numeric = value_holds<std::int32_t>(wanted) ||
                                                value_holds<double>(wanted) ||
                                                value_holds<bool>(wanted);
                    if (value_numeric && wanted_numeric)
                        return value_number(value) == value_number(wanted);
                    return value.index() == wanted.index() && value_text(value) == value_text(wanted);
                };
                const auto found = std::find_if(list.begin(), list.end(), equal);
                return found == list.end() ? Value{std::int32_t{-1}}
                                           : Value{static_cast<std::int32_t>(found - list.begin())};
    }
    Value builtin_h_ds_list_shuffle(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &list = lists.at(static_cast<int>(n(0)));
                std::shuffle(list.begin(), list.end(), random);
                return std::monostate{};
    }
    Value builtin_h_ds_list_sort(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &list = lists.at(static_cast<int>(n(0)));
                auto less = [&](const Value &left, const Value &right) {
                    const bool left_numeric = value_holds<std::int32_t>(left) ||
                                              value_holds<double>(left) ||
                                              value_holds<bool>(left);
                    const bool right_numeric = value_holds<std::int32_t>(right) ||
                                               value_holds<double>(right) ||
                                               value_holds<bool>(right);
                    if (left_numeric && right_numeric)
                        return value_number(left) < value_number(right);
                    return value_text(left) < value_text(right);
                };
                std::stable_sort(list.begin(), list.end(), less);
                if (args.size() > 1 && n(1) == 0)
                    std::reverse(list.begin(), list.end());
                return std::monostate{};
    }
    Value builtin_h_ds_list_write(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto encode_ds_value = [&](std::string &encoded, const Value &value) {
                char tag = 's';
                std::string payload;
                if (value_holds<std::monostate>(value)) {
                    tag = 'u';
                } else if (const auto integer = value_get_if<std::int32_t>(&value)) {
                    tag = 'i';
                    payload = std::to_string(*integer);
                } else if (const auto real = value_get_if<double>(&value)) {
                    tag = 'd';
                    std::ostringstream number_text;
                    number_text.precision(std::numeric_limits<double>::max_digits10);
                    number_text << *real;
                    payload = number_text.str();
                } else if (const auto boolean = value_get_if<bool>(&value)) {
                    tag = 'b';
                    payload = *boolean ? "1" : "0";
                } else
                    payload = value_text(value);
                encoded += tag + std::to_string(payload.size()) + ":" + payload;
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &list = lists.at(static_cast<int>(n(0)));
                std::string encoded = "RGML1:" + std::to_string(list.size()) + ":";
                for (const auto &value : list)
                    encode_ds_value(encoded, value);
                return encoded;
    }
    Value builtin_h_ds_list_read(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto decode_ds_values = [](const std::string &serialized, std::size_t cursor, std::size_t count,
                                       std::vector<Value> &out) {
                out.reserve(count);
                for (std::size_t i = 0; i < count && cursor < serialized.size(); ++i) {
                    const char tag = serialized[cursor++];
                    const auto length_end = serialized.find(':', cursor);
                    if (length_end == std::string::npos)
                        break;
                    std::size_t length = 0;
                    try {
                        length = std::stoull(serialized.substr(cursor, length_end - cursor));
                    } catch (...) {
                        break;
                    }
                    cursor = length_end + 1;
                    if (length > serialized.size() - cursor)
                        break;
                    const auto payload = serialized.substr(cursor, length);
                    cursor += length;
                    Value value;
                    try {
                        if (tag == 'i')
                            value = static_cast<std::int32_t>(std::stol(payload));
                        else if (tag == 'd')
                            value = std::stod(payload);
                        else if (tag == 'b')
                            value = payload == "1";
                        else if (tag == 'u')
                            value = std::monostate{};
                        else
                            value = payload;
                    } catch (...) {
                        value = std::monostate{};
                    }
                    out.push_back(std::move(value));
                }
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &list = lists.at(static_cast<int>(n(0)));
                list.clear();
                const auto serialized = text(1);
                if (!serialized.starts_with("RGML1:"))
                    return std::monostate{};
                std::size_t cursor = 6;
                const auto count_end = serialized.find(':', cursor);
                if (count_end == std::string::npos)
                    return std::monostate{};
                std::size_t count = 0;
                try {
                    count = std::stoull(serialized.substr(cursor, count_end - cursor));
                } catch (...) {
                    return std::monostate{};
                }
                if (count > 1'000'000)
                    throw Error(ErrorKind::vm, "ds_list_read entry limit exceeded");
                decode_ds_values(serialized, count_end + 1, count, list);
                return std::monostate{};
    }
    Value builtin_h_ds_list_empty(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return lists.at(static_cast<int>(n(0))).empty();
    }
    Value builtin_h_ds_list_size(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return static_cast<double>(lists.at(static_cast<int>(n(0))).size());
    }
    Value builtin_h_ds_list_find_value(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &list = lists.at(number(n(0)));
                const int index = number(n(1));
                if (index < 0 || static_cast<std::size_t>(index) >= list.size())
                    return std::monostate{};
                return list[static_cast<std::size_t>(index)];
    }
    Value builtin_h_ds_list_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                lists.erase(static_cast<int>(n(0)));
                return std::monostate{};
    }
    Value builtin_h_ds_stack_push(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &values = (name == "ds_stack_push" ? ds_stacks : ds_queues).at(number(args[0]));
                values.insert(values.end(), args.begin() + 1, args.end());
                return std::monostate{};
    }
    Value builtin_h_ds_stack_pop(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool stack = name.starts_with("ds_stack_");
                auto &values = (stack ? ds_stacks : ds_queues).at(number(args[0]));
                if (values.empty())
                    return std::monostate{};
                const std::size_t index = name == "ds_queue_tail" ? values.size() - 1
                                          : name == "ds_queue_head" || name == "ds_queue_dequeue"
                                              ? 0
                                              : values.size() - 1;
                const Value result = values[index];
                if (name == "ds_stack_pop" || name == "ds_queue_dequeue")
                    values.erase(values.begin() + static_cast<std::ptrdiff_t>(index));
                return result;
    }
    Value builtin_h_ds_stack_size(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &values = (name == "ds_stack_size" ? ds_stacks : ds_queues).at(number(args[0]));
                return static_cast<std::int32_t>(values.size());
    }
    Value builtin_h_ds_stack_empty(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &values = (name == "ds_stack_empty" ? ds_stacks : ds_queues).at(number(args[0]));
                return values.empty();
    }
    Value builtin_h_ds_stack_clear(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &values = (name == "ds_stack_clear" ? ds_stacks : ds_queues).at(number(args[0]));
                values.clear();
                return std::monostate{};
    }
    Value builtin_h_ds_stack_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                ds_stacks.erase(number(args[0]));
                return std::monostate{};
    }
    Value builtin_h_ds_queue_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                ds_queues.erase(number(args[0]));
                return std::monostate{};
    }
    Value builtin_h_ds_grid_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                ds_grids.erase(number(args[0]));
                return std::monostate{};
    }
    Value builtin_h_ds_grid_write(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto encode_ds_value = [&](std::string &encoded, const Value &value) {
                char tag = 's';
                std::string payload;
                if (value_holds<std::monostate>(value)) {
                    tag = 'u';
                } else if (const auto integer = value_get_if<std::int32_t>(&value)) {
                    tag = 'i';
                    payload = std::to_string(*integer);
                } else if (const auto real = value_get_if<double>(&value)) {
                    tag = 'd';
                    std::ostringstream number_text;
                    number_text.precision(std::numeric_limits<double>::max_digits10);
                    number_text << *real;
                    payload = number_text.str();
                } else if (const auto boolean = value_get_if<bool>(&value)) {
                    tag = 'b';
                    payload = *boolean ? "1" : "0";
                } else
                    payload = value_text(value);
                encoded += tag + std::to_string(payload.size()) + ":" + payload;
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto found = ds_grids.find(number(args[0]));
                if (found == ds_grids.end())
                    return std::string{};
                const auto &grid = found->second;
                std::string encoded =
                    "RGMLG1:" + std::to_string(grid.width) + ":" + std::to_string(grid.height) + ":";
                for (const auto &cell : grid.cells)
                    encode_ds_value(encoded, cell);
                return encoded;
    }
    Value builtin_h_ds_grid_read(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto decode_ds_values = [](const std::string &serialized, std::size_t cursor, std::size_t count,
                                       std::vector<Value> &out) {
                out.reserve(count);
                for (std::size_t i = 0; i < count && cursor < serialized.size(); ++i) {
                    const char tag = serialized[cursor++];
                    const auto length_end = serialized.find(':', cursor);
                    if (length_end == std::string::npos)
                        break;
                    std::size_t length = 0;
                    try {
                        length = std::stoull(serialized.substr(cursor, length_end - cursor));
                    } catch (...) {
                        break;
                    }
                    cursor = length_end + 1;
                    if (length > serialized.size() - cursor)
                        break;
                    const auto payload = serialized.substr(cursor, length);
                    cursor += length;
                    Value value;
                    try {
                        if (tag == 'i')
                            value = static_cast<std::int32_t>(std::stol(payload));
                        else if (tag == 'd')
                            value = std::stod(payload);
                        else if (tag == 'b')
                            value = payload == "1";
                        else if (tag == 'u')
                            value = std::monostate{};
                        else
                            value = payload;
                    } catch (...) {
                        value = std::monostate{};
                    }
                    out.push_back(std::move(value));
                }
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto found = ds_grids.find(number(args[0]));
                if (found == ds_grids.end())
                    return std::monostate{};
                auto &grid = found->second;
                const auto serialized = text(1);
                if (!serialized.starts_with("RGMLG1:"))
                    return std::monostate{};
                std::size_t cursor = 7;
                const auto width_end = serialized.find(':', cursor);
                if (width_end == std::string::npos)
                    return std::monostate{};
                const auto height_end = serialized.find(':', width_end + 1);
                if (height_end == std::string::npos)
                    return std::monostate{};
                int width = 0, height = 0;
                try {
                    width = std::stoi(serialized.substr(cursor, width_end - cursor));
                    height = std::stoi(serialized.substr(width_end + 1, height_end - (width_end + 1)));
                } catch (...) {
                    return std::monostate{};
                }
                if (width <= 0 || height <= 0 || width > 32000 || height > 32000 ||
                    static_cast<std::uint64_t>(width) * height > 1'000'000)
                    throw Error(ErrorKind::vm, "ds_grid_read dimensions are out of range");
                const auto total = static_cast<std::size_t>(width) * height;
                std::vector<Value> cells;
                decode_ds_values(serialized, height_end + 1, total, cells);
                cells.resize(total, std::int32_t{0});
                grid.width = width;
                grid.height = height;
                grid.cells = std::move(cells);
                return std::monostate{};
    }
    Value builtin_h_ds_grid_clear_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto found = ds_grids.find(number(args[0]));
                if (found == ds_grids.end())
                    return name == "ds_grid_get" ? Value{std::int32_t{0}} : Value{std::monostate{}};
                auto &grid = found->second;
                if (name == "ds_grid_clear_all") {
                    const Value value = args.size() > 1 ? args[1] : Value{std::int32_t{0}};
                    std::fill(grid.cells.begin(), grid.cells.end(), value);
                    return std::monostate{};
                }
                if (name == "ds_grid_resize") {
                    const int width = number(args[1]), height = number(args[2]);
                    if (width <= 0 || height <= 0 || static_cast<std::uint64_t>(width) * height > 1'000'000)
                        throw Error(ErrorKind::vm, "ds_grid_resize dimensions are out of range");
                    std::vector<Value> resized(static_cast<std::size_t>(width) * height, std::int32_t{0});
                    for (int row = 0; row < std::min(height, grid.height); ++row)
                        for (int column = 0; column < std::min(width, grid.width); ++column)
                            resized[static_cast<std::size_t>(row) * width + column] =
                                grid.cells[static_cast<std::size_t>(row) * grid.width + column];
                    grid.width = width;
                    grid.height = height;
                    grid.cells = std::move(resized);
                    return std::monostate{};
                }
                if (name == "ds_grid_clear") {
                    const int x1 = std::max(0, std::min(number(args[1]), number(args[3])));
                    const int y1 = std::max(0, std::min(number(args[2]), number(args[4])));
                    const int x2 = std::min(grid.width - 1, std::max(number(args[1]), number(args[3])));
                    const int y2 = std::min(grid.height - 1, std::max(number(args[2]), number(args[4])));
                    const Value value = args.size() > 5 ? args[5] : Value{std::int32_t{0}};
                    for (int row = y1; row <= y2; ++row)
                        for (int column = x1; column <= x2; ++column)
                            grid.cells[static_cast<std::size_t>(row) * grid.width + column] = value;
                    return std::monostate{};
                }
                const int column = number(args[1]), row = number(args[2]);
                if (column < 0 || row < 0 || column >= grid.width || row >= grid.height)
                    return name == "ds_grid_get" ? Value{std::int32_t{0}} : Value{std::monostate{}};
                auto &cell = grid.cells[static_cast<std::size_t>(row) * grid.width + column];
                if (name == "ds_grid_get")
                    return cell;
                if (name == "ds_grid_set") {
                    cell = args[3];
                    return std::monostate{};
                }
                if (name == "ds_grid_add")
                    cell = value_number(cell) + n(3);
                else if (name == "ds_grid_multiply")
                    cell = value_number(cell) * n(3);
                return std::monostate{};
    }
    Value builtin_h_ds_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0)), type = static_cast<int>(n(1));
                if (type == 1)
                    return maps.contains(id);
                if (type == 2)
                    return lists.contains(id);
                if (type == 3)
                    return ds_queues.contains(id);
                if (type == 4)
                    return ds_stacks.contains(id);
                if (type == 5)
                    return priorities.contains(id);
                if (type == 6)
                    return ds_grids.contains(id);
                return false;
    }
    REGML_TWL Value builtin_h_buffer_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return buffers.contains(number(args[0]));
    }
    REGML_TWL Value builtin_h_buffer_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto size = static_cast<std::size_t>(std::clamp(n(0), 0.0, 64.0 * 1024 * 1024));
                const int id = next_buffer++;
                const int type = args.size() > 1 ? number(args[1]) : 0;
                try {
                    buffers.emplace(id, GameBuffer{std::vector<std::uint8_t>(size), 0, type});
                } catch (const std::bad_alloc &) {
                    return std::int32_t{-1};
                }
                return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_buffer_load(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto requested_text = text(0);
                const std::filesystem::path requested(requested_text);
                std::vector<std::filesystem::path> candidates;
                if (is_absolute_or_device_path(requested, requested_text))
                    candidates.push_back(requested);
                else {
                    if (!requested.has_parent_path())
                        candidates.push_back(save_dir / requested);
                    candidates.push_back(game_dir / requested);
                    if (requested.has_parent_path())
                        candidates.push_back(requested);
                }
                std::ifstream input;
                for (const auto &candidate : candidates) {
                    input.open(candidate, std::ios::binary);
                    if (input)
                        break;
                    input.clear();
                }
                if (!input)
                    return std::int32_t{-1};
                input.seekg(0, std::ios::end);
                const auto end = input.tellg();
                if (end < 0 || static_cast<std::uint64_t>(end) > 64ULL * 1024 * 1024)
                    return std::int32_t{-1};
                std::vector<std::uint8_t> bytes(static_cast<std::size_t>(end));
                input.seekg(0, std::ios::beg);
                if (!bytes.empty() && !input.read(reinterpret_cast<char *>(bytes.data()),
                                                  static_cast<std::streamsize>(bytes.size())))
                    return std::int32_t{-1};
                const int id = next_buffer++;
                buffers.emplace(id, GameBuffer{std::move(bytes), 0, 0});
                return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_buffer_get_size(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return static_cast<double>(buffers.at(static_cast<int>(n(0))).bytes.size());
    }
    REGML_TWL Value builtin_h_buffer_seek(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &buffer = buffers.at(static_cast<int>(n(0)));
                const int base = static_cast<int>(n(1));
                const auto offset = static_cast<std::int64_t>(n(2));
                std::int64_t origin = 0;
                if (base == 1)
                    origin = static_cast<std::int64_t>(buffer.position);
                else if (base == 2)
                    origin = static_cast<std::int64_t>(buffer.bytes.size());
                else if (base != 0)
                    throw Error(ErrorKind::vm, "buffer_seek received an invalid seek base");
                const auto destination = origin + offset;
                if (buffer.type == 2 && !buffer.bytes.empty()) {
                    const auto size = static_cast<std::int64_t>(buffer.bytes.size());
                    buffer.position = static_cast<std::size_t>((destination % size + size) % size);
                } else
                    buffer.position = static_cast<std::size_t>(std::clamp<std::int64_t>(
                        destination, 0, static_cast<std::int64_t>(buffer.bytes.size())));
                return static_cast<double>(buffer.position);
    }
    REGML_TWL Value builtin_h_buffer_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 5)
                    throw Error(ErrorKind::vm, "buffer_copy requires source, source offset, size, "
                                               "destination and destination offset");
                const int source_id = number(args[0]), destination_id = number(args[3]);
                if (source_id == destination_id)
                    return std::monostate{};
                const auto source_offset =
                    static_cast<std::size_t>(std::clamp(n(1), 0.0, 64.0 * 1024 * 1024));
                const auto requested_size =
                    static_cast<std::size_t>(std::clamp(n(2), 0.0, 64.0 * 1024 * 1024));
                const auto destination_offset =
                    static_cast<std::size_t>(std::clamp(n(4), 0.0, 64.0 * 1024 * 1024));
                auto &source_buffer = buffers.at(source_id);
                auto &destination_buffer = buffers.at(destination_id);
                const auto &source = source_buffer.bytes;
                if (source_offset >= source.size() || requested_size == 0)
                    return std::monostate{};
                const auto count = std::min(requested_size, source.size() - source_offset);
                auto &destination = destination_buffer.bytes;
                if (destination_offset + count > 64 * 1024 * 1024)
                    throw Error(ErrorKind::vm, "buffer_copy exceeds size limit");
                std::vector<std::uint8_t> copy(source.begin() + static_cast<std::ptrdiff_t>(source_offset),
                                               source.begin() +
                                                   static_cast<std::ptrdiff_t>(source_offset + count));
                if (destination_buffer.type == 1 && destination_offset + count > destination.size())
                    destination.resize(destination_offset + count);
                if (destination_offset < destination.size()) {
                    const auto writable = std::min(copy.size(), destination.size() - destination_offset);
                    std::copy_n(copy.begin(), writable,
                                destination.begin() + static_cast<std::ptrdiff_t>(destination_offset));
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_md5(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3)
                    throw Error(ErrorKind::vm, "buffer_md5 requires a buffer, offset and size");
                const auto &bytes = buffers.at(number(args[0])).bytes;
                const auto offset =
                    static_cast<std::size_t>(std::clamp(n(1), 0.0, static_cast<double>(bytes.size())));
                const auto size = static_cast<std::size_t>(
                    std::clamp(n(2), 0.0, static_cast<double>(bytes.size() - offset)));
                return md5_hex(std::span<const std::uint8_t>(bytes).subspan(offset, size));
    }
    REGML_TWL Value builtin_h_buffer_get_surface(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3)
                    throw Error(ErrorKind::vm, std::string(name) + " requires a buffer, surface and offset");
                auto &buffer = buffers.at(number(args[0]));
                const int surface_id = number(args[1]);
                Canvas *surface = surface_id == 0 ? &this->canvas : nullptr;
                if (surface_id != 0) {
                    const auto found = surfaces.find(surface_id);
                    if (found != surfaces.end())
                        surface = &found->second;
                }
                if (!surface)
                    return std::monostate{};
                const auto offset = static_cast<std::size_t>(std::clamp(n(2), 0.0, 64.0 * 1024 * 1024));
                const auto pixels = surface->pixels();
                const auto byte_count = pixels.size() * 4;
                if (offset + byte_count > 64 * 1024 * 1024 ||
                    (name == "buffer_set_surface" && offset + byte_count > buffer.bytes.size()))
                    return std::monostate{};
                if (name == "buffer_get_surface") {
                    if (offset + byte_count > buffer.bytes.size())
                        return std::monostate{};
                    for (std::size_t i = 0; i < pixels.size(); ++i) {
                        const auto pixel = pixels[i];
                        const auto destination = offset + i * 4;
                        buffer.bytes[destination] = static_cast<std::uint8_t>(pixel >> 16);
                        buffer.bytes[destination + 1] = static_cast<std::uint8_t>(pixel >> 8);
                        buffer.bytes[destination + 2] = static_cast<std::uint8_t>(pixel);
                        buffer.bytes[destination + 3] = static_cast<std::uint8_t>(pixel >> 24);
                    }
                } else {
                    auto output = surface->pixels();
                    for (std::size_t i = 0; i < output.size(); ++i) {
                        const auto source = offset + i * 4;
                        output[i] = (static_cast<std::uint32_t>(buffer.bytes[source + 3]) << 24) |
                                    (static_cast<std::uint32_t>(buffer.bytes[source]) << 16) |
                                    (static_cast<std::uint32_t>(buffer.bytes[source + 1]) << 8) |
                                    buffer.bytes[source + 2];
                    }
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                buffers.erase(static_cast<int>(n(0)));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_write(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &buffer = buffers.at(static_cast<int>(n(0)));
                const int type = static_cast<int>(n(1));
                const Value value = args.size() > 2 ? args[2] : Value{std::int32_t{0}};
                std::vector<std::uint8_t> encoded;
                auto write_integer = [&](std::uint64_t number, std::size_t bytes) {
                    for (std::size_t i = 0; i < bytes; ++i)
                        encoded.push_back(static_cast<std::uint8_t>(number >> (8 * i)));
                };
                if (type == 11 || type == 12) {
                    const auto string = value_text(value);
                    encoded.assign(string.begin(), string.end());
                    if (type == 11)
                        encoded.push_back(0);
                } else if (type == 8)
                    write_integer(regml::bit_cast<std::uint32_t>(static_cast<float>(value_number(value))), 4);
                else if (type == 9)
                    write_integer(regml::bit_cast<std::uint64_t>(value_number(value)), 8);
                else {
                    const std::size_t width = (type == 1 || type == 2 || type == 10)  ? 1
                                              : (type == 3 || type == 4 || type == 7) ? 2
                                              : (type == 5 || type == 6)              ? 4
                                                                                      : 0;
                    if (!width)
                        throw Error(ErrorKind::vm, "unsupported buffer_write data type");
                    write_integer(static_cast<std::uint64_t>(static_cast<std::int64_t>(value_number(value))),
                                  width);
                }
                if (buffer.position + encoded.size() > 64 * 1024 * 1024)
                    throw Error(ErrorKind::vm, "buffer exceeds size limit");
                if (buffer.position + encoded.size() > buffer.bytes.size())
                    buffer.bytes.resize(buffer.position + encoded.size());
                std::copy(encoded.begin(), encoded.end(),
                          buffer.bytes.begin() + static_cast<std::ptrdiff_t>(buffer.position));
                buffer.position += encoded.size();
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_read(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &buffer = buffers.at(static_cast<int>(n(0)));
                const int type = static_cast<int>(n(1));
                auto read_integer = [&](std::size_t width) {
                    if (buffer.position + width > buffer.bytes.size())
                        throw Error(ErrorKind::vm, "buffer_read past end of buffer");
                    std::uint64_t value = 0;
                    for (std::size_t i = 0; i < width; ++i)
                        value |= static_cast<std::uint64_t>(buffer.bytes[buffer.position++]) << (8 * i);
                    return value;
                };
                if (type == 11 || type == 12) {
                    if (buffer.position >= buffer.bytes.size())
                        return std::string{};
                    const auto start = buffer.position;
                    const auto begin = buffer.bytes.begin() + static_cast<std::ptrdiff_t>(start);
                    const auto stop =
                        type == 11 ? std::find(begin, buffer.bytes.end(), std::uint8_t{0}) : buffer.bytes.end();
                    const auto length = static_cast<std::size_t>(stop - begin);
                    std::string value(reinterpret_cast<const char *>(buffer.bytes.data() + start), length);
                    buffer.position = start + length + (type == 11 && stop != buffer.bytes.end() ? 1 : 0);
                    return value;
                }
                if (type == 8)
                    return static_cast<double>(
                        regml::bit_cast<float>(static_cast<std::uint32_t>(read_integer(4))));
                if (type == 9)
                    return regml::bit_cast<double>(read_integer(8));
                const std::size_t width = (type == 1 || type == 2 || type == 10)  ? 1
                                          : (type == 3 || type == 4 || type == 7) ? 2
                                          : (type == 5 || type == 6)              ? 4
                                                                                  : 0;
                if (!width)
                    throw Error(ErrorKind::vm, "unsupported buffer_read data type");
                const auto value = read_integer(width);
                if (type == 2 || type == 4 || type == 6) {
                    const unsigned bits = static_cast<unsigned>(width * 8);
                    const auto signed_value = static_cast<std::int64_t>(value << (64 - bits)) >> (64 - bits);
                    return static_cast<double>(signed_value);
                }
                return static_cast<double>(value);
    }
    Value builtin_h_gif_open(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "gif_open requires width and height");
                if (!std::isfinite(n(0)) || !std::isfinite(n(1)) || n(0) < 1 || n(1) < 1 || n(0) > 4096 ||
                    n(1) > 4096 || n(0) * n(1) > gif_capture_limit)
                    return std::int32_t{-1};
                GifCapture capture;
                capture.width = static_cast<int>(n(0));
                capture.height = static_cast<int>(n(1));
                if (args.size() > 2) {
                    const auto color = static_cast<unsigned>(uint32_number(args[2]));
                    capture.clear_rgb = ((color & 255) << 16) | (color & 0xff00) | ((color >> 16) & 255);
                }
                const int id = next_gif_id++;
                try {
                    gif_captures.emplace(id, std::move(capture));
                } catch (const std::bad_alloc &) {
                    return std::int32_t{-1};
                }
                return std::int32_t{id};
    }
    Value builtin_h_gif_add_surface(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3)
                    throw Error(ErrorKind::vm, "gif_add_surface requires a GIF, surface, and delay");
                const int gif_id = number(args[0]), surface_id = number(args[1]);
                const auto capture_it = gif_captures.find(gif_id);
                if (capture_it == gif_captures.end())
                    return std::int32_t{-1};
                const Canvas *source = nullptr;
                if (surface_id == 0)
                    source = &this->canvas;
                else if (const auto surface = surfaces.find(surface_id); surface != surfaces.end())
                    source = &surface->second;
                if (!source)
                    return std::int32_t{-1};
                const auto pixel_count = static_cast<std::size_t>(capture_it->second.width) *
                                         static_cast<std::size_t>(capture_it->second.height);
                if (pixel_count > gif_capture_limit - capture_it->second.bytes)
                    return std::int32_t{-1};
                const int source_x = args.size() > 3 ? number(args[3]) : 0;
                const int source_y = args.size() > 4 ? number(args[4]) : 0;
                GifFrame frame;
                try {
                    frame.indices.resize(pixel_count);
                    const auto delay = args.size() > 2 ? n(2) * 100.0 : 6.0;
                    if (!std::isfinite(delay))
                        return std::int32_t{-1};
                    frame.delay = static_cast<std::uint16_t>(std::clamp(std::llround(delay), 0LL, 65535LL));
                    const int width = capture_it->second.width, height = capture_it->second.height;
                    const auto pixels = source->pixels();
                    const auto clear = capture_it->second.clear_rgb;
                    const unsigned clear_r = (clear >> 16) & 255, clear_g = (clear >> 8) & 255,
                                   clear_b = clear & 255;
                    for (int y = 0; y < height; ++y)
                        for (int x = 0; x < width; ++x) {
                            const auto px = static_cast<std::int64_t>(source_x) + x;
                            const auto py = static_cast<std::int64_t>(source_y) + y;
                            std::uint32_t rgb = clear;
                            if (px >= 0 && py >= 0 && px < source->width() && py < source->height()) {
                                const auto rgba =
                                    pixels.empty() ? source->pixel(static_cast<int>(px), static_cast<int>(py))
                                                   : pixels[static_cast<std::size_t>(py) * source->width() +
                                                            static_cast<std::size_t>(px)];
                                const unsigned alpha = rgba >> 24, inverse = 255 - alpha;
                                const unsigned red = ((rgba >> 16) & 255) * alpha + clear_r * inverse;
                                const unsigned green = ((rgba >> 8) & 255) * alpha + clear_g * inverse;
                                const unsigned blue = (rgba & 255) * alpha + clear_b * inverse;
                                rgb = (((red + 127) / 255) << 16) | (((green + 127) / 255) << 8) |
                                      ((blue + 127) / 255);
                            }
                            frame.indices[static_cast<std::size_t>(y) * width + x] = gif_palette_index(rgb);
                        }
                    const auto frame_bytes = frame.indices.size();
                    capture_it->second.frames.push_back(std::move(frame));
                    capture_it->second.bytes += frame_bytes;
                } catch (const std::bad_alloc &) {
                    return std::int32_t{-1};
                }
                return std::int32_t{0};
    }
    Value builtin_h_gif_save(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "gif_save requires a GIF and filename");
                const int gif_id = number(args[0]);
                const auto found = gif_captures.find(gif_id);
                if (found == gif_captures.end())
                    return std::int32_t{-1};
                auto capture = std::move(found->second);
                gif_captures.erase(found);
                const auto requested_text = text(1);
                const std::filesystem::path requested(requested_text);
                const auto path =
                    is_absolute_or_device_path(requested, requested_text) ? requested : save_dir / requested;
                std::error_code error;
                if (!path.parent_path().empty())
                    std::filesystem::create_directories(path.parent_path(), error);
                if (error)
                    return std::int32_t{-1};
                try {
                    return std::int32_t{write_gif(capture, path) ? 0 : -1};
                } catch (const std::bad_alloc &) {
                    return std::int32_t{-1};
                }
    }
    Value builtin_h_screen_save(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty() || (name == "screen_save_part" && args.size() < 5))
                    throw Error(ErrorKind::vm, std::string(name) + " requires a filename and crop bounds");
                const auto requested_text = text(0);
                const std::filesystem::path requested(requested_text);
                const auto path =
                    is_absolute_or_device_path(requested, requested_text) ? requested : save_dir / requested;
                std::error_code error;
                if (!path.parent_path().empty())
                    std::filesystem::create_directories(path.parent_path(), error);
                if (error)
                    throw Error(ErrorKind::io, "cannot create screenshot directory");
                auto save_image = [&](const Canvas &image) {
                    auto extension = path.extension().string();
                    std::transform(extension.begin(), extension.end(), extension.begin(),
                                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                    if (extension == ".bmp")
                        image.save_bmp(path);
                    else if (extension.empty() || extension == ".png")
                        image.save_png(path);
                    else
                        throw Error(ErrorKind::unsupported, "screenshots support PNG and BMP filenames");
                };
                if (name == "screen_save")
                    save_image(this->canvas);
                else {
                    const int x = number(args[1]), y = number(args[2]), width = number(args[3]),
                              height = number(args[4]);
                    if (width <= 0 || height <= 0 || width > 8192 || height > 8192)
                        return std::monostate{};
                    Canvas cropped(width, height);
                    const auto source = this->canvas.pixels();
                    auto destination = cropped.pixels();
                    for (int row = 0; row < height; ++row)
                        for (int column = 0; column < width; ++column) {
                            const int source_x = x + column, source_y = y + row;
                            if (source_x >= 0 && source_y >= 0 && source_x < this->canvas.width() &&
                                source_y < this->canvas.height())
                                destination[static_cast<std::size_t>(row) * width + column] =
                                    source[static_cast<std::size_t>(source_y) * this->canvas.width() +
                                           source_x];
                        }
                    save_image(cropped);
                }
                return std::monostate{};
    }
    Value builtin_h_sprite_add(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 6 || number(args[1]) != 0)
                    return std::int32_t{-1};
                const auto requested_text = text(0);
                const std::filesystem::path requested(requested_text);
                const bool absolute = is_absolute_or_device_path(requested, requested_text);
                std::array<std::filesystem::path, 3> candidates{
                    absolute ? requested : game_dir / requested,
                    absolute ? requested : save_dir / requested, requested};
                for (const auto &candidate : candidates) {
                    std::error_code error;
                    if (!std::filesystem::is_regular_file(candidate, error))
                        continue;
                    return std::int32_t{assets.create_sprite_from_file(candidate, value_number(args[2]) != 0,
                                                                       value_number(args[3]) != 0,
                                                                       number(args[4]), number(args[5]))};
                }
                return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_file_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::error_code error;
                const auto requested_text = text(0);
                const std::filesystem::path requested(requested_text);
                if (is_absolute_or_device_path(requested, requested_text))
                    return std::filesystem::is_regular_file(requested, error);
                if (requested.has_parent_path()) {
                    if (std::filesystem::is_regular_file(requested, error))
                        return true;
                    error.clear();
                    return std::filesystem::is_regular_file(game_dir / requested, error);
                }
#if REGML_DSI
                if (dsi_raw_save_active() && dsi_raw_save_exists(requested_text))
                    return true;
#endif
                if (std::filesystem::is_regular_file(save_path(requested_text), error))
                    return true;
                error.clear();
                return std::filesystem::is_regular_file(game_dir / requested, error);
    }
    REGML_TWL Value builtin_h_file_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (dsi_raw_save_active()) {
                    dsi_raw_save_delete(text(0));
                    return std::monostate{};
                }
#endif
#if REGML_DSI
                std::remove(save_path(text(0)).string().c_str());
#else
                std::error_code error;
                std::filesystem::remove(save_path(text(0)), error);
#endif
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_file_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto requested_text = text(0);
                const std::filesystem::path requested(requested_text);
                std::filesystem::path source = requested;
                std::error_code error;
                if (!is_absolute_or_device_path(source, requested_text)) {
                    if (!source.has_parent_path()) {
                        const auto saved_source = save_path(requested_text);
                        if (std::filesystem::is_regular_file(saved_source, error))
                            source = saved_source;
                        else
                            source = game_dir / requested;
                    } else if (!std::filesystem::is_regular_file(source, error))
                        source = game_dir / requested;
                }
#if REGML_DSI
                if (dsi_raw_save_active()) {
                    std::string data;
                    if (!requested.has_parent_path() && !is_absolute_or_device_path(requested, requested_text) &&
                        dsi_raw_save_read(requested_text, data))
                        return dsi_raw_save_write(text(1), data);
                    FILE *in = std::fopen(source.string().c_str(), "rb");
                    if (!in)
                        return false;
                    char cbuf[512];
                    std::size_t rn = 0;
                    while ((rn = std::fread(cbuf, 1u, sizeof(cbuf), in)) > 0u)
                        data.append(cbuf, rn);
                    std::fclose(in);
                    return dsi_raw_save_write(text(1), data);
                }
#endif
#if REGML_DSI
                const auto destination = save_path(text(1));
                if (!prepare_save_directory())
                    return false;
                FILE *in_f = std::fopen(source.string().c_str(), "rb");
                if (!in_f) return false;
                FILE *out_f = std::fopen(destination.string().c_str(), "wb");
                if (!out_f) { std::fclose(in_f); return false; }
                char cbuf[512];
                std::size_t rn = 0;
                while ((rn = std::fread(cbuf, 1u, sizeof(cbuf), in_f)) > 0u)
                    std::fwrite(cbuf, 1u, rn, out_f);
                std::fclose(in_f);
                std::fclose(out_f);
                return true;
#else
                const auto destination = save_path(text(1));
                if (!prepare_save_directory() || !std::filesystem::is_regular_file(source, error))
                    return false;
                error.clear();
                std::filesystem::copy_file(source, destination,
                                           std::filesystem::copy_options::overwrite_existing, error);
                return !error;
#endif
    }
    REGML_TWL Value builtin_h_file_rename(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (dsi_raw_save_active()) {
                    std::string data;
                    if (!dsi_raw_save_read(text(0), data))
                        return false;
                    if (!dsi_raw_save_write(text(1), data))
                        return false;
                    dsi_raw_save_delete(text(0));
                    return true;
                }
#endif
                const auto from = save_path(text(0)), to = save_path(text(1));
                if (!prepare_save_directory())
                    return false;
#if REGML_DSI
                return std::rename(from.string().c_str(), to.string().c_str()) == 0;
#else
                std::error_code error;
                std::filesystem::rename(from, to, error);
                return !error;
#endif
    }
    Value builtin_h_steam_file_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::error_code error;
                std::filesystem::remove(save_path(text(0)), error);
                return !error;
    }
    Value builtin_h_steam_file_write_file(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto path = save_path(text(0));
                if (!prepare_save_directory())
                    return false;
                std::ofstream output(path, std::ios::binary | std::ios::trunc);
                if (!output)
                    return false;
                if (args.size() > 1 && buffers.contains(static_cast<int>(value_number(args[1])))) {
                    const auto &bytes = buffers.at(static_cast<int>(value_number(args[1]))).bytes;
                    output.write(reinterpret_cast<const char *>(bytes.data()),
                                 static_cast<std::streamsize>(bytes.size()));
                } else if (args.size() > 1) {
                    const auto contents = value_text(args[1]);
                    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
                }
                return static_cast<bool>(output);
    }
    REGML_TWL Value builtin_h_buffer_async_group_begin(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_load_async(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 4)
                    throw Error(ErrorKind::vm,
                                std::string(name) + " requires buffer, filename, offset and size");
                auto &buffer = buffers.at(static_cast<int>(n(0)));
                const auto offset = static_cast<std::size_t>(std::clamp(n(2), 0.0, 64.0 * 1024 * 1024));
                const double requested_size = n(3);
                const auto size =
                    requested_size < 0
                        ? 64U * 1024U * 1024U
                        : static_cast<std::size_t>(std::clamp(requested_size, 0.0, 64.0 * 1024 * 1024));
                const auto filename = text(1);
                const auto path = save_path(filename);
                bool succeeded = false;
                if (name == "buffer_load_async") {
                    std::ifstream input(path, std::ios::binary);
                    if (!input)
                        input.open(game_dir / filename, std::ios::binary);
                    if (input) {
                        std::vector<std::uint8_t> bytes(size);
                        input.read(reinterpret_cast<char *>(bytes.data()),
                                   static_cast<std::streamsize>(size));
                        bytes.resize(static_cast<std::size_t>(input.gcount()));
                        if (offset + bytes.size() > buffer.bytes.size())
                            buffer.bytes.resize(offset + bytes.size());
                        std::copy(bytes.begin(), bytes.end(),
                                  buffer.bytes.begin() + static_cast<std::ptrdiff_t>(offset));
                        succeeded = static_cast<bool>(input) || input.eof();
                    }
                } else {
                    if (!prepare_save_directory())
                        return std::int32_t{-1};
                    std::ofstream output(path, std::ios::binary | std::ios::trunc);
                    if (output && offset < buffer.bytes.size()) {
                        const auto count = std::min(size, buffer.bytes.size() - offset);
                        output.write(reinterpret_cast<const char *>(buffer.bytes.data() + offset),
                                     static_cast<std::streamsize>(count));
                    }
                    succeeded = static_cast<bool>(output);
                }
                const auto request_id = next_async_request++;
                const int map_id = next_ds++;
                auto [async_map, inserted] = maps.try_emplace(map_id);
                (void)inserted;
                async_map->second.set({true, "id"}, Value{std::int32_t{request_id}}, false);
                async_map->second.set({true, "status"}, Value{succeeded}, false);
                const auto previous_async_load = engine.at("async_load");
                engine["async_load"] = std::int32_t{map_id};
                const auto event_targets = instances;
                for (const auto &target : event_targets)
                    if (target->alive &&
                        find_event_owner(objects[static_cast<std::size_t>(target->object)], {7, 72}) >= 0)
                        event(target, 7, 72);
                engine["async_load"] = previous_async_load;
                maps.erase(map_id);
                return std::int32_t{request_id};
    }
    REGML_TWL Value builtin_h_file_text_open_write(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto requested_text = text(0);
                const std::filesystem::path requested(requested_text);
                const bool is_read = name == "file_text_open_read";
                if (!is_read && !prepare_save_directory())
                    return std::int32_t{-1};
#if REGML_DSI
                if (dsi_raw_save_active() && !is_absolute_or_device_path(requested, requested_text) &&
                    !requested.has_parent_path()) {
                    DsiRawTextFile *slot = find_raw_file(-1);
                    if (!slot)
                        return std::int32_t{-1};
                    if (!is_read) {
                        slot->id = next_file++;
                        slot->name = requested_text;
                        slot->buf.clear();
                        slot->pos = 0;
                        slot->write = true;
                        if (name == "file_text_open_append")
                            dsi_raw_save_read(requested_text, slot->buf);
                        return std::int32_t{slot->id};
                    } else {
                        std::string existing;
                        if (dsi_raw_save_read(requested_text, existing)) {
                            slot->id = next_file++;
                            slot->name = requested_text;
                            slot->buf = std::move(existing);
                            slot->pos = 0;
                            slot->write = false;
                            return std::int32_t{slot->id};
                        }
                    }
                }
                const char *fmode = is_read                           ? "rb"
                                    : name == "file_text_open_append" ? "ab"
                                                                      : "wb";
                std::FILE *fp = nullptr;
                if (!is_read) {
                    fp = std::fopen(save_path(requested_text).string().c_str(), fmode);
                } else if (is_absolute_or_device_path(requested, requested_text)) {
                    fp = std::fopen(requested.string().c_str(), fmode);
                } else if (requested.has_parent_path()) {
                    fp = std::fopen(requested.string().c_str(), fmode);
                    if (!fp)
                        fp = std::fopen((game_dir / requested).string().c_str(), fmode);
                } else {
                    fp = std::fopen(save_path(requested_text).string().c_str(), fmode);
                    if (!fp) {
                        fp = std::fopen(requested.string().c_str(), fmode);
                        if (!fp)
                            fp = std::fopen((game_dir / requested).string().c_str(), fmode);
                    }
                }
                if (!fp)
                    return std::int32_t{-1};
                for (auto &sf : dsi_std_files) {
                    if (sf.id < 0) {
                        sf.id = next_file++;
                        sf.fp = fp;
                        return std::int32_t{sf.id};
                    }
                }
                std::fclose(fp);
                return std::int32_t{-1};
#else
                const auto mode = is_read                           ? std::ios::in
                                  : name == "file_text_open_append" ? std::ios::out | std::ios::app
                                                                    : std::ios::out | std::ios::trunc;
                std::unique_ptr<std::fstream> file;
                if (!is_read) {
                    file = std::make_unique<std::fstream>(save_path(requested_text), mode);
                } else if (is_absolute_or_device_path(requested, requested_text)) {
                    file = std::make_unique<std::fstream>(requested, mode);
                } else if (requested.has_parent_path()) {
                    file = std::make_unique<std::fstream>(requested, mode);
                    if (!*file)
                        file = std::make_unique<std::fstream>(game_dir / requested, mode);
                } else {
                    file = std::make_unique<std::fstream>(save_path(requested_text), mode);
                    if (!*file) {
                        file = std::make_unique<std::fstream>(requested, mode);
                        if (!*file)
                            file = std::make_unique<std::fstream>(game_dir / requested, mode);
                    }
                }
                if (!*file)
                    return std::int32_t{-1};
                const auto id = next_file++;
                files.emplace(id, std::move(file));
                return std::int32_t{id};
#endif
    }
    REGML_TWL Value builtin_h_file_text_close(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int fid = static_cast<int>(n(0));
#if REGML_DSI
                if (auto *rf = find_raw_file(fid)) {
                    if (rf->write)
                        dsi_raw_save_write(rf->name, rf->buf);
                    rf->id = -1;
                    rf->name.clear();
                    rf->buf.clear();
                    rf->pos = 0;
                    rf->write = false;
                    return std::monostate{};
                }
                for (auto &sf : dsi_std_files) {
                    if (sf.id == fid) {
                        if (sf.fp) std::fclose(sf.fp);
                        sf.id = -1;
                        sf.fp = nullptr;
                        break;
                    }
                }
#else
                files.erase(fid);
#endif
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_file_text_write_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
#if !REGML_DSI
        auto text_file = [&](std::size_t index) -> std::fstream * {
                if (index >= args.size())
                    throw Error(ErrorKind::vm, "missing built-in argument");
                const auto found = files.find(static_cast<int>(value_number(args[index])));
                return found == files.end() ? nullptr : found->second.get();
            };
#endif
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (!args.empty()) {
                    const int fid = static_cast<int>(value_number(args[0]));
                    const auto s = text(1);
                    if (auto *rf = find_raw_file(fid)) { rf->buf += s; return std::monostate{}; }
                    if (std::FILE *fp = find_std_file(fid))
                        std::fwrite(s.data(), 1u, s.size(), fp);
                }
                return std::monostate{};
#else
                if (auto *file = text_file(0))
                    *file << text(1);
#endif
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_file_text_read_real(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
#if !REGML_DSI
        auto text_file = [&](std::size_t index) -> std::fstream * {
                if (index >= args.size())
                    throw Error(ErrorKind::vm, "missing built-in argument");
                const auto found = files.find(static_cast<int>(value_number(args[index])));
                return found == files.end() ? nullptr : found->second.get();
            };
#endif
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (args.empty()) return 0.0;
                const int fid = static_cast<int>(value_number(args[0]));
                if (auto *rf = find_raw_file(fid)) {
                    while (rf->pos < rf->buf.size() &&
                           (rf->buf[rf->pos] == ' ' || rf->buf[rf->pos] == '\t' ||
                            rf->buf[rf->pos] == '\r' || rf->buf[rf->pos] == '\n'))
                        ++rf->pos;
                    if (rf->pos >= rf->buf.size()) return 0.0;
                    char *endp = nullptr;
                    const double v = std::strtod(rf->buf.c_str() + rf->pos, &endp);
                    if (endp && endp != rf->buf.c_str() + rf->pos)
                        rf->pos = static_cast<std::size_t>(endp - rf->buf.c_str());
                    return v;
                }
                std::FILE *fp = find_std_file(fid);
                if (!fp) return 0.0;
                char nbuf[64];
                int ch;
                while ((ch = std::fgetc(fp)) != EOF &&
                       (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')) {}
                std::size_t ni = 0;
                while (ch != EOF && ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n' && ni + 1 < sizeof(nbuf)) {
                    nbuf[ni++] = static_cast<char>(ch);
                    ch = std::fgetc(fp);
                }
                if (ch != EOF)
                    std::ungetc(ch, fp);
                nbuf[ni] = '\0';
                return ni ? std::strtod(nbuf, nullptr) : 0.0;
#else
                auto *file = text_file(0);
                if (!file)
                    return 0.0;
                double value = 0;
                *file >> value;
                return value;
#endif
    }
    REGML_TWL Value builtin_h_file_text_read_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
#if !REGML_DSI
        auto text_file = [&](std::size_t index) -> std::fstream * {
                if (index >= args.size())
                    throw Error(ErrorKind::vm, "missing built-in argument");
                const auto found = files.find(static_cast<int>(value_number(args[index])));
                return found == files.end() ? nullptr : found->second.get();
            };
#endif
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (args.empty()) return std::string{};
                const int fid = static_cast<int>(value_number(args[0]));
                if (auto *rf = find_raw_file(fid)) {
                    std::string value;
                    while (rf->pos < rf->buf.size() && rf->buf[rf->pos] != '\r' && rf->buf[rf->pos] != '\n')
                        value.push_back(rf->buf[rf->pos++]);
                    return value;
                }
                std::FILE *fp = find_std_file(fid);
                if (!fp) return std::string{};
                std::string value;
                int ch;
                while ((ch = std::fgetc(fp)) != EOF && ch != '\r' && ch != '\n')
                    value.push_back(static_cast<char>(ch));
                if (ch == '\r' || ch == '\n')
                    std::ungetc(ch, fp);
                return value;
#else
                auto *file = text_file(0);
                if (!file)
                    return std::string{};
                std::string value;
                while (file->peek() != std::char_traits<char>::eof() && file->peek() != '\r' &&
                       file->peek() != '\n')
                    value.push_back(static_cast<char>(file->get()));
                return value;
#endif
    }
    REGML_TWL Value builtin_h_file_text_readln(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
#if !REGML_DSI
        auto text_file = [&](std::size_t index) -> std::fstream * {
                if (index >= args.size())
                    throw Error(ErrorKind::vm, "missing built-in argument");
                const auto found = files.find(static_cast<int>(value_number(args[index])));
                return found == files.end() ? nullptr : found->second.get();
            };
#endif
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (args.empty()) return std::monostate{};
                const int fid = static_cast<int>(value_number(args[0]));
                if (auto *rf = find_raw_file(fid)) {
                    while (rf->pos < rf->buf.size() && rf->buf[rf->pos] != '\n') ++rf->pos;
                    if (rf->pos < rf->buf.size()) ++rf->pos;
                    return std::monostate{};
                }
                if (std::FILE *fp = find_std_file(fid)) {
                    int ch;
                    while ((ch = std::fgetc(fp)) != EOF && ch != '\n') {}
                }
                return std::monostate{};
#else
                auto *file = text_file(0);
                if (!file)
                    return std::monostate{};
                std::string line;
                std::getline(*file, line);
                return std::monostate{};
#endif
    }
    REGML_TWL Value builtin_h_file_text_eof(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
#if !REGML_DSI
        auto text_file = [&](std::size_t index) -> std::fstream * {
                if (index >= args.size())
                    throw Error(ErrorKind::vm, "missing built-in argument");
                const auto found = files.find(static_cast<int>(value_number(args[index])));
                return found == files.end() ? nullptr : found->second.get();
            };
#endif
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (args.empty()) return true;
                const int fid = static_cast<int>(value_number(args[0]));
                if (auto *rf = find_raw_file(fid)) return rf->pos >= rf->buf.size();
                std::FILE *fp = find_std_file(fid);
                if (!fp) return true;
                const int ch = std::fgetc(fp);
                if (ch == EOF) return true;
                std::ungetc(ch, fp);
                return false;
#else
                auto *file = text_file(0);
                return !file || file->peek() == std::char_traits<char>::eof();
#endif
    }
    REGML_TWL Value builtin_h_file_text_eoln(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
#if !REGML_DSI
        auto text_file = [&](std::size_t index) -> std::fstream * {
                if (index >= args.size())
                    throw Error(ErrorKind::vm, "missing built-in argument");
                const auto found = files.find(static_cast<int>(value_number(args[index])));
                return found == files.end() ? nullptr : found->second.get();
            };
#endif
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (args.empty()) return true;
                const int fid = static_cast<int>(value_number(args[0]));
                if (auto *rf = find_raw_file(fid))
                    return rf->pos >= rf->buf.size() || rf->buf[rf->pos] == '\r' || rf->buf[rf->pos] == '\n';
                std::FILE *fp = find_std_file(fid);
                if (!fp) return true;
                const int ch = std::fgetc(fp);
                if (ch == EOF) return true;
                std::ungetc(ch, fp);
                return ch == '\r' || ch == '\n';
#else
                auto *file = text_file(0);
                if (!file)
                    return true;
                const auto ch = file->peek();
                return ch == '\r' || ch == '\n' || ch == std::char_traits<char>::eof();
#endif
    }
    REGML_TWL Value builtin_h_file_text_writeln(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
#if !REGML_DSI
        auto text_file = [&](std::size_t index) -> std::fstream * {
                if (index >= args.size())
                    throw Error(ErrorKind::vm, "missing built-in argument");
                const auto found = files.find(static_cast<int>(value_number(args[index])));
                return found == files.end() ? nullptr : found->second.get();
            };
#endif
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_DSI
                if (!args.empty()) {
                    const int fid = static_cast<int>(value_number(args[0]));
                    if (auto *rf = find_raw_file(fid)) { rf->buf.push_back('\n'); return std::monostate{}; }
                    if (std::FILE *fp = find_std_file(fid))
                        std::fputc('\n', fp);
                }
                return std::monostate{};
#else
                if (auto *file = text_file(0))
                    *file << '\n';
#endif
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_ini_open(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto save_path = [&](std::string str) {
                const std::filesystem::path p(str);
                if (is_absolute_or_device_path(p, str) || p.has_parent_path())
                    throw Error(ErrorKind::unsupported, "save path must be a filename");
                return save_dir / p;
            };
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (ini.opened())
                    call("ini_close", {}, self, other);
                std::string contents_storage;
                const auto contents = text_view(0, contents_storage);
                if (name == "ini_open") {
                    ini.open_file(save_path(std::string(contents)));
                } else {
                    ini.open_from_string(contents);
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_ini_read_real(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::string section_storage, key_storage;
                const auto section = text_view(0, section_storage);
                const auto key = text_view(1, key_storage);
                if (name == "ini_read_string")
                    return ini.read_string(section, key, args[2]);
                return ini.read_real(section, key, args[2]);
    }
    REGML_TWL Value builtin_h_ini_write_real(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::string section_storage, key_storage, value_storage;
                ini.write(text_view(0, section_storage), text_view(1, key_storage),
                          text_view(2, value_storage));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_ini_section_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::string section_storage;
                return ini.section_exists(text_view(0, section_storage));
    }
    REGML_TWL Value builtin_h_ini_key_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::string section_storage, key_storage;
                return ini.key_exists(text_view(0, section_storage), text_view(1, key_storage));
    }
    REGML_TWL Value builtin_h_ini_section_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::string section_storage;
                ini.delete_section(text_view(0, section_storage));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_ini_key_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::string section_storage, key_storage;
                ini.delete_key(text_view(0, section_storage), text_view(1, key_storage));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_ini_close(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                ini.close([&] { return prepare_save_directory(); });
                return std::monostate{};
    }
    Value builtin_h_steam_initialised(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return false;
    }
    Value builtin_h_math_get_epsilon(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return comparison_epsilon;
    }
    Value builtin_h_math_set_epsilon(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double epsilon = n(0);
                if (!std::isfinite(epsilon) || epsilon < 0 || epsilon >= 1)
                    throw Error(ErrorKind::vm, "comparison epsilon must be between 0 and 1 (exclusive)");
                comparison_epsilon = epsilon;
                return std::monostate{};
    }
    Value builtin_h_randomize(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto seed = fixed_seed
                    ? *fixed_seed
                    : static_cast<std::uint32_t>(
                          std::chrono::steady_clock::now().time_since_epoch().count());
                if (!fixed_seed)
                    random.seed(seed);
                return static_cast<double>(seed);
    }
    Value builtin_h_random_set_seed(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto seed = static_cast<std::uint32_t>(number(args[0]));
                fixed_seed = seed;
                random.seed(seed);
                return std::monostate{};
    }
    Value builtin_h_audio_get_recorder_count(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{audio_recorder_count()};
    }
    Value builtin_h_audio_get_recorder_info(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "audio_get_recorder_info requires a recorder index");
                const int index = number(args[0]);
                std::string device_name;
#if REGML_WITH_SDL2 && !REGML_WEB
                if (index >= 0 && index < audio_recorder_count())
                    if (const char *name = SDL_GetAudioDeviceName(index, SDL_TRUE))
                        device_name = name;
#endif
                const int map_id = next_ds++;
                auto [info, inserted] = maps.try_emplace(map_id);
                (void)inserted;
                info->second.set({true, "name"}, Value{std::move(device_name)}, false);
                info->second.set({true, "index"}, Value{std::int32_t{index}}, false);
                info->second.set({true, "data_format"}, Value{std::int32_t{4}}, false);
                info->second.set({true, "sample_rate"}, Value{std::int32_t{16000}}, false);
                info->second.set({true, "channels"}, Value{std::int32_t{1}}, false);
                return std::int32_t{map_id};
    }
    Value builtin_h_audio_start_recording(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "audio_start_recording requires a recorder index");
#if REGML_WITH_SDL2 && !REGML_WEB
                const int source_index = number(args[0]);
                if (source_index < 0 || source_index >= audio_recorder_count())
                    return std::int32_t{-1};
                const char *device_name = SDL_GetAudioDeviceName(source_index, SDL_TRUE);
                if (!device_name)
                    return std::int32_t{-1};
                const int channel = next_audio_recording_channel++;
                auto [recorder_it, inserted] = audio_recorders.try_emplace(channel);
                (void)inserted;
                auto &recorder = recorder_it->second;
                try {
                    recorder.pending.reserve(128 * 1024);
                } catch (const std::bad_alloc &) {
                    audio_recorders.erase(recorder_it);
                    return std::int32_t{-1};
                }
                SDL_AudioSpec requested{}, obtained{};
                requested.freq = 16000;
                requested.format = AUDIO_S16SYS;
                requested.channels = 1;
                requested.samples = 512;
                requested.callback = &Impl::recorder_callback;
                requested.userdata = &recorder;
                const auto device =
                    SDL_OpenAudioDevice(device_name, SDL_TRUE, &requested, &obtained,
                                        SDL_AUDIO_ALLOW_FREQUENCY_CHANGE | SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
                if (!device || obtained.format != AUDIO_S16SYS || obtained.freq <= 0 ||
                    obtained.channels == 0) {
                    if (device)
                        SDL_CloseAudioDevice(device);
                    audio_recorders.erase(recorder_it);
                    return std::int32_t{-1};
                }
                recorder.device = device;
                recorder.format = obtained;
                SDL_PauseAudioDevice(device, 0);
                return std::int32_t{channel};
#else
                return std::int32_t{-1};
#endif
    }
    Value builtin_h_audio_stop_recording(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "audio_stop_recording requires a recording channel");
#if REGML_WITH_SDL2 && !REGML_WEB
                const int channel = number(args[0]);
                if (const auto found = audio_recorders.find(channel); found != audio_recorders.end()) {
                    SDL_PauseAudioDevice(found->second.device, 1);
                    SDL_CloseAudioDevice(found->second.device);
                    audio_recorders.erase(found);
                }
#endif
                return std::monostate{};
    }
    Value builtin_h_animcurve_get(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto animation_channel_struct = [](const AnimationCurveChannel &channel) {
                StructPtr result = make_struct();
                result->variables["name"] = std::string(channel.name);
                result->variables["type"] = std::int32_t{channel.type};
                result->variables["iterations"] = static_cast<double>(channel.iterations);
                ArrayPtr points(new ArrayValue);
                points->row_lengths[0] = static_cast<std::int32_t>(channel.points.size());
                for (std::size_t i = 0; i < channel.points.size(); ++i) {
                    StructPtr point = make_struct();
                    point->variables["posx"] = channel.points[i].x;
                    point->variables["value"] = channel.points[i].value;
                    points->elements[static_cast<std::int32_t>(i)] = std::move(point);
                }
                result->variables["points"] = std::move(points);
                return result;
            };
        auto find_animation_curve = [&](const Value &value) -> const AnimationCurve * {
                if (value_is_string(value)) {
                    const auto curve_name = value_text(value);
                    const auto found =
                        std::find_if(animation_curves.begin(), animation_curves.end(),
                                     [&](const AnimationCurve &curve) { return curve.name == curve_name; });
                    return found == animation_curves.end() ? nullptr : &*found;
                }
                if (value_holds<std::int32_t>(value) || value_holds<double>(value)) {
                    const int id = number(value);
                    return id >= 0 && static_cast<std::size_t>(id) < animation_curves.size()
                               ? &animation_curves[static_cast<std::size_t>(id)]
                               : nullptr;
                }
                if (const auto structure = value_get_if<StructPtr>(&value); structure && *structure) {
                    const auto found = (*structure)->variables.find("name");
                    if (found != (*structure)->variables.end() && value_is_string(found->second)) {
                        const auto curve_name = value_text(found->second);
                        const auto curve = std::find_if(
                            animation_curves.begin(), animation_curves.end(),
                            [&](const AnimationCurve &entry) { return entry.name == curve_name; });
                        return curve == animation_curves.end() ? nullptr : &*curve;
                    }
                }
                return nullptr;
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, std::string(name) + " requires a curve");
                const auto *curve = find_animation_curve(args[0]);
                if (!curve)
                    throw Error(ErrorKind::vm, "animation curve resource does not exist");
                if (name == "animcurve_get") {
                    StructPtr result = make_struct();
                    result->variables["name"] = std::string(curve->name);
                    ArrayPtr channels(new ArrayValue);
                    channels->row_lengths[0] = static_cast<std::int32_t>(curve->channels.size());
                    for (std::size_t i = 0; i < curve->channels.size(); ++i)
                        channels->elements[static_cast<std::int32_t>(i)] =
                            animation_channel_struct(curve->channels[i]);
                    result->variables["channels"] = std::move(channels);
                    return result;
                }
                if (args.size() < 2)
                    throw Error(ErrorKind::vm, std::string(name) + " requires a channel name or index");
                std::size_t channel_index = curve->channels.size();
                if (value_is_string(args[1])) {
                    const auto channel_name = value_text(args[1]);
                    for (std::size_t i = 0; i < curve->channels.size(); ++i)
                        if (curve->channels[i].name == channel_name) {
                            channel_index = i;
                            break;
                        }
                } else if (value_holds<std::int32_t>(args[1]) ||
                           value_holds<double>(args[1])) {
                    const int index = number(args[1]);
                    if (index >= 0)
                        channel_index = static_cast<std::size_t>(index);
                }
                if (channel_index >= curve->channels.size()) {
                    if (name == "animcurve_get_channel_index")
                        return std::int32_t{-1};
                    throw Error(ErrorKind::vm, "animation curve channel does not exist");
                }
                return name == "animcurve_get_channel_index"
                           ? Value{static_cast<std::int32_t>(channel_index)}
                           : Value{animation_channel_struct(curve->channels[channel_index])};
    }
    Value builtin_h_animcurve_channel_evaluate(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto evaluate_animation_points = [](std::span<const AnimationCurvePoint> points, int type,
                                                double position) {
                if (points.empty())
                    return 0.0;
                if (points.size() == 1 || position <= points.front().x)
                    return points.front().value;
                if (position >= points.back().x)
                    return points.back().value;
                const auto upper =
                    std::upper_bound(points.begin(), points.end(), position,
                                     [](double x, const AnimationCurvePoint &point) { return x < point.x; });
                const auto right_index = static_cast<std::size_t>(upper - points.begin());
                const auto left_index = right_index - 1;
                const auto &left = points[left_index];
                const auto &right = points[right_index];
                const double span = right.x - left.x;
                if (span <= 0)
                    return right.value;
                const double t = std::clamp((position - left.x) / span, 0.0, 1.0);
                if (type == 0)
                    return left.value + (right.value - left.value) * t;
                if (type == 2) {
                    const auto cubic = [](double a, double b, double c, double d, double t_value) {
                        const double one_minus_t = 1 - t_value;
                        return one_minus_t * one_minus_t * one_minus_t * a +
                               3 * one_minus_t * one_minus_t * t_value * b +
                               3 * one_minus_t * t_value * t_value * c + t_value * t_value * t_value * d;
                    };
                    const double control_x1 = left.x + left.bezier_x1;
                    const double control_x2 = right.x + right.bezier_x0;
                    const double control_y1 = left.value + left.bezier_y1;
                    const double control_y2 = right.value + right.bezier_y0;
                    double lo = 0, hi = 1;
                    for (int i = 0; i < 24; ++i) {
                        const double mid = (lo + hi) * 0.5;
                        if (cubic(left.x, control_x1, control_x2, right.x, mid) < position)
                            lo = mid;
                        else
                            hi = mid;
                    }
                    return cubic(left.value, control_y1, control_y2, right.value, (lo + hi) * 0.5);
                }
                const auto &p0 = points[left_index == 0 ? left_index : left_index - 1];
                const auto &p3 = points[std::min(right_index + 1, points.size() - 1)];
                const double t2 = t * t, t3 = t2 * t;
                return 0.5 * ((2 * left.value) + (-p0.value + right.value) * t +
                              (2 * p0.value - 5 * left.value + 4 * right.value - p3.value) * t2 +
                              (-p0.value + 3 * left.value - 3 * right.value + p3.value) * t3);
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "animcurve_channel_evaluate requires channel and position");
                const auto channel_ptr = value_get_if<StructPtr>(&args[0]);
                if (!channel_ptr || !*channel_ptr)
                    return 0.0;
                const auto type_value = (*channel_ptr)->variables.find("type");
                const auto points_value = (*channel_ptr)->variables.find("points");
                if (type_value == (*channel_ptr)->variables.end() ||
                    points_value == (*channel_ptr)->variables.end())
                    return 0.0;
                const auto points = value_get_if<ArrayPtr>(&points_value->second);
                if (!points || !*points)
                    return 0.0;
                const auto length = (*points)->row_lengths.find(0);
                if (length == (*points)->row_lengths.end() || length->second <= 0)
                    return 0.0;
                std::vector<AnimationCurvePoint> values;
                values.reserve(static_cast<std::size_t>(length->second));
                for (std::int32_t i = 0; i < length->second; ++i) {
                    const auto *point_value = (*points)->elements.find(i);
                    const auto point_ptr =
                        point_value ? value_get_if<StructPtr>(point_value) : ValueBox<StructPtr>{};
                    if (!point_ptr || !*point_ptr)
                        continue;
                    const auto x = (*point_ptr)->variables.find("posx");
                    const auto y = (*point_ptr)->variables.find("value");
                    if (x == (*point_ptr)->variables.end() || y == (*point_ptr)->variables.end())
                        continue;
                    values.push_back({value_number(x->second), value_number(y->second)});
                }
                const double position = std::clamp(n(1), 0.0, 1.0);
                return evaluate_animation_points(values, static_cast<int>(value_number(type_value->second)),
                                                 position);
    }
    Value builtin_h_audio_falloff_set_model(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto audio_falloff_gain = [&](double x, double y, double z, double reference, double maximum,
                                          double factor) {
                if (audio_falloff_model == 0)
                    return 1.0;
                const double dx = x - audio_listener_position[0];
                const double dy = y - audio_listener_position[1];
                const double dz = z - audio_listener_position[2];
                const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!std::isfinite(distance) || !std::isfinite(reference) || !std::isfinite(maximum) ||
                    !std::isfinite(factor) || maximum <= reference || reference <= 0)
                    return distance <= std::max(0.0, maximum) ? 1.0 : 0.0;
                const bool clamped =
                    audio_falloff_model == 2 || audio_falloff_model == 5 || audio_falloff_model == 7;
                const bool scaled = audio_falloff_model == 3 || audio_falloff_model == 8;
                const double d =
                    clamped ? std::clamp(distance, reference, maximum) : std::min(distance, maximum);
                double gain = 1;
                switch (audio_falloff_model) {
                case 1:
                case 2:
                case 3:
                    gain = reference / (reference + factor * (d - reference));
                    break;
                case 4:
                case 5:
                    gain = 1 - factor * (d - reference) / (maximum - reference);
                    break;
                case 6:
                case 7:
                case 8:
                    gain = std::pow(d / reference, -factor);
                    break;
                default:
                    return 1.0;
                }
                gain = std::clamp(gain, 0.0, 1.0);
                if (scaled && distance > reference && maximum > 0) {
                    const double remaining =
                        std::clamp((maximum - distance) / (maximum - reference), 0.0, 1.0);
                    gain *= std::pow(remaining, distance / maximum);
                }
                return gain;
            };
        auto refresh_audio_emitter = [&](AudioEmitterState &emitter) {
                std::erase_if(emitter.voices, [&](const auto &entry) {
                    const int voice = entry.first;
                    if (!audio.playing(voice) && !audio.is_paused(voice))
                        return true;
                    audio.gain(voice,
                               entry.second[0] * emitter.gain *
                                   audio_falloff_gain(emitter.x, emitter.y, emitter.z, emitter.falloff_ref,
                                                      emitter.falloff_max, emitter.falloff_factor));
                    audio.pitch(voice, entry.second[1] * emitter.pitch);
                    return false;
                });
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio_falloff_model = std::clamp(number(args[0]), 0, 8);
                for (auto &[id, emitter] : audio_emitters)
                    refresh_audio_emitter(emitter);
                return std::monostate{};
    }
    Value builtin_h_audio_emitter_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_audio_emitter++;
                audio_emitters.try_emplace(id);
                return std::int32_t{id};
    }
    Value builtin_h_audio_emitter_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio_emitters.contains(number(args[0]));
    }
    Value builtin_h_audio_emitter_free(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                if (const auto emitter = audio_emitters.find(id); emitter != audio_emitters.end()) {
                    for (const auto &[voice, properties] : emitter->second.voices)
                        audio.stop(voice);
                    audio_emitters.erase(emitter);
                }
                return std::monostate{};
    }
    Value builtin_h_audio_listener_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto audio_falloff_gain = [&](double x, double y, double z, double reference, double maximum,
                                          double factor) {
                if (audio_falloff_model == 0)
                    return 1.0;
                const double dx = x - audio_listener_position[0];
                const double dy = y - audio_listener_position[1];
                const double dz = z - audio_listener_position[2];
                const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!std::isfinite(distance) || !std::isfinite(reference) || !std::isfinite(maximum) ||
                    !std::isfinite(factor) || maximum <= reference || reference <= 0)
                    return distance <= std::max(0.0, maximum) ? 1.0 : 0.0;
                const bool clamped =
                    audio_falloff_model == 2 || audio_falloff_model == 5 || audio_falloff_model == 7;
                const bool scaled = audio_falloff_model == 3 || audio_falloff_model == 8;
                const double d =
                    clamped ? std::clamp(distance, reference, maximum) : std::min(distance, maximum);
                double gain = 1;
                switch (audio_falloff_model) {
                case 1:
                case 2:
                case 3:
                    gain = reference / (reference + factor * (d - reference));
                    break;
                case 4:
                case 5:
                    gain = 1 - factor * (d - reference) / (maximum - reference);
                    break;
                case 6:
                case 7:
                case 8:
                    gain = std::pow(d / reference, -factor);
                    break;
                default:
                    return 1.0;
                }
                gain = std::clamp(gain, 0.0, 1.0);
                if (scaled && distance > reference && maximum > 0) {
                    const double remaining =
                        std::clamp((maximum - distance) / (maximum - reference), 0.0, 1.0);
                    gain *= std::pow(remaining, distance / maximum);
                }
                return gain;
            };
        auto refresh_audio_emitter = [&](AudioEmitterState &emitter) {
                std::erase_if(emitter.voices, [&](const auto &entry) {
                    const int voice = entry.first;
                    if (!audio.playing(voice) && !audio.is_paused(voice))
                        return true;
                    audio.gain(voice,
                               entry.second[0] * emitter.gain *
                                   audio_falloff_gain(emitter.x, emitter.y, emitter.z, emitter.falloff_ref,
                                                      emitter.falloff_max, emitter.falloff_factor));
                    audio.pitch(voice, entry.second[1] * emitter.pitch);
                    return false;
                });
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio_listener_position = {n(0), n(1), n(2)};
                for (auto &[id, emitter] : audio_emitters)
                    refresh_audio_emitter(emitter);
                return std::monostate{};
    }
    Value builtin_h_audio_listener_orientation(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                for (std::size_t i = 0; i < audio_listener_orientation.size(); ++i)
                    audio_listener_orientation[i] = n(i);
                return std::monostate{};
    }
    Value builtin_h_audio_emitter_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto audio_falloff_gain = [&](double x, double y, double z, double reference, double maximum,
                                          double factor) {
                if (audio_falloff_model == 0)
                    return 1.0;
                const double dx = x - audio_listener_position[0];
                const double dy = y - audio_listener_position[1];
                const double dz = z - audio_listener_position[2];
                const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!std::isfinite(distance) || !std::isfinite(reference) || !std::isfinite(maximum) ||
                    !std::isfinite(factor) || maximum <= reference || reference <= 0)
                    return distance <= std::max(0.0, maximum) ? 1.0 : 0.0;
                const bool clamped =
                    audio_falloff_model == 2 || audio_falloff_model == 5 || audio_falloff_model == 7;
                const bool scaled = audio_falloff_model == 3 || audio_falloff_model == 8;
                const double d =
                    clamped ? std::clamp(distance, reference, maximum) : std::min(distance, maximum);
                double gain = 1;
                switch (audio_falloff_model) {
                case 1:
                case 2:
                case 3:
                    gain = reference / (reference + factor * (d - reference));
                    break;
                case 4:
                case 5:
                    gain = 1 - factor * (d - reference) / (maximum - reference);
                    break;
                case 6:
                case 7:
                case 8:
                    gain = std::pow(d / reference, -factor);
                    break;
                default:
                    return 1.0;
                }
                gain = std::clamp(gain, 0.0, 1.0);
                if (scaled && distance > reference && maximum > 0) {
                    const double remaining =
                        std::clamp((maximum - distance) / (maximum - reference), 0.0, 1.0);
                    gain *= std::pow(remaining, distance / maximum);
                }
                return gain;
            };
        auto refresh_audio_emitter = [&](AudioEmitterState &emitter) {
                std::erase_if(emitter.voices, [&](const auto &entry) {
                    const int voice = entry.first;
                    if (!audio.playing(voice) && !audio.is_paused(voice))
                        return true;
                    audio.gain(voice,
                               entry.second[0] * emitter.gain *
                                   audio_falloff_gain(emitter.x, emitter.y, emitter.z, emitter.falloff_ref,
                                                      emitter.falloff_max, emitter.falloff_factor));
                    audio.pitch(voice, entry.second[1] * emitter.pitch);
                    return false;
                });
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &emitter = audio_emitters.at(number(args[0]));
                if (name == "audio_emitter_position") {
                    emitter.x = n(1);
                    emitter.y = n(2);
                    emitter.z = n(3);
                    refresh_audio_emitter(emitter);
                } else if (name == "audio_emitter_velocity") {
                    emitter.vx = n(1);
                    emitter.vy = n(2);
                    emitter.vz = n(3);
                } else if (name == "audio_emitter_falloff") {
                    emitter.falloff_ref = n(1);
                    emitter.falloff_max = n(2);
                    emitter.falloff_factor = n(3);
                    refresh_audio_emitter(emitter);
                } else if (name == "audio_emitter_gain") {
                    emitter.gain = n(1);
                    refresh_audio_emitter(emitter);
                } else if (name == "audio_emitter_pitch") {
                    emitter.pitch = n(1);
                    refresh_audio_emitter(emitter);
                } else if (name == "audio_emitter_get_gain")
                    return emitter.gain;
                else if (name == "audio_emitter_get_pitch")
                    return emitter.pitch;
                else if (name == "audio_emitter_get_x")
                    return emitter.x;
                else if (name == "audio_emitter_get_y")
                    return emitter.y;
                else if (name == "audio_emitter_get_z")
                    return emitter.z;
                else if (name == "audio_emitter_get_vx")
                    return emitter.vx;
                else if (name == "audio_emitter_get_vy")
                    return emitter.vy;
                else
                    return emitter.vz;
                return std::monostate{};
    }
    Value builtin_h_audio_play_sound_on(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto audio_falloff_gain = [&](double x, double y, double z, double reference, double maximum,
                                          double factor) {
                if (audio_falloff_model == 0)
                    return 1.0;
                const double dx = x - audio_listener_position[0];
                const double dy = y - audio_listener_position[1];
                const double dz = z - audio_listener_position[2];
                const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!std::isfinite(distance) || !std::isfinite(reference) || !std::isfinite(maximum) ||
                    !std::isfinite(factor) || maximum <= reference || reference <= 0)
                    return distance <= std::max(0.0, maximum) ? 1.0 : 0.0;
                const bool clamped =
                    audio_falloff_model == 2 || audio_falloff_model == 5 || audio_falloff_model == 7;
                const bool scaled = audio_falloff_model == 3 || audio_falloff_model == 8;
                const double d =
                    clamped ? std::clamp(distance, reference, maximum) : std::min(distance, maximum);
                double gain = 1;
                switch (audio_falloff_model) {
                case 1:
                case 2:
                case 3:
                    gain = reference / (reference + factor * (d - reference));
                    break;
                case 4:
                case 5:
                    gain = 1 - factor * (d - reference) / (maximum - reference);
                    break;
                case 6:
                case 7:
                case 8:
                    gain = std::pow(d / reference, -factor);
                    break;
                default:
                    return 1.0;
                }
                gain = std::clamp(gain, 0.0, 1.0);
                if (scaled && distance > reference && maximum > 0) {
                    const double remaining =
                        std::clamp((maximum - distance) / (maximum - reference), 0.0, 1.0);
                    gain *= std::pow(remaining, distance / maximum);
                }
                return gain;
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &emitter = audio_emitters.at(number(args[0]));
                const int voice = audio.play(number(args[1]), n(2) != 0, n(3));
                if (voice >= 0) {
                    const double base_gain = args.size() > 4 ? n(4) : 1.0;
                    const double base_pitch = args.size() > 6 ? std::max(0.0001, n(6)) : 1.0;
                    emitter.voices[voice] = {base_gain, base_pitch};
                    audio.gain(voice,
                               base_gain * emitter.gain *
                                   audio_falloff_gain(emitter.x, emitter.y, emitter.z, emitter.falloff_ref,
                                                      emitter.falloff_max, emitter.falloff_factor));
                    audio.pitch(voice, base_pitch * emitter.pitch);
                    if (args.size() > 5)
                        audio.position(voice, n(5));
                }
                return std::int32_t{voice};
    }
    Value builtin_h_audio_play_sound_at(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto audio_falloff_gain = [&](double x, double y, double z, double reference, double maximum,
                                          double factor) {
                if (audio_falloff_model == 0)
                    return 1.0;
                const double dx = x - audio_listener_position[0];
                const double dy = y - audio_listener_position[1];
                const double dz = z - audio_listener_position[2];
                const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!std::isfinite(distance) || !std::isfinite(reference) || !std::isfinite(maximum) ||
                    !std::isfinite(factor) || maximum <= reference || reference <= 0)
                    return distance <= std::max(0.0, maximum) ? 1.0 : 0.0;
                const bool clamped =
                    audio_falloff_model == 2 || audio_falloff_model == 5 || audio_falloff_model == 7;
                const bool scaled = audio_falloff_model == 3 || audio_falloff_model == 8;
                const double d =
                    clamped ? std::clamp(distance, reference, maximum) : std::min(distance, maximum);
                double gain = 1;
                switch (audio_falloff_model) {
                case 1:
                case 2:
                case 3:
                    gain = reference / (reference + factor * (d - reference));
                    break;
                case 4:
                case 5:
                    gain = 1 - factor * (d - reference) / (maximum - reference);
                    break;
                case 6:
                case 7:
                case 8:
                    gain = std::pow(d / reference, -factor);
                    break;
                default:
                    return 1.0;
                }
                gain = std::clamp(gain, 0.0, 1.0);
                if (scaled && distance > reference && maximum > 0) {
                    const double remaining =
                        std::clamp((maximum - distance) / (maximum - reference), 0.0, 1.0);
                    gain *= std::pow(remaining, distance / maximum);
                }
                return gain;
            };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double x = n(1), y = n(2), z = n(3);
                const double reference = n(4), maximum = n(5), factor = n(6);
                const int voice = audio.play(number(args[0]), n(7) != 0, n(8));
                if (voice >= 0) {
                    const double gain = args.size() > 9 ? n(9) : 1.0;
                    audio.gain(voice, gain * audio_falloff_gain(x, y, z, reference, maximum, factor));
                    if (args.size() > 10)
                        audio.position(voice, n(10));
                    if (args.size() > 11)
                        audio.pitch(voice, std::max(0.0001, n(11)));
                }
                return std::int32_t{voice};
    }
    Value builtin_h_audio_set_master_gain(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto listener = static_cast<int>(n(0));
                const auto gain = n(1);
                if (listener == 0) {
                    if (!std::isfinite(gain))
                        throw Error(ErrorKind::vm, "master audio gain must be finite");
                    audio_master_gain.store(static_cast<float>(std::clamp(gain, 0.0, 1.0)),
                                            std::memory_order_relaxed);
                }
                return std::monostate{};
    }
    Value builtin_h_audio_master_gain(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto gain = n(0);
                if (!std::isfinite(gain))
                    throw Error(ErrorKind::vm, "master audio gain must be finite");
                audio_master_gain.store(static_cast<float>(std::clamp(gain, 0.0, 1.0)),
                                        std::memory_order_relaxed);
                return std::monostate{};
    }
    Value builtin_h_audio_group_load(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.load_group(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_group_is_loaded(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.group_is_loaded(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_group_set_gain(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.group_gain(static_cast<int>(n(0)), n(1), args.size() > 2 ? n(2) : 0);
                return std::monostate{};
    }
    Value builtin_h_audio_group_get_gain(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.group_gain(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_channel_num(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.channel_limit(static_cast<int>(n(0)));
                return std::monostate{};
    }
    Value builtin_h_audio_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.sound_exists(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_get_name(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::string(audio.sound_name(static_cast<int>(n(0))));
    }
    Value builtin_h_audio_create_stream(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{audio.create_stream(text(0))};
    }
    Value builtin_h_audio_play_sound(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{audio.play(static_cast<int>(n(0)), n(2) > 0.5, n(1))};
    }
    Value builtin_h_audio_stop_sound(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.stop(static_cast<int>(n(0)));
                return std::monostate{};
    }
    Value builtin_h_audio_stop_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.stop(-1);
                return std::monostate{};
    }
    Value builtin_h_audio_pause_sound(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.pause(static_cast<int>(n(0)), name == "audio_pause_sound");
                return std::monostate{};
    }
    Value builtin_h_audio_pause_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.pause(-1, name == "audio_pause_all");
                return std::monostate{};
    }
    Value builtin_h_audio_is_playing(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.playing(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_is_paused(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.is_paused(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_sound_get_gain(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.gain(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_sound_gain(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.gain(static_cast<int>(n(0)), n(1));
                return std::monostate{};
    }
    Value builtin_h_audio_sound_pitch(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.pitch(static_cast<int>(n(0)), n(1));
                return std::monostate{};
    }
    Value builtin_h_audio_sound_get_pitch(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.pitch(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_sound_length(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.length(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_sound_get_track_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return audio.position(static_cast<int>(n(0)));
    }
    Value builtin_h_audio_sound_set_track_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                audio.position(static_cast<int>(n(0)), n(1));
                return std::monostate{};
    }
    Value builtin_h_sprite_prefetch(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.prefetch(static_cast<int>(n(0)));
                return std::int32_t{0};
    }
    Value builtin_h_texture_prefetch(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (!args.empty() && value_is_string(args[0])) {
                    const auto group = text(0);
                    if (assets.prefetch_texture_group(group))
                        loaded_texture_groups.insert(group);
                    return std::monostate{};
                }
                const auto found = sprite_textures.find(static_cast<int>(n(0)));
                if (found != sprite_textures.end())
                    assets.prefetch(found->second.first);
                return std::monostate{};
    }
    Value builtin_h_texture_is_ready(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (!args.empty() && value_is_string(args[0]))
                    return loaded_texture_groups.contains(text(0));
                return sprite_textures.contains(static_cast<int>(n(0))) ||
                       (texture_surfaces.contains(static_cast<int>(n(0))) &&
                        surface_exists(texture_surfaces.at(static_cast<int>(n(0)))));
    }
    Value builtin_h_texture_flush(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (!args.empty() && value_is_string(args[0])) {
                    const auto group = text(0);
                    assets.flush_texture_group(group);
                    loaded_texture_groups.erase(group);
                }
                return std::monostate{};
    }
    Value builtin_h_texturegroup_get_textures(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return ArrayPtr(new ArrayValue);
    }
    Value builtin_h_sprite_get_texture(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{sprite_texture_handle(static_cast<int>(n(0)), n(1))};
    }
    Value builtin_h_sprite_get_uvs(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                int sprite_id = -1;
                double frame = 0;
                if (name == "sprite_get_uvs") {
                    sprite_id = number(args[0]);
                    frame = args.size() > 1 ? n(1) : 0;
                } else if (const auto texture = sprite_textures.find(number(args[0]));
                           texture != sprite_textures.end()) {
                    sprite_id = texture->second.first;
                    frame = texture->second.second;
                }
                std::array<double, 8> values{};
                if (sprite_id >= 0) {
                    values = assets.sprite_uvs(sprite_id, frame);
                } else if (name == "texture_get_uvs") {
                    const int texture_handle = number(args[0]);
                    if (const auto surface = texture_surfaces.find(texture_handle);
                        surface != texture_surfaces.end() && surface_exists(surface->second))
                        values = {0, 0, 1, 1, 0, 0, 1, 1};
                }
                ArrayPtr result(new ArrayValue);
                result->row_lengths[0] = static_cast<std::int32_t>(values.size());
                for (std::size_t index = 0; index < values.size(); ++index)
                    result->elements[static_cast<std::int32_t>(index)] = values[index];
                return result;
    }
    Value builtin_h_texture_get_texel_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto texture = sprite_textures.find(number(args[0]));
                double texel_width = 0.0;
                double texel_height = 0.0;
                if (texture != sprite_textures.end()) {
                    assets.texture_texel_size(texture->second.first, texture->second.second, texel_width,
                                              texel_height);
                } else if (const auto surface = texture_surfaces.find(number(args[0]));
                           surface != texture_surfaces.end() && surface_exists(surface->second)) {
                    const auto &canvas = surface->second == 0 ? this->canvas : surfaces.at(surface->second);
                    texel_width = canvas.width() > 0 ? 1.0 / canvas.width() : 0.0;
                    texel_height = canvas.height() > 0 ? 1.0 / canvas.height() : 0.0;
                } else {
                    return 0.0;
                }
                if (name == "texture_get_texel_width")
                    return texel_width;
                if (name == "texture_get_texel_height")
                    return texel_height;
                return name == "texture_get_width" ? (texel_width > 0 ? 1.0 / texel_width : 0.0)
                                                   : (texel_height > 0 ? 1.0 / texel_height : 0.0);
    }
    Value builtin_h_gpu_set_texrepeat(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const std::size_t val_idx = name.ends_with("_ext") ? 1 : 0;
                gpu_texture_repeat = args.size() <= val_idx || n(val_idx) != 0;
                return std::monostate{};
    }
    Value builtin_h_gpu_get_texrepeat(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return gpu_texture_repeat;
    }
    Value builtin_h_gpu_set_texfilter(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::monostate{};
    }
    Value builtin_h_gpu_get_texfilter(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return false;
    }
    REGML_TWL Value builtin_h_layer_background_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto *layer = find_layer(layer_id_argument(0));
                const int sprite_id = static_cast<int>(n(1));
                if (!layer || (sprite_id != -1 && !assets.sprite_exists(sprite_id)))
                    return std::int32_t{-1};
                LayerBackground background;
                background.id = next_layer_element_id++;
                background.sprite = sprite_id;
                layer->backgrounds.push_back(background);
                return std::int32_t{background.id};
    }
    REGML_TWL Value builtin_h_layer_background_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        auto find_layer_background = [&](int id) -> std::pair<RoomLayer *, LayerBackground *> { return builtin_find_layer_background(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto element = find_layer_background(static_cast<int>(n(1)));
                return element.second && element.first && element.first->id == layer_id_argument(0);
    }
    REGML_TWL Value builtin_h_layer_background_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int layer_id = layer_id_argument(0), element_id = static_cast<int>(n(1));
                if (auto *layer = find_layer(layer_id))
                    std::erase_if(layer->backgrounds, [element_id](const LayerBackground &background) {
                        return background.id == element_id;
                    });
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_background_get_id(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        auto find_layer_background = [&](int id) -> std::pair<RoomLayer *, LayerBackground *> { return builtin_find_layer_background(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (const auto *layer = find_layer(layer_id_argument(0)))
                    return std::int32_t{layer->backgrounds.empty() ? -1 : layer->backgrounds.front().id};
                if (!value_is_string(args[0]))
                    if (const auto background = find_layer_background(static_cast<int>(n(0))); background.second)
                        return std::int32_t{background.second->id};
                return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_layer_background_get_sprite(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_background = [&](int id) -> std::pair<RoomLayer *, LayerBackground *> { return builtin_find_layer_background(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto background = find_layer_background(static_cast<int>(n(0)));
                if (!background.second)
                    return name == "layer_background_get_sprite" ? Value{std::int32_t{-1}} : Value{0.0};
                const auto &value = *background.second;
                if (name == "layer_background_get_sprite")
                    return std::int32_t{value.sprite};
                if (name == "layer_background_get_index")
                    return value.frame;
                if (name == "layer_background_get_blend")
                    return std::int32_t{static_cast<int>(value.color & 0xffffffU)};
                if (name == "layer_background_get_alpha")
                    return static_cast<double>((value.color >> 24) & 0xff) / 255.0;
                if (name == "layer_background_get_htiled")
                    return value.htiled;
                if (name == "layer_background_get_vtiled")
                    return value.vtiled;
                if (name == "layer_background_get_stretch")
                    return value.stretch;
                if (name == "layer_background_get_xscale")
                    return value.sx;
                if (name == "layer_background_get_yscale")
                    return value.sy;
                if (name == "layer_background_get_speed")
                    return value.speed;
                return value.visible;
    }
    REGML_TWL Value builtin_h_layer_background_change(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_background = [&](int id) -> std::pair<RoomLayer *, LayerBackground *> { return builtin_find_layer_background(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto background = find_layer_background(static_cast<int>(n(0)));
                if (background.second) {
                    auto &value = *background.second;
                    const double setting = n(1);
                    if (name == "layer_background_change" || name == "layer_background_sprite") {
                        const int sprite_id = static_cast<int>(setting);
                        if (sprite_id == -1 || assets.sprite_exists(sprite_id)) {
                            value.sprite = sprite_id;
                            value.frame = 0;
                        }
                    } else if (name == "layer_background_blend")
                        value.color =
                            (value.color & 0xff000000U) | (static_cast<unsigned>(setting) & 0xffffffU);
                    else if (name == "layer_background_alpha")
                        value.color = (value.color & 0x00ffffffU) |
                                      (static_cast<unsigned>(std::clamp(setting, 0.0, 1.0) * 255) << 24);
                    else if (name == "layer_background_htiled")
                        value.htiled = setting != 0;
                    else if (name == "layer_background_vtiled")
                        value.vtiled = setting != 0;
                    else if (name == "layer_background_stretch")
                        value.stretch = setting != 0;
                    else if (name == "layer_background_xscale")
                        value.sx = setting;
                    else if (name == "layer_background_yscale")
                        value.sy = setting;
                    else if (name == "layer_background_visible")
                        value.visible = setting != 0;
                    else if (name == "layer_background_index")
                        value.frame = setting;
                    else if (name == "layer_background_speed")
                        value.speed = setting;
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_get_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto make_id_array = [](const std::vector<int> &ids) { return builtin_make_id_array(ids); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::vector<int> ids;
                if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
                    const auto &current = rooms[static_cast<std::size_t>(current_room)];
                    ids.reserve(current.layers.size());
                    for (const auto &layer : current.layers)
                        ids.push_back(layer.id);
                }
                return make_id_array(ids);
    }
    REGML_TWL Value builtin_h_layer_get_id(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
                    const auto &current = rooms[static_cast<std::size_t>(current_room)];
                    const auto found =
                        std::find_if(current.layers.begin(), current.layers.end(),
                                     [&](const RoomLayer &layer) { return layer.name == text(0); });
                    if (found != current.layers.end())
                        return std::int32_t{found->id};
                }
                return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_layer_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return find_layer(layer_id_argument(0)) != nullptr;
    }
    REGML_TWL Value builtin_h_layer_set_visible(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (auto *layer = find_layer(layer_id_argument(0)))
                    layer->visible = n(1) != 0;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_get_visible(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *layer = find_layer(layer_id_argument(0));
                return layer && layer->visible;
    }
    REGML_TWL Value builtin_h_layer_get_name(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *layer = find_layer(layer_id_argument(0));
                return layer ? Value{layer->name} : Value{std::string{}};
    }
    REGML_TWL Value builtin_h_layer_get_depth(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *layer = find_layer(layer_id_argument(0));
                return std::int32_t{layer ? layer->depth : 0};
    }
    REGML_TWL Value builtin_h_layer_depth(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int layer_id = layer_id_argument(0);
                const int depth = static_cast<int>(n(1));
                if (auto *layer = find_layer(layer_id)) {
                    layer->depth = depth;
                    for (const auto &instance : instances)
                        if (instance->alive && !instance->manual_depth &&
                            number(instance->var_at("layer")) == layer_id)
                            instance->var_ref("depth") = depth;
                    if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
                        auto &tiles = rooms[static_cast<std::size_t>(current_room)].tiles;
                        for (auto &tile : tiles)
                            if (tile.layer_id == layer_id)
                                tile.depth = depth;
                        std::stable_sort(tiles.begin(), tiles.end(), [](const Tile &left, const Tile &right) {
                            return left.depth > right.depth;
                        });
                    }
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        auto move_layer = [&](RoomLayer &layer, double x, double y) { builtin_move_layer(layer, x, y); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (auto *layer = find_layer(layer_id_argument(0))) {
                    const auto x = name == "layer_x" ? n(1) : layer->x;
                    const auto y = name == "layer_y" ? n(1) : layer->y;
                    move_layer(*layer, x, y);
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_hspeed(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (auto *layer = find_layer(layer_id_argument(0))) {
                    if (name == "layer_hspeed")
                        layer->hspeed = n(1);
                    else
                        layer->vspeed = n(1);
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_get_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *layer = find_layer(layer_id_argument(0));
                if (!layer)
                    return 0.0;
                if (name == "layer_get_x")
                    return layer->x;
                if (name == "layer_get_y")
                    return layer->y;
                if (name == "layer_get_hspeed")
                    return layer->hspeed;
                return layer->vspeed;
    }
    REGML_TWL Value builtin_h_layer_force_draw_depth(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                force_draw_depth = n(0) != 0;
                forced_depth = static_cast<int>(n(1));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_is_draw_depth_forced(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return force_draw_depth;
    }
    REGML_TWL Value builtin_h_layer_get_forced_depth(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return force_draw_depth ? forced_depth : 0;
    }
    REGML_TWL Value builtin_h_layer_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (current_room < 0 || static_cast<std::size_t>(current_room) >= rooms.size())
                    return std::monostate{};
                auto &current = rooms[static_cast<std::size_t>(current_room)];
                const int layer_id = layer_id_argument(0);
                const auto found = current.layer_indices.find(layer_id);
                if (found == current.layer_indices.end())
                    return std::monostate{};
                const auto instance_ids = current.layers[found->second].instances;
                for (const int instance_id : instance_ids) {
                    const auto instance = find_alive_instance_by_id(instance_id);
                    if (instance) {
                        event(instance, 1, 0);
                        instance->alive = false;
                    }
                }
                std::erase_if(current.tiles,
                              [layer_id](const Tile &tile) { return tile.layer_id == layer_id; });
                std::erase_if(current.layers,
                              [layer_id](const RoomLayer &layer) { return layer.id == layer_id; });
                current.layer_indices.clear();
                for (std::size_t i = 0; i < current.layers.size(); ++i)
                    current.layer_indices.try_emplace(current.layers[i].id, i);
                ++current.layer_layout_version;
                hidden_tile_layers.erase(layer_id);
                if (tile_layer_offsets.erase(layer_id) != 0)
                    ++tile_layer_global_version;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_shader(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (auto *layer = find_layer(layer_id_argument(0)))
                    layer->shader = static_cast<int>(n(1));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_script_begin(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (auto *layer = find_layer(layer_id_argument(0))) {
                    Value script = args.size() > 1 ? args[1] : Value{std::monostate{}};
                    if (const auto id = value_get_if<std::int32_t>(&script); id && *id == -1)
                        script = std::monostate{};
                    if (name == "layer_script_begin")
                        layer->begin_script = std::move(script);
                    else
                        layer->end_script = std::move(script);
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_get_id_at_depth(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto make_id_array = [](const std::vector<int> &ids) { return builtin_make_id_array(ids); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int depth = static_cast<int>(n(0));
                std::vector<int> ids;
                if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
                    const auto &current = rooms[static_cast<std::size_t>(current_room)];
                    for (const auto &layer : current.layers)
                        if (layer.depth == depth)
                            ids.push_back(layer.id);
                }
                if (ids.empty())
                    ids.push_back(-1);
                return make_id_array(ids);
    }
    REGML_TWL Value builtin_h_layer_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (current_room < 0 || static_cast<std::size_t>(current_room) >= rooms.size())
                    return std::int32_t{-1};
                RoomLayer layer;
                layer.id = next_dynamic_layer_id++;
                layer.depth = static_cast<int>(n(0));
                layer.type = 3;
                layer.name = args.size() > 1 ? text(1) : std::string{};
                auto &current = rooms[static_cast<std::size_t>(current_room)];
                current.layers.push_back(std::move(layer));
                current.layer_indices.try_emplace(current.layers.back().id, current.layers.size() - 1);
                ++current.layer_layout_version;
                return std::int32_t{next_dynamic_layer_id - 1};
    }
    REGML_TWL Value builtin_h_layer_tilemap_get_id(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *layer = find_layer(layer_id_argument(0));
                return std::int32_t{layer ? layer->tile_element_id : -1};
    }
    REGML_TWL Value builtin_h_layer_tilemap_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *layer = find_layer(layer_id_argument(0));
                return layer && layer->tile_element_id == static_cast<int>(n(1));
    }
    Value builtin_h_draw_tile(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 5)
                    throw Error(ErrorKind::vm,
                                "draw_tile requires a tileset, tile data, frame, and position");
                const int tileset = number(args[0]);
                const auto tile_data = uint32_number(args[1]);
                const auto tile_index = tile_data & 0x7ffffU;
                if (tile_index == 0)
                    return std::int32_t{0};
                const double frame_value = std::floor(value_number(args[2]));
                const auto frame =
                    std::isfinite(frame_value) && frame_value > 0
                        ? static_cast<std::size_t>(std::min(
                              frame_value, static_cast<double>(std::numeric_limits<std::uint32_t>::max())))
                        : std::size_t{0};
                const auto source = assets.background_tile_source(tileset, tile_index, 0, frame);
                if (!source)
                    return std::int32_t{0};
                const auto alpha = static_cast<unsigned>(std::clamp(draw_alpha, 0.0, 1.0) * 255.0 + 0.5);
                const auto color = (draw_color & 0x00ffffffU) | (alpha << 24);
                assets.draw_tile(current_canvas(), tileset, source->x, source->y, source->width,
                                 source->height, value_number(args[3]), value_number(args[4]), 1, 1, color,
                                 tile_data);
                return std::int32_t{0};
    }
    Value builtin_h_draw_tilemap(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_tilemap_layer = [&](int id) -> RoomLayer * { return builtin_find_tilemap_layer(id); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 3)
                    throw Error(ErrorKind::vm, "draw_tilemap requires a tilemap ID and position");
                const int tilemap_id = static_cast<int>(n(0));
                const auto *layer = find_tilemap_layer(tilemap_id);
                if (!layer || current_room < 0 || static_cast<std::size_t>(current_room) >= rooms.size())
                    return std::monostate{};

                const double draw_x = n(1), draw_y = n(2);
                const int cell_width = layer->tile_width;
                const int cell_height = layer->tile_height;
                if (cell_width <= 0 || cell_height <= 0)
                    return std::monostate{};

                const auto elapsed_us =
                    static_cast<std::uint64_t>(std::max(0.0, value_number(engine["current_time"])) * 1000.0);
                for (const auto &tile : rooms[static_cast<std::size_t>(current_room)].tiles) {
                    if (tile.element_id != tilemap_id || tile.cell_x < 0 || tile.cell_y < 0)
                        continue;
                    int source_x = tile.source_x;
                    int source_y = tile.source_y;
                    if (tile.modern_tileset) {
                        const auto source =
                            assets.background_tile_source(tile.id, tile.tileset_index, elapsed_us);
                        if (!source)
                            continue;
                        source_x = source->x;
                        source_y = source->y;
                    }
                    assets.draw_tile(current_canvas(), tile.id, source_x, source_y, tile.width, tile.height,
                                     draw_x + static_cast<double>(tile.cell_x) * cell_width,
                                     draw_y + static_cast<double>(tile.cell_y) * cell_height, 1, 1,
                                     tile.color, tile.tile_data);
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_tilemap_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_tilemap_layer = [&](int id) -> RoomLayer * { return builtin_find_tilemap_layer(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 4)
                    throw Error(ErrorKind::vm, std::string(name) + " requires tile data and coordinates");
                auto *layer = find_tilemap_layer(static_cast<int>(n(0)));
                if (!layer)
                    return false;
                auto &offset = tile_layer_offsets[layer->id];
                const double map_x = layer->x - layer->origin_x + offset.first;
                const double map_y = layer->y - layer->origin_y + offset.second;
                int cell_x, cell_y;
                if (name == "tilemap_set") {
                    cell_x = static_cast<int>(std::floor(n(2)));
                    cell_y = static_cast<int>(std::floor(n(3)));
                } else {
                    if (layer->tile_width <= 0 || layer->tile_height <= 0)
                        return false;
                    cell_x = static_cast<int>(std::floor((n(2) - map_x) / layer->tile_width));
                    cell_y = static_cast<int>(std::floor((n(3) - map_y) / layer->tile_height));
                }
                if (cell_x < 0 || cell_y < 0 || cell_x >= layer->tilemap_width ||
                    cell_y >= layer->tilemap_height)
                    return false;
                auto &tiles = rooms[static_cast<std::size_t>(current_room)].tiles;
                const auto existing = std::find_if(tiles.begin(), tiles.end(), [&](const Tile &tile) {
                    return tile.element_id == layer->tile_element_id && tile.cell_x == cell_x &&
                           tile.cell_y == cell_y;
                });
                const auto data = uint32_number(args[1]);
                const auto index = data & 0x7ffffU;
                if (index == 0) {
                    if (existing != tiles.end())
                        tiles.erase(existing);
                    return true;
                }
                const auto source = assets.background_tile_source(layer->tile_set, index);
                if (!source)
                    return false;
                Tile tile;
                tile.id = layer->tile_set;
                tile.element_id = layer->tile_element_id;
                tile.cell_x = cell_x;
                tile.cell_y = cell_y;
                tile.tile_data = data;
                // Tile coordinates are layer-local; draw_tile() applies the layer
                // position and origin when it renders the tile.
                tile.x = static_cast<double>(cell_x) * source->width;
                tile.y = static_cast<double>(cell_y) * source->height;
                tile.depth = layer->depth;
                tile.source_x = source->x;
                tile.source_y = source->y;
                tile.width = source->width;
                tile.height = source->height;
                tile.layer_id = layer->id;
                tile.tileset_index = index;
                tile.transform = data & ((1U << 28) | (1U << 29) | (1U << 30));
                tile.modern_tileset = true;
                layer->tile_width = source->width;
                layer->tile_height = source->height;
                if (existing == tiles.end()) {
                    // The room draw loop consumes this vector in descending depth order.
                    // Keep runtime-created cells in that order too, so a platform swap
                    // cannot make the remaining map draw after unrelated foregrounds.
                    const auto insert_at =
                        std::upper_bound(tiles.begin(), tiles.end(), tile.depth,
                                         [](int depth, const Tile &entry) { return depth > entry.depth; });
                    tiles.insert(insert_at, std::move(tile));
                } else {
                    *existing = std::move(tile);
                }
                return true;
    }
    REGML_TWL Value builtin_h_tilemap_clear(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_tilemap_layer = [&](int id) -> RoomLayer * { return builtin_find_tilemap_layer(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto *layer = find_tilemap_layer(static_cast<int>(n(0)));
                if (!layer)
                    return std::monostate{};
                if (name == "tilemap_clear") {
                    auto &tiles = rooms[static_cast<std::size_t>(current_room)].tiles;
                    std::erase_if(
                        tiles, [&](const Tile &tile) { return tile.element_id == layer->tile_element_id; });
                    return std::monostate{};
                }
                if (name == "tilemap_set_width" || name == "tilemap_set_height") {
                    const int size = std::clamp(number(n(1)), 0, 32000);
                    if (name == "tilemap_set_width")
                        layer->tilemap_width = size;
                    else
                        layer->tilemap_height = size;
                    auto &tiles = rooms[static_cast<std::size_t>(current_room)].tiles;
                    std::erase_if(tiles, [&](const Tile &tile) {
                        return tile.element_id == layer->tile_element_id &&
                               (tile.cell_x < 0 || tile.cell_y < 0 || tile.cell_x >= layer->tilemap_width ||
                                tile.cell_y >= layer->tilemap_height);
                    });
                    return std::monostate{};
                }
                const int tile_set = static_cast<int>(n(1));
                layer->tile_set = tile_set;
                auto &tiles = rooms[static_cast<std::size_t>(current_room)].tiles;
                for (auto &tile : tiles) {
                    if (tile.element_id != layer->tile_element_id)
                        continue;
                    const auto source = assets.background_tile_source(tile_set, tile.tileset_index);
                    if (!source)
                        continue;
                    tile.id = tile_set;
                    tile.width = source->width;
                    tile.height = source->height;
                    tile.source_x = source->x;
                    tile.source_y = source->y;
                    tile.x = static_cast<double>(tile.cell_x * source->width);
                    tile.y = static_cast<double>(tile.cell_y * source->height);
                }
                ++rooms[static_cast<std::size_t>(current_room)].layer_layout_version;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_tilemap_get_frame(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return 0.0;
    }
    REGML_TWL Value builtin_h_tilemap_get(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_tilemap_layer = [&](int id) -> RoomLayer * { return builtin_find_tilemap_layer(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto *layer = find_tilemap_layer(static_cast<int>(n(0)));
                if (!layer)
                    return name == "tilemap_get_tileset" || name == "tilemap_get" ||
                                   name == "tilemap_get_at_pixel"
                               ? Value{std::int32_t{-1}}
                               : Value{0.0};
                auto &offset = tile_layer_offsets[layer->id];
                const double map_x = layer->x - layer->origin_x + offset.first;
                const double map_y = layer->y - layer->origin_y + offset.second;
                if (name == "tilemap_get_tileset")
                    return std::int32_t{layer->tile_set};
                if (name == "tilemap_get_width")
                    return std::int32_t{layer->tilemap_width};
                if (name == "tilemap_get_height")
                    return std::int32_t{layer->tilemap_height};
                if (name == "tilemap_get_tile_width")
                    return std::int32_t{layer->tile_width};
                if (name == "tilemap_get_tile_height")
                    return std::int32_t{layer->tile_height};
                if (name == "tilemap_get_x")
                    return map_x;
                if (name == "tilemap_get_y")
                    return map_y;
                if (name == "tilemap_x" || name == "tilemap_y") {
                    const double value = n(1);
                    if (name == "tilemap_x")
                        offset.first = value - (layer->x - layer->origin_x);
                    else
                        offset.second = value - (layer->y - layer->origin_y);
                    return std::monostate{};
                }
                int cell_x = 0, cell_y = 0;
                if (name == "tilemap_get") {
                    cell_x = static_cast<int>(std::floor(n(1)));
                    cell_y = static_cast<int>(std::floor(n(2)));
                } else {
                    if (layer->tile_width <= 0 || layer->tile_height <= 0)
                        return name == "tilemap_get_at_pixel" ? Value{std::int32_t{-1}}
                                                              : Value{std::int32_t{0}};
                    cell_x = static_cast<int>(std::floor((n(1) - map_x) / layer->tile_width));
                    cell_y = static_cast<int>(std::floor((n(2) - map_y) / layer->tile_height));
                }
                if (cell_x < 0 || cell_y < 0 || cell_x >= layer->tilemap_width ||
                    cell_y >= layer->tilemap_height)
                    return std::int32_t{-1};
                const auto &room = rooms[static_cast<std::size_t>(current_room)];
                const auto tile = std::find_if(room.tiles.begin(), room.tiles.end(), [&](const Tile &entry) {
                    return entry.element_id == layer->tile_element_id && entry.cell_x == cell_x &&
                           entry.cell_y == cell_y;
                });
                return tile == room.tiles.end() ? Value{std::int32_t{0}}
                                                : Value{static_cast<std::int32_t>(tile->tile_data)};
    }
    REGML_TWL Value builtin_h_layer_get_all_elements(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        auto make_id_array = [](const std::vector<int> &ids) { return builtin_make_id_array(ids); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *layer = find_layer(layer_id_argument(0));
                std::vector<int> ids;
                if (layer) {
                    ids.reserve(layer->instances.size() + layer->sprites.size() + layer->backgrounds.size() +
                                1);
                    ids.insert(ids.end(), layer->instances.begin(), layer->instances.end());
                    for (const auto &sprite : layer->sprites)
                        ids.push_back(sprite.id);
                    for (const auto &background : layer->backgrounds)
                        ids.push_back(background.id);
                    if (layer->tile_element_id >= 0)
                        ids.push_back(layer->tile_element_id);
                }
                return make_id_array(ids);
    }
    REGML_TWL Value builtin_h_layer_get_element_type(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        auto find_layer_background = [&](int id) -> std::pair<RoomLayer *, LayerBackground *> { return builtin_find_layer_background(id); };
        auto find_layer_tile = [&](int id) -> std::pair<RoomLayer *, Tile *> { return builtin_find_layer_tile(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                const auto sprite = find_layer_sprite(id);
                if (sprite.second)
                    return std::int32_t{4};
                if (find_layer_background(id).second)
                    return std::int32_t{1};
                if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
                    const auto &current = rooms[static_cast<std::size_t>(current_room)];
                    for (const auto &layer : current.layers)
                        if (layer.tile_element_id == id)
                            return std::int32_t{5};
                }
                if (find_layer_tile(id).second)
                    return std::int32_t{3};
                if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
                    const auto &current = rooms[static_cast<std::size_t>(current_room)];
                    for (const auto &layer : current.layers)
                        if (std::find(layer.instances.begin(), layer.instances.end(), id) !=
                            layer.instances.end())
                            return std::int32_t{2};
                }
                return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_layer_instance_get_instance(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int element_id = number(args[0]);
                const auto instance = find_alive_instance_by_id(element_id);
                return std::int32_t{instance ? instance->id : -1};
    }
    REGML_TWL Value builtin_h_layer_get_element_layer(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        auto find_layer_background = [&](int id) -> std::pair<RoomLayer *, LayerBackground *> { return builtin_find_layer_background(id); };
        auto find_layer_tile = [&](int id) -> std::pair<RoomLayer *, Tile *> { return builtin_find_layer_tile(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int element_id = number(args[0]);
                if (const auto sprite = find_layer_sprite(element_id); sprite.first)
                    return std::int32_t{sprite.first->id};
                if (const auto background = find_layer_background(element_id); background.first)
                    return std::int32_t{background.first->id};
                if (const auto tile = find_layer_tile(element_id); tile.first)
                    return std::int32_t{tile.first->id};
                if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) {
                    const auto &current = rooms[static_cast<std::size_t>(current_room)];
                    for (const auto &layer : current.layers)
                        if (std::find(layer.instances.begin(), layer.instances.end(), element_id) !=
                            layer.instances.end())
                            return std::int32_t{layer.id};
                }
                return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_layer_tile_get_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_tile = [&](int id) -> std::pair<RoomLayer *, Tile *> { return builtin_find_layer_tile(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto tile = find_layer_tile(static_cast<int>(n(0)));
                if (!tile.second)
                    return 0.0;
                const int layer_id = tile.second->layer_id < 0 ? tile.second->id : tile.second->layer_id;
                const auto offset = tile_layer_offsets.find(layer_id);
                const double legacy_x = offset == tile_layer_offsets.end() ? 0 : offset->second.first;
                const double legacy_y = offset == tile_layer_offsets.end() ? 0 : offset->second.second;
                const double layer_x = tile.first ? tile.first->x - tile.first->origin_x : 0;
                const double layer_y = tile.first ? tile.first->y - tile.first->origin_y : 0;
                return name == "layer_tile_get_x" ? tile.second->x + layer_x + legacy_x
                                                  : tile.second->y + layer_y + legacy_y;
    }
    REGML_TWL Value builtin_h_layer_tile_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_tile = [&](int id) -> std::pair<RoomLayer *, Tile *> { return builtin_find_layer_tile(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto tile = find_layer_tile(static_cast<int>(n(0)));
                if (!tile.second)
                    return std::monostate{};
                auto &current = rooms.at(static_cast<std::size_t>(current_room));
                const int element_id = tile.second->element_id;
                const double setting = n(1);
                if (name == "layer_tile_x" || name == "layer_tile_y") {
                    const int layer_id = tile.second->layer_id < 0 ? tile.second->id : tile.second->layer_id;
                    const auto offset = tile_layer_offsets.find(layer_id);
                    const double legacy_offset =
                        offset == tile_layer_offsets.end()
                            ? 0
                            : (name == "layer_tile_x" ? offset->second.first : offset->second.second);
                    const double layer_offset =
                        tile.first ? (name == "layer_tile_x" ? tile.first->x - tile.first->origin_x
                                                             : tile.first->y - tile.first->origin_y)
                                   : 0;
                    const double old_value = (name == "layer_tile_x" ? tile.second->x : tile.second->y) +
                                             layer_offset + legacy_offset;
                    const double delta = setting - old_value;
                    for (auto &entry : current.tiles)
                        if (entry.element_id == element_id) {
                            if (name == "layer_tile_x")
                                entry.x += delta;
                            else
                                entry.y += delta;
                        }
                } else if (name == "layer_tile_alpha") {
                    const auto alpha = static_cast<unsigned>(std::clamp(setting, 0.0, 1.0) * 255);
                    for (auto &entry : current.tiles)
                        if (entry.element_id == element_id)
                            entry.color = (entry.color & 0x00ffffffU) | (alpha << 24);
                } else {
                    for (auto &entry : current.tiles)
                        if (entry.element_id == element_id)
                            entry.visible = setting != 0;
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_sprite_get_id(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto *layer = find_layer(layer_id_argument(0));
                if (!layer)
                    return std::int32_t{-1};
                const auto found =
                    std::find_if(layer->sprites.begin(), layer->sprites.end(),
                                 [&](const LayerSprite &sprite) { return sprite.name == text(1); });
                return std::int32_t{found == layer->sprites.end() ? -1 : found->id};
    }
    REGML_TWL Value builtin_h_layer_sprite_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto sprite = find_layer_sprite(number(args[1]));
                return sprite.first && sprite.second && sprite.first->id == layer_id_argument(0);
    }
    REGML_TWL Value builtin_h_layer_sprite_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                const auto sprite = find_layer_sprite(id);
                if (sprite.first)
                    std::erase_if(sprite.first->sprites,
                                  [id](const LayerSprite &item) { return item.id == id; });
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_sprite_get_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto sprite = find_layer_sprite(static_cast<int>(n(0)));
                if (!sprite.second)
                    return 0.0;
                return name == "layer_sprite_get_x" ? sprite.second->x : sprite.second->y;
    }
    REGML_TWL Value builtin_h_layer_sprite_get_xscale(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto sprite = find_layer_sprite(static_cast<int>(n(0)));
                if (!sprite.second)
                    return 0.0;
                if (name == "layer_sprite_get_xscale")
                    return sprite.second->sx;
                if (name == "layer_sprite_get_yscale")
                    return sprite.second->sy;
                if (name == "layer_sprite_get_angle")
                    return sprite.second->rotation;
                if (name == "layer_sprite_get_speed")
                    return sprite.second->speed;
                if (name == "layer_sprite_get_index")
                    return sprite.second->frame;
                if (name == "layer_sprite_get_alpha")
                    return static_cast<double>((sprite.second->color >> 24) & 0xff) / 255.0;
                return static_cast<std::int32_t>(sprite.second->color & 0xffffffU);
    }
    REGML_TWL Value builtin_h_layer_sprite_get_sprite(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto sprite = find_layer_sprite(static_cast<int>(n(0)));
                return std::int32_t{sprite.second ? sprite.second->sprite : -1};
    }
    REGML_TWL Value builtin_h_layer_sprite_change(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto sprite = find_layer_sprite(static_cast<int>(n(0)));
                if (sprite.second) {
                    if (name == "layer_sprite_change") {
                        const int sprite_id = number(args[1]);
                        if (sprite_id == -1 || assets.sprite_exists(sprite_id)) {
                            sprite.second->sprite = sprite_id;
                            sprite.second->frame = 0;
                        }
                    } else if (name == "layer_sprite_index")
                        sprite.second->frame = n(1);
                    else if (name == "layer_sprite_speed")
                        sprite.second->speed = n(1);
                    else if (name == "layer_sprite_x")
                        sprite.second->x = n(1);
                    else if (name == "layer_sprite_y")
                        sprite.second->y = n(1);
                    else if (name == "layer_sprite_xscale")
                        sprite.second->sx = n(1);
                    else if (name == "layer_sprite_yscale")
                        sprite.second->sy = n(1);
                    else if (name == "layer_sprite_angle")
                        sprite.second->rotation = n(1);
                    else if (name == "layer_sprite_alpha")
                        sprite.second->color =
                            (sprite.second->color & 0x00ffffffU) |
                            (static_cast<unsigned>(std::clamp(n(1), 0.0, 1.0) * 255) << 24);
                    else
                        sprite.second->color =
                            (sprite.second->color & 0xff000000U) | (static_cast<unsigned>(n(1)) & 0xffffffU);
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_layer_sprite_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto *layer = find_layer(layer_id_argument(0));
                const int sprite_id = static_cast<int>(n(3));
                if (!layer || !assets.sprite_exists(sprite_id))
                    return std::int32_t{-1};
                LayerSprite sprite;
                sprite.id = next_layer_element_id++;
                sprite.sprite = sprite_id;
                sprite.x = n(1);
                sprite.y = n(2);
                layer->sprites.push_back(sprite);
                return std::int32_t{sprite.id};
    }
    REGML_TWL Value builtin_h_layer_element_move(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t index) { return builtin_layer_id_argument(args, index); };
        auto find_layer_sprite = [&](int id) -> std::pair<RoomLayer *, LayerSprite *> { return builtin_find_layer_sprite(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto *target = find_layer(layer_id_argument(0));
                const int element_id = static_cast<int>(n(1));
                const auto source = find_layer_sprite(element_id);
                if (!target || !source.first || !source.second || source.first == target)
                    return std::monostate{};
                const auto element = *source.second;
                std::erase_if(source.first->sprites,
                              [element_id](const LayerSprite &sprite) { return sprite.id == element_id; });
                target->sprites.push_back(element);
                return std::monostate{};
    }
    Value builtin_h_sprite_get_number(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return static_cast<double>(assets.sprite(static_cast<int>(n(0))).frames.size());
    }
    Value builtin_h_sprite_duplicate(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{assets.duplicate_sprite(number(args[0]))};
    }
    Value builtin_h_sprite_get_info(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                const GameAssets::Sprite *sprite = assets.sprite_exists(id) ? &assets.sprite(id) : nullptr;
                const int sprite_width = sprite ? sprite->width : 0;
                const int sprite_height = sprite ? sprite->height : 0;
                StructPtr info = make_struct();
                info->variables["type"] = std::int32_t{0};
                info->variables["width"] = std::int32_t{sprite_width};
                info->variables["height"] = std::int32_t{sprite_height};
                info->variables["xoffset"] = std::int32_t{sprite ? sprite->ox : 0};
                info->variables["yoffset"] = std::int32_t{sprite ? sprite->oy : 0};
                info->variables["transparent"] = false;
                info->variables["smooth"] = false;
                info->variables["slots"] = ArrayPtr(new ArrayValue);
                info->variables["messages"] = ArrayPtr(new ArrayValue);
                ArrayPtr frames(new ArrayValue);
                // Some games pass the no-sprite sentinel through sprite_get_info
                // before checking the result. Keep frame fields scalar so scripts
                // that inspect a frame can safely draw nothing for that instance.
                const auto frame_count = sprite && !sprite->frames.empty() ? sprite->frames.size() : 1;
                frames->row_lengths[0] = static_cast<std::int32_t>(frame_count);
                frames->elements.reserve_dense(frame_count);
                for (std::size_t frame_index = 0; frame_index < frame_count; ++frame_index) {
                    const auto frame_info =
                        sprite && frame_index < sprite->frames.size()
                            ? assets.sprite_frame_info(id, frame_index)
                                  .value_or(GameAssets::SpriteFrameInfo{0, 0, 0, 0, -1, sprite_width,
                                                                        sprite_height})
                            : GameAssets::SpriteFrameInfo{0, 0, 0, 0, -1, sprite_width, sprite_height};
                    StructPtr frame = make_struct();
                    frame->variables["x"] = std::int32_t{frame_info.x};
                    frame->variables["y"] = std::int32_t{frame_info.y};
                    frame->variables["w"] = std::int32_t{frame_info.width};
                    frame->variables["h"] = std::int32_t{frame_info.height};
                    frame->variables["texture"] = std::int32_t{frame_info.texture};
                    frame->variables["original_width"] = std::int32_t{frame_info.original_width};
                    frame->variables["original_height"] = std::int32_t{frame_info.original_height};
                    frame->variables["crop_width"] = std::int32_t{frame_info.crop_width};
                    frame->variables["crop_height"] = std::int32_t{frame_info.crop_height};
                    frame->variables["x_offset"] = std::int32_t{frame_info.x_offset};
                    frame->variables["y_offset"] = std::int32_t{frame_info.y_offset};
                    frames->elements[static_cast<std::int32_t>(frame_index)] = frame;
                }
                info->variables["frames"] = frames;
                return info;
    }
    Value builtin_h_sprite_get_speed_type(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{0};
    }
    Value builtin_h_sprite_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return assets.sprite_exists(static_cast<int>(n(0)));
    }
    Value builtin_h_sprite_get_name(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                return assets.sprite_exists(id) ? std::string(assets.sprite_name(id)) : std::string{};
    }
    Value builtin_h_sprite_set_offset(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.set_sprite_offset(static_cast<int>(n(0)), static_cast<int>(n(1)),
                                         static_cast<int>(n(2)));
                return std::monostate{};
    }
    Value builtin_h_sprite_create_from_surface(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int surface_id = static_cast<int>(n(0));
                const Canvas *source = nullptr;
                if (surface_id == 0)
                    source = &this->canvas;
                else if (const auto found = surfaces.find(surface_id); found != surfaces.end())
                    source = &found->second;
                if (!source)
                    return std::int32_t{-1};
                const int x = static_cast<int>(n(1));
                const int y = static_cast<int>(n(2));
                const int width = static_cast<int>(n(3));
                const int height = static_cast<int>(n(4));
                const bool remove_background = n(5) != 0;
                const bool smooth = n(6) != 0;
                const int origin_x = static_cast<int>(n(7));
                const int origin_y = static_cast<int>(n(8));
                return std::int32_t{assets.create_sprite_from_surface(
                    *source, x, y, width, height, remove_background, smooth, origin_x, origin_y)};
    }
    Value builtin_h_sprite_delete(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return assets.delete_sprite(number(args[0]));
    }
    Value builtin_h_sprite_replace(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return false;
    }
    Value builtin_h_sprite_collision_mask(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::monostate{};
    }
    Value builtin_h_background_get_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto [width, height] = assets.background_size(static_cast<int>(n(0)));
                return std::int32_t{name == "background_get_width" ? width : height};
    }
    Value builtin_h_sprite_get_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                if (!assets.sprite_exists(id))
                    return std::int32_t{0};
                const auto &spr = assets.sprite(id);
                if (name == "sprite_get_width")
                    return std::int32_t{spr.width};
                if (name == "sprite_get_height")
                    return std::int32_t{spr.height};
                if (name == "sprite_get_xoffset")
                    return std::int32_t{spr.ox};
                return std::int32_t{spr.oy};
    }
    Value builtin_h_sprite_set_bbox(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.set_sprite_bbox(number(args[0]), number(args[1]), number(args[2]), number(args[3]),
                                       number(args[4]));
                return std::monostate{};
    }
    Value builtin_h_sprite_set_bbox_mode(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.set_sprite_bbox_mode(number(args[0]), number(args[1]));
                return std::monostate{};
    }
    Value builtin_h_sprite_get_bbox_mode(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                return std::int32_t{assets.sprite_exists(id) ? assets.sprite_bbox_mode(id) : -1};
    }
    Value builtin_h_sprite_get_bbox_left(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                if (!assets.sprite_exists(id))
                    return std::int32_t{-1};
                const auto &sprite = assets.sprite(id);
                if (name == "sprite_get_bbox_left")
                    return std::int32_t{sprite.left};
                if (name == "sprite_get_bbox_right")
                    return std::int32_t{sprite.right};
                if (name == "sprite_get_bbox_top")
                    return std::int32_t{sprite.top};
                return std::int32_t{sprite.bottom};
    }
    Value builtin_h_draw_get_color(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return static_cast<double>(draw_color);
    }
    Value builtin_h_draw_get_alpha(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return draw_alpha;
    }
    Value builtin_h_font_add_sprite_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return static_cast<std::int32_t>(assets.add_sprite_font(static_cast<int>(n(0)), text(1),
                                                                        n(2) != 0, static_cast<int>(n(3))));
    }
    Value builtin_h_draw_get_font(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{draw_font};
    }
    Value builtin_h_draw_set_halign(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                halign = static_cast<int>(n(0));
                return std::monostate{};
    }
    Value builtin_h_draw_get_halign(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{halign};
    }
    Value builtin_h_matrix_build_identity(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return matrix_value(identity_matrix());
    }
    Value builtin_h_matrix_get(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int type = number(args[0]);
                if (type < 0 || type >= static_cast<int>(transform_matrices.size()))
                    throw Error(ErrorKind::vm, "matrix type out of range");
                if (name == "matrix_get")
                    return matrix_value(transform_matrices[static_cast<std::size_t>(type)]);
                transform_matrices[static_cast<std::size_t>(type)] = matrix_from_value(args[1]);
                return std::monostate{};
    }
    Value builtin_h_matrix_multiply(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                Matrix4 result = multiply_matrix(matrix_from_value(args[0]), matrix_from_value(args[1]));
                if (args.size() > 2) {
                    const auto destination = value_get_if<ArrayPtr>(&args[2]);
                    if (!destination || !*destination)
                        throw Error(ErrorKind::vm, "matrix_multiply result must be an array");
                    for (std::size_t i = 0; i < result.size(); ++i)
                        (*destination)->elements[static_cast<std::int32_t>(i)] = result[i];
                    (*destination)->row_lengths[0] = 16;
                    return *destination;
                }
                return matrix_value(result);
    }
    Value builtin_h_matrix_build_lookat(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                Matrix4 result{};
                if (name == "matrix_build_lookat") {
                    if (args.size() < 9)
                        throw Error(ErrorKind::vm, "matrix_build_lookat requires nine coordinates");
                    const double ex = n(0), ey = n(1), ez = n(2);
                    double fx = n(3) - ex, fy = n(4) - ey, fz = n(5) - ez;
                    double ux = n(6), uy = n(7), uz = n(8);
                    const double forward_length = std::hypot(std::hypot(fx, fy), fz);
                    if (forward_length > 0) {
                        fx /= forward_length;
                        fy /= forward_length;
                        fz /= forward_length;
                    }
                    double sx = fy * uz - fz * uy, sy = fz * ux - fx * uz, sz = fx * uy - fy * ux;
                    const double side_length = std::hypot(std::hypot(sx, sy), sz);
                    if (side_length > 0) {
                        sx /= side_length;
                        sy /= side_length;
                        sz /= side_length;
                    }
                    ux = sy * fz - sz * fy;
                    uy = sz * fx - sx * fz;
                    uz = sx * fy - sy * fx;
                    result = {sx,
                              ux,
                              -fx,
                              0,
                              sy,
                              uy,
                              -fy,
                              0,
                              sz,
                              uz,
                              -fz,
                              0,
                              -(sx * ex + sy * ey + sz * ez),
                              -(ux * ex + uy * ey + uz * ez),
                              fx * ex + fy * ey + fz * ez,
                              1};
                } else {
                    const double first = n(0), second = n(1), near_plane = n(2), far_plane = n(3);
                    const double distance = far_plane - near_plane;
                    if (distance == 0)
                        throw Error(ErrorKind::vm, "projection near and far planes cannot be equal");
                    if (name == "matrix_build_projection_ortho") {
                        if (first == 0 || second == 0)
                            throw Error(ErrorKind::vm, "orthographic projection dimensions cannot be zero");
                        result = {2 / first,
                                  0,
                                  0,
                                  0,
                                  0,
                                  2 / second,
                                  0,
                                  0,
                                  0,
                                  0,
                                  1 / distance,
                                  0,
                                  -1,
                                  -1,
                                  -near_plane / distance,
                                  1};
                    } else {
                        double scale_x = 0, scale_y = 0;
                        if (name == "matrix_build_projection_perspective_fov") {
                            if (second == 0)
                                throw Error(ErrorKind::vm, "perspective aspect ratio cannot be zero");
                            scale_y = 1.0 / std::tan(first * 3.141592653589793 / 360.0);
                            scale_x = scale_y / second;
                        } else {
                            if (first == 0 || second == 0 || near_plane == 0)
                                throw Error(ErrorKind::vm, "perspective dimensions cannot be zero");
                            scale_x = 2 * near_plane / first;
                            scale_y = 2 * near_plane / second;
                        }
                        result = {scale_x,
                                  0,
                                  0,
                                  0,
                                  0,
                                  scale_y,
                                  0,
                                  0,
                                  0,
                                  0,
                                  far_plane / distance,
                                  1,
                                  0,
                                  0,
                                  -near_plane * far_plane / distance,
                                  0};
                    }
                }
                if (args.size() > (name == "matrix_build_lookat" ? 9U : 4U)) {
                    const auto destination =
                        value_get_if<ArrayPtr>(&args[name == "matrix_build_lookat" ? 9 : 4]);
                    if (!destination || !*destination)
                        throw Error(ErrorKind::vm, "matrix result must be an array");
                    for (std::size_t i = 0; i < result.size(); ++i)
                        (*destination)->elements[static_cast<std::int32_t>(i)] = result[i];
                    (*destination)->row_lengths[0] = 16;
                    return *destination;
                }
                return matrix_value(result);
    }
    REGML_TWL Value builtin_h_camera_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = next_camera_id++;
                Camera camera;
                if (args.size() > 0)
                    camera.x = n(0);
                if (args.size() > 1)
                    camera.y = n(1);
                if (args.size() > 2)
                    camera.width = n(2);
                if (args.size() > 3)
                    camera.height = n(3);
                if (args.size() > 4)
                    camera.angle = n(4);
                if (args.size() > 5)
                    camera.target = number(args[5]);
                if (args.size() > 6)
                    camera.speed_x = n(6);
                if (args.size() > 7)
                    camera.speed_y = n(7);
                if (args.size() > 8)
                    camera.border_x = n(8);
                if (args.size() > 9)
                    camera.border_y = n(9);
                cameras.emplace(id, camera);
                return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_camera_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto view_suffix = [](int view) { return builtin_view_suffix(view); };
        auto view_value = [&](std::string_view field, int view, Value fallback = std::monostate{}) -> Value { return builtin_view_value(field, view, std::move(fallback)); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                cameras.erase(id);
                for (int view = 0; view < 8; ++view)
                    if (number(view_value("view_camera", view, std::int32_t{view})) == id)
                        engine["view_camera" + view_suffix(view)] = std::int32_t{-1};
                if (active_camera_id == id)
                    active_camera_id = -1;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_camera_get_active(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto camera_for_view = [&](int view) -> int { return builtin_camera_for_view(view); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{active_camera_id >= 0 ? active_camera_id : camera_for_view(0)};
    }
    REGML_TWL Value builtin_h_camera_get_default(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto camera_for_view = [&](int view) -> int { return builtin_camera_for_view(view); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{camera_for_view(0)};
    }
    REGML_TWL Value builtin_h_camera_set_default(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto camera_for_id = [&](int id) -> Camera & { return builtin_camera_for_id(id); };
        auto sync_camera_to_views = [&](int id) { builtin_sync_camera_to_views(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                (void)camera_for_id(id);
                active_camera_id = id;
                engine["view_camera[0]"] = std::int32_t{id};
                sync_camera_to_views(id);
                return std::monostate{};
    }
    Value builtin_h_room_get_camera(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    throw Error(ErrorKind::vm, "room_get_camera requires a room and view index");
                const int room_id = number(args[0]), view = std::clamp(number(args[1]), 0, 7);
                if (room_id < 0 || static_cast<std::size_t>(room_id) >= rooms.size())
                    return std::int32_t{-1};
                const auto key = "view_camera[" + std::to_string(view) + "]";
                if (room_id == current_room) {
                    if (const auto value = engine.find(key); value != engine.end())
                        return std::int32_t{number(value->second)};
                }
                if (const auto value = rooms[static_cast<std::size_t>(room_id)].views.find(key);
                    value != rooms[static_cast<std::size_t>(room_id)].views.end())
                    return std::int32_t{number(value->second)};
                return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_camera_set_view_mat(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto camera_for_id = [&](int id) -> Camera & { return builtin_camera_for_id(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &camera = camera_for_id(number(args[0]));
                auto &target = name == "camera_set_view_mat" ? camera.view_matrix : camera.projection_matrix;
                target = matrix_from_value(args[1]);
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_camera_get_view_mat(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto camera_for_id = [&](int id) -> Camera & { return builtin_camera_for_id(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &camera = camera_for_id(number(args[0]));
                return matrix_value(name == "camera_get_view_mat" ? camera.view_matrix
                                                                  : camera.projection_matrix);
    }
    REGML_TWL Value builtin_h_camera_apply(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto camera_for_id = [&](int id) -> Camera & { return builtin_camera_for_id(id); };
        auto sync_camera_to_views = [&](int id) { builtin_sync_camera_to_views(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                active_camera_id = static_cast<int>(n(0));
                (void)camera_for_id(active_camera_id);
                sync_camera_to_views(active_camera_id);
                return true;
    }
    Value builtin_h_view_get_camera(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto view_index = [&](std::size_t argument = 0) { return builtin_view_index(name, args, argument); };
        auto camera_for_view = [&](int view) -> int { return builtin_camera_for_view(view); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{camera_for_view(view_index())};
    }
    Value builtin_h_view_set_camera(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto view_suffix = [](int view) { return builtin_view_suffix(view); };
        auto view_index = [&](std::size_t argument = 0) { return builtin_view_index(name, args, argument); };
        auto camera_for_id = [&](int id) -> Camera & { return builtin_camera_for_id(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int view = view_index();
                const int id = number(n(1));
                engine["view_camera" + view_suffix(view)] = std::int32_t{id};
                const auto &camera = camera_for_id(id);
                engine["view_xview" + view_suffix(view)] = camera.x;
                engine["view_yview" + view_suffix(view)] = camera.y;
                engine["view_wview" + view_suffix(view)] = camera.width;
                engine["view_hview" + view_suffix(view)] = camera.height;
                engine["view_hborder" + view_suffix(view)] = camera.border_x;
                engine["view_vborder" + view_suffix(view)] = camera.border_y;
                engine["view_hspeed" + view_suffix(view)] = camera.speed_x;
                engine["view_vspeed" + view_suffix(view)] = camera.speed_y;
                engine["view_object" + view_suffix(view)] = std::int32_t{camera.target};
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_camera_get_view_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto camera_for_id = [&](int id) -> Camera & { return builtin_camera_for_id(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto &camera = camera_for_id(static_cast<int>(n(0)));
                if (name == "camera_get_view_x")
                    return camera.x;
                if (name == "camera_get_view_y")
                    return camera.y;
                if (name == "camera_get_view_width")
                    return camera.width;
                if (name == "camera_get_view_height")
                    return camera.height;
                if (name == "camera_get_view_angle")
                    return camera.angle;
                if (name == "camera_get_view_target")
                    return std::int32_t{camera.target};
                if (name == "camera_get_view_border_x")
                    return camera.border_x;
                if (name == "camera_get_view_border_y")
                    return camera.border_y;
                if (name == "camera_get_view_speed_x")
                    return camera.speed_x;
                return camera.speed_y;
    }
    REGML_TWL Value builtin_h_camera_set_view_pos(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto camera_for_id = [&](int id) -> Camera & { return builtin_camera_for_id(id); };
        auto sync_camera_to_views = [&](int id) { builtin_sync_camera_to_views(id); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &camera = camera_for_id(static_cast<int>(n(0)));
                if (name == "camera_set_view_pos") {
                    camera.x = n(1);
                    camera.y = n(2);
                } else if (name == "camera_set_view_size") {
                    camera.width = n(1);
                    camera.height = n(2);
                } else if (name == "camera_set_view_angle")
                    camera.angle = n(1);
                else if (name == "camera_set_view_target")
                    camera.target = number(n(1));
                else if (name == "camera_set_view_border") {
                    camera.border_x = n(1);
                    camera.border_y = n(2);
                } else {
                    camera.speed_x = n(1);
                    camera.speed_y = n(2);
                }
                sync_camera_to_views(static_cast<int>(n(0)));
                return std::monostate{};
    }
    Value builtin_h_view_get_visible(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto view_value = [&](std::string_view field, int view, Value fallback = std::monostate{}) -> Value { return builtin_view_value(field, view, std::move(fallback)); };
        auto view_index = [&](std::size_t argument = 0) { return builtin_view_index(name, args, argument); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int view = view_index();
                const std::string_view field = name == "view_get_visible" ? "view_visible"
                                               : name == "view_get_xport" ? "view_xport"
                                               : name == "view_get_yport" ? "view_yport"
                                               : name == "view_get_wport" ? "view_wport"
                                               : name == "view_get_hport" ? "view_hport"
                                                                          : "view_surface_id";
                return view_value(field, view, std::int32_t{field == "view_surface_id" ? -1 : 0});
    }
    Value builtin_h_view_set_visible(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto view_suffix = [](int view) { return builtin_view_suffix(view); };
        auto view_index = [&](std::size_t argument = 0) { return builtin_view_index(name, args, argument); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int view = view_index();
                const std::string_view field = name == "view_set_visible" ? "view_visible"
                                               : name == "view_set_xport" ? "view_xport"
                                               : name == "view_set_yport" ? "view_yport"
                                               : name == "view_set_wport" ? "view_wport"
                                               : name == "view_set_hport" ? "view_hport"
                                                                          : "view_surface_id";
                engine[std::string(field) + view_suffix(view)] = n(1);
                return std::monostate{};
    }
    Value builtin_h_draw_set_valign(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                valign = static_cast<int>(n(0));
                return std::monostate{};
    }
    Value builtin_h_draw_get_valign(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{valign};
    }
    Value builtin_h_draw_text_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text_view = [&](std::size_t i, std::string &storage) -> std::string_view { return builtin_text_view(args, i, storage); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::string storage;
                const auto value = text_view(2, storage);
                const bool transformed = name == "draw_text_ext_transformed" ||
                                         name == "draw_text_ext_transformed_color" ||
                                         name == "draw_text_ext_transformed_colour";
                const bool colored = name == "draw_text_ext_color" || name == "draw_text_ext_colour" ||
                                     name == "draw_text_ext_transformed_color" ||
                                     name == "draw_text_ext_transformed_colour";
                const double line_height = n(3) < 0 ? assets.text_height(draw_font) : n(3);
                const double max_width = n(4);
                const double sx = transformed ? n(5) : 1;
                const double sy = transformed ? n(6) : 1;
                const double angle = transformed ? n(7) : 0;
                unsigned color = draw_color;
                double alpha = draw_alpha;
                if (colored) {
                    const std::size_t color_index = transformed ? 8U : 5U;
                    std::array<unsigned, 3> channels{};
                    for (std::size_t i = 0; i < 4; ++i) {
                        const unsigned c = static_cast<unsigned>(n(color_index + i));
                        channels[0] += (c >> 16) & 255U;
                        channels[1] += (c >> 8) & 255U;
                        channels[2] += c & 255U;
                    }
                    color = ((channels[0] / 4U) << 16) | ((channels[1] / 4U) << 8) | (channels[2] / 4U);
                    alpha = n(color_index + 4U);
                }
                const double radians = angle * 3.14159265358979323846 / 180.0;
                const double cs = angle == 0 ? 1 : std::cos(radians);
                const double sn = angle == 0 ? 0 : std::sin(radians);
                std::size_t line_start = 0;
                double line_width = 0;
                std::size_t line_number = 0;
                auto draw_line = [&](std::size_t line_end) {
                    const double line_offset = line_height * static_cast<double>(line_number);
                    const double x = n(0) + (transformed ? line_offset * sy * sn : 0);
                    const double y = n(1) + (transformed ? line_offset * sy * cs : line_offset);
                    assets.draw_text(current_canvas(), draw_font, x, y,
                                     value.substr(line_start, line_end - line_start), color, alpha,
                                     halign, valign, sx, sy, angle);
                    line_start = line_end;
                    line_width = 0;
                    ++line_number;
                };
                for (std::size_t index = 0; index < value.size(); ++index) {
                    const char ch = value[index];
                    const double char_width =
                        ch == '\n' || ch == '#'
                            ? 0
                            : assets.text_character_width(draw_font, static_cast<unsigned char>(ch));
                    if ((ch == ' ' && max_width > 0 && line_width + char_width > max_width) || ch == '\n' ||
                        ch == '#') {
                        draw_line(index);
                        if (ch == '\n' || ch == '#') {
                            line_start = index + 1;
                            continue;
                        }
                    }
                    line_width += char_width;
                }
                draw_line(value.size());
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_video_open(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                video_player.close();
                video_start_event_sent = false;
                video_end_event_sent = false;
                if (video_surface >= 0) {
                    forget_surface_texture(video_surface);
                    surfaces.erase(video_surface);
                    invalidate_surface_cache();
                }
                video_surface = -1;
                const auto requested_text = text(0);
                const auto requested = std::filesystem::path(requested_text);
                std::filesystem::path path = requested;
                std::error_code error;
                if (path.is_relative() && !has_device_prefix(requested_text)) {
                    const auto game_path = game_dir / path;
                    path = std::filesystem::is_regular_file(game_path, error) && !error
                               ? game_path
                               : std::filesystem::current_path(error) / requested;
                }
                if (!video_player.open(path))
                    return std::monostate{};
                try {
                    video_surface = next_surface++;
                    surfaces.emplace(std::piecewise_construct, std::forward_as_tuple(video_surface),
                                     std::forward_as_tuple(video_player.width(), video_player.height()));
                    invalidate_surface_cache();
                    surfaces.at(video_surface).clear_transparent();
                } catch (...) {
                    video_player.close();
                    video_surface = -1;
                    return std::monostate{};
                }
                video_start_event_sent = true;
                dispatch_video_async_event("video_start");
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_video_close(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                video_player.close();
                video_start_event_sent = false;
                video_end_event_sent = false;
                if (video_surface >= 0) {
                    forget_surface_texture(video_surface);
                    surfaces.erase(video_surface);
                    invalidate_surface_cache();
                }
                video_surface = -1;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_video_enable_loop(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                video_player.enable_loop(n(0) != 0);
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_video_pause(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                video_player.pause();
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_video_resume(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                video_player.resume();
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_video_set_volume(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                video_player.set_volume(n(0));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_video_get_volume(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return video_player.volume();
    }
    REGML_TWL Value builtin_h_video_get_duration(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return video_player.duration_ms();
    }
    REGML_TWL Value builtin_h_video_get_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return video_player.position_ms();
    }
    REGML_TWL Value builtin_h_video_get_status(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{video_player.status()};
    }
    REGML_TWL Value builtin_h_video_get_format(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{0};
    }
    REGML_TWL Value builtin_h_video_draw(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto result = ArrayPtr(new ArrayValue);
                if (!video_player.loaded() || video_surface < 0 || !surfaces.contains(video_surface)) {
                    result->row_lengths[0] = 1;
                    result->elements[0] = std::int32_t{-1};
                    return result;
                }
#if REGML_WIIU
                wiiu_load_trace("video-draw.update.begin position=" +
                                std::to_string(video_player.position_ms()));
#endif
                video_player.update_frame();
#if REGML_WIIU
                wiiu_load_trace("video-draw.update.end failed=" + std::to_string(video_player.failed()) +
                                " status=" + std::to_string(video_player.status()) +
                                " frame=" + std::to_string(video_player.has_frame()) +
                                " position=" + std::to_string(video_player.position_ms()));
#endif
                if (video_player.failed()) {
                    result->row_lengths[0] = 1;
                    result->elements[0] = std::int32_t{-1};
                    return result;
                }
                if (video_player.status() == 0) {
                    if (video_start_event_sent && !video_end_event_sent) {
                        video_end_event_sent = true;
                        dispatch_video_async_event("video_end");
                    }
                    result->row_lengths[0] = 1;
                    result->elements[0] = std::int32_t{-2};
                    return result;
                }
                if (video_player.has_frame()) {
                    auto &surface = surfaces.at(video_surface);
                    if (surface.width() != video_player.width() || surface.height() != video_player.height())
                        surface = Canvas(video_player.width(), video_player.height());
                    const auto frame_pixels = video_player.pixels();
                    if (frame_pixels.size() == surface.pixels().size())
                        std::copy(frame_pixels.begin(), frame_pixels.end(), surface.pixels().begin());
                }
#if REGML_WIIU
                wiiu_load_trace("video-draw.complete surface=" + std::to_string(video_surface));
#endif
                result->row_lengths[0] = 2;
                result->elements[0] = std::int32_t{0};
                result->elements[1] = std::int32_t{video_surface};
                return result;
    }
    REGML_TWL Value builtin_h_surface_depth_disable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                surface_depth_disabled = n(0) != 0;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_surface_get_depth_disable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return surface_depth_disabled;
    }
    REGML_TWL Value builtin_h_surface_has_depth(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                (void)n(0);
                return false;
    }
    REGML_TWL Value builtin_h_surface_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int width = static_cast<int>(std::clamp(n(0), 1.0, 8192.0));
                const int height = static_cast<int>(std::clamp(n(1), 1.0, 8192.0));
#if REGML_DSI
                if (static_cast<std::uint64_t>(width) * height > 320ULL * 240)
                    return std::int32_t{-1};
#else
                if (static_cast<std::uint64_t>(width) * height > 64ULL * 1024 * 1024)
                    return std::int32_t{-1};
#endif
                const int id = next_surface++;
                try {
                    surfaces.emplace(std::piecewise_construct, std::forward_as_tuple(id),
                                     std::forward_as_tuple(width, height));
                    invalidate_surface_cache();
                } catch (const std::bad_alloc &) {
                    surfaces.erase(id);
                    invalidate_surface_cache();
                    return std::int32_t{-1};
                }
                surfaces.at(id).clear_transparent();
                configure_blend(surfaces.at(id));
                surfaces.at(id).color_write_enable(color_write_enable[0], color_write_enable[1],
                                                   color_write_enable[2], color_write_enable[3]);
                surfaces.at(id).blend_enable(blend_enabled);
                surfaces.at(id).alpha_test_enable(alpha_test_enabled);
                surfaces.at(id).alpha_test_ref(alpha_test_reference);
                return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_surface_resize(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int raw_id = static_cast<int>(n(0));
                const int id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
                const int width = static_cast<int>(std::clamp(n(1), 1.0, 8192.0));
                const int height = static_cast<int>(std::clamp(n(2), 1.0, 8192.0));
                if (static_cast<std::uint64_t>(width) * height > 64ULL * 1024 * 1024)
                    return std::monostate{};
                if (id == 0) {
                    const bool was_gpu = this->canvas.gpu_target();
#if REGML_DSI
                    if (!was_gpu || width != this->canvas.logical_width() ||
                        height != this->canvas.logical_height()) {
                        try {
                            this->canvas = Canvas(width, height, true);
                            if (was_gpu)
                                this->canvas.gpu_target(true);
                        } catch (const std::bad_alloc &) {
                            return std::monostate{};
                        }
                    }
#else
                    this->canvas = Canvas(width, height, true);
                    if (was_gpu)
                        this->canvas.gpu_target(true);
#endif
#if REGML_WII
                    if (was_gpu && surface_target == 0)
                        wii_gpu_set_viewport(this->canvas.width(), this->canvas.height());
#elif REGML_DSI
                    if (was_gpu && surface_target == 0)
                        dsi_gpu_set_viewport(this->canvas.width(), this->canvas.height());
#endif
                    configure_blend(this->canvas);
                    this->canvas.color_write_enable(color_write_enable[0], color_write_enable[1],
                                                    color_write_enable[2], color_write_enable[3]);
                    this->canvas.blend_enable(blend_enabled);
                    this->canvas.alpha_test_enable(alpha_test_enabled);
                    this->canvas.alpha_test_ref(alpha_test_reference);
                } else if (surfaces.contains(id)) {
#if REGML_DSI
                    if (static_cast<std::uint64_t>(width) * height > 320ULL * 240)
                        return std::monostate{};
#endif
                    try {
                        surfaces.at(id) = Canvas(width, height);
                        invalidate_surface_cache();
                    } catch (const std::bad_alloc &) {
                        return std::monostate{};
                    }
                    surfaces.at(id).clear_transparent();
                    configure_blend(surfaces.at(id));
                    surfaces.at(id).color_write_enable(color_write_enable[0], color_write_enable[1],
                                                       color_write_enable[2], color_write_enable[3]);
                    surfaces.at(id).blend_enable(blend_enabled);
                    surfaces.at(id).alpha_test_enable(alpha_test_enabled);
                    surfaces.at(id).alpha_test_ref(alpha_test_reference);
                }
                if (surface_target == id) {
                    bind_gpu_target(current_canvas());
                    configure_shader(current_canvas());
                }
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_surface_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                return surface_exists(id);
    }
    REGML_TWL Value builtin_h_surface_get_texture(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{surface_texture_handle(static_cast<int>(n(0)))};
    }
    REGML_TWL Value builtin_h_surface_get_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int raw_id = static_cast<int>(n(0));
                const int id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
                if (id == 0)
                    return std::int32_t{name == "surface_get_width" ? this->canvas.logical_width()
                                                                    : this->canvas.logical_height()};
                const auto sit = surfaces.find(id);
                if (sit == surfaces.end())
                    return std::int32_t{-1};
                return std::int32_t{name == "surface_get_width" ? sit->second.width() : sit->second.height()};
    }
    REGML_TWL Value builtin_h_surface_getpixel(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int raw_id = static_cast<int>(n(0));
                const int id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
                const Canvas *surface = nullptr;
                if (id == 0)
                    surface = &this->canvas;
                else if (const auto found = surfaces.find(id); found != surfaces.end())
                    surface = &found->second;
                if (!surface || surface->width() <= 0 || surface->height() <= 0)
                    return std::int32_t{0};
                const int x = static_cast<int>(std::floor(n(1)));
                const int y = static_cast<int>(std::floor(n(2)));
                if (x < 0 || y < 0 || x >= surface->logical_width() || y >= surface->logical_height())
                    return std::int32_t{0};
                const int px = std::clamp(static_cast<int>(x * surface->render_scale()), 0, surface->width() - 1);
                const int py = std::clamp(static_cast<int>(y * surface->render_scale()), 0, surface->height() - 1);
                const std::uint32_t pixel = surface->pixel(px, py);
                const std::uint32_t bgr =
                    ((pixel >> 16) & 0xffU) | (pixel & 0xff00U) | ((pixel & 0xffU) << 16);
                if (name == "surface_getpixel")
                    return std::int32_t{static_cast<std::int32_t>(bgr)};
                return std::int32_t{static_cast<std::int32_t>((pixel & 0xff000000U) | bgr)};
    }
    REGML_TWL Value builtin_h_surface_set_target(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int raw_id = static_cast<int>(n(0));
                const int id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
                if (id != 0 && !surfaces.contains(id))
                    return false;
                surface_target_stack.push_back(surface_target);
                surface_view_stack.push_back(assets.view_state());
                surface_target = id;
                if (id != 0 && id != app_surface_id)
                    assets.view(0, 0, 1, 1, 0, 0);
                sync_target_draw_state(current_canvas());
                return true;
    }
    REGML_TWL Value builtin_h_surface_reset_target(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                surface_target = surface_target_stack.empty() ? 0 : surface_target_stack.back();
                if (!surface_target_stack.empty())
                    surface_target_stack.pop_back();
                if (!surface_view_stack.empty()) {
                    const auto v = surface_view_stack.back();
                    surface_view_stack.pop_back();
                    assets.view(v[0], v[1], v[2], v[3], v[4], v[5]);
                }
                sync_target_draw_state(current_canvas());
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_surface_free(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                if (surface_target == id) {
                    surface_target = surface_target_stack.empty() ? 0 : surface_target_stack.back();
                    if (!surface_target_stack.empty())
                        surface_target_stack.pop_back();
                }
                std::erase(surface_target_stack, id);
                forget_surface_texture(id);
                surfaces.erase(id);
                invalidate_surface_cache();
                sync_target_draw_state(current_canvas());
                return std::monostate{};
    }
    Value builtin_h_draw_surface_part_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int raw_id = static_cast<int>(n(0));
                const int id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
                const Canvas *source = nullptr;
                if (id == 0)
                    source = &this->canvas;
                else if (const auto found = surfaces.find(id); found != surfaces.end())
                    source = &found->second;
                if (!source)
                    return std::monostate{};
                auto &target = current_canvas();
                const auto draw = [&](const Canvas &source_canvas) {
                    const auto [x, y] = assets.transform_point(n(5), n(6));
                    target.draw_surface_part(source_canvas, n(1), n(2), n(3), n(4), x, y,
                                             n(7) * assets.view_scale_x(), n(8) * assets.view_scale_y(),
                                             static_cast<unsigned>(n(9)), n(10));
                };
                if (&target == source && !target.gpu_target()) {
                    const Canvas source_copy = *source;
                    draw(source_copy);
                } else
                    draw(*source);
                return std::monostate{};
    }
    Value builtin_h_draw_surface(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int raw_id = static_cast<int>(n(0));
                const int id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
                const Canvas *source = nullptr;
                if (id == 0)
                    source = &this->canvas;
                else if (const auto found = surfaces.find(id); found != surfaces.end())
                    source = &found->second;
                if (!source)
                    return std::monostate{};
                const bool extended = name == "draw_surface_ext";
                const bool stretched = name == "draw_surface_stretched";
                auto &target = current_canvas();
                const auto draw = [&](const Canvas &source_canvas) {
                    const auto [x, y] = assets.transform_point(n(1), n(2));
                    const double sx = stretched ? (source_canvas.width() ? n(3) / source_canvas.width() : 1.0)
                                                : (extended ? n(3) : 1.0);
                    const double sy = stretched ? (source_canvas.height() ? n(4) / source_canvas.height() : 1.0)
                                                : (extended ? n(4) : 1.0);
                    target.draw_surface(source_canvas, x, y,
                                        sx * assets.view_scale_x(),
                                        sy * assets.view_scale_y(), extended ? n(5) : 0,
                                        extended ? static_cast<unsigned>(n(6)) : 0xffffff,
                                        extended ? n(7) : 1);
                };
                if (&target == source && !target.gpu_target()) {
                    const Canvas source_copy = *source;
                    draw(source_copy);
                } else
                    draw(*source);
                return std::monostate{};
    }
    Value builtin_h_draw_surface_tiled(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool extended = name == "draw_surface_tiled_ext";
                const int id = static_cast<int>(n(0));
                const Canvas *source_ptr = nullptr;
                if (id == 0)
                    source_ptr = &this->canvas;
                else if (const auto found = surfaces.find(id); found != surfaces.end())
                    source_ptr = &found->second;
                if (!source_ptr)
                    return std::monostate{};
                auto &target = current_canvas();
                const double sx = (extended ? n(3) : 1) * assets.view_scale_x();
                const double sy = (extended ? n(4) : 1) * assets.view_scale_y();
                const double tile_width = source_ptr->width() * std::fabs(sx);
                const double tile_height = source_ptr->height() * std::fabs(sy);
                if (!std::isfinite(tile_width + tile_height) || tile_width <= 0 || tile_height <= 0)
                    return std::monostate{};
                const auto [x, y] = assets.transform_point(n(1), n(2));
                const double start_x = x + std::floor(-x / tile_width) * tile_width;
                const double start_y = y + std::floor(-y / tile_height) * tile_height;
                const double columns = std::ceil((target.logical_width() - start_x) / tile_width);
                const double rows = std::ceil((target.logical_height() - start_y) / tile_height);
                if (columns > 0 && rows > 0 && columns * rows > 1'000'000)
                    throw Error(ErrorKind::vm, "tiled surface draw limit exceeded");
                const unsigned col = extended ? static_cast<unsigned>(n(5)) : 0xffffff;
                const double alpha = extended ? n(6) : 1;
                const auto draw_tiles = [&](const Canvas &source) {
                    for (double tile_y = start_y; tile_y < target.logical_height(); tile_y += tile_height)
                        for (double tile_x = start_x; tile_x < target.logical_width(); tile_x += tile_width)
                            target.draw_surface(source, tile_x, tile_y, sx, sy, 0, col, alpha);
                };
                if (&target == source_ptr && !target.gpu_target()) {
                    const Canvas source_copy = *source_ptr;
                    draw_tiles(source_copy);
                } else
                    draw_tiles(*source_ptr);
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_surface_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool is_part = name == "surface_copy_part";
                const int raw_dst = static_cast<int>(n(0));
                const int dst_id = (raw_dst == 0 && app_surface_id != 0) ? app_surface_id : raw_dst;
                const int raw_src = static_cast<int>(n(3));
                const int src_id = (raw_src == 0 && app_surface_id != 0) ? app_surface_id : raw_src;
                auto resolve_canvas = [&](int id) -> Canvas * {
                    if (id == 0)
                        return &this->canvas;
                    if (const auto found = surfaces.find(id); found != surfaces.end())
                        return &found->second;
                    return nullptr;
                };
                Canvas *dst = resolve_canvas(dst_id);
                const Canvas *src = resolve_canvas(src_id);
                if (!dst || !src)
                    return std::monostate{};
                bind_gpu_target(*dst);
                if (is_part)
                    dst->copy_surface_part(*src, n(4), n(5), n(6), n(7), n(1), n(2));
                else
                    dst->copy_surface(*src, n(1), n(2));
                bind_gpu_target(current_canvas());
                return std::monostate{};
    }
    Value builtin_h_draw_circle(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        auto average_color_arguments = [&](std::size_t first, std::size_t count) { return builtin_average_color_arguments(name, args, first, count); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool colored = name != "draw_circle";
                if (colored) {
                    draw_color = average_color_arguments(3, 2);
                    current_canvas().color(draw_color);
                }
                assets.draw_circle(current_canvas(), n(0), n(1), n(2), n(colored ? 5 : 3) != 0);
                return std::monostate{};
    }
    Value builtin_h_draw_line(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        auto average_color_arguments = [&](std::size_t first, std::size_t count) { return builtin_average_color_arguments(name, args, first, count); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool thick = name == "draw_line_width" || name == "draw_line_width_color" ||
                                   name == "draw_line_width_colour";
                const bool colored = name == "draw_line_color" || name == "draw_line_width_color" ||
                                     name == "draw_line_colour" || name == "draw_line_width_colour";
                if (colored) {
                    draw_color = average_color_arguments(thick ? 5 : 4, 2);
                    current_canvas().color(draw_color);
                }
                assets.draw_line(current_canvas(), n(0), n(1), n(2), n(3), thick ? n(4) : 1);
                return std::monostate{};
    }
    Value builtin_h_draw_triangle(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        auto average_color_arguments = [&](std::size_t first, std::size_t count) { return builtin_average_color_arguments(name, args, first, count); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool colored = name != "draw_triangle";
                const unsigned outline_index = colored ? 9U : 6U;
                if (colored) {
                    draw_color = average_color_arguments(6, 3);
                    current_canvas().color(draw_color);
                }
                assets.draw_triangle(current_canvas(), n(0), n(1), n(2), n(3), n(4), n(5),
                                     n(outline_index) != 0);
                return std::monostate{};
    }
    Value builtin_h_draw_ellipse(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        auto average_color_arguments = [&](std::size_t first, std::size_t count) { return builtin_average_color_arguments(name, args, first, count); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool colored = name != "draw_ellipse";
                if (colored) {
                    draw_color = average_color_arguments(4, 2);
                    current_canvas().color(draw_color);
                }
                assets.draw_ellipse(current_canvas(), n(0), n(1), n(2), n(3), n(colored ? 6 : 4) != 0);
                return std::monostate{};
    }
    Value builtin_h_draw_roundrect(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        auto average_color_arguments = [&](std::size_t first, std::size_t count) { return builtin_average_color_arguments(name, args, first, count); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool colored = name == "draw_roundrect_color" || name == "draw_roundrect_colour" ||
                                     name == "draw_roundrect_color_ext" ||
                                     name == "draw_roundrect_colour_ext";
                const bool extended = name == "draw_roundrect_ext" || name == "draw_roundrect_color_ext" ||
                                      name == "draw_roundrect_colour_ext";
                const bool outline = n(extended ? (colored ? 8 : 6) : (colored ? 6 : 4)) != 0;
                if (colored) {
                    draw_color = average_color_arguments(extended ? 6 : 4, 2);
                    current_canvas().color(draw_color);
                }
                const double width = std::fabs(n(2) - n(0)), height = std::fabs(n(3) - n(1));
                const double radius_x = extended ? n(4) : std::min(10.0, width / 4);
                const double radius_y = extended ? n(5) : std::min(10.0, height / 4);
                assets.draw_round_rectangle(current_canvas(), n(0), n(1), n(2), n(3), radius_x, radius_y,
                                            outline);
                return std::monostate{};
    }
    Value builtin_h_draw_healthbar(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double left = std::min(n(0), n(2));
                const double top = std::min(n(1), n(3));
                const double right = std::max(n(0), n(2));
                const double bottom = std::max(n(1), n(3));
                const double fraction = std::clamp(n(4), 0.0, 100.0) / 100.0;
                const unsigned back_color = static_cast<unsigned>(n(5));
                const unsigned min_color = static_cast<unsigned>(n(6));
                const unsigned max_color = static_cast<unsigned>(n(7));
                const int direction = static_cast<int>(n(8));
                const bool show_back = n(9) != 0;
                const bool show_border = n(10) != 0;
                if (show_back) {
                    current_canvas().color(back_color);
                    assets.rectangle(current_canvas(), left, top, right, bottom, false);
                }
                if (fraction > 0.0) {
                    const double width = right - left;
                    const double height = bottom - top;
                    double bar_left = left, bar_top = top, bar_right = right, bar_bottom = bottom;
                    if (direction == 0)
                        bar_right = left + width * fraction;
                    else if (direction == 1)
                        bar_left = right - width * fraction;
                    else if (direction == 2)
                        bar_bottom = top + height * fraction;
                    else if (direction == 3)
                        bar_top = bottom - height * fraction;
                    current_canvas().color(lerp_color(min_color, max_color, fraction));
                    assets.rectangle(current_canvas(), bar_left, bar_top, bar_right, bar_bottom, false);
                }
                if (show_border) {
                    current_canvas().color(0);
                    assets.rectangle(current_canvas(), left, top, right, bottom, true);
                }
                current_canvas().color(draw_color);
                return std::monostate{};
    }
    Value builtin_h_draw_primitive_begin(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                primitive_building = true;
                primitive_kind = static_cast<int>(n(0));
                primitive_texture.reset();
                if (name == "draw_primitive_begin_texture") {
                    if (const auto found = sprite_textures.find(static_cast<int>(n(1)));
                        found != sprite_textures.end())
                        primitive_texture = found->second;
                }
                primitive_vertices.clear();
                return std::monostate{};
    }
    Value builtin_h_draw_vertex(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (primitive_building) {
                    const bool textured = name == "draw_vertex_texture" ||
                                          name == "draw_vertex_texture_color" ||
                                          name == "draw_vertex_texture_colour";
                    const bool colored = name == "draw_vertex_color" || name == "draw_vertex_colour" ||
                                         name == "draw_vertex_texture_color" ||
                                         name == "draw_vertex_texture_colour";
                    VertexPoint vertex;
                    vertex.x = n(0);
                    vertex.y = n(1);
                    if (textured) {
                        vertex.u = n(2);
                        vertex.v = n(3);
                    }
                    if (colored) {
                        const std::size_t color_index = textured ? 4U : 2U;
                        vertex.color = static_cast<unsigned>(n(color_index));
                        vertex.alpha = n(color_index + 1U);
                    } else {
                        vertex.color = draw_color;
                        vertex.alpha = draw_alpha;
                    }
                    primitive_vertices.push_back(vertex);
                }
                return std::monostate{};
    }
    Value builtin_h_draw_primitive_end(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (!primitive_building)
                    return std::monostate{};
                primitive_building = false;
                submit_primitive_vertices(current_canvas(), primitive_vertices, 0,
                                          primitive_vertices.size(), primitive_kind, primitive_texture);
                primitive_vertices.clear();
                primitive_texture.reset();
                return std::monostate{};
    }
    Value builtin_h_draw_point(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        auto average_color_arguments = [&](std::size_t first, std::size_t count) { return builtin_average_color_arguments(name, args, first, count); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (name != "draw_point") {
                    draw_color = average_color_arguments(2, 2);
                    current_canvas().color(draw_color);
                }
                assets.draw_line(current_canvas(), n(0), n(1), n(0), n(1));
                return std::monostate{};
    }
    Value builtin_h_draw_arrow(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double x1 = n(0), y1 = n(1), x2 = n(2), y2 = n(3);
                const double size = std::max(0.0, n(4));
                assets.draw_line(current_canvas(), x1, y1, x2, y2);
                const double angle = std::atan2(y2 - y1, x2 - x1);
                const double wing = size * 0.55;
                constexpr double spread = 0.55;
                assets.draw_line(current_canvas(), x2, y2, x2 - size * std::cos(angle - spread),
                                 y2 - size * std::sin(angle - spread), wing);
                assets.draw_line(current_canvas(), x2, y2, x2 - size * std::cos(angle + spread),
                                 y2 - size * std::sin(angle + spread), wing);
                return std::monostate{};
    }
    Value builtin_h_draw_path(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int path_id = static_cast<int>(n(0));
                if (path_id < 0 || static_cast<std::size_t>(path_id) >= paths.size())
                    throw Error(ErrorKind::vm, "path ID out of range");
                const auto &path = paths[static_cast<std::size_t>(path_id)];
                if (!path.valid || path.points.size() < 2 || path.length <= 0)
                    return std::monostate{};
                const double x = n(1), y = n(2);
                const bool absolute = n(3) != 0;
                const double offset_x = absolute ? 0.0 : x - path.points[0].x;
                const double offset_y = absolute ? 0.0 : y - path.points[0].y;
                for (std::size_t step = 0; step + 1 < path.points.size(); ++step) {
                    const auto &a = path.points[step];
                    const auto &b = path.points[step + 1];
                    assets.draw_line(current_canvas(), offset_x + a.x, offset_y + a.y, offset_x + b.x,
                                     offset_y + b.y);
                }
                return std::monostate{};
    }
    Value builtin_h_gpu_set_colorwriteenable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto enabled = std::array<bool, 4>{true, true, true, true};
                if (!args.empty()) {
                    if (const auto array = value_get_if<ArrayPtr>(&args[0]); array && *array) {
                        for (std::size_t i = 0; i < enabled.size(); ++i) {
                            const auto *value = (*array)->elements.find(static_cast<std::int32_t>(i));
                            if (value)
                                enabled[i] = value_number(*value) != 0;
                        }
                    } else {
                        for (std::size_t i = 0; i < std::min(enabled.size(), args.size()); ++i)
                            enabled[i] = value_number(args[i]) != 0;
                    }
                }
                color_write_enable = enabled;
                this->canvas.color_write_enable(enabled[0], enabled[1], enabled[2], enabled[3]);
                for (auto &[id, surface] : surfaces) {
                    (void)id;
                    surface.color_write_enable(enabled[0], enabled[1], enabled[2], enabled[3]);
                }
                return std::monostate{};
    }
    Value builtin_h_gpu_get_colorwriteenable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                ArrayPtr result(new ArrayValue);
                result->row_lengths[0] = 4;
                for (std::size_t i = 0; i < color_write_enable.size(); ++i)
                    result->elements[static_cast<std::int32_t>(i)] = color_write_enable[i];
                return result;
    }
    Value builtin_h_gpu_set_blendenable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                blend_enabled = !args.empty() && value_number(args[0]) != 0;
                this->canvas.blend_enable(blend_enabled);
                for (auto &[id, surface] : surfaces) {
                    (void)id;
                    surface.blend_enable(blend_enabled);
                }
                return std::monostate{};
    }
    Value builtin_h_gpu_get_blendenable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return blend_enabled;
    }
    Value builtin_h_gpu_set_alphatestenable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                alpha_test_enabled = !args.empty() && value_number(args[0]) != 0;
                this->canvas.alpha_test_enable(alpha_test_enabled);
                for (auto &[id, surface] : surfaces) {
                    (void)id;
                    surface.alpha_test_enable(alpha_test_enabled);
                }
                return std::monostate{};
    }
    Value builtin_h_gpu_get_alphatestenable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return alpha_test_enabled;
    }
    Value builtin_h_gpu_set_alphatestref(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double reference = args.empty() ? 0 : value_number(args[0]);
                alpha_test_reference = static_cast<unsigned>(std::clamp(reference, 0.0, 255.0));
                this->canvas.alpha_test_ref(alpha_test_reference);
                for (auto &[id, surface] : surfaces) {
                    (void)id;
                    surface.alpha_test_ref(alpha_test_reference);
                }
                return std::monostate{};
    }
    Value builtin_h_gpu_get_alphatestref(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return static_cast<double>(alpha_test_reference);
    }
    Value builtin_h_gpu_get_blendmode_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                ArrayPtr factors(new ArrayValue);
                const int count = name == "gpu_get_blendmode_ext" ? 2 : 4;
                factors->row_lengths[0] = count;
                for (int i = 0; i < count; ++i)
                    factors->elements[i] = std::int32_t{gpu_blend_factors[static_cast<std::size_t>(i)]};
                return factors;
    }
    Value builtin_h_gpu_get_blendmode(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{gpu_blend_mode};
    }
    Value builtin_h_gpu_get_blendequation(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::int32_t{gpu_blend_equations[0]};
    }
    Value builtin_h_gpu_get_blendequation_sepalpha(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                ArrayPtr equations(new ArrayValue);
                equations->row_lengths[0] = 2;
                equations->elements[0] = std::int32_t{gpu_blend_equations[0]};
                equations->elements[1] = std::int32_t{gpu_blend_equations[1]};
                return equations;
    }
    Value builtin_h_gpu_set_blendmode(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                gpu_blend_mode = number(args[0]);
                gpu_blend_equations = {0, 0};
                // presets are normal add max substract and reverse-subtract
                if (gpu_blend_mode == 0)
                    gpu_blend_factors = {5, 6, 5, 6};
                else if (gpu_blend_mode == 1)
                    gpu_blend_factors = {5, 2, 5, 2};
                else if (gpu_blend_mode == 2)
                    gpu_blend_factors = {5, 4, 5, 4};
                else if (gpu_blend_mode == 3)
                    gpu_blend_factors = {1, 4, 1, 4};
                else if (gpu_blend_mode == 4) {
                    gpu_blend_factors = {2, 2, 2, 2};
                    gpu_blend_equations = {3, 3};
                } else if (gpu_blend_mode == 5) {
                    gpu_blend_factors = {5, 2, 5, 2};
                    gpu_blend_equations = {2, 2};
                }
                configure_blend();
                return std::monostate{};
    }
    Value builtin_h_gpu_set_blendequation(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty() || (name == "gpu_set_blendequation_sepalpha" && args.size() < 2))
                    throw Error(ErrorKind::vm, std::string(name) + " requires an equation");
                gpu_blend_equations[0] = number(args[0]);
                gpu_blend_equations[1] =
                    name == "gpu_set_blendequation_sepalpha" ? number(args[1]) : gpu_blend_equations[0];
                configure_blend();
                return std::monostate{};
    }
    Value builtin_h_gpu_set_blendmode_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool separate_alpha = name == "gpu_set_blendmode_ext_sepalpha";
                if (args.size() == 1) {
                    const auto values = value_get_if<ArrayPtr>(&args[0]);
                    if (!values || !*values)
                        throw Error(ErrorKind::vm, "extended blend mode requires factors or an array");
                    const int count = separate_alpha ? 4 : 2;
                    for (int i = 0; i < count; ++i) {
                        const auto *factor = (*values)->elements.find(i);
                        if (!factor)
                            throw Error(ErrorKind::vm, "extended blend mode array has too few factors");
                        gpu_blend_factors[static_cast<std::size_t>(i)] = number(*factor);
                    }
                    if (!separate_alpha) {
                        gpu_blend_factors[2] = gpu_blend_factors[0];
                        gpu_blend_factors[3] = gpu_blend_factors[1];
                    }
                } else {
                    const int count = separate_alpha ? 4 : 2;
                    if (args.size() < static_cast<std::size_t>(count))
                        throw Error(ErrorKind::vm, "extended blend mode requires more factors");
                    for (int i = 0; i < count; ++i)
                        gpu_blend_factors[static_cast<std::size_t>(i)] =
                            number(args[static_cast<std::size_t>(i)]);
                    if (!separate_alpha) {
                        gpu_blend_factors[2] = gpu_blend_factors[0];
                        gpu_blend_factors[3] = gpu_blend_factors[1];
                    }
                }
                gpu_blend_mode = -1;
                configure_blend();
                return std::monostate{};
    }
    Value builtin_h_gpu_set_fog(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::monostate{};
    }
    Value builtin_h_draw_clear_alpha(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                // GameMaker drawing operations only take effect from Draw events.
                // Scripts called by an event inherit the event frame, so checking
                // the active frame also handles draw_clear calls made in scripts.
                if (event_stack.empty() || event_stack.back().type != event_draw)
                    return std::monostate{};
                current_canvas().clear(static_cast<unsigned>(n(0)), n(1));
                return std::monostate{};
    }
    Value builtin_h_draw_clear(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (event_stack.empty() || event_stack.back().type != event_draw)
                    return std::monostate{};
                current_canvas().clear(static_cast<unsigned>(n(0)));
                return std::monostate{};
    }
    Value builtin_h_draw_background(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.draw_background(current_canvas(), static_cast<int>(n(0)), n(1), n(2));
                return std::monostate{};
    }
    Value builtin_h_draw_background_stretched(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.draw_background_stretched(current_canvas(), static_cast<int>(n(0)), n(1), n(2), n(3),
                                                 n(4));
                return std::monostate{};
    }
    Value builtin_h_draw_background_part_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.draw_background_part_ext(current_canvas(), static_cast<int>(n(0)), n(1), n(2), n(3),
                                                n(4), n(5), n(6), n(7), n(8), static_cast<unsigned>(n(9)),
                                                n(10));
                return std::monostate{};
    }
    Value builtin_h_draw_sprite_tiled(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int sprite = static_cast<int>(n(0));
                if (!assets.sprite_exists(sprite))
                    return std::monostate{};
                const bool extended = name == "draw_sprite_tiled_ext";
                const auto &info = assets.sprite(sprite);
                const double frame_index = n(1) < 0 ? value_number(self->v_image_index) : n(1);
                const double x = n(2), y = n(3);
                const double sx = extended ? n(4) : 1.0, sy = extended ? n(5) : 1.0;
                const unsigned col = extended ? static_cast<unsigned>(n(6)) : 0xffffff;
                const double alpha = extended ? n(7) : draw_alpha;
                const double tile_width = info.width * std::fabs(sx);
                const double tile_height = info.height * std::fabs(sy);
                if (!std::isfinite(tile_width + tile_height + x + y) || tile_width <= 0 || tile_height <= 0)
                    return std::monostate{};
                const auto v = assets.view_state();
                const double min_x = v[0];
                const double min_y = v[1];
                const double max_x =
                    min_x + (v[2] > 0 ? current_canvas().logical_width() / v[2] : current_canvas().logical_width());
                const double max_y =
                    min_y + (v[3] > 0 ? current_canvas().logical_height() / v[3] : current_canvas().logical_height());
                const double start_x = x + std::floor((min_x - x) / tile_width) * tile_width;
                const double start_y = y + std::floor((min_y - y) / tile_height) * tile_height;
                const double columns = std::ceil((max_x - start_x) / tile_width);
                const double rows = std::ceil((max_y - start_y) / tile_height);
                if (columns > 0 && rows > 0 && columns * rows > 1'000'000)
                    throw Error(ErrorKind::vm, "tiled sprite draw limit exceeded");
                for (double tile_y = start_y; tile_y < max_y; tile_y += tile_height)
                    for (double tile_x = start_x; tile_x < max_x; tile_x += tile_width)
                        assets.draw_sprite(current_canvas(), sprite, frame_index, tile_x, tile_y, sx, sy, 0,
                                           col, alpha);
                return std::monostate{};
    }
    Value builtin_h_draw_sprite_pos(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 11)
                    throw Error(ErrorKind::vm, "draw_sprite_pos requires 11 arguments");
                const double frame = n(1) < 0 ? value_number(self->v_image_index) : n(1);
                std::array<double, 8> corners{};
                for (std::size_t i = 0; i < corners.size(); ++i)
                    corners[i] = n(i + 2);
                assets.draw_sprite_pos(current_canvas(), static_cast<int>(n(0)), frame, corners, n(10));
                return std::monostate{};
    }
    Value builtin_h_draw_sprite_stretched(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto sprite = static_cast<int>(n(0));
                if (!assets.sprite_exists(sprite))
                    return std::monostate{};
                const auto &info = assets.sprite(sprite);
                const double sx = info.width ? n(4) / info.width : 1,
                             sy = info.height ? n(5) / info.height : 1;
                assets.draw_sprite(current_canvas(), sprite,
                                   n(1) < 0 ? value_number(self->v_image_index) : n(1), n(2), n(3),
                                   sx, sy, 0, 0xffffff, draw_alpha);
                return std::monostate{};
    }
    Value builtin_h_draw_sprite_stretched_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int sprite = static_cast<int>(n(0));
                if (!assets.sprite_exists(sprite))
                    return std::monostate{};
                const auto &info = assets.sprite(sprite);
                const double frame = n(1) < 0 ? value_number(self->v_image_index) : n(1);
                const double sx = info.width ? n(4) / info.width : 1;
                const double sy = info.height ? n(5) / info.height : 1;
                assets.draw_sprite(current_canvas(), sprite, frame, n(2), n(3), sx, sy, 0,
                                   static_cast<unsigned>(n(6)), n(7));
                return std::monostate{};
    }
    Value builtin_h_draw_getpixel(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int x = static_cast<int>(n(0)), y = static_cast<int>(n(1));
                if (x < 0 || y < 0 || x >= current_canvas().logical_width() ||
                    y >= current_canvas().logical_height())
                    return std::int32_t{-1};
                const auto pixel =
                    current_canvas().pixel(static_cast<int>(x * current_canvas().render_scale()),
                                           static_cast<int>(y * current_canvas().render_scale()));
                return std::int32_t{
                    static_cast<int>(((pixel >> 16) & 0xff) | (pixel & 0xff00) | ((pixel & 0xff) << 16))};
    }
    Value builtin_h_draw_sprite_part(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.draw_sprite_part(current_canvas(), static_cast<int>(n(0)),
                                        n(1) < 0 ? value_number(self->v_image_index) : n(1), n(2),
                                        n(3), n(4), n(5), n(6), n(7), 1, 1, 0xffffff, draw_alpha);
                return std::monostate{};
    }
    Value builtin_h_draw_sprite_part_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                assets.draw_sprite_part(current_canvas(), static_cast<int>(n(0)),
                                        n(1) < 0 ? value_number(self->v_image_index) : n(1), n(2),
                                        n(3), n(4), n(5), n(6), n(7), n(8), n(9),
                                        static_cast<unsigned>(n(10)), n(11));
                return std::monostate{};
    }
    Value builtin_h_draw_sprite_general(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 16)
                    throw Error(ErrorKind::vm, "draw_sprite_general requires 16 arguments");
                const double frame = n(1) < 0 ? value_number(self->v_image_index) : n(1);
                const std::array<unsigned, 4> colors = {
                    static_cast<unsigned>(n(11)), static_cast<unsigned>(n(12)),
                    static_cast<unsigned>(n(13)), static_cast<unsigned>(n(14))};
                assets.draw_sprite_general(current_canvas(), static_cast<int>(n(0)), frame, n(2), n(3), n(4),
                                           n(5), n(6), n(7), n(8), n(9), n(10), colors, n(15));
                return std::monostate{};
    }
    Value builtin_h_collision_line(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double x = n(0), y = n(1), dx = n(2) - x, dy = n(3) - y;
                const bool exclude = n(6) != 0;
                std::int32_t hit = -4;
                visit_active_targets(static_cast<int>(n(4)), self, other, [&](const InstancePtr &i) {
                    if (exclude && i == self)
                        return false;
                    const auto b = bounds(*i);
                    if (!b.valid)
                        return false;
                    double lo = 0, hi = 1;
                    auto clip = [&](double origin, double delta, double low, double high) {
                        if (delta == 0)
                            return origin >= low && origin < high;
                        double a = (low - origin) / delta, z = (high - origin) / delta;
                        if (a > z)
                            std::swap(a, z);
                        lo = std::max(lo, a);
                        hi = std::min(hi, z);
                        return lo <= hi;
                    };
                    if (clip(x, dx, b.left, b.right) && clip(y, dy, b.top, b.bottom)) {
                        hit = std::int32_t{i->id};
                        return true;
                    }
                    return false;
                });
                return hit;
    }
    Value builtin_h_collision_point(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool point = name == "collision_point";
                const double x1 = n(0), y1 = n(1), x2 = point ? x1 : n(2), y2 = point ? y1 : n(3);
                const auto object = static_cast<int>(n(point ? 2 : 4));
                const bool exclude = n(point ? 4 : 6) != 0;
                const double min_x = std::min(x1, x2), max_x = std::max(x1, x2);
                const double min_y = std::min(y1, y2), max_y = std::max(y1, y2);
                std::int32_t hit = -4;
                visit_active_targets(object, self, other, [&](const InstancePtr &i) {
                    if (exclude && i == self)
                        return false;
                    const auto b = bounds(*i);
                    if (!b.valid)
                        return false;
                    if (point ? (x1 >= b.left && x1 < b.right && y1 >= b.top && y1 < b.bottom)
                              : (max_x >= b.left && min_x < b.right && max_y >= b.top && min_y < b.bottom)) {
                        hit = std::int32_t{i->id};
                        return true;
                    }
                    return false;
                });
                return hit;
    }
    Value builtin_h_place_free(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                // GameMaker's place_free checks the caller's collision mask against
                // solid instances only. Coordinates are quantized to whole pixels
                // before the collision check, matching the engine's movement API.
                const double x = std::floor(n(0)), y = std::floor(n(1));
                if (collision_sprite(*self) < 0)
                    return true;
                const auto blocked_by = [&](const Instance &instance) {
                    return instance.alive && !instance.deactivated && &instance != self.get() &&
                           value_number(instance.var_at("solid")) != 0 && collision_sprite(instance) >= 0 &&
                           collides(*self, x, y, instance);
                };
                if (collect_spatial_candidates(bounds(*self, x, y))) {
                    for (const auto *instance : spatial_query_candidates)
                        if (blocked_by(*instance))
                            return false;
                } else {
                    for (const auto &instance : instances)
                        if (blocked_by(*instance))
                            return false;
                }
                return true;
    }
    Value builtin_h_place_meeting(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int target = static_cast<int>(n(2));
                const double x = n(0), y = n(1);
                const auto collided_with = [&](Instance &instance) -> std::optional<Value> {
                    if (!instance.alive || (target != -2 && instance.deactivated) ||
                        &instance == self.get() || !matches(instance, target) ||
                        !collides(*self, x, y, instance))
                        return std::nullopt;
                    return name == "place_meeting" ? Value{true} : Value{std::int32_t{instance.id}};
                };
                if (target != -1 && target != -2 && collect_spatial_candidates(bounds(*self, x, y))) {
                    for (auto *instance : spatial_query_candidates)
                        if (auto result = collided_with(*instance))
                            return std::move(*result);
                } else {
                    Value hit_val = name == "place_meeting" ? Value{false} : Value{std::int32_t{-4}};
                    visit_active_targets(target, self, other, [&](const InstancePtr &instance) {
                        if (instance != self && collides(*self, x, y, *instance)) {
                            hit_val = name == "place_meeting" ? Value{true} : Value{std::int32_t{instance->id}};
                            return true;
                        }
                        return false;
                    });
                    return hit_val;
                }
                return name == "place_meeting" ? Value{false} : Value{std::int32_t{-4}};
    }
    Value builtin_h_move_bounce_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool advanced = n(0) != 0;
                double hspeed = value_number(self->var_at("hspeed"));
                double vspeed = value_number(self->var_at("vspeed"));
                bool repositioned = false;
                const auto own_sprite = collision_sprite(*self);
                if (own_sprite >= 0) {
                    const auto own_bounds = bounds(*self);
                    const auto previous_bounds = advanced
                                                     ? bounds(*self, value_number(self->var_at("xprevious")),
                                                              value_number(self->var_at("yprevious")))
                                                     : Bounds{};
                    const auto process_candidate = [&](Instance *candidate) {
                        if (!candidate->alive || candidate == self.get() ||
                            collision_sprite(*candidate) < 0 ||
                            !collides(*self, value_number(self->var_at("x")),
                                      value_number(self->var_at("y")), *candidate))
                            return;
                        const auto other_bounds = bounds(*candidate);
                        if (!own_bounds.valid || !other_bounds.valid)
                            return;
                        const double overlap_x = std::min(own_bounds.right, other_bounds.right) -
                                                 std::max(own_bounds.left, other_bounds.left);
                        const double overlap_y = std::min(own_bounds.bottom, other_bounds.bottom) -
                                                 std::max(own_bounds.top, other_bounds.top);
                        if (overlap_x <= 0 || overlap_y <= 0)
                            return;
                        const double center_x =
                            (own_bounds.left + own_bounds.right - other_bounds.left - other_bounds.right) *
                            0.5;
                        const double center_y =
                            (own_bounds.top + own_bounds.bottom - other_bounds.top - other_bounds.bottom) *
                            0.5;
                        if (overlap_x < overlap_y ||
                            (overlap_x == overlap_y && std::fabs(hspeed) >= std::fabs(vspeed)))
                            hspeed = center_x == 0 ? -hspeed : std::copysign(std::fabs(hspeed), center_x);
                        else
                            vspeed = center_y == 0 ? -vspeed : std::copysign(std::fabs(vspeed), center_y);
                        if (advanced) {
                            self->var_ref("x") = value_number(self->var_at("xprevious"));
                            self->var_ref("y") = value_number(self->var_at("yprevious"));
                            repositioned = true;
                        }
                    };
                    const auto *additional_bounds = advanced ? &previous_bounds : nullptr;
                    if (collect_spatial_candidates(own_bounds, additional_bounds)) {
                        for (auto *candidate : spatial_query_candidates)
                            process_candidate(candidate);
                    } else {
                        for (const auto &candidate : instances)
                            process_candidate(candidate.get());
                    }
                }
                if (repositioned) {
                    note_collision_geometry_change();
                    update_spatial_instance(*self);
                }
                self->var_ref("hspeed") = hspeed;
                self->var_ref("vspeed") = vspeed;
                self->var_ref("speed") = std::hypot(hspeed, vspeed);
                if (hspeed != 0 || vspeed != 0)
                    self->var_ref("direction") =
                        std::fmod(std::atan2(-vspeed, hspeed) * 180 / 3.141592653589793 + 360, 360);
                return std::monostate{};
    }
    Value builtin_h_keyboard_clear(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto key = static_cast<int>(n(0));
                if (key >= 0 && key < 256) {
                    const auto k = static_cast<std::size_t>(key);
                    // GameMaker keeps a cleared held key ignored until the real key is
                    // released. Clearing only the per-frame state lets SDL's held state
                    // restore the key on the next tick, so menus can inherit movement
                    // or action input from before they opened.
                    if (physical_held[k])
                        cleared_until_release[k] = true;
                    held[k] = pressed[k] = released[k] = false;
                    previous_held[k] = false;
                }
                return 0.0;
    }
    Value builtin_h_action_move(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto directions = text(0);
                if (directions.size() != 9)
                    throw Error(ErrorKind::vm, "action_move requires nine directions");
                std::vector<int> choices;
                for (int k = 0; k < 9; ++k)
                    if (directions[static_cast<std::size_t>(k)] == '1')
                        choices.push_back(k);
                if (choices.empty())
                    return 0.0;
                const int chosen =
                    choices[std::uniform_int_distribution<std::size_t>(0, choices.size() - 1)(random)];
                const double angles[] = {225, 270, 315, 180, 0, 0, 135, 90, 45};
                const double speed = chosen == 4 ? 0 : n(1), angle = angles[chosen],
                             rad = angle * 3.141592653589793 / 180;
                self->var_ref("speed") = speed;
                self->var_ref("direction") = angle;
                self->var_ref("hspeed") = speed * std::cos(rad);
                self->var_ref("vspeed") = -speed * std::sin(rad);
                return 0.0;
    }
    Value builtin_h_action_move_point(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                double target_x = n(0), target_y = n(1);
                if (auto it = globals.find("__argument_relative");
                    it != globals.end() && value_number(it->second) != 0) {
                    target_x += value_number(self->var_at("x"));
                    target_y += value_number(self->var_at("y"));
                }
                const double dx = target_x - value_number(self->var_at("x"));
                const double dy = target_y - value_number(self->var_at("y"));
                const double length = std::hypot(dx, dy), speed = n(2);
                self->var_ref("speed") = speed;
                if (length == 0) {
                    self->var_ref("hspeed") = 0.0;
                    self->var_ref("vspeed") = 0.0;
                } else {
                    self->var_ref("direction") =
                        std::fmod(std::atan2(-dy, dx) * 180 / 3.141592653589793 + 360, 360);
                    self->var_ref("hspeed") = dx * speed / length;
                    self->var_ref("vspeed") = dy * speed / length;
                }
                return std::monostate{};
    }
    Value builtin_h_action_set_motion(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                double direction = n(0), speed = n(1);
                if (auto it = globals.find("__argument_relative");
                    it != globals.end() && value_number(it->second) != 0) {
                    direction += value_number(self->var_at("direction"));
                    speed += value_number(self->var_at("speed"));
                }
                direction = std::fmod(std::fmod(direction, 360.0) + 360.0, 360.0);
                const double radians = direction * 3.141592653589793 / 180;
                self->var_ref("direction") = direction;
                self->var_ref("speed") = speed;
                self->var_ref("hspeed") = speed * std::cos(radians);
                self->var_ref("vspeed") = -speed * std::sin(radians);
                return std::monostate{};
    }
    Value builtin_h_action_set_alarm(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int alarm = static_cast<int>(n(1));
                if (alarm < 0 || alarm >= 12)
                    throw Error(ErrorKind::vm, "alarm index out of range");
                self->var_ref("alarm[" + std::to_string(alarm) + "]") = std::int32_t{static_cast<int>(n(0))};
                return 0.0;
    }
    Value builtin_h_action_set_friction(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                double value = n(0);
                if (auto it = globals.find("__argument_relative");
                    it != globals.end() && value_number(it->second) != 0)
                    value += value_number(self->var_at("friction"));
                self->var_ref("friction") = value;
                return 0.0;
    }
    Value builtin_h_action_set_gravity(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                double direction = n(0), gravity = n(1);
                if (auto it = globals.find("__argument_relative");
                    it != globals.end() && value_number(it->second) != 0) {
                    direction += value_number(self->var_at("gravity_direction"));
                    gravity += value_number(self->var_at("gravity"));
                }
                self->var_ref("gravity_direction") = direction;
                self->var_ref("gravity") = gravity;
                return std::monostate{};
    }
    Value builtin_h_action_set_hspeed(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto set_velocity = [&](std::string_view component, double value) { builtin_set_velocity(self, component, value); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto component = name == "action_set_hspeed" ? "hspeed" : "vspeed";
                double value = n(0);
                if (auto it = globals.find("__argument_relative");
                    it != globals.end() && value_number(it->second) != 0)
                    value += value_number(self->var_at(component));
                set_velocity(component, value);
                return std::monostate{};
    }
    Value builtin_h_action_set_relative(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                globals["__argument_relative"] = n(0) != 0;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_mp_grid_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 6)
                    throw Error(ErrorKind::vm, "mp_grid_create requires six arguments");
                const int columns = number(args[2]), rows = number(args[3]);
                const double cell_width = n(4), cell_height = n(5);
                if (columns <= 0 || rows <= 0 || columns > 10000 || rows > 10000 ||
                    static_cast<std::uint64_t>(columns) * static_cast<std::uint64_t>(rows) > 1'000'000 ||
                    cell_width <= 0 || cell_height <= 0)
                    return std::int32_t{-1};
                MotionPlanningGrid grid;
                grid.x = n(0);
                grid.y = n(1);
                grid.columns = columns;
                grid.rows = rows;
                grid.cell_width = cell_width;
                grid.cell_height = cell_height;
                grid.blocked.resize(static_cast<std::size_t>(columns) * rows);
                const int id = next_mp_grid_id++;
                mp_grids.emplace(id, std::move(grid));
                return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_mp_grid_draw(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto found = mp_grids.find(number(args[0]));
                if (found == mp_grids.end())
                    return false;
                const auto &grid = found->second;
                const double saved_alpha = draw_alpha;
                const unsigned saved_color = draw_color;
                current_canvas().alpha(saved_alpha * 0.35);
                for (int row = 0; row < grid.rows; ++row)
                    for (int column = 0; column < grid.columns; ++column) {
                        const auto index = static_cast<std::size_t>(row) * grid.columns + column;
                        current_canvas().color(grid.blocked[index] ? 0x0000ffU : 0x00ff00U);
                        assets.rectangle(current_canvas(), grid.x + column * grid.cell_width,
                                         grid.y + row * grid.cell_height,
                                         grid.x + (column + 1) * grid.cell_width,
                                         grid.y + (row + 1) * grid.cell_height, false);
                    }
                current_canvas().color(saved_color);
                current_canvas().alpha(saved_alpha);
                return true;
    }
    REGML_TWL Value builtin_h_mp_grid_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                auto found = mp_grids.find(id);
                if (name == "mp_grid_destroy") {
                    if (found != mp_grids.end())
                        mp_grids.erase(found);
                    return std::monostate{};
                }
                if (found == mp_grids.end())
                    return name == "mp_grid_add_instances" ? Value{std::int32_t{0}} : Value{std::monostate{}};
                auto &grid = found->second;
                if (name == "mp_grid_clear_all") {
                    std::fill(grid.blocked.begin(), grid.blocked.end(), 0);
                    return std::monostate{};
                }
                auto set_cell = [&](int column, int row, bool blocked) {
                    if (column < 0 || row < 0 || column >= grid.columns || row >= grid.rows)
                        return;
                    grid.blocked[static_cast<std::size_t>(row) * grid.columns + column] = blocked ? 1 : 0;
                };
                auto cell_at = [&](double x, double y) {
                    return std::pair{static_cast<int>(std::floor((x - grid.x) / grid.cell_width)),
                                     static_cast<int>(std::floor((y - grid.y) / grid.cell_height))};
                };
                if (name == "mp_grid_add_cell" || name == "mp_grid_clear_cell") {
                    const auto [column, row] = cell_at(n(1), n(2));
                    set_cell(column, row, name == "mp_grid_add_cell");
                    return std::monostate{};
                }
                auto set_rectangle = [&](double x1, double y1, double x2, double y2, bool blocked) {
                    const auto [left, top] = cell_at(std::min(x1, x2), std::min(y1, y2));
                    const auto [right, bottom] = cell_at(std::max(x1, x2), std::max(y1, y2));
                    for (int row = top; row <= bottom; ++row)
                        for (int column = left; column <= right; ++column)
                            set_cell(column, row, blocked);
                };
                if (name == "mp_grid_add_rectangle" || name == "mp_grid_clear_rectangle") {
                    set_rectangle(n(1), n(2), n(3), n(4), name == "mp_grid_add_rectangle");
                    return std::monostate{};
                }
                const int object = number(args[1]);
                visit_target_candidates(object, [&](const InstancePtr &instance) {
                    if (!instance->alive || instance->deactivated)
                        return false;
                    const auto box = bounds(*instance, value_number(instance->var_at("x")),
                                            value_number(instance->var_at("y")));
                    if (!box.valid)
                        return false;
                    set_rectangle(box.left, box.top, box.right, box.bottom, true);
                    return false;
                });
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_mp_grid_path(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int grid_id = number(args[0]), path_id = number(args[1]);
                const auto grid_it = mp_grids.find(grid_id);
                if (grid_it == mp_grids.end() || path_id < 0 ||
                    static_cast<std::size_t>(path_id) >= paths.size() ||
                    !paths[static_cast<std::size_t>(path_id)].valid)
                    return false;
                const auto &grid = grid_it->second;
                auto &path = paths[static_cast<std::size_t>(path_id)];
                path.control_points.clear();
                path.points.clear();
                path.length = 0;
                const auto [start_x, start_y] = [&] {
                    const auto column = static_cast<int>(std::floor((n(2) - grid.x) / grid.cell_width));
                    const auto row = static_cast<int>(std::floor((n(3) - grid.y) / grid.cell_height));
                    return std::pair{column, row};
                }();
                const auto [goal_x, goal_y] = [&] {
                    const auto column = static_cast<int>(std::floor((n(4) - grid.x) / grid.cell_width));
                    const auto row = static_cast<int>(std::floor((n(5) - grid.y) / grid.cell_height));
                    return std::pair{column, row};
                }();
                auto cell_index = [&](int column, int row) {
                    return static_cast<std::size_t>(row) * grid.columns + column;
                };
                auto valid = [&](int column, int row) {
                    return column >= 0 && row >= 0 && column < grid.columns && row < grid.rows;
                };
                if (!valid(start_x, start_y) || !valid(goal_x, goal_y))
                    return false;
                const auto start = cell_index(start_x, start_y), goal = cell_index(goal_x, goal_y);
                const bool diagonal = n(6) != 0;
                const auto cell_count = grid.blocked.size();
                const double infinity = std::numeric_limits<double>::infinity();
                std::vector<double> costs(cell_count, infinity);
                std::vector<std::size_t> previous(cell_count, cell_count);
                using SearchNode = std::pair<double, std::size_t>;
                std::priority_queue<SearchNode, std::vector<SearchNode>, std::greater<>> frontier;
                auto heuristic = [&](int x, int y) {
                    const int dx = std::abs(goal_x - x), dy = std::abs(goal_y - y);
                    return diagonal ? static_cast<double>(std::max(dx, dy)) +
                                          (1.4142135623730951 - 1.0) * std::min(dx, dy)
                                    : static_cast<double>(dx + dy);
                };
                costs[start] = 0;
                frontier.emplace(heuristic(start_x, start_y), start);
                static constexpr std::array<std::pair<int, int>, 8> neighbors = {
                    std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1},  std::pair{0, -1},
                    std::pair{1, 1}, std::pair{1, -1}, std::pair{-1, 1}, std::pair{-1, -1}};
                while (!frontier.empty()) {
                    const auto current = frontier.top().second;
                    frontier.pop();
                    if (current == goal)
                        break;
                    const int column = static_cast<int>(current % grid.columns);
                    const int row = static_cast<int>(current / grid.columns);
                    for (std::size_t direction = 0; direction < (diagonal ? 8U : 4U); ++direction) {
                        const auto [dx, dy] = neighbors[direction];
                        const int next_x = column + dx, next_y = row + dy;
                        if (!valid(next_x, next_y))
                            continue;
                        const auto next = cell_index(next_x, next_y);
                        if (grid.blocked[next] && next != goal)
                            continue;
                        if (dx && dy &&
                            (grid.blocked[cell_index(column + dx, row)] ||
                             grid.blocked[cell_index(column, row + dy)]))
                            continue;
                        const double candidate = costs[current] + (dx && dy ? 1.4142135623730951 : 1.0);
                        if (candidate >= costs[next])
                            continue;
                        costs[next] = candidate;
                        previous[next] = current;
                        frontier.emplace(candidate + heuristic(next_x, next_y), next);
                    }
                }
                if (start != goal && previous[goal] == cell_count)
                    return false;
                std::vector<std::size_t> route{goal};
                for (auto cursor = goal; cursor != start;) {
                    cursor = previous[cursor];
                    if (cursor == cell_count)
                        return false;
                    route.push_back(cursor);
                }
                std::reverse(route.begin(), route.end());
                path.smooth = false;
                path.closed = false;
                path.control_points.reserve(route.size());
                for (const auto index : route) {
                    const int column = static_cast<int>(index % grid.columns);
                    const int row = static_cast<int>(index / grid.columns);
                    path.control_points.push_back({grid.x + (column + 0.5) * grid.cell_width,
                                                   grid.y + (row + 0.5) * grid.cell_height, 100, 0});
                }
                rebuild_path(path);
                return true;
    }
    REGML_TWL Value builtin_h_path_add(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                Path path;
                path.closed = true;
                paths.push_back(std::move(path));
                return static_cast<std::int32_t>(paths.size() - 1);
    }
    REGML_TWL Value builtin_h_path_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                const bool exists = id >= 0 && static_cast<std::size_t>(id) < paths.size() &&
                                    paths[static_cast<std::size_t>(id)].valid;
                if (name == "path_exists")
                    return exists;
                if (!exists)
                    throw Error(ErrorKind::vm, "invalid path ID");
                auto &path = paths[static_cast<std::size_t>(id)];
                if (name == "path_delete") {
                    path.valid = false;
                    path.control_points.clear();
                    path.points.clear();
                    path.length = 0;
                    for (const auto &instance : instances)
                        if (number(instance->var_at("path_index")) == id)
                            instance->var_ref("path_index") = std::int32_t{-1};
                    return std::monostate{};
                }
                if (name == "path_clear_points") {
                    path.control_points.clear();
                    path.points.clear();
                    path.length = 0;
                    return std::monostate{};
                }
                if (name == "path_add_point") {
                    if (args.size() < 3)
                        throw Error(ErrorKind::vm, "path_add_point requires x and y coordinates");
                    if (path.control_points.size() >= 65536)
                        throw Error(ErrorKind::vm, "path point limit exceeded");
                    path.control_points.push_back({n(1), n(2), args.size() > 3 ? n(3) : 100.0, 0});
                    rebuild_path(path);
                    return std::monostate{};
                }
                if (name == "path_set_closed") {
                    path.closed = n(1) != 0;
                    rebuild_path(path);
                    return std::monostate{};
                }
                if (name == "path_set_kind") {
                    path.smooth = n(1) != 0;
                    rebuild_path(path);
                    return std::monostate{};
                }
                if (name == "path_set_precision") {
                    path.precision = static_cast<unsigned>(std::clamp(number(n(1)), 1, 8));
                    rebuild_path(path);
                    return std::monostate{};
                }
                if (name == "path_get_length")
                    return path.length;
                if (name == "path_get_number")
                    return static_cast<std::int32_t>(path.control_points.size());
                const int point = static_cast<int>(n(1));
                if (point < 0 || static_cast<std::size_t>(point) >= path.control_points.size())
                    return 0.0;
                const auto &value = path.control_points[static_cast<std::size_t>(point)];
                if (name == "path_get_x" || name == "path_get_point_x")
                    return value.x;
                if (name == "path_get_y" || name == "path_get_point_y")
                    return value.y;
                return value.speed;
    }
    REGML_TWL Value builtin_h_path_end(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                self->var_ref("path_index") = std::int32_t{-1};
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_start(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                if (id < 0 || static_cast<std::size_t>(id) >= paths.size())
                    throw Error(ErrorKind::vm, "invalid path ID");
                const auto &path = paths[static_cast<std::size_t>(id)];
                if (path.points.empty())
                    return std::monostate{};
                const auto &first = path.points.front();
                self->var_ref("path_index") = std::int32_t{id};
                self->vars["path_speed"] = n(1);
                self->vars["path_position"] = n(1) < 0 ? 1.0 : 0.0;
                self->vars["path_endaction"] = args[2];
                self->vars["path_scale"] = 1.0;
                self->vars["path_orientation"] = 0.0;
                self->vars["path_xstart"] = n(3) != 0 ? 0.0 : value_number(self->var_at("x")) - first.x;
                self->vars["path_ystart"] = n(3) != 0 ? 0.0 : value_number(self->var_at("y")) - first.y;
                return std::monostate{};
    }
    Value builtin_h_motion_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double radians = n(0) * 3.141592653589793 / 180.0;
                double hspeed = n(1) * std::cos(radians);
                double vspeed = -n(1) * std::sin(radians);
                if (name == "motion_add") {
                    hspeed += value_number(self->var_at("hspeed"));
                    vspeed += value_number(self->var_at("vspeed"));
                }
                self->var_ref("hspeed") = hspeed;
                self->var_ref("vspeed") = vspeed;
                self->var_ref("speed") = std::hypot(hspeed, vspeed);
                if (hspeed != 0 || vspeed != 0)
                    self->var_ref("direction") =
                        std::fmod(std::atan2(-vspeed, hspeed) * 180 / 3.141592653589793 + 360, 360);
                return std::monostate{};
    }
    Value builtin_h_move_towards_point(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double dx = n(0) - value_number(self->var_at("x")),
                             dy = n(1) - value_number(self->var_at("y")), length = std::hypot(dx, dy),
                             speed = n(2);
                self->var_ref("speed") = speed;
                self->var_ref("direction") = std::fmod(std::atan2(-dy, dx) * 180 / 3.141592653589793 + 360, 360);
                self->var_ref("hspeed") = length != 0 ? dx * speed / length : 0;
                self->var_ref("vspeed") = length != 0 ? dy * speed / length : 0;
                return 0.0;
    }
    Value builtin_h_distance_to_point(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto b = bounds(*self);
                return std::hypot(std::max({b.left - n(0), 0.0, n(0) - b.right}),
                                  std::max({b.top - n(1), 0.0, n(1) - b.bottom}));
    }
    Value builtin_h_point_distance(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::hypot(n(2) - n(0), n(3) - n(1));
    }
    Value builtin_h_point_distance_3d(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::sqrt((n(3) - n(0)) * (n(3) - n(0)) + (n(4) - n(1)) * (n(4) - n(1)) +
                                 (n(5) - n(2)) * (n(5) - n(2)));
    }
    Value builtin_h_dot_product(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return n(0) * n(2) + n(1) * n(3);
    }
    Value builtin_h_dot_product_3d(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return n(0) * n(3) + n(1) * n(4) + n(2) * n(5);
    }
    Value builtin_h_point_direction(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::fmod(std::atan2(n(1) - n(3), n(2) - n(0)) * 180 / 3.141592653589793 + 360, 360);
    }
    Value builtin_h_lengthdir_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return n(0) * std::cos(n(1) * 3.141592653589793 / 180);
    }
    Value builtin_h_lengthdir_y(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return -n(0) * std::sin(n(1) * 3.141592653589793 / 180);
    }
    Value builtin_h_degtorad(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return n(0) * 3.141592653589793 / 180;
    }
    Value builtin_h_darctan2(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::atan2(n(0), n(1)) * 180 / 3.141592653589793;
    }
    Value builtin_h_arctan2(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::atan2(n(0), n(1));
    }
    Value builtin_h_tan(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::tan(n(0));
    }
    Value builtin_h_log2(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;
return std::log2(n(0));
    }
    Value builtin_h_make_color_rgb(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto channel = [&](std::size_t i) {
                    return static_cast<unsigned>(std::clamp(n(i), 0.0, 255.0));
                };
                return std::int32_t{static_cast<int>((channel(2) << 16) | (channel(1) << 8) | channel(0))};
    }
    Value builtin_h_make_color_hsv(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double hue = std::fmod(std::fmod(n(0), 256.0) + 256.0, 256.0) * 6 / 256;
                const double saturation = std::clamp(n(1), 0.0, 255.0) / 255;
                const double value = std::clamp(n(2), 0.0, 255.0) / 255;
                const double chroma = value * saturation,
                             x = chroma * (1 - std::fabs(std::fmod(hue, 2.0) - 1));
                double r = 0, g = 0, b = 0;
                if (hue < 1) {
                    r = chroma;
                    g = x;
                } else if (hue < 2) {
                    r = x;
                    g = chroma;
                } else if (hue < 3) {
                    g = chroma;
                    b = x;
                } else if (hue < 4) {
                    g = x;
                    b = chroma;
                } else if (hue < 5) {
                    r = x;
                    b = chroma;
                } else {
                    r = chroma;
                    b = x;
                }
                const auto channel = [&](double c) {
                    return static_cast<unsigned>(std::lround((c + value - chroma) * 255));
                };
                return std::int32_t{static_cast<int>((channel(b) << 16) | (channel(g) << 8) | channel(r))};
    }
    Value builtin_h_merge_color(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::int32_t{static_cast<int>(
                    lerp_color(static_cast<unsigned>(n(0)), static_cast<unsigned>(n(1)), n(2)))};
    }
    Value builtin_h_color_get_red(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto color = static_cast<std::uint32_t>(number(args[0]));
                const unsigned shift = name.ends_with("red") ? 0U : name.ends_with("green") ? 8U : 16U;
                return std::int32_t{static_cast<std::int32_t>((color >> shift) & 0xffU)};
    }
    Value builtin_h_color_get_hue(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto color = static_cast<std::uint32_t>(number(args[0]));
                const double red = static_cast<double>(color & 255U) / 255.0;
                const double green = static_cast<double>((color >> 8) & 255U) / 255.0;
                const double blue = static_cast<double>((color >> 16) & 255U) / 255.0;
                const double maximum = std::max({red, green, blue}), minimum = std::min({red, green, blue});
                const double delta = maximum - minimum;
                if (name == "color_get_value")
                    return maximum * 255.0;
                if (name == "color_get_saturation")
                    return maximum == 0 ? 0.0 : delta / maximum * 255.0;
                double hue = 0;
                if (delta != 0) {
                    if (maximum == red)
                        hue = 60.0 * std::fmod((green - blue) / delta, 6.0);
                    else if (maximum == green)
                        hue = 60.0 * ((blue - red) / delta + 2.0);
                    else
                        hue = 60.0 * ((red - green) / delta + 4.0);
                    if (hue < 0)
                        hue += 360.0;
                }
                return hue * 256.0 / 360.0;
    }
    Value builtin_h_point_in_rectangle(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double left = std::min(n(2), n(4)), right = std::max(n(2), n(4));
                const double top = std::min(n(3), n(5)), bottom = std::max(n(3), n(5));
                return n(0) >= left && n(0) <= right && n(1) >= top && n(1) <= bottom;
    }
    Value builtin_h_rectangle_in_rectangle(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double sl = std::min(n(0), n(2)), sr = std::max(n(0), n(2));
                const double st = std::min(n(1), n(3)), sb = std::max(n(1), n(3));
                const double dl = std::min(n(4), n(6)), dr = std::max(n(4), n(6));
                const double dt = std::min(n(5), n(7)), db = std::max(n(5), n(7));
                if (sr < dl || sl > dr || sb < dt || st > db)
                    return std::int32_t{0};
                return std::int32_t{sl >= dl && sr <= dr && st >= dt && sb <= db ? 1 : 2};
    }
    Value builtin_h_instance_nearest(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double x = n(0), y = n(1);
                InstancePtr nearest;
                double nearest_distance = std::numeric_limits<double>::infinity();
                visit_active_targets(static_cast<int>(n(2)), self, other, [&](const InstancePtr &instance) {
                    const double dx = value_number(instance->v_x) - x;
                    const double dy = value_number(instance->v_y) - y;
                    const double distance = dx * dx + dy * dy;
                    if (distance < nearest_distance) {
                        nearest = instance;
                        nearest_distance = distance;
                    }
                    return false;
                });
                return nearest ? Value{std::int32_t{nearest->id}} : Value{std::int32_t{-4}};
    }
    Value builtin_h_position_meeting(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double x = n(0), y = n(1);
                bool hit = false;
                visit_active_targets(static_cast<int>(n(2)), self, other, [&](const InstancePtr &instance) {
                    const auto b = bounds(*instance);
                    if (!b.valid || x < b.left || x >= b.right || y < b.top || y >= b.bottom)
                        return false;
                    const auto mask = collision_mask(*instance, value_number(instance->v_x),
                                                     value_number(instance->v_y));
                    if (!mask.sprite || mask.pixels.empty() || mask_contains(mask, x, y)) {
                        hit = true;
                        return true;
                    }
                    return false;
                });
                return hit;
    }
    Value builtin_h_instance_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double x = n(0), y = n(1);
                std::int32_t hit = -4;
                visit_active_targets(static_cast<int>(n(2)), self, other, [&](const InstancePtr &i) {
                    if (i == self)
                        return false;
                    const auto b = bounds(*i);
                    if (b.valid && x >= b.left && x < b.right && y >= b.top && y < b.bottom) {
                        hit = std::int32_t{i->id};
                        return true;
                    }
                    return false;
                });
                return hit;
    }
    Value builtin_h_instance_place_list(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 5 || !self)
                    throw Error(ErrorKind::vm,
                                "instance_place_list requires x, y, object, list, and ordered");
                const double x = n(0), y = n(1);
                auto &list = lists.at(static_cast<int>(n(3)));
                std::vector<InstancePtr> hits;
                visit_active_targets(static_cast<int>(n(2)), self, other, [&](const InstancePtr &instance) {
                    if (instance != self && collides(*self, x, y, *instance))
                        hits.push_back(instance);
                    return false;
                });
                if (n(4) != 0) {
                    std::stable_sort(hits.begin(), hits.end(),
                                     [&](const InstancePtr &left, const InstancePtr &right) {
                                         const double lx = value_number(left->v_x) - x;
                                         const double ly = value_number(left->v_y) - y;
                                         const double rx = value_number(right->v_x) - x;
                                         const double ry = value_number(right->v_y) - y;
                                         return lx * lx + ly * ly < rx * rx + ry * ry;
                                     });
                }
                for (const auto &instance : hits)
                    list.emplace_back(std::int32_t{instance->id});
                return static_cast<std::int32_t>(hits.size());
    }
    Value builtin_h_collision_rectangle_list(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 9)
                    throw Error(
                        ErrorKind::vm,
                        "collision_rectangle_list requires rectangle, object, flags, list, and ordering");
                const double x1 = std::min(n(0), n(2)), x2 = std::max(n(0), n(2));
                const double y1 = std::min(n(1), n(3)), y2 = std::max(n(1), n(3));
                const int object = static_cast<int>(n(4));
                const bool precise = n(5) != 0, not_me = n(6) != 0, ordered = n(8) != 0;
                auto &list = lists.at(static_cast<int>(n(7)));
                std::vector<InstancePtr> hits;
                visit_active_targets(object, self, other, [&](const InstancePtr &instance) {
                    if (not_me && instance == self)
                        return false;
                    const auto b = bounds(*instance);
                    if (!b.valid || x1 > b.right || x2 < b.left || y1 > b.bottom || y2 < b.top)
                        return false;
                    bool hit = true;
                    const int sprite_id = collision_sprite(*instance);
                    if (precise && sprite_id >= 0 && assets.sprite(sprite_id).precise) {
                        const auto mask = collision_mask(*instance, value_number(instance->v_x),
                                                         value_number(instance->v_y));
                        hit = false;
                        const int left = static_cast<int>(std::floor(std::max(x1, b.left)));
                        const int right = static_cast<int>(std::ceil(std::min(x2, b.right)));
                        const int top = static_cast<int>(std::floor(std::max(y1, b.top)));
                        const int bottom = static_cast<int>(std::ceil(std::min(y2, b.bottom)));
                        for (int py = top; py < bottom && !hit; ++py)
                            for (int px = left; px < right; ++px)
                                if (mask_contains(mask, px + 0.5, py + 0.5)) {
                                    hit = true;
                                    break;
                                }
                    }
                    if (hit)
                        hits.push_back(instance);
                    return false;
                });
                if (ordered) {
                    const double cx = (x1 + x2) * 0.5, cy = (y1 + y2) * 0.5;
                    std::stable_sort(hits.begin(), hits.end(),
                                     [&](const InstancePtr &left, const InstancePtr &right) {
                                         const double lx = value_number(left->v_x) - cx;
                                         const double ly = value_number(left->v_y) - cy;
                                         const double rx = value_number(right->v_x) - cx;
                                         const double ry = value_number(right->v_y) - cy;
                                         return lx * lx + ly * ly < rx * rx + ry * ry;
                                     });
                }
                for (const auto &instance : hits)
                    list.emplace_back(std::int32_t{instance->id});
                return static_cast<std::int32_t>(hits.size());
    }
    Value builtin_h_collision_line_list(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < (name == "collision_line_list" ? 9U : 8U))
                    throw Error(ErrorKind::vm, std::string(name) + " received too few arguments");
                const bool line = name == "collision_line_list";
                const double x1 = n(0), y1 = n(1);
                const double x2 = line ? n(2) : x1, y2 = line ? n(3) : y1;
                const double radius = line ? 0 : std::max(0.0, n(2));
                const int object = number(args[line ? 4 : 3]);
                const bool not_me = n(line ? 6 : 5) != 0;
                const int list_id = number(args[line ? 7 : 6]);
                const bool ordered = n(line ? 8 : 7) != 0;
                auto &list = lists.at(list_id);
                std::vector<std::pair<InstancePtr, double>> hits;
                visit_active_targets(object, self, other, [&](const InstancePtr &instance) {
                    if (not_me && instance == self)
                        return false;
                    const auto box = bounds(*instance);
                    if (!box.valid)
                        return false;
                    bool hit = false;
                    double order = 0;
                    if (line) {
                        double low = 0, high = 1;
                        auto clip = [&](double origin, double delta, double minimum, double maximum) {
                            if (delta == 0)
                                return origin >= minimum && origin < maximum;
                            double enter = (minimum - origin) / delta, leave = (maximum - origin) / delta;
                            if (enter > leave)
                                std::swap(enter, leave);
                            low = std::max(low, enter);
                            high = std::min(high, leave);
                            return low <= high;
                        };
                        hit =
                            clip(x1, x2 - x1, box.left, box.right) && clip(y1, y2 - y1, box.top, box.bottom);
                        order = low;
                    } else {
                        const double closest_x = std::clamp(x1, box.left, box.right);
                        const double closest_y = std::clamp(y1, box.top, box.bottom);
                        const double dx = closest_x - x1, dy = closest_y - y1;
                        hit = dx * dx + dy * dy <= radius * radius;
                        const double ox = value_number(instance->v_x) - x1;
                        const double oy = value_number(instance->v_y) - y1;
                        order = ox * ox + oy * oy;
                    }
                    if (hit)
                        hits.emplace_back(instance, order);
                    return false;
                });
                if (ordered)
                    std::stable_sort(hits.begin(), hits.end(), [](const auto &left, const auto &right) {
                        return left.second < right.second;
                    });
                for (const auto &[instance, distance] : hits) {
                    (void)distance;
                    list.emplace_back(std::int32_t{instance->id});
                }
                return static_cast<std::int32_t>(hits.size());
    }
    Value builtin_h_distance_to_object(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto source = bounds(*self);
                double nearest_sq = std::numeric_limits<double>::infinity();
                visit_active_targets(static_cast<int>(n(0)), self, other, [&](const InstancePtr &i) {
                    if (i == self)
                        return false;
                    const auto target = bounds(*i);
                    if (source.valid && target.valid) {
                        const double dx = std::max({target.left - source.right, source.left - target.right, 0.0});
                        const double dy = std::max({target.top - source.bottom, source.top - target.bottom, 0.0});
                        nearest_sq = std::min(nearest_sq, dx * dx + dy * dy);
                    }
                    return false;
                });
                return std::isfinite(nearest_sq) ? std::sqrt(nearest_sq) : -1.0;
    }
    Value builtin_h_collision_circle(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double x = n(0), y = n(1), radius = std::max(0.0, n(2));
                const double r2 = radius * radius;
                const bool not_me = args.size() > 5 && n(5) != 0;
                std::int32_t hit = -4;
                visit_active_targets(static_cast<int>(n(3)), self, other, [&](const InstancePtr &i) {
                    if ((not_me && i == self) || i->id == -4)
                        return false;
                    const auto b = bounds(*i);
                    if (!b.valid)
                        return false;
                    const double cx = std::clamp(x, b.left, b.right), cy = std::clamp(y, b.top, b.bottom);
                    if ((cx - x) * (cx - x) + (cy - y) * (cy - y) <= r2) {
                        hit = std::int32_t{i->id};
                        return true;
                    }
                    return false;
                });
                return hit;
    }


    Value builtin_h_collision_ellipse(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double left = std::min(n(0), n(2)), right = std::max(n(0), n(2));
                const double top = std::min(n(1), n(3)), bottom = std::max(n(1), n(3));
                const double center_x = (left + right) * 0.5, center_y = (top + bottom) * 0.5;
                const double radius_x = (right - left) * 0.5, radius_y = (bottom - top) * 0.5;
                if (radius_x <= 0 || radius_y <= 0)
                    return std::int32_t{-4};
                const bool not_me = n(6) != 0;
                for (const auto &instance : targets(number(args[4]), self, other)) {
                    if (not_me && instance == self)
                        continue;
                    const auto box = bounds(*instance);
                    if (!box.valid)
                        continue;
                    const double closest_x = std::clamp(center_x, box.left, box.right);
                    const double closest_y = std::clamp(center_y, box.top, box.bottom);
                    const double x = (closest_x - center_x) / radius_x;
                    const double y = (closest_y - center_y) / radius_y;
                    if (x * x + y * y <= 1.0)
                        return std::int32_t{instance->id};
                }
                return std::int32_t{-4};
    }
    Value builtin_h_move_snap(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double sx = n(0), sy = n(1);
                bool repositioned = false;
                if (sx > 0) {
                    self->var_ref("x") = std::round(value_number(self->var_at("x")) / sx) * sx;
                    note_collision_geometry_change();
                    repositioned = true;
                }
                if (sy > 0) {
                    self->var_ref("y") = std::round(value_number(self->var_at("y")) / sy) * sy;
                    note_collision_geometry_change();
                    repositioned = true;
                }
                if (repositioned)
                    update_spatial_instance(*self);
                return std::monostate{};
    }
    Value builtin_h_instance_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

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
                return first_target(static_cast<int>(n(0)), self, other) != nullptr;
    }
    Value builtin_h_event_inherited(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (event_stack.empty())
                    throw Error(ErrorKind::vm, "event_inherited outside an event");
                const auto f = event_stack.back();
                const auto parent = objects.at(static_cast<std::size_t>(f.object)).parent;
                if (parent >= 0)
                    event(self, f.type, f.subtype, parent, other);
                return std::monostate{};
    }
    Value builtin_h_event_perform(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int type = static_cast<int>(n(0)), subtype = static_cast<int>(n(1));
                if (type < 0 || type > 12)
                    throw Error(ErrorKind::vm, "event_perform event type out of range");
                event(self, type, subtype, -1, other);
                return std::monostate{};
    }
    Value builtin_h_event_user(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                event(self, 7, 10 + static_cast<int>(n(0)), -1, other);
                return std::monostate{};
    }
    Value builtin_h_action_move_to(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                self->var_ref("x") = n(0);
                self->var_ref("y") = n(1);
                note_collision_geometry_change();
                update_spatial_instance(*self);
                return std::monostate{};
    }
    Value builtin_h_instance_number(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int target = static_cast<int>(n(0));
                if (target == -1 || target == -2)
                    return first_target(target, self, other) ? 1.0 : 0.0;
                std::size_t count = 0;
                visit_target_candidates(target, [&](const InstancePtr &instance) {
                    if (instance->alive && !instance->deactivated)
                        ++count;
                    return false;
                });
                return static_cast<double>(count);
    }
    Value builtin_h_instance_find(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int target = static_cast<int>(n(0));
                auto index = static_cast<std::size_t>(n(1));
                if (target == -1 || target == -2) {
                    const auto *found = index == 0 ? first_target(target, self, other) : nullptr;
                    return std::int32_t{found ? found->id : -4};
                }
                int found = -4;
                visit_target_candidates(target, [&](const InstancePtr &instance) {
                    if (!instance->alive || instance->deactivated)
                        return false;
                    if (index == 0) {
                        found = instance->id;
                        return true;
                    }
                    --index;
                    return false;
                });
                return std::int32_t{found};
    }
    Value builtin_h_instance_id_get(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                int position = number(args[0]);
                if (position < 0)
                    return std::int32_t{-4};
                for (const auto &instance : instances)
                    if (instance->alive && !instance->deactivated) {
                        if (position-- == 0)
                            return std::int32_t{instance->id};
                    }
                return std::int32_t{-4};
    }
    Value builtin_h_instance_create(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                Placement p;
                p.x = n(0);
                p.y = n(1);
                p.object = static_cast<int>(n(2));
                p.id = next_id++;
                const auto i = make(p);
                event(i, 14, 0);
                event(i, 0, 0);
                return std::int32_t{i->id};
    }
    Value builtin_h_alarm_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int alarm = number(args[0]);
                if (alarm < 0 || alarm >= 12)
                    throw Error(ErrorKind::vm, "alarm_set index out of range");
                self->var_ref("alarm[" + std::to_string(alarm) + "]") = n(1);
                return std::monostate{};
    }
    Value builtin_h_instance_create_layer(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto find_layer = [&](int id) -> RoomLayer * { return builtin_find_layer(id); };
        auto layer_id_argument = [&](std::size_t i) { return builtin_layer_id_argument(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                Placement p;
                p.x = n(0);
                p.y = n(1);
                p.layer = layer_id_argument(2);
                if (!find_layer(p.layer))
                    throw Error(ErrorKind::vm, "instance_create_layer received an invalid layer");
                p.object = number(args[3]);
                p.id = next_id++;
                const auto i = make(p);
                if (args.size() > 4) {
                    if (const auto initial = value_get_if<StructPtr>(&args[4]); initial && *initial) {
                        for (const auto &[name, value] : (*initial)->variables)
                            i->vars[std::string(name)] = value;
                        i->manual_depth = (*initial)->variables.contains("depth");
                    } else if (!value_holds<std::monostate>(args[4]))
                        throw Error(ErrorKind::vm, "instance_create_layer initial values must be a struct");
                }
                update_spatial_instance(*i);
                event(i, 14, 0);
                event(i, 0, 0);
                return std::int32_t{i->id};
    }
    Value builtin_h_instance_create_depth(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                Placement p;
                p.x = n(0);
                p.y = n(1);
                const auto depth = n(2);
                p.object = static_cast<int>(n(3));
                p.id = next_id++;
                const auto i = make(p);
                i->var_ref("depth") = depth;
                i->manual_depth = true;
                if (args.size() > 4) {
                    if (const auto initial = value_get_if<StructPtr>(&args[4]); initial && *initial)
                        for (const auto &[name, value] : (*initial)->variables)
                            i->vars[std::string(name)] = value;
                    else if (!value_holds<std::monostate>(args[4]))
                        throw Error(ErrorKind::vm, "instance_create_depth initial values must be a struct");
                }
                update_spatial_instance(*i);
                event(i, 14, 0);
                event(i, 0, 0);
                return std::int32_t{i->id};
    }
    Value builtin_h_instance_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                Placement p;
                p.object = self->object;
                p.id = next_id++;
                p.x = value_number(self->var_at("x"));
                p.y = value_number(self->var_at("y"));
                p.layer = number(self->var_at("layer"));
                const auto copy = make(p);
                copy->vars = self->vars;
                copy->symbol_cache.clear();
                copy->copy_builtins_from(*self);
                copy->manual_depth = self->manual_depth;
                copy->v_id = std::int32_t{copy->id};
                copy->v_object_index = std::int32_t{copy->object};
                update_spatial_instance(*copy);
                if (args.empty() || n(0) != 0) {
                    event(copy, 14, 0);
                    event(copy, 0, 0);
                }
                return std::int32_t{copy->id};
    }
    Value builtin_h_instance_change(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int object = static_cast<int>(n(0));
                const bool perform = n(1) != 0;
                if (object < 0 || static_cast<std::size_t>(object) >= objects.size())
                    throw Error(ErrorKind::vm, "instance_change object ID out of range");
                if (perform) {
                    event(self, 1, 0);
                    if (self->alive)
                        event(self, 12, 0);
                    if (!self->alive)
                        return std::monostate{};
                }
                self->object = object;
                self->var_ref("object_index") = std::int32_t{object};
                note_collision_geometry_change();
                object_instance_index_dirty = true;
                if (perform) {
                    const auto &replacement = objects[static_cast<std::size_t>(object)];
                    self->var_ref("sprite_index") = std::int32_t{replacement.sprite};
                    self->var_ref("mask_index") = std::int32_t{replacement.mask};
                    self->var_ref("visible") = std::int32_t{replacement.visible};
                    self->var_ref("depth") = std::int32_t{replacement.depth};
                    self->manual_depth = false;
                    self->var_ref("solid") = std::int32_t{replacement.solid};
                    self->var_ref("image_index") = 0.0;
                    self->var_ref("image_speed") = 1.0;
                    update_spatial_instance(*self);
                    event(self, 14, 0);
                    event(self, 0, 0);
                }
                return std::monostate{};
    }
    Value builtin_h_instance_destroy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool execute_destroy_event =
                    name == "action_kill_object" || args.size() < 2 || n(1) != 0;
                std::vector<InstancePtr> targets_to_destroy;
                if (name == "action_kill_object" || args.empty()) {
                    if (self)
                        targets_to_destroy.push_back(self);
                } else {
                    const int target = static_cast<int>(n(0));
                    if (target == -1) {
                        if (self)
                            targets_to_destroy.push_back(self);
                    } else if (target == -2) {
                        if (other)
                            targets_to_destroy.push_back(other);
                    } else if (target == -3) {
                        for (const auto &instance : instances)
                            if (instance->alive && !instance->deactivated)
                                targets_to_destroy.push_back(instance);
                    } else {
                        visit_target_candidates(target, [&](const InstancePtr &instance) {
                            if (instance->alive && !instance->deactivated)
                                targets_to_destroy.push_back(instance);
                            return false;
                        });
                    }
                }
                for (const auto &instance : targets_to_destroy) {
                    if (!instance->alive || instance->deactivated || instance->destroying)
                        continue;
                    instance->destroying = true;
                    if (execute_destroy_event)
                        event(instance, 1, 0);
                    event(instance, 12, 0);
                    instance->alive = false;
                }
                return std::monostate{};
    }
    Value builtin_h_instance_deactivate_layer(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto layer_id_argument = [&](std::size_t i) { return builtin_layer_id_argument(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int layer_id = layer_id_argument(0);
                const bool deactivate = name == "instance_deactivate_layer";
                for (const auto &instance : instances)
                    if (instance->alive && number(instance->var_at("layer")) == layer_id)
                        instance->deactivated = deactivate;
                return std::monostate{};
    }
    Value builtin_h_instance_deactivate_all(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const bool deactivate = name == "instance_deactivate_all";
                const bool keep_self = deactivate && args.size() > 0 && n(0) != 0;
                for (const auto &i : instances)
                    if (i->alive && (!keep_self || i != self))
                        i->deactivated = deactivate;
                return std::monostate{};
    }
    Value builtin_h_instance_activate_object(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int object = static_cast<int>(n(0));
                visit_target_candidates(object, [&](const InstancePtr &instance) {
                    if (instance->alive)
                        instance->deactivated = false;
                    return false;
                });
                return std::monostate{};
    }
    Value builtin_h_instance_deactivate_object(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int object = static_cast<int>(n(0));
                visit_target_candidates(object, [&](const InstancePtr &instance) {
                    if (instance->alive)
                        instance->deactivated = true;
                    return false;
                });
                return std::monostate{};
    }
    Value builtin_h_room_set_persistent(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                if (id < 0 || static_cast<std::size_t>(id) >= rooms.size())
                    throw Error(ErrorKind::vm, "room ID out of range");
                const bool persistent = n(1) != 0;
                rooms[static_cast<std::size_t>(id)].persistent = persistent;
                if (id == current_room)
                    engine["room_persistent"] = std::int32_t{persistent};
                if (auto saved = saved_rooms.find(id); saved != saved_rooms.end())
                    saved->second.engine["room_persistent"] = std::int32_t{persistent};
                return std::monostate{};
    }
    Value builtin_h_room_get_name(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = number(args[0]);
                if (id < 0 || static_cast<std::size_t>(id) >= rooms.size())
                    throw Error(ErrorKind::vm, "room ID out of range");
                return std::string(rooms[static_cast<std::size_t>(id)].name);
    }
    Value builtin_h_room_goto(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                pending_room = static_cast<int>(n(0));
                return std::monostate{};
    }
    Value builtin_h_room_restart(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                pending_room = current_room;
                return std::monostate{};
    }
    Value builtin_h_room_goto_previous(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto it = std::find(order.begin(), order.end(), current_room);
                if (it == order.end() || it == order.begin())
                    throw Error(ErrorKind::vm, "no previous room");
                pending_room = *(it - 1);
                return std::monostate{};
    }
    Value builtin_h_room_goto_next(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto it = std::find(order.begin(), order.end(), current_room);
                if (it == order.end() || it + 1 == order.end())
                    throw Error(ErrorKind::vm, "no next room");
                pending_room = *(it + 1);
                return std::monostate{};
    }
    Value builtin_h_room_previous(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = args.empty() ? current_room : static_cast<int>(n(0));
                const auto it = std::find(order.begin(), order.end(), id);
                if (it == order.end())
                    return std::int32_t{-1};
                if (name == "room_previous")
                    return std::int32_t{it == order.begin() ? -1 : *(it - 1)};
                return std::int32_t{it + 1 == order.end() ? -1 : *(it + 1)};
    }
    Value builtin_h_game_restart(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                pending_room = order.front();
                return std::monostate{};
    }
    Value builtin_h_game_end(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                engine["game_end"] = std::int32_t{1};
                return std::monostate{};
    }
    Value builtin_h_action_create_object(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                Placement p;
                p.object = static_cast<int>(n(0));
                p.x = n(1);
                p.y = n(2);
                if (auto it = globals.find("__argument_relative");
                    it != globals.end() && value_number(it->second) != 0) {
                    p.x += value_number(self->var_at("x"));
                    p.y += value_number(self->var_at("y"));
                }
                p.id = next_id++;
                auto instance = make(p);
                event(instance, 14, 0);
                event(instance, 0, 0);
                return std::int32_t{instance->id};
    }
    Value builtin_h_tile_layer_hide(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                if (name == "tile_layer_hide")
                    hidden_tile_layers.insert(id);
                else
                    hidden_tile_layers.erase(id);
                return std::monostate{};
    }
    Value builtin_h_tile_layer_shift(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int id = static_cast<int>(n(0));
                auto &offset = tile_layer_offsets[id];
                offset.first += n(1);
                offset.second += n(2);
                ++tile_layer_global_version;
                if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size())
                    ++rooms[static_cast<std::size_t>(current_room)].layer_layout_version;
                return std::monostate{};
    }
    Value builtin_h_keyboard_check(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto key = static_cast<int>(n(0));
                if (key < 0 || key >= 256)
                    return false;
                const auto &state = name == "keyboard_check_pressed"    ? pressed
                                    : name == "keyboard_check_released" ? released
                                                                        : held;
                if (key == 0 || key == 1) {
                    const bool any = std::any_of(state.begin() + 2, state.end(), [](bool v) { return v; });
                    return key == 1 ? any : !any;
                }
                return state[static_cast<std::size_t>(key)];
    }
    Value builtin_h_mouse_check_button(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return false;
    }
    Value builtin_h_keyboard_key_press(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const auto key = static_cast<int>(n(0));
                if (key >= 0 && key < 256) {
                    const auto k = static_cast<std::size_t>(key);
                    held[k] = name == "keyboard_key_press";
                }
                return std::monostate{};
    }
    Value builtin_h_gamepad_is_supported(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return true;
    }
    Value builtin_h_gamepad_get_device_count(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::int32_t{gamepad.connected ? 1 : 0};
    }
    Value builtin_h_gamepad_axis_count(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return gamepad.connected && n(0) == 0 ? std::int32_t{4} : std::int32_t{0};
    }
    Value builtin_h_gamepad_button_count(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return gamepad.connected && n(0) == 0 ? std::int32_t{16} : std::int32_t{0};
    }
    Value builtin_h_gamepad_set_axis_deadzone(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (n(0) == 0)
                    gamepad_axis_deadzone = std::clamp(n(1), 0.0, 1.0);
                return std::monostate{};
    }
    Value builtin_h_gamepad_get_axis_deadzone(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return n(0) == 0 ? gamepad_axis_deadzone : 0.0;
    }
    Value builtin_h_gamepad_get_description(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (!gamepad.connected || n(0) != 0)
                    return std::string();
#if REGML_WIIU
                return std::string("Wii U GamePad");
#elif REGML_DSI
                return std::string("Nintendo DSi");
#else
                return std::string("Xbox 360 Controller (XInput STANDARD GAMEPAD)");
#endif
    }
    Value builtin_h_gamepad_set_button_threshold(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (name == "gamepad_set_button_threshold")
                    return std::monostate{};
                return 0.5;
    }
    Value builtin_h_gamepad_hat_count(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return gamepad.connected && n(0) == 0 ? std::int32_t{1} : std::int32_t{0};
    }
    Value builtin_h_gamepad_hat_value(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (!gamepad.connected || n(0) != 0 || n(1) != 0)
                    return std::int32_t{0};
                std::int32_t mask = 0;
                if (gamepad.buttons[12]) mask |= 1;
                if (gamepad.buttons[15]) mask |= 2;
                if (gamepad.buttons[13]) mask |= 4;
                if (gamepad.buttons[14]) mask |= 8;
                return mask;
    }
    Value builtin_h_gamepad_set_vibration(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::monostate{};
    }
    Value builtin_h_gamepad_get_guid(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::string{"none"};
    }
    Value builtin_h_gamepad_test_mapping(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return gamepad.connected && n(0) == 0;
    }
    Value builtin_h_gamepad_is_connected(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return gamepad.connected && n(0) == 0;
    }
    Value builtin_h_joystick_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return false;
    }
    Value builtin_h_gamepad_button_check(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int button = static_cast<int>(n(1)) - 32769;
                if (!gamepad.connected || n(0) != 0 || button < 0 || button >= 16)
                    return false;
                return name == "gamepad_button_check_pressed"    ? gamepad.pressed[button]
                       : name == "gamepad_button_check_released" ? gamepad_released[button]
                                                                 : gamepad.buttons[button];
    }
    Value builtin_h_gamepad_button_value(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() < 2)
                    return 0.0;
                const int raw_button = number(args[1]);
                const int button = raw_button >= 32769 ? raw_button - 32769 : raw_button;
                return gamepad.connected && number(args[0]) == 0 && button >= 0 && button < 16
                           ? (gamepad.buttons[static_cast<std::size_t>(button)] ? 1.0 : 0.0)
                           : 0.0;
    }
    Value builtin_h_gamepad_axis_value(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int axis = static_cast<int>(n(1)) - 32785;
                if (!gamepad.connected || n(0) != 0 || axis < 0 || axis >= 4)
                    return 0.0;
                const double value = std::clamp(gamepad.axes[axis], -1.0, 1.0);
                const double magnitude = std::abs(value);
                if (magnitude <= gamepad_axis_deadzone || gamepad_axis_deadzone >= 1.0)
                    return 0.0;
                return std::copysign((magnitude - gamepad_axis_deadzone) / (1.0 - gamepad_axis_deadzone),
                                     value);
    }
    Value builtin_h_joystick_check_button(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return false;
    }
    Value builtin_h_joystick_pov(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return 0.0;
    }
    Value builtin_h_vertex_format_begin(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                vertex_format_building = true;
                vertex_format_attributes.clear();
                return std::monostate{};
    }
    Value builtin_h_vertex_format_add_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (vertex_format_building)
                    vertex_format_attributes.push_back(1);
                return std::monostate{};
    }
    Value builtin_h_vertex_format_add_position_3d(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (vertex_format_building)
                    vertex_format_attributes.push_back(2);
                return std::monostate{};
    }
    Value builtin_h_vertex_format_add_normal(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (vertex_format_building)
                    vertex_format_attributes.push_back(3);
                return std::monostate{};
    }
    Value builtin_h_vertex_format_add_colour(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (vertex_format_building)
                    vertex_format_attributes.push_back(4);
                return std::monostate{};
    }
    Value builtin_h_vertex_format_add_textcoord(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (vertex_format_building)
                    vertex_format_attributes.push_back(5);
                return std::monostate{};
    }
    Value builtin_h_vertex_format_end(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                vertex_format_building = false;
                const int format = next_vertex_format++;
                vertex_formats.emplace(format, std::move(vertex_format_attributes));
                vertex_format_attributes.clear();
                return std::int32_t{format};
    }
    Value builtin_h_vertex_create_buffer(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int buffer = next_vertex_buffer++;
                vertex_buffers.try_emplace(buffer);
                return std::int32_t{buffer};
    }
    Value builtin_h_vertex_begin(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int buffer_id = number(args[0]), format_id = number(args[1]);
                const auto buffer = vertex_buffers.find(buffer_id);
                if (buffer == vertex_buffers.end())
                    throw Error(ErrorKind::vm, "vertex_begin received an invalid buffer");
                auto &target = buffer->second;
                target.vertices.clear();
                target.format = format_id;
                target.next_attribute = 0;
                target.current = {};
                target.building = true;
                if (const auto format = vertex_formats.find(format_id); format != vertex_formats.end())
                    target.attributes = format->second;
                else if (format_id == 0)
                    target.attributes = {2, 4, 5};
                else
                    throw Error(ErrorKind::vm, "vertex_begin received an invalid format");
                active_vertex_buffer = buffer_id;
                return std::monostate{};
    }
    Value builtin_h_vertex_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                auto &target = vertex_buffers.at(static_cast<int>(n(0)));
                if (name == "vertex_position") {
                    target.current.x = n(1);
                    target.current.y = n(2);
                    return std::monostate{};
                } else if (name == "vertex_position_3d") {
                    target.current.x = n(1);
                    target.current.y = n(2);
                    target.current.z = n(3);
                    return std::monostate{};
                } else if (name == "vertex_normal") {
                    target.current.nx = n(1);
                    target.current.ny = n(2);
                    target.current.nz = n(3);
                    return std::monostate{};
                } else if (name == "vertex_colour" || name == "vertex_color") {
                    target.current.color = static_cast<unsigned>(n(1)) & 0xffffffu;
                    target.current.alpha = n(2);
                    return std::monostate{};
                } else {
                    target.current.u = n(1);
                    target.current.v = n(2);
                    return std::monostate{};
                }
    }
    Value builtin_h_vertex_end(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int buffer_id = args.empty() ? active_vertex_buffer : number(args[0]);
                const auto buffer = vertex_buffers.find(buffer_id);
                if (buffer != vertex_buffers.end())
                    buffer->second.building = false;
                if (active_vertex_buffer == buffer_id)
                    active_vertex_buffer = -1;
                return std::monostate{};
    }
    Value builtin_h_vertex_delete_buffer(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int buffer_id = number(args[0]);
                vertex_buffers.erase(buffer_id);
                if (active_vertex_buffer == buffer_id)
                    active_vertex_buffer = -1;
                return std::monostate{};
    }
    Value builtin_h_vertex_submit(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int buffer_id = number(args[0]), primitive = number(args[1]);
                const auto buffer = vertex_buffers.find(buffer_id);
                if (buffer == vertex_buffers.end())
                    throw Error(ErrorKind::vm, "vertex_submit received an invalid buffer");
                const auto &vertices = buffer->second.vertices;
                const std::size_t begin = name == "vertex_submit_ext" && args.size() > 3
                                              ? std::min<std::size_t>(number(args[3]), vertices.size())
                                              : 0;
                const std::size_t count =
                    name == "vertex_submit_ext" && args.size() > 4
                        ? std::min<std::size_t>(number(args[4]), vertices.size() - begin)
                        : vertices.size() - begin;
                std::optional<std::pair<int, int>> texture;
                if (args.size() > 2) {
                    if (const auto found = sprite_textures.find(number(args[2]));
                        found != sprite_textures.end())
                        texture = found->second;
                }
                submit_primitive_vertices(current_canvas(), vertices, begin, count, primitive, texture);
                return std::monostate{};
    }
    Value builtin_h_switch_accounts_is_user_open(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return false;
    }
    Value builtin_h_switch_controller_support_get_selected_id(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::int32_t{-1};
    }
    Value builtin_h_switch_language_get_desired_language(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::string("en");
    }
    Value builtin_h_switch_save_data_mount(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return true;
    }
    Value builtin_h_switch_accounts_open_user(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::monostate{};
    }
    Value builtin_h_psn_get_trophy_unlock_state(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::int32_t{0};
    }
    Value builtin_h_sqr(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return n(0) * n(0);
    }
    Value builtin_h_power(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::pow(n(0), n(1));
    }
    Value builtin_h_log10(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::log10(n(0));
    }
    Value builtin_h_logn(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::log(n(1)) / std::log(n(0));
    }
    Value builtin_h_abs(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::fabs(n(0));
    }
    Value builtin_h_sign(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double value = n(0);
                return std::int32_t{value > 0 ? 1 : value < 0 ? -1 : 0};
    }
    Value builtin_h_sin(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::sin(n(0));
    }
    Value builtin_h_dsin(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::sin(n(0) * 3.141592653589793 / 180.0);
    }
    Value builtin_h_cos(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::cos(n(0));
    }
    Value builtin_h_dcos(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::cos(n(0) * 3.141592653589793 / 180.0);
    }
    Value builtin_h_sqrt(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::sqrt(n(0));
    }
    Value builtin_h_min(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                double v = n(0);
                for (std::size_t i = 1; i < args.size(); ++i)
                    v = name == "min" ? std::min(v, n(i)) : std::max(v, n(i));
                return v;
    }
    Value builtin_h_mean(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, std::string(name) + " requires at least one value");
                std::vector<double> values;
                values.reserve(args.size());
                for (std::size_t i = 0; i < args.size(); ++i)
                    values.push_back(n(i));
                if (name == "mean") {
                    double sum = 0;
                    for (const double value : values)
                        sum += value;
                    return sum / static_cast<double>(values.size());
                }
                const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
                std::nth_element(values.begin(), middle, values.end());
                return *middle;
    }
    Value builtin_h_frac(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return n(0) - std::floor(n(0));
    }
    Value builtin_h_arcsin(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::asin(n(0)) * 180.0 / 3.141592653589793;
    }
    Value builtin_h_arccos(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::acos(n(0)) * 180.0 / 3.141592653589793;
    }
    Value builtin_h_radtodeg(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return n(0) * 180.0 / 3.141592653589793;
    }
    Value builtin_h_clamp(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::clamp(n(0), n(1), n(2));
    }
    Value builtin_h_lerp(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return n(0) + (n(1) - n(0)) * n(2);
    }
    Value builtin_h_angle_difference(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                double difference = std::fmod(n(0) - n(1), 360.0);
                if (difference < -180)
                    difference += 360;
                else if (difference > 180)
                    difference -= 360;
                return difference;
    }
    Value builtin_h_random_range(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double low = std::min(n(0), n(1)), high = std::max(n(0), n(1));
                if (low == high)
                    return low;
                return std::uniform_real_distribution<double>(low, high)(random);
    }
    Value builtin_h_irandom_range(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const int first = static_cast<int>(std::floor(n(0)));
                const int second = static_cast<int>(std::floor(n(1)));
                return std::int32_t{std::uniform_int_distribution<int>(std::min(first, second),
                                                                       std::max(first, second))(random)};
    }
    Value builtin_h_random(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::generate_canonical<double, 53>(random) * n(0);
    }
    Value builtin_h_irandom(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::floor(std::generate_canonical<double, 53>(random) * (n(0) + 1));
    }
    Value builtin_h_choose(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.empty())
                    throw Error(ErrorKind::vm, "choose requires at least one argument");
                return args[std::uniform_int_distribution<std::size_t>(0, args.size() - 1)(random)];
    }
    REGML_TWL Value builtin_h_window_set_caption(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                engine["window_caption"] = text(0);
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_window_set_size(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                engine["window_width"] = std::max(1.0, n(0));
                engine["window_height"] = std::max(1.0, n(1));
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_window_set_cursor(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::monostate{};
    }
    Value builtin_h_game_get_speed(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double fps =
                    value_number(engine.contains("room_speed") ? engine.at("room_speed") : Value{60.0});
                return args.empty() || n(0) == 0 ? Value{fps} : Value{fps > 0 ? 1000000.0 / fps : 0.0};
    }
    REGML_TWL Value builtin_h_display_set_gui_size(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                const double width = n(0), height = n(1);
                if (width == -1 && height == -1) {
                    engine["gui_width"] = static_cast<double>(render_width);
                    engine["gui_height"] = static_cast<double>(render_height);
                } else {
                    engine["gui_width"] = width;
                    engine["gui_height"] = height;
                }
                if (gui_draw_active)
                    update_gui_transform();
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_display_get_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return static_cast<double>(render_width);
    }
    REGML_TWL Value builtin_h_display_get_height(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return static_cast<double>(render_height);
    }
    REGML_TWL Value builtin_h_display_get_gui_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return engine.contains("gui_width") ? engine.at("gui_width")
                                                    : Value{static_cast<double>(render_width)};
    }
    REGML_TWL Value builtin_h_display_get_gui_height(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return engine.contains("gui_height") ? engine.at("gui_height")
                                                     : Value{static_cast<double>(render_height)};
    }
    REGML_TWL Value builtin_h_window_get_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return engine.contains("window_width") ? engine.at("window_width")
                                                       : Value{static_cast<double>(render_width)};
    }
    REGML_TWL Value builtin_h_window_get_height(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return engine.contains("window_height") ? engine.at("window_height")
                                                        : Value{static_cast<double>(render_height)};
    }
    REGML_TWL Value builtin_h_window_get_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return engine.contains("window_x") ? engine.at("window_x") : Value{0.0};
    }
    REGML_TWL Value builtin_h_window_get_y(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return engine.contains("window_y") ? engine.at("window_y") : Value{0.0};
    }
    REGML_TWL Value builtin_h_window_get_fullscreen(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return engine.contains("window_fullscreen") &&
                       value_number(engine.at("window_fullscreen")) != 0;
    }
    REGML_TWL Value builtin_h_window_enable_borderless_fullscreen(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                engine["window_borderless_fullscreen"] = n(0) != 0;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_window_get_borderless_fullscreen(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return engine.contains("window_borderless_fullscreen") &&
                       value_number(engine.at("window_borderless_fullscreen")) != 0;
    }
    REGML_TWL Value builtin_h_window_set_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                engine["window_x"] = n(0);
                engine["window_y"] = n(1);
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_window_center(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                engine["window_x"] = 0.0;
                engine["window_y"] = 0.0;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_window_set_fullscreen(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                engine["window_fullscreen"] = n(0) != 0;
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_os_is_paused(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return false;
    }
    Value builtin_h_get_timer(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(
                                               std::chrono::steady_clock::now() - start_time)
                                               .count());
    }
    Value builtin_h_get_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return args.size() > 1 ? Value{text(1)} : Value{std::string{}};
    }
    Value builtin_h_get_integer(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return args.size() > 1 ? Value{n(1)} : Value{0.0};
    }
    Value builtin_h_show_question(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return false;
    }
    Value builtin_h_get_string_async(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::int32_t{next_async_request++};
    }
    Value builtin_h_extension_stubfunc_real(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return 0.0;
    }
    REGML_TWL Value builtin_h_shader_replace_simple_init_raw(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return shoujo_shader >= 0 && !this->canvas.gpu_target();
    }
    REGML_TWL Value builtin_h_shader_replace_simple_raw(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return args.empty() ? Value{std::int32_t{-1}} : args[0];
    }
    REGML_TWL Value builtin_h_shader_replace_simple_sync(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                active_shader = args.empty() ? -1 : number(args[0]);
                configure_shader(current_canvas());
                return std::monostate{};
    }
    Value builtin_h_shaders_are_supported(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

#if REGML_WII || REGML_DSI
                return !this->canvas.gpu_target() && shoujo_shader >= 0;
#else
                return true;
#endif
    }
    REGML_TWL Value builtin_h_shader_is_compiled(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return shader_is_supported(static_cast<int>(n(0)));
    }
    REGML_TWL Value builtin_h_shader_get_uniform(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::int32_t{shader_uniform_handle(static_cast<int>(n(0)), text(1),
                                                          name == "shader_get_sampler_index")};
    }
    REGML_TWL Value builtin_h_shader_current(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::int32_t{active_shader};
    }
    REGML_TWL Value builtin_h_shader_set(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                active_shader = static_cast<int>(n(0));
                shoujo_texture_failed.fill(false);
                configure_shader(current_canvas());
                return std::monostate{};
    }
    REGML_TWL Value builtin_h_shader_reset(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto current_canvas = [&]() -> Canvas & { return builtin_current_canvas(); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                active_shader = -1;
                configure_shader(current_canvas());
                return std::monostate{};
    }
    Value builtin_h_texture_set_stage(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                if (args.size() >= 2) {
                    const int sampler = static_cast<int>(n(0)), texture = static_cast<int>(n(1));
                    const auto uniform = shader_uniforms.find(sampler);
                    if (uniform != shader_uniforms.end() && uniform->second.sampler && texture >= 0 &&
                        (sprite_textures.contains(texture) || (texture_surfaces.contains(texture) &&
                                                               surface_exists(texture_surfaces.at(texture))))) {
                        shader_texture_stages[sampler] = texture;
#if REGML_WII || REGML_DSI
                        // Wii GX uses fixed-function TEV and does not bind GLSL sampler stages.
#elif REGML_GLMODERN
                        if (this->canvas.gpu_target() && active_shader >= 0 &&
                            uniform->second.shader == active_shader) {
                            if (const auto spr_it = sprite_textures.find(texture);
                                spr_it != sprite_textures.end()) {
                                const auto &[spr_id, frame_idx] = spr_it->second;
                                const std::uint64_t key =
                                    assets.ensure_sprite_gpu_texture(spr_id, frame_idx);
                                if (key != 0) {
                                    glmodern::gl_gpu_shader_bind_texture_stage(
                                        active_shader, uniform->second.name, key, {}, 0, 0, 0);
                                }
                            } else if (const auto surf_it = texture_surfaces.find(texture);
                                       surf_it != texture_surfaces.end()) {
                                const int surf_id = surf_it->second;
                                const Canvas *surf = surf_id == 0
                                                         ? &this->canvas
                                                         : (surfaces.contains(surf_id)
                                                                ? &surfaces.at(surf_id)
                                                                : nullptr);
                                if (surf) {
                                    glmodern::gl_gpu_shader_bind_texture_stage(
                                        active_shader, uniform->second.name, 0, {}, 0, 0,
                                        surf->gpu_surface_id());
                                }
                            }
                        }
#elif REGML_GX2
                        if (this->canvas.gpu_target() && active_shader >= 0 &&
                            uniform->second.shader == active_shader) {
                            if (const auto spr_it = sprite_textures.find(texture);
                                spr_it != sprite_textures.end()) {
                                const auto &[spr_id, frame_idx] = spr_it->second;
                                const std::uint64_t key =
                                    assets.ensure_sprite_gpu_texture(spr_id, frame_idx);
                                if (key != 0) {
                                    gx2::gx2_gpu_shader_bind_texture_stage(
                                        active_shader, uniform->second.name, key, {}, 0, 0, 0);
                                }
                            } else if (const auto surf_it = texture_surfaces.find(texture);
                                       surf_it != texture_surfaces.end()) {
                                const int surf_id = surf_it->second;
                                const Canvas *surf = surf_id == 0
                                                         ? &this->canvas
                                                         : (surfaces.contains(surf_id)
                                                                ? &surfaces.at(surf_id)
                                                                : nullptr);
                                if (surf) {
                                    gx2::gx2_gpu_shader_bind_texture_stage(
                                        active_shader, uniform->second.name, 0, {}, 0, 0,
                                        surf->gpu_surface_id());
                                }
                            }
                        }
#endif
                    } else {
                        shader_texture_stages.erase(sampler);
                    }
                }
                return std::monostate{};
    }
    Value builtin_h_texture_set_interpolation(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                return std::monostate{};
    }
    Value builtin_h_application_surface_draw_enable(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto n = [&](std::size_t i) { return builtin_n(name, args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                application_surface_draw_enabled = args.empty() || n(0) != 0;
#if !REGML_DSI
                if (!application_surface_draw_enabled && app_surface_id == 0) {
                    app_surface_id = next_surface++;
                    auto [it, inserted] = surfaces.emplace(app_surface_id,
                                                           Canvas(canvas.logical_width(), canvas.logical_height()));
                    invalidate_surface_cache();
                    (void)inserted;
                    it->second.clear_transparent();
                    configure_blend(it->second);
                    it->second.color_write_enable(color_write_enable[0], color_write_enable[1],
                                                  color_write_enable[2], color_write_enable[3]);
                    it->second.blend_enable(blend_enabled);
                    it->second.alpha_test_enable(alpha_test_enabled);
                    it->second.alpha_test_ref(alpha_test_reference);
#if REGML_GX2
                    if (canvas.gpu_target() && canvas.logical_width() * 9 < canvas.logical_height() * 16) {
                        engine["window_width"] = 1280.0;
                        engine["window_height"] = 720.0;
                        canvas = Canvas(1280, 720, true);
                        canvas.gpu_target(true);
                        configure_blend(canvas);
                        canvas.color_write_enable(color_write_enable[0], color_write_enable[1],
                                                  color_write_enable[2], color_write_enable[3]);
                        canvas.blend_enable(blend_enabled);
                        canvas.alpha_test_enable(alpha_test_enabled);
                        canvas.alpha_test_ref(alpha_test_reference);
                        gx2::gx2_gpu_set_viewport(1280, 720);
                    }
#endif
                }
#endif
                return std::monostate{};
    }
    Value builtin_h_show_debug_message(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        auto text = [&](std::size_t i) { return builtin_text(args, i); };
        (void)name; (void)args; (void)self; (void)other; (void)struct_self;

                std::cout << "Guest: " << text(0) << '\n';
                return std::monostate{};
    }

REGML_TWL static bool builtin_values_equal(const Value &a, const Value &b) {
        if (value_is_string(a) || value_is_string(b))
            return value_is_string(a) && value_is_string(b) && value_text(a) == value_text(b);
        return value_number(a) == value_number(b);
    }

    REGML_TWL Value builtin_h_path_get_closed(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        return id >= 0 && static_cast<std::size_t>(id) < paths.size() && paths[static_cast<std::size_t>(id)].closed;
    }
    REGML_TWL Value builtin_h_path_get_kind(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        return (id >= 0 && static_cast<std::size_t>(id) < paths.size() && paths[static_cast<std::size_t>(id)].smooth) ? std::int32_t{1} : std::int32_t{0};
    }
    REGML_TWL Value builtin_h_path_get_name(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        return id >= 0 ? std::string("path_") + std::to_string(id) : std::string{};
    }
    REGML_TWL Value builtin_h_path_get_point_speed(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        const int idx = static_cast<int>(builtin_n(name, args, 1));
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size() && idx >= 0 && static_cast<std::size_t>(idx) < paths[static_cast<std::size_t>(id)].control_points.size())
            return paths[static_cast<std::size_t>(id)].control_points[static_cast<std::size_t>(idx)].speed;
        return 0.0;
    }
    REGML_TWL Value builtin_h_path_get_precision(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        return (id >= 0 && static_cast<std::size_t>(id) < paths.size()) ? static_cast<std::int32_t>(paths[static_cast<std::size_t>(id)].precision) : std::int32_t{0};
    }
    REGML_TWL Value builtin_h_path_insert_point(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size()) {
            auto &p = paths[static_cast<std::size_t>(id)];
            const int idx = std::clamp(static_cast<int>(builtin_n(name, args, 1)), 0, static_cast<int>(p.control_points.size()));
            p.control_points.insert(p.control_points.begin() + idx, PathPoint{builtin_n(name, args, 2), builtin_n(name, args, 3), builtin_n(name, args, 4), 0.0});
            rebuild_path(p);
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_mirror(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size() && !paths[static_cast<std::size_t>(id)].control_points.empty()) {
            auto &p = paths[static_cast<std::size_t>(id)];
            double min_x = p.control_points[0].x, max_x = min_x;
            for (const auto &pt : p.control_points) { min_x = std::min(min_x, pt.x); max_x = std::max(max_x, pt.x); }
            const double mid_x = (min_x + max_x) * 0.5;
            for (auto &pt : p.control_points) pt.x = mid_x - (pt.x - mid_x);
            rebuild_path(p);
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_rescale(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        const double sx = builtin_n(name, args, 1), sy = builtin_n(name, args, 2);
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size() && !paths[static_cast<std::size_t>(id)].control_points.empty()) {
            auto &p = paths[static_cast<std::size_t>(id)];
            double min_x = p.control_points[0].x, max_x = min_x, min_y = p.control_points[0].y, max_y = min_y;
            for (const auto &pt : p.control_points) {
                min_x = std::min(min_x, pt.x); max_x = std::max(max_x, pt.x);
                min_y = std::min(min_y, pt.y); max_y = std::max(max_y, pt.y);
            }
            const double cx = (min_x + max_x) * 0.5, cy = (min_y + max_y) * 0.5;
            for (auto &pt : p.control_points) {
                pt.x = cx + (pt.x - cx) * sx;
                pt.y = cy + (pt.y - cy) * sy;
            }
            rebuild_path(p);
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_reverse(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size()) {
            auto &p = paths[static_cast<std::size_t>(id)];
            std::reverse(p.control_points.begin(), p.control_points.end());
            rebuild_path(p);
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_rotate(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        const double angle = builtin_n(name, args, 1) * 3.141592653589793 / 180.0;
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size() && !paths[static_cast<std::size_t>(id)].control_points.empty()) {
            auto &p = paths[static_cast<std::size_t>(id)];
            double min_x = p.control_points[0].x, max_x = min_x, min_y = p.control_points[0].y, max_y = min_y;
            for (const auto &pt : p.control_points) {
                min_x = std::min(min_x, pt.x); max_x = std::max(max_x, pt.x);
                min_y = std::min(min_y, pt.y); max_y = std::max(max_y, pt.y);
            }
            const double cx = (min_x + max_x) * 0.5, cy = (min_y + max_y) * 0.5;
            const double c = std::cos(angle), s = std::sin(angle);
            for (auto &pt : p.control_points) {
                const double dx = pt.x - cx, dy = pt.y - cy;
                pt.x = cx + dx * c + dy * s;
                pt.y = cy - dx * s + dy * c;
            }
            rebuild_path(p);
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_shift(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        const double dx = builtin_n(name, args, 1), dy = builtin_n(name, args, 2);
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size()) {
            auto &p = paths[static_cast<std::size_t>(id)];
            for (auto &pt : p.control_points) { pt.x += dx; pt.y += dy; }
            rebuild_path(p);
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_assign(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int dst = static_cast<int>(builtin_n(name, args, 0));
        const int src = static_cast<int>(builtin_n(name, args, 1));
        if (dst >= 0 && src >= 0 && static_cast<std::size_t>(dst) < paths.size() && static_cast<std::size_t>(src) < paths.size())
            paths[static_cast<std::size_t>(dst)] = paths[static_cast<std::size_t>(src)];
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_append(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int dst = static_cast<int>(builtin_n(name, args, 0));
        const int src = static_cast<int>(builtin_n(name, args, 1));
        if (dst >= 0 && src >= 0 && static_cast<std::size_t>(dst) < paths.size() && static_cast<std::size_t>(src) < paths.size()) {
            auto &d = paths[static_cast<std::size_t>(dst)];
            const auto &s = paths[static_cast<std::size_t>(src)];
            d.control_points.insert(d.control_points.end(), s.control_points.begin(), s.control_points.end());
            rebuild_path(d);
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_duplicate(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int src = static_cast<int>(builtin_n(name, args, 0));
        if (src < 0 || static_cast<std::size_t>(src) >= paths.size()) return std::int32_t{-1};
        const int id = static_cast<int>(paths.size());
        paths.push_back(paths[static_cast<std::size_t>(src)]);
        return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_path_change_point(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        const int idx = static_cast<int>(builtin_n(name, args, 1));
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size() && idx >= 0 && static_cast<std::size_t>(idx) < paths[static_cast<std::size_t>(id)].control_points.size()) {
            auto &pt = paths[static_cast<std::size_t>(id)].control_points[static_cast<std::size_t>(idx)];
            pt.x = builtin_n(name, args, 2);
            pt.y = builtin_n(name, args, 3);
            pt.speed = builtin_n(name, args, 4);
            rebuild_path(paths[static_cast<std::size_t>(id)]);
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_delete_point(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        const int idx = static_cast<int>(builtin_n(name, args, 1));
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size()) {
            auto &cp = paths[static_cast<std::size_t>(id)].control_points;
            if (idx >= 0 && static_cast<std::size_t>(idx) < cp.size()) {
                cp.erase(cp.begin() + idx);
                rebuild_path(paths[static_cast<std::size_t>(id)]);
            }
        }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_path_flip(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int id = static_cast<int>(builtin_n(name, args, 0));
        if (id >= 0 && static_cast<std::size_t>(id) < paths.size() && !paths[static_cast<std::size_t>(id)].control_points.empty()) {
            auto &p = paths[static_cast<std::size_t>(id)];
            double min_y = p.control_points[0].y, max_y = min_y;
            for (const auto &pt : p.control_points) { min_y = std::min(min_y, pt.y); max_y = std::max(max_y, pt.y); }
            const double mid_y = (min_y + max_y) * 0.5;
            for (auto &pt : p.control_points) pt.y = mid_y - (pt.y - mid_y);
            rebuild_path(p);
        }
        return std::monostate{};
    }

    REGML_TWL Value builtin_h_ds_grid_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        return it == ds_grids.end() ? std::int32_t{0} : std::int32_t{it->second.width};
    }
    REGML_TWL Value builtin_h_ds_grid_height(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        return it == ds_grids.end() ? std::int32_t{0} : std::int32_t{it->second.height};
    }
    REGML_TWL Value builtin_h_ds_grid_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto dst_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        const auto src_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 1)));
        if (dst_it != ds_grids.end() && src_it != ds_grids.end()) dst_it->second = src_it->second;
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_set_pre(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 4) return std::monostate{};
        const int gx = static_cast<int>(builtin_n(name, args, 1)), gy = static_cast<int>(builtin_n(name, args, 2));
        if (gx < 0 || gy < 0 || gx >= it->second.width || gy >= it->second.height) return std::monostate{};
        it->second.cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(gx)] = args[3];
        return args[3];
    }
    REGML_TWL Value builtin_h_ds_grid_set_post(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 4) return std::monostate{};
        const int gx = static_cast<int>(builtin_n(name, args, 1)), gy = static_cast<int>(builtin_n(name, args, 2));
        if (gx < 0 || gy < 0 || gx >= it->second.width || gy >= it->second.height) return std::monostate{};
        auto &cell = it->second.cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(gx)];
        Value prev = cell; cell = args[3]; return prev;
    }
    REGML_TWL Value builtin_h_ds_grid_set_region(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 6) return std::monostate{};
        auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)] = args[5];
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_add_region(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 6) return std::monostate{};
        auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        const bool is_str = value_is_string(args[5]);
        const double dv = is_str ? 0.0 : value_number(args[5]);
        const std::string sv = is_str ? builtin_text(args, 5) : std::string{};
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x) {
                auto &c = g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)];
                if (is_str && value_is_string(c)) c = value_text(c) + sv;
                else c = value_number(c) + dv;
            }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_multiply_region(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 6) return std::monostate{};
        auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        const double factor = value_number(args[5]);
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x) {
                auto &c = g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)];
                c = value_number(c) * factor;
            }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_set_disk(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return std::monostate{};
        auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad;
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2)
                    g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)] = args[4];
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_add_disk(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return std::monostate{};
        auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad, dv = value_number(args[4]);
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2) {
                    auto &c = g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)];
                    c = value_number(c) + dv;
                }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_multiply_disk(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return std::monostate{};
        auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad, factor = value_number(args[4]);
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2) {
                    auto &c = g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)];
                    c = value_number(c) * factor;
                }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_set_grid_region(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        if (args.size() < 8) return std::monostate{};
        auto dst_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        const auto src_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 1)));
        if (dst_it == ds_grids.end() || src_it == ds_grids.end()) return std::monostate{};
        auto &dst = dst_it->second; const auto &src = src_it->second;
        int sx1 = static_cast<int>(builtin_n(name, args, 2)), sy1 = static_cast<int>(builtin_n(name, args, 3));
        int sx2 = static_cast<int>(builtin_n(name, args, 4)), sy2 = static_cast<int>(builtin_n(name, args, 5));
        const int dx0 = static_cast<int>(builtin_n(name, args, 6)), dy0 = static_cast<int>(builtin_n(name, args, 7));
        if (sx1 > sx2) std::swap(sx1, sx2);
        if (sy1 > sy2) std::swap(sy1, sy2);
        const int rw = sx2 - sx1 + 1, rh = sy2 - sy1 + 1;
        std::vector<Value> tmp(static_cast<std::size_t>(std::max(0, rw * rh)));
        for (int j = 0; j < rh; ++j)
            for (int i = 0; i < rw; ++i) {
                const int sx = sx1 + i, sy = sy1 + j;
                if (sx >= 0 && sy >= 0 && sx < src.width && sy < src.height)
                    tmp[static_cast<std::size_t>(j * rw + i)] = src.cells[static_cast<std::size_t>(sy) * static_cast<std::size_t>(src.width) + static_cast<std::size_t>(sx)];
            }
        for (int j = 0; j < rh; ++j)
            for (int i = 0; i < rw; ++i) {
                const int sx = sx1 + i, sy = sy1 + j, dx = dx0 + i, dy = dy0 + j;
                if (sx >= 0 && sy >= 0 && sx < src.width && sy < src.height && dx >= 0 && dy >= 0 && dx < dst.width && dy < dst.height)
                    dst.cells[static_cast<std::size_t>(dy) * static_cast<std::size_t>(dst.width) + static_cast<std::size_t>(dx)] = tmp[static_cast<std::size_t>(j * rw + i)];
            }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_add_grid_region(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        if (args.size() < 8) return std::monostate{};
        auto dst_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        const auto src_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 1)));
        if (dst_it == ds_grids.end() || src_it == ds_grids.end()) return std::monostate{};
        auto &dst = dst_it->second; const auto &src = src_it->second;
        int sx1 = static_cast<int>(builtin_n(name, args, 2)), sy1 = static_cast<int>(builtin_n(name, args, 3));
        int sx2 = static_cast<int>(builtin_n(name, args, 4)), sy2 = static_cast<int>(builtin_n(name, args, 5));
        const int dx0 = static_cast<int>(builtin_n(name, args, 6)), dy0 = static_cast<int>(builtin_n(name, args, 7));
        if (sx1 > sx2) std::swap(sx1, sx2);
        if (sy1 > sy2) std::swap(sy1, sy2);
        for (int sy = sy1; sy <= sy2; ++sy)
            for (int sx = sx1; sx <= sx2; ++sx) {
                const int dx = dx0 + (sx - sx1), dy = dy0 + (sy - sy1);
                if (sx >= 0 && sy >= 0 && sx < src.width && sy < src.height && dx >= 0 && dy >= 0 && dx < dst.width && dy < dst.height) {
                    auto &c = dst.cells[static_cast<std::size_t>(dy) * static_cast<std::size_t>(dst.width) + static_cast<std::size_t>(dx)];
                    c = value_number(c) + value_number(src.cells[static_cast<std::size_t>(sy) * static_cast<std::size_t>(src.width) + static_cast<std::size_t>(sx)]);
                }
            }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_multiply_grid_region(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        if (args.size() < 8) return std::monostate{};
        auto dst_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        const auto src_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 1)));
        if (dst_it == ds_grids.end() || src_it == ds_grids.end()) return std::monostate{};
        auto &dst = dst_it->second; const auto &src = src_it->second;
        int sx1 = static_cast<int>(builtin_n(name, args, 2)), sy1 = static_cast<int>(builtin_n(name, args, 3));
        int sx2 = static_cast<int>(builtin_n(name, args, 4)), sy2 = static_cast<int>(builtin_n(name, args, 5));
        const int dx0 = static_cast<int>(builtin_n(name, args, 6)), dy0 = static_cast<int>(builtin_n(name, args, 7));
        if (sx1 > sx2) std::swap(sx1, sx2);
        if (sy1 > sy2) std::swap(sy1, sy2);
        for (int sy = sy1; sy <= sy2; ++sy)
            for (int sx = sx1; sx <= sx2; ++sx) {
                const int dx = dx0 + (sx - sx1), dy = dy0 + (sy - sy1);
                if (sx >= 0 && sy >= 0 && sx < src.width && sy < src.height && dx >= 0 && dy >= 0 && dx < dst.width && dy < dst.height) {
                    auto &c = dst.cells[static_cast<std::size_t>(dy) * static_cast<std::size_t>(dst.width) + static_cast<std::size_t>(dx)];
                    c = value_number(c) * value_number(src.cells[static_cast<std::size_t>(sy) * static_cast<std::size_t>(src.width) + static_cast<std::size_t>(sx)]);
                }
            }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_grid_get_sum(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return 0.0;
        const auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        double sum = 0.0;
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                sum += value_number(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)]);
        return sum;
    }
    REGML_TWL Value builtin_h_ds_grid_get_mean(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return 0.0;
        const auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        double sum = 0.0; int count = 0;
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x) {
                sum += value_number(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)]);
                ++count;
            }
        return count > 0 ? sum / static_cast<double>(count) : 0.0;
    }
    REGML_TWL Value builtin_h_ds_grid_get_min(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return 0.0;
        const auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        bool first = true; double best = 0.0;
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x) {
                const double v = value_number(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)]);
                if (first || v < best) { best = v; first = false; }
            }
        return best;
    }
    REGML_TWL Value builtin_h_ds_grid_get_max(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return 0.0;
        const auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        bool first = true; double best = 0.0;
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x) {
                const double v = value_number(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)]);
                if (first || v > best) { best = v; first = false; }
            }
        return best;
    }
    REGML_TWL Value builtin_h_ds_grid_get_disk_sum(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 4) return 0.0;
        const auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad;
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        double sum = 0.0;
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2)
                    sum += value_number(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)]);
        return sum;
    }
    REGML_TWL Value builtin_h_ds_grid_get_disk_mean(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 4) return 0.0;
        const auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad;
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        double sum = 0.0; int count = 0;
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2) {
                    sum += value_number(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)]);
                    ++count;
                }
        return count > 0 ? sum / static_cast<double>(count) : 0.0;
    }
    REGML_TWL Value builtin_h_ds_grid_get_disk_min(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 4) return 0.0;
        const auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad;
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        bool first = true; double best = 0.0;
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2) {
                    const double v = value_number(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)]);
                    if (first || v < best) { best = v; first = false; }
                }
        return best;
    }
    REGML_TWL Value builtin_h_ds_grid_get_disk_max(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 4) return 0.0;
        const auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad;
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        bool first = true; double best = 0.0;
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2) {
                    const double v = value_number(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)]);
                    if (first || v > best) { best = v; first = false; }
                }
        return best;
    }
    REGML_TWL Value builtin_h_ds_grid_value_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 6) return false;
        const auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if (builtin_values_equal(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)], args[5]))
                    return true;
        return false;
    }
    REGML_TWL Value builtin_h_ds_grid_value_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 6) return std::int32_t{-1};
        const auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if (builtin_values_equal(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)], args[5]))
                    return std::int32_t{x};
        return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_ds_grid_value_y(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 6) return std::int32_t{-1};
        const auto &g = it->second;
        int x1 = static_cast<int>(builtin_n(name, args, 1)), y1 = static_cast<int>(builtin_n(name, args, 2));
        int x2 = static_cast<int>(builtin_n(name, args, 3)), y2 = static_cast<int>(builtin_n(name, args, 4));
        if (x1 > x2) std::swap(x1, x2);
        if (y1 > y2) std::swap(y1, y2);
        x1 = std::max(0, x1); y1 = std::max(0, y1); x2 = std::min(g.width - 1, x2); y2 = std::min(g.height - 1, y2);
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if (builtin_values_equal(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)], args[5]))
                    return std::int32_t{y};
        return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_ds_grid_value_disk_exists(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return false;
        const auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad;
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2 &&
                    builtin_values_equal(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)], args[4]))
                    return true;
        return false;
    }
    REGML_TWL Value builtin_h_ds_grid_value_disk_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return std::int32_t{-1};
        const auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad;
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2 &&
                    builtin_values_equal(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)], args[4]))
                    return std::int32_t{x};
        return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_ds_grid_value_disk_y(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end() || args.size() < 5) return std::int32_t{-1};
        const auto &g = it->second;
        const double cx = builtin_n(name, args, 1), cy = builtin_n(name, args, 2), rad = builtin_n(name, args, 3), r2 = rad * rad;
        const int x1 = std::max(0, static_cast<int>(std::floor(cx - rad))), y1 = std::max(0, static_cast<int>(std::floor(cy - rad)));
        const int x2 = std::min(g.width - 1, static_cast<int>(std::ceil(cx + rad))), y2 = std::min(g.height - 1, static_cast<int>(std::ceil(cy + rad)));
        for (int y = y1; y <= y2; ++y)
            for (int x = x1; x <= x2; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2 &&
                    builtin_values_equal(g.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) + static_cast<std::size_t>(x)], args[4]))
                    return std::int32_t{y};
        return std::int32_t{-1};
    }
    REGML_TWL Value builtin_h_ds_grid_shuffle(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto it = ds_grids.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == ds_grids.end()) return std::monostate{};
        auto &cells = it->second.cells;
        for (std::size_t i = cells.size(); i > 1; --i) {
            const std::size_t j = static_cast<std::size_t>(random() % i);
            std::swap(cells[i - 1], cells[j]);
        }
        return std::monostate{};
    }

    REGML_TWL Value builtin_h_ds_map_empty(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = maps.find(static_cast<int>(builtin_n(name, args, 0)));
        return it == maps.end() || it->second.size() == 0;
    }
    REGML_TWL Value builtin_h_ds_map_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        auto dst = maps.find(static_cast<int>(builtin_n(name, args, 0)));
        const auto src = maps.find(static_cast<int>(builtin_n(name, args, 1)));
        if (dst != maps.end() && src != maps.end()) dst->second = src->second;
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_map_find_last(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto &map = maps.at(static_cast<int>(builtin_n(name, args, 0)));
        std::vector<std::string> keys;
        keys.reserve(map.size());
        for (const auto &entry : map.entries)
            if (entry.alive) keys.emplace_back(entry.prefixed_key());
        if (keys.empty()) return std::int32_t{-1};
        std::sort(keys.begin(), keys.end());
        const std::string &last = keys.back();
        if (last.starts_with("s:")) return last.substr(2);
        try { return std::stod(last.substr(2)); } catch (...) { return std::int32_t{0}; }
    }
    REGML_TWL Value builtin_h_ds_map_find_previous(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        if (args.size() < 2) return std::int32_t{-1};
        const auto &map = maps.at(static_cast<int>(builtin_n(name, args, 0)));
        std::vector<std::string> keys;
        keys.reserve(map.size());
        for (const auto &entry : map.entries)
            if (entry.alive) keys.emplace_back(entry.prefixed_key());
        std::sort(keys.begin(), keys.end());
        const std::string current = (value_is_string(args[1]) ? "s:" : "n:") + builtin_text(args, 1);
        const auto found = std::find(keys.begin(), keys.end(), current);
        if (found == keys.end() || found == keys.begin()) return std::int32_t{-1};
        const std::string &prev = *(found - 1);
        if (prev.starts_with("s:")) return prev.substr(2);
        try { return std::stod(prev.substr(2)); } catch (...) { return std::int32_t{0}; }
    }
    REGML_TWL Value builtin_h_ds_map_values_to_array(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        ArrayPtr out(new ArrayValue);
        const auto it = maps.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == maps.end()) return out;
        std::size_t idx = 0;
        for (const auto &entry : it->second.entries)
            if (entry.alive) out->elements[idx++] = entry.second.to_value();
        return out;
    }
    REGML_TWL Value builtin_h_ds_stack_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        ds_stacks.at(static_cast<int>(builtin_n(name, args, 0))) = ds_stacks.at(static_cast<int>(builtin_n(name, args, 1)));
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_queue_copy(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        ds_queues.at(static_cast<int>(builtin_n(name, args, 0))) = ds_queues.at(static_cast<int>(builtin_n(name, args, 1)));
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_priority_size(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = priorities.find(static_cast<int>(builtin_n(name, args, 0)));
        return it == priorities.end() ? std::int32_t{0} : static_cast<std::int32_t>(it->second.size());
    }
    REGML_TWL Value builtin_h_ds_priority_change_priority(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        if (args.size() < 3) return std::monostate{};
        auto it = priorities.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == priorities.end()) return std::monostate{};
        for (auto &item : it->second)
            if (builtin_values_equal(item.value, args[1])) { item.priority = builtin_n(name, args, 2); break; }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_priority_delete_value(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        if (args.size() < 2) return std::monostate{};
        auto it = priorities.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == priorities.end()) return std::monostate{};
        auto &q = it->second;
        for (auto elem = q.begin(); elem != q.end(); ++elem)
            if (builtin_values_equal(elem->value, args[1])) { q.erase(elem); break; }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_ds_priority_find_min(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = priorities.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == priorities.end() || it->second.empty()) return std::monostate{};
        return std::min_element(it->second.begin(), it->second.end(), [](const PriorityItem &a, const PriorityItem &b) { return a.priority < b.priority; })->value;
    }
    REGML_TWL Value builtin_h_ds_priority_find_max(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const auto it = priorities.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == priorities.end() || it->second.empty()) return std::monostate{};
        return std::max_element(it->second.begin(), it->second.end(), [](const PriorityItem &a, const PriorityItem &b) { return a.priority < b.priority; })->value;
    }
    REGML_TWL Value builtin_h_ds_priority_find_priority(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        if (args.size() < 2) return std::monostate{};
        const auto it = priorities.find(static_cast<int>(builtin_n(name, args, 0)));
        if (it == priorities.end()) return std::monostate{};
        for (const auto &item : it->second)
            if (builtin_values_equal(item.value, args[1])) return item.priority;
        return std::monostate{};
    }

    REGML_TWL Value builtin_h_string_byte_at(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const std::string s = builtin_text(args, 0);
        const int idx = static_cast<int>(builtin_n(name, args, 1)) - 1;
        if (idx < 0 || static_cast<std::size_t>(idx) >= s.size()) return std::int32_t{0};
        return std::int32_t{static_cast<unsigned char>(s[static_cast<std::size_t>(idx)])};
    }
    REGML_TWL Value builtin_h_string_set_byte_at(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        std::string s = builtin_text(args, 0);
        const int idx = static_cast<int>(builtin_n(name, args, 1)) - 1;
        const auto byte = static_cast<char>(static_cast<int>(builtin_n(name, args, 2)) & 0xff);
        if (idx >= 0 && static_cast<std::size_t>(idx) < s.size()) s[static_cast<std::size_t>(idx)] = byte;
        return s;
    }
    REGML_TWL Value builtin_h_string_pos_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const std::string sub = builtin_text(args, 0), str = builtin_text(args, 1);
        const int start = std::max(0, static_cast<int>(builtin_n(name, args, 2)) - 1);
        if (sub.empty() || static_cast<std::size_t>(start) >= str.size()) return std::int32_t{0};
        const auto found = str.find(sub, static_cast<std::size_t>(start));
        return found == std::string::npos ? std::int32_t{0} : static_cast<std::int32_t>(found + 1);
    }
    REGML_TWL Value builtin_h_string_last_pos(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)self; (void)other; (void)struct_self;
        const std::string sub = builtin_text(args, 0), str = builtin_text(args, 1);
        if (sub.empty()) return std::int32_t{0};
        const auto found = str.rfind(sub);
        return found == std::string::npos ? std::int32_t{0} : static_cast<std::int32_t>(found + 1);
    }
    REGML_TWL Value builtin_h_string_last_pos_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const std::string sub = builtin_text(args, 0), str = builtin_text(args, 1);
        const int limit = static_cast<int>(builtin_n(name, args, 2));
        if (sub.empty() || limit <= 0) return std::int32_t{0};
        const auto pos = std::min<std::size_t>(static_cast<std::size_t>(limit), str.size());
        const auto found = str.rfind(sub, pos > 0 ? pos - 1 : 0);
        return found == std::string::npos ? std::int32_t{0} : static_cast<std::int32_t>(found + 1);
    }
    REGML_TWL Value builtin_h_string_ends_with(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)self; (void)other; (void)struct_self;
        const std::string str = builtin_text(args, 0), suffix = builtin_text(args, 1);
        return str.size() >= suffix.size() && str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
    }
    REGML_TWL Value builtin_h_string_trim_end(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)self; (void)other; (void)struct_self;
        std::string s = builtin_text(args, 0);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        return s;
    }
    REGML_TWL Value builtin_h_string_trim(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)self; (void)other; (void)struct_self;
        std::string s = builtin_text(args, 0);
        std::size_t start = 0;
        while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
        std::size_t end = s.size();
        while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
        return s.substr(start, end - start);
    }
    REGML_TWL Value builtin_h_string_concat(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)self; (void)other; (void)struct_self;
        std::string out;
        for (std::size_t i = 0; i < args.size(); ++i) out += builtin_text(args, i);
        return out;
    }
    REGML_TWL Value builtin_h_string_concat_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        std::string out;
        if (args.empty()) return out;
        const auto arr_ptr = value_get_if<ArrayPtr>(&args[0]);
        if (!arr_ptr || !*arr_ptr) return out;
        const auto &arr = *arr_ptr;
        const std::size_t len = arr->elements.size();
        const std::size_t offset = args.size() > 1 ? static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 1)))) : 0;
        const std::size_t max_count = args.size() > 2 ? static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 2)))) : (len > offset ? len - offset : 0);
        for (std::size_t i = offset; i < len && i - offset < max_count; ++i) out += value_text(arr->elements.at(i));
        return out;
    }
    REGML_TWL Value builtin_h_string_join(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)name; (void)self; (void)other; (void)struct_self;
        std::string out;
        if (args.empty()) return out;
        const std::string delim = builtin_text(args, 0);
        for (std::size_t i = 1; i < args.size(); ++i) { if (i > 1) out += delim; out += builtin_text(args, i); }
        return out;
    }
    REGML_TWL Value builtin_h_string_join_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        std::string out;
        if (args.size() < 2) return out;
        const std::string delim = builtin_text(args, 0);
        const auto arr_ptr = value_get_if<ArrayPtr>(&args[1]);
        if (!arr_ptr || !*arr_ptr) return out;
        const auto &arr = *arr_ptr;
        const std::size_t len = arr->elements.size();
        const std::size_t offset = args.size() > 2 ? static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 2)))) : 0;
        const std::size_t max_count = args.size() > 3 ? static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 3)))) : (len > offset ? len - offset : 0);
        for (std::size_t i = offset; i < len && i - offset < max_count; ++i) { if (i > offset) out += delim; out += value_text(arr->elements.at(i)); }
        return out;
    }

    REGML_TWL static double gm_date_from_ymd_hms(int year, int month, int day, int hour, int minute, int second) noexcept {
        const int y = year - (month <= 2 ? 1 : 0);
        const int era = (y >= 0 ? y : y - 399) / 400;
        const unsigned yoe = static_cast<unsigned>(y - era * 400);
        const unsigned m = static_cast<unsigned>(month), d = static_cast<unsigned>(day);
        const unsigned doy = (153u * (m + (m > 2u ? -3u : 9u)) + 2u) / 5u + d - 1u;
        const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
        const long long days_1970 = static_cast<long long>(era) * 146097LL + static_cast<long long>(doe) - 719468LL;
        return static_cast<double>(days_1970 + 25569LL) + (hour * 3600.0 + minute * 60.0 + second) / 86400.0;
    }
    REGML_TWL static void gm_date_to_ymd_hms(double serial, int &year, int &month, int &day, int &hour, int &minute, int &second) noexcept {
        const long long days_gm = static_cast<long long>(std::floor(serial));
        const double frac = serial - static_cast<double>(days_gm);
        long long z = days_gm - 25569LL + 719468LL;
        const long long era = (z >= 0 ? z : z - 146096LL) / 146097LL;
        const unsigned doe = static_cast<unsigned>(z - era * 146097LL);
        const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
        const long long y = static_cast<long long>(yoe) + era * 400LL;
        const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
        const unsigned mp = (5u * doy + 2u) / 153u;
        const unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
        const unsigned m = mp + (mp < 10u ? 3u : -9u);
        year = static_cast<int>(y + (m <= 2u ? 1LL : 0LL)); month = static_cast<int>(m); day = static_cast<int>(d);
        int total_sec = std::clamp(static_cast<int>(std::llround(frac * 86400.0)), 0, 86399);
        hour = total_sec / 3600; minute = (total_sec % 3600) / 60; second = total_sec % 60;
    }
    REGML_TWL static bool gm_is_leap(int year) noexcept { return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0); }
    REGML_TWL static int gm_days_in_month(int year, int month) noexcept {
        static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        return (month < 1 || month > 12) ? 0 : (month == 2 && gm_is_leap(year) ? 29 : kDays[month - 1]);
    }
    REGML_TWL static int gm_day_of_year(int year, int month, int day) noexcept {
        int total = day; for (int m = 1; m < month; ++m) total += gm_days_in_month(year, m); return total;
    }
    REGML_TWL static int gm_weekday(double serial) noexcept {
        const long long d = static_cast<long long>(std::floor(serial));
        return static_cast<int>(((d + 6LL) % 7LL + 7LL) % 7LL);
    }
    REGML_TWL Value builtin_h_date_create_datetime(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        return gm_date_from_ymd_hms(static_cast<int>(builtin_n(name, args, 0)), static_cast<int>(builtin_n(name, args, 1)), static_cast<int>(builtin_n(name, args, 2)), static_cast<int>(builtin_n(name, args, 3)), static_cast<int>(builtin_n(name, args, 4)), static_cast<int>(builtin_n(name, args, 5)));
    }
    REGML_TWL Value builtin_h_date_valid_datetime(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self;
        const int y = static_cast<int>(builtin_n(name, args, 0)), m = static_cast<int>(builtin_n(name, args, 1)), d = static_cast<int>(builtin_n(name, args, 2));
        const int h = static_cast<int>(builtin_n(name, args, 3)), mi = static_cast<int>(builtin_n(name, args, 4)), s = static_cast<int>(builtin_n(name, args, 5));
        return y >= 1 && m >= 1 && m <= 12 && d >= 1 && d <= gm_days_in_month(y, m) && h >= 0 && h <= 23 && mi >= 0 && mi <= 59 && s >= 0 && s <= 59;
    }
    REGML_TWL Value builtin_h_date_date_of(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; return std::floor(builtin_n(name, args, 0));
    }
    REGML_TWL Value builtin_h_date_time_of(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const double v = builtin_n(name, args, 0); return v - std::floor(v);
    }
    REGML_TWL Value builtin_h_date_compare_datetime(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const double a = builtin_n(name, args, 0), b = builtin_n(name, args, 1); return std::int32_t{a < b ? -1 : (a > b ? 1 : 0)};
    }
    REGML_TWL Value builtin_h_date_compare_date(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const double a = std::floor(builtin_n(name, args, 0)), b = std::floor(builtin_n(name, args, 1)); return std::int32_t{a < b ? -1 : (a > b ? 1 : 0)};
    }
    REGML_TWL Value builtin_h_date_compare_time(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const double va = builtin_n(name, args, 0), vb = builtin_n(name, args, 1); const double a = va - std::floor(va), b = vb - std::floor(vb); return std::int32_t{a < b ? -1 : (a > b ? 1 : 0)};
    }
    REGML_TWL Value builtin_h_date_day_span(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return std::fabs(builtin_n(name, args, 1) - builtin_n(name, args, 0)); }
    REGML_TWL Value builtin_h_date_hour_span(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return std::fabs(builtin_n(name, args, 1) - builtin_n(name, args, 0)) * 24.0; }
    REGML_TWL Value builtin_h_date_minute_span(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return std::fabs(builtin_n(name, args, 1) - builtin_n(name, args, 0)) * 1440.0; }
    REGML_TWL Value builtin_h_date_week_span(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return std::fabs(builtin_n(name, args, 1) - builtin_n(name, args, 0)) / 7.0; }
    REGML_TWL Value builtin_h_date_month_span(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return std::fabs(builtin_n(name, args, 1) - builtin_n(name, args, 0)) / 30.4375; }
    REGML_TWL Value builtin_h_date_year_span(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return std::fabs(builtin_n(name, args, 1) - builtin_n(name, args, 0)) / 365.25; }
    REGML_TWL Value builtin_h_date_inc_second(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return builtin_n(name, args, 0) + builtin_n(name, args, 1) / 86400.0; }
    REGML_TWL Value builtin_h_date_inc_minute(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return builtin_n(name, args, 0) + builtin_n(name, args, 1) / 1440.0; }
    REGML_TWL Value builtin_h_date_inc_hour(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return builtin_n(name, args, 0) + builtin_n(name, args, 1) / 24.0; }
    REGML_TWL Value builtin_h_date_inc_day(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return builtin_n(name, args, 0) + builtin_n(name, args, 1); }
    REGML_TWL Value builtin_h_date_inc_week(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return builtin_n(name, args, 0) + builtin_n(name, args, 1) * 7.0; }
    REGML_TWL Value builtin_h_date_inc_month(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s);
        const int total_m = (y * 12 + (m - 1)) + static_cast<int>(builtin_n(name, args, 1)); y = total_m / 12; m = (total_m % 12) + 1;
        if (m < 1) { m += 12; --y; } d = std::min(d, gm_days_in_month(y, m)); return gm_date_from_ymd_hms(y, m, d, h, mi, s);
    }
    REGML_TWL Value builtin_h_date_inc_year(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s);
        y += static_cast<int>(builtin_n(name, args, 1)); d = std::min(d, gm_days_in_month(y, m)); return gm_date_from_ymd_hms(y, m, d, h, mi, s);
    }
    REGML_TWL Value builtin_h_date_leap_year(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return gm_is_leap(y); }
    REGML_TWL Value builtin_h_date_days_in_month(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return std::int32_t{gm_days_in_month(y, m)}; }
    REGML_TWL Value builtin_h_date_days_in_year(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return std::int32_t{gm_is_leap(y) ? 366 : 365}; }
    REGML_TWL Value builtin_h_date_get_day_of_year(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return std::int32_t{gm_day_of_year(y, m, d)}; }
    REGML_TWL Value builtin_h_date_get_hour_of_year(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return std::int32_t{(gm_day_of_year(y, m, d) - 1) * 24 + h}; }
    REGML_TWL Value builtin_h_date_get_minute_of_year(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return std::int32_t{((gm_day_of_year(y, m, d) - 1) * 24 + h) * 60 + mi}; }
    REGML_TWL Value builtin_h_date_get_second_of_year(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return std::int32_t{(((gm_day_of_year(y, m, d) - 1) * 24 + h) * 60 + mi) * 60 + s}; }
    REGML_TWL Value builtin_h_date_get_weekday(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return std::int32_t{gm_weekday(builtin_n(name, args, 0))}; }
    REGML_TWL Value builtin_h_date_get_week(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return std::int32_t{(gm_day_of_year(y, m, d) - 1) / 7 + 1}; }
    REGML_TWL Value builtin_h_date_is_today(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const std::time_t now = std::time(nullptr); std::tm *lt = std::localtime(&now); if (!lt) return false;
        int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); return y == lt->tm_year + 1900 && m == lt->tm_mon + 1 && d == lt->tm_mday;
    }
    REGML_TWL Value builtin_h_date_date_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); char buf[32]; std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d); return std::string(buf); }
    REGML_TWL Value builtin_h_date_time_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); char buf[32]; std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h, mi, s); return std::string(buf); }
    REGML_TWL Value builtin_h_date_datetime_string(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; int y, m, d, h, mi, s; gm_date_to_ymd_hms(builtin_n(name, args, 0), y, m, d, h, mi, s); char buf[64]; std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", y, m, d, h, mi, s); return std::string(buf); }
    REGML_TWL Value builtin_h_date_get_timezone(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return std::int32_t{0}; }
    REGML_TWL Value builtin_h_date_set_timezone(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return std::monostate{}; }

    REGML_TWL static std::size_t gm_buffer_type_size(int type) noexcept {
        switch (type) { case 1: case 2: case 11: return 1; case 3: case 4: case 10: return 2; case 5: case 6: case 7: return 4; case 8: case 9: case 12: return 8; default: return 0; }
    }
    REGML_TWL Value builtin_h_buffer_sizeof(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; return std::int32_t{static_cast<int>(gm_buffer_type_size(static_cast<int>(builtin_n(name, args, 0))))}; }
    REGML_TWL Value builtin_h_buffer_get_type(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); return it == buffers.end() ? std::int32_t{-1} : std::int32_t{it->second.type}; }
    REGML_TWL Value builtin_h_buffer_get_alignment(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return std::int32_t{1}; }
    REGML_TWL Value builtin_h_buffer_tell(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); return it == buffers.end() ? std::int32_t{-1} : static_cast<std::int32_t>(it->second.position); }
    REGML_TWL Value builtin_h_buffer_resize(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); if (it == buffers.end()) return std::monostate{};
        const auto sz = static_cast<std::size_t>(std::clamp(builtin_n(name, args, 1), 0.0, 64.0 * 1024 * 1024)); it->second.bytes.resize(sz, 0); if (it->second.position > sz) it->second.position = sz; return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_fill(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); if (it == buffers.end() || args.size() < 5) return std::monostate{};
        auto &b = it->second.bytes; const auto off = static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 1))));
        const int type = static_cast<int>(builtin_n(name, args, 2)); const auto sz = static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 4))));
        const std::size_t end = std::min(b.size(), off + sz);
        if (type == 1 || type == 2) { if (off < end) std::fill(b.begin() + static_cast<std::ptrdiff_t>(off), b.begin() + static_cast<std::ptrdiff_t>(end), static_cast<std::uint8_t>(static_cast<int>(builtin_n(name, args, 3)) & 0xff)); }
        else { const std::size_t w = std::max<std::size_t>(1, gm_buffer_type_size(type)); const auto raw = static_cast<std::uint64_t>(std::llround(builtin_n(name, args, 3))); for (std::size_t p = off; p + w <= end; p += w) for (std::size_t k = 0; k < w; ++k) b[p + k] = static_cast<std::uint8_t>((raw >> (8u * k)) & 0xffu); }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_peek(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); if (it == buffers.end() || args.size() < 3) return std::int32_t{0};
        const auto saved = it->second.position; it->second.position = static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 1))));
        const Value ra[2] = {args[0], args[2]}; Value out = builtin_h_buffer_read("buffer_read", ra, self, other, struct_self); it->second.position = saved; return out;
    }
    REGML_TWL Value builtin_h_buffer_poke(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); if (it == buffers.end() || args.size() < 4) return std::monostate{};
        const auto saved = it->second.position; it->second.position = static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 1))));
        const Value wa[3] = {args[0], args[2], args[3]}; builtin_h_buffer_write("buffer_write", wa, self, other, struct_self); it->second.position = saved; return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_crc32(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); if (it == buffers.end() || args.size() < 3) return std::int32_t{0};
        const auto &b = it->second.bytes; const auto off = std::min(b.size(), static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 1)))));
        const auto sz = std::min(b.size() - off, static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 2)))));
        std::uint32_t crc = 0xffffffffu; for (std::size_t i = 0; i < sz; ++i) { crc ^= b[off + i]; for (int bit = 0; bit < 8; ++bit) crc = (crc & 1u) ? ((crc >> 1) ^ 0xedb88320u) : (crc >> 1); }
        return static_cast<double>(crc ^ 0xffffffffu);
    }
    REGML_TWL Value builtin_h_buffer_save(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); if (it == buffers.end() || args.size() < 2) return std::monostate{};
        std::ofstream out(save_dir / builtin_text(args, 1), std::ios::binary); if (out) out.write(reinterpret_cast<const char *>(it->second.bytes.data()), static_cast<std::streamsize>(it->second.bytes.size())); return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_save_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); if (it == buffers.end() || args.size() < 4) return std::monostate{};
        const auto &b = it->second.bytes; const auto off = std::min(b.size(), static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 2)))));
        const auto sz = std::min(b.size() - off, static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 3)))));
        std::ofstream out(save_dir / builtin_text(args, 1), std::ios::binary); if (out) out.write(reinterpret_cast<const char *>(b.data() + off), static_cast<std::streamsize>(sz)); return std::monostate{};
    }
    REGML_TWL Value builtin_h_buffer_base64_encode(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const auto it = buffers.find(static_cast<int>(builtin_n(name, args, 0))); if (it == buffers.end() || args.size() < 3) return std::string{};
        const auto &b = it->second.bytes; const auto off = std::min(b.size(), static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 1)))));
        const auto sz = std::min(b.size() - off, static_cast<std::size_t>(std::max(0, static_cast<int>(builtin_n(name, args, 2)))));
        std::string out; out.reserve(((sz + 2) / 3) * 4);
        for (std::size_t i = 0; i < sz; i += 3) {
            const std::uint32_t v = (static_cast<std::uint32_t>(b[off + i]) << 16) | (i + 1 < sz ? static_cast<std::uint32_t>(b[off + i + 1]) << 8 : 0u) | (i + 2 < sz ? static_cast<std::uint32_t>(b[off + i + 2]) : 0u);
            out.push_back(kB64[(v >> 18) & 63]); out.push_back(kB64[(v >> 12) & 63]); out.push_back(i + 1 < sz ? kB64[(v >> 6) & 63] : '='); out.push_back(i + 2 < sz ? kB64[v & 63] : '=');
        }
        return out;
    }

    REGML_TWL Value builtin_h_time_bpm_to_seconds(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const double bpm = builtin_n(name, args, 0); return bpm != 0.0 ? 60.0 / bpm : 0.0; }
    REGML_TWL Value builtin_h_time_seconds_to_bpm(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const double sec = builtin_n(name, args, 0); return sec != 0.0 ? 60.0 / sec : 0.0; }
    REGML_TWL Value builtin_h_surface_get_target(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return std::int32_t{surface_target}; }
    REGML_TWL Value builtin_h_surface_save(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const auto it = surfaces.find(static_cast<int>(builtin_n(name, args, 0))); if (it == surfaces.end() || args.size() < 2) return std::monostate{};
        it->second.save_bmp(save_dir / builtin_text(args, 1)); return std::monostate{};
    }
    REGML_TWL Value builtin_h_draw_surface_part(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const int raw_id = static_cast<int>(builtin_n(name, args, 0)), id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
        const Canvas *source = (id == 0) ? &this->canvas : nullptr; if (!source) { if (const auto it = surfaces.find(id); it != surfaces.end()) source = &it->second; }
        if (!source || args.size() < 7) return std::monostate{};
        const int sx = std::max(0, static_cast<int>(builtin_n(name, args, 1))), sy = std::max(0, static_cast<int>(builtin_n(name, args, 2)));
        const int sw = static_cast<int>(builtin_n(name, args, 3)), sh = static_cast<int>(builtin_n(name, args, 4));
        if (sw <= 0 || sh <= 0) return std::monostate{};
        Canvas crop(sw, sh); crop.clear(0, 0); crop.draw_surface(*source, -sx, -sy, 1.0, 1.0, 0.0, 0xffffff, 1.0);
        const auto [x, y] = assets.transform_point(builtin_n(name, args, 5), builtin_n(name, args, 6));
        builtin_current_canvas().draw_surface(crop, x, y, assets.view_scale_x(), assets.view_scale_y(), 0.0, 0xffffff, draw_alpha);
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_draw_surface_stretched_ext(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const int raw_id = static_cast<int>(builtin_n(name, args, 0)), id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
        const Canvas *source = (id == 0) ? &this->canvas : nullptr; if (!source) { if (const auto it = surfaces.find(id); it != surfaces.end()) source = &it->second; }
        if (!source || args.size() < 7) return std::monostate{};
        const auto [x, y] = assets.transform_point(builtin_n(name, args, 1), builtin_n(name, args, 2));
        const double sx = source->width() ? builtin_n(name, args, 3) / source->width() : 1.0, sy = source->height() ? builtin_n(name, args, 4) / source->height() : 1.0;
        builtin_current_canvas().draw_surface(*source, x, y, sx * assets.view_scale_x(), sy * assets.view_scale_y(), 0.0, static_cast<unsigned>(builtin_n(name, args, 5)), builtin_n(name, args, 6));
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_draw_surface_general(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const int raw_id = static_cast<int>(builtin_n(name, args, 0)), id = (raw_id == 0 && app_surface_id != 0) ? app_surface_id : raw_id;
        const Canvas *source = (id == 0) ? &this->canvas : nullptr; if (!source) { if (const auto it = surfaces.find(id); it != surfaces.end()) source = &it->second; }
        if (!source || args.size() < 15) return std::monostate{};
        const int sx = std::max(0, static_cast<int>(builtin_n(name, args, 1))), sy = std::max(0, static_cast<int>(builtin_n(name, args, 2)));
        const int sw = static_cast<int>(builtin_n(name, args, 3)), sh = static_cast<int>(builtin_n(name, args, 4));
        if (sw <= 0 || sh <= 0) return std::monostate{};
        Canvas crop(sw, sh); crop.clear(0, 0); crop.draw_surface(*source, -sx, -sy, 1.0, 1.0, 0.0, 0xffffff, 1.0);
        const auto [x, y] = assets.transform_point(builtin_n(name, args, 5), builtin_n(name, args, 6));
        builtin_current_canvas().draw_surface(crop, x, y, builtin_n(name, args, 7) * assets.view_scale_x(), builtin_n(name, args, 8) * assets.view_scale_y(), builtin_n(name, args, 9), static_cast<unsigned>(builtin_n(name, args, 10)), builtin_n(name, args, 14));
        return std::monostate{};
    }

    REGML_TWL Value builtin_h_room_add(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(rooms.size()); Room r; r.payload_loaded = true; rooms.push_back(std::move(r)); return std::int32_t{id}; }
    REGML_TWL Value builtin_h_room_assign(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const int dst = static_cast<int>(builtin_n(name, args, 0)), src = static_cast<int>(builtin_n(name, args, 1));
        if (dst >= 0 && src >= 0 && static_cast<std::size_t>(dst) < rooms.size() && static_cast<std::size_t>(src) < rooms.size()) { const auto keep = rooms[static_cast<std::size_t>(dst)].name; rooms[static_cast<std::size_t>(dst)] = rooms[static_cast<std::size_t>(src)]; rooms[static_cast<std::size_t>(dst)].name = keep; }
        return std::monostate{};
    }
    REGML_TWL Value builtin_h_room_duplicate(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const int src = static_cast<int>(builtin_n(name, args, 0)); if (src < 0 || static_cast<std::size_t>(src) >= rooms.size()) return std::int32_t{-1};
        const int id = static_cast<int>(rooms.size()); Room copy = rooms[static_cast<std::size_t>(src)]; copy.name = {}; rooms.push_back(std::move(copy)); return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_room_set_width(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < rooms.size()) rooms[static_cast<std::size_t>(id)].width = std::max(1, static_cast<int>(builtin_n(name, args, 1))); return std::monostate{}; }
    REGML_TWL Value builtin_h_room_set_height(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < rooms.size()) rooms[static_cast<std::size_t>(id)].height = std::max(1, static_cast<int>(builtin_n(name, args, 1))); return std::monostate{}; }
    REGML_TWL Value builtin_h_room_set_background_color(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < rooms.size()) rooms[static_cast<std::size_t>(id)].color = static_cast<unsigned>(builtin_n(name, args, 1)) & 0xffffffu; return std::monostate{}; }
    REGML_TWL Value builtin_h_room_set_view_enabled(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < rooms.size()) rooms[static_cast<std::size_t>(id)].views["view_enabled"] = builtin_n(name, args, 1) != 0; return std::monostate{}; }
    REGML_TWL Value builtin_h_room_set_camera(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)), view = static_cast<int>(builtin_n(name, args, 1)); if (id >= 0 && static_cast<std::size_t>(id) < rooms.size() && view >= 0 && view < 8) rooms[static_cast<std::size_t>(id)].views["view_camera_" + std::to_string(view)] = std::int32_t{static_cast<int>(builtin_n(name, args, 2))}; return std::monostate{}; }
    REGML_TWL Value builtin_h_room_instance_clear(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < rooms.size()) rooms[static_cast<std::size_t>(id)].instances.clear(); return std::monostate{}; }
    REGML_TWL Value builtin_h_room_instance_add(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id < 0 || static_cast<std::size_t>(id) >= rooms.size() || args.size() < 4) return std::int32_t{-1};
        Placement p; p.x = builtin_n(name, args, 1); p.y = builtin_n(name, args, 2); p.object = static_cast<int>(builtin_n(name, args, 3)); p.id = next_id++; rooms[static_cast<std::size_t>(id)].instances.push_back(p); return std::int32_t{p.id};
    }

    REGML_TWL Value builtin_h_object_add(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(objects.size()); objects.emplace_back(); return std::int32_t{id}; }
    REGML_TWL Value builtin_h_object_get_mask(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); return (id >= 0 && static_cast<std::size_t>(id) < objects.size()) ? std::int32_t{objects[static_cast<std::size_t>(id)].mask} : std::int32_t{-1}; }
    REGML_TWL Value builtin_h_object_get_solid(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); return id >= 0 && static_cast<std::size_t>(id) < objects.size() && objects[static_cast<std::size_t>(id)].solid; }
    REGML_TWL Value builtin_h_object_get_visible(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); return id >= 0 && static_cast<std::size_t>(id) < objects.size() && objects[static_cast<std::size_t>(id)].visible; }
    REGML_TWL Value builtin_h_object_get_physics(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return false; }
    REGML_TWL Value builtin_h_object_set_mask(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < objects.size()) objects[static_cast<std::size_t>(id)].mask = static_cast<int>(builtin_n(name, args, 1)); return std::monostate{}; }
    REGML_TWL Value builtin_h_object_set_parent(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < objects.size()) objects[static_cast<std::size_t>(id)].parent = static_cast<int>(builtin_n(name, args, 1)); return std::monostate{}; }
    REGML_TWL Value builtin_h_object_set_solid(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < objects.size()) objects[static_cast<std::size_t>(id)].solid = builtin_n(name, args, 1) != 0; return std::monostate{}; }
    REGML_TWL Value builtin_h_object_set_visible(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < objects.size()) objects[static_cast<std::size_t>(id)].visible = builtin_n(name, args, 1) != 0; return std::monostate{}; }
    REGML_TWL Value builtin_h_object_set_sprite(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const int id = static_cast<int>(builtin_n(name, args, 0)); if (id >= 0 && static_cast<std::size_t>(id) < objects.size()) objects[static_cast<std::size_t>(id)].sprite = static_cast<int>(builtin_n(name, args, 1)); return std::monostate{}; }

    REGML_TWL Value builtin_h_mp_grid_get_cell(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const auto it = mp_grids.find(static_cast<int>(builtin_n(name, args, 0))); if (it == mp_grids.end()) return std::int32_t{-1};
        const int cx = static_cast<int>(builtin_n(name, args, 1)), cy = static_cast<int>(builtin_n(name, args, 2));
        if (cx < 0 || cy < 0 || cx >= it->second.columns || cy >= it->second.rows) return std::int32_t{-1};
        return std::int32_t{it->second.blocked[static_cast<std::size_t>(cy) * static_cast<std::size_t>(it->second.columns) + static_cast<std::size_t>(cx)] ? -1 : 0};
    }
    REGML_TWL Value builtin_h_mp_grid_to_ds_grid(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const auto mp_it = mp_grids.find(static_cast<int>(builtin_n(name, args, 0))); auto ds_it = ds_grids.find(static_cast<int>(builtin_n(name, args, 1)));
        if (mp_it == mp_grids.end() || ds_it == ds_grids.end()) return false;
        const auto &mp = mp_it->second; auto &ds = ds_it->second; ds.width = mp.columns; ds.height = mp.rows;
        ds.cells.assign(static_cast<std::size_t>(mp.columns) * static_cast<std::size_t>(mp.rows), std::int32_t{0});
        for (std::size_t i = 0; i < mp.blocked.size() && i < ds.cells.size(); ++i) ds.cells[i] = std::int32_t{mp.blocked[i] ? -1 : 0};
        return true;
    }
    REGML_TWL Value builtin_h_mp_linear_step(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)other; (void)struct_self; if (!self || args.size() < 3) return false;
        const double tx = builtin_n(name, args, 0), ty = builtin_n(name, args, 1), step = builtin_n(name, args, 2);
        const double sx = value_number(self->v_x), sy = value_number(self->v_y), dx = tx - sx, dy = ty - sy, dist_sq = dx * dx + dy * dy;
        if (dist_sq <= step * step) { self->v_x = tx; self->v_y = ty; return true; }
        const double dist = std::sqrt(dist_sq); self->v_x = sx + dx * (step / dist); self->v_y = sy + dy * (step / dist); return false;
    }

    struct BinFileHandle { std::filesystem::path path; std::vector<std::uint8_t> bytes; std::size_t pos = 0; bool writable = false; };
    std::unordered_map<int, BinFileHandle> bin_files;
    REGML_TWL Value builtin_h_file_bin_open(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const std::string raw = builtin_text(args, 0); const auto requested = std::filesystem::path(raw);
        const auto path = is_absolute_or_device_path(requested, raw) ? requested : (save_dir / requested);
        const int mode = static_cast<int>(builtin_n(name, args, 1)); BinFileHandle h; h.path = path; h.writable = mode != 0;
        if (mode != 1 && std::filesystem::exists(path)) {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (in) { const auto len = in.tellg(); if (len > 0) { h.bytes.resize(static_cast<std::size_t>(len)); in.seekg(0); in.read(reinterpret_cast<char *>(h.bytes.data()), len); } }
        }
        const int id = next_file++; bin_files.emplace(id, std::move(h)); return std::int32_t{id};
    }
    REGML_TWL Value builtin_h_file_bin_close(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const auto it = bin_files.find(static_cast<int>(builtin_n(name, args, 0))); if (it == bin_files.end()) return std::monostate{};
        if (it->second.writable) { std::ofstream out(it->second.path, std::ios::binary | std::ios::trunc); if (out && !it->second.bytes.empty()) out.write(reinterpret_cast<const char *>(it->second.bytes.data()), static_cast<std::streamsize>(it->second.bytes.size())); }
        bin_files.erase(it); return std::monostate{};
    }
    REGML_TWL Value builtin_h_file_bin_rewrite(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const auto it = bin_files.find(static_cast<int>(builtin_n(name, args, 0))); if (it != bin_files.end()) { it->second.bytes.clear(); it->second.pos = 0; } return std::monostate{}; }
    REGML_TWL Value builtin_h_file_bin_size(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const auto it = bin_files.find(static_cast<int>(builtin_n(name, args, 0))); return it == bin_files.end() ? std::int32_t{0} : static_cast<std::int32_t>(it->second.bytes.size()); }
    REGML_TWL Value builtin_h_file_bin_position(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const auto it = bin_files.find(static_cast<int>(builtin_n(name, args, 0))); return it == bin_files.end() ? std::int32_t{0} : static_cast<std::int32_t>(it->second.pos); }
    REGML_TWL Value builtin_h_file_bin_seek(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const auto it = bin_files.find(static_cast<int>(builtin_n(name, args, 0))); if (it != bin_files.end()) it->second.pos = static_cast<std::size_t>(std::clamp<long long>(static_cast<long long>(builtin_n(name, args, 1)), 0LL, static_cast<long long>(it->second.bytes.size()))); return std::monostate{}; }
    REGML_TWL Value builtin_h_file_bin_read_byte(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const auto it = bin_files.find(static_cast<int>(builtin_n(name, args, 0))); if (it == bin_files.end() || it->second.pos >= it->second.bytes.size()) return std::int32_t{0}; return std::int32_t{it->second.bytes[it->second.pos++]}; }
    REGML_TWL Value builtin_h_file_bin_write_byte(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; const auto it = bin_files.find(static_cast<int>(builtin_n(name, args, 0))); if (it == bin_files.end()) return std::monostate{}; const auto byte = static_cast<std::uint8_t>(static_cast<int>(builtin_n(name, args, 1)) & 0xff); if (it->second.pos >= it->second.bytes.size()) it->second.bytes.resize(it->second.pos + 1, 0); it->second.bytes[it->second.pos++] = byte; return std::monostate{}; }
    REGML_TWL Value builtin_h_file_attributes(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) {
        (void)self; (void)other; (void)struct_self; const std::string raw = builtin_text(args, 0); const auto requested = std::filesystem::path(raw);
        const auto path = is_absolute_or_device_path(requested, raw) ? requested : (save_dir / requested);
        const int mask = static_cast<int>(builtin_n(name, args, 1)); std::error_code ec; const auto st = std::filesystem::status(path, ec);
        if (ec || st.type() == std::filesystem::file_type::not_found) return false;
        if ((mask & 0x10) && st.type() == std::filesystem::file_type::directory) return true;
        if (mask == 0) return st.type() == std::filesystem::file_type::regular;
        return true;
    }

    REGML_TWL Value builtin_h_display_get_dpi_x(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return 96.0; }
    REGML_TWL Value builtin_h_display_get_frequency(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return 60.0; }
    REGML_TWL Value builtin_h_display_get_orientation(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return std::int32_t{0}; }
    REGML_TWL Value builtin_h_window_has_focus(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return true; }
    REGML_TWL Value builtin_h_window_get_visible(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return true; }
    REGML_TWL Value builtin_h_window_get_caption(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return std::string("reGML"); }
    REGML_TWL Value builtin_h_window_get_color(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)name; (void)args; (void)self; (void)other; (void)struct_self; return static_cast<double>(current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size() ? rooms[static_cast<std::size_t>(current_room)].color : 0u); }
    REGML_TWL Value builtin_h_window_set_color(std::string_view name, std::span<const Value> args, const InstancePtr &self, const InstancePtr &other, const StructPtr &struct_self) { (void)self; (void)other; (void)struct_self; if (current_room >= 0 && static_cast<std::size_t>(current_room) < rooms.size()) rooms[static_cast<std::size_t>(current_room)].color = static_cast<unsigned>(builtin_n(name, args, 0)) & 0xffffffu; return std::monostate{}; }

    REGML_TWL static void register_extra_builtins(BuiltinRegistry &r) {
        REGML_TWL_RODATA static const BuiltinEntry kExtraEntries[] = {
            {"path_get_closed", &Impl::builtin_h_path_get_closed, 1, kBuiltinNone},
            {"path_get_kind", &Impl::builtin_h_path_get_kind, 1, kBuiltinNone},
            {"path_get_name", &Impl::builtin_h_path_get_name, 1, kBuiltinNone},
            {"path_get_point_speed", &Impl::builtin_h_path_get_point_speed, 2, kBuiltinNone},
            {"path_get_precision", &Impl::builtin_h_path_get_precision, 1, kBuiltinNone},
            {"path_insert_point", &Impl::builtin_h_path_insert_point, 5, kBuiltinNone},
            {"path_mirror", &Impl::builtin_h_path_mirror, 1, kBuiltinNone},
            {"path_rescale", &Impl::builtin_h_path_rescale, 3, kBuiltinNone},
            {"path_reverse", &Impl::builtin_h_path_reverse, 1, kBuiltinNone},
            {"path_rotate", &Impl::builtin_h_path_rotate, 2, kBuiltinNone},
            {"path_shift", &Impl::builtin_h_path_shift, 3, kBuiltinNone},
            {"path_assign", &Impl::builtin_h_path_assign, 2, kBuiltinNone},
            {"path_append", &Impl::builtin_h_path_append, 2, kBuiltinNone},
            {"path_duplicate", &Impl::builtin_h_path_duplicate, 1, kBuiltinNone},
            {"path_change_point", &Impl::builtin_h_path_change_point, 5, kBuiltinNone},
            {"path_delete_point", &Impl::builtin_h_path_delete_point, 2, kBuiltinNone},
            {"path_flip", &Impl::builtin_h_path_flip, 1, kBuiltinNone},
            {"ds_grid_width", &Impl::builtin_h_ds_grid_width, 1, kBuiltinNone},
            {"ds_grid_height", &Impl::builtin_h_ds_grid_height, 1, kBuiltinNone},
            {"ds_grid_copy", &Impl::builtin_h_ds_grid_copy, 2, kBuiltinNone},
            {"ds_grid_set_pre", &Impl::builtin_h_ds_grid_set_pre, 4, kBuiltinNone},
            {"ds_grid_set_post", &Impl::builtin_h_ds_grid_set_post, 4, kBuiltinNone},
            {"ds_grid_set_region", &Impl::builtin_h_ds_grid_set_region, 6, kBuiltinNone},
            {"ds_grid_add_region", &Impl::builtin_h_ds_grid_add_region, 6, kBuiltinNone},
            {"ds_grid_multiply_region", &Impl::builtin_h_ds_grid_multiply_region, 6, kBuiltinNone},
            {"ds_grid_set_disk", &Impl::builtin_h_ds_grid_set_disk, 5, kBuiltinNone},
            {"ds_grid_add_disk", &Impl::builtin_h_ds_grid_add_disk, 5, kBuiltinNone},
            {"ds_grid_multiply_disk", &Impl::builtin_h_ds_grid_multiply_disk, 5, kBuiltinNone},
            {"ds_grid_set_grid_region", &Impl::builtin_h_ds_grid_set_grid_region, 8, kBuiltinNone},
            {"ds_grid_add_grid_region", &Impl::builtin_h_ds_grid_add_grid_region, 8, kBuiltinNone},
            {"ds_grid_multiply_grid_region", &Impl::builtin_h_ds_grid_multiply_grid_region, 8, kBuiltinNone},
            {"ds_grid_get_sum", &Impl::builtin_h_ds_grid_get_sum, 5, kBuiltinNone},
            {"ds_grid_get_mean", &Impl::builtin_h_ds_grid_get_mean, 5, kBuiltinNone},
            {"ds_grid_get_min", &Impl::builtin_h_ds_grid_get_min, 5, kBuiltinNone},
            {"ds_grid_get_max", &Impl::builtin_h_ds_grid_get_max, 5, kBuiltinNone},
            {"ds_grid_get_disk_sum", &Impl::builtin_h_ds_grid_get_disk_sum, 4, kBuiltinNone},
            {"ds_grid_get_disk_mean", &Impl::builtin_h_ds_grid_get_disk_mean, 4, kBuiltinNone},
            {"ds_grid_get_disk_min", &Impl::builtin_h_ds_grid_get_disk_min, 4, kBuiltinNone},
            {"ds_grid_get_disk_max", &Impl::builtin_h_ds_grid_get_disk_max, 4, kBuiltinNone},
            {"ds_grid_value_exists", &Impl::builtin_h_ds_grid_value_exists, 6, kBuiltinNone},
            {"ds_grid_value_x", &Impl::builtin_h_ds_grid_value_x, 6, kBuiltinNone},
            {"ds_grid_value_y", &Impl::builtin_h_ds_grid_value_y, 6, kBuiltinNone},
            {"ds_grid_value_disk_exists", &Impl::builtin_h_ds_grid_value_disk_exists, 5, kBuiltinNone},
            {"ds_grid_value_disk_x", &Impl::builtin_h_ds_grid_value_disk_x, 5, kBuiltinNone},
            {"ds_grid_value_disk_y", &Impl::builtin_h_ds_grid_value_disk_y, 5, kBuiltinNone},
            {"ds_grid_shuffle", &Impl::builtin_h_ds_grid_shuffle, 1, kBuiltinNone},
            {"ds_map_empty", &Impl::builtin_h_ds_map_empty, 1, kBuiltinNone},
            {"ds_map_copy", &Impl::builtin_h_ds_map_copy, 2, kBuiltinNone},
            {"ds_map_find_last", &Impl::builtin_h_ds_map_find_last, 1, kBuiltinNone},
            {"ds_map_find_previous", &Impl::builtin_h_ds_map_find_previous, 2, kBuiltinNone},
            {"ds_map_values_to_array", &Impl::builtin_h_ds_map_values_to_array, 1, kBuiltinNone},
            {"ds_stack_copy", &Impl::builtin_h_ds_stack_copy, 2, kBuiltinNone},
            {"ds_queue_copy", &Impl::builtin_h_ds_queue_copy, 2, kBuiltinNone},
            {"ds_priority_size", &Impl::builtin_h_ds_priority_size, 1, kBuiltinNone},
            {"ds_priority_change_priority", &Impl::builtin_h_ds_priority_change_priority, 3, kBuiltinNone},
            {"ds_priority_delete_value", &Impl::builtin_h_ds_priority_delete_value, 2, kBuiltinNone},
            {"ds_priority_find_min", &Impl::builtin_h_ds_priority_find_min, 1, kBuiltinNone},
            {"ds_priority_find_max", &Impl::builtin_h_ds_priority_find_max, 1, kBuiltinNone},
            {"ds_priority_find_priority", &Impl::builtin_h_ds_priority_find_priority, 2, kBuiltinNone},
            {"string_byte_at", &Impl::builtin_h_string_byte_at, 2, kBuiltinNone},
            {"string_ord_at", &Impl::builtin_h_string_byte_at, 2, kBuiltinAlias},
            {"string_set_byte_at", &Impl::builtin_h_string_set_byte_at, 3, kBuiltinNone},
            {"string_pos_ext", &Impl::builtin_h_string_pos_ext, 3, kBuiltinNone},
            {"string_last_pos", &Impl::builtin_h_string_last_pos, 2, kBuiltinNone},
            {"string_last_pos_ext", &Impl::builtin_h_string_last_pos_ext, 3, kBuiltinNone},
            {"string_ends_with", &Impl::builtin_h_string_ends_with, 2, kBuiltinNone},
            {"string_trim_end", &Impl::builtin_h_string_trim_end, 1, kBuiltinNone},
            {"string_trim", &Impl::builtin_h_string_trim, 1, kBuiltinNone},
            {"string_concat", &Impl::builtin_h_string_concat, -1, kBuiltinNone},
            {"string_concat_ext", &Impl::builtin_h_string_concat_ext, -1, kBuiltinNone},
            {"string_join", &Impl::builtin_h_string_join, -1, kBuiltinNone},
            {"string_join_ext", &Impl::builtin_h_string_join_ext, -1, kBuiltinNone},
            {"date_create_datetime", &Impl::builtin_h_date_create_datetime, 6, kBuiltinNone},
            {"date_valid_datetime", &Impl::builtin_h_date_valid_datetime, 6, kBuiltinNone},
            {"date_date_of", &Impl::builtin_h_date_date_of, 1, kBuiltinNone},
            {"date_time_of", &Impl::builtin_h_date_time_of, 1, kBuiltinNone},
            {"date_compare_datetime", &Impl::builtin_h_date_compare_datetime, 2, kBuiltinNone},
            {"date_compare_date", &Impl::builtin_h_date_compare_date, 2, kBuiltinNone},
            {"date_compare_time", &Impl::builtin_h_date_compare_time, 2, kBuiltinNone},
            {"date_day_span", &Impl::builtin_h_date_day_span, 2, kBuiltinNone},
            {"date_hour_span", &Impl::builtin_h_date_hour_span, 2, kBuiltinNone},
            {"date_minute_span", &Impl::builtin_h_date_minute_span, 2, kBuiltinNone},
            {"date_week_span", &Impl::builtin_h_date_week_span, 2, kBuiltinNone},
            {"date_month_span", &Impl::builtin_h_date_month_span, 2, kBuiltinNone},
            {"date_year_span", &Impl::builtin_h_date_year_span, 2, kBuiltinNone},
            {"date_inc_second", &Impl::builtin_h_date_inc_second, 2, kBuiltinNone},
            {"date_inc_minute", &Impl::builtin_h_date_inc_minute, 2, kBuiltinNone},
            {"date_inc_hour", &Impl::builtin_h_date_inc_hour, 2, kBuiltinNone},
            {"date_inc_day", &Impl::builtin_h_date_inc_day, 2, kBuiltinNone},
            {"date_inc_week", &Impl::builtin_h_date_inc_week, 2, kBuiltinNone},
            {"date_inc_month", &Impl::builtin_h_date_inc_month, 2, kBuiltinNone},
            {"date_inc_year", &Impl::builtin_h_date_inc_year, 2, kBuiltinNone},
            {"date_leap_year", &Impl::builtin_h_date_leap_year, 1, kBuiltinNone},
            {"date_days_in_month", &Impl::builtin_h_date_days_in_month, 1, kBuiltinNone},
            {"date_days_in_year", &Impl::builtin_h_date_days_in_year, 1, kBuiltinNone},
            {"date_get_day_of_year", &Impl::builtin_h_date_get_day_of_year, 1, kBuiltinNone},
            {"date_get_hour_of_year", &Impl::builtin_h_date_get_hour_of_year, 1, kBuiltinNone},
            {"date_get_minute_of_year", &Impl::builtin_h_date_get_minute_of_year, 1, kBuiltinNone},
            {"date_get_second_of_year", &Impl::builtin_h_date_get_second_of_year, 1, kBuiltinNone},
            {"date_get_weekday", &Impl::builtin_h_date_get_weekday, 1, kBuiltinNone},
            {"date_get_week", &Impl::builtin_h_date_get_week, 1, kBuiltinNone},
            {"date_is_today", &Impl::builtin_h_date_is_today, 1, kBuiltinNone},
            {"date_date_string", &Impl::builtin_h_date_date_string, 1, kBuiltinNone},
            {"date_time_string", &Impl::builtin_h_date_time_string, 1, kBuiltinNone},
            {"date_datetime_string", &Impl::builtin_h_date_datetime_string, 1, kBuiltinNone},
            {"date_get_timezone", &Impl::builtin_h_date_get_timezone, 0, kBuiltinNone},
            {"date_set_timezone", &Impl::builtin_h_date_set_timezone, 1, kBuiltinNone},
            {"buffer_sizeof", &Impl::builtin_h_buffer_sizeof, 1, kBuiltinNone},
            {"buffer_get_type", &Impl::builtin_h_buffer_get_type, 1, kBuiltinNone},
            {"buffer_get_alignment", &Impl::builtin_h_buffer_get_alignment, 1, kBuiltinNone},
            {"buffer_tell", &Impl::builtin_h_buffer_tell, 1, kBuiltinNone},
            {"buffer_resize", &Impl::builtin_h_buffer_resize, 2, kBuiltinNone},
            {"buffer_fill", &Impl::builtin_h_buffer_fill, 5, kBuiltinNone},
            {"buffer_peek", &Impl::builtin_h_buffer_peek, 3, kBuiltinNone},
            {"buffer_poke", &Impl::builtin_h_buffer_poke, 4, kBuiltinNone},
            {"buffer_crc32", &Impl::builtin_h_buffer_crc32, 3, kBuiltinNone},
            {"buffer_save", &Impl::builtin_h_buffer_save, 2, kBuiltinNone},
            {"buffer_save_ext", &Impl::builtin_h_buffer_save_ext, 4, kBuiltinNone},
            {"buffer_base64_encode", &Impl::builtin_h_buffer_base64_encode, 3, kBuiltinNone},
            {"time_bpm_to_seconds", &Impl::builtin_h_time_bpm_to_seconds, 1, kBuiltinNone},
            {"time_seconds_to_bpm", &Impl::builtin_h_time_seconds_to_bpm, 1, kBuiltinNone},
            {"surface_get_target", &Impl::builtin_h_surface_get_target, 0, kBuiltinNone},
            {"surface_save", &Impl::builtin_h_surface_save, 2, kBuiltinNone},
            {"draw_surface_part", &Impl::builtin_h_draw_surface_part, 7, kBuiltinNone},
            {"draw_surface_stretched_ext", &Impl::builtin_h_draw_surface_stretched_ext, 7, kBuiltinNone},
            {"draw_surface_general", &Impl::builtin_h_draw_surface_general, 15, kBuiltinNone},
            {"draw_get_colour", &Impl::builtin_h_draw_get_color, -1, kBuiltinAlias},
            {"room_add", &Impl::builtin_h_room_add, 0, kBuiltinNone},
            {"room_assign", &Impl::builtin_h_room_assign, 2, kBuiltinNone},
            {"room_duplicate", &Impl::builtin_h_room_duplicate, 1, kBuiltinNone},
            {"room_set_width", &Impl::builtin_h_room_set_width, 2, kBuiltinNone},
            {"room_set_height", &Impl::builtin_h_room_set_height, 2, kBuiltinNone},
            {"room_set_background_color", &Impl::builtin_h_room_set_background_color, 2, kBuiltinNone},
            {"room_set_background_colour", &Impl::builtin_h_room_set_background_color, 2, kBuiltinAlias},
            {"room_set_view_enabled", &Impl::builtin_h_room_set_view_enabled, 2, kBuiltinNone},
            {"room_set_camera", &Impl::builtin_h_room_set_camera, 3, kBuiltinNone},
            {"room_instance_clear", &Impl::builtin_h_room_instance_clear, 1, kBuiltinNone},
            {"room_instance_add", &Impl::builtin_h_room_instance_add, 4, kBuiltinNone},
            {"object_add", &Impl::builtin_h_object_add, 0, kBuiltinNone},
            {"object_get_mask", &Impl::builtin_h_object_get_mask, 1, kBuiltinNone},
            {"object_get_solid", &Impl::builtin_h_object_get_solid, 1, kBuiltinNone},
            {"object_get_visible", &Impl::builtin_h_object_get_visible, 1, kBuiltinNone},
            {"object_get_physics", &Impl::builtin_h_object_get_physics, 1, kBuiltinNone},
            {"object_set_mask", &Impl::builtin_h_object_set_mask, 2, kBuiltinNone},
            {"object_set_parent", &Impl::builtin_h_object_set_parent, 2, kBuiltinNone},
            {"object_set_solid", &Impl::builtin_h_object_set_solid, 2, kBuiltinNone},
            {"object_set_visible", &Impl::builtin_h_object_set_visible, 2, kBuiltinNone},
            {"object_set_sprite", &Impl::builtin_h_object_set_sprite, 2, kBuiltinNone},
            {"mp_grid_get_cell", &Impl::builtin_h_mp_grid_get_cell, 3, kBuiltinNone},
            {"mp_grid_to_ds_grid", &Impl::builtin_h_mp_grid_to_ds_grid, 2, kBuiltinNone},
            {"mp_linear_step", &Impl::builtin_h_mp_linear_step, 4, kBuiltinNone},
            {"file_bin_open", &Impl::builtin_h_file_bin_open, 2, kBuiltinNone},
            {"file_bin_close", &Impl::builtin_h_file_bin_close, 1, kBuiltinNone},
            {"file_bin_rewrite", &Impl::builtin_h_file_bin_rewrite, 1, kBuiltinNone},
            {"file_bin_size", &Impl::builtin_h_file_bin_size, 1, kBuiltinNone},
            {"file_bin_position", &Impl::builtin_h_file_bin_position, 1, kBuiltinNone},
            {"file_bin_seek", &Impl::builtin_h_file_bin_seek, 2, kBuiltinNone},
            {"file_bin_read_byte", &Impl::builtin_h_file_bin_read_byte, 1, kBuiltinNone},
            {"file_bin_write_byte", &Impl::builtin_h_file_bin_write_byte, 2, kBuiltinNone},
            {"file_attributes", &Impl::builtin_h_file_attributes, 2, kBuiltinNone},
            {"display_get_dpi_x", &Impl::builtin_h_display_get_dpi_x, 0, kBuiltinNone},
            {"display_get_dpi_y", &Impl::builtin_h_display_get_dpi_x, 0, kBuiltinAlias},
            {"display_get_frequency", &Impl::builtin_h_display_get_frequency, 0, kBuiltinNone},
            {"display_get_orientation", &Impl::builtin_h_display_get_orientation, 0, kBuiltinNone},
            {"window_has_focus", &Impl::builtin_h_window_has_focus, 0, kBuiltinNone},
            {"window_get_visible", &Impl::builtin_h_window_get_visible, 0, kBuiltinNone},
            {"window_get_caption", &Impl::builtin_h_window_get_caption, 0, kBuiltinNone},
            {"window_get_color", &Impl::builtin_h_window_get_color, 0, kBuiltinNone},
            {"window_get_colour", &Impl::builtin_h_window_get_color, 0, kBuiltinAlias},
            {"window_set_color", &Impl::builtin_h_window_set_color, 1, kBuiltinNone},
            {"window_set_colour", &Impl::builtin_h_window_set_color, 1, kBuiltinAlias},
        };
        r.entries.reserve(r.entries.size() + std::size(kExtraEntries));
        r.by_name.reserve(r.entries.size() + std::size(kExtraEntries));
        for (const auto &entry : kExtraEntries)
            r.register_builtin(entry.name, entry.fn, entry.argc, entry.flags);
    }


#if REGML_DSI
    [[gnu::section(".twl"), gnu::noinline, gnu::optimize("Os")]]
#endif
    static void register_all_builtins(BuiltinRegistry &r) {
        REGML_TWL_RODATA static const BuiltinEntry kInitialEntries[] = {
                {"method", &Impl::builtin_h_method, -1, kBuiltinNone},
                {"audio_destroy_stream", &Impl::builtin_h_audio_destroy_stream, -1, kBuiltinNone},
                {"script_execute", &Impl::builtin_h_script_execute, -1, kBuiltinNone},
                {"call_later", &Impl::builtin_h_call_later, -1, kBuiltinNone},
                {"call_cancel", &Impl::builtin_h_call_cancel, -1, kBuiltinNone},
                {"part_system_create", &Impl::builtin_h_part_system_create, -1, kBuiltinNone},
                {"part_system_exists", &Impl::builtin_h_part_system_exists, -1, kBuiltinNone},
                {"part_system_destroy_all", &Impl::builtin_h_part_system_destroy_all, -1, kBuiltinNone},
                {"part_system_destroy", &Impl::builtin_h_part_system_destroy, -1, kBuiltinNone},
                {"part_system_update", &Impl::builtin_h_part_system_update, -1, kBuiltinNone},
                {"part_system_drawit", &Impl::builtin_h_part_system_update, -1, kBuiltinAlias},
                {"part_system_depth", &Impl::builtin_h_part_system_update, -1, kBuiltinAlias},
                {"part_system_automatic_draw", &Impl::builtin_h_part_system_update, -1, kBuiltinAlias},
                {"part_system_automatic_update", &Impl::builtin_h_part_system_update, -1, kBuiltinAlias},
                {"part_type_create", &Impl::builtin_h_part_type_create, -1, kBuiltinNone},
                {"part_type_exists", &Impl::builtin_h_part_type_exists, -1, kBuiltinNone},
                {"part_type_destroy", &Impl::builtin_h_part_type_destroy, -1, kBuiltinNone},
                {"part_type_sprite", &Impl::builtin_h_part_type_sprite, -1, kBuiltinNone},
                {"part_type_direction", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_type_speed", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_type_life", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_type_size", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_type_gravity", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_type_alpha3", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_type_blend", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_type_death", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_type_scale", &Impl::builtin_h_part_type_sprite, -1, kBuiltinAlias},
                {"part_emitter_create", &Impl::builtin_h_part_emitter_create, -1, kBuiltinNone},
                {"part_emitter_exists", &Impl::builtin_h_part_emitter_exists, -1, kBuiltinNone},
                {"part_emitter_destroy", &Impl::builtin_h_part_emitter_destroy, -1, kBuiltinNone},
                {"part_emitter_destroy_all", &Impl::builtin_h_part_emitter_destroy_all, -1, kBuiltinNone},
                {"part_emitter_region", &Impl::builtin_h_part_emitter_region, -1, kBuiltinNone},
                {"part_emitter_relative", &Impl::builtin_h_part_emitter_relative, -1, kBuiltinNone},
                {"part_emitter_burst", &Impl::builtin_h_part_emitter_burst, -1, kBuiltinNone},
                {"part_emitter_stream", &Impl::builtin_h_part_emitter_burst, -1, kBuiltinAlias},
                {"os_get_language", &Impl::builtin_h_os_get_language, -1, kBuiltinNone},
                {"clipboard_set_text", &Impl::builtin_h_clipboard_set_text, -1, kBuiltinNone},
                {"application_get_position", &Impl::builtin_h_application_get_position, -1, kBuiltinNone},
                {"date_current_datetime", &Impl::builtin_h_date_current_datetime, -1, kBuiltinNone},
                {"date_second_span", &Impl::builtin_h_date_second_span, -1, kBuiltinNone},
                {"date_get_year", &Impl::builtin_h_date_get_year, -1, kBuiltinNone},
                {"date_get_month", &Impl::builtin_h_date_get_year, -1, kBuiltinAlias},
                {"date_get_day", &Impl::builtin_h_date_get_year, -1, kBuiltinAlias},
                {"date_get_hour", &Impl::builtin_h_date_get_year, -1, kBuiltinAlias},
                {"date_get_minute", &Impl::builtin_h_date_get_year, -1, kBuiltinAlias},
                {"date_get_second", &Impl::builtin_h_date_get_year, -1, kBuiltinAlias},
                {"os_get_region", &Impl::builtin_h_os_get_region, -1, kBuiltinNone},
                {"parameter_count", &Impl::builtin_h_parameter_count, -1, kBuiltinNone},
                {"parameter_string", &Impl::builtin_h_parameter_string, -1, kBuiltinNone},
                {"environment_get_variable", &Impl::builtin_h_environment_get_variable, -1, kBuiltinNone},
                {"os_get_info", &Impl::builtin_h_os_get_info, -1, kBuiltinNone},
                {"show_message", &Impl::builtin_h_show_message, -1, kBuiltinNone},
                {"show_error", &Impl::builtin_h_show_error, -1, kBuiltinNone},
                {"string", &Impl::builtin_h_string, -1, kBuiltinNone},
                {"real", &Impl::builtin_h_real, -1, kBuiltinNone},
                {"is_method", &Impl::builtin_h_is_method, -1, kBuiltinNone},
                {"is_undefined", &Impl::builtin_h_is_undefined, -1, kBuiltinNone},
                {"is_string", &Impl::builtin_h_is_string, -1, kBuiltinNone},
                {"is_array", &Impl::builtin_h_is_array, -1, kBuiltinNone},
                {"is_struct", &Impl::builtin_h_is_struct, -1, kBuiltinNone},
                {"asset_get_index", &Impl::builtin_h_asset_get_index, -1, kBuiltinNone},
                {"asset_get_tags", &Impl::builtin_h_asset_get_tags, -1, kBuiltinNone},
                {"script_exists", &Impl::builtin_h_script_exists, -1, kBuiltinNone},
                {"room_exists", &Impl::builtin_h_room_exists, -1, kBuiltinNone},
                {"object_exists", &Impl::builtin_h_room_exists, -1, kBuiltinAlias},
                {"object_get_sprite", &Impl::builtin_h_object_get_sprite, -1, kBuiltinNone},
                {"object_get_persistent", &Impl::builtin_h_object_get_persistent, -1, kBuiltinNone},
                {"object_set_persistent", &Impl::builtin_h_object_get_persistent, -1, kBuiltinAlias},
                {"object_get_name", &Impl::builtin_h_object_get_name, -1, kBuiltinNone},
                {"object_get_parent", &Impl::builtin_h_object_get_parent, -1, kBuiltinNone},
                {"object_is_ancestor", &Impl::builtin_h_object_is_ancestor, -1, kBuiltinNone},
                {"variable_instance_get_names", &Impl::builtin_h_variable_instance_get_names, -1, kBuiltinNone},
                {"variable_struct_get_names", &Impl::builtin_h_variable_instance_get_names, -1, kBuiltinAlias},
                {"tile_get_index", &Impl::builtin_h_tile_get_index, -1, kBuiltinNone},
                {"tile_get_flip", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"tile_get_mirror", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"tile_get_rotate", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"tile_get_empty", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"tile_set_index", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"tile_set_flip", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"tile_set_mirror", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"tile_set_rotate", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"tile_set_empty", &Impl::builtin_h_tile_get_index, -1, kBuiltinAlias},
                {"variable_struct_get", &Impl::builtin_h_variable_struct_get, -1, kBuiltinNone},
                {"variable_struct_exists", &Impl::builtin_h_variable_struct_get, -1, kBuiltinAlias},
                {"variable_instance_exists", &Impl::builtin_h_variable_struct_get, -1, kBuiltinAlias},
                {"variable_struct_set", &Impl::builtin_h_variable_struct_set, -1, kBuiltinNone},
                {"array_create", &Impl::builtin_h_array_create, -1, kBuiltinNone},
                {"array_length", &Impl::builtin_h_array_length, -1, kBuiltinNone},
                {"array_length_1d", &Impl::builtin_h_array_length, -1, kBuiltinAlias},
                {"array_height_2d", &Impl::builtin_h_array_height_2d, -1, kBuiltinNone},
                {"array_length_2d", &Impl::builtin_h_array_length_2d, -1, kBuiltinNone},
                {"array_get", &Impl::builtin_h_array_get, -1, kBuiltinNone},
                {"array_set", &Impl::builtin_h_array_set, -1, kBuiltinNone},
                {"array_push", &Impl::builtin_h_array_push, -1, kBuiltinNone},
                {"array_pop", &Impl::builtin_h_array_pop, -1, kBuiltinNone},
                {"array_resize", &Impl::builtin_h_array_resize, -1, kBuiltinNone},
                {"array_insert", &Impl::builtin_h_array_resize, -1, kBuiltinAlias},
                {"array_sort", &Impl::builtin_h_array_resize, -1, kBuiltinAlias},
                {"array_delete", &Impl::builtin_h_array_delete, -1, kBuiltinNone},
                {"array_copy", &Impl::builtin_h_array_copy, -1, kBuiltinNone},
                {"is_real", &Impl::builtin_h_is_real, -1, kBuiltinNone},
                {"string_upper", &Impl::builtin_h_string_upper, -1, kBuiltinNone},
                {"string_lower", &Impl::builtin_h_string_upper, -1, kBuiltinAlias},
                {"string_digits", &Impl::builtin_h_string_digits, -1, kBuiltinNone},
                {"string_letters", &Impl::builtin_h_string_digits, -1, kBuiltinAlias},
                {"string_lettersdigits", &Impl::builtin_h_string_digits, -1, kBuiltinAlias},
                {"string_starts_with", &Impl::builtin_h_string_starts_with, -1, kBuiltinNone},
                {"string_count", &Impl::builtin_h_string_count, -1, kBuiltinNone},
                {"string_trim_start", &Impl::builtin_h_string_trim_start, -1, kBuiltinNone},
                {"string_format", &Impl::builtin_h_string_format, -1, kBuiltinNone},
                {"is_numeric", &Impl::builtin_h_is_numeric, -1, kBuiltinNone},
                {"string_hash_to_newline", &Impl::builtin_h_string_hash_to_newline, -1, kBuiltinNone},
                {"string_split", &Impl::builtin_h_string_split, -1, kBuiltinNone},
                {"string_replace_all", &Impl::builtin_h_string_replace_all, -1, kBuiltinNone},
                {"string_replace", &Impl::builtin_h_string_replace_all, -1, kBuiltinAlias},
                {"string_delete", &Impl::builtin_h_string_delete, -1, kBuiltinNone},
                {"string_insert", &Impl::builtin_h_string_insert, -1, kBuiltinNone},
                {"string_repeat", &Impl::builtin_h_string_repeat, -1, kBuiltinNone},
                {"variable_global_exists", &Impl::builtin_h_variable_global_exists, -1, kBuiltinNone},
                {"variable_instance_get", &Impl::builtin_h_variable_instance_get, -1, kBuiltinNone},
                {"variable_instance_set", &Impl::builtin_h_variable_instance_set, -1, kBuiltinNone},
                {"variable_global_get", &Impl::builtin_h_variable_global_get, -1, kBuiltinNone},
                {"variable_global_set", &Impl::builtin_h_variable_global_set, -1, kBuiltinNone},
                {"ds_priority_create", &Impl::builtin_h_ds_priority_create, -1, kBuiltinNone},
                {"ds_priority_create_managed", &Impl::builtin_h_ds_priority_create, -1, kBuiltinAlias},
                {"ds_priority_add", &Impl::builtin_h_ds_priority_add, -1, kBuiltinNone},
                {"ds_priority_clear", &Impl::builtin_h_ds_priority_clear, -1, kBuiltinNone},
                {"ds_priority_destroy", &Impl::builtin_h_ds_priority_destroy, -1, kBuiltinNone},
                {"ds_priority_copy", &Impl::builtin_h_ds_priority_copy, -1, kBuiltinNone},
                {"ds_priority_empty", &Impl::builtin_h_ds_priority_empty, -1, kBuiltinNone},
                {"ds_priority_delete_min", &Impl::builtin_h_ds_priority_delete_min, -1, kBuiltinNone},
                {"ds_priority_delete_max", &Impl::builtin_h_ds_priority_delete_min, -1, kBuiltinAlias},
                {"ds_map_create", &Impl::builtin_h_ds_map_create, -1, kBuiltinNone},
                {"ds_map_set", &Impl::builtin_h_ds_map_set, -1, kBuiltinNone},
                {"ds_map_replace", &Impl::builtin_h_ds_map_set, -1, kBuiltinAlias},
                {"ds_map_add", &Impl::builtin_h_ds_map_set, -1, kBuiltinAlias},
                {"ds_map_set_post", &Impl::builtin_h_ds_map_set, -1, kBuiltinAlias},
                {"ds_map_add_list", &Impl::builtin_h_ds_map_add_list, -1, kBuiltinNone},
                {"ds_map_replace_list", &Impl::builtin_h_ds_map_add_list, -1, kBuiltinAlias},
                {"ds_map_exists", &Impl::builtin_h_ds_map_exists, -1, kBuiltinNone},
                {"ds_map_find_value", &Impl::builtin_h_ds_map_exists, -1, kBuiltinAlias},
                {"ds_map_destroy", &Impl::builtin_h_ds_map_destroy, -1, kBuiltinNone},
                {"ds_map_clear", &Impl::builtin_h_ds_map_clear, -1, kBuiltinNone},
                {"ds_map_delete", &Impl::builtin_h_ds_map_delete, -1, kBuiltinNone},
                {"ds_map_size", &Impl::builtin_h_ds_map_size, -1, kBuiltinNone},
                {"ds_map_keys_to_array", &Impl::builtin_h_ds_map_keys_to_array, -1, kBuiltinNone},
                {"ds_map_find_first", &Impl::builtin_h_ds_map_find_first, -1, kBuiltinNone},
                {"ds_map_find_next", &Impl::builtin_h_ds_map_find_first, -1, kBuiltinAlias},
                {"json_encode", &Impl::builtin_h_json_encode, -1, kBuiltinNone},
                {"json_decode", &Impl::builtin_h_json_decode, -1, kBuiltinNone},
                {"ds_list_create", &Impl::builtin_h_ds_list_create, -1, kBuiltinNone},
                {"ds_list_copy", &Impl::builtin_h_ds_list_copy, -1, kBuiltinNone},
                {"ds_queue_create", &Impl::builtin_h_ds_queue_create, -1, kBuiltinNone},
                {"ds_stack_create", &Impl::builtin_h_ds_queue_create, -1, kBuiltinAlias},
                {"ds_grid_create", &Impl::builtin_h_ds_grid_create, -1, kBuiltinNone},
                {"ds_list_add", &Impl::builtin_h_ds_list_add, -1, kBuiltinNone},
                {"ds_list_clear", &Impl::builtin_h_ds_list_clear, -1, kBuiltinNone},
                {"ds_list_delete", &Impl::builtin_h_ds_list_delete, -1, kBuiltinNone},
                {"ds_list_insert", &Impl::builtin_h_ds_list_delete, -1, kBuiltinAlias},
                {"ds_list_replace", &Impl::builtin_h_ds_list_delete, -1, kBuiltinAlias},
                {"ds_list_set", &Impl::builtin_h_ds_list_delete, -1, kBuiltinAlias},
                {"ds_list_find_index", &Impl::builtin_h_ds_list_find_index, -1, kBuiltinNone},
                {"ds_list_shuffle", &Impl::builtin_h_ds_list_shuffle, -1, kBuiltinNone},
                {"ds_list_sort", &Impl::builtin_h_ds_list_sort, -1, kBuiltinNone},
                {"ds_list_write", &Impl::builtin_h_ds_list_write, -1, kBuiltinNone},
                {"ds_list_read", &Impl::builtin_h_ds_list_read, -1, kBuiltinNone},
                {"ds_list_empty", &Impl::builtin_h_ds_list_empty, -1, kBuiltinNone},
                {"ds_list_size", &Impl::builtin_h_ds_list_size, -1, kBuiltinNone},
                {"ds_list_find_value", &Impl::builtin_h_ds_list_find_value, -1, kBuiltinNone},
                {"ds_list_destroy", &Impl::builtin_h_ds_list_destroy, -1, kBuiltinNone},
                {"ds_stack_push", &Impl::builtin_h_ds_stack_push, -1, kBuiltinNone},
                {"ds_queue_enqueue", &Impl::builtin_h_ds_stack_push, -1, kBuiltinAlias},
                {"ds_stack_pop", &Impl::builtin_h_ds_stack_pop, -1, kBuiltinNone},
                {"ds_stack_top", &Impl::builtin_h_ds_stack_pop, -1, kBuiltinAlias},
                {"ds_queue_dequeue", &Impl::builtin_h_ds_stack_pop, -1, kBuiltinAlias},
                {"ds_queue_head", &Impl::builtin_h_ds_stack_pop, -1, kBuiltinAlias},
                {"ds_queue_tail", &Impl::builtin_h_ds_stack_pop, -1, kBuiltinAlias},
                {"ds_stack_size", &Impl::builtin_h_ds_stack_size, -1, kBuiltinNone},
                {"ds_queue_size", &Impl::builtin_h_ds_stack_size, -1, kBuiltinAlias},
                {"ds_stack_empty", &Impl::builtin_h_ds_stack_empty, -1, kBuiltinNone},
                {"ds_queue_empty", &Impl::builtin_h_ds_stack_empty, -1, kBuiltinAlias},
                {"ds_stack_clear", &Impl::builtin_h_ds_stack_clear, -1, kBuiltinNone},
                {"ds_queue_clear", &Impl::builtin_h_ds_stack_clear, -1, kBuiltinAlias},
                {"ds_stack_destroy", &Impl::builtin_h_ds_stack_destroy, -1, kBuiltinNone},
                {"ds_queue_destroy", &Impl::builtin_h_ds_queue_destroy, -1, kBuiltinNone},
                {"ds_grid_destroy", &Impl::builtin_h_ds_grid_destroy, -1, kBuiltinNone},
                {"ds_grid_write", &Impl::builtin_h_ds_grid_write, -1, kBuiltinNone},
                {"ds_grid_read", &Impl::builtin_h_ds_grid_read, -1, kBuiltinNone},
                {"ds_grid_clear_all", &Impl::builtin_h_ds_grid_clear_all, -1, kBuiltinNone},
                {"ds_grid_clear", &Impl::builtin_h_ds_grid_clear_all, -1, kBuiltinAlias},
                {"ds_grid_get", &Impl::builtin_h_ds_grid_clear_all, -1, kBuiltinAlias},
                {"ds_grid_set", &Impl::builtin_h_ds_grid_clear_all, -1, kBuiltinAlias},
                {"ds_grid_add", &Impl::builtin_h_ds_grid_clear_all, -1, kBuiltinAlias},
                {"ds_grid_multiply", &Impl::builtin_h_ds_grid_clear_all, -1, kBuiltinAlias},
                {"ds_grid_resize", &Impl::builtin_h_ds_grid_clear_all, -1, kBuiltinAlias},
                {"ds_exists", &Impl::builtin_h_ds_exists, -1, kBuiltinNone},
                {"buffer_exists", &Impl::builtin_h_buffer_exists, -1, kBuiltinNone},
                {"buffer_create", &Impl::builtin_h_buffer_create, -1, kBuiltinNone},
                {"buffer_load", &Impl::builtin_h_buffer_load, -1, kBuiltinNone},
                {"buffer_get_size", &Impl::builtin_h_buffer_get_size, -1, kBuiltinNone},
                {"buffer_seek", &Impl::builtin_h_buffer_seek, -1, kBuiltinNone},
                {"buffer_copy", &Impl::builtin_h_buffer_copy, -1, kBuiltinNone},
                {"buffer_md5", &Impl::builtin_h_buffer_md5, -1, kBuiltinNone},
                {"buffer_get_surface", &Impl::builtin_h_buffer_get_surface, -1, kBuiltinNone},
                {"buffer_set_surface", &Impl::builtin_h_buffer_get_surface, -1, kBuiltinAlias},
                {"buffer_delete", &Impl::builtin_h_buffer_delete, -1, kBuiltinNone},
                {"buffer_write", &Impl::builtin_h_buffer_write, -1, kBuiltinNone},
                {"buffer_read", &Impl::builtin_h_buffer_read, -1, kBuiltinNone},
                {"gif_open", &Impl::builtin_h_gif_open, -1, kBuiltinNone},
                {"gif_add_surface", &Impl::builtin_h_gif_add_surface, -1, kBuiltinNone},
                {"gif_save", &Impl::builtin_h_gif_save, -1, kBuiltinNone},
                {"screen_save", &Impl::builtin_h_screen_save, -1, kBuiltinNone},
                {"screen_save_part", &Impl::builtin_h_screen_save, -1, kBuiltinAlias},
                {"sprite_add", &Impl::builtin_h_sprite_add, -1, kBuiltinNone},
                {"file_exists", &Impl::builtin_h_file_exists, -1, kBuiltinNone},
                {"file_delete", &Impl::builtin_h_file_delete, -1, kBuiltinNone},
                {"file_copy", &Impl::builtin_h_file_copy, -1, kBuiltinNone},
                {"file_rename", &Impl::builtin_h_file_rename, -1, kBuiltinNone},
                {"steam_file_delete", &Impl::builtin_h_steam_file_delete, -1, kBuiltinNone},
                {"steam_file_write_file", &Impl::builtin_h_steam_file_write_file, -1, kBuiltinNone},
                {"buffer_async_group_begin", &Impl::builtin_h_buffer_async_group_begin, -1, kBuiltinNone},
                {"buffer_async_group_end", &Impl::builtin_h_buffer_async_group_begin, -1, kBuiltinAlias},
                {"buffer_async_group_option", &Impl::builtin_h_buffer_async_group_begin, -1, kBuiltinAlias},
                {"buffer_load_async", &Impl::builtin_h_buffer_load_async, -1, kBuiltinNone},
                {"buffer_save_async", &Impl::builtin_h_buffer_load_async, -1, kBuiltinAlias},
                {"file_text_open_write", &Impl::builtin_h_file_text_open_write, -1, kBuiltinNone},
                {"file_text_open_read", &Impl::builtin_h_file_text_open_write, -1, kBuiltinAlias},
                {"file_text_open_append", &Impl::builtin_h_file_text_open_write, -1, kBuiltinAlias},
                {"file_text_close", &Impl::builtin_h_file_text_close, -1, kBuiltinNone},
                {"file_text_write_string", &Impl::builtin_h_file_text_write_string, -1, kBuiltinNone},
                {"file_text_write_real", &Impl::builtin_h_file_text_write_string, -1, kBuiltinAlias},
                {"file_text_read_real", &Impl::builtin_h_file_text_read_real, -1, kBuiltinNone},
                {"file_text_read_string", &Impl::builtin_h_file_text_read_string, -1, kBuiltinNone},
                {"file_text_readln", &Impl::builtin_h_file_text_readln, -1, kBuiltinNone},
                {"file_text_eof", &Impl::builtin_h_file_text_eof, -1, kBuiltinNone},
                {"file_text_eoln", &Impl::builtin_h_file_text_eoln, -1, kBuiltinNone},
                {"file_text_writeln", &Impl::builtin_h_file_text_writeln, -1, kBuiltinNone},
                {"ini_open", &Impl::builtin_h_ini_open, -1, kBuiltinNone},
                {"ini_open_from_string", &Impl::builtin_h_ini_open, -1, kBuiltinAlias},
                {"ini_read_real", &Impl::builtin_h_ini_read_real, -1, kBuiltinNone},
                {"ini_read_string", &Impl::builtin_h_ini_read_real, -1, kBuiltinAlias},
                {"ini_write_real", &Impl::builtin_h_ini_write_real, -1, kBuiltinNone},
                {"ini_write_string", &Impl::builtin_h_ini_write_real, -1, kBuiltinAlias},
                {"ini_section_exists", &Impl::builtin_h_ini_section_exists, -1, kBuiltinNone},
                {"ini_key_exists", &Impl::builtin_h_ini_key_exists, -1, kBuiltinNone},
                {"ini_section_delete", &Impl::builtin_h_ini_section_delete, -1, kBuiltinNone},
                {"ini_key_delete", &Impl::builtin_h_ini_key_delete, -1, kBuiltinNone},
                {"ini_close", &Impl::builtin_h_ini_close, -1, kBuiltinNone},
                {"steam_initialised", &Impl::builtin_h_steam_initialised, -1, kBuiltinNone},
                {"steam_is_overlay_enabled", &Impl::builtin_h_steam_initialised, -1, kBuiltinAlias},
                {"steam_file_exists", &Impl::builtin_h_steam_initialised, -1, kBuiltinAlias},
                {"math_get_epsilon", &Impl::builtin_h_math_get_epsilon, -1, kBuiltinNone},
                {"math_set_epsilon", &Impl::builtin_h_math_set_epsilon, -1, kBuiltinNone},
                {"randomize", &Impl::builtin_h_randomize, -1, kBuiltinNone},
                {"randomise", &Impl::builtin_h_randomize, -1, kBuiltinAlias},
                {"random_set_seed", &Impl::builtin_h_random_set_seed, -1, kBuiltinNone},
                {"audio_get_recorder_count", &Impl::builtin_h_audio_get_recorder_count, -1, kBuiltinNone},
                {"audio_get_recorder_info", &Impl::builtin_h_audio_get_recorder_info, -1, kBuiltinNone},
                {"audio_start_recording", &Impl::builtin_h_audio_start_recording, -1, kBuiltinNone},
                {"audio_stop_recording", &Impl::builtin_h_audio_stop_recording, -1, kBuiltinNone},
                {"animcurve_get", &Impl::builtin_h_animcurve_get, -1, kBuiltinNone},
                {"animcurve_get_channel", &Impl::builtin_h_animcurve_get, -1, kBuiltinAlias},
                {"animcurve_get_channel_index", &Impl::builtin_h_animcurve_get, -1, kBuiltinAlias},
                {"animcurve_channel_evaluate", &Impl::builtin_h_animcurve_channel_evaluate, -1, kBuiltinNone},
                {"audio_falloff_set_model", &Impl::builtin_h_audio_falloff_set_model, -1, kBuiltinNone},
                {"audio_emitter_create", &Impl::builtin_h_audio_emitter_create, -1, kBuiltinNone},
                {"audio_emitter_exists", &Impl::builtin_h_audio_emitter_exists, -1, kBuiltinNone},
                {"audio_emitter_free", &Impl::builtin_h_audio_emitter_free, -1, kBuiltinNone},
                {"audio_listener_position", &Impl::builtin_h_audio_listener_position, -1, kBuiltinNone},
                {"audio_listener_orientation", &Impl::builtin_h_audio_listener_orientation, -1, kBuiltinNone},
                {"audio_emitter_position", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinNone},
                {"audio_emitter_velocity", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_falloff", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_gain", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_pitch", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_get_gain", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_get_pitch", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_get_x", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_get_y", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_get_z", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_get_vx", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_get_vy", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_emitter_get_vz", &Impl::builtin_h_audio_emitter_position, -1, kBuiltinAlias},
                {"audio_play_sound_on", &Impl::builtin_h_audio_play_sound_on, -1, kBuiltinNone},
                {"audio_play_sound_at", &Impl::builtin_h_audio_play_sound_at, -1, kBuiltinNone},
                {"audio_set_master_gain", &Impl::builtin_h_audio_set_master_gain, -1, kBuiltinNone},
                {"audio_master_gain", &Impl::builtin_h_audio_master_gain, -1, kBuiltinNone},
                {"audio_group_load", &Impl::builtin_h_audio_group_load, -1, kBuiltinNone},
                {"audio_group_is_loaded", &Impl::builtin_h_audio_group_is_loaded, -1, kBuiltinNone},
                {"audio_group_set_gain", &Impl::builtin_h_audio_group_set_gain, -1, kBuiltinNone},
                {"audio_group_get_gain", &Impl::builtin_h_audio_group_get_gain, -1, kBuiltinNone},
                {"audio_channel_num", &Impl::builtin_h_audio_channel_num, -1, kBuiltinNone},
                {"audio_exists", &Impl::builtin_h_audio_exists, -1, kBuiltinNone},
                {"audio_get_name", &Impl::builtin_h_audio_get_name, -1, kBuiltinNone},
                {"audio_create_stream", &Impl::builtin_h_audio_create_stream, -1, kBuiltinNone},
                {"audio_play_sound", &Impl::builtin_h_audio_play_sound, -1, kBuiltinNone},
                {"audio_stop_sound", &Impl::builtin_h_audio_stop_sound, -1, kBuiltinNone},
                {"audio_stop_all", &Impl::builtin_h_audio_stop_all, -1, kBuiltinNone},
                {"audio_pause_sound", &Impl::builtin_h_audio_pause_sound, -1, kBuiltinNone},
                {"audio_resume_sound", &Impl::builtin_h_audio_pause_sound, -1, kBuiltinAlias},
                {"audio_pause_all", &Impl::builtin_h_audio_pause_all, -1, kBuiltinNone},
                {"audio_resume_all", &Impl::builtin_h_audio_pause_all, -1, kBuiltinAlias},
                {"audio_is_playing", &Impl::builtin_h_audio_is_playing, -1, kBuiltinNone},
                {"audio_is_paused", &Impl::builtin_h_audio_is_paused, -1, kBuiltinNone},
                {"audio_sound_get_gain", &Impl::builtin_h_audio_sound_get_gain, -1, kBuiltinNone},
                {"audio_sound_gain", &Impl::builtin_h_audio_sound_gain, -1, kBuiltinNone},
                {"audio_sound_pitch", &Impl::builtin_h_audio_sound_pitch, -1, kBuiltinNone},
                {"audio_sound_get_pitch", &Impl::builtin_h_audio_sound_get_pitch, -1, kBuiltinNone},
                {"audio_sound_length", &Impl::builtin_h_audio_sound_length, -1, kBuiltinNone},
                {"audio_sound_get_track_position", &Impl::builtin_h_audio_sound_get_track_position, -1, kBuiltinNone},
                {"audio_sound_set_track_position", &Impl::builtin_h_audio_sound_set_track_position, -1, kBuiltinNone},
                {"sprite_prefetch", &Impl::builtin_h_sprite_prefetch, -1, kBuiltinNone},
                {"texture_prefetch", &Impl::builtin_h_texture_prefetch, -1, kBuiltinNone},
                {"texture_is_ready", &Impl::builtin_h_texture_is_ready, -1, kBuiltinNone},
                {"texture_flush", &Impl::builtin_h_texture_flush, -1, kBuiltinNone},
                {"texturegroup_get_textures", &Impl::builtin_h_texturegroup_get_textures, -1, kBuiltinNone},
                {"sprite_get_texture", &Impl::builtin_h_sprite_get_texture, -1, kBuiltinNone},
                {"sprite_get_uvs", &Impl::builtin_h_sprite_get_uvs, -1, kBuiltinNone},
                {"texture_get_uvs", &Impl::builtin_h_sprite_get_uvs, -1, kBuiltinAlias},
                {"texture_get_texel_width", &Impl::builtin_h_texture_get_texel_width, -1, kBuiltinNone},
                {"texture_get_texel_height", &Impl::builtin_h_texture_get_texel_width, -1, kBuiltinAlias},
                {"texture_get_width", &Impl::builtin_h_texture_get_texel_width, -1, kBuiltinAlias},
                {"texture_get_height", &Impl::builtin_h_texture_get_texel_width, -1, kBuiltinAlias},
                {"gpu_set_texrepeat", &Impl::builtin_h_gpu_set_texrepeat, -1, kBuiltinNone},
                {"gpu_set_tex_repeat", &Impl::builtin_h_gpu_set_texrepeat, -1, kBuiltinAlias},
                {"gpu_set_texrepeat_ext", &Impl::builtin_h_gpu_set_texrepeat, -1, kBuiltinAlias},
                {"gpu_set_tex_repeat_ext", &Impl::builtin_h_gpu_set_texrepeat, -1, kBuiltinAlias},
                {"gpu_get_texrepeat", &Impl::builtin_h_gpu_get_texrepeat, -1, kBuiltinNone},
                {"gpu_get_tex_repeat", &Impl::builtin_h_gpu_get_texrepeat, -1, kBuiltinAlias},
                {"gpu_get_texrepeat_ext", &Impl::builtin_h_gpu_get_texrepeat, -1, kBuiltinAlias},
                {"gpu_get_tex_repeat_ext", &Impl::builtin_h_gpu_get_texrepeat, -1, kBuiltinAlias},
                {"gpu_set_texfilter", &Impl::builtin_h_gpu_set_texfilter, -1, kBuiltinNone},
                {"gpu_set_tex_filter", &Impl::builtin_h_gpu_set_texfilter, -1, kBuiltinAlias},
                {"gpu_set_texfilter_ext", &Impl::builtin_h_gpu_set_texfilter, -1, kBuiltinAlias},
                {"gpu_set_tex_filter_ext", &Impl::builtin_h_gpu_set_texfilter, -1, kBuiltinAlias},
                {"gpu_get_texfilter", &Impl::builtin_h_gpu_get_texfilter, -1, kBuiltinNone},
                {"gpu_get_tex_filter", &Impl::builtin_h_gpu_get_texfilter, -1, kBuiltinAlias},
                {"gpu_get_texfilter_ext", &Impl::builtin_h_gpu_get_texfilter, -1, kBuiltinAlias},
                {"gpu_get_tex_filter_ext", &Impl::builtin_h_gpu_get_texfilter, -1, kBuiltinAlias},
                {"layer_background_create", &Impl::builtin_h_layer_background_create, -1, kBuiltinNone},
                {"layer_background_exists", &Impl::builtin_h_layer_background_exists, -1, kBuiltinNone},
                {"layer_background_destroy", &Impl::builtin_h_layer_background_destroy, -1, kBuiltinNone},
                {"layer_background_get_id", &Impl::builtin_h_layer_background_get_id, -1, kBuiltinNone},
                {"layer_background_get_sprite", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinNone},
                {"layer_background_get_index", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_blend", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_alpha", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_htiled", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_vtiled", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_stretch", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_xscale", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_yscale", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_visible", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_get_speed", &Impl::builtin_h_layer_background_get_sprite, -1, kBuiltinAlias},
                {"layer_background_change", &Impl::builtin_h_layer_background_change, -1, kBuiltinNone},
                {"layer_background_sprite", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_blend", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_alpha", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_htiled", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_vtiled", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_stretch", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_xscale", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_yscale", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_visible", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_index", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_background_speed", &Impl::builtin_h_layer_background_change, -1, kBuiltinAlias},
                {"layer_get_all", &Impl::builtin_h_layer_get_all, -1, kBuiltinNone},
                {"layer_get_id", &Impl::builtin_h_layer_get_id, -1, kBuiltinNone},
                {"layer_exists", &Impl::builtin_h_layer_exists, -1, kBuiltinNone},
                {"layer_set_visible", &Impl::builtin_h_layer_set_visible, -1, kBuiltinNone},
                {"layer_get_visible", &Impl::builtin_h_layer_get_visible, -1, kBuiltinNone},
                {"layer_get_name", &Impl::builtin_h_layer_get_name, -1, kBuiltinNone},
                {"layer_get_depth", &Impl::builtin_h_layer_get_depth, -1, kBuiltinNone},
                {"layer_depth", &Impl::builtin_h_layer_depth, -1, kBuiltinNone},
                {"layer_x", &Impl::builtin_h_layer_x, -1, kBuiltinNone},
                {"layer_y", &Impl::builtin_h_layer_x, -1, kBuiltinAlias},
                {"layer_hspeed", &Impl::builtin_h_layer_hspeed, -1, kBuiltinNone},
                {"layer_vspeed", &Impl::builtin_h_layer_hspeed, -1, kBuiltinAlias},
                {"layer_get_x", &Impl::builtin_h_layer_get_x, -1, kBuiltinNone},
                {"layer_get_y", &Impl::builtin_h_layer_get_x, -1, kBuiltinAlias},
                {"layer_get_hspeed", &Impl::builtin_h_layer_get_x, -1, kBuiltinAlias},
                {"layer_get_vspeed", &Impl::builtin_h_layer_get_x, -1, kBuiltinAlias},
                {"layer_force_draw_depth", &Impl::builtin_h_layer_force_draw_depth, -1, kBuiltinNone},
                {"layer_is_draw_depth_forced", &Impl::builtin_h_layer_is_draw_depth_forced, -1, kBuiltinNone},
                {"layer_get_forced_depth", &Impl::builtin_h_layer_get_forced_depth, -1, kBuiltinNone},
                {"layer_destroy", &Impl::builtin_h_layer_destroy, -1, kBuiltinNone},
                {"layer_shader", &Impl::builtin_h_layer_shader, -1, kBuiltinNone},
                {"layer_script_begin", &Impl::builtin_h_layer_script_begin, -1, kBuiltinNone},
                {"layer_script_end", &Impl::builtin_h_layer_script_begin, -1, kBuiltinAlias},
                {"layer_get_id_at_depth", &Impl::builtin_h_layer_get_id_at_depth, -1, kBuiltinNone},
                {"layer_create", &Impl::builtin_h_layer_create, -1, kBuiltinNone},
                {"layer_tilemap_get_id", &Impl::builtin_h_layer_tilemap_get_id, -1, kBuiltinNone},
                {"layer_tilemap_exists", &Impl::builtin_h_layer_tilemap_exists, -1, kBuiltinNone},
                {"draw_tile", &Impl::builtin_h_draw_tile, -1, kBuiltinNone},
                {"draw_tilemap", &Impl::builtin_h_draw_tilemap, -1, kBuiltinNone},
                {"tilemap_set", &Impl::builtin_h_tilemap_set, -1, kBuiltinNone},
                {"tilemap_set_at_pixel", &Impl::builtin_h_tilemap_set, -1, kBuiltinAlias},
                {"tilemap_clear", &Impl::builtin_h_tilemap_clear, -1, kBuiltinNone},
                {"tilemap_set_width", &Impl::builtin_h_tilemap_clear, -1, kBuiltinAlias},
                {"tilemap_set_height", &Impl::builtin_h_tilemap_clear, -1, kBuiltinAlias},
                {"tilemap_tileset", &Impl::builtin_h_tilemap_clear, -1, kBuiltinAlias},
                {"tilemap_get_frame", &Impl::builtin_h_tilemap_get_frame, -1, kBuiltinNone},
                {"tilemap_get", &Impl::builtin_h_tilemap_get, -1, kBuiltinNone},
                {"tilemap_get_at_pixel", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_get_tileset", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_get_width", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_get_height", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_get_tile_width", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_get_tile_height", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_get_x", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_get_y", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_x", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"tilemap_y", &Impl::builtin_h_tilemap_get, -1, kBuiltinAlias},
                {"layer_get_all_elements", &Impl::builtin_h_layer_get_all_elements, -1, kBuiltinNone},
                {"layer_get_element_type", &Impl::builtin_h_layer_get_element_type, -1, kBuiltinNone},
                {"layer_instance_get_instance", &Impl::builtin_h_layer_instance_get_instance, -1, kBuiltinNone},
                {"layer_get_element_layer", &Impl::builtin_h_layer_get_element_layer, -1, kBuiltinNone},
                {"layer_tile_get_x", &Impl::builtin_h_layer_tile_get_x, -1, kBuiltinNone},
                {"layer_tile_get_y", &Impl::builtin_h_layer_tile_get_x, -1, kBuiltinAlias},
                {"layer_tile_x", &Impl::builtin_h_layer_tile_x, -1, kBuiltinNone},
                {"layer_tile_y", &Impl::builtin_h_layer_tile_x, -1, kBuiltinAlias},
                {"layer_tile_alpha", &Impl::builtin_h_layer_tile_x, -1, kBuiltinAlias},
                {"layer_tile_visible", &Impl::builtin_h_layer_tile_x, -1, kBuiltinAlias},
                {"layer_sprite_get_id", &Impl::builtin_h_layer_sprite_get_id, -1, kBuiltinNone},
                {"layer_sprite_exists", &Impl::builtin_h_layer_sprite_exists, -1, kBuiltinNone},
                {"layer_sprite_destroy", &Impl::builtin_h_layer_sprite_destroy, -1, kBuiltinNone},
                {"layer_sprite_get_x", &Impl::builtin_h_layer_sprite_get_x, -1, kBuiltinNone},
                {"layer_sprite_get_y", &Impl::builtin_h_layer_sprite_get_x, -1, kBuiltinAlias},
                {"layer_sprite_get_xscale", &Impl::builtin_h_layer_sprite_get_xscale, -1, kBuiltinNone},
                {"layer_sprite_get_yscale", &Impl::builtin_h_layer_sprite_get_xscale, -1, kBuiltinAlias},
                {"layer_sprite_get_angle", &Impl::builtin_h_layer_sprite_get_xscale, -1, kBuiltinAlias},
                {"layer_sprite_get_speed", &Impl::builtin_h_layer_sprite_get_xscale, -1, kBuiltinAlias},
                {"layer_sprite_get_index", &Impl::builtin_h_layer_sprite_get_xscale, -1, kBuiltinAlias},
                {"layer_sprite_get_alpha", &Impl::builtin_h_layer_sprite_get_xscale, -1, kBuiltinAlias},
                {"layer_sprite_get_blend", &Impl::builtin_h_layer_sprite_get_xscale, -1, kBuiltinAlias},
                {"layer_sprite_get_sprite", &Impl::builtin_h_layer_sprite_get_sprite, -1, kBuiltinNone},
                {"layer_sprite_change", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinNone},
                {"layer_sprite_index", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_speed", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_x", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_y", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_xscale", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_yscale", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_angle", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_alpha", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_blend", &Impl::builtin_h_layer_sprite_change, -1, kBuiltinAlias},
                {"layer_sprite_create", &Impl::builtin_h_layer_sprite_create, -1, kBuiltinNone},
                {"layer_element_move", &Impl::builtin_h_layer_element_move, -1, kBuiltinNone},
                {"sprite_get_number", &Impl::builtin_h_sprite_get_number, -1, kBuiltinNone},
                {"sprite_duplicate", &Impl::builtin_h_sprite_duplicate, -1, kBuiltinNone},
                {"sprite_get_info", &Impl::builtin_h_sprite_get_info, -1, kBuiltinNone},
                {"sprite_get_speed_type", &Impl::builtin_h_sprite_get_speed_type, -1, kBuiltinNone},
                {"sprite_exists", &Impl::builtin_h_sprite_exists, -1, kBuiltinNone},
                {"sprite_get_name", &Impl::builtin_h_sprite_get_name, -1, kBuiltinNone},
                {"sprite_set_offset", &Impl::builtin_h_sprite_set_offset, -1, kBuiltinNone},
                {"sprite_create_from_surface", &Impl::builtin_h_sprite_create_from_surface, -1, kBuiltinNone},
                {"sprite_delete", &Impl::builtin_h_sprite_delete, -1, kBuiltinNone},
                {"sprite_replace", &Impl::builtin_h_sprite_replace, -1, kBuiltinNone},
                {"sprite_collision_mask", &Impl::builtin_h_sprite_collision_mask, -1, kBuiltinNone},
                {"background_get_width", &Impl::builtin_h_background_get_width, -1, kBuiltinNone},
                {"background_get_height", &Impl::builtin_h_background_get_width, -1, kBuiltinAlias},
                {"sprite_get_width", &Impl::builtin_h_sprite_get_width, -1, kBuiltinNone},
                {"sprite_get_height", &Impl::builtin_h_sprite_get_width, -1, kBuiltinAlias},
                {"sprite_get_xoffset", &Impl::builtin_h_sprite_get_width, -1, kBuiltinAlias},
                {"sprite_get_yoffset", &Impl::builtin_h_sprite_get_width, -1, kBuiltinAlias},
                {"sprite_set_bbox", &Impl::builtin_h_sprite_set_bbox, -1, kBuiltinNone},
                {"sprite_set_bbox_mode", &Impl::builtin_h_sprite_set_bbox_mode, -1, kBuiltinNone},
                {"sprite_get_bbox_mode", &Impl::builtin_h_sprite_get_bbox_mode, -1, kBuiltinNone},
                {"sprite_get_bbox_left", &Impl::builtin_h_sprite_get_bbox_left, -1, kBuiltinNone},
                {"sprite_get_bbox_right", &Impl::builtin_h_sprite_get_bbox_left, -1, kBuiltinAlias},
                {"sprite_get_bbox_top", &Impl::builtin_h_sprite_get_bbox_left, -1, kBuiltinAlias},
                {"sprite_get_bbox_bottom", &Impl::builtin_h_sprite_get_bbox_left, -1, kBuiltinAlias},
                {"draw_get_color", &Impl::builtin_h_draw_get_color, -1, kBuiltinNone},
                {"draw_get_alpha", &Impl::builtin_h_draw_get_alpha, -1, kBuiltinNone},
                {"font_add_sprite_ext", &Impl::builtin_h_font_add_sprite_ext, -1, kBuiltinNone},
                {"draw_get_font", &Impl::builtin_h_draw_get_font, -1, kBuiltinNone},
                {"draw_set_halign", &Impl::builtin_h_draw_set_halign, -1, kBuiltinNone},
                {"draw_get_halign", &Impl::builtin_h_draw_get_halign, -1, kBuiltinNone},
                {"matrix_build_identity", &Impl::builtin_h_matrix_build_identity, -1, kBuiltinNone},
                {"matrix_get", &Impl::builtin_h_matrix_get, -1, kBuiltinNone},
                {"matrix_set", &Impl::builtin_h_matrix_get, -1, kBuiltinAlias},
                {"matrix_multiply", &Impl::builtin_h_matrix_multiply, -1, kBuiltinNone},
                {"matrix_build_lookat", &Impl::builtin_h_matrix_build_lookat, -1, kBuiltinNone},
                {"matrix_build_projection_ortho", &Impl::builtin_h_matrix_build_lookat, -1, kBuiltinAlias},
                {"matrix_build_projection_perspective", &Impl::builtin_h_matrix_build_lookat, -1, kBuiltinAlias},
                {"matrix_build_projection_perspective_fov", &Impl::builtin_h_matrix_build_lookat, -1, kBuiltinAlias},
                {"camera_create", &Impl::builtin_h_camera_create, -1, kBuiltinNone},
                {"camera_create_view", &Impl::builtin_h_camera_create, -1, kBuiltinAlias},
                {"camera_destroy", &Impl::builtin_h_camera_destroy, -1, kBuiltinNone},
                {"camera_get_active", &Impl::builtin_h_camera_get_active, -1, kBuiltinNone},
                {"camera_get_default", &Impl::builtin_h_camera_get_default, -1, kBuiltinNone},
                {"camera_set_default", &Impl::builtin_h_camera_set_default, -1, kBuiltinNone},
                {"room_get_camera", &Impl::builtin_h_room_get_camera, -1, kBuiltinNone},
                {"camera_set_view_mat", &Impl::builtin_h_camera_set_view_mat, -1, kBuiltinNone},
                {"camera_set_proj_mat", &Impl::builtin_h_camera_set_view_mat, -1, kBuiltinAlias},
                {"camera_get_view_mat", &Impl::builtin_h_camera_get_view_mat, -1, kBuiltinNone},
                {"camera_get_proj_mat", &Impl::builtin_h_camera_get_view_mat, -1, kBuiltinAlias},
                {"camera_apply", &Impl::builtin_h_camera_apply, -1, kBuiltinNone},
                {"view_get_camera", &Impl::builtin_h_view_get_camera, -1, kBuiltinNone},
                {"view_set_camera", &Impl::builtin_h_view_set_camera, -1, kBuiltinNone},
                {"camera_get_view_x", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinNone},
                {"camera_get_view_y", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_get_view_width", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_get_view_height", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_get_view_angle", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_get_view_target", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_get_view_border_x", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_get_view_border_y", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_get_view_speed_x", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_get_view_speed_y", &Impl::builtin_h_camera_get_view_x, -1, kBuiltinAlias},
                {"camera_set_view_pos", &Impl::builtin_h_camera_set_view_pos, -1, kBuiltinNone},
                {"camera_set_view_size", &Impl::builtin_h_camera_set_view_pos, -1, kBuiltinAlias},
                {"camera_set_view_angle", &Impl::builtin_h_camera_set_view_pos, -1, kBuiltinAlias},
                {"camera_set_view_target", &Impl::builtin_h_camera_set_view_pos, -1, kBuiltinAlias},
                {"camera_set_view_border", &Impl::builtin_h_camera_set_view_pos, -1, kBuiltinAlias},
                {"camera_set_view_speed", &Impl::builtin_h_camera_set_view_pos, -1, kBuiltinAlias},
                {"view_get_visible", &Impl::builtin_h_view_get_visible, -1, kBuiltinNone},
                {"view_get_xport", &Impl::builtin_h_view_get_visible, -1, kBuiltinAlias},
                {"view_get_yport", &Impl::builtin_h_view_get_visible, -1, kBuiltinAlias},
                {"view_get_wport", &Impl::builtin_h_view_get_visible, -1, kBuiltinAlias},
                {"view_get_hport", &Impl::builtin_h_view_get_visible, -1, kBuiltinAlias},
                {"view_get_surface_id", &Impl::builtin_h_view_get_visible, -1, kBuiltinAlias},
                {"view_set_visible", &Impl::builtin_h_view_set_visible, -1, kBuiltinNone},
                {"view_set_xport", &Impl::builtin_h_view_set_visible, -1, kBuiltinAlias},
                {"view_set_yport", &Impl::builtin_h_view_set_visible, -1, kBuiltinAlias},
                {"view_set_wport", &Impl::builtin_h_view_set_visible, -1, kBuiltinAlias},
                {"view_set_hport", &Impl::builtin_h_view_set_visible, -1, kBuiltinAlias},
                {"view_set_surface_id", &Impl::builtin_h_view_set_visible, -1, kBuiltinAlias},
                {"draw_set_valign", &Impl::builtin_h_draw_set_valign, -1, kBuiltinNone},
                {"draw_get_valign", &Impl::builtin_h_draw_get_valign, -1, kBuiltinNone},
                {"draw_text_ext", &Impl::builtin_h_draw_text_ext, -1, kBuiltinNone},
                {"draw_text_ext_color", &Impl::builtin_h_draw_text_ext, -1, kBuiltinAlias},
                {"draw_text_ext_colour", &Impl::builtin_h_draw_text_ext, -1, kBuiltinAlias},
                {"draw_text_ext_transformed", &Impl::builtin_h_draw_text_ext, -1, kBuiltinAlias},
                {"draw_text_ext_transformed_color", &Impl::builtin_h_draw_text_ext, -1, kBuiltinAlias},
                {"draw_text_ext_transformed_colour", &Impl::builtin_h_draw_text_ext, -1, kBuiltinAlias},
                {"video_open", &Impl::builtin_h_video_open, -1, kBuiltinNone},
                {"video_close", &Impl::builtin_h_video_close, -1, kBuiltinNone},
                {"video_enable_loop", &Impl::builtin_h_video_enable_loop, -1, kBuiltinNone},
                {"video_pause", &Impl::builtin_h_video_pause, -1, kBuiltinNone},
                {"video_resume", &Impl::builtin_h_video_resume, -1, kBuiltinNone},
                {"video_set_volume", &Impl::builtin_h_video_set_volume, -1, kBuiltinNone},
                {"video_get_volume", &Impl::builtin_h_video_get_volume, -1, kBuiltinNone},
                {"video_get_duration", &Impl::builtin_h_video_get_duration, -1, kBuiltinNone},
                {"video_get_position", &Impl::builtin_h_video_get_position, -1, kBuiltinNone},
                {"video_get_status", &Impl::builtin_h_video_get_status, -1, kBuiltinNone},
                {"video_get_format", &Impl::builtin_h_video_get_format, -1, kBuiltinNone},
                {"video_draw", &Impl::builtin_h_video_draw, -1, kBuiltinNone},
                {"surface_depth_disable", &Impl::builtin_h_surface_depth_disable, -1, kBuiltinNone},
                {"surface_get_depth_disable", &Impl::builtin_h_surface_get_depth_disable, -1, kBuiltinNone},
                {"surface_has_depth", &Impl::builtin_h_surface_has_depth, -1, kBuiltinNone},
                {"surface_create", &Impl::builtin_h_surface_create, -1, kBuiltinNone},
                {"surface_resize", &Impl::builtin_h_surface_resize, -1, kBuiltinNone},
                {"surface_exists", &Impl::builtin_h_surface_exists, -1, kBuiltinNone},
                {"surface_get_texture", &Impl::builtin_h_surface_get_texture, -1, kBuiltinNone},
                {"surface_get_width", &Impl::builtin_h_surface_get_width, -1, kBuiltinNone},
                {"surface_get_height", &Impl::builtin_h_surface_get_width, -1, kBuiltinAlias},
                {"surface_getpixel", &Impl::builtin_h_surface_getpixel, -1, kBuiltinNone},
                {"surface_getpixel_ext", &Impl::builtin_h_surface_getpixel, -1, kBuiltinAlias},
                {"surface_set_target", &Impl::builtin_h_surface_set_target, -1, kBuiltinNone},
                {"surface_reset_target", &Impl::builtin_h_surface_reset_target, -1, kBuiltinNone},
                {"surface_free", &Impl::builtin_h_surface_free, -1, kBuiltinNone},
                {"draw_surface_part_ext", &Impl::builtin_h_draw_surface_part_ext, -1, kBuiltinNone},
                {"draw_surface", &Impl::builtin_h_draw_surface, -1, kBuiltinNone},
                {"draw_surface_ext", &Impl::builtin_h_draw_surface, -1, kBuiltinAlias},
                {"draw_surface_stretched", &Impl::builtin_h_draw_surface, -1, kBuiltinAlias},
                {"draw_surface_tiled", &Impl::builtin_h_draw_surface_tiled, -1, kBuiltinNone},
                {"draw_surface_tiled_ext", &Impl::builtin_h_draw_surface_tiled, -1, kBuiltinAlias},
                {"surface_copy", &Impl::builtin_h_surface_copy, -1, kBuiltinNone},
                {"surface_copy_part", &Impl::builtin_h_surface_copy, -1, kBuiltinAlias},
                {"draw_circle", &Impl::builtin_h_draw_circle, -1, kBuiltinNone},
                {"draw_circle_color", &Impl::builtin_h_draw_circle, -1, kBuiltinAlias},
                {"draw_circle_colour", &Impl::builtin_h_draw_circle, -1, kBuiltinAlias},
                {"draw_line", &Impl::builtin_h_draw_line, -1, kBuiltinNone},
                {"draw_line_width", &Impl::builtin_h_draw_line, -1, kBuiltinAlias},
                {"draw_line_color", &Impl::builtin_h_draw_line, -1, kBuiltinAlias},
                {"draw_line_width_color", &Impl::builtin_h_draw_line, -1, kBuiltinAlias},
                {"draw_line_colour", &Impl::builtin_h_draw_line, -1, kBuiltinAlias},
                {"draw_line_width_colour", &Impl::builtin_h_draw_line, -1, kBuiltinAlias},
                {"draw_triangle", &Impl::builtin_h_draw_triangle, -1, kBuiltinNone},
                {"draw_triangle_color", &Impl::builtin_h_draw_triangle, -1, kBuiltinAlias},
                {"draw_triangle_colour", &Impl::builtin_h_draw_triangle, -1, kBuiltinAlias},
                {"draw_ellipse", &Impl::builtin_h_draw_ellipse, -1, kBuiltinNone},
                {"draw_ellipse_color", &Impl::builtin_h_draw_ellipse, -1, kBuiltinAlias},
                {"draw_ellipse_colour", &Impl::builtin_h_draw_ellipse, -1, kBuiltinAlias},
                {"draw_roundrect", &Impl::builtin_h_draw_roundrect, -1, kBuiltinNone},
                {"draw_roundrect_color", &Impl::builtin_h_draw_roundrect, -1, kBuiltinAlias},
                {"draw_roundrect_colour", &Impl::builtin_h_draw_roundrect, -1, kBuiltinAlias},
                {"draw_roundrect_ext", &Impl::builtin_h_draw_roundrect, -1, kBuiltinAlias},
                {"draw_roundrect_color_ext", &Impl::builtin_h_draw_roundrect, -1, kBuiltinAlias},
                {"draw_roundrect_colour_ext", &Impl::builtin_h_draw_roundrect, -1, kBuiltinAlias},
                {"draw_healthbar", &Impl::builtin_h_draw_healthbar, -1, kBuiltinNone},
                {"draw_primitive_begin", &Impl::builtin_h_draw_primitive_begin, -1, kBuiltinNone},
                {"draw_primitive_begin_texture", &Impl::builtin_h_draw_primitive_begin, -1, kBuiltinAlias},
                {"draw_vertex", &Impl::builtin_h_draw_vertex, -1, kBuiltinNone},
                {"draw_vertex_color", &Impl::builtin_h_draw_vertex, -1, kBuiltinAlias},
                {"draw_vertex_colour", &Impl::builtin_h_draw_vertex, -1, kBuiltinAlias},
                {"draw_vertex_texture", &Impl::builtin_h_draw_vertex, -1, kBuiltinAlias},
                {"draw_vertex_texture_color", &Impl::builtin_h_draw_vertex, -1, kBuiltinAlias},
                {"draw_vertex_texture_colour", &Impl::builtin_h_draw_vertex, -1, kBuiltinAlias},
                {"draw_primitive_end", &Impl::builtin_h_draw_primitive_end, -1, kBuiltinNone},
                {"draw_point", &Impl::builtin_h_draw_point, -1, kBuiltinNone},
                {"draw_point_color", &Impl::builtin_h_draw_point, -1, kBuiltinAlias},
                {"draw_point_colour", &Impl::builtin_h_draw_point, -1, kBuiltinAlias},
                {"draw_arrow", &Impl::builtin_h_draw_arrow, -1, kBuiltinNone},
                {"draw_path", &Impl::builtin_h_draw_path, -1, kBuiltinNone},
                {"gpu_set_colorwriteenable", &Impl::builtin_h_gpu_set_colorwriteenable, -1, kBuiltinNone},
                {"gpu_set_colourwriteenable", &Impl::builtin_h_gpu_set_colorwriteenable, -1, kBuiltinAlias},
                {"gpu_get_colorwriteenable", &Impl::builtin_h_gpu_get_colorwriteenable, -1, kBuiltinNone},
                {"gpu_get_colourwriteenable", &Impl::builtin_h_gpu_get_colorwriteenable, -1, kBuiltinAlias},
                {"gpu_set_blendenable", &Impl::builtin_h_gpu_set_blendenable, -1, kBuiltinNone},
                {"draw_enable_alphablend", &Impl::builtin_h_gpu_set_blendenable, -1, kBuiltinAlias},
                {"gpu_get_blendenable", &Impl::builtin_h_gpu_get_blendenable, -1, kBuiltinNone},
                {"gpu_set_alphatestenable", &Impl::builtin_h_gpu_set_alphatestenable, -1, kBuiltinNone},
                {"gpu_get_alphatestenable", &Impl::builtin_h_gpu_get_alphatestenable, -1, kBuiltinNone},
                {"gpu_set_alphatestref", &Impl::builtin_h_gpu_set_alphatestref, -1, kBuiltinNone},
                {"gpu_get_alphatestref", &Impl::builtin_h_gpu_get_alphatestref, -1, kBuiltinNone},
                {"gpu_get_blendmode_ext", &Impl::builtin_h_gpu_get_blendmode_ext, -1, kBuiltinNone},
                {"gpu_get_blendmode_ext_sepalpha", &Impl::builtin_h_gpu_get_blendmode_ext, -1, kBuiltinAlias},
                {"gpu_get_blendmode", &Impl::builtin_h_gpu_get_blendmode, -1, kBuiltinNone},
                {"gpu_get_blendequation", &Impl::builtin_h_gpu_get_blendequation, -1, kBuiltinNone},
                {"gpu_get_blendequation_sepalpha", &Impl::builtin_h_gpu_get_blendequation_sepalpha, -1, kBuiltinNone},
                {"gpu_set_blendmode", &Impl::builtin_h_gpu_set_blendmode, -1, kBuiltinNone},
                {"draw_set_blend_mode", &Impl::builtin_h_gpu_set_blendmode, -1, kBuiltinAlias},
                {"gpu_set_blendequation", &Impl::builtin_h_gpu_set_blendequation, -1, kBuiltinNone},
                {"gpu_set_blendequation_sepalpha", &Impl::builtin_h_gpu_set_blendequation, -1, kBuiltinAlias},
                {"gpu_set_blendmode_ext", &Impl::builtin_h_gpu_set_blendmode_ext, -1, kBuiltinNone},
                {"gpu_set_blendmode_ext_sepalpha", &Impl::builtin_h_gpu_set_blendmode_ext, -1, kBuiltinAlias},
                {"draw_set_blend_mode_ext", &Impl::builtin_h_gpu_set_blendmode_ext, -1, kBuiltinAlias},
                {"gpu_set_fog", &Impl::builtin_h_gpu_set_fog, -1, kBuiltinNone},
                {"gpu_set_ztestenable", &Impl::builtin_h_gpu_set_fog, -1, kBuiltinAlias},
                {"gpu_set_zwriteenable", &Impl::builtin_h_gpu_set_fog, -1, kBuiltinAlias},
                {"gpu_set_cullmode", &Impl::builtin_h_gpu_set_fog, -1, kBuiltinAlias},
                {"draw_set_circle_precision", &Impl::builtin_h_gpu_set_fog, -1, kBuiltinAlias},
                {"draw_clear_alpha", &Impl::builtin_h_draw_clear_alpha, -1, kBuiltinNone},
                {"draw_clear", &Impl::builtin_h_draw_clear, -1, kBuiltinNone},
                {"draw_background", &Impl::builtin_h_draw_background, -1, kBuiltinNone},
                {"draw_background_stretched", &Impl::builtin_h_draw_background_stretched, -1, kBuiltinNone},
                {"draw_background_part_ext", &Impl::builtin_h_draw_background_part_ext, -1, kBuiltinNone},
                {"draw_sprite_tiled", &Impl::builtin_h_draw_sprite_tiled, -1, kBuiltinNone},
                {"draw_sprite_tiled_ext", &Impl::builtin_h_draw_sprite_tiled, -1, kBuiltinAlias},
                {"draw_sprite_pos", &Impl::builtin_h_draw_sprite_pos, -1, kBuiltinNone},
                {"draw_sprite_stretched", &Impl::builtin_h_draw_sprite_stretched, -1, kBuiltinNone},
                {"draw_sprite_stretched_ext", &Impl::builtin_h_draw_sprite_stretched_ext, -1, kBuiltinNone},
                {"draw_getpixel", &Impl::builtin_h_draw_getpixel, -1, kBuiltinNone},
                {"draw_sprite_part", &Impl::builtin_h_draw_sprite_part, -1, kBuiltinNone},
                {"draw_sprite_part_ext", &Impl::builtin_h_draw_sprite_part_ext, -1, kBuiltinNone},
                {"draw_sprite_general", &Impl::builtin_h_draw_sprite_general, -1, kBuiltinNone},
                {"collision_line", &Impl::builtin_h_collision_line, -1, kBuiltinNone},
                {"collision_point", &Impl::builtin_h_collision_point, -1, kBuiltinNone},
                {"collision_rectangle", &Impl::builtin_h_collision_point, -1, kBuiltinAlias},
                {"place_free", &Impl::builtin_h_place_free, -1, kBuiltinNone},
                {"place_meeting", &Impl::builtin_h_place_meeting, -1, kBuiltinNone},
                {"instance_place", &Impl::builtin_h_place_meeting, -1, kBuiltinAlias},
                {"move_bounce_all", &Impl::builtin_h_move_bounce_all, -1, kBuiltinNone},
                {"keyboard_clear", &Impl::builtin_h_keyboard_clear, -1, kBuiltinNone},
                {"action_move", &Impl::builtin_h_action_move, -1, kBuiltinNone},
                {"action_move_point", &Impl::builtin_h_action_move_point, -1, kBuiltinNone},
                {"action_set_motion", &Impl::builtin_h_action_set_motion, -1, kBuiltinNone},
                {"action_set_alarm", &Impl::builtin_h_action_set_alarm, -1, kBuiltinNone},
                {"action_set_friction", &Impl::builtin_h_action_set_friction, -1, kBuiltinNone},
                {"action_set_gravity", &Impl::builtin_h_action_set_gravity, -1, kBuiltinNone},
                {"action_set_hspeed", &Impl::builtin_h_action_set_hspeed, -1, kBuiltinNone},
                {"action_set_vspeed", &Impl::builtin_h_action_set_hspeed, -1, kBuiltinAlias},
                {"action_set_relative", &Impl::builtin_h_action_set_relative, -1, kBuiltinNone},
                {"mp_grid_create", &Impl::builtin_h_mp_grid_create, -1, kBuiltinNone},
                {"mp_grid_draw", &Impl::builtin_h_mp_grid_draw, -1, kBuiltinNone},
                {"mp_grid_destroy", &Impl::builtin_h_mp_grid_destroy, -1, kBuiltinNone},
                {"mp_grid_clear_all", &Impl::builtin_h_mp_grid_destroy, -1, kBuiltinAlias},
                {"mp_grid_add_cell", &Impl::builtin_h_mp_grid_destroy, -1, kBuiltinAlias},
                {"mp_grid_clear_cell", &Impl::builtin_h_mp_grid_destroy, -1, kBuiltinAlias},
                {"mp_grid_add_rectangle", &Impl::builtin_h_mp_grid_destroy, -1, kBuiltinAlias},
                {"mp_grid_clear_rectangle", &Impl::builtin_h_mp_grid_destroy, -1, kBuiltinAlias},
                {"mp_grid_add_instances", &Impl::builtin_h_mp_grid_destroy, -1, kBuiltinAlias},
                {"mp_grid_path", &Impl::builtin_h_mp_grid_path, -1, kBuiltinNone},
                {"path_add", &Impl::builtin_h_path_add, -1, kBuiltinNone},
                {"path_exists", &Impl::builtin_h_path_exists, -1, kBuiltinNone},
                {"path_delete", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_clear_points", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_add_point", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_set_closed", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_set_kind", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_set_precision", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_get_x", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_get_y", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_get_speed", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_get_length", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_get_number", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_get_point_x", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_get_point_y", &Impl::builtin_h_path_exists, -1, kBuiltinAlias},
                {"path_end", &Impl::builtin_h_path_end, -1, kBuiltinNone},
                {"path_start", &Impl::builtin_h_path_start, -1, kBuiltinNone},
                {"motion_set", &Impl::builtin_h_motion_set, -1, kBuiltinNone},
                {"motion_add", &Impl::builtin_h_motion_set, -1, kBuiltinAlias},
                {"move_towards_point", &Impl::builtin_h_move_towards_point, -1, kBuiltinNone},
                {"distance_to_point", &Impl::builtin_h_distance_to_point, -1, kBuiltinNone},
                {"point_distance", &Impl::builtin_h_point_distance, -1, kBuiltinNone},
                {"point_distance_3d", &Impl::builtin_h_point_distance_3d, -1, kBuiltinNone},
                {"dot_product", &Impl::builtin_h_dot_product, -1, kBuiltinNone},
                {"dot_product_3d", &Impl::builtin_h_dot_product_3d, -1, kBuiltinNone},
                {"point_direction", &Impl::builtin_h_point_direction, -1, kBuiltinNone},
                {"lengthdir_x", &Impl::builtin_h_lengthdir_x, -1, kBuiltinNone},
                {"lengthdir_y", &Impl::builtin_h_lengthdir_y, -1, kBuiltinNone},
                {"degtorad", &Impl::builtin_h_degtorad, -1, kBuiltinNone},
                {"darctan2", &Impl::builtin_h_darctan2, -1, kBuiltinNone},
                {"arctan2", &Impl::builtin_h_arctan2, -1, kBuiltinNone},
                {"tan", &Impl::builtin_h_tan, -1, kBuiltinNone},
                {"log2", &Impl::builtin_h_log2, -1, kBuiltinNone},
                {"make_color_rgb", &Impl::builtin_h_make_color_rgb, -1, kBuiltinNone},
                {"make_colour_rgb", &Impl::builtin_h_make_color_rgb, -1, kBuiltinAlias},
                {"make_color_hsv", &Impl::builtin_h_make_color_hsv, -1, kBuiltinNone},
                {"make_colour_hsv", &Impl::builtin_h_make_color_hsv, -1, kBuiltinAlias},
                {"merge_color", &Impl::builtin_h_merge_color, -1, kBuiltinNone},
                {"merge_colour", &Impl::builtin_h_merge_color, -1, kBuiltinAlias},
                {"color_get_red", &Impl::builtin_h_color_get_red, -1, kBuiltinNone},
                {"colour_get_red", &Impl::builtin_h_color_get_red, -1, kBuiltinAlias},
                {"color_get_green", &Impl::builtin_h_color_get_red, -1, kBuiltinAlias},
                {"colour_get_green", &Impl::builtin_h_color_get_red, -1, kBuiltinAlias},
                {"color_get_blue", &Impl::builtin_h_color_get_red, -1, kBuiltinAlias},
                {"colour_get_blue", &Impl::builtin_h_color_get_red, -1, kBuiltinAlias},
                {"color_get_hue", &Impl::builtin_h_color_get_hue, -1, kBuiltinNone},
                {"color_get_saturation", &Impl::builtin_h_color_get_hue, -1, kBuiltinAlias},
                {"color_get_value", &Impl::builtin_h_color_get_hue, -1, kBuiltinAlias},
                {"point_in_rectangle", &Impl::builtin_h_point_in_rectangle, -1, kBuiltinNone},
                {"rectangle_in_rectangle", &Impl::builtin_h_rectangle_in_rectangle, -1, kBuiltinNone},
                {"instance_nearest", &Impl::builtin_h_instance_nearest, -1, kBuiltinNone},
                {"position_meeting", &Impl::builtin_h_position_meeting, -1, kBuiltinNone},
                {"instance_position", &Impl::builtin_h_instance_position, -1, kBuiltinNone},
                {"instance_place_list", &Impl::builtin_h_instance_place_list, -1, kBuiltinNone},
                {"collision_rectangle_list", &Impl::builtin_h_collision_rectangle_list, -1, kBuiltinNone},
                {"collision_line_list", &Impl::builtin_h_collision_line_list, -1, kBuiltinNone},
                {"collision_circle_list", &Impl::builtin_h_collision_line_list, -1, kBuiltinAlias},
                {"distance_to_object", &Impl::builtin_h_distance_to_object, -1, kBuiltinNone},
                {"collision_circle", &Impl::builtin_h_collision_circle, -1, kBuiltinNone},
                {"collision_ellipse", &Impl::builtin_h_collision_ellipse, -1, kBuiltinNone},
                {"move_snap", &Impl::builtin_h_move_snap, -1, kBuiltinNone},
                {"instance_exists", &Impl::builtin_h_instance_exists, -1, kBuiltinNone},
                {"event_inherited", &Impl::builtin_h_event_inherited, -1, kBuiltinNone},
                {"event_perform", &Impl::builtin_h_event_perform, -1, kBuiltinNone},
                {"event_user", &Impl::builtin_h_event_user, -1, kBuiltinNone},
                {"action_move_to", &Impl::builtin_h_action_move_to, -1, kBuiltinNone},
                {"instance_number", &Impl::builtin_h_instance_number, -1, kBuiltinNone},
                {"instance_find", &Impl::builtin_h_instance_find, -1, kBuiltinNone},
                {"instance_id_get", &Impl::builtin_h_instance_id_get, -1, kBuiltinNone},
                {"instance_create", &Impl::builtin_h_instance_create, -1, kBuiltinNone},
                {"alarm_set", &Impl::builtin_h_alarm_set, -1, kBuiltinNone},
                {"instance_create_layer", &Impl::builtin_h_instance_create_layer, -1, kBuiltinNone},
                {"instance_create_depth", &Impl::builtin_h_instance_create_depth, -1, kBuiltinNone},
                {"instance_copy", &Impl::builtin_h_instance_copy, -1, kBuiltinNone},
                {"instance_change", &Impl::builtin_h_instance_change, -1, kBuiltinNone},
                {"instance_destroy", &Impl::builtin_h_instance_destroy, -1, kBuiltinNone},
                {"action_kill_object", &Impl::builtin_h_instance_destroy, -1, kBuiltinAlias},
                {"instance_deactivate_layer", &Impl::builtin_h_instance_deactivate_layer, -1, kBuiltinNone},
                {"instance_activate_layer", &Impl::builtin_h_instance_deactivate_layer, -1, kBuiltinAlias},
                {"instance_deactivate_all", &Impl::builtin_h_instance_deactivate_all, -1, kBuiltinNone},
                {"instance_activate_all", &Impl::builtin_h_instance_deactivate_all, -1, kBuiltinAlias},
                {"instance_activate_object", &Impl::builtin_h_instance_activate_object, -1, kBuiltinNone},
                {"instance_deactivate_object", &Impl::builtin_h_instance_deactivate_object, -1, kBuiltinNone},
                {"room_set_persistent", &Impl::builtin_h_room_set_persistent, -1, kBuiltinNone},
                {"room_get_name", &Impl::builtin_h_room_get_name, -1, kBuiltinNone},
                {"room_goto", &Impl::builtin_h_room_goto, -1, kBuiltinNone},
                {"room_restart", &Impl::builtin_h_room_restart, -1, kBuiltinNone},
                {"room_goto_previous", &Impl::builtin_h_room_goto_previous, -1, kBuiltinNone},
                {"action_previous_room", &Impl::builtin_h_room_goto_previous, -1, kBuiltinAlias},
                {"room_goto_next", &Impl::builtin_h_room_goto_next, -1, kBuiltinNone},
                {"room_previous", &Impl::builtin_h_room_previous, -1, kBuiltinNone},
                {"room_next", &Impl::builtin_h_room_previous, -1, kBuiltinAlias},
                {"game_restart", &Impl::builtin_h_game_restart, -1, kBuiltinNone},
                {"game_end", &Impl::builtin_h_game_end, -1, kBuiltinNone},
                {"action_create_object", &Impl::builtin_h_action_create_object, -1, kBuiltinNone},
                {"tile_layer_hide", &Impl::builtin_h_tile_layer_hide, -1, kBuiltinNone},
                {"tile_layer_show", &Impl::builtin_h_tile_layer_hide, -1, kBuiltinAlias},
                {"tile_layer_shift", &Impl::builtin_h_tile_layer_shift, -1, kBuiltinNone},
                {"keyboard_check", &Impl::builtin_h_keyboard_check, -1, kBuiltinNone},
                {"keyboard_check_direct", &Impl::builtin_h_keyboard_check, -1, kBuiltinAlias},
                {"keyboard_check_pressed", &Impl::builtin_h_keyboard_check, -1, kBuiltinAlias},
                {"keyboard_check_released", &Impl::builtin_h_keyboard_check, -1, kBuiltinAlias},
                {"mouse_check_button", &Impl::builtin_h_mouse_check_button, -1, kBuiltinNone},
                {"mouse_check_button_pressed", &Impl::builtin_h_mouse_check_button, -1, kBuiltinAlias},
                {"mouse_check_button_released", &Impl::builtin_h_mouse_check_button, -1, kBuiltinAlias},
                {"device_mouse_check_button", &Impl::builtin_h_mouse_check_button, -1, kBuiltinAlias},
                {"device_mouse_check_button_pressed", &Impl::builtin_h_mouse_check_button, -1, kBuiltinAlias},
                {"device_mouse_check_button_released", &Impl::builtin_h_mouse_check_button, -1, kBuiltinAlias},
                {"keyboard_key_press", &Impl::builtin_h_keyboard_key_press, -1, kBuiltinNone},
                {"keyboard_key_release", &Impl::builtin_h_keyboard_key_press, -1, kBuiltinAlias},
                {"gamepad_is_supported", &Impl::builtin_h_gamepad_is_supported, -1, kBuiltinNone},
                {"gamepad_get_device_count", &Impl::builtin_h_gamepad_get_device_count, -1, kBuiltinNone},
                {"gamepad_axis_count", &Impl::builtin_h_gamepad_axis_count, -1, kBuiltinNone},
                {"gamepad_button_count", &Impl::builtin_h_gamepad_button_count, -1, kBuiltinNone},
                {"gamepad_set_axis_deadzone", &Impl::builtin_h_gamepad_set_axis_deadzone, -1, kBuiltinNone},
                {"gamepad_get_axis_deadzone", &Impl::builtin_h_gamepad_get_axis_deadzone, -1, kBuiltinNone},
                {"gamepad_get_description", &Impl::builtin_h_gamepad_get_description, -1, kBuiltinNone},
                {"gamepad_set_button_threshold", &Impl::builtin_h_gamepad_set_button_threshold, -1, kBuiltinNone},
                {"gamepad_get_button_threshold", &Impl::builtin_h_gamepad_set_button_threshold, -1, kBuiltinAlias},
                {"gamepad_hat_count", &Impl::builtin_h_gamepad_hat_count, -1, kBuiltinNone},
                {"gamepad_hat_value", &Impl::builtin_h_gamepad_hat_value, -1, kBuiltinNone},
                {"gamepad_set_vibration", &Impl::builtin_h_gamepad_set_vibration, -1, kBuiltinNone},
                {"gamepad_set_colour", &Impl::builtin_h_gamepad_set_vibration, -1, kBuiltinAlias},
                {"gamepad_set_color", &Impl::builtin_h_gamepad_set_vibration, -1, kBuiltinAlias},
                {"gamepad_get_guid", &Impl::builtin_h_gamepad_get_guid, -1, kBuiltinNone},
                {"gamepad_test_mapping", &Impl::builtin_h_gamepad_test_mapping, -1, kBuiltinNone},
                {"gamepad_is_connected", &Impl::builtin_h_gamepad_is_connected, -1, kBuiltinNone},
                {"joystick_exists", &Impl::builtin_h_joystick_exists, -1, kBuiltinNone},
                {"gamepad_button_check", &Impl::builtin_h_gamepad_button_check, -1, kBuiltinNone},
                {"gamepad_button_check_pressed", &Impl::builtin_h_gamepad_button_check, -1, kBuiltinAlias},
                {"gamepad_button_check_released", &Impl::builtin_h_gamepad_button_check, -1, kBuiltinAlias},
                {"gamepad_button_value", &Impl::builtin_h_gamepad_button_value, -1, kBuiltinNone},
                {"gamepad_axis_value", &Impl::builtin_h_gamepad_axis_value, -1, kBuiltinNone},
                {"joystick_check_button", &Impl::builtin_h_joystick_check_button, -1, kBuiltinNone},
                {"joystick_buttons", &Impl::builtin_h_joystick_check_button, -1, kBuiltinAlias},
                {"joystick_has_pov", &Impl::builtin_h_joystick_check_button, -1, kBuiltinAlias},
                {"joystick_pov", &Impl::builtin_h_joystick_pov, -1, kBuiltinNone},
                {"joystick_direction", &Impl::builtin_h_joystick_pov, -1, kBuiltinAlias},
                {"joystick_xpos", &Impl::builtin_h_joystick_pov, -1, kBuiltinAlias},
                {"joystick_ypos", &Impl::builtin_h_joystick_pov, -1, kBuiltinAlias},
                {"vertex_format_begin", &Impl::builtin_h_vertex_format_begin, -1, kBuiltinNone},
                {"vertex_format_add_position", &Impl::builtin_h_vertex_format_add_position, -1, kBuiltinNone},
                {"vertex_format_add_position_3d", &Impl::builtin_h_vertex_format_add_position_3d, -1, kBuiltinNone},
                {"vertex_format_add_normal", &Impl::builtin_h_vertex_format_add_normal, -1, kBuiltinNone},
                {"vertex_format_add_colour", &Impl::builtin_h_vertex_format_add_colour, -1, kBuiltinNone},
                {"vertex_format_add_color", &Impl::builtin_h_vertex_format_add_colour, -1, kBuiltinAlias},
                {"vertex_format_add_textcoord", &Impl::builtin_h_vertex_format_add_textcoord, -1, kBuiltinNone},
                {"vertex_format_add_texcoord", &Impl::builtin_h_vertex_format_add_textcoord, -1, kBuiltinAlias},
                {"vertex_format_end", &Impl::builtin_h_vertex_format_end, -1, kBuiltinNone},
                {"vertex_create_buffer", &Impl::builtin_h_vertex_create_buffer, -1, kBuiltinNone},
                {"vertex_begin", &Impl::builtin_h_vertex_begin, -1, kBuiltinNone},
                {"vertex_position", &Impl::builtin_h_vertex_position, -1, kBuiltinNone},
                {"vertex_position_3d", &Impl::builtin_h_vertex_position, -1, kBuiltinAlias},
                {"vertex_normal", &Impl::builtin_h_vertex_position, -1, kBuiltinAlias},
                {"vertex_colour", &Impl::builtin_h_vertex_position, -1, kBuiltinAlias},
                {"vertex_color", &Impl::builtin_h_vertex_position, -1, kBuiltinAlias},
                {"vertex_texcoord", &Impl::builtin_h_vertex_position, -1, kBuiltinAlias},
                {"vertex_end", &Impl::builtin_h_vertex_end, -1, kBuiltinNone},
                {"vertex_delete_buffer", &Impl::builtin_h_vertex_delete_buffer, -1, kBuiltinNone},
                {"vertex_submit", &Impl::builtin_h_vertex_submit, -1, kBuiltinNone},
                {"vertex_submit_ext", &Impl::builtin_h_vertex_submit, -1, kBuiltinAlias},
                {"switch_accounts_is_user_open", &Impl::builtin_h_switch_accounts_is_user_open, -1, kBuiltinNone},
                {"switch_controller_support_get_selected_id", &Impl::builtin_h_switch_controller_support_get_selected_id, -1, kBuiltinNone},
                {"switch_language_get_desired_language", &Impl::builtin_h_switch_language_get_desired_language, -1, kBuiltinNone},
                {"switch_save_data_mount", &Impl::builtin_h_switch_save_data_mount, -1, kBuiltinNone},
                {"switch_accounts_open_user", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinNone},
                {"switch_accounts_select_account", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"switch_controller_support_show", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"switch_controller_set_supported_styles", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"switch_controller_support_set_defaults", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"switch_controller_support_set_singleplayer_only", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"switch_save_data_commit", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"switch_show_store", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"psn_init_np_libs", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"psn_init_trophy", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"psn_load_modules", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"psn_np_commerce_dialog_tick", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"psn_post_uds_event", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"psn_tick", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"psn_unlock_trophy", &Impl::builtin_h_switch_accounts_open_user, -1, kBuiltinAlias},
                {"psn_get_trophy_unlock_state", &Impl::builtin_h_psn_get_trophy_unlock_state, -1, kBuiltinNone},
                {"sqr", &Impl::builtin_h_sqr, -1, kBuiltinNone},
                {"power", &Impl::builtin_h_power, -1, kBuiltinNone},
                {"log10", &Impl::builtin_h_log10, -1, kBuiltinNone},
                {"logn", &Impl::builtin_h_logn, -1, kBuiltinNone},
                {"abs", &Impl::builtin_h_abs, -1, kBuiltinNone},
                {"sign", &Impl::builtin_h_sign, -1, kBuiltinNone},
                {"sin", &Impl::builtin_h_sin, -1, kBuiltinNone},
                {"dsin", &Impl::builtin_h_dsin, -1, kBuiltinNone},
                {"cos", &Impl::builtin_h_cos, -1, kBuiltinNone},
                {"dcos", &Impl::builtin_h_dcos, -1, kBuiltinNone},
                {"sqrt", &Impl::builtin_h_sqrt, -1, kBuiltinNone},
                {"min", &Impl::builtin_h_min, -1, kBuiltinNone},
                {"max", &Impl::builtin_h_min, -1, kBuiltinAlias},
                {"mean", &Impl::builtin_h_mean, -1, kBuiltinNone},
                {"median", &Impl::builtin_h_mean, -1, kBuiltinAlias},
                {"frac", &Impl::builtin_h_frac, -1, kBuiltinNone},
                {"arcsin", &Impl::builtin_h_arcsin, -1, kBuiltinNone},
                {"arccos", &Impl::builtin_h_arccos, -1, kBuiltinNone},
                {"radtodeg", &Impl::builtin_h_radtodeg, -1, kBuiltinNone},
                {"clamp", &Impl::builtin_h_clamp, -1, kBuiltinNone},
                {"lerp", &Impl::builtin_h_lerp, -1, kBuiltinNone},
                {"angle_difference", &Impl::builtin_h_angle_difference, -1, kBuiltinNone},
                {"random_range", &Impl::builtin_h_random_range, -1, kBuiltinNone},
                {"irandom_range", &Impl::builtin_h_irandom_range, -1, kBuiltinNone},
                {"random", &Impl::builtin_h_random, -1, kBuiltinNone},
                {"irandom", &Impl::builtin_h_irandom, -1, kBuiltinNone},
                {"choose", &Impl::builtin_h_choose, -1, kBuiltinNone},
                {"window_set_caption", &Impl::builtin_h_window_set_caption, -1, kBuiltinNone},
                {"window_set_size", &Impl::builtin_h_window_set_size, -1, kBuiltinNone},
                {"window_set_cursor", &Impl::builtin_h_window_set_cursor, -1, kBuiltinNone},
                {"game_get_speed", &Impl::builtin_h_game_get_speed, -1, kBuiltinNone},
                {"display_set_gui_size", &Impl::builtin_h_display_set_gui_size, -1, kBuiltinNone},
                {"display_get_width", &Impl::builtin_h_display_get_width, -1, kBuiltinNone},
                {"display_get_height", &Impl::builtin_h_display_get_height, -1, kBuiltinNone},
                {"display_get_gui_width", &Impl::builtin_h_display_get_gui_width, -1, kBuiltinNone},
                {"display_get_gui_height", &Impl::builtin_h_display_get_gui_height, -1, kBuiltinNone},
                {"window_get_width", &Impl::builtin_h_window_get_width, -1, kBuiltinNone},
                {"window_get_height", &Impl::builtin_h_window_get_height, -1, kBuiltinNone},
                {"window_get_x", &Impl::builtin_h_window_get_x, -1, kBuiltinNone},
                {"window_get_y", &Impl::builtin_h_window_get_y, -1, kBuiltinNone},
                {"window_get_fullscreen", &Impl::builtin_h_window_get_fullscreen, -1, kBuiltinNone},
                {"window_enable_borderless_fullscreen", &Impl::builtin_h_window_enable_borderless_fullscreen, -1, kBuiltinNone},
                {"window_get_borderless_fullscreen", &Impl::builtin_h_window_get_borderless_fullscreen, -1, kBuiltinNone},
                {"window_set_position", &Impl::builtin_h_window_set_position, -1, kBuiltinNone},
                {"window_center", &Impl::builtin_h_window_center, -1, kBuiltinNone},
                {"window_set_fullscreen", &Impl::builtin_h_window_set_fullscreen, -1, kBuiltinNone},
                {"os_is_paused", &Impl::builtin_h_os_is_paused, -1, kBuiltinNone},
                {"get_timer", &Impl::builtin_h_get_timer, -1, kBuiltinNone},
                {"get_string", &Impl::builtin_h_get_string, -1, kBuiltinNone},
                {"get_integer", &Impl::builtin_h_get_integer, -1, kBuiltinNone},
                {"show_question", &Impl::builtin_h_show_question, -1, kBuiltinNone},
                {"get_string_async", &Impl::builtin_h_get_string_async, -1, kBuiltinNone},
                {"extension_stubfunc_real", &Impl::builtin_h_extension_stubfunc_real, -1, kBuiltinNone},
                {"shader_replace_simple_init_raw", &Impl::builtin_h_shader_replace_simple_init_raw, -1, kBuiltinNone},
                {"shader_replace_simple_raw", &Impl::builtin_h_shader_replace_simple_raw, -1, kBuiltinNone},
                {"shader_replace_simple_sync", &Impl::builtin_h_shader_replace_simple_sync, -1, kBuiltinNone},
                {"shaders_are_supported", &Impl::builtin_h_shaders_are_supported, -1, kBuiltinNone},
                {"shader_is_compiled", &Impl::builtin_h_shader_is_compiled, -1, kBuiltinNone},
                {"shader_get_uniform", &Impl::builtin_h_shader_get_uniform, -1, kBuiltinNone},
                {"shader_get_sampler_index", &Impl::builtin_h_shader_get_uniform, -1, kBuiltinAlias},
                {"shader_current", &Impl::builtin_h_shader_current, -1, kBuiltinNone},
                {"shader_set", &Impl::builtin_h_shader_set, -1, kBuiltinNone},
                {"shader_reset", &Impl::builtin_h_shader_reset, -1, kBuiltinNone},
                {"texture_set_stage", &Impl::builtin_h_texture_set_stage, -1, kBuiltinNone},
                {"texture_set_interpolation", &Impl::builtin_h_texture_set_interpolation, -1, kBuiltinNone},
                {"application_surface_enable", &Impl::builtin_h_texture_set_interpolation, -1, kBuiltinAlias},
                {"application_surface_draw_enable", &Impl::builtin_h_application_surface_draw_enable, -1, kBuiltinNone},
                {"show_debug_message", &Impl::builtin_h_show_debug_message, -1, kBuiltinNone},
                {"game_change", &Impl::builtin_h_game_change, -1, kBuiltinNone},
                {"tilemap_get_cell_x_at_pixel", &Impl::builtin_h_tilemap_get_cell_at_pixel, -1, kBuiltinNone},
                {"tilemap_get_cell_y_at_pixel", &Impl::builtin_h_tilemap_get_cell_at_pixel, -1, kBuiltinAlias},
                {"@@GML_HasOwnProperty@@", &Impl::builtin_h_GML_HasOwnProperty, -1, kBuiltinNone},
                {"@@GetInstance@@", &Impl::builtin_h_GetInstance, -1, kBuiltinNone},
                {"@@NewGMLArray@@", &Impl::builtin_h_NewGMLArray, -1, kBuiltinNone},
                {"@@NewGMLObject@@", &Impl::builtin_h_NewGMLObject, -1, kBuiltinNone},
                {"@@NullObject@@", &Impl::builtin_h_NullObject, -1, kBuiltinNone},
                {"@@Other@@", &Impl::builtin_h_Other, -1, kBuiltinNone},
                {"@@This@@", &Impl::builtin_h_This, -1, kBuiltinNone},
                {"tilemap_get_cell_at_pixel", &Impl::builtin_h_tilemap_get_cell_at_pixel, -1, kBuiltinNone},
                {"@@try_hook@@", &Impl::builtin_h_try_hook, -1, kBuiltinNone},
                {"@@try_unhook@@", &Impl::builtin_h_try_hook, -1, kBuiltinAlias},
                {"@@finish_catch@@", &Impl::builtin_h_try_hook, -1, kBuiltinAlias},
        };
        r.entries.reserve(r.entries.size() + std::size(kInitialEntries));
        r.by_name.reserve(r.entries.size() + std::size(kInitialEntries));
        for (const auto &entry : kInitialEntries)
            r.register_builtin(entry.name, entry.fn, entry.argc, entry.flags);
        register_extra_builtins(r);
    }
