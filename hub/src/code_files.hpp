#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// What counts as code in a JAGE Hub folder: the walk, Mach-O and PE files by their head or name.
namespace jage::hub {

struct TreeEntry {
    std::string rel;
    bool link = false;
};
// every file and link below `folder` by relative path, folders walked, never followed through a link
[[nodiscard]] bool walk(const std::string& folder, const std::string& rel, std::vector<TreeEntry>& out);
[[nodiscard]] std::array<std::uint8_t, 4> head_of(const std::string& file);
[[nodiscard]] bool mach_o(const std::array<std::uint8_t, 4>& h);
// a Windows program or library by its name, whatever its head
[[nodiscard]] bool pe_name(std::string_view rel);
[[nodiscard]] bool pe_head(const std::array<std::uint8_t, 4>& h);
// The certificate table of a Windows program (PE data directory 4): None names no bytes at all, Present any signature whoever made it.
enum class PeSignature : std::uint8_t { None, Present, NoProgram };
[[nodiscard]] PeSignature pe_signature(const std::string& file);

}  // namespace jage::hub
