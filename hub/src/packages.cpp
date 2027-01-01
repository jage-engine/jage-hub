#include "packages.hpp"

#include <algorithm>
#include <utility>

#include "manual.hpp"
#include "jage/assets/packages.hpp"
#include "jage/build/export_package.hpp"
#include "jage/core/diagnostics.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::size_t kText = 400;
constexpr std::size_t kLong = 2000;

std::string text(const j::Value& v, std::string_view key, std::size_t max = kText) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? clean_line(m->as_string(), max) : std::string();
}

bool flag(const j::Value& v, std::string_view key, bool fallback = false) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Bool ? m->as_bool() : fallback;
}

std::int64_t number(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Int ? m->as_int() : 0;
}

const j::Array* array(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Array ? &m->as_array() : nullptr;
}

std::vector<std::string> strings(const j::Value& v, std::string_view key) {
    std::vector<std::string> out;
    if (const j::Array* a = array(v, key))
        for (const j::Value& e : *a)
            if (e.type() == j::Type::String) out.push_back(clean_line(e.as_string(), kText));
    return out;
}

}  // namespace

PackageList read_package_list(const j::Value& v) {
    PackageList out;
    out.project = text(v, "project", kLong);
    out.engine = text(v, "engine");
    out.lock = text(v, "lock");
    out.stale_reason = text(v, "stale_reason", kLong);
    out.notes = strings(v, "notes");
    if (const j::Array* a = array(v, "packages")) {
        for (const j::Value& p : *a) {
            PackageRow r;
            r.name = text(p, "name");
            r.version = text(p, "version");
            r.display_name = text(p, "display_name");
            r.source = text(p, "source");
            r.cls = text(p, "class");
            r.signing = text(p, "signing");
            r.location = text(p, "location", kLong);
            r.state = text(p, "state");
            r.linked_version = text(p, "linked_version");
            r.direct = flag(p, "direct");
            r.yanked = flag(p, "yanked");
            if (const j::Value* range = p.find("range"); range != nullptr && range->type() == j::Type::Object) {
                r.range_from = text(*range, "from");
                r.range_below = text(*range, "below");
            }
            if (const j::Array* deps = array(p, "dependencies"))
                for (const j::Value& d : *deps)
                    if (const std::string n = text(d, "name"); !n.empty()) r.dependencies.push_back(n);
            r.dependents = strings(p, "dependents");
            r.parts = strings(p, "parts");
            r.bytes = number(p, "bytes");
            if (!r.name.empty()) out.packages.push_back(std::move(r));
        }
    }
    if (const j::Array* a = array(v, "changed"))
        for (const j::Value& c : *a) {
            const std::string from = text(c, "from"), to = text(c, "to");
            out.changed.push_back(text(c, "name") + " " + (from.empty() ? std::string("added") : from) + " to " + (to.empty() ? std::string("removed") : to));
        }
    return out;
}

PackageSearch read_package_search(const j::Value& v) {
    PackageSearch out;
    out.needs_key = strings(v, "needs_key");
    out.notes = strings(v, "notes");
    if (const j::Array* a = array(v, "feeds"))
        for (const j::Value& f : *a) {
            FeedReach r;
            r.location = text(f, "location", kLong);
            r.reachable = flag(f, "reachable", true);
            if (!r.reachable)
                for (const std::string& n : out.notes)
                    if (!r.location.empty() && n.find(r.location) != std::string::npos) r.why = n;
            out.feeds.push_back(std::move(r));
        }
    if (const j::Array* a = array(v, "packages"))
        for (const j::Value& p : *a) {
            SearchRow r{text(p, "name"), text(p, "display_name"), text(p, "description", kLong), text(p, "class"), text(p, "feed", kLong),
                        text(p, "state"), text(p, "candidate"), text(p, "newest"), text(p, "licence")};
            if (!r.name.empty()) out.packages.push_back(std::move(r));
        }
    return out;
}

Outdated read_outdated(const j::Value& v) {
    Outdated out;
    out.notes = strings(v, "notes");
    if (const j::Array* a = array(v, "packages"))
        for (const j::Value& p : *a)
            out.packages.push_back(OutdatedRow{text(p, "name"), text(p, "locked"), text(p, "candidate"), text(p, "newest"), text(p, "reason", kLong), flag(p, "direct")});
    return out;
}

std::vector<std::string> update_all_changes(const Outdated& outdated, const PackageList& list) {
    std::vector<std::string> out;
    // update never moves a package to a lower version than its lock
    for (const OutdatedRow& r : outdated.packages)
        if (!r.candidate.empty() && (r.locked.empty() || assets::compare_package_versions(r.candidate, r.locked) > 0))
            out.push_back(r.name + " " + (r.locked.empty() ? std::string("(not locked)") : r.locked) + " to " + r.candidate);
    for (const PackageRow& r : list.packages)
        if (r.source == "git") out.push_back(r.name + ": fetched again from " + git_host(r.location));
    return out;
}

