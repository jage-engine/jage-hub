#include "code_files.hpp"

#include <algorithm>

#include "jage/platform/file.hpp"

namespace jage::hub {

bool walk(const std::string& folder, const std::string& rel, std::vector<TreeEntry>& out) {
    std::vector<platform::FileInfo> entries;
    if (!platform::list_directory(rel.empty() ? folder : platform::join(folder, rel), entries)) return false;
    for (const platform::FileInfo& e : entries) {
        const std::string r = rel.empty() ? e.name : rel + "/" + e.name;
        if (e.link) out.push_back(TreeEntry{r, true});
        else if (e.directory) { if (!walk(folder, r, out)) return false; }
        else out.push_back(TreeEntry{r, false});
    }
    return true;
}

std::array<std::uint8_t, 4> head_of(const std::string& file) {
    std::array<std::uint8_t, 4> head{};
    platform::MappedFile map;
    if (map.open(file)) std::copy_n(map.bytes().begin(), std::min<std::size_t>(head.size(), map.bytes().size()), head.begin());
    return head;
}

bool mach_o(const std::array<std::uint8_t, 4>& h) {
    constexpr std::array<std::array<std::uint8_t, 4>, 6> kMagic{{{0xfe, 0xed, 0xfa, 0xce}, {0xfe, 0xed, 0xfa, 0xcf}, {0xce, 0xfa, 0xed, 0xfe},
                                                                 {0xcf, 0xfa, 0xed, 0xfe}, {0xca, 0xfe, 0xba, 0xbe}, {0xbe, 0xba, 0xfe, 0xca}}};
    return std::find(kMagic.begin(), kMagic.end(), h) != kMagic.end();
}

bool pe_name(std::string_view rel) {
    std::string ext(platform::extension(rel));
    std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    for (const std::string_view x : {".exe", ".dll", ".sys", ".ocx", ".cpl", ".scr", ".drv", ".efi", ".com", ".mui", ".winmd"})
        if (ext == x) return true;
    return false;
}

bool pe_head(const std::array<std::uint8_t, 4>& h) { return h[0] == 'M' && h[1] == 'Z'; }

PeSignature pe_signature(const std::string& file) {
    platform::MappedFile map;
    if (!map.open(file)) return PeSignature::NoProgram;
    const auto bytes = map.bytes();
    const std::uint64_t size = bytes.size();
    const auto u16 = [&](std::uint64_t at) { return static_cast<std::uint32_t>(bytes[at]) | static_cast<std::uint32_t>(bytes[at + 1]) << 8; };
    const auto u32 = [&](std::uint64_t at) { return u16(at) | u16(at + 2) << 16; };
    if (size < 0x40 || bytes[0] != 'M' || bytes[1] != 'Z') return PeSignature::NoProgram;
    const std::uint64_t pe = u32(0x3c), optional = pe + 24;
    if (optional + 2 > size || bytes[pe] != 'P' || bytes[pe + 1] != 'E' || bytes[pe + 2] != 0 || bytes[pe + 3] != 0) return PeSignature::NoProgram;
    const std::uint32_t magic = u16(optional);
    if (magic != 0x10b && magic != 0x20b) return PeSignature::NoProgram;
    const std::uint64_t directories = optional + (magic == 0x20b ? 112 : 96), table = directories + 4 * 8, end = optional + u16(pe + 20);
    if (directories > end || end > size) return PeSignature::NoProgram;
    if (u32(directories - 4) <= 4) return PeSignature::None;
    if (table + 8 > end) return PeSignature::NoProgram;
    return u32(table) == 0 && u32(table + 4) == 0 ? PeSignature::None : PeSignature::Present;
}

}  // namespace jage::hub
