// The package tool for a feed operator or an installed Hub.
#include <algorithm>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "jage/build/feed.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/platform/entry.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/secret.hpp"

namespace jage::build {
namespace {

using core::json::Array;
using core::json::Object;
using core::json::Value;

int usage() {
    std::fputs("usage: jage-hub-package pack --root <install dir> --out <file> --channel stable|nightly [--json] | publish [<archive>]... --feed <dir> [--keep <n>] [--bridge] [--json] | "
             "install [--from <archive, feed dir, URL or name>] [--version <v>] [--channel stable|nightly] [--token-file <file>] [--pin <sha256>] [--use] [--older] [--json] | "
             "list [--from <feed dir, URL or name> [--token-file <file>] [--pin <sha256>]] [--json] | use <version> [--json] | remove <version> [--json] | verify [<version> | <archive>] [--json] | "
             "open [--page <p>] [--project <folder>] [--json] | run <hub command> [arguments] | path [--json] | public-key [--trusted [--json]] | forget <feed> | identity\n", stdout);
    return 2;
}

int unknown(std::string_view a) {
    std::printf("unknown argument %s\n", platform::shown_argument(a).c_str());
    return 2;
}

bool keep_count(std::string_view text, std::uint32_t& out) {
    if (text.empty() || text.size() > 6 || text.find_first_not_of("0123456789") != std::string_view::npos) return false;
    out = 0;
    for (const char c : text) out = out * 10 + static_cast<std::uint32_t>(c - '0');
    return out > 0;
}

std::uint64_t bytes_of(const HubManifest& m) {
    std::uint64_t n = 0;
    for (const ExportFile& f : m.files) n += f.size;
    return n;
}

Value manifest_json(const HubManifest& m) {
    return Value(Object{{"version", Value(m.hub_version)}, {"commit", Value(m.hub_commit)}, {"system", Value(m.system)}, {"channel", Value(m.channel)}, {"window", Value(m.window)},
                        {"engine", Value(Object{{"version", Value(m.engine_version)}, {"commit", Value(m.engine_commit)}})},
                        {"contract", Value(Object{{"min", Value(m.contract_min)}, {"max", Value(m.contract_max)}})},
                        {"files", Value(static_cast<std::uint64_t>(m.files.size()))}, {"bytes", Value(bytes_of(m))}});
}

Value hub_json(const InstalledHub& x) {
    Value v = manifest_json(x.manifest);
    v.as_object().emplace_back("key", Value(x.key));
    v.as_object().emplace_back("proof", Value(x.proof));
    v.as_object().emplace_back("sequence", Value(x.sequence));
    v.as_object().emplace_back("folder", Value(x.folder));
    v.as_object().emplace_back("current", Value(x.current));
    return v;
}

Value entry_json(const HubListingEntry& e) {
    return Value(Object{{"file", Value(e.file)}, {"system", Value(e.system)}, {"version", Value(e.hub_version)}, {"commit", Value(e.hub_commit)}, {"channel", Value(e.channel)},
                        {"sequence", Value(e.sequence)}, {"window", Value(e.window)}, {"bridge", Value(e.bridge)}, {"key", Value(e.key)},
                        {"engine", Value(Object{{"version", Value(e.engine_version)}, {"commit", Value(e.engine_commit)}})},
                        {"contract", Value(Object{{"min", Value(e.contract_min)}, {"max", Value(e.contract_max)}})}, {"size", Value(e.size)}, {"sha256", Value(e.sha256)}});
}

std::string line(const InstalledHub& x) {
    const HubManifest& m = x.manifest;
    return "JAGE Hub " + m.hub_version + " (" + m.hub_commit + ") " + (m.system.empty() ? std::string() : m.system + ", ") + (m.channel.empty() ? std::string() : m.channel + ", ") +
           (x.proof == kProofBundle ? std::string("installed from its bundle") : x.proof == kProofSetup ? std::string("installed by its setup") : "key " + x.key) + (m.window ? "" : ", no window") + (x.current ? ", current" : "");
}

std::vector<std::string_view> views(const std::vector<std::string>& v) { return {v.begin(), v.end()}; }

int print(const Value& v) {
    std::printf("%s", core::json::write(v).c_str());
    return 0;
}

int cmd_pack(std::span<const std::string_view> args, bool json) {
    HubPackOptions o;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool v = i + 1 < args.size();
        if (a == "--root" && v) o.root = std::string(args[++i]);
        else if (a == "--out" && v) o.out = std::string(args[++i]);
        else if (a == "--channel" && v) o.channel = std::string(args[++i]);
        else if (a == "--json") continue;
        else return unknown(a);
    }
    if (o.root.empty() || o.out.empty() || o.channel.empty()) return usage();
    HubPackResult r;
    std::string error;
    if (!pack_hub(o, r, error)) { std::printf("hub pack failed: %s\n", error.c_str()); return 1; }
    if (json) {
        Value v = manifest_json(r.manifest);
        v.as_object().emplace_back("archive", Value(r.archive));
        v.as_object().emplace_back("key", Value(r.key));
        v.as_object().emplace_back("signing", Value(r.development ? "development" : "release"));
        v.as_object().emplace_back("size", Value(r.size));
        v.as_object().emplace_back("sha256", Value(r.sha256));
        return print(v);
    }
    std::printf("packed JAGE Hub %s (%s) %s, %s channel, signed with the Hub key %s%s\n  %s, %llu bytes, SHA-256 %s\n", r.manifest.hub_version.c_str(), r.manifest.hub_commit.c_str(),
                r.manifest.system.c_str(), r.manifest.channel.c_str(), r.key.c_str(), r.development ? " (development)" : "", r.archive.c_str(), static_cast<unsigned long long>(r.size),
                r.sha256.c_str());
    return 0;
}

int cmd_publish(std::span<const std::string_view> args, bool json) {
    std::vector<std::string> archives;
    std::string feed;
    std::uint32_t keep = 0;
    bool bridge = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool v = i + 1 < args.size();
        if (a == "--feed" && v) feed = std::string(args[++i]);
        else if (a == "--keep" && v) { if (!keep_count(args[++i], keep)) { std::printf("--keep is a number of 1 or more\n"); return 2; } }
        else if (a == "--bridge") bridge = true;
        else if (a == "--json") continue;
        else if (!a.starts_with("--")) archives.emplace_back(a);
        else return unknown(a);
    }
    if (feed.empty()) return usage();
    std::vector<HubListingEntry> added;
    std::string error;
    if (!publish_hub(feed, archives, keep, bridge, added, error)) { std::printf("hub publish failed: %s\n", error.c_str()); return 1; }
    if (json) {
        Array out;
        for (const HubListingEntry& e : added) out.push_back(entry_json(e));
        return print(Value(Object{{"feed", Value(platform::normalize_as_used(feed))}, {"added", Value(std::move(out))}}));
    }
    for (const HubListingEntry& e : added)
        std::printf("published %s as number %llu of %s/%s%s\n", e.file.c_str(), static_cast<unsigned long long>(e.sequence), platform::normalize_as_used(feed).c_str(), std::string(kHubFolder).c_str(),
                    e.bridge ? ", a bridge release" : "");
    if (added.empty()) std::printf("renewed the JAGE Hub listing of %s for 30 days\n", platform::normalize_as_used(feed).c_str());
    return 0;
}

