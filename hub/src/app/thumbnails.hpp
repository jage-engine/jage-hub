#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "jage/ui/painter.hpp"
#include "jage/ui/renderer.hpp"

namespace jage::hub {

// A template picture as a card draws it: RGBA8 at the card's size in pixels.
struct Thumbnail {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};

// The PNG at `file` (at most 16 MiB and 4096 pixels a side) decoded with the engine's decoder and scaled to `width` x `height` pixels: the
// middle of the picture at that aspect, each pixel the alpha-weighted mean of the source pixels it covers. False with the reason.
[[nodiscard]] bool load_thumbnail(const std::string& file, std::uint32_t width, std::uint32_t height, Thumbnail& out, std::string& error);
[[nodiscard]] bool scale_thumbnail(std::uint32_t src_width, std::uint32_t src_height, const std::vector<std::uint8_t>& src, std::uint32_t width, std::uint32_t height,
                                   Thumbnail& out);
// JAGE's mark, the engine's app icon, `side` pixels square; false with the reason.
[[nodiscard]] bool load_mark(std::uint32_t side, Thumbnail& out, std::string& error);

// The window's image provider: an Image element's `src` names a picture the page loaded off the window's thread; until then it draws nothing.
class Thumbnails final : public ui::ImageProvider {
public:
    [[nodiscard]] bool resolve(std::string_view source, ui::TextureRef& out, ui::ImagePixels* pixels) override;
    // A loaded picture under its source; the renderer gets it at its next upload.
    void set(const std::string& source, Thumbnail image);
    [[nodiscard]] bool has(std::string_view source) const;
    [[nodiscard]] std::size_t size() const;
    // Every picture not yet with the renderer, or all of them for a fresh renderer (a screenshot's).
    void upload(ui::CanvasRenderer& r, bool all);

private:
    struct Entry {
        std::uint64_t key = 0;
        Thumbnail image;
        bool uploaded = false;
    };
    mutable std::mutex mutex_;
    std::map<std::string, Entry, std::less<>> entries_;
};

}  // namespace jage::hub
