#include "app/thumbnails.hpp"

#include <algorithm>
#include <span>
#include <utility>

#include "jage/assets/image.hpp"
#include "jage/core/hash.hpp"
#include "jage/platform/app_icon.hpp"
#include "jage/platform/file.hpp"

namespace jage::hub {

namespace {

constexpr std::uint64_t kMaxFileBytes = 16u << 20;
constexpr std::uint32_t kMaxSide = 4096;

}  // namespace

bool scale_thumbnail(std::uint32_t src_width, std::uint32_t src_height, const std::vector<std::uint8_t>& src, std::uint32_t width, std::uint32_t height,
                     Thumbnail& out) {
    if (src_width == 0 || src_height == 0 || width == 0 || height == 0 || src.size() < std::size_t{src_width} * src_height * 4) return false;
    // the middle of the source at the target's aspect, in whole pixels
    std::uint64_t crop_w = src_width, crop_h = src_height;
    if (std::uint64_t{src_width} * height > std::uint64_t{src_height} * width) crop_w = std::max<std::uint64_t>(1, std::uint64_t{src_height} * width / height);
    else crop_h = std::max<std::uint64_t>(1, std::uint64_t{src_width} * height / width);
    const std::uint64_t x0 = (src_width - crop_w) / 2, y0 = (src_height - crop_h) / 2;
    out.width = width;
    out.height = height;
    out.rgba.assign(std::size_t{width} * height * 4, 0);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint64_t sy0 = y0 + y * crop_h / height, sy1 = std::max(sy0 + 1, y0 + (y + 1) * crop_h / height);
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint64_t sx0 = x0 + x * crop_w / width, sx1 = std::max(sx0 + 1, x0 + (x + 1) * crop_w / width);
            std::uint64_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (std::uint64_t sy = sy0; sy < sy1; ++sy)
                for (std::uint64_t sx = sx0; sx < sx1; ++sx) {
                    const std::uint8_t* p = &src[(sy * src_width + sx) * 4];
                    r += std::uint64_t{p[0]} * p[3];
                    g += std::uint64_t{p[1]} * p[3];
                    b += std::uint64_t{p[2]} * p[3];
                    a += p[3];
                    ++n;
                }
            std::uint8_t* q = &out.rgba[(std::size_t{y} * width + x) * 4];
            if (a > 0) {
                q[0] = static_cast<std::uint8_t>((r + a / 2) / a);
                q[1] = static_cast<std::uint8_t>((g + a / 2) / a);
                q[2] = static_cast<std::uint8_t>((b + a / 2) / a);
            }
            q[3] = static_cast<std::uint8_t>((a + n / 2) / n);
        }
    }
    return true;
}

bool load_thumbnail(const std::string& file, std::uint32_t width, std::uint32_t height, Thumbnail& out, std::string& error) {
    std::vector<std::uint8_t> bytes;
    if (!platform::read_file_bounded(file, kMaxFileBytes, bytes)) {
        error = "cannot read " + file + " (a picture is at most 16 MiB)";
        return false;
    }
    if (assets::image_format(bytes) != assets::ImageFormat::Png) {
        error = file + " is no PNG file";
        return false;
    }
    assets::ImageHeader header;
    if (!assets::read_image_header(bytes, header) || header.width == 0 || header.height == 0 || header.width > kMaxSide || header.height > kMaxSide) {
        error = file + " is no PNG of at most 4096 pixels a side";
        return false;
    }
    assets::Image image;
    if (!assets::decode_image_rgba8(bytes, image, error)) {
        error = file + ": " + error;
        return false;
    }
    if (!scale_thumbnail(image.width, image.height, image.pixels, width, height, out)) {
        error = file + " cannot be scaled to " + std::to_string(width) + " x " + std::to_string(height) + " pixels";
        return false;
    }
    return true;
}

bool load_mark(std::uint32_t side, Thumbnail& out, std::string& error) {
    for (const platform::AppIconImage& icon : platform::app_icon_images()) {
        if (icon.size < side * 2) continue;
        assets::Image image;
        if (!assets::decode_image_rgba8(icon.png, image, error)) return false;
        if (scale_thumbnail(image.width, image.height, image.pixels, side, side, out)) return true;
        break;
    }
    error = "the engine carries no app icon for " + std::to_string(side) + " pixels";
    return false;
}

bool Thumbnails::resolve(std::string_view source, ui::TextureRef& out, ui::ImagePixels* pixels) {
    const std::lock_guard<std::mutex> hold(mutex_);
    const auto it = entries_.find(source);
    if (it == entries_.end()) return false;
    out = ui::TextureRef{it->second.key, it->second.image.width, it->second.image.height};
    if (pixels != nullptr) {
        pixels->width = it->second.image.width;
        pixels->height = it->second.image.height;
        pixels->rgba = it->second.image.rgba;
    }
    return true;
}

void Thumbnails::set(const std::string& source, Thumbnail image) {
    const std::lock_guard<std::mutex> hold(mutex_);
    Entry& e = entries_[source];
    e.key = core::fnv1a64(source) | 1u;
    e.image = std::move(image);
    e.uploaded = false;
}

bool Thumbnails::has(std::string_view source) const {
    const std::lock_guard<std::mutex> hold(mutex_);
    return entries_.find(source) != entries_.end();
}

std::size_t Thumbnails::size() const {
    const std::lock_guard<std::mutex> hold(mutex_);
    return entries_.size();
}

void Thumbnails::upload(ui::CanvasRenderer& r, bool all) {
    const std::lock_guard<std::mutex> hold(mutex_);
    for (auto& [source, e] : entries_) {
        if (e.uploaded && !all) continue;
        r.register_image(e.key, e.image.width, e.image.height, e.image.rgba);
        if (!all) e.uploaded = true;
    }
}

}  // namespace jage::hub