int cmd_install(std::span<const std::string_view> args, bool json) {
    HubInstallOptions o;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool v = i + 1 < args.size();
        if (a == "--from" && v) o.from = std::string(args[++i]);
        else if (a == "--version" && v) o.version = std::string(args[++i]);
        else if (a == "--channel" && v) o.channel = std::string(args[++i]);
        else if (a == "--token-file" && v) o.token_file = std::string(args[++i]);
        else if (a == "--pin" && v) o.pin = std::string(args[++i]);
        else if (a == "--use") o.use = true;
        else if (a == "--older") o.older = true;
        else if (a == "--json") continue;
        else return unknown(a);
    }
    InstalledHub x;
    std::string error;
    if (!install_hub(o, x, error)) { std::printf("hub install failed: %s\n", error.c_str()); return 1; }
    if (json) return print(hub_json(x));
    std::printf("installed %s\n  in %s\n", line(x).c_str(), x.folder.c_str());
    if (!x.current) std::printf("  jage-hub-package use %s makes it the JAGE Hub in use\n", x.manifest.hub_version.c_str());
    return 0;
}

int cmd_list(std::span<const std::string_view> args, bool json) {
    std::string from, token_file, pin;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool v = i + 1 < args.size();
        if (a == "--from" && v) from = std::string(args[++i]);
        else if (a == "--token-file" && v) token_file = std::string(args[++i]);
        else if (a == "--pin" && v) pin = std::string(args[++i]);
        else if (a == "--json") continue;
        else return unknown(a);
    }
    std::string error;
    if (!from.empty()) {
        FeedSource source;
        HubListing listing;
        bool none = false;
        if (!resolve_feed({}, from, token_file, pin, source, error) || !read_hub_listing({}, source, false, listing, none, error)) { std::printf("%s\n", error.c_str()); return 1; }
        if (json) {
            Array out;
            for (const HubListingEntry& e : listing.files) out.push_back(entry_json(e));
            return print(Value(Object{{"feed", Value(source.location)}, {"listed", Value(!none)}, {"generation", Value(listing.generation)}, {"hubs", Value(std::move(out))}}));
        }
        if (none) { std::printf("the feed %s holds no JAGE Hub listing\n", source.location.c_str()); return 0; }
        for (const HubListingEntry& e : listing.files)
            std::printf("%s: JAGE Hub %s (%s) %s, %s channel, number %llu, key %s%s\n", e.file.c_str(), e.hub_version.c_str(), e.hub_commit.c_str(), e.system.c_str(), e.channel.c_str(),
                        static_cast<unsigned long long>(e.sequence), e.key.c_str(), e.bridge ? ", bridge" : "");
        return 0;
    }
    std::vector<InstalledHub> list;
    std::vector<std::string> problems;
    if (!list_hubs({}, list, problems, error)) { std::printf("%s\n", error.c_str()); return 1; }
    if (json) {
        Array out, bad;
        for (const InstalledHub& x : list) out.push_back(hub_json(x));
        for (const std::string& p : problems) bad.emplace_back(p);
        return print(Value(Object{{"home", Value(export_home())}, {"hubs", Value(std::move(out))}, {"refused", Value(std::move(bad))}}));
    }
    for (const InstalledHub& x : list) std::printf("%s\n", line(x).c_str());
    for (const std::string& p : problems) std::printf("refused %s\n", p.c_str());
    if (list.empty() && problems.empty()) std::printf("no JAGE Hub is installed in %s\n", export_home().c_str());
    return problems.empty() ? 0 : 1;
}

