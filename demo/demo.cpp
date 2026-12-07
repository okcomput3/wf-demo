#include "catalog.hpp"
extern "C" {
#include <wlr/interfaces/wlr_pointer.h>
#include <wlr/interfaces/wlr_keyboard.h>
}
#include <linux/input-event-codes.h>
#include <wayfire/per-output-plugin.hpp>
#include "demo-view-events.hpp"
#include <wayfire/config/config-manager.hpp>
#include <wayfire/option-wrapper.hpp>
#include <wayfire/seat.hpp>
#include <wayfire/workarea.hpp>
#include <wayfire/workspace-set.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/plugins/common/cairo-util.hpp>
#include <wayfire/scene-render.hpp>
#include <wayfire/bindings-repository.hpp>
#include <wayfire/plugins/ipc/ipc-method-repository.hpp>
#include <wayfire/plugins/common/shared-core-data.hpp>
#include <wayfire/plugins/animate/animate.hpp>
#include <wayfire/plugins/wobbly/wobbly-signal.hpp>
#include <wayfire/render-manager.hpp>
extern "C" {
#include <wlr/backend.h>
#include <wlr/render/pixman.h>
}
#include <wayfire/util.hpp>
#include <fcntl.h>
#include <unistd.h>
#include <fstream>
#include <iomanip>
#include <ctime>
#ifndef DEMO_RECORDER_HELPER
#error "Build with install.py to select the recorder location"
#endif

namespace {
std::string slug(std::string s) {
    for (auto& c : s) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') c = '_';
    return s;
}
std::string short_text(std::string s, size_t limit = 90) {
    std::replace(s.begin(), s.end(), '\n', ' ');
    std::replace(s.begin(), s.end(), '\t', ' ');
    if (s.size() > limit) { while (limit && (static_cast<unsigned char>(s[limit]) & 0xc0) == 0x80) --limit; s.resize(limit); s += "…"; }
    return s;
}
}

class demo_text_node : public wf::scene::node_t {
    wf::cairo_text_t text;
    wf::geometry_t box{0, 0, 1, 1};
    class instance : public wf::scene::simple_render_instance_t<demo_text_node> {
      public:
        using simple_render_instance_t::simple_render_instance_t;
        void render(const wf::scene::render_instruction_t& data) override {
            if (self->text.get_texture()) data.pass->add_texture(self->text.get_texture(), data.target, self->box, data.damage);
        }
    };
  public:
    demo_text_node() : node_t(false) {}
    wf::geometry_t get_bounding_box() override { return box; }
    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& out,
        wf::scene::damage_callback damage, wf::output_t *output) override {
        out.push_back(std::make_unique<instance>(this, damage, output));
    }
    void update_text(const std::string& value, wf::cairo_text_t::params params,
        wf::geometry_t area, int margin, bool fit_title) {
        wf::scene::damage_node(shared_from_this(), box);
        auto measured = text.render_text(value, params);
        int available = int(params.max_size.width * params.output_scale);
        if (fit_title && measured.width > available) {
            double padding = 20 * params.output_scale;
            params.font_size = std::max(1, int(params.font_size * (available - padding) / (measured.width - padding)));
            text.render_text(value, params);
        }
        auto size = text.get_size();
        box.width = int(std::ceil(size.width / params.output_scale));
        box.height = int(std::ceil(size.height / params.output_scale));
        box.x = area.x + (area.width - box.width) / 2;
        box.y = std::max(area.y, area.y + area.height - box.height - margin);
        wf::scene::damage_node(shared_from_this(), box);
        wf::scene::update(shared_from_this(), wf::scene::update_flag::GEOMETRY);
    }
};

