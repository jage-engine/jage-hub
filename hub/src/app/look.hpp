#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "new_project.hpp"
#include "jage/ui/canvas.hpp"
#include "jage/ui/document.hpp"

namespace jage::hub {

// The Hub's shared pieces of the JAGE Hub design (docs/development.md "The window"): badges, disclosures, template art and categories.

// A status pill with a dot and its words; `kind` is ok, warn, info, err or empty for muted.
ui::Element& add_badge(ui::Element& parent, std::string_view name, std::string_view kind, std::string_view text, bool dot = true);
// A chevron and its words that opens or closes the technical details under it.
ui::Element& add_disclosure(ui::Element& parent, std::string_view name, bool open, std::string_view text);
// The categories the New project filter finds a template under: 3D, 2D, Mobile, XR / VR, Multiplayer, Blank.
[[nodiscard]] std::vector<std::string> template_categories(const TemplateCard& t);
[[nodiscard]] const std::vector<std::string>& category_order();
// The picture drawn for a template without one of its own: a 3D scene, phone screens, a 2D level or an empty canvas.
[[nodiscard]] std::string template_art(const TemplateCard& t);
void paint_template_art(std::string_view art, ui::DrawList& d, const ui::Rect& r);
// Whether a search typed by a person finds one of `texts`, ASCII case folded.
[[nodiscard]] bool search_finds(std::string_view search, std::initializer_list<std::string_view> texts);
// An icon of the design boards (icons.inc) drawn in the element's text colour, scaled into its box and centred; markup names it with
// the attribute icon="<name>" on a VisualElement of class hub-icon, which attach_icons() finds.
ui::Element& add_icon(ui::Element& parent, std::string_view name, std::string_view icon, std::string_view classes = "hub-icon");
void attach_icons(ui::Element& root);
[[nodiscard]] bool icon_known(std::string_view icon);
// Columns of at least `min_width` across the grid's width, `gap` apart, the last of a row ending at its right edge; true when a width changed.
bool fit_grid(ui::Element& grid, float min_width, float gap);
// The text of an engine in an engine choice, "0.1.0-dev · 29c8025" or "0.1.0-dev with Weather 1.2.0 · 29c8025", and the green dot the choice draws while the current engine is chosen.
[[nodiscard]] std::string engine_choice_text(std::string_view version, std::string_view commit, std::string_view modules = {});
void mark_current_choice(ui::Element& choice, bool current);
// "Opened 2 minutes ago" of a Unix second, as of `now`.
[[nodiscard]] std::string opened_text(std::int64_t opened, std::int64_t now);
// The placeholder label `<field>-placeholder` shown while the field is empty; true when it changed.
bool sync_placeholder(ui::Document& doc, std::string_view field);

}  // namespace jage::hub
