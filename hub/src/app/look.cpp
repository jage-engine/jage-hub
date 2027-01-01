// The shared pieces of the JAGE Hub design: badges, disclosures, the drawn template pictures and the template categories.
#include "app/look.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "jage/assets/vector.hpp"

#include "app/elements.hpp"
#include "projects.hpp"

namespace jage::hub {

namespace {

ui::Color hex(std::uint32_t rgb, float a = 1.0f) {
    return ui::Color::rgba(static_cast<float>((rgb >> 16) & 0xffu) / 255.0f, static_cast<float>((rgb >> 8) & 0xffu) / 255.0f, static_cast<float>(rgb & 0xffu) / 255.0f, a);
}

void ellipse(ui::DrawList& d, float cx, float cy, float rx, float ry, const ui::Color& c) {
    std::array<float, 96> p{};
    for (std::size_t i = 0; i < 48; ++i) {
        const float a = static_cast<float>(i) * 6.2831853f / 48.0f;
        p[i * 2] = cx + rx * std::cos(a);
        p[i * 2 + 1] = cy + ry * std::sin(a);
    }
    d.polygon(std::span<const float>(p), c);
}

void round_box(ui::DrawList& d, float x, float y, float w, float h, float radius, const ui::Color& fill, const ui::Color* edge = nullptr) {
    const float radii[4] = {radius, radius, radius, radius};
    d.rect(ui::Rect{x, y, w, h}, fill, radii);
    if (edge == nullptr) return;
    const float widths[4] = {1, 1, 1, 1};
    d.border(ui::Rect{x, y, w, h}, *edge, widths, radii);
}

// An isometric cube around (cx, cy) with half height s: three filled faces, or only its edges.
void cube(ui::DrawList& d, float cx, float cy, float s, const ui::Color* faces, const ui::Color* edge) {
    const float w = s * 0.9f;
    const std::array<float, 8> top{cx, cy - s, cx + w, cy - s * 0.5f, cx, cy, cx - w, cy - s * 0.5f};
    const std::array<float, 8> left{cx - w, cy - s * 0.5f, cx, cy, cx, cy + s, cx - w, cy + s * 0.5f};
    const std::array<float, 8> right{cx, cy, cx + w, cy - s * 0.5f, cx + w, cy + s * 0.5f, cx, cy + s};
    if (faces != nullptr) {
        d.polygon(std::span<const float>(top), faces[0]);
        d.polygon(std::span<const float>(left), faces[1]);
        d.polygon(std::span<const float>(right), faces[2]);
    }
    if (edge == nullptr) return;
    const std::array<float, 12> hull{cx, cy - s, cx + w, cy - s * 0.5f, cx + w, cy + s * 0.5f, cx, cy + s, cx - w, cy + s * 0.5f, cx - w, cy - s * 0.5f};
    d.polyline(std::span<const float>(hull), 1.5f, *edge, true);
    d.line(cx, cy, cx, cy + s, 1.5f, *edge);
    d.line(cx, cy, cx + w, cy - s * 0.5f, 1.5f, *edge);
    d.line(cx, cy, cx - w, cy - s * 0.5f, 1.5f, *edge);
}

void paint_scene(ui::DrawList& d, const ui::Rect& r) {
    const float cx = r.x + r.width * 0.5f;
    d.rect(r, hex(0x16233f));
    ellipse(d, r.x + r.width * 0.70f, r.y + r.height * 0.28f, r.height * 0.42f, r.height * 0.42f, hex(0x3b82f6, 0.16f));
    ellipse(d, r.x + r.width * 0.70f, r.y + r.height * 0.28f, r.height * 0.24f, r.height * 0.24f, hex(0x60a5fa, 0.18f));
    const float ground = r.y + r.height * 0.64f, bottom = r.y + r.height;
    d.rect(ui::Rect{r.x, ground, r.width, bottom - ground}, hex(0x131c33));
    const std::uint32_t lines[3] = {0x2b4370, 0x22355b, 0x1b2b4a};
    for (std::size_t i = 0; i < 3; ++i) {
        const float y = ground + (bottom - ground) * (static_cast<float>(i) * 0.33f);
        d.line(r.x, y, r.x + r.width, y, 1.0f, hex(lines[i]));
    }
    for (int i = -4; i <= 4; ++i) {
        const float k = static_cast<float>(i);
        d.line(cx + k * r.width * 0.06f, ground, cx + k * r.width * 0.20f, bottom, 1.0f, hex(0x22355b));
    }
    const float s = r.height * 0.22f, cy = ground - s * 0.05f;
    ellipse(d, cx + s * 0.1f, cy + s * 1.02f, s * 1.05f, s * 0.24f, hex(0x060b14, 0.8f));
    const ui::Color faces[3] = {hex(0x93c5fc), hex(0x3b82f6), hex(0x1e40ae)};
    cube(d, cx, cy, s, faces, nullptr);
}

void paint_phones(ui::DrawList& d, const ui::Rect& r) {
    const float cx = r.x + r.width * 0.5f;
    d.rect(r, hex(0x171a2b));
    const ui::Color edge = hex(0x3b425c), row_edge = hex(0x2e3752);
    const float ph = r.height * 0.84f, pw = ph * 0.69f;
    const float lx = cx - pw - r.width * 0.02f, ly = r.y + (r.height - ph) * 0.5f;
    round_box(d, lx, ly, pw, ph, 12.0f, hex(0x141724), &edge);
    round_box(d, lx + pw * 0.35f, ly + 8.0f, pw * 0.30f, 4.0f, 2.0f, hex(0x2a3142));
    round_box(d, lx + 10.0f, ly + ph * 0.24f, pw - 20.0f, ph * 0.24f, 6.0f, hex(0x1b2133));
    const float sy = ly + ph * 0.36f;
    ellipse(d, lx + pw * 0.26f, sy, 8.0f, 8.0f, hex(0x60a5fa));
    round_box(d, lx + pw * 0.44f, sy - 7.5f, 15.0f, 15.0f, 3.0f, hex(0x34d399));
    ellipse(d, lx + pw * 0.76f, sy, 8.0f, 8.0f, hex(0xfabe24));
    round_box(d, lx + 10.0f, ly + ph * 0.56f, pw - 20.0f, 14.0f, 4.0f, hex(0x3b82f6));
    round_box(d, lx + 10.0f, ly + ph * 0.56f + 22.0f, (pw - 20.0f) * 0.7f, 8.0f, 3.0f, hex(0x262d40));
    const float rx = cx + r.width * 0.02f, ry = ly + ph * 0.06f, rh = ph * 0.94f;
    round_box(d, rx, ry, pw * 1.04f, rh, 12.0f, hex(0x141724), &edge);
    for (std::size_t i = 0; i < 3; ++i)
        round_box(d, rx + 10.0f, ry + rh * 0.24f + static_cast<float>(i) * (rh * 0.22f), pw * 1.04f - 20.0f, rh * 0.17f, 5.0f, hex(0x1e2537), &row_edge);
    round_box(d, rx + 10.0f, ry + 10.0f, pw * 0.42f, 7.0f, 3.0f, hex(0xcbd4e1, 0.7f));
}

void paint_level(ui::DrawList& d, const ui::Rect& r) {
    d.rect(r, hex(0x1b2a4a));
    ellipse(d, r.x + r.width * 0.25f, r.y + r.height * 1.05f, r.width * 0.45f, r.height * 0.55f, hex(0x1f3b5e));
    ellipse(d, r.x + r.width * 0.80f, r.y + r.height * 1.10f, r.width * 0.50f, r.height * 0.60f, hex(0x24466e));
    round_box(d, r.x + r.width * 0.12f, r.y + r.height * 0.62f, r.width * 0.22f, 8.0f, 3.0f, hex(0x34d399));
    round_box(d, r.x + r.width * 0.45f, r.y + r.height * 0.48f, r.width * 0.18f, 8.0f, 3.0f, hex(0x34d399));
    round_box(d, r.x + r.width * 0.72f, r.y + r.height * 0.36f, r.width * 0.16f, 8.0f, 3.0f, hex(0x34d399));
    round_box(d, r.x + r.width * 0.50f, r.y + r.height * 0.48f - 18.0f, 14.0f, 18.0f, 3.0f, hex(0xfabe24));
    ellipse(d, r.x + r.width * 0.80f, r.y + r.height * 0.36f - 12.0f, 5.0f, 5.0f, hex(0xfabe24));
}

void paint_canvas(ui::DrawList& d, const ui::Rect& r) {
    const float cx = r.x + r.width * 0.5f, cy = r.y + r.height * 0.44f;
    d.rect(r, hex(0x11141c));
    d.line(cx - r.width * 0.36f, cy + r.height * 0.12f, cx + r.width * 0.36f, cy + r.height * 0.12f, 1.0f, hex(0x262e40));
    d.line(cx, r.y + r.height * 0.08f, cx, r.y + r.height * 0.76f, 1.0f, hex(0x262e40));
    const ui::Color edge = hex(0x64738b);
    cube(d, cx, cy, r.height * 0.20f, nullptr, &edge);
}

struct IconDef {
    const char* name;
    float width, height, stroke;
    const char* path;
};
constexpr IconDef kIcons[] = {
#include "app/icons.inc"
};

const IconDef* find_icon(std::string_view name) {
    for (const IconDef& d : kIcons)
        if (name == d.name) return &d;
    return nullptr;
}

// M, L and C of an icon's path as contours in its box's units
std::vector<assets::VecContour> icon_contours(const IconDef& d) {
    std::vector<assets::VecContour> out;
    std::string_view p = d.path;
    char op = 0;
    const auto number = [&p]() {
        while (!p.empty() && p.front() == ' ') p.remove_prefix(1);
        std::size_t used = 0;
        float sign = 1.0f, value = 0.0f, scale = 0.0f;
        if (used < p.size() && p[used] == '-') { sign = -1.0f; ++used; }
        for (; used < p.size() && (std::isdigit(static_cast<unsigned char>(p[used])) != 0 || p[used] == '.'); ++used) {
            if (p[used] == '.') { scale = 1.0f; continue; }
            const float digit = static_cast<float>(p[used] - '0');
            if (scale > 0.0f) { scale *= 0.1f; value += digit * scale; }
            else value = value * 10.0f + digit;
        }
        p.remove_prefix(used);
        return sign * value;
    };
    while (!p.empty()) {
        while (!p.empty() && p.front() == ' ') p.remove_prefix(1);
        if (p.empty()) break;
        if (std::isalpha(static_cast<unsigned char>(p.front())) != 0) {
            op = p.front();
            p.remove_prefix(1);
        }
        if (op == 'M') {
            assets::VecContour c;
            c.start.x = number();
            c.start.y = number();
            out.push_back(std::move(c));
        } else if (op == 'L' && !out.empty()) {
            assets::VecSegment s;
            s.end.x = number();
            s.end.y = number();
            out.back().segments.push_back(s);
        } else if (op == 'C' && !out.empty()) {
            assets::VecSegment s;
            s.kind = assets::VecSegKind::Cubic;
            s.c1.x = number();
            s.c1.y = number();
            s.c2.x = number();
            s.c2.y = number();
            s.end.x = number();
            s.end.y = number();
            out.back().segments.push_back(s);
        } else {
            break;
        }
    }
    return out;
}

void paint_icon(std::string_view icon, ui::Element& e, ui::DrawList& d, const ui::Rect& r) {
    const IconDef* def = find_icon(icon);
    if (def == nullptr || r.width <= 0 || r.height <= 0) return;
    static std::map<std::string, std::vector<assets::VecContour>, std::less<>> cache;
    auto it = cache.find(icon);
    if (it == cache.end()) it = cache.emplace(std::string(icon), icon_contours(*def)).first;
    const float scale = std::min(r.width / def->width, r.height / def->height);
    const float ox = r.x + (r.width - def->width * scale) / 2, oy = r.y + (r.height - def->height * scale) / 2;
    std::vector<assets::VecContour> placed = it->second;
    const auto place = [&](assets::VecPoint& pt) {
        pt.x = ox + pt.x * scale;
        pt.y = oy + pt.y * scale;
    };
    for (assets::VecContour& c : placed) {
        place(c.start);
        for (assets::VecSegment& s : c.segments) {
            place(s.c1);
            place(s.c2);
            place(s.end);
        }
    }
    assets::VecStrokeStyle style;
    style.width = def->stroke * scale;
    style.cap = assets::VecCap::Round;
    style.join = assets::VecJoin::Round;
    (void)d.stroke_path(placed, style, e.style().color);
}

std::string folded(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

ui::Element& add_badge(ui::Element& parent, std::string_view name, std::string_view kind, std::string_view text, bool dot) {
    ui::Element& b = add_child(parent, "VisualElement", name, "hub-badge " + std::string(kind), {});
    if (dot) add_child(b, "VisualElement", {}, "hub-badge-dot", {});
    add_child(b, "Label", std::string(name).empty() ? std::string() : std::string(name) + "-text", "hub-badge-text", text);
    return b;
}

ui::Element& add_disclosure(ui::Element& parent, std::string_view name, bool open, std::string_view text) {
    ui::Element& b = add_child(parent, "Button", name, "hub-disclosure", {});
    add_child(b, "VisualElement", {}, open ? "hub-disclosure-arrow open" : "hub-disclosure-arrow", {}).set_picking(false);
    add_child(b, "Label", {}, {}, text).set_picking(false);
    return b;
}

const std::vector<std::string>& category_order() {
    static const std::vector<std::string> order{"3D", "2D", "Mobile", "XR / VR", "Multiplayer", "Blank"};
    return order;
}

std::vector<std::string> template_categories(const TemplateCard& t) {
    std::vector<std::string> out;
    const auto tag = [&](std::string_view w) { return std::any_of(t.tags.begin(), t.tags.end(), [&](const std::string& x) { return folded(x) == folded(w); }); };
    const auto platform = [&](std::string_view p) { return std::find(t.platforms.begin(), t.platforms.end(), p) != t.platforms.end(); };
    if (tag("3D")) out.emplace_back("3D");
    if (tag("2D")) out.emplace_back("2D");
    if (tag("Mobile") || tag("Android") || tag("iOS") || platform("android") || platform("ios")) out.emplace_back("Mobile");
    if (tag("XR") || tag("VR") || tag("AR")) out.emplace_back("XR / VR");
    if (tag("Multiplayer")) out.emplace_back("Multiplayer");
    if (t.id == "empty" || tag("Blank")) out.emplace_back("Blank");
    return out;
}

std::string template_art(const TemplateCard& t) {
    const std::vector<std::string> cats = template_categories(t);
    const auto in = [&](std::string_view c) { return std::find(cats.begin(), cats.end(), c) != cats.end(); };
    if (t.id == "empty" || in("Blank")) return "canvas";
    if (in("Mobile")) return "phones";
    if (in("2D")) return "level";
    if (in("3D") || in("XR / VR") || in("Multiplayer")) return "scene";
    return "canvas";
}

void paint_template_art(std::string_view art, ui::DrawList& d, const ui::Rect& r) {
    d.push_clip(r);
    if (art == "scene") paint_scene(d, r);
    else if (art == "phones") paint_phones(d, r);
    else if (art == "level") paint_level(d, r);
    else paint_canvas(d, r);
    d.pop_clip();
}

bool search_finds(std::string_view search, std::initializer_list<std::string_view> texts) {
    if (search.empty()) return true;
    const std::string s = folded(search);
    for (std::string_view t : texts)
        if (folded(t).find(s) != std::string::npos) return true;
    return false;
}

bool icon_known(std::string_view icon) { return find_icon(icon) != nullptr; }

ui::Element& add_icon(ui::Element& parent, std::string_view name, std::string_view icon, std::string_view classes) {
    ui::Element& e = add_child(parent, "VisualElement", name, classes, {});
    e.set_attribute("icon", icon);
    e.set_picking(false);
    e.on_paint = [which = std::string(icon)](ui::Element& el, ui::DrawList& d, const ui::Rect& r) { paint_icon(which, el, d, r); };
    return e;
}

void attach_icons(ui::Element& root) {
    root.visit([](ui::Element& e) {
        const std::string icon = e.attribute("icon");
        if (icon.empty() || e.on_paint) return;
        e.set_picking(false);
        e.on_paint = [icon](ui::Element& el, ui::DrawList& d, const ui::Rect& r) { paint_icon(icon, el, d, r); };
    });
}

bool fit_grid(ui::Element& grid, float min_width, float gap) {
    std::vector<ui::Element*> items;
    for (const ui::ElementPtr& c : grid.children())
        if (!c->has_class("hidden")) items.push_back(c.get());
    const float width = grid.box().world.width;
    if (items.empty() || width <= 0) return false;
    const std::size_t columns = std::max<std::size_t>(1, static_cast<std::size_t>(std::floor((width + gap) / (min_width + gap))));
    const float column = (width - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns);
    bool changed = false;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const bool last = i % columns == columns - 1;
        char w[32], m[32];
        std::snprintf(w, sizeof w, "%.2f", static_cast<double>(column));
        std::snprintf(m, sizeof m, "%.2f", static_cast<double>(last ? 0.0f : gap));
        const std::string fit = std::string(w) + "/" + m;
        if (items[i]->attribute("fit") == fit) continue;
        items[i]->set_attribute("fit", fit);
        items[i]->set_inline_property("width", w);
        items[i]->set_inline_property("margin-right", m);
        changed = true;
    }
    return changed;
}

std::string engine_choice_text(std::string_view version, std::string_view commit, std::string_view modules) {
    std::string words = module_words(commit, modules);
    // a choice separates its entries by commas
    for (std::size_t at = words.find(", "); at != std::string::npos; at = words.find(", ", at)) words.replace(at, 2, " and ");
    const std::string digits(commit.substr(0, 7));
    return version.empty() ? digits + words : std::string(version) + words + " \xC2\xB7 " + digits;
}

void mark_current_choice(ui::Element& choice, bool current) {
    choice.toggle_class("current", current);
    if (choice.on_paint) return;
    choice.on_paint = [](ui::Element& e, ui::DrawList& d, const ui::Rect& r) {
        if (!e.has_class("current")) return;
        ellipse(d, r.x - 13.0f, r.y + r.height / 2, 3.0f, 3.0f, hex(0x34d399));
    };
}

std::string opened_text(std::int64_t opened, std::int64_t now) {
    if (opened <= 0) return "Not opened yet";
    const std::int64_t s = std::max<std::int64_t>(0, now - opened);
    const auto ago = [](std::int64_t n, const char* one, const char* many) { return "Opened " + std::to_string(n) + " " + (n == 1 ? one : many) + " ago"; };
    if (s < 60) return "Opened just now";
    if (s < 3600) return ago(s / 60, "minute", "minutes");
    if (s < 86400) return ago(s / 3600, "hour", "hours");
    if (s < 2 * 86400) return "Opened yesterday";
    if (s < 30 * 86400) return ago(s / 86400, "day", "days");
    if (s < 365 * 86400) return ago(s / (30 * 86400), "month", "months");
    return ago(s / (365 * 86400), "year", "years");
}

bool sync_placeholder(ui::Document& doc, std::string_view field) {
    const ui::Element* f = doc.find(field);
    ui::Element* hint = doc.find(std::string(field) + "-placeholder");
    if (f == nullptr || hint == nullptr) return false;
    const bool hide = !f->text().empty();
    if (hint->has_class("hidden") == hide) return false;
    hint->toggle_class("hidden", hide);
    hint->set_picking(false);
    return true;
}

}  // namespace jage::hub
