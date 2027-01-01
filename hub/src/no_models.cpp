// The Hub shows pictures and text, never a model: these two take the place of the engine's FBX reader and writer, so neither is linked (docs/development.md "Packaging").
#include "jage/assets/model.hpp"

namespace jage::assets {

bool load_fbx(std::span<const std::uint8_t>, Model&, std::string& error) {
    error = "JAGE Hub reads no models";
    return false;
}

std::vector<std::uint8_t> save_fbx(const Model&, const ExportOptions&) { return {}; }

}  // namespace jage::assets
