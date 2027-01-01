#pragma once
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace jage::hub {

// One command line an engine starts the Hub with: the Hub keeps both in every version.
struct HubSideLine {
    std::vector<std::string_view> command;
    int positionals = 0;
    std::vector<std::string_view> options, flags;
};
// `open` and `project add`, the Hub's side of the contract; tools/record_contract.py --hub-side writes them into tests/contract/hub.
[[nodiscard]] std::span<const HubSideLine> hub_side();
// The two lines as one JSON array, what `jage-hub --hub-side` prints.
[[nodiscard]] std::string hub_side_json();

}  // namespace jage::hub