bool feed_unreached(const std::vector<std::string>& notes) {
    return std::any_of(notes.begin(), notes.end(), [](const std::string& n) { return n.starts_with("the feed ") && n.find(" is not reachable") != std::string::npos; });
}

PackageInfo read_package_info(const j::Value& v) {
    PackageInfo out;
    if (const j::Value* d = v.find("package"); d != nullptr && d->type() == j::Type::Object) {
        out.name = text(*d, "name");
        out.description = text(*d, "description", kLong);
        out.licence = text(*d, "licence");
    }
    out.admits_engine = flag(v, "admits_engine", true);
    out.reason = text(v, "reason", kLong);
    out.bytes = number(v, "bytes");
    if (const j::Array* a = array(v, "versions"))
        for (const j::Value& e : *a)
            out.versions.push_back(PackageVersion{text(e, "version"), text(e, "reason", kLong), flag(e, "yanked"), flag(e, "candidate")});
    return out;
}

std::vector<std::string> version_choices(const PackageInfo& info, std::string_view locked) {
    std::vector<std::string> newer;
    for (const PackageVersion& v : info.versions)
        if (v.candidate && !v.yanked && !v.version.empty() && (locked.empty() || assets::compare_package_versions(v.version, locked) > 0) &&
            std::find(newer.begin(), newer.end(), v.version) == newer.end())
            newer.push_back(v.version);
    std::sort(newer.begin(), newer.end(), [](const std::string& a, const std::string& b) { return assets::compare_package_versions(a, b) > 0; });
    std::vector<std::string> out;
    if (!locked.empty()) out.emplace_back(locked);
    out.insert(out.end(), newer.begin(), newer.end());
    return out;
}

PackageStore read_package_store(const j::Value& v) {
    PackageStore out;
    out.store = text(v, "store", kLong);
    if (const j::Array* a = array(v, "packages"))
        for (const j::Value& p : *a) {
            StoreEntry e{text(p, "name"), text(p, "version"), text(p, "source"), number(p, "bytes")};
            out.bytes += std::max<std::int64_t>(e.bytes, 0);
            out.entries.push_back(std::move(e));
        }
    return out;
}

ProjectUse project_use(std::string folder, const PackageList& list) {
    ProjectUse u;
    u.folder = std::move(folder);
    u.asked = true;
    u.current = list.lock == "current";
    for (const PackageRow& r : list.packages) u.packages.emplace_back(r.name, r.version);
    return u;
}

StoreSweep unused_entries(const PackageStore& store, const std::vector<ProjectUse>& projects) {
    StoreSweep out;
    bool all_kept = false;
    for (const ProjectUse& u : projects)
        if (!u.asked) {
            out.unasked.push_back(u.folder + ": " + u.why);
            all_kept = true;
        }
    if (all_kept) return out;
    for (const StoreEntry& e : store.entries) {
        if (e.source == "legacy" || e.name.empty() || e.version.empty()) continue;
        const bool used = std::any_of(projects.begin(), projects.end(), [&](const ProjectUse& u) {
            return std::any_of(u.packages.begin(), u.packages.end(), [&](const auto& p) { return p.first == e.name && (!u.current || p.second == e.version); });
        });
        if (!used) out.remove.push_back(e);
    }
    return out;
}

std::string search_state(const SearchRow& r, bool in_project) {
    if (in_project) return "in the project";
    return r.state == "installed" ? std::string("in the store") : r.state;
}

bool offers_add(const SearchRow& r, bool in_project) {
    return !in_project && r.state != "needs-licence" && r.state != "needs-key" && !r.candidate.empty();
}

bool signing_warns(std::string_view signing) { return signing == "unsigned" || signing == "development"; }

std::string git_host(std::string_view url) {
    std::string_view rest = url;
    if (const std::size_t scheme = rest.find("://"); scheme != std::string_view::npos) {
        if (rest.substr(0, scheme) == "file") return "a local repository";
        rest.remove_prefix(scheme + 3);
        rest = rest.substr(0, rest.find_first_of("/?#"));
    } else {
        // user@host:path, the form scp writes
        const std::size_t colon = rest.find(':');
        if (colon == std::string_view::npos) return "a git repository";
        rest = rest.substr(0, colon);
    }
    if (const std::size_t at = rest.rfind('@'); at != std::string_view::npos) rest.remove_prefix(at + 1);
    // a port stays out as well: the host names the server
    rest = rest.starts_with('[') ? rest.substr(0, rest.find(']') == std::string_view::npos ? rest.size() : rest.find(']') + 1) : rest.substr(0, rest.find(':'));
    const std::string host = clean_line(rest, 253);
    return host.empty() ? std::string("a git repository") : host;
}

