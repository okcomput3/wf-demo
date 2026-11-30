#include "catalog.hpp"
extern "C" {
#include <wlr/interfaces/wlr_pointer.h>
#include <wlr/interfaces/wlr_keyboard.h>
}
#include <linux/input-event-codes.h>
#include <wayfire/per-output-plugin.hpp>
#include <wayfire/config/config-manager.hpp>
#include <wayfire/option-wrapper.hpp>
#include <wayfire/seat.hpp>
#include <wayfire/workarea.hpp>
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
}
#include <wayfire/util.hpp>
#include <fcntl.h>
#include <unistd.h>
#include <fstream>
#include <iomanip>
#include <ctime>
#ifndef DEMO_RECORDER_HELPER
#define DEMO_RECORDER_HELPER "/way/wayfire/libexec/wayfire-demo-recorder.py"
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
    void update_text(const std::string& value, const wf::cairo_text_t::params& params,
        wf::geometry_t area, int margin) {
        wf::scene::damage_node(shared_from_this(), box);
        text.render_text(value, params);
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
    wf::option_wrapper_t<bool> recording{"demo/record"}, auto_start{"demo/auto_start"}, desktop_shell{"demo/desktop_shell"};
    wf::option_wrapper_t<std::string> record_dir{"demo/recording_directory"}, filter{"demo/plugin_filter"};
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
            auto opt = wf::get_core().config->get_option(s.key());
            if (!opt || !loaded(s.plugin)) continue;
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
    }
    void show(const std::string& text) {
        if (!output) return;
        if (!label) {
            label = std::make_shared<demo_text_node>();
            wf::scene::add_front(output->node_for_layer(wf::scene::layer::OVERLAY), label);
        }
        wf::scene::damage_node(label, label->get_bounding_box());
        auto area = output->workarea->get_workarea();
        float scale = output->get_scale();
        wf::cairo_text_t::params params(std::clamp(int(font_size), 10, 40),
            wf::color_t{0.025, 0.04, 0.065, 0.94}, wf::color_t{0.93, 0.96, 1.0, 1.0},
            scale, {std::max(80, int(area.width) - 32), std::max(40, int(area.height) / 2)}, true, true);
        label->update_text(text, params, area, int(margin));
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
    wf::signal::connection_t<wf::view_mapped_signal> placed = [this](auto *ev) {
        if (!running || !output || window_title.empty() || ev->view->get_title() != window_title) return;
        auto v = wf::toplevel_cast(ev->view);
        if (!v || v->get_output() != output) return;
        target_id = v->get_id();
        auto a = output->workarea->get_workarea(), g = v->get_pending_geometry();
        double bottom = label ? label->get_bounding_box().y : a.y + a.height * .65;
        g.width = std::min(g.width, std::max(1., a.width - 24));
        g.height = std::min(g.height, std::max(1., bottom - a.y - 32));
        g.x = a.x + (a.width - g.width) / 2;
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
    std::string hint(const demo::Setting& s) {
        if (!s.required_effect.empty()) return "Opening preview window with " + s.required_effect;
        if (s.plugin == "wobbly" || s.plugin == "move") return "Dragging the preview by its title bar";
        if (s.name.find("minimize") != std::string::npos) {
            auto effect = effects->effects.find(s.selected_effect);
            if (effect != effects->effects.end() && effect->second.default_duration) {
                auto length = effect->second.default_duration();
                if (length) {
                    std::ostringstream message;
                    message << "Click minimise • wait " << length->length_ms / 1000.0 << " s";
                    return message.str();
                }
            }
            return "Click minimise • wait until the animation finishes";
        }
        if (s.name.find("close") != std::string::npos) return "Clicking the close button";
        if (s.plugin == "animate" || s.plugin == "extra-animations") return "Automatic test-window open/close animation";
        if (s.plugin == "cube" || s.plugin == "vertical_kube") return "Hold the activation binding • drag sideways and tilt • release";
        if (s.plugin == "scale" || s.plugin == "expo") return "Automatic overview on test window";
        if (s.plugin == "zoom" || s.plugin == "fisheye" || s.plugin == "mag") return s.plugin == "zoom" ? "Hold modifier, scroll and pan" : "Toggle effect and slowly pan";
        return "Live visual setting preview";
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
    void gesture(int frame, int attempts = 0) {
        auto& core = wf::get_core();
        auto view = wf::toplevel_cast(core.seat->get_active_view());
        if (!view || !view->is_mapped() || view->get_output() != output || view->get_title() != window_title) {
            if (frame == 0 && attempts < 30)
                pulse_timer.set_timeout(30, [this, attempts] { gesture(0, attempts + 1); });
            else { if (pressed) button(false); gesture_busy = false; }
            return;
        }
        if (!frame) {
            init_pointer();
            origin = core.get_cursor_position();
            auto g = view->get_geometry(), layout = output->get_layout_geometry();
            auto margins = view->toplevel()->current().margins;
            aim = {layout.x + g.x + margins.left + (action == "drag" ? 240 : action == "close" ? 26 : 78),
                   layout.y + g.y + margins.top + 22};
        }
        double t = std::min(1., frame / 40.);
        wf::pointf_t target{origin.x + (aim.x - origin.x)*t, origin.y + (aim.y - origin.y)*t};
        if (frame > 50 && action == "drag") {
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
            button(true);
        }
        if (frame == (action == "drag" ? 140 : 57)) { button(false); gesture_busy = false; return; }
        pulse_timer.set_timeout(36, [this, frame] { gesture(frame + 1); });
    }
    void close_window() {
        pulse_timer.disconnect();
        if (pressed) button(false);
        undo_zoom();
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
        std::string command = "/usr/bin/python3 " + quote(DEMO_RECORDER_HELPER) +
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
        action = s.plugin == "wobbly" || s.plugin == "move" ? "drag" :
            s.name.find("minimize") != std::string::npos ? "minimize" :
            s.name.find("close") != std::string::npos ? "close" : "open";
        target_id = 0; cube_started = false;
        window_title = "Wayfire Demo — " + s.key() + " " + std::to_string(wf::get_current_time());
        window_control = launch_helper({"--window", action, window_title});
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
        std::ostringstream name; name << std::setw(4) << std::setfill('0') << ++sequence << '-' << slug(s.plugin) << '-' << slug(s.name) << (s.selected_effect.empty() ? "" : "-" + slug(s.selected_effect)) << ".mkv";
        segment_path = session_dir + "/" + name.str();
        recorder_control = launch_helper({segment_path, output->handle->name, s.plugin, s.name, from, to});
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
            show("DEMO • Recording failed\nOriginal setting restored; tour stopped\nSee the segment .log and .json files");
            return;
        }
        record_monitor.set_timeout(250, [this] { monitor_recording(); });
    }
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
        auto opt = wf::get_core().config->get_option(s.key());
        if (!opt || opt->get_value_str() != original) { finish_step(); return; }
        auto candidate = demo::preview(s, original);
        if (!candidate || (*candidate != original && !opt->set_value_str(*candidate))) { finish_step(); return; }
        changed = opt; applied = opt->get_value_str();
        if (!s.required_effect.empty()) {
            open_effect = wf::get_core().config->get_option("animate/open_animation");
            if (open_effect) {
                previous_open = open_effect->get_value_str();
                temporary_open = s.required_effect;
                open_effect->set_value_str(temporary_open);
            }
        }
        if (recording) monitor_recording();
        show(header(s) + "\n" + short_text(original, 32) + "  →  " + short_text(applied, 32) +
            "\n" + hint(s) + (shortcut(s).empty() || binding(shortcut(s)) == "none" ? "" : "  •  " + binding(shortcut(s))) + (recording ? "  •  REC" : "") +
            "\nStop " + binding("demo/toggle") + "  •  Next " + binding("demo/next"));
        open_window();
        pulse_timer.set_timeout(700, [this] {
            if (!running || !changed) return;
            auto& s = catalog[tour[index]];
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
            restore();
            if (output && !tour.empty()) show(header(catalog[tour[index]]) + "\nOriginal setting restored" + (recording ? "  •  REC" : ""));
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
                    running = false;
                    show("DEMO • Tour complete\nAll temporary settings restored\n" + (recording ? short_text(session_dir, 100) : "Recording disabled"));
                    timer.set_timeout(7000, [this] { remove_label(); stop_shell(); });
                } else begin_step();
    }
    void begin_step() {
        timer.disconnect(); restore(); stop_recording();
        if (!running || tour.empty()) return;
        auto& s = catalog[tour[index]];
        auto opt = wf::get_core().config->get_option(s.key());
        if (browsing) {
            show(header(s) + "\n" + (opt ? short_text(opt->get_value_str()) : "Not present in running configuration") +
                "\n" + (loaded(s.plugin) ? "Enabled" : "Not enabled") + " • " + short_text(s.description, 75) +
                "\nSuper+Alt+F9 next • Shift+F9 next plugin • F8 close");
            return;
        }
        if (!loaded(s.plugin) || !opt) { advance(1); return; }
        original = opt->get_value_str(); auto candidate = demo::preview(s, original);
        if (!candidate) { advance(1); return; }
        show(header(s) + "\nBefore: " + short_text(original) + "\n" + (recording ? "Starting segment recording…" : "Preparing preview…"));
        if (!start_recording(s, original, *candidate)) {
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
        stop(); browsing = browse_only;
        output = wf::get_core().seat->get_active_output(); if (!output) return;
        build_tour(); index = 0; session_dir.clear(); sequence = 0;
        if (tour.empty()) {
            show("DEMO • No eligible settings\nEnable a supported effect or clear demo/plugin_filter\nSuper+Alt+F7 browses all XML settings");
            timer.set_timeout(6000, [this] { remove_label(); }); return;
        }
        running = true;
        if (!browsing && desktop_shell) {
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
        else { paused = true; timer.disconnect(); restore(); stop_recording(); show("DEMO • Paused\nOriginal setting restored; segment saved\nSuper+Alt+F10 resumes this setting in a new segment"); }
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
            r["temporary"] = bool(changed); return r;
        });
        wf::get_core().connect(&placed);
        auto& b = wf::get_core().bindings;
        b->add_activator(toggle, &cb_toggle); b->add_activator(next, &cb_next);
        b->add_activator(previous, &cb_previous); b->add_activator(next_plugin, &cb_plugin);
        b->add_activator(pause, &cb_pause); b->add_activator(browse, &cb_browse);
        wf::get_core().output_layout->connect(&output_removed);
        if (auto_start) start_timer.set_timeout(1500, [this] { start(false); });
    }
    void fini() override {
        placed.disconnect(); start_timer.disconnect(); stop(); output_removed.disconnect();
        for (auto method : {"demo/start", "demo/stop", "demo/status"}) ipc->unregister_method(method);
        for (auto cb : {&cb_toggle, &cb_next, &cb_previous, &cb_plugin, &cb_pause, &cb_browse}) wf::get_core().bindings->rem_binding(cb);
    }
};
DECLARE_WAYFIRE_PLUGIN(demo_plugin)
