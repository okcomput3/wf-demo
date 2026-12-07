#include "catalog.hpp"
#include <cassert>
#include <fstream>
#include <iostream>
#include <set>
int main() {
    auto all = demo::scan();
    assert(!all.empty());
    std::set<std::string> keys, plugins;
    unsigned previews = 0;
    for (auto& s : all) {
        assert(keys.insert(s.key()).second); plugins.insert(s.plugin);
        if (demo::preview(s, "3")) ++previews;
        if (s.plugin == "core" || s.plugin == "command" || s.plugin == "output" || s.type == "activator")
            assert(!demo::preview(s, "3"));
    }
    demo::Setting style;
    style.choices = {"none", "smoke", "ink", "smoke"};
    assert((demo::pixdecor_styles(style, "ink") == std::vector<std::string>{"ink", "none", "smoke"}));
    demo::Setting s; s.plugin = "wobbly"; s.name = "friction"; s.type = "double";
    assert(demo::preview(s, "3") == "5");
    s.maximum = 4; assert(demo::preview(s, "3") == "4");
    s.minimum = 4; assert(!demo::preview(s, "4"));
    assert(!demo::preview(s, "nan"));
    assert(!demo::preview(s, "garbage"));
    assert(demo::scan({"/definitely/missing"}).empty());
    std::cout << "PASS: " << plugins.size() << " plugins, " << all.size()
              << " XML options, " << previews << " possible preview options; bounds and exclusions verified\n";
}
