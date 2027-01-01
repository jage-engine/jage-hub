#include "jage/build/hub_package.hpp"

#include <algorithm>

#include "jage/platform/process.hpp"

namespace jage::build::distribution {
SigningKey hub_development_key() {
    SigningKey k;
    k.seed = core::sha256(std::string_view("JAGE development JAGE Hub package key; published in the engine source")).bytes;
    return k;
}

std::string hub_key_id(std::string_view public_key) { return std::string(public_key.substr(0, 16)); }

std::vector<HubKey> hub_key_list(std::string_view compiled, bool build_tree, std::string_view test_keys) {
    const auto split = [](std::string_view list) {
        std::vector<HubKey> out;
        while (!list.empty() && out.size() < kHubKeysMax) {
            const std::size_t comma = list.find(',');
            const std::string_view k = list.substr(0, comma);
            if (k.size() == 64) out.push_back(HubKey{std::string(k), hub_key_id(k), false});
            list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
        }
        return out;
    };
    std::vector<HubKey> keys = split(compiled);
    if (!keys.empty() || !build_tree) return keys;
    const std::string dev = hub_development_key().public_hex();
    keys = split(test_keys);
    for (HubKey& k : keys) k.development = k.public_key == dev;
    if (!keys.empty()) return keys;
    return {HubKey{dev, hub_key_id(dev), true}};
}

bool hub_keys_compiled() { return !hub_key_list(JAGE_HUB_PUBLIC_KEY, false, {}).empty(); }

std::string hub_team_rule(std::string_view compiled, bool build_tree, std::string_view test_team) {
    const auto team = [](std::string_view t) { return t.size() == 10 && std::all_of(t.begin(), t.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }); };
    if (!compiled.empty()) return team(compiled) ? std::string(compiled) : std::string();
    if (!build_tree) return {};
    return team(test_team) || test_team == kHubTestAdHocTeam ? std::string(test_team) : std::string();
}

std::string hub_vendor_team() {
    std::string test;
    const bool tree = engine_in_build_tree();
    if (tree) (void)platform::get_env("JAGE_HUB_TEST_TEAM", test);
    return hub_team_rule(JAGE_HUB_APPLE_TEAM_ID, tree, test);
}

std::vector<HubKey> trusted_hub_keys() {
    std::string test;
    const bool tree = engine_in_build_tree();
    if (tree) (void)platform::get_env("JAGE_HUB_TEST_KEYS", test);
    return hub_key_list(JAGE_HUB_PUBLIC_KEY, tree, test);
}

}  // namespace jage::build::distribution
