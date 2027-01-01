#pragma once
#include <algorithm>
#include <string>
#include <string_view>

#include "jage/ui/document.hpp"

namespace jage::hub {

// A child of `parent` with its type, name, classes (separated by spaces) and text; empty ones are left out.
inline ui::Element& add_child(ui::Element& parent, std::string_view type, std::string_view name, std::string_view classes, std::string_view text) {
    ui::Element& e = parent.add(ui::make_element(type));
    if (!name.empty()) e.set_name(name);
    std::size_t start = 0;
    while (start < classes.size()) {
        const std::size_t end = std::min(classes.find(' ', start), classes.size());
        if (end > start) e.add_class(classes.substr(start, end - start));
        start = end + 1;
    }
    if (!text.empty()) e.set_text(text);
    return e;
}

// What a ScrollView scrolls: its content child, which code fills as markup does; another element is its own.
inline ui::Element& scroll_content(ui::Element& view) {
    for (const auto& c : view.children())
        if (c->has_class("jage-scroll__content")) return *c;
    return view;
}

// A dropdown's choice text: its choices are joined by commas, so a comma of the text would split it.
inline std::string choice_word(std::string text) {
    std::replace(text.begin(), text.end(), ',', ' ');
    return text;
}

// The first 12 digits of a commit without its modules: a chip beside a text that names them.
inline std::string short_commit(std::string_view commit) { return std::string(commit.substr(0, commit.find("-m")).substr(0, 12)); }

}  // namespace jage::hub
