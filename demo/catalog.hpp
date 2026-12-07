#pragma once
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace demo {
struct Setting {
    std::string selected_effect, required_effect;
    std::string plugin, plugin_label, name, label, type, description;
    std::vector<std::string> choices;
    std::map<std::string, std::string> preset;
    std::optional<double> minimum, maximum;
    std::string key() const { return plugin + "/" + name; }
};
inline std::string effect_title(const Setting& s) {
    auto words = [](std::string value) {
        bool start = true;
        for (char& c : value) {
            if (c == '_' || c == '-') c = ' ';
            if (start) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            start = c == ' ';
        }
        return value;
    };
    if (s.plugin == "animate" || s.plugin == "extra-animations") {
        auto effect = s.selected_effect.empty() ? s.required_effect : s.selected_effect;
        return effect.empty() ? "Animation" : "Animation " + words(effect);
    }
    if (s.plugin == "pixpanel" && !s.selected_effect.empty()) return "Pixpanel " + words(s.selected_effect);
    if (s.plugin == "pixdecor" && !s.selected_effect.empty())
        return !s.preset.empty() ? s.selected_effect :
            s.selected_effect == "none" ? "Pixdecor" : words(s.selected_effect);
    if (s.plugin == "obs") return words(s.name);
    if (s.plugin == "wm-actions" && s.name == "toggle_fullscreen") return "Fullscreen";
    if (s.plugin == "wrot") return s.name == "activate-3d" ? "3D Rotation" : "Window Rotation";
    return s.plugin_label.empty() ? words(s.plugin) : s.plugin_label;
}
inline std::string prop(xmlNode *n, const char *key) {
    auto p = xmlGetProp(n, BAD_CAST key);
    std::string s = p ? reinterpret_cast<char*>(p) : "";
    xmlFree(p); return s;
}
inline std::string content(xmlNode *n) {
    auto p = xmlNodeGetContent(n);
    std::string s = p ? reinterpret_cast<char*>(p) : "";
    xmlFree(p); return s;
}
inline std::string child(xmlNode *n, const char *key) {
    for (auto c = n->children; c; c = c->next)
        if (xmlStrEqual(c->name, BAD_CAST key)) return content(c);
    return "";
}
inline std::optional<double> number(const std::string& s) {
    try { size_t end; double n = std::stod(s, &end);
        if (end == s.size() && std::isfinite(n)) return n;
    } catch (...) {} return {};
}
inline std::vector<std::string> directories() {
    std::vector<std::string> dirs;
    if (auto p = getenv("WAYFIRE_PLUGIN_XML_PATH")) {
        std::istringstream in(p); std::string s;
        while (std::getline(in, s, ':')) if (!s.empty()) dirs.push_back(s);
    }
    std::string base;
    if (auto p = getenv("XDG_DATA_HOME")) base = p;
    else if (auto p = getenv("HOME")) base = std::string(p) + "/.local/share";
    if (!base.empty()) {
        dirs.push_back(base + "/wayfire/plugin-manager/install/share/wayfire/metadata");
        dirs.push_back(base + "/wayfire/metadata");
    }
    dirs.push_back(DEMO_METADATA_DIR);
    return dirs;
}
inline void collect(xmlNode *n, const std::string& plugin, const std::string& label,
                    std::map<std::string, Setting>& result) {
    for (; n; n = n->next) {
        if (n->type != XML_ELEMENT_NODE) continue;
        if (xmlStrEqual(n->name, BAD_CAST "option")) {
            Setting s; s.plugin = plugin; s.plugin_label = label;
            s.name = prop(n, "name"); s.label = child(n, "_short");
            s.type = prop(n, "type"); s.description = child(n, "_long");
            s.minimum = number(child(n, "min")); s.maximum = number(child(n, "max"));
            for (auto c = n->children; c; c = c->next)
                if (xmlStrEqual(c->name, BAD_CAST "desc")) {
                    auto v = child(c, "value"); if (!v.empty()) s.choices.push_back(v);
                }
            if (s.label.empty()) s.label = s.name;
            if (!s.name.empty()) result.emplace(s.key(), s);
        } else collect(n->children, plugin, label, result);
    }
}
inline std::vector<Setting> scan(const std::vector<std::string>& dirs = directories()) {
    std::map<std::string, Setting> result;
    for (auto& dir : dirs) {
        std::error_code ec;
        std::vector<std::filesystem::path> files;
        for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".xml") files.push_back(it->path());
        std::sort(files.begin(), files.end());
        for (auto& file : files) {
            auto doc = xmlReadFile(file.c_str(), nullptr, XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
            if (!doc) continue;
            auto root = xmlDocGetRootElement(doc);
            if (root) for (auto n = root->children; n; n = n->next) {
                if (!xmlStrEqual(n->name, BAD_CAST "plugin")) continue;
                auto name = prop(n, "name"), label = child(n, "_short");
                if (name.empty() || name == "demo") continue;
                if (label.empty()) label = name;
                collect(n->children, name, label, result);
            }
            xmlFreeDoc(doc);
        }
    }
    std::vector<Setting> out;
    for (auto& [key, value] : result) out.push_back(value);
    return out;
}
inline std::map<std::string, std::map<std::string, std::string>> pixdecor_presets() {
    std::filesystem::path root;
    if (auto xdg = getenv("XDG_CONFIG_HOME"); xdg && *xdg) root = xdg;
    else if (auto home = getenv("HOME")) root = std::filesystem::path(home) / ".config";
    if (root.empty()) return {};
    std::map<std::string, std::map<std::string, std::string>> presets;
    auto trim = [](const std::string& value) {
        auto first = value.find_first_not_of(" \t\r");
        return first == std::string::npos ? std::string() :
            value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
    };
    std::error_code ec;
    for (std::filesystem::directory_iterator it(root / "wayfire/presets/plugins/pixdecor", ec), end;
         !ec && it != end; it.increment(ec)) {
        auto file = it->path();
        if (file.extension() != ".ini" || !it->is_regular_file(ec)) continue;
        std::ifstream input(file);
        std::string section, line;
        std::map<std::string, std::string> values;
        while (std::getline(input, line)) {
            line = trim(line);
            if (line.empty() || line.front() == '#' || line.front() == ';') continue;
            if (line.front() == '[') { section = line; continue; }
            auto eq = line.find('=');
            if (section != "[pixdecor]" || eq == std::string::npos) continue;
            auto key = trim(line.substr(0, eq));
            if (key.empty() || key.find('/') != std::string::npos) continue;
            auto value = trim(line.substr(eq + 1));
            if (value.rfind("\\#", 0) == 0) value.erase(0, 1);
            values[key] = value;
        }
        if (!values.empty()) presets[file.stem().string()] = std::move(values);
    }
    return presets;
}
inline std::vector<std::string> pixdecor_styles(const Setting& s, const std::string& current) {
    std::vector<std::string> values;
    if (!current.empty()) values.push_back(current);
    for (const auto& choice : s.choices)
        if (!choice.empty() && std::find(values.begin(), values.end(), choice) == values.end())
            values.push_back(choice);
    return values;
}
// Explicit visual-only numeric previews. Unrecognised settings remain browsable.
inline std::optional<std::string> preview(const Setting& s, const std::string& old) {
    static const std::map<std::string, std::pair<double,double>> ranges = {
        {"move/snap_threshold", {10, 40}}, {"move/preview_border_width", {2, 8}},
        {"dancefloor/kick_amplitude", {0.04, 0.12}}, {"dancefloor/snare_angle", {1, 4}},
        {"vertical_kube/zoom", {0.65, 0.9}}, {"cube/zoom", {0.65, 0.9}},
        {"wobbly/friction", {2.0, 5.0}}, {"wobbly/spring_k", {5.0, 12.0}},
        {"wobbly/grid_resolution", {4, 8}},
        {"decoration/border_size", {2, 10}}, {"decoration/title_height", {24, 48}},
        {"decoration/font_size", {10, 18}},
        {"blur/iterations", {1, 3}}, {"blur/offset", {1, 4}},
        {"blur/saturation", {0.5, 1.0}},
        {"fisheye/radius", {150, 300}}, {"fisheye/zoom", {1.2, 2.0}},
        {"zoom/speed", {0.01, 0.025}}, {"mag/zoom_level", {50, 85}},
        {"expo/offset", {10, 40}}, {"expo/scale_factor", {0.7, 0.9}},
        {"scale/spacing", {20, 60}}, {"scale/title_font_size", {14, 24}},
        {"animate/fire_particle_size", {8, 16}}, {"animate/fire_particles", {100, 250}}
    };
    if (!s.selected_effect.empty()) return s.selected_effect;
    if (s.key() == "invert/preserve_hue") return old == "true" ? "false" : "true";
    auto it = ranges.find(s.key());
    if (it != ranges.end() && (s.type == "double" || s.type == "int")) {
        auto n = number(old); if (!n) return {};
        auto [lo, hi] = it->second;
        double v = std::abs(*n - lo) > std::abs(*n - hi) ? lo : hi;
        if (s.minimum) v = std::max(v, *s.minimum);
        if (s.maximum) v = std::min(v, *s.maximum);
        if (std::abs(v - *n) < 0.00001) return {};
        std::ostringstream out; if (s.type == "int") out << int(v); else out << v;
        return out.str();
    }
    static const std::vector<std::string> visual = {"animate", "extra-animations", "decoration", "blur", "wobbly", "pixdecor", "metaldecor", "vertical_kube", "cube", "dancefloor"};
    if (std::find(visual.begin(), visual.end(), s.plugin) == visual.end()) return {};
    // Enumerations explicitly described in metadata, never free-form strings/commands.
    if (!s.choices.empty() && (s.type == "string" || s.type == "int")) {
        auto pos = std::find(s.choices.begin(), s.choices.end(), old);
        if (pos != s.choices.end()) ++pos;
        if (pos == s.choices.end()) pos = s.choices.begin();
        if (*pos != old) return *pos;
    }
    if (s.type == "color") return old == "0.15 0.65 0.95 1.0" ? "0.95 0.4 0.15 1.0" : "0.15 0.65 0.95 1.0";
    if (s.type == "animation" && s.name.find("startup") == std::string::npos)
        return old == "900ms linear" ? "300ms linear" : "900ms linear";
    return {};
}
}
