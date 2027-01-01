#include "identity.hpp"

#include "code_files.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "state.hpp"

namespace jage::hub {

Identity compiled_identity(std::string_view state) {
    Identity id;
    id.version = std::string(hub_version());
    id.commit = std::string(hub_build_commit());
    id.engine_version = std::string(core::version_name());
    id.engine_commit = std::string(hub_engine_pin().substr(0, 12));
    id.editor_log = platform::join(platform::join(jage_folder(), "logs"), "editor.log");
    id.hub_log = log_path(state);
    id.keys = build::trusted_hub_keys();
    id.build_folder = hub_from_build_folder();
    id.setup_updates = core::build_platform().starts_with("windows") && build::hub_keys_compiled() && pe_signature(platform::executable_path()) != PeSignature::Present;
    return id;
}

bool hub_from_build_folder() {
    std::string named;
    return build::engine_in_build_tree() || (platform::get_env("JAGE_HUB", named) && !named.empty());
}

}  // namespace jage::hub
