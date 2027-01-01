// Which process an id names now: ids are reused, so a kept id counts only with one of these.
#pragma once

#include <cstdint>
#include <string>

namespace jage::hub {

// When the process of `pid` started, as text of the system's own clock to compare for equality; empty when no process has it or the system does not tell.
[[nodiscard]] std::string process_started(std::uint32_t pid);
// The program the process of `pid` runs, with forward slashes; empty when no process has it or the system does not tell.
[[nodiscard]] std::string process_program(std::uint32_t pid);

}  // namespace jage::hub
