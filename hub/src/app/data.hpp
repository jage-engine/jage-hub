#pragma once
#include <string>
#include <string_view>

namespace jage::hub {

// share/jage-hub in the bundle's Resources, beside bin/ or beside the executable; empty when none holds hub.uss.
[[nodiscard]] std::string find_data_directory();

// Checks the window's files and that the canvas set answers every canvas request, then points the shader library at the set.
[[nodiscard]] bool prepare_data(std::string_view data, std::string_view state, std::string& error);

}  // namespace jage::hub
