#include "pages/pages.hpp"

namespace jage::hub {

namespace {
constexpr Page kPages[] = {
    {"projects", "Projects"}, {"new-project", "New project"}, {"engines", "Engines"}, {"platforms", "Platforms"},
    {"packages", "Packages"}, {"learn", "Learn"},             {"about", "About"},
};
}  // namespace

std::span<const Page> pages() noexcept { return kPages; }

const Page* find_page(std::string_view id) noexcept {
    for (const Page& p : kPages) if (p.id == id) return &p;
    return nullptr;
}

std::string_view default_page() noexcept { return kPages[0].id; }

}  // namespace jage::hub
