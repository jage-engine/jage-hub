#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace jage::hub {

// What <folder>/project.json says of itself, read without an engine, since a new machine has none.
struct ProjectFile {
    std::string name;     // cleaned, empty when the file has none or is no JSON object
    std::string version;  // the engine member's SemVer, empty when the file names no engine
    std::string commit;   // 7 to 40 lower-case hex digits with an optional module key; empty when the released version alone names the engine
    std::uint64_t revision = 0;  // the commit count of `commit`, 0 when unknown: order only
    std::string from, below;     // the SemVer range [from, below) whose engines may open the project too, empty without one
    std::string refusal;  // the engine member breaks the engine's rules, with the member named
    [[nodiscard]] bool names_engine() const noexcept { return !version.empty(); }
};
[[nodiscard]] ProjectFile read_project_file(std::string_view folder);

// Only the base commit can be abbreviated. The module keys must match in full.
[[nodiscard]] bool same_commit(std::string_view a, std::string_view b) noexcept;

// What an engine is to a project file that names one: the named engine (its commit, else its released version), one of the file's range that is
// not older, or another.
enum class PinAnswer : unsigned char { Named, Compatible, Another };
[[nodiscard]] PinAnswer pin_answer(const ProjectFile& file, std::string_view version, std::string_view commit, std::uint64_t revision);

}  // namespace jage::hub
