#pragma once
// The check of a Hub version its vendor-signed bundle installed (docs/development.md, "Packaging"), with the system's checks as a value.
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "jage/build/codesign.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/build/package_io.hpp"

namespace jage::build::detail {

[[nodiscard]] bool signed_hub_folder(const std::string& folder);

// What check_hub_bundle asks of the system: codesign against a requirement, Gatekeeper, the sealed JageHubVersion (into `answer`).
enum class HubProbe : std::uint8_t { Requirement, Gatekeeper, Version };
using HubBundleCode = std::function<codesign::Verdict(HubProbe probe, std::string_view bundle, std::string_view requirement, std::string& answer)>;
// The system's own: codesign::verify_requirement, codesign::gatekeeper_accepts and plutil, each judged by its exit code.
[[nodiscard]] codesign::Verdict hub_bundle_probe(HubProbe probe, std::string_view bundle, std::string_view requirement, std::string& answer);
// The bundle of `version` signed by `team` (kHubTestAdHocTeam: ad hoc, no Apple anchor) and accepted by Gatekeeper, its version that of the
// folder; nothing in the folder but the bundle and bin/jage-hub to its program. False with `error` when no team is named.
[[nodiscard]] bool check_hub_bundle(const std::string& folder, std::string_view version, std::string_view team, const HubBundleCode& code,
                                    std::vector<std::string>& mismatches, HubVerifyCount& count, std::string& error);

// Whether `name` is on the pack_hub query allowlist (`build_tree` admits the build-tree test inputs JAGE_HUB_TEST_KEYS and JAGE_HUB_TEST_TEAM).
[[nodiscard]] bool hub_query_variable_allowed(std::string_view name, bool build_tree) noexcept;
// Exact child environment for querying a Hub root program: only the allowlisted variables, never any secret variable.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> hub_query_environment();

}  // namespace jage::build::detail