int cmd_use(std::span<const std::string_view> args, bool json) {
    std::string version;
    for (const std::string_view a : args) {
        if (a == "--json") continue;
        if (!a.starts_with("--") && version.empty()) version = std::string(a);
        else return unknown(a);
    }
    if (version.empty()) return usage();
    InstalledHub x;
    std::string error;
    if (!use_hub({}, version, x, error)) { std::printf("hub use failed: %s\n", error.c_str()); return 1; }
    if (json) return print(hub_json(x));
    std::printf("the JAGE Hub in use: %s\n", line(x).c_str());
    return 0;
}

int cmd_remove(std::span<const std::string_view> args, bool json) {
    std::string version;
    for (const std::string_view a : args) {
        if (a == "--json") continue;
        if (!a.starts_with("--") && version.empty()) version = std::string(a);
        else return unknown(a);
    }
    if (version.empty()) return usage();
    bool was_current = false;
    std::string error;
    if (!remove_hub({}, version, was_current, error)) { std::printf("hub remove failed: %s\n", error.c_str()); return 1; }
    if (json) return print(Value(Object{{"version", Value(version)}, {"was_current", Value(was_current)}}));
    std::printf("removed JAGE Hub %s%s\n", version.c_str(), was_current ? ", which was in use: jage-hub-package use <version> chooses another" : "");
    return 0;
}

