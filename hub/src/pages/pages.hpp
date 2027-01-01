#pragma once
#include <span>
#include <string_view>

namespace jage::hub {

// A page of the window: its id (the element names rail-<id> and page-<id>, `open --page <id>`) and its title.
struct Page {
    std::string_view id;
    std::string_view title;
};

// The rail's entries in order; the last one, About, sits at the rail's foot.
[[nodiscard]] std::span<const Page> pages() noexcept;
[[nodiscard]] const Page* find_page(std::string_view id) noexcept;
[[nodiscard]] std::string_view default_page() noexcept;

}  // namespace jage::hub
