#include <algorithm>
#include <cctype>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine_client.hpp"
#include "jage/platform/file.hpp"

namespace jage::hub {

namespace {

// The features of contract 1 the Hub reads with the members of cli/contract/v1/history.json at the pin; `true` marks a later minor's member.
const std::vector<FeatureSpec>& features_v1() {
    static const std::vector<FeatureSpec> table = {
    {"contract", CallKind::Query, "", {
        {"contract", "object"}, {"contract.major", "integer"}, {"contract.minor", "integer"}, {"engine", "object"},
        {"engine.version", "string"}, {"engine.commit", "string"}, {"engine.system", "string"}, {"engine.profile", "string"},
        {"features", "array"}, {"features[]", "string"},
    }},
    {"editor", CallKind::Launch, "", {
    }},
    {"editor.created-from", CallKind::Launch, "", {
    }},
    {"editor.started-at", CallKind::Launch, "", {
    }},
    {"project.info", CallKind::Query, "", {
        {"project", "string"}, {"name", "string"}, {"engine", "object, or null"},
    }},
    {"export.available", CallKind::Query, "", {
        {"engine", "string"}, {"platforms", "array"}, {"platforms[]", "object"}, {"platforms[].platform", "string"},
        {"platforms[].display_name", "string"}, {"platforms[].state", "string, open set"}, {"platforms[].class", "string"},
        {"platforms[].feed", "string"}, {"platforms[].file", "string"}, {"platforms[].detail", "string"}, {"problems", "array"},
        {"problems[]", "string"},
    }},
    {"export.install.progress", CallKind::Operation, "engine", {
        {"ok", "boolean"}, {"result", "object"}, {"result.platform", "string"}, {"result.display_name", "string"},
        {"result.engine", "string"}, {"result.commit", "string"}, {"result.bytes", "integer"}, {"result.folder", "string"},
        {"seconds", "number"},
    }},
    {"export.verify", CallKind::Query, "", {
        {"mismatches", "array"}, {"mismatches[]", "string"},
    }},
    {"export.remove", CallKind::Query, "", {
        {"platform", "string"}, {"removed", "string"},
    }},
    {"templates", CallKind::Query, "", {
        {"templates", "array"}, {"templates[]", "object"}, {"templates[].id", "string"}, {"templates[].title", "string"},
        {"templates[].description", "string"}, {"templates[].order", "integer"}, {"templates[].tags", "array"},
        {"templates[].tags[]", "string"}, {"templates[].platforms", "array"}, {"templates[].platforms[]", "string"},
        {"templates[].thumbnail", "string"}, {"templates[].builtin", "boolean"},
    }},
    {"new", CallKind::Query, "", {
        {"project", "string"}, {"name", "string"}, {"template", "string"},
    }},
    {"manual", CallKind::Query, "", {
        {"index", "string"}, {"guides", "array", true}, {"guides[]", "object", true}, {"guides[].id", "string", true}, {"guides[].title", "string", true},
        {"guides[].summary", "string", true}, {"guides[].category", "string, open set", true}, {"guides[].level", "string, open set", true},
        {"guides[].minutes", "integer", true}, {"guides[].file", "string", true}, {"chapters", "array"}, {"chapters[]", "object"}, {"chapters[].number", "integer"},
        {"chapters[].title", "string"}, {"chapters[].file", "string"},
    }},
    {"new.check", CallKind::Query, "", {
        {"ok", "boolean"}, {"error", "string"}, {"conflicts", "array"}, {"conflicts[]", "string"},
    }},
    {"doctor", CallKind::Query, "", {
        {"findings", "array"}, {"findings[]", "object"}, {"findings[].id", "string"}, {"findings[].severity", "string, open set"},
        {"findings[].summary", "string"}, {"findings[].detail", "string"}, {"findings[].fix", "string"}, {"findings[].runnable", "boolean"},
    }},
    {"package.list", CallKind::Query, "", {
        {"project", "string"}, {"engine", "string"}, {"lock", "string, open set"}, {"stale_reason", "string"}, {"packages", "array"},
        {"packages[]", "object"}, {"packages[].name", "string"}, {"packages[].version", "string"}, {"packages[].display_name", "string"},
        {"packages[].source", "string, open set"}, {"packages[].class", "string"}, {"packages[].signing", "string, open set"},
        {"packages[].location", "string"}, {"packages[].prefix", "string"}, {"packages[].direct", "boolean"},
        {"packages[].state", "string, open set"}, {"packages[].linked_version", "string", true}, {"packages[].yanked", "boolean"}, {"packages[].range", "object"},
        {"packages[].range.from", "string"}, {"packages[].range.below", "string"}, {"packages[].dependencies", "array"},
        {"packages[].dependencies[]", "object"}, {"packages[].dependencies[].name", "string"},
        {"packages[].dependencies[].range", "object"}, {"packages[].dependencies[].range.from", "string"},
        {"packages[].dependencies[].range.below", "string"}, {"packages[].dependents", "array"}, {"packages[].dependents[]", "string"},
        {"packages[].parts", "array"}, {"packages[].parts[]", "string"}, {"packages[].bytes", "integer"}, {"notes", "array"},
        {"notes[]", "string"},
    }},
    {"package.add", CallKind::Operation, "package", {
        {"ok", "boolean"}, {"result", "object"}, {"result.project", "string"}, {"result.engine", "string"},
        {"result.lock", "string, open set"}, {"result.stale_reason", "string"}, {"result.packages", "array"},
        {"result.packages[]", "object"}, {"result.packages[].name", "string"}, {"result.packages[].version", "string"},
        {"result.packages[].display_name", "string"}, {"result.packages[].source", "string, open set"},
        {"result.packages[].class", "string"}, {"result.packages[].signing", "string, open set"}, {"result.packages[].location", "string"},
        {"result.packages[].prefix", "string"}, {"result.packages[].direct", "boolean"}, {"result.packages[].state", "string, open set"},
        {"result.packages[].yanked", "boolean"}, {"result.packages[].range", "object"}, {"result.packages[].range.from", "string"},
        {"result.packages[].range.below", "string"}, {"result.packages[].dependencies", "array"},
        {"result.packages[].dependencies[]", "object"}, {"result.packages[].dependencies[].name", "string"},
        {"result.packages[].dependencies[].range", "object"}, {"result.packages[].dependencies[].range.from", "string"},
        {"result.packages[].dependencies[].range.below", "string"}, {"result.packages[].dependents", "array"},
        {"result.packages[].dependents[]", "string"}, {"result.packages[].parts", "array"}, {"result.packages[].parts[]", "string"},
        {"result.packages[].bytes", "integer"}, {"result.changed", "array"}, {"result.changed[]", "object"},
        {"result.changed[].name", "string"}, {"result.changed[].from", "string"}, {"result.changed[].to", "string"},
        {"result.notes", "array"}, {"result.notes[]", "string"}, {"seconds", "number"},
    }},
    {"package.remove", CallKind::Query, "", {
        {"project", "string"}, {"engine", "string"}, {"lock", "string, open set"}, {"stale_reason", "string"}, {"packages", "array"},
        {"packages[]", "object"}, {"packages[].name", "string"}, {"packages[].version", "string"}, {"packages[].display_name", "string"},
        {"packages[].source", "string, open set"}, {"packages[].class", "string"}, {"packages[].signing", "string, open set"},
        {"packages[].location", "string"}, {"packages[].prefix", "string"}, {"packages[].direct", "boolean"},
        {"packages[].state", "string, open set"}, {"packages[].yanked", "boolean"}, {"packages[].range", "object"},
        {"packages[].range.from", "string"}, {"packages[].range.below", "string"}, {"packages[].dependencies", "array"},
        {"packages[].dependencies[]", "object"}, {"packages[].dependencies[].name", "string"},
        {"packages[].dependencies[].range", "object"}, {"packages[].dependencies[].range.from", "string"},
        {"packages[].dependencies[].range.below", "string"}, {"packages[].dependents", "array"}, {"packages[].dependents[]", "string"},
        {"packages[].parts", "array"}, {"packages[].parts[]", "string"}, {"packages[].bytes", "integer"}, {"changed", "array"},
        {"changed[]", "object"}, {"changed[].name", "string"}, {"changed[].from", "string"}, {"changed[].to", "string"}, {"notes", "array"},
        {"notes[]", "string"},
    }},
    {"package.update", CallKind::Operation, "package", {
        {"ok", "boolean"}, {"result", "object"}, {"result.project", "string"}, {"result.engine", "string"},
        {"result.lock", "string, open set"}, {"result.stale_reason", "string"}, {"result.packages", "array"},
        {"result.packages[]", "object"}, {"result.packages[].name", "string"}, {"result.packages[].version", "string"},
        {"result.packages[].display_name", "string"}, {"result.packages[].source", "string, open set"},
        {"result.packages[].class", "string"}, {"result.packages[].signing", "string, open set"}, {"result.packages[].location", "string"},
        {"result.packages[].prefix", "string"}, {"result.packages[].direct", "boolean"}, {"result.packages[].state", "string, open set"},
        {"result.packages[].yanked", "boolean"}, {"result.packages[].range", "object"}, {"result.packages[].range.from", "string"},
        {"result.packages[].range.below", "string"}, {"result.packages[].dependencies", "array"},
        {"result.packages[].dependencies[]", "object"}, {"result.packages[].dependencies[].name", "string"},
        {"result.packages[].dependencies[].range", "object"}, {"result.packages[].dependencies[].range.from", "string"},
        {"result.packages[].dependencies[].range.below", "string"}, {"result.packages[].dependents", "array"},
        {"result.packages[].dependents[]", "string"}, {"result.packages[].parts", "array"}, {"result.packages[].parts[]", "string"},
        {"result.packages[].bytes", "integer"}, {"result.changed", "array"}, {"result.changed[]", "object"},
        {"result.changed[].name", "string"}, {"result.changed[].from", "string"}, {"result.changed[].to", "string"},
        {"result.notes", "array"}, {"result.notes[]", "string"}, {"seconds", "number"},
    }},
    {"package.resolve", CallKind::Operation, "package", {
        {"ok", "boolean"}, {"result", "object"}, {"result.project", "string"}, {"result.engine", "string"},
        {"result.lock", "string, open set"}, {"result.stale_reason", "string"}, {"result.packages", "array"},
        {"result.packages[]", "object"}, {"result.packages[].name", "string"}, {"result.packages[].version", "string"},
        {"result.packages[].display_name", "string"}, {"result.packages[].source", "string, open set"},
        {"result.packages[].class", "string"}, {"result.packages[].signing", "string, open set"}, {"result.packages[].location", "string"},
        {"result.packages[].prefix", "string"}, {"result.packages[].direct", "boolean"}, {"result.packages[].state", "string, open set"},
        {"result.packages[].yanked", "boolean"}, {"result.packages[].range", "object"}, {"result.packages[].range.from", "string"},
        {"result.packages[].range.below", "string"}, {"result.packages[].dependencies", "array"},
        {"result.packages[].dependencies[]", "object"}, {"result.packages[].dependencies[].name", "string"},
        {"result.packages[].dependencies[].range", "object"}, {"result.packages[].dependencies[].range.from", "string"},
        {"result.packages[].dependencies[].range.below", "string"}, {"result.packages[].dependents", "array"},
        {"result.packages[].dependents[]", "string"}, {"result.packages[].parts", "array"}, {"result.packages[].parts[]", "string"},
        {"result.packages[].bytes", "integer"}, {"result.changed", "array"}, {"result.changed[]", "object"},
        {"result.changed[].name", "string"}, {"result.changed[].from", "string"}, {"result.changed[].to", "string"},
        {"result.notes", "array"}, {"result.notes[]", "string"}, {"seconds", "number"},
    }},
    {"package.restore", CallKind::Operation, "package", {
        {"ok", "boolean"}, {"result", "object"}, {"result.project", "string"}, {"result.engine", "string"},
        {"result.lock", "string, open set"}, {"result.stale_reason", "string"}, {"result.packages", "array"},
        {"result.packages[]", "object"}, {"result.packages[].name", "string"}, {"result.packages[].version", "string"},
        {"result.packages[].display_name", "string"}, {"result.packages[].source", "string, open set"},
        {"result.packages[].class", "string"}, {"result.packages[].signing", "string, open set"}, {"result.packages[].location", "string"},
        {"result.packages[].prefix", "string"}, {"result.packages[].direct", "boolean"}, {"result.packages[].state", "string, open set"},
        {"result.packages[].yanked", "boolean"}, {"result.packages[].range", "object"}, {"result.packages[].range.from", "string"},
        {"result.packages[].range.below", "string"}, {"result.packages[].dependencies", "array"},
        {"result.packages[].dependencies[]", "object"}, {"result.packages[].dependencies[].name", "string"},
        {"result.packages[].dependencies[].range", "object"}, {"result.packages[].dependencies[].range.from", "string"},
        {"result.packages[].dependencies[].range.below", "string"}, {"result.packages[].dependents", "array"},
        {"result.packages[].dependents[]", "string"}, {"result.packages[].parts", "array"}, {"result.packages[].parts[]", "string"},
        {"result.packages[].bytes", "integer"}, {"result.changed", "array"}, {"result.notes", "array"}, {"result.notes[]", "string"},
        {"seconds", "number"},
    }},
    {"package.outdated", CallKind::Query, "", {
        {"packages", "array"}, {"packages[]", "object"}, {"packages[].name", "string"}, {"packages[].direct", "boolean"},
        {"packages[].locked", "string"}, {"packages[].candidate", "string"}, {"packages[].newest", "string"},
        {"packages[].reason", "string"}, {"packages[].yanked", "string"},
    }},
    {"package.search", CallKind::Query, "", {
        {"feeds", "array"}, {"feeds[]", "object"}, {"feeds[].location", "string"}, {"feeds[].reachable", "boolean"}, {"packages", "array"},
        {"packages[]", "object"}, {"packages[].name", "string"}, {"packages[].display_name", "string"},
        {"packages[].description", "string"}, {"packages[].class", "string"}, {"packages[].feed", "string"},
        {"packages[].state", "string, open set"}, {"packages[].candidate", "string"}, {"packages[].newest", "string"},
        {"packages[].licence", "string"}, {"packages[].parts", "object"}, {"packages[].parts.content", "array"},
        {"packages[].parts.content[]", "string"}, {"packages[].parts.assets", "integer"}, {"packages[].parts.asset_bytes", "integer"},
        {"packages[].parts.native", "array"}, {"packages[].parts.native[]", "string"}, {"needs_key", "array"}, {"needs_key[]", "string"},
    }},
    {"package.info.name", CallKind::Query, "", {
        {"package", "object"}, {"parts", "object"}, {"parts.content", "array"}, {"parts.content[]", "string"}, {"parts.assets", "integer"},
        {"parts.asset_bytes", "integer"}, {"parts.native", "array"}, {"parts.native[]", "string"}, {"bytes", "integer"},
        {"admits_engine", "boolean"}, {"reason", "string"}, {"versions", "array"}, {"versions[]", "object"},
        {"versions[].version", "string"}, {"versions[].engine", "object"}, {"versions[].engine.compatible", "object"},
        {"versions[].engine.compatible.from", "string"}, {"versions[].engine.compatible.below", "string"},
        {"versions[].engine.abi_layouts", "array"}, {"versions[].engine.abi_layouts[]", "string"}, {"versions[].yanked", "boolean"},
        {"versions[].candidate", "boolean"}, {"versions[].reason", "string"},
    }},
    {"package.cache", CallKind::Query, "", {
        {"store", "string"}, {"mirrors", "string"}, {"packages", "array"}, {"packages[]", "object"}, {"packages[].name", "string"},
        {"packages[].version", "string"}, {"packages[].tree", "string"}, {"packages[].commit", "string"},
        {"packages[].source", "string, open set"}, {"packages[].bytes", "integer"},
    }},
    {"module.list", CallKind::Query, "", {
        {"modules", "array"}, {"modules[]", "object"}, {"modules[].platform", "string"}, {"modules[].runtime_state", "string, open set"},
        {"modules[].state", "string, open set"}, {"modules[].source", "string, open set"}, {"modules[].bytes", "integer"}, {"modules[].parts", "array"},
        {"modules[].parts[]", "object"}, {"modules[].parts[].id", "string"}, {"modules[].parts[].title", "string"}, {"modules[].parts[].version", "string"},
        {"modules[].parts[].installed_version", "string"}, {"modules[].parts[].state", "string, open set"}, {"modules[].parts[].bytes", "integer"},
        {"modules[].parts[].folder", "string"}, {"modules[].parts[].licence", "string"}, {"modules[].findings", "array"}, {"modules[].findings[]", "object"},
        {"modules[].findings[].id", "string"}, {"modules[].findings[].severity", "string, open set"}, {"modules[].findings[].summary", "string"},
        {"modules[].findings[].detail", "string"}, {"modules[].findings[].fix", "string"}, {"modules[].findings[].runnable", "boolean"},
    }},
    {"module.plan", CallKind::Query, "", {
        {"parts", "array"}, {"parts[]", "object"}, {"parts[].id", "string"}, {"parts[].url", "string"}, {"parts[].file", "string"},
        {"parts[].size", "integer"}, {"parts[].sha256", "string"}, {"parts[].format", "string, open set"}, {"licence_source", "string"},
        {"licences", "array"}, {"licences[]", "object"}, {"licences[].id", "string"}, {"licences[].title", "string"}, {"licences[].terms_url", "string"},
        {"licences[].accept", "boolean"},
    }},
    {"module.licence", CallKind::Query, "", {
        {"licences", "array"}, {"licences[]", "object"}, {"licences[].id", "string"}, {"licences[].sha256", "string"}, {"licences[].text", "string"},
        {"licences[].source", "string"}, {"licences[].terms_url", "string"}, {"licences[].accepted", "boolean"},
    }},
    {"module.install", CallKind::Operation, "module", {
        {"ok", "boolean"}, {"result", "object"}, {"result.parts", "array"}, {"result.parts[]", "object"}, {"result.parts[].id", "string"},
        {"result.parts[].version", "string"}, {"result.parts[].state", "string, open set"}, {"result.parts[].folder", "string"},
        {"result.parts[].bytes", "integer"}, {"seconds", "number"},
    }},
    {"module.verify", CallKind::Query, "", {
        {"findings", "array"}, {"findings[]", "object"}, {"findings[].id", "string"}, {"findings[].severity", "string, open set"},
        {"findings[].summary", "string"}, {"findings[].detail", "string"}, {"findings[].fix", "string"}, {"findings[].runnable", "boolean"},
    }},
    {"module.remove", CallKind::Query, "", {
        {"removed", "array"}, {"removed[]", "string"},
    }},
    {"module.prune", CallKind::Query, "", {
        {"removed", "array"}, {"removed[]", "string"}, {"bytes", "integer"},
    }},
    {"module.fix", CallKind::Operation, "module", {
        {"ok", "boolean"}, {"result", "object"}, {"result.platform", "string"}, {"result.finding", "string"}, {"result.done", "string"},
        {"result.findings", "array"}, {"result.findings[]", "object"}, {"result.findings[].id", "string"}, {"result.findings[].severity", "string, open set"},
        {"result.findings[].summary", "string"}, {"result.findings[].detail", "string"}, {"result.findings[].fix", "string"},
        {"result.findings[].runnable", "boolean"}, {"seconds", "number"},
    }},
    {"devices", CallKind::Query, "", {
        {"platform", "string"}, {"devices", "array"}, {"devices[]", "object"}, {"devices[].id", "string"}, {"devices[].name", "string"},
        {"devices[].model", "string"}, {"devices[].state", "string, open set"}, {"devices[].os", "string"}, {"devices[].detail", "string"},
        {"devices[].usable", "boolean"}, {"devices[].why", "string"}, {"devices[].asked", "boolean", true}, {"tool", "string"},
    }},
    };
    return table;
}

void add(std::vector<std::string>& args, std::string_view option, std::string_view value) {
    if (value.empty()) return;
    args.emplace_back(option);
    args.emplace_back(value);
}

// The engine takes a package folder relative to the project with forward slashes, and a word without a slash as a package name.
std::string relative_to(std::string_view project, std::string_view folder) {
    if (!platform::is_absolute(folder) || !platform::is_absolute(project)) return platform::normalize(folder);
    const auto parts = [](std::string_view path) {
        std::vector<std::string> out;
        const std::string n = platform::normalize(path);
        std::size_t start = 0;
        while (start <= n.size()) {
            const std::size_t end = std::min(n.find('/', start), n.size());
            if (end > start) out.push_back(n.substr(start, end - start));
            start = end + 1;
        }
        return out;
    };
    const auto same = [](const std::string& a, const std::string& b) {
#if defined(_WIN32)
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
#else
        return a == b;
#endif
    };
    // the root a relative path cannot leave: a drive, or a UNC path's server and share
    const auto root_parts = [](std::string_view path, const std::vector<std::string>& p) -> std::size_t {
        const std::string n = platform::normalize(path);
        if (n.starts_with("//")) return 2;
        return !p.empty() && p.front().ends_with(':') ? 1 : 0;
    };
    const std::vector<std::string> from = parts(project), to = parts(folder);
    std::size_t common = 0;
    while (common < from.size() && common < to.size() && same(from[common], to[common])) ++common;
    // another drive or share: no relative form, the engine names the folder in its refusal
    const std::size_t root = root_parts(project, from);
    if (root != root_parts(folder, to) || common < root) return platform::normalize(folder);
    std::string rel;
    for (std::size_t i = common; i < from.size(); ++i) rel += "../";
    for (std::size_t i = common; i < to.size(); ++i) rel += to[i] + (i + 1 < to.size() ? "/" : "");
    if (rel.ends_with('/')) rel.pop_back();
    if (rel.empty()) return ".";
    return rel.starts_with("../") ? rel : "./" + rel;
}

// A positional word: one that begins with - would be read as an option, so the line is refused with `what` named.
bool word(std::vector<std::string>& args, std::string_view value, std::string_view what, std::string& refusal) {
    if (value.starts_with('-')) {
        refusal = std::string(what) + " cannot begin with -: " + std::string(value);
        return false;
    }
    args.emplace_back(value);
    return true;
}

// <name> or <name>@<version>
std::string versioned(const Params& p) { return p.version.empty() ? p.name : p.name + "@" + p.version; }

void add_all(std::vector<std::string>& args, std::string_view option, const std::vector<std::string>& values) {
    for (const std::string& v : values) add(args, option, v);
}

class AdapterV1 final : public ContractAdapter {
public:
    [[nodiscard]] std::int64_t major() const noexcept override { return 1; }
    [[nodiscard]] std::span<const FeatureSpec> features() const override { return features_v1(); }
    [[nodiscard]] bool line(std::string_view f, const Params& p, std::vector<std::string>& a, std::string& refusal) const override {
        a.clear();
        refusal.clear();
        const auto w = [&](std::string_view value, std::string_view what) { return word(a, value, what, refusal); };
        if (f == "contract") {
            a = {"contract", "--json"};
        } else if (f == "editor") {
            a = {"editor"};
            if (!w(p.folder, "a project folder")) return false;
        } else if (f == "editor.created-from") {
            a = {"--created-from", p.created_from};
        } else if (f == "editor.started-at") {
            a = {"--started-at", std::to_string(p.started_at_ms)};
        } else if (f == "project.info") {
            a = {"project", "info"};
            if (!w(p.folder, "a project folder")) return false;
            a.emplace_back("--json");
        } else if (f == "export.available") {
            a = {"export", "available"};
            add(a, "--from", p.feeds.empty() ? std::string() : p.feeds.front());
            a.emplace_back("--json");
        } else if (f == "export.install.progress") {
            a = {"export", "install"};
            if (!w(p.platform, "a platform")) return false;
            add(a, "--from", p.feeds.empty() ? std::string() : p.feeds.front());
        } else if (f == "export.verify" || f == "export.remove") {
            a = {"export", f == "export.verify" ? "verify" : "remove"};
            if (!w(p.platform, "a platform")) return false;
            a.emplace_back("--json");
        } else if (f == "templates") {
            a = {"project", "templates", "--json"};
        } else if (f == "manual") {
            a = {"manual", "list", "--json"};
        } else if (f == "new") {
            a = {"new"};
            if (!w(p.name, "a project name")) return false;
            a.insert(a.end(), {"--folder", p.folder, "--template", p.template_id});
        } else if (f == "new.check") {
            // the name after -- so a name that begins with -- is checked, not read as an option
            a = {"new", "--folder", p.folder, "--template", p.template_id, "--check", "--", p.name};
        } else if (f == "doctor") {
            a = {"doctor"};
            add(a, "--fix", p.finding);
            add_all(a, "--platform", p.platforms);
            add(a, "--project", p.project);
            if (p.offline && p.finding.empty()) a.emplace_back("--offline");
            a.emplace_back("--json");
        } else if (f == "package.list") {
            a = {"package", "list", "--project", p.project, "--json"};
        } else if (f == "package.add") {
            // a folder relative to the project, else a name from the feeds
            a = {"package", "add"};
            if (p.folder.empty() ? !w(versioned(p), "a package name") : !w(relative_to(p.project, p.folder), "a package folder")) return false;
            if (p.folder.empty()) add_all(a, "--from", p.feeds);
            if (p.folder.empty()) add_all(a, "--key-file", p.key_files);
            a.insert(a.end(), {"--project", p.project});
        } else if (f == "package.remove") {
            a = {"package", "remove"};
            if (!w(p.name, "a package name")) return false;
            a.insert(a.end(), {"--project", p.project, "--json"});
        } else if (f == "package.update") {
            a = {"package", "update"};
            for (const std::string& n : p.names)
                if (!w(n, "a package name")) return false;
            add(a, "--to", p.to);
            a.insert(a.end(), {"--project", p.project});
            // update and restore take one feed, as their usage in cli/contract/v1 writes
            add(a, "--from", p.feeds.empty() ? std::string() : p.feeds.front());
            add_all(a, "--key-file", p.key_files);
        } else if (f == "package.resolve") {
            a = {"package", "resolve", "--project", p.project};
            add_all(a, "--from", p.feeds);
            add_all(a, "--key-file", p.key_files);
        } else if (f == "package.restore") {
            a = {"package", "restore", "--project", p.project};
            add(a, "--from", p.feeds.empty() ? std::string() : p.feeds.front());
            add_all(a, "--key-file", p.key_files);
            if (p.offline) a.emplace_back("--offline");
        } else if (f == "package.outdated") {
            a = {"package", "outdated"};
            add_all(a, "--from", p.feeds);
            add_all(a, "--key-file", p.key_files);
            a.insert(a.end(), {"--project", p.project, "--json"});
        } else if (f == "package.search") {
            a = {"package", "search"};
            if (!p.text.empty() && !w(p.text, "a package search text")) return false;
            add_all(a, "--from", p.feeds);
            add_all(a, "--key-file", p.key_files);
            a.insert(a.end(), {"--project", p.project, "--json"});
        } else if (f == "package.info.name") {
            a = {"package", "info"};
            if (!w(versioned(p), "a package name")) return false;
            add_all(a, "--from", p.feeds);
            add_all(a, "--key-file", p.key_files);
            a.insert(a.end(), {"--project", p.project, "--json"});
        } else if (f == "package.cache") {
            // cache list, or cache remove of one store entry
            a = {"package", "cache"};
            if (p.name.empty()) {
                a.emplace_back("list");
            } else {
                a.emplace_back("remove");
                if (!w(versioned(p), "a package name")) return false;
            }
            a.emplace_back("--json");
        } else if (f == "module.list") {
            a = {"engine", "module", "list"};
            add(a, "--project", p.project);
            a.emplace_back("--json");
        } else if (f == "module.plan" || f == "module.licence" || f == "module.verify") {
            a = {"engine", "module", std::string(f.substr(7))};
            if (!w(p.platform, "a platform")) return false;
            if (f == "module.licence") add(a, "--archives", p.archives);
            a.emplace_back("--json");
        } else if (f == "module.install") {
            a = {"engine", "module", "install"};
            if (!w(p.platform, "a platform")) return false;
            add_all(a, "--part", p.parts);
            add(a, "--archives", p.archives);
            add_all(a, "--accept-licence", p.accept);
        } else if (f == "module.remove") {
            a = {"engine", "module", "remove"};
            if (!w(p.platform, "a platform")) return false;
            add_all(a, "--part", p.parts);
            a.emplace_back("--json");
        } else if (f == "module.prune") {
            a = {"engine", "module", "prune"};
            if (p.dry_run) a.emplace_back("--dry-run");
            a.emplace_back("--json");
        } else if (f == "module.fix") {
            a = {"engine", "module", "fix"};
            if (!w(p.platform, "a platform")) return false;
            a.insert(a.end(), {"--finding", p.finding});
            add(a, "--project", p.project);
            add(a, "--archives", p.archives);
        } else if (f == "devices") {
            a = {"engine", "devices"};
            add(a, "--platform", p.platform);
            add(a, "--project", p.project);
            add(a, "--device", p.device);
            a.emplace_back("--json");
        } else {
            return false;
        }
        return true;
    }
};

}  // namespace

const FeatureSpec* ContractAdapter::find(std::string_view feature) const {
    for (const FeatureSpec& s : features())
        if (s.id == feature) return &s;
    return nullptr;
}

const ContractAdapter* adapter_for(std::int64_t major) {
    static const AdapterV1 v1;
    if (major < kContractMin || major > kContractMax) return nullptr;
    return major == 1 ? &v1 : nullptr;
}

}  // namespace jage::hub