int cmd_verify(std::span<const std::string_view> args, bool json) {
    std::string target;
    for (const std::string_view a : args) {
        if (a == "--json") continue;
        if (!a.starts_with("--") && target.empty()) target = std::string(a);
        else return unknown(a);
    }
    InstalledHub x;
    std::vector<std::string> mismatches;
    std::string error, what;
    bool ok = false;
    HubVerifyCount count;
    const bool installed = !(export_archive_name(target) || target.find('/') != std::string::npos || target.find('\\') != std::string::npos);
    if (!installed) {
        ok = verify_hub_archive(target, x.manifest, x.key, mismatches, error);
        x.folder = target;
        what = target;
    } else {
        // every file hashed, and the rows of those that match written for the Hub's check before an install
        ok = verify_hub({}, target, false, x, mismatches, count, error);
        what = x.folder;
    }
    if (!ok) { std::printf("%s\n", error.c_str()); return 1; }
    if (json) {
        Value v = hub_json(x);
        Array mm;
        for (const std::string& m : mismatches) mm.emplace_back(m);
        v.as_object().emplace_back("mismatches", Value(std::move(mm)));
        if (installed) {
            v.as_object().emplace_back("checked", Value(static_cast<std::uint64_t>(count.files)));
            v.as_object().emplace_back("hashed", Value(static_cast<std::uint64_t>(count.hashed)));
            v.as_object().emplace_back("skipped", Value(static_cast<std::uint64_t>(count.skipped)));
        }
        return print(v);
    }
    for (const std::string& m : mismatches) std::printf("%s\n", m.c_str());
    std::printf("%s %s: %s\n", what.c_str(), mismatches.empty() ? "verifies" : "does not verify", line(x).c_str());
    if (installed) std::printf("%zu files checked, %zu hashed\n", count.files, count.hashed);
    return mismatches.empty() ? 0 : 1;
}

bool found(FoundHub& hub) {
    if (find_hub(hub)) return true;
    if (!hub.refused.empty()) { std::printf("%s\njage-hub-package use <version> selects one of jage-hub-package list\n", hub.refused.c_str()); return false; }
    std::printf("no JAGE Hub is installed in %s: jage-hub-package install\n", export_home().c_str());
    return false;
}

int cmd_open(std::span<const std::string_view> args, bool json) {
    std::string page, project;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool v = i + 1 < args.size();
        if (a == "--page" && v) page = std::string(args[++i]);
        else if (a == "--project" && v) project = std::string(args[++i]);
        else if (a == "--json") continue;
        else return unknown(a);
    }
    FoundHub hub;
    if (!found(hub)) return 1;
    if (!hub.window) { std::printf("JAGE Hub has no window on this system: use the jage-hub commands, jage-hub-package run <command>\n"); return 1; }
    const std::vector<std::string> line_args = hub_open_arguments(page, project, core::build_commit());
    const std::vector<std::string_view> a = views(line_args);
    const std::uint32_t pid = platform::launch_detached(platform::ProgramClass::Engine, hub.program, a);
    if (pid == 0) { std::printf("cannot start %s\n", hub.program.c_str()); return 1; }
    if (json) return print(Value(Object{{"program", Value(hub.program)}, {"pid", Value(static_cast<std::uint64_t>(pid))}}));
    std::printf("started JAGE Hub %s\n", hub.program.c_str());
    return 0;
}

int cmd_run(std::span<const std::string_view> args) {
    if (args.empty()) return usage();
    // open becomes the window on macOS and would hold this command until it closes
    if (args[0] == "open") { std::printf("jage-hub-package run open would wait for JAGE Hub's window to close: jage-hub-package open starts it detached\n"); return 2; }
    FoundHub hub;
    if (!found(hub)) return 1;
    platform::ProcessResult r;
    if (!platform::run_process(platform::ProgramClass::Engine, hub.program, args, r)) { std::printf("cannot start %s\n", hub.program.c_str()); return 1; }
    std::fwrite(r.stdout_text.data(), 1, r.stdout_text.size(), stdout);
    std::size_t start = 0;
    while (start < r.stderr_text.size()) {
        const std::size_t end = std::min(r.stderr_text.find('\n', start), r.stderr_text.size());
        if (end > start) core::emit(core::Severity::Warning, "hub", std::string_view(r.stderr_text).substr(start, end - start));
        start = end + 1;
    }
    if (r.signal != 0) { std::printf("%s ended by signal %d\n", hub.program.c_str(), r.signal); return 1; }
    return r.exit_code;
}