class demo_plugin : public wf::plugin_interface_t {
    wf::option_wrapper_t<wf::activatorbinding_t> toggle{"demo/toggle"}, next{"demo/next"},
        previous{"demo/previous"}, next_plugin{"demo/next_plugin"}, pause{"demo/pause"}, browse{"demo/browse"};
    wf::option_wrapper_t<int> duration{"demo/segment_seconds"}, font_size{"demo/font_size"}, margin{"demo/bottom_margin"};
    wf::option_wrapper_t<bool> recording{"demo/record"}, auto_start{"demo/auto_start"}, desktop_shell{"demo/desktop_shell"},
        vary_settings{"demo/vary_settings"}, join_clips{"demo/join_clips"};
    bool showcase = true;
    wf::option_wrapper_t<std::string> record_dir{"demo/recording_directory"}, filter{"demo/plugin_filter"}, recorder_backend{"demo/recorder"};
    std::vector<demo::Setting> catalog;
    std::vector<size_t> tour;
    size_t index = 0;
    bool running = false, paused = false, browsing = false;
    wf::output_t *output = nullptr;
    std::shared_ptr<demo_text_node> label;
    wf::shared_data::ref_ptr_t<wf::ipc::method_repository_t> ipc;
    wf::shared_data::ref_ptr_t<wf::animate::animate_effects_registry_t> effects;
    std::shared_ptr<wf::config::option_base_t> open_effect;
    std::string previous_open, temporary_open;
    std::string activated_effect;
    int window_control = -1;
    int shell_control = -1;
    wf::wl_timer<false> pulse_timer;
    wf::wl_timer<false> timer;
    wf::wl_timer<false> start_timer;
    wf::wl_timer<false> record_monitor;
    std::shared_ptr<wf::config::option_base_t> changed;
    std::string original, applied, segment_path, session_dir;
    int recorder_control = -1;
    unsigned sequence = 0;
    int readiness_attempts = 0;
    bool loaded(const std::string& plugin) {
        auto p = wf::get_core().config->get_option("core/plugins");
        std::istringstream in(p ? p->get_value_str() : ""); std::string s;
        while (in >> s) if (s == plugin) return true;
        return false;
    }
    bool matches(const demo::Setting& s) {
        return filter.value().empty() || s.plugin == filter.value();
    }
    static bool transparency_plugin(const std::string& name) {
        return name == "systemblur" || name == "pixiedust";
    }
    struct Scene { std::string option, action; };
    const std::map<std::string, std::vector<Scene>> scenes = {
        {"alpha", {{"modifier","opacity"}}},
        {"move", {{"activate","pointer"}}},
        {"resize", {{"activate","pointer"}}},
        {"water", {{"activate","pointer"}}},
        {"wrot", {{"activate","pointer"}, {"activate-3d","pointer"}}},
        {"fast-switcher", {{"activate","switch"}}},
        {"switcher", {{"next_view","switch"}}},
        {"focus-change", {{"right","focus"}}},
        {"grid", {{"slot_l","key"}, {"slot_r","key"}}},
        {"wm-actions", {{"toggle_fullscreen","key"}}},
        {"vswitch", {{"binding_right","workspace"},
                     {"binding_left","workspace"},
                     {"binding_down","workspace"},
                     {"binding_up","workspace"}}},
        {"crt-effects-plus", {{"enabled","display"}}},
        {"place", {{"mode","placement"}}}
    };
    const Scene *scene(const demo::Setting& s) const {
        if (!showcase) return nullptr;
        auto group = scenes.find(s.plugin);
        if (group != scenes.end()) for (auto& item : group->second)
            if (item.option == s.name) return &item;
        return nullptr;
    }
    std::optional<wf::keybinding_t> keyboard_binding(const std::string& value) {
        std::istringstream alternatives(value);
        std::string part;
        while (std::getline(alternatives, part, '|')) {
            auto key = wf::option_type::from_string<wf::keybinding_t>(part);
            if (key && key->get_key()) return *key;
        }
        return {};
    }
    std::optional<wf::point_t> workspace_origin;
    bool eligible(const demo::Setting& s, const Scene& plan, const std::string& value) {
        if (plan.action == "placement") return true;
        if (plan.action == "display") return value == "true";
        if (plan.action == "pointer") {
            auto b = wf::option_type::from_string<wf::buttonbinding_t>(value);
            return b && b->get_button();
        }
        if (plan.action == "opacity") {
            auto b = wf::option_type::from_string<wf::keybinding_t>(value);
            return b && b->get_modifiers() && !b->get_key();
        }
        if (plan.action == "workspace") {
            auto grid = output->wset()->get_workspace_grid_size();
            auto ws = output->wset()->get_current_workspace();
            if (s.name == "binding_right" && ws.x + 1 >= grid.width) return false;
            if (s.name == "binding_left" && ws.x == 0) return false;
            if (s.name == "binding_down" && ws.y + 1 >= grid.height) return false;
            if (s.name == "binding_up" && ws.y == 0) return false;
        }
        return keyboard_binding(value).has_value();
    }
    bool software_only() {
        return wlr_renderer_is_pixman(wf::get_core().renderer);
    }
    std::shared_ptr<wf::config::option_base_t> current_option(const demo::Setting& s) {
        if (!s.preset.empty()) return wf::create_option<std::string>("Desktop settings");
        if (s.type == "ipc") return wf::create_option<std::string>("Sample window");
        return wf::get_core().config->get_option(s.key());
    }
    void build_tour() {
        catalog.clear();
        tour.clear();
        auto add = [this](const demo::Setting& step) {
            tour.push_back(catalog.size());
            catalog.push_back(step);
        };
        for (auto s : demo::scan()) {
            if (!matches(s)) continue;
            if (browsing) { add(s); continue; }
            auto opt = current_option(s);
            if (!opt || !loaded(s.plugin)) continue;
            if(s.plugin=="animate" && s.name=="close_animation")continue;
            if (s.plugin == "pixpanel") {
                if(s.name=="material"){
                    auto controls=s;controls.type="ipc";controls.name="panel_controls";
                    controls.selected_effect="Menu and window controls";add(controls);
                }
                if (s.name == "material" || s.name == "overlay" || s.name == "notch_light_mode") {
                    for(const auto& value : demo::pixdecor_styles(s,opt->get_value_str())){
                        s.selected_effect=value;
                        add(s);
                    }
                }
                continue;
            }
            if (s.plugin == "pixdecor" && s.name == "effect_type") {
                for (auto& [name, values] : demo::pixdecor_presets()) {
                    auto preset = s;
                    preset.name = "preset"; preset.label = "Saved Pixdecor theme";
                    preset.selected_effect = name; preset.preset = std::move(values);
                    add(preset);
                }
            }
            if (s.plugin == "pixdecor" && (showcase || s.name == "effect_type" || s.name == "overlay_engine")) {
                if (s.name == "effect_type" || s.name == "overlay_engine" || s.name == "theme") {
                    for (auto& value : demo::pixdecor_styles(s, opt->get_value_str())) {
                        s.selected_effect = value;
                        add(s);
                    }
                }
                continue;
            }
            if (showcase) {
                if (software_only() && (s.plugin == "switcher" || s.plugin == "water" || transparency_plugin(s.plugin))) continue;
                // Demonstrate each visual plugin once, using its current live value.
                // Animation has three distinct actions worth showing individually.
                if (scenes.count(s.plugin)) {
                    auto plan = scene(s);
                    if (plan && eligible(s, *plan, opt->get_value_str())) add(s);
                    continue;
                }
                if (transparency_plugin(s.plugin)) {
                    if (s.name == "opacity" && binding(s.plugin + "/enabled") == "true" &&
                        !binding(s.plugin + "/color").empty()) add(s);
                    continue;
                }
                if (s.plugin == "animate") {
                    if (s.name != "open_animation" && s.name != "close_animation" && s.name != "minimize_animation") continue;
                    const auto current = opt->get_value_str();
                    s.selected_effect = current;
                    add(s); // Show the user's chosen effect first.
                    if (s.name != "minimize_animation") {
                        for (const auto& entry : effects->effects) {
                            if (entry.first == current) continue;
                            s.selected_effect = entry.first;
                            add(s);
                        }
                    }
                    continue;
                } else {
                    if (!catalog.empty() && catalog.back().plugin == s.plugin) continue;
                    if (s.plugin == "extra-animations" || !demo::preview(s, opt->get_value_str())) continue;
                }
                add(s);
                continue;
            }
            if (s.plugin == "animate" && (s.name == "open_animation" ||
                s.name == "close_animation" || s.name == "minimize_animation")) {
                std::vector<std::string> names;
                if (effects->has_effect("zap")) names.push_back("zap");
                for (const auto& item : effects->effects)
                    if (item.first != "zap") names.push_back(item.first);
                for (const auto& name : names) {
                    // Include the current effect so the tour also demonstrates the baseline.
                    s.selected_effect = name;
                    add(s);
                }
                continue;
            }
            if (!demo::preview(s, opt->get_value_str())) continue;
            if (s.plugin == "animate" || s.plugin == "extra-animations") {
                for (const auto& effect : effects->effects) {
                    auto prefix = effect.first;
                    std::replace(prefix.begin(), prefix.end(), '-', '_');
                    if (s.name.find(prefix + "_") == 0) s.required_effect = effect.first;
                }
                if (s.name == "random_fire_color" && effects->has_effect("fire")) s.required_effect = "fire";
                if (s.required_effect.empty() && s.name != "duration") continue;
            }
            add(s);
        }
        if (showcase && !browsing) {
            auto response = ipc->call_method("list-methods", {});
            auto methods = response["methods"];
            for (size_t i = 0; i < methods.size(); ++i) {
                auto method = methods[i].as_string();
                demo::Setting s;
                if (method == "wf/filters/set-view-shader") {
                    s.plugin = "filters"; s.name = "shader"; s.plugin_label = "Filters";
                } else if (method == "wf/obs/set-view-opacity" || method == "wf/obs/set-view-brightness" ||
                           method == "wf/obs/set-view-saturation") {
                    s.plugin = "obs"; s.name = method.substr(method.rfind('-') + 1); s.plugin_label = "OBS";
                } else continue;
                s.type = "ipc"; s.label = s.name;
                if (loaded(s.plugin) && matches(s)) add(s);
            }
        }
    }
    void show(const std::string& text, bool title = false) {
        if (!output) return;
        if (!label) {
            label = std::make_shared<demo_text_node>();
            wf::scene::add_front(output->node_for_layer(wf::scene::layer::OVERLAY), label);
        }
        wf::scene::damage_node(label, label->get_bounding_box());
        auto area = output->workarea->get_workarea();
        if(loaded("pixpanel")){
            auto full=output->get_relative_geometry();
            auto panel_height=wf::get_core().config->get_option("pixpanel/panel_height");
            auto notch_depth=wf::get_core().config->get_option("pixpanel/notch_depth");
            double height=panel_height ? demo::number(panel_height->get_value_str()).value_or(90) : 90;
            double glow=notch_depth ? demo::number(notch_depth->get_value_str()).value_or(18)*2.6 : 48;
            area.height=std::max(40.,std::min(area.y+area.height,full.y+full.height-height-glow)-area.y);
        }
        float scale = output->get_scale();
        wf::cairo_text_t::params params(title ? std::clamp(int(font_size), 10, 96) : 20,
            wf::color_t{0.025, 0.04, 0.065, 0.94}, wf::color_t{0.93, 0.96, 1.0, 1.0},
            scale, {std::max(80, int(area.width) - 32), std::max(40, int(area.height) / 2)}, true, true);
        label->update_text(text, params, area, int(margin), title);
    }
    void remove_label() {
        if (label) { wf::scene::damage_node(label, label->get_bounding_box()); wf::scene::remove_child(label); label.reset(); }
    }
    std::string header(const demo::Setting& s) {
        return "DEMO  •  " + s.plugin_label + " [" + s.plugin + "]  •  " + std::to_string(index + 1) + "/" + std::to_string(tour.size()) +
            "\n" + short_text(s.label, 75) + "  (" + s.name + ")";
    }
    std::string binding(const std::string& path) {
        auto option = wf::get_core().config->get_option(path);
        return option ? option->get_value_str() : "";
    }
    std::string shortcut(const demo::Setting& s) {
        if (auto plan = scene(s)) return (plan->action == "display" || plan->action == "placement") ? "" : s.key();
        if (s.plugin == "cube" || s.plugin == "vertical_kube" || s.plugin == "move") return s.plugin + "/activate";
        if (s.plugin == "wobbly") return "move/activate";
        if (s.plugin == "zoom") return "zoom/modifier";
        if (s.plugin == "dancefloor") return "dancefloor/test_" + std::string(s.name.find("snare") == 0 ? "snare" : "kick");
        if (s.plugin == "scale" || s.plugin == "expo" || s.plugin == "mag" || s.plugin == "fisheye" || s.plugin == "invert" || s.plugin == "blur") return s.plugin + "/toggle";
        if (s.name == "minimize_animation") return "wm-actions/minimize";
        return "";
    }
    uint32_t target_id = 0;
    bool gesture_busy = false;
    wf::signal::connection_t<wf::view_pre_map_signal> style_sample = [this](auto *ev) {
        if (!running || window_title.empty() || index >= tour.size() ||
            (ev->view->get_title()!=window_title && ev->view->get_title()!=window_title+" B"))return;
        auto& step=catalog[tour[index]];
        if(step.plugin=="animate" && step.name=="open_animation"){
            ev->view->set_property("open-animation-type",step.selected_effect);
            ev->view->set_property("close-animation-type",step.selected_effect);
        }else if(step.plugin!="animate"){
            std::vector<std::string> names;
            for(const auto& entry:effects->effects)if(entry.first!="none")names.push_back(entry.first);
            if(!names.empty()){
                ev->view->set_property("open-animation-type",names[g_random_int_range(0,names.size())]);
                ev->view->set_property("close-animation-type",names[g_random_int_range(0,names.size())]);
            }
        }
    };
    wf::signal::connection_t<wf::view_mapped_signal> placed = [this](auto *ev) {
        if (!running || !output || window_title.empty()) return;
        bool companion = ev->view->get_title() == window_title + " B";
        if (!companion && ev->view->get_title() != window_title) return;
        auto v = wf::toplevel_cast(ev->view);
        if (!v || v->get_output() != output) return;
        if (!companion) target_id = v->get_id();
        if (action == "placement") return;
        auto a = output->workarea->get_workarea(), g = v->get_pending_geometry();
        double bottom = label ? label->get_bounding_box().y : a.y + a.height * .65;
        g.width = std::min(g.width, std::max(1., a.width - 24));
        g.height = std::min(g.height, std::max(1., bottom - a.y - 32));
        g.x = a.x + (a.width - g.width) / 2;
        if (action == "switch" || action == "focus") {
            g.width = std::min(g.width, std::max(1., a.width / 2 - 24));
            g.x = companion ? a.x + a.width - g.width - 10 : a.x + 10;
        }
        g.y = a.y + 12;
        v->set_geometry(g);
    };
    bool animating() {
        for (auto v : wf::get_core().get_all_views()) {
            if (!target_id || v->get_id() != target_id) continue;
            for (const auto& effect : effects->effects) {
                auto hook = "animation-hook-" + effect.first;
                if (v->has_data(hook) || v->has_data(hook + "-minimize")) return true;
            }
        }
        return false;
    }
    std::string action, window_title;
    wlr_pointer demo_pointer{};
    bool pointer_ready = false, pressed = false;
    wf::pointf_t origin, aim;
    uint32_t mouse_button = BTN_LEFT;
    wlr_keyboard keyboard{};
    bool keyboard_ready = false;
    std::vector<uint32_t> modifiers;
    std::string toggle_back;
    void init_pointer() {
        if (pointer_ready) return;
        static const wlr_pointer_impl impl{"Wayfire Demo"};
        wlr_pointer_init(&demo_pointer, &impl, "Wayfire Demo");
        pointer_ready = true;
        wl_signal_emit_mutable(&wf::get_core().backend->events.new_input, &demo_pointer.base);
    }
    void key(uint32_t code, bool down) {
        wlr_keyboard_key_event event{uint32_t(wf::get_current_time()), code, true,
            down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED};
        wlr_keyboard_notify_key(&keyboard, &event);
    }
    void hold_modifiers(uint32_t mask) {
        if (!keyboard_ready) {
            static const wlr_keyboard_impl impl{"Wayfire Demo", nullptr};
            wlr_keyboard_init(&keyboard, &impl, "Wayfire Demo");
            keyboard_ready = true;
            wl_signal_emit_mutable(&wf::get_core().backend->events.new_input, &keyboard.base);
        }
        for (auto [bit, code] : {std::pair<unsigned,unsigned>{1, KEY_LEFTSHIFT}, {4, KEY_LEFTCTRL},
                                  {8, KEY_LEFTALT}, {64, KEY_LEFTMETA}}) {
            if (mask & bit) { modifiers.push_back(code); key(code, true); }
        }
    }
    void release_modifiers() {
        for (auto it = modifiers.rbegin(); it != modifiers.rend(); ++it) key(*it, false);
        modifiers.clear();
    }
    void motion(double dx, double dy) {
        wlr_pointer_motion_event ev{&demo_pointer, uint32_t(wf::get_current_time()), dx, dy, dx, dy};
        wl_signal_emit_mutable(&demo_pointer.events.motion, &ev);
        wl_signal_emit_mutable(&demo_pointer.events.frame, &demo_pointer);
    }
    void scroll(double delta) {
        wlr_pointer_axis_event ev{&demo_pointer, uint32_t(wf::get_current_time()), WL_POINTER_AXIS_SOURCE_WHEEL,
            WL_POINTER_AXIS_VERTICAL_SCROLL, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL, delta, int32_t(delta * 8)};
        wl_signal_emit_mutable(&demo_pointer.events.axis, &ev);
        wl_signal_emit_mutable(&demo_pointer.events.frame, &demo_pointer);
    }
    bool fire_binding(const std::string& path) {
        auto b = wf::option_type::from_string<wf::keybinding_t>(binding(path));
        if (b && b->get_key()) return wf::get_core().bindings->handle_key(*b, 0);
        return false;
    }
    double zoom_undo = 0;
    void undo_zoom() {
        if (zoom_undo != 0 && pointer_ready) scroll(zoom_undo);
        zoom_undo = 0;
    }
    bool cube_started = false;
    void effect_gesture(int frame) {
        auto& s = catalog[tour[index]];
        bool cube = s.plugin == "cube" || s.plugin == "vertical_kube";
        auto path = shortcut(s);
        if (!frame) {
            init_pointer();
            if (cube) {
                auto b = wf::option_type::from_string<wf::buttonbinding_t>(binding(path));
                if (!b || !b->get_button() || output->is_plugin_active("cube")) { gesture_busy = false; return; }
                mouse_button = b->get_button();
                hold_modifiers(b->get_modifiers());
                button(true);
                cube_started = output->is_plugin_active("cube") || output->is_plugin_active(s.plugin);
                if (!cube_started) { button(false); release_modifiers(); gesture_busy = false; return; }
            } else if (s.plugin == "zoom") {
                auto b = wf::option_type::from_string<wf::keybinding_t>(binding(path));
                if (!b || output->is_plugin_active("zoom")) { gesture_busy = false; return; }
                auto speed = demo::number(binding("zoom/speed")).value_or(0);
                if (speed <= 0) { gesture_busy = false; return; }
                hold_modifiers(b->get_modifiers()); scroll(-15);
                zoom_undo = 15 / (1 + 15 * speed);
            } else if (fire_binding(path) && s.plugin != "dancefloor") toggle_back = path;
        } else {
            double t = frame / 120.;
            motion(4.5 * std::cos(2 * 3.14159 * t), 2.0 * std::cos(4 * 3.14159 * t));
            if (s.plugin == "dancefloor" && frame % 40 == 0) fire_binding(path);
        }
        if (frame == 120) {
            if (pressed) button(false);
            undo_zoom();
            release_modifiers();
            if (!toggle_back.empty()) { fire_binding(toggle_back); toggle_back.clear(); }
            gesture_busy = false;
        } else pulse_timer.set_timeout(40, [this, frame] { effect_gesture(frame + 1); });
    }
    void button(bool down) {
        pressed = down;
        wlr_pointer_button_event event{&demo_pointer, uint32_t(wf::get_current_time()), mouse_button,
            down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED};
        wlr_pointer_notify_button(&demo_pointer, &event);
        wl_signal_emit_mutable(&demo_pointer.events.frame, &demo_pointer);
    }
    void panel_controls(int stage,int frame=0,int attempts=0){
        auto& core=wf::get_core();
        wayfire_toplevel_view view;
        for(auto candidate:core.get_all_views())
            if(candidate->get_id()==target_id)view=wf::toplevel_cast(candidate);
        if(!view || !view->is_mapped()){
            if(attempts<40)pulse_timer.set_timeout(50,[this,stage,frame,attempts]{panel_controls(stage,frame,attempts+1);});
            else gesture_busy=false;
            return;
        }
        if(animating()){
            if(attempts<300)pulse_timer.set_timeout(50,[this,stage,frame,attempts]{panel_controls(stage,frame,attempts+1);});
            else gesture_busy=false;
            return;
        }
        if(stage>=6){gesture_busy=false;return;}
        auto layout=output->get_layout_geometry();
        auto g=view->get_geometry();
        double height=demo::number(binding("pixpanel/panel_height")).value_or(90);
        wf::pointf_t target{layout.x+26,layout.y+layout.height-height*.5};
        if(stage==1){
            target={layout.x+std::min(420.,layout.width-16.)-14,
                layout.y+layout.height-height-8-std::min(480.,layout.height-height-16.)+28};
        }
        if(stage==2 || stage==3){
            auto hint=view->get_minimize_hint();
            target={layout.x+hint.x+hint.width*.5,layout.y+hint.y+hint.height*.5};
        }
        if(stage==4 || stage==5){
            auto m=view->toplevel()->current().margins;
            target={layout.x+g.x+m.left+130,layout.y+g.y+m.top+22};
        }
        if(frame==0){init_pointer();origin=core.get_cursor_position();}
        double t=std::min(1.,frame/20.);
        auto pos=core.get_cursor_position();
        motion(origin.x+(target.x-origin.x)*t-pos.x,origin.y+(target.y-origin.y)*t-pos.y);
        if(frame<20){pulse_timer.set_timeout(20,[this,stage,frame]{panel_controls(stage,frame+1);});return;}
        button(true);button(false);
        pulse_timer.set_timeout(stage==0?1800:1200,[this,stage]{panel_controls(stage+1);});
    }
    void gesture(int frame, int attempts = 0) {
        auto& core = wf::get_core();
        if(action=="panel"){
            auto layout=output->get_layout_geometry();
            double height=demo::number(binding("pixpanel/panel_height")).value_or(90);
            if(!frame){init_pointer();origin=core.get_cursor_position();}
            double phase=std::max(0.,frame-30.)/150.;
            wf::pointf_t target{layout.x+layout.width*(.08+.84*phase),layout.y+layout.height-height*.45};
            if(frame<30){
                target.x=origin.x+(target.x-origin.x)*frame/30.;
                target.y=origin.y+(target.y-origin.y)*frame/30.;
            }
            auto pos=core.get_cursor_position();motion(target.x-pos.x,target.y-pos.y);
            if(frame>=180)pulse_timer.set_timeout(1000,[this]{gesture_busy=false;});
            else pulse_timer.set_timeout(20,[this,frame]{gesture(frame+1);});
            return;
        }
        auto view = wf::toplevel_cast(core.seat->get_active_view());
        if (!view || !view->is_mapped() || view->get_output() != output || view->get_title() != window_title) {
            if (frame == 0 && attempts < 30)
                pulse_timer.set_timeout(30, [this, attempts] { gesture(0, attempts + 1); });
            else { if (pressed) button(false); gesture_busy = false; }
            return;
        }
        if (action == "border") {
            auto g = view->get_geometry(), layout = output->get_layout_geometry();
            auto m = view->toplevel()->current().margins;
            if (m.top < 1 && m.right < 1 && m.left < 1) {
                if (attempts < 35) pulse_timer.set_timeout(60, [this, attempts] { gesture(0, attempts + 1); });
                else {
                    show(header(catalog[tour[index]]) + "\nSample has no compositor-drawn border");
                    pulse_timer.set_timeout(1800, [this] { gesture_busy = false; });
                }
                return;
            }
            if (!frame) { init_pointer(); origin = core.get_cursor_position(); }
            // Aim just outside the client rectangle, on the painted side of any shadow.
            double thickness = std::max(1., demo::number(binding("pixdecor/border_size")).value_or(2.));
            double right = layout.x + g.x + g.width - m.right + std::min(m.right, thickness) / 2;
            double left = layout.x + g.x + m.left - std::min(m.left, thickness) / 2;
            double top = layout.y + g.y + m.top - std::max(.5, (m.top - std::min(m.top, m.right)) / 2);
            double bottom = layout.y + g.y + (g.height - m.bottom) * .77;
            double start = left + (right - left) * .22;
            wf::pointf_t target{start, top};
            double f = frame;
            if (m.top < 1 || (m.top <= m.right && thickness <= 1)) {
                target.x = m.right >= 1 ? right : left;
                target.y = top + (bottom - top) * (.5 - .5 * std::cos(std::max(0., f - 38) * 6.283185 / 170));
            } else if (f >= 38) {
                double travel = (f - 38) / 170;
                // Retrace the title bar after stirring the right edge.
                double phase = travel <= .5 ? travel * 2 : (1 - travel) * 2;
                target.x = start + (right - start) * std::min(1., phase / .70);
                if (m.right >= 1 && phase > .70) target.y += (bottom - top) * (phase - .70) / .30;
            }
            if (frame < 38) {
                target.x = origin.x + (target.x - origin.x) * frame / 38.;
                target.y = origin.y + (target.y - origin.y) * frame / 38.;
            }
            auto pos = core.get_cursor_position();
            motion(target.x - pos.x, target.y - pos.y);
            if (frame == 208) {
                pulse_timer.set_timeout(1100, [this] { gesture_busy = false; });
            } else pulse_timer.set_timeout(20, [this, frame] { gesture(frame + 1); });
            return;
        }
        auto& step = catalog[tour[index]];
        if (!frame) {
            init_pointer();
            origin = core.get_cursor_position();
            auto g = view->get_geometry(), layout = output->get_layout_geometry();
            auto margins = view->toplevel()->current().margins;
            aim = {layout.x + g.x + margins.left + (action == "drag" ? 240 : action == "close" ? 26 : 78),
                   layout.y + g.y + margins.top + 22};
            if (action == "pointer" || action == "opacity")
                aim = {layout.x + g.x + g.width * .78, layout.y + g.y + g.height * .75};
        }
        double t = std::min(1., frame / 40.);
        wf::pointf_t target{origin.x + (aim.x - origin.x)*t, origin.y + (aim.y - origin.y)*t};
        if (frame > 50 && (action == "drag" || action == "pointer")) {
            double phase = (frame - 50) * 0.055;
            target.x += 105 * std::sin(phase);
            target.y += 18 * std::abs(std::sin(phase * 1.5));
        }
        auto pos = core.get_cursor_position();
        double dx = target.x - pos.x, dy = target.y - pos.y;
        wlr_pointer_motion_event motion{&demo_pointer, uint32_t(wf::get_current_time()), dx, dy, dx, dy};
        wl_signal_emit_mutable(&demo_pointer.events.motion, &motion);
        wl_signal_emit_mutable(&demo_pointer.events.frame, &demo_pointer);
        if (frame == 50) {
            if (core.get_cursor_focus_view() != view) { gesture_busy = false; return; }
            if (action == "pointer") {
                auto b = wf::option_type::from_string<wf::buttonbinding_t>(binding(step.key()));
                if (!b || !b->get_button()) { gesture_busy = false; return; }
                mouse_button = b->get_button(); hold_modifiers(b->get_modifiers());
            }
            if (action == "opacity") {
                auto b = wf::option_type::from_string<wf::keybinding_t>(binding(step.key()));
                if (!b) { gesture_busy = false; return; }
                hold_modifiers(b->get_modifiers());
            } else button(true);
        }
        if (action == "opacity" && frame >= 55 && frame % 8 == 0) scroll(frame < 96 ? 15 : -15);
        if (frame == ((action == "drag" || action == "pointer" || action == "opacity") ? 140 : 57)) {
            if (pressed) button(false);
            release_modifiers(); gesture_busy = false; return;
        }
        pulse_timer.set_timeout(20, [this, frame] { gesture(frame + 1); });
    }
    void close_window() {
        pulse_timer.disconnect();
        if (pressed) button(false);
        undo_zoom();
        if (workspace_origin && output) output->wset()->request_workspace(*workspace_origin);
        workspace_origin.reset();
        release_modifiers();
        if (!toggle_back.empty()) { fire_binding(toggle_back); toggle_back.clear(); }
        if (keyboard_ready) { wlr_keyboard_finish(&keyboard); keyboard_ready = false; keyboard = {}; }
        gesture_busy = false;
        mouse_button = BTN_LEFT;
        if (pointer_ready) { wlr_pointer_finish(&demo_pointer); pointer_ready = false; demo_pointer = {}; }
        if (window_control >= 0) { close(window_control); window_control = -1; }
    }
    // Use Wayfire's own detached-child launcher so helpers cannot leave zombies in the compositor.
    int launch_helper(const std::vector<std::string>& arguments) {
        if (access(DEMO_RECORDER_HELPER, R_OK)) return -1;
        int fds[2]; if (pipe2(fds, O_CLOEXEC)) return -1;
        auto quote = [] (const std::string& value) {
            std::string out = "'";
            for (char c : value) { if (c == '\'') out += "'\\''"; else out += c; }
            return out + "'";
        };
        std::string command = "python3 " + quote(DEMO_RECORDER_HELPER) +
            " --control-fd " + std::to_string(fds[0]);
        for (auto& argument : arguments) command += " " + quote(argument);
        fcntl(fds[0], F_SETFD, 0);
        auto pid = wf::get_core().run(command);
        close(fds[0]);
        if (!pid) { close(fds[1]); return -1; }
        return fds[1];
    }
    void open_window() {
        close_window();
        auto& s = catalog[tour[index]];
        action = transparency_plugin(s.plugin) || s.plugin == "wobbly" || s.plugin == "move" ? "drag" :
            s.name.find("minimize") != std::string::npos ? "minimize" :
            s.name.find("close") != std::string::npos ? "close" : "open";
        if (s.plugin == "pixdecor" && !s.selected_effect.empty()) action = "border";
        if (s.plugin == "pixpanel") action = s.name=="panel_controls" ? "panel_controls" : "panel";
        if(s.plugin=="animate" && s.name=="open_animation")action="close";
        if (showcase && s.plugin == "blur") action = "blur";
        if (auto plan = scene(s)) action = plan->action;
        target_id = 0; cube_started = false;
        window_title = "Wayfire Demo — " + s.key() + " " + std::to_string(wf::get_current_time());
        std::vector<std::string> args{"--window", action, window_title};
        if (transparency_plugin(s.plugin)) {
            auto mode = binding(s.plugin + "/mode");
            auto color = wf::get_core().config->get_option<wf::color_t>(s.plugin + "/color");
            if (color) {
                auto rgb = color->get_value();
                for (double channel : {rgb.r, rgb.g, rgb.b}) {
                    args.push_back(std::to_string(mode == "light" ? 1.0 : mode == "dark" ? 0.0 : channel));
                }
            }
        }
        window_control = launch_helper(args);
    }
    wf::json_t output_args() {
        wf::json_t args; if (output) args["output-id"] = output->get_id(); return args;
    }
    void restore() {
        close_window();
        if (!activated_effect.empty()) {
            if (output && output->is_plugin_active(activated_effect))
                ipc->call_method(activated_effect + "/toggle", output_args());
            activated_effect.clear();
        }
        if (open_effect) {
            if (open_effect->get_value_str() == temporary_open) open_effect->set_value_str(previous_open);
            open_effect.reset();
        }
        if (changed) {
            // A user/config reload may supersede our temporary value. Preserve that new value.
            if (changed->get_value_str() == applied) changed->set_value_str(original);
            changed.reset();
        }
        for (auto it = preset_changes.rbegin(); it != preset_changes.rend(); ++it)
            if (it->option->get_value_str() == it->after) it->option->set_value_str(it->before);
        preset_changes.clear();
        if (random_mode) {
            if (random_mode->get_value_str() == "false") random_mode->set_value_str("true");
            random_mode.reset();
        }
    }
    void stop_recording() {
        record_monitor.disconnect();
        if (recorder_control >= 0) { close(recorder_control); recorder_control = -1; }
    }
    bool start_recording(const demo::Setting& s, const std::string& from, const std::string& to) {
        if (!recording) return true;
        std::error_code ec;
        if (session_dir.empty()) {
            auto base = record_dir.value();
            if (base.empty()) {
                auto home = getenv("HOME");
                if (!home) return false;
                base = std::string(home) + "/Videos/Wayfire-Demo";
            }
            auto now = std::time(nullptr); std::tm tm{}; localtime_r(&now, &tm);
            std::ostringstream name; name << std::put_time(&tm, "%Y%m%d-%H%M%S") << '-' << getpid() << '-' << wf::get_current_time();
            session_dir = base + "/" + name.str();
        }
        std::filesystem::create_directories(session_dir, ec); if (ec) return false;
        if (!sequence) {
            std::ofstream coverage(session_dir + "/coverage.txt");
            std::istringstream enabled(binding("core/plugins"));
            for (std::string plugin; enabled >> plugin;) {
                auto count = std::count_if(tour.begin(), tour.end(), [&](auto i) { return catalog[i].plugin == plugin; });
                coverage << plugin << "\t" << count << " planned segment(s)";
                if (!count) {
                    if (!filter.value().empty() && plugin != filter.value()) coverage << " (outside selected filter)";
                    else if (plugin == "extra-animations") coverage << " (registered effects appear under Animate)";
                    else if (plugin == "view-shot") coverage << " (saves a file and runs the configured capture command)";
                    else if (plugin == "window-rules") coverage << " (rules depend on matching client windows)";
                    else if (plugin == "obs" || plugin == "filters") coverage << " (compatible effect methods unavailable)";
                    else if (scenes.count(plugin) || transparency_plugin(plugin)) coverage << " (check metadata, bindings, workspace layout and renderer)";
                    else coverage << " (no automatic scene selected)";
                }
                coverage << "\n";
            }
        }
        std::ostringstream name; name << std::setw(4) << std::setfill('0') << ++sequence << '-' << slug(s.plugin) << '-' << slug(s.name) << (s.selected_effect.empty() ? "" : "-" + slug(s.selected_effect)) << ".mkv";
        segment_path = session_dir + "/" + name.str();
        recorder_control = launch_helper({segment_path, output->handle->name, s.plugin, s.name, from, to, recorder_backend.value()});
        return recorder_control >= 0;
    }
    std::string recorder_status() {
        if (!recording || segment_path.empty()) return "recording";
        auto p = std::filesystem::path(segment_path); p.replace_extension(".status");
        std::ifstream in(p); std::string s; in >> s; return s;
    }
    void monitor_recording() {
        if (!running || recorder_control < 0) return;
        if (recorder_status() == "failed") {
            timer.disconnect(); restore(); stop_recording(); stop_shell(); running = false;
            show("DEMO • Recording failed\nTour stopped\nSee the segment .log and .json files");
            return;
        }
        record_monitor.set_timeout(250, [this] { monitor_recording(); });
    }
    void ipc_scene(int attempt = 0) {
        auto& s = catalog[tour[index]];
        if (!target_id) {
            if (attempt < 35) pulse_timer.set_timeout(60, [this, attempt] { ipc_scene(attempt + 1); });
            else gesture_busy = false;
            return;
        }
        auto apply = [this, s](bool reset) {
            wf::json_t args;
            args["view-id"] = target_id;
            if (s.plugin == "filters") {
                args["shader-path"] = (std::filesystem::path(DEMO_RECORDER_HELPER).parent_path() / "sample.frag").string();
                return ipc->call_method(reset ? "wf/filters/unset-view-shader" : "wf/filters/set-view-shader", args);
            }
            args["duration"] = 800;
            args[s.name] = reset ? 1.0 : 0.25;
            return ipc->call_method("wf/obs/set-view-" + s.name, args);
        };
        auto result = apply(false);
        if (result.has_member("error")) {
            show(header(s) + "\nPreview unavailable: " + result["error"].as_string());
            gesture_busy = false; return;
        }
        pulse_timer.set_timeout(2200, [this, apply] {
            apply(true);
            pulse_timer.set_timeout(1200, [this] { gesture_busy = false; });
        });
    }
    void keyboard_scene(int attempt = 0) {
        auto active = wf::get_core().seat->get_active_view();
        if (!active || active->get_title() != window_title || active->get_output() != output) {
            if (attempt < 35) pulse_timer.set_timeout(60, [this, attempt] { keyboard_scene(attempt + 1); });
            else gesture_busy = false;
            return;
        }
        auto b = keyboard_binding(binding(catalog[tour[index]].key()));
        if (!b) { gesture_busy = false; return; }
        if (action == "workspace") workspace_origin = output->wset()->get_current_workspace();
        hold_modifiers(b->get_modifiers());
        key(b->get_key(), true); key(b->get_key(), false);
        auto timing = wf::option_type::from_string<wf::animation_description_t>(binding(catalog[tour[index]].plugin + "/duration"));
        int settle = timing ? std::max(1600, timing->length_ms + 400) : 1600;
        pulse_timer.set_timeout(action == "switch" ? 1500 : 250, [this, settle] {
            release_modifiers();
            pulse_timer.set_timeout(settle, [this, settle] {
                if (workspace_origin) output->wset()->request_workspace(*workspace_origin);
                workspace_origin.reset();
                pulse_timer.set_timeout(settle, [this] { gesture_busy = false; });
            });
        });
    }
    std::optional<std::string> preview_value(const demo::Setting& s) {
        if(s.name=="panel_controls")return original;
        if ((s.plugin == "pixdecor" || s.plugin == "pixpanel") && !s.selected_effect.empty()) return s.selected_effect;
        return showcase ? std::optional<std::string>(original) : demo::preview(s, original);
    }
    using config_option = std::shared_ptr<wf::config::option_base_t>;
    struct PresetChange { config_option option; std::string before, after; };
    std::vector<PresetChange> preset_changes;
    bool apply_preset(const demo::Setting& s) {
        std::vector<PresetChange> validated;
        for (const auto& [name, value] : s.preset) {
            auto opt = wf::get_core().config->get_option("pixdecor/" + name);
            if (!opt) continue; // A preset can include options from another Pixdecor release.
            auto before = opt->get_value_str();
            if (before == value) continue;
            auto check = opt->clone_option();
            if (!check->set_value_str(value)) return false;
            auto normalized = check->get_value_str();
            if (normalized != before) validated.push_back({opt, before, normalized});
        }
        for (auto& item : validated) {
            if (!item.option->set_value_str(item.after)) return false;
            preset_changes.push_back(std::move(item));
        }
        return true;
    }
    std::shared_ptr<wf::config::option_base_t> random_mode;
    void apply_step() {
        if (!running || tour.empty()) return;
        auto& s = catalog[tour[index]];
        auto status = recorder_status();
        if (recording && status != "recording") {
            if (status == "failed" || ++readiness_attempts > 25) {
                stop_recording(); stop_shell(); running = false;
                show("DEMO • Recording failed\nPreview cancelled; settings unchanged\nCheck " + short_text(segment_path, 85));
                return;
            }
            timer.set_timeout(200, [this] { apply_step(); }); return;
        }
        auto opt = current_option(s);
        if (!opt || opt->get_value_str() != original) { finish_step(); return; }
        auto candidate = preview_value(s);
        if (!s.preset.empty() && !apply_preset(s)) {
            show(header(s) + "\nCould not apply preset " + s.selected_effect);
            timer.set_timeout(1600, [this] { finish_step(); }); return;
        }
        if (!candidate || (*candidate != original && !opt->set_value_str(*candidate))) { finish_step(); return; }
        if (*candidate != original) changed = opt;
        if ((s.plugin == "pixdecor" && s.name == "effect_type") || (s.plugin == "pixpanel" && s.name == "material")) {
            auto mode = wf::get_core().config->get_option(s.plugin+"/random_effects");
            if (mode && mode->get_value_str() == "true" && mode->set_value_str("false")) random_mode = mode;
        }
        applied = opt->get_value_str();
        if (!showcase && !s.required_effect.empty()) {
            open_effect = wf::get_core().config->get_option("animate/open_animation");
            if (open_effect) {
                previous_open = open_effect->get_value_str();
                temporary_open = s.required_effect;
                open_effect->set_value_str(temporary_open);
            }
        }
        if (recording) monitor_recording();
        open_window();
        pulse_timer.set_timeout(700, [this] {
            if (!running || paused) return;
            auto& s = catalog[tour[index]];
            if(action=="panel_controls"){gesture_busy=true;panel_controls(0);return;}
            if (s.type == "ipc") { gesture_busy = true; ipc_scene(); return; }
            if (action == "switch" || action == "key" || action == "focus" || action == "workspace") {
                gesture_busy = true; keyboard_scene(); return;
            }
            if (action == "display" || action == "placement" || action == "blur") return;
            if (action != "open") { gesture_busy = true; gesture(0); return; }
            if (s.plugin == "vertical_kube" || s.plugin == "cube" || s.plugin == "fisheye" ||
                s.plugin == "mag" || s.plugin == "invert" || s.plugin == "zoom" || s.plugin == "dancefloor") {
                gesture_busy = true; effect_gesture(0); return;
            }
            if ((s.plugin == "scale" || s.plugin == "expo") && !output->is_plugin_active(s.plugin)) {
                ipc->call_method(s.plugin + "/toggle", output_args());
                if (output->is_plugin_active(s.plugin)) activated_effect = s.plugin;
            }
        });
        output->render->damage_whole();
        timer.set_timeout(std::max(action == "drag" ? 3200 : 2000, std::clamp(int(duration), 2, 30) * 1000), [this] { finish_step(); });
    }
    void finish_step() {
        if (gesture_busy || animating() || (cube_started && output && output->is_plugin_active("cube"))) {
            timer.set_timeout(100, [this] { finish_step(); }); return;
        }
        close_window();
        // Keep the temporary setting through the test window's close animation.
        timer.set_timeout(350, [this] { finish_close(); });
    }
    void finish_close() {
            if (animating()) { timer.set_timeout(100, [this] { finish_close(); }); return; }
            if(output){
                init_pointer();auto layout=output->get_layout_geometry();
                auto cursor=wf::get_core().get_cursor_position();
                motion(layout.x+layout.width*.5-cursor.x,layout.y+layout.height*.5-cursor.y);
            }
            restore();

            timer.set_timeout(650, [this] {
                stop_recording();
                await_saved(0);
            });
    }
    void await_saved(int attempts) {
                if (!running) return;
                if (recording && !segment_path.empty() && recorder_status() != "complete") {
                    if (attempts > 250 || recorder_status() == "failed") {
                        stop(); return;
                    }
                    timer.set_timeout(100, [this, attempts] { await_saved(attempts + 1); }); return;
                }
                if (++index >= tour.size()) {
                    if(recording && join_clips && !session_dir.empty()){
                        std::vector<std::string> args{"--join",session_dir};
                        for(auto step:tour){
                            const auto& plugin=catalog[step].plugin;
                            if(std::find(args.begin()+2,args.end(),plugin)==args.end())args.push_back(plugin);
                        }
                        int control=launch_helper(args);
                        if(control>=0)close(control);
                    }
                    running = false;
                    remove_label();
                    stop_shell();
                } else begin_step();
    }
    void begin_step() {
        timer.disconnect(); restore(); stop_recording();
        if (!running || tour.empty()) return;
        auto& s = catalog[tour[index]];
        auto opt = current_option(s);
        if (browsing) {
            show(header(s) + "\n" + (opt ? short_text(opt->get_value_str()) : "Not present in running configuration") +
                "\n" + (loaded(s.plugin) ? "Enabled" : "Not enabled") + " • " + short_text(s.description, 75) +
                "\nSuper+Alt+F9 next • Shift+F9 next plugin • F8 close");
            return;
        }
        if (!loaded(s.plugin) || !opt) { advance(1); return; }
        init_pointer();
        auto layout=output->get_layout_geometry(), current=output->get_relative_geometry();
        auto cursor=wf::get_core().get_cursor_position();
        motion(layout.x+current.width*.5-cursor.x,layout.y+current.height*.5-cursor.y);
        original = opt->get_value_str(); auto candidate = preview_value(s);
        if (!candidate) { advance(1); return; }
        show(demo::effect_title(s), true);
        if (!start_recording(s, original, showcase && !s.selected_effect.empty() ? s.selected_effect : *candidate)) {
            running = false; stop_shell(); show("DEMO • Could not start recorder\nSettings unchanged; check recording directory and helper installation"); return;
        }
        readiness_attempts = 0;
        timer.set_timeout(recording ? 800 : 400, [this] { apply_step(); });
    }
    void advance(int direction) {
        if (!running || tour.empty()) return;
        timer.disconnect(); restore(); stop_recording(); paused = false;
        if (direction > 0 && index + 1 >= tour.size()) { stop(); return; }
        index = direction < 0 ? (index ? index - 1 : 0) : index + 1;
        begin_step();
    }
    void stop_shell() {
        if (shell_control >= 0) { close(shell_control); shell_control = -1; }
    }
    void stop() {
        running = false; paused = false;
        timer.disconnect(); restore(); stop_recording(); stop_shell(); remove_label(); output = nullptr;
    }
    void start(bool browse_only) {
        stop(); browsing = browse_only; showcase = !vary_settings.value();
        output = wf::get_core().seat->get_active_output(); if (!output) return;
        if (!browsing && software_only() && loaded("pixdecor")) {
            show("DEMO • Pixdecor needs a GPU-rendered Wayfire session to decorate the sample window");
            timer.set_timeout(6000, [this] { remove_label(); }); return;
        }
        build_tour(); index = 0; session_dir.clear(); sequence = 0;
        if (tour.empty()) {
            show("DEMO • No eligible settings\nEnable a supported effect or clear demo/plugin_filter\nSuper+Alt+F7 browses all XML settings");
            timer.set_timeout(6000, [this] { remove_label(); }); return;
        }
        running = true;
        if (!showcase && !browsing && desktop_shell) {
            shell_control = launch_helper({"--shell"});
            show("DEMO • Preparing desktop\nStarting the normal wallpaper…");
            timer.set_timeout(1500, [this] { begin_step(); });
        } else begin_step();
    }
    wf::activator_callback cb_toggle = [this] (const auto&) { if (running || label) stop(); else start(false); return true; };
    wf::activator_callback cb_browse = [this] (const auto&) { start(true); return true; };
    wf::activator_callback cb_next = [this] (const auto&) { advance(1); return running; };
    wf::activator_callback cb_previous = [this] (const auto&) { advance(-1); return running; };
    wf::activator_callback cb_plugin = [this] (const auto&) {
        if (!running || tour.empty()) return false;
        auto name = catalog[tour[index]].plugin;
        while (index + 1 < tour.size() && catalog[tour[index + 1]].plugin == name) ++index;
        advance(1); return true;
    };
    wf::activator_callback cb_pause = [this] (const auto&) {
        if (!running || browsing) return false;
        if (paused) { paused = false; begin_step(); }
        else { paused = true; timer.disconnect(); restore(); stop_recording(); show("DEMO • Paused\nSegment finished\nSuper+Alt+F10 resumes this setting in a new segment"); }
        return true;
    };
    wf::signal::connection_t<wf::output_pre_remove_signal> output_removed = [this] (auto *ev) { if (ev->output == output) stop(); };
  public:
    void init() override {
        ipc->register_method("demo/start", [this] (auto) { start(false); return wf::ipc::json_ok(); });
        ipc->register_method("demo/stop", [this] (auto) { stop(); return wf::ipc::json_ok(); });
        ipc->register_method("demo/status", [this] (auto) {
            wf::json_t r; r["running"] = running; r["paused"] = paused;
            r["segments"] = sequence; r["directory"] = session_dir;
            r["setting"] = tour.empty() || index >= tour.size() ? "" : catalog[tour[index]].key();
            r["original"] = original; r["applied"] = applied;
            r["temporary"] = bool(changed) || bool(random_mode) || !preset_changes.empty(); return r;
        });
        wf::get_core().connect(&style_sample);
        wf::get_core().connect(&placed);
        auto& b = wf::get_core().bindings;
        b->add_activator(toggle, &cb_toggle); b->add_activator(next, &cb_next);
        b->add_activator(previous, &cb_previous); b->add_activator(next_plugin, &cb_plugin);
        b->add_activator(pause, &cb_pause); b->add_activator(browse, &cb_browse);
        wf::get_core().output_layout->connect(&output_removed);
        if (auto_start) start_timer.set_timeout(1500, [this] { start(false); });
    }
    void fini() override {
        style_sample.disconnect(); placed.disconnect(); start_timer.disconnect(); stop(); output_removed.disconnect();
        for (auto method : {"demo/start", "demo/stop", "demo/status"}) ipc->unregister_method(method);
        for (auto cb : {&cb_toggle, &cb_next, &cb_previous, &cb_plugin, &cb_pause, &cb_browse}) wf::get_core().bindings->rem_binding(cb);
    }
};
DECLARE_WAYFIRE_PLUGIN(demo_plugin)
