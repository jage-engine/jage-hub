#include "project_file.hpp"

#include <algorithm>
#include <string>
#include <string_view>

#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/core/semver.hpp"
#include "jage/platform/file.hpp"
#include "engine_client.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::size_t kNameChars = 200;
constexpr std::size_t kSentenceChars = 400;

// the numbers of a version text, its build metadata left out
bool read_version(std::string_view text, core::SemVer& out) { return core::parse_semver(text.substr(0, text.find('+')), out); }

// the commit's digits and, for an engine with modules, "-m" and 12 more behind them
std::size_t modules_part(std::string_view commit) noexcept { return std::min(commit.find("-m"), commit.size()); }
bool pin_commit(std::string_view commit) noexcept {
    constexpr std::string_view kHex = "0123456789abcdef";
    const std::string_view digits = commit.substr(0, modules_part(commit)), modules = commit.substr(digits.size());
    return digits.size() >= 7 && digits.size() <= 40 && digits.find_first_not_of(kHex) == std::string_view::npos &&
           (modules.empty() || (modules.size() == 14 && modules.find_first_not_of(kHex, 2) == std::string_view::npos));
}
// The engine's own rules and sentences (its parse_engine_pin), so a project the Hub takes is one its engine takes.
bool parse_engine_member(const j::Value& project, ProjectFile& out, std::string& error) {
    const j::Value* eng = project.find("engine");
    if (eng == nullptr || eng->is_null()) return true;
    if (eng->type() != j::Type::Object) {
        error = "project.json: member 'engine' must be an object";
        return false;
    }
    for (const auto& [k, _] : eng->as_object()) {
        if (k != "version" && k != "commit" && k != "revision" && k != "compatible") {
            error = "project.json: unknown member 'engine." + k + "'";
            return false;
        }
    }
    const j::Value* ver = eng->find("version");
    if (ver == nullptr || ver->type() != j::Type::String) {
        error = "project.json: member 'engine.version' must be a SemVer string";
        return false;
    }
    core::SemVer parsed_ver;
    if (!read_version(ver->as_string(), parsed_ver)) {
        error = "project.json: member 'engine.version' (" + ver->as_string() + ") is not a valid SemVer";
        return false;
    }
    const j::Value* commit = eng->find("commit");
    if (commit != nullptr && (commit->type() != j::Type::String || !pin_commit(commit->as_string()))) {
        error = "project.json: member 'engine.commit' must be 7 to 40 lowercase hex digits, with -m and 12 more for an engine with modules";
        return false;
    }
    if (commit == nullptr && !parsed_ver.prerelease.empty()) {
        error = "project.json: member 'engine.commit' is missing: " + ver->as_string() + " is a development version, which only its commit names";
        return false;
    }
    if (const j::Value* r = eng->find("revision")) {
        if (r->type() != j::Type::Int || r->as_int() < 0) {
            error = "project.json: member 'engine.revision' must be a non-negative integer";
            return false;
        }
        out.revision = static_cast<std::uint64_t>(r->as_int());
    }
    if (const j::Value* comp = eng->find("compatible")) {
        if (comp->type() != j::Type::Object) {
            error = "project.json: member 'engine.compatible' must be an object";
            return false;
        }
        for (const auto& [k, _] : comp->as_object()) {
            if (k != "from" && k != "below") {
                error = "project.json: unknown member 'engine.compatible." + k + "'";
                return false;
            }
        }
        const j::Value* f = comp->find("from");
        const j::Value* b = comp->find("below");
        core::SemVer sf, sb;
        if (f == nullptr || f->type() != j::Type::String || !read_version(f->as_string(), sf)) {
            error = "project.json: member 'engine.compatible.from' must be a SemVer string";
            return false;
        }
        if (b == nullptr || b->type() != j::Type::String || !read_version(b->as_string(), sb)) {
            error = "project.json: member 'engine.compatible.below' must be a SemVer string";
            return false;
        }
        if (core::compare_semver(sf, sb) >= 0) {
            error = "project.json: member 'engine.compatible' requires 'from' below 'below'";
            return false;
        }
    }
    if (const j::Value* range = eng->find("compatible")) {
        out.from = range->find("from")->as_string();
        out.below = range->find("below")->as_string();
    }
    out.version = ver->as_string();
    if (commit != nullptr) out.commit = commit->as_string();
    return true;
}

}  // namespace

bool same_commit(std::string_view a, std::string_view b) noexcept {
    const std::string_view da = a.substr(0, modules_part(a)), db = b.substr(0, modules_part(b));
    return da.size() >= 7 && db.size() >= 7 && a.substr(da.size()) == b.substr(db.size()) && (da.starts_with(db) || db.starts_with(da));
}

PinAnswer pin_answer(const ProjectFile& file, std::string_view version, std::string_view commit, std::uint64_t revision) {
    core::SemVer pinned, running, from, below;
    const bool known = read_version(file.version, pinned) && read_version(version, running);
    const bool named = file.commit.empty() ? known && core::compare_semver(pinned, running) == 0
                                           : pin_commit(commit) && same_commit(commit, file.commit);
    if (named) return PinAnswer::Named;
    if (!known || file.from.empty() || !read_version(file.from, from) || !read_version(file.below, below)) return PinAnswer::Another;
    const int order = core::compare_semver(pinned, running);
    const bool older = order != 0 ? order > 0 : file.revision > 0 && revision > 0 && file.revision > revision;
    return !older && core::compare_semver(from, running) <= 0 && core::compare_semver(running, below) < 0 ? PinAnswer::Compatible : PinAnswer::Another;
}

ProjectFile read_project_file(std::string_view folder) {
    ProjectFile out;
    const std::string file = platform::join(folder, "project.json");
    std::string text, why;
    if (!platform::exists(file) || platform::is_directory(file) || !platform::read_text(file, text)) return out;
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
    j::Value v;
    j::ParseError parse;
    if (!j::parse(text, v, parse) || v.type() != j::Type::Object) {
        core::emit(core::Severity::Warning, "hub", file + " is no JSON object, so it names no engine");
        return out;
    }
    if (const j::Value* name = v.find("name"); name != nullptr && name->type() == j::Type::String) out.name = clean_line(name->as_string(), kNameChars);
    if (!parse_engine_member(v, out, why)) out.refusal = std::string(folder) + ": " + clean_line(why, kSentenceChars);
    return out;
}

}  // namespace jage::hub