int cmd_path(std::span<const std::string_view> args, bool json) {
    for (const std::string_view a : args)
        if (a != "--json") return unknown(a);
    FoundHub hub;
    if (!found(hub)) return 1;
    if (json) return print(Value(Object{{"program", Value(hub.program)}, {"window", Value(hub.window)}}));
    std::printf("%s\n", hub.program.c_str());
    return 0;
}

int cmd_trusted(bool json) {
    const std::vector<HubKey> keys = trusted_hub_keys();
    if (json) {
        Array out;
        for (const HubKey& k : keys) out.emplace_back(Object{{"key", Value(k.public_key)}, {"id", Value(k.id)}, {"development", Value(k.development)}});
        return print(Value(Object{{"keys", Value(std::move(out))}, {"compiled", Value(hub_keys_compiled())}}));
    }
    // one key per line, a development key marked, so a script compares the lines with JAGE_HUB_PUBLIC_KEY
    for (const HubKey& k : keys) std::printf("%s%s\n", k.public_key.c_str(), k.development ? " development" : "");
    if (keys.empty()) std::printf("this engine trusts no JAGE Hub key: it was built without JAGE_HUB_PUBLIC_KEY and without JAGE_BUILD_TREE\n");
    return 0;
}

int cmd_public_key(std::span<const std::string_view> args) {
    bool trusted = false, json = false;
    for (const std::string_view a : args) {
        if (a == "--trusted") trusted = true;
        else if (a == "--json") json = true;
        else return unknown(a);
    }
    if (trusted) return cmd_trusted(json);
    if (json) return unknown("--json");
    std::string seed;
    SigningKey key;
    if (!platform::get_env("JAGE_HUB_SIGNING_KEY", seed) || seed.empty()) { std::printf("JAGE_HUB_SIGNING_KEY is not set: it holds the Hub's seed\n"); return 1; }
    while (!seed.empty() && (seed.back() == '\n' || seed.back() == '\r' || seed.back() == ' ')) seed.pop_back();
    if (!SigningKey::from_hex(seed, key)) { std::printf("JAGE_HUB_SIGNING_KEY is 64 hex digits (an Ed25519 seed)\n"); return 1; }
    std::printf("%s\n", key.public_hex().c_str());
    return 0;
}

int cmd_hub(std::span<const std::string_view> args) {
    if (args.empty()) return usage();
    const std::string_view sub = args[0];
    const std::span<const std::string_view> rest = args.subspan(1);
    // run passes its arguments on unread
    if (sub == "forget" && rest.size() == 1) {
        std::size_t count = 0;
        std::string error;
        if (!forget_hub_generations({}, rest.front(), error, &count)) { std::printf("%s\n", error.c_str()); return 1; }
        std::printf("forgot %zu listing generations\n", count);
        return count == 0 ? 1 : 0;
    }
    if (sub == "identity" && rest.empty()) {
        return print(Value(Object{{"system", Value(core::build_platform())}, {"commit", Value(core::build_commit())}}));
    }
    if (sub == "run") return cmd_run(rest);
    bool json = false;
    for (const std::string_view a : rest) json = json || a == "--json";
    if ((sub == "pack" || sub == "publish") && !engine_in_build_tree()) {
        std::printf("use jage-hub hub %.*s for a release build\n", static_cast<int>(sub.size()), sub.data());
        return 3;
    }
    if (sub == "pack") return cmd_pack(rest, json);
    if (sub == "publish") return cmd_publish(rest, json);
    if (sub == "install") return cmd_install(rest, json);
    if (sub == "list") return cmd_list(rest, json);
    if (sub == "use") return cmd_use(rest, json);
    if (sub == "remove") return cmd_remove(rest, json);
    if (sub == "verify") return cmd_verify(rest, json);
    if (sub == "open") return cmd_open(rest, json);
    if (sub == "path") return cmd_path(rest, json);
    if (sub == "public-key") return cmd_public_key(rest);
    return usage();
}

}  // namespace
}  // namespace jage::build

int main(int argc, char** argv) {
    const jage::platform::EntryArguments entry(argc, argv);
    jage::core::set_diagnostic_sink([](const jage::core::Diagnostic& d, void*) {
        if (d.severity >= jage::core::Severity::Warning) std::fprintf(stderr, "%.*s\n", static_cast<int>(d.message.size()), d.message.data());
    }, nullptr);
    std::vector<std::string_view> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return jage::build::cmd_hub(args);
}