std::string shown_location(std::string_view source, std::string_view location) {
    if (source == "git") return git_host(location);
    std::string_view rest = location;
    if (const std::size_t scheme = rest.find("://"); scheme != std::string_view::npos) {
        const std::size_t host = scheme + 3, end = std::min(rest.find_first_of("/?#", host), rest.size());
        if (const std::size_t at = rest.substr(host, end - host).rfind('@'); at != std::string_view::npos)
            return clean_line(std::string(rest.substr(0, host)) + std::string(rest.substr(host + at + 1)), kLong);
    }
    return clean_line(location, kLong);
}

Banner package_banner(const PackageList& list) {
    // the engine's reason ends with the terminal's command, which the banner's button is
    std::string reason = list.stale_reason;
    constexpr std::string_view kHint = "run jage package resolve";
    if (reason.ends_with(kHint)) reason.resize(reason.size() - kHint.size());
    if (reason.ends_with(": ")) reason.resize(reason.size() - 2);
    if (list.lock == "stale") return {"The lock is stale" + (reason.empty() ? std::string(".") : ": " + reason + "."), "resolve"};
    if (list.lock == "missing") return {"The project has no lock yet: Resolve writes it.", "resolve"};
    const auto missing = std::count_if(list.packages.begin(), list.packages.end(), [](const PackageRow& r) { return r.state == "missing"; });
    if (missing == 0) return {};
    return {missing == 1 ? std::string("1 package is not installed.") : std::to_string(missing) + " packages are not installed.", "restore"};
}

std::vector<ShownRow> package_tree(const PackageList& list) {
    std::vector<ShownRow> out;
    std::vector<bool> placed(list.packages.size(), false);
    const auto index_of = [&](const std::string& name) {
        for (std::size_t i = 0; i < list.packages.size(); ++i)
            if (list.packages[i].name == name) return i;
        return list.packages.size();
    };
    // depth first below each direct package, each transitive package under the first package that requires it
    const auto place = [&](auto& self, std::size_t i, int depth) -> void {
        placed[i] = true;
        out.push_back(ShownRow{i, depth});
        for (const std::string& dep : list.packages[i].dependencies) {
            const std::size_t d = index_of(dep);
            if (d < list.packages.size() && !placed[d] && !list.packages[d].direct) self(self, d, depth + 1);
        }
    };
    for (std::size_t i = 0; i < list.packages.size(); ++i)
        if (list.packages[i].direct && !placed[i]) place(place, i, 0);
    for (std::size_t i = 0; i < list.packages.size(); ++i)
        if (!placed[i]) place(place, i, 1);
    return out;
}

std::string package_gate(const EngineClient& client, std::string_view feature) {
    const Gate g = client.gate(feature);
    return g.offered ? std::string() : g.sentence;
}

std::string add_by_name_gate(const EngineClient& client) {
    if (std::string closed = package_gate(client, "package.add"); !closed.empty()) return closed;
    return package_gate(client, "package.update");
}

PackageEngine package_engine(std::string_view state, std::string_view home, std::string_view folder) {
    PackageEngine out;
    const std::vector<InstalledEngineRef> engines = installed_engines(home);
    const std::vector<ProjectEntry> list = read_projects(state);
    const ProjectEngine pe = project_engine(state, home, folder, engines, find_project(list, folder));
    if (!pe.ok) {
        out.refusal = pe.refusal;
        return out;
    }
    if (!pe.pin_refusal.empty()) {
        out.refusal = pe.pin_refusal;
        return out;
    }
    const InstalledEngineRef* e = nullptr;
    if (pe.from_file || !pe.commit.empty()) {
        e = find_engine(engines, pe.commit, pe.version);
        if (e == nullptr) {
            out.refusal = "the engine " + engine_text(pe.version, pe.commit) + " of " + std::string(folder) + " is not installed: install it to manage the project's packages";
            return out;
        }
    }
    std::string none;
    if (e == nullptr) e = chosen_engine(engines, {}, none);
    if (e == nullptr) {
        out.refusal = "no engine is installed: the Engines page installs one";
        return out;
    }
    out.engine = *e;
    out.client = std::make_shared<EngineClient>(engine_client(state, home, *e));
    if (const std::string closed = package_gate(*out.client, "package.list"); !closed.empty()) {
        const std::string said = closed.starts_with("needs ") ? "packages need " + closed.substr(6) : "packages: " + closed;
        out.refusal = "engine " + engine_text(*e) + ": " + said;
        return out;
    }
    out.ok = true;
    return out;
}

bool check_key_file(std::string_view path, std::string_view access, std::string& error) {
    build::ExportKey key;
    if (path.empty()) {
        error = "name the key file of the class " + std::string(access);
        return false;
    }
    if (!build::read_export_key_file(path, key, error)) {
        error = "the key file " + clean_line(path, kLong) + " cannot be used: " + clean_line(error, kLong);
        return false;
    }
    if (key.access != access) {
        error = "the key file " + clean_line(path, kLong) + " holds the key of the class " + clean_line(key.access, kText) + ", not of " + std::string(access);
        return false;
    }
    return true;
}

}  // namespace jage::hub
