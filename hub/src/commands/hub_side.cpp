#include "commands/hub_side.hpp"

#include <string>
#include <utility>

#include "jage/core/json.hpp"

namespace jage::hub {

std::span<const HubSideLine> hub_side() {
    static const HubSideLine lines[] = {
        {{"open"}, 0, {"--page", "--project", "--engine"}, {}},
        {{"project", "add"}, 1, {"--engine"}, {"--opened"}},
    };
    return lines;
}

std::string hub_side_json() {
    namespace j = core::json;
    const auto words = [](const std::vector<std::string_view>& list) {
        j::Array a;
        for (const std::string_view w : list) a.emplace_back(w);
        return j::Value(std::move(a));
    };
    j::Array out;
    for (const HubSideLine& l : hub_side()) {
        j::Object o;
        o.emplace_back("command", words(l.command));
        o.emplace_back("positionals", j::Value(l.positionals));
        o.emplace_back("options", words(l.options));
        o.emplace_back("flags", words(l.flags));
        out.emplace_back(std::move(o));
    }
    return j::write(j::Value(std::move(out)));
}

}  // namespace jage::hub
