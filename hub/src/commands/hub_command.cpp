#include <algorithm>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "commands/run.hpp"
#include "engine_client.hpp"
#include "first_install.hpp"
#include "packaging.hpp"
#include "identity.hpp"
#include "projects.hpp"
#include "self_update.hpp"
#include "settings.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/command.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/core/progress.hpp"
#include "jage/core/sha256.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::string_view kUsage =
    "status [--json] [--after-update <token>] | check [--json | --progress] | update [--download-only] [--json | --progress] | use <version> [--json] | versions [--json] | "
    "verify [<version>] [--json] | settings [channel=stable|nightly] [source=<feed>] [check_feeds=true|false] [--json] | "
    "pack --root <install folder> --out <archive> --channel stable|nightly [--without-publisher-signature] [--without-hub-signature] [--json] | "
    "publish <archive>... --feed <folder> [--keep <n>] [--bridge] [--json] | seal <archive>... --feed <folder> [--days <n>] [--json] | "
    "engine-pack --root <engine folder> --out <archive> [--json] | engine-list <archive>... --feed <folder> [--json] | "
    "released --feed <folder> [--json] | "
    "sign <install folder | disk image | setup program> [--dry-run] [--json] | install [--from <archive, feed folder, URL or name>] [--older] [--json] | "
    "uninstall [--remove-engines | --keep-engines] [--after-process <pid>] [--json] | setup --window <JAGE Hub.exe> --archive <archive> --out <setup program> [--json]";

bool engine_system_names(std::string_view platform, std::string& display_name, std::string& family) {
    constexpr std::pair<std::string_view, std::string_view> kNames[] = {{"macos", "macOS"}, {"windows", "Windows"}, {"linux", "Linux"}};
    for (const auto& [code, name] : kNames)
        if (code == platform) { display_name = std::string(name); family = "desktop"; return true; }
    return false;
}

int usage(std::string_view why) {
    std::printf("%.*s\nusage: jage-hub hub %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(kUsage.size()), kUsage.data());
    return 2;
}

class Records final : public StepSink {
public:
    explicit Records(core::Progress& p) : p_(p) {}
    bool step(std::string_view step, std::uint64_t done, std::uint64_t total) override { return p_.step(step, done, total); }
private:
    core::Progress& p_;
};

// The answer of a command: a record, JSON or the text; a refusal is "hub <sub> failed: <sentence>" with exit 1, or 3 where the vendor's signature is not shown.
struct Out {
    core::Progress progress;
    bool json = false;
    explicit Out(std::span<const std::string_view> args) : progress(core::Progress::progress_requested(args)) {}
    int refuse(std::string_view what, std::string_view sentence, int code = 1) {
        const std::string text = "hub " + std::string(what) + " failed: " + clean_line(sentence, 2000);
        if (progress.on()) return progress.refuse(text);
        std::printf("%s\n", text.c_str());
        return code;
    }
    bool answer(const j::Value& v, int& code) {
        if (progress.on()) { code = progress.succeed(v); return true; }
        if (json) { std::printf("%s", j::write(v).c_str()); code = 0; return true; }
        return false;
    }
};

// Only --json (and --progress where the command takes it) besides the positionals `max` allows.
int flags(std::span<const std::string_view> args, Out& out, bool progress, std::size_t max, std::vector<std::string>& words) {
    for (const std::string_view a : args) {
        if (a == "--json") out.json = true;
        else if (a == "--progress" && progress) continue;
        else if (!a.starts_with("-") && words.size() < max) words.emplace_back(a);
        else return usage("unexpected " + clean_line(a, 200));
    }
    return 0;
}

j::Value key_json(std::string_view kind, std::string_view key, bool development) {
    return j::Value(j::Object{{"kind", j::Value(kind)}, {"key", j::Value(key)}, {"id", j::Value(build::hub_key_id(key))}, {"development", j::Value(development)}});
}

j::Value member_or_null(const j::Value& state, const char* key) {
    const j::Value* m = state.find(key);
    return m != nullptr ? *m : j::Value(nullptr);
}

std::string current_version(std::string_view home, std::string& why) {
    std::string version;
    return build::current_hub(home, version, why) ? version : std::string();
}

int cmd_status(std::span<const std::string_view> args) {
    Out out(args);
    std::string token;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--json") out.json = true;
        else if (args[i] == "--after-update" && i + 1 < args.size() && !args[i + 1].empty() && !args[i + 1].starts_with("-")) token = std::string(args[++i]);
        else return usage("unexpected " + clean_line(args[i], 200));
    }
    const std::string state = state_directory(), home = engine_home();
    const UpdateSetup setup = update_setup(state, home);
    if (!token.empty()) {
        // the console face of a new version: its own check, then the confirmation the old Hub waits for
        std::string error;
        std::vector<std::string> removed;
        if (!self_check(home, error) || !confirm_update(home, token, setup.running.version, removed, error)) return out.refuse("status", error);
        j::Array gone;
        for (const std::string& r : removed) gone.emplace_back(r);
        const j::Value v(j::Object{{"confirmed", j::Value(true)}, {"version", j::Value(setup.running.version)}, {"removed", j::Value(std::move(gone))}});
        int code = 0;
        if (out.answer(v, code)) return code;
        std::printf("JAGE Hub %s confirmed its update\n", setup.running.version.c_str());
        return 0;
    }
    j::Array trusts;
    for (const build::HubKey& k : setup.keys) trusts.push_back(key_json("hub", k.public_key, development_hub_key(k)));
    for (const char* access : {"public", "licensed"}) {
        build::ExportKey k;
        if (build::engine_export_key(build::kKindEngine, access, k)) trusts.push_back(key_json(access, k.public_key, k.development));
    }
    j::Value hub_state;
    std::string state_error;
    const bool state_read = read_update_state(home, hub_state, state_error);
    j::Object o{{"version", j::Value(setup.running.version)}, {"commit", j::Value(setup.running.commit)}, {"system", j::Value(setup.running.system)},
                {"window", j::Value(true)},
                {"engine", j::Value(j::Object{{"version", j::Value(core::version_name())}, {"commit", j::Value(hub_engine_pin())}})},
                {"contract", j::Value(j::Object{{"min", j::Value(kContractMin)}, {"max", j::Value(kContractMax)}})}, {"trusts", j::Value(std::move(trusts))},
                {"channel", j::Value(setup.channel)}, {"source", j::Value(setup.source)}, {"build_folder", j::Value(setup.build_folder)}, {"home", j::Value(home)}};
    std::string current_error;
    const std::string current = current_version(home, current_error);
    o.emplace_back("current", current.empty() ? j::Value(nullptr) : j::Value(current));
    if (!current_error.empty()) o.emplace_back("current_error", j::Value(current_error));
    o.emplace_back("ready", state_read ? member_or_null(hub_state, "ready") : j::Value(nullptr));
    j::Value pending = state_read ? member_or_null(hub_state, "pending") : j::Value(nullptr);
    // the switch's token stays in state.json: a confirmation is the new Hub's alone
    if (pending.type() == j::Type::Object) std::erase_if(pending.as_object(), [](const auto& m) { return m.first == "token"; });
    o.emplace_back("pending", std::move(pending));
    o.emplace_back("failed", state_read ? member_or_null(hub_state, "failed") : j::Value(j::Array{}));
    o.emplace_back("held", state_read ? member_or_null(hub_state, "held") : j::Value(j::Array{}));
    if (!state_read) o.emplace_back("state_error", j::Value(state_error));
    const j::Value v(std::move(o));
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("JAGE Hub %s (%s) on %s, channel %s\n", setup.running.version.c_str(), setup.running.commit.c_str(), setup.running.system.c_str(), setup.channel.c_str());
    std::printf("built on engine %.*s (%.*s), contract %lld to %lld\n", static_cast<int>(core::version_name().size()), core::version_name().data(),
                static_cast<int>(hub_engine_pin().size()), hub_engine_pin().data(), static_cast<long long>(kContractMin), static_cast<long long>(kContractMax));
    for (const build::HubKey& k : setup.keys) std::printf("trusts the Hub key %s%s\n", k.id.c_str(), development_hub_key(k) ? " (development)" : "");
    if (setup.keys.empty()) std::printf("trusts no JAGE Hub key\n");
    if (setup.build_folder) std::printf("%.*s\n", static_cast<int>(kBuildFolderSentence.size()), kBuildFolderSentence.data());
    std::printf("current in %s: %s\n", home.c_str(), current.empty() ? (current_error.empty() ? "none" : current_error.c_str()) : current.c_str());
    return 0;
}

int cmd_check(std::span<const std::string_view> args) {
    Out out(args);
    std::vector<std::string> words;
    if (const int u = flags(args, out, true, 0, words); u != 0) return u;
    if (!out.progress.step("read the JAGE Hub listing", 0, 0)) return 1;
    const UpdateSetup setup = update_setup(state_directory(), engine_home());
    build::FeedSource source;
    CheckResult r;
    std::string error;
    if (!check_update(setup, source, r, error)) return out.refuse("check", error);
    int code = 0;
    if (out.answer(check_json(r), code)) return code;
    if (!r.offered) { std::printf("%s\n", r.reason.c_str()); return 0; }
    std::printf("JAGE Hub %s (%s) is offered by %s, number %llu\n", clean_word(r.offer.hub_version).c_str(), clean_word(r.offer.hub_commit).c_str(), clean_line(r.source_location, 400).c_str(),
                static_cast<unsigned long long>(r.offer.sequence));
    for (const std::string& e : r.engines_outside) std::printf("  %s\n", e.c_str());
    return 0;
}

int cmd_update(std::span<const std::string_view> args) {
    Out out(args);
    bool download_only = false;
    for (const std::string_view a : args) {
        if (a == "--json") out.json = true;
        else if (a == "--progress") continue;
        else if (a == "--download-only") download_only = true;
        else return usage("unexpected " + clean_line(a, 200));
    }
    const UpdateSetup setup = update_setup(state_directory(), engine_home());
    if (setup.build_folder) return out.refuse("update", kBuildFolderSentence);
    Records records(out.progress);
    StepSink* sink = out.progress.on() ? &records : nullptr;
    std::string error;
    if (!out.progress.step("read the JAGE Hub listing", 0, 0)) return 1;
    build::FeedSource source;
    CheckResult check;
    if (!check_update(setup, source, check, error)) return out.refuse("update", error);
    ReadyHub ready;
    const bool waiting = ready_update(setup, ready);
    const bool same = waiting && check.offered && ready.version == check.offer.hub_version && ready.commit == check.offer.hub_commit;
    if (check.offered && !same) {
        if (!fetch_update(setup, source, check.offer, sink, nullptr, ready, error, check.engines_outside)) return out.refuse("update", error);
    } else if (!waiting) {
        const j::Value v(j::Object{{"updated", j::Value(false)}, {"ready", j::Value(nullptr)}, {"check", check_json(check)}});
        int code = 0;
        if (out.answer(v, code)) return code;
        std::printf("%s\n", check.reason.c_str());
        return 0;
    }
    if (download_only) {
        const j::Value v(j::Object{{"updated", j::Value(false)}, {"ready", ready_json(ready)}, {"check", check_json(check)}});
        int code = 0;
        if (out.answer(v, code)) return code;
        std::printf("JAGE Hub %s is ready: the next start of JAGE Hub uses it\n", ready.version.c_str());
        for (const std::string& e : ready.engines_outside) std::printf("  %s\n", e.c_str());
        return 0;
    }
    if (!out.progress.step("switch to JAGE Hub " + ready.version, 0, 0)) return 1;
    ApplyResult a;
    if (!apply_update(setup, NewHubFace::Console, false, a, error)) return out.refuse("update", error);
    if (!a.confirmed)
        return out.refuse("update", "JAGE Hub " + a.version + " did not start (" + a.why + "): " + a.previous + " is current again, and " + a.version +
                                        (a.pid == 0 ? std::string(" stays ready for the next try") : std::string(" is not offered again")));
    const j::Value v(j::Object{{"updated", j::Value(true)}, {"version", j::Value(a.version)}, {"previous", j::Value(a.previous)}});
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("JAGE Hub %s is current; %s stays as the way back\n", a.version.c_str(), a.previous.c_str());
    return 0;
}

int cmd_use(std::span<const std::string_view> args) {
    Out out(args);
    std::vector<std::string> words;
    if (const int u = flags(args, out, true, 1, words); u != 0) return u;
    if (words.empty()) return usage("use needs a version");
    const UpdateSetup setup = update_setup(state_directory(), engine_home());
    build::InstalledHub x;
    std::vector<std::string> held;
    std::string error;
    if (!use_version(setup, words[0], x, held, error)) return out.refuse("use", error);
    j::Array kept;
    for (const std::string& h : held) kept.emplace_back(h);
    const j::Value v(j::Object{{"version", j::Value(x.manifest.hub_version)}, {"commit", j::Value(x.manifest.hub_commit)}, {"current", j::Value(true)}, {"held", j::Value(std::move(kept))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("JAGE Hub %s is current from the next start\n", x.manifest.hub_version.c_str());
    for (const std::string& h : held) std::printf("JAGE Hub %s is held back until the source offers a newer build\n", h.c_str());
    return 0;
}

int cmd_versions(std::span<const std::string_view> args) {
    Out out(args);
    std::vector<std::string> words;
    if (const int u = flags(args, out, false, 0, words); u != 0) return u;
    const std::string home = engine_home();
    const RunningHub running = running_hub();
    std::vector<build::InstalledHub> hubs;
    std::vector<std::string> problems;
    std::string error;
    if (!build::list_hubs(home, hubs, problems, error)) return out.refuse("versions", error);
    j::Value state;
    const bool state_read = read_update_state(home, state, error);
    j::Array rows, refused;
    for (const build::InstalledHub& x : hubs)
        rows.emplace_back(j::Object{{"version", j::Value(x.manifest.hub_version)}, {"commit", j::Value(x.manifest.hub_commit)}, {"sequence", j::Value(x.sequence)},
                                    {"proof", j::Value(x.proof)}, {"key", j::Value(x.key)}, {"current", j::Value(x.current)},
                                    {"running", j::Value(x.manifest.hub_version == running.version && x.manifest.hub_commit == running.commit)}});
    for (const std::string& p : problems) refused.emplace_back(clean_line(p, 400));
    const j::Value v(j::Object{{"home", j::Value(home)}, {"versions", j::Value(std::move(rows))}, {"refused", j::Value(std::move(refused))},
                               {"failed", state_read ? member_or_null(state, "failed") : j::Value(j::Array{})},
                               {"held", state_read ? member_or_null(state, "held") : j::Value(j::Array{})}});
    int code = 0;
    if (out.answer(v, code)) return code;
    for (const build::InstalledHub& x : hubs)
        std::printf("JAGE Hub %s (%s)%s%s\n", x.manifest.hub_version.c_str(), x.manifest.hub_commit.c_str(), x.current ? ", current" : "",
                    x.manifest.hub_version == running.version ? ", running" : "");
    for (const std::string& p : problems) std::printf("refused %s\n", clean_line(p, 400).c_str());
    if (hubs.empty() && problems.empty()) std::printf("no JAGE Hub is installed in %s\n", home.c_str());
    return 0;
}

int cmd_verify(std::span<const std::string_view> args) {
    Out out(args);
    std::vector<std::string> words;
    if (const int u = flags(args, out, false, 1, words); u != 0) return u;
    const UpdateSetup setup = update_setup(state_directory(), engine_home());
    build::InstalledHub x;
    std::vector<std::string> mismatches;
    std::string error, note;
    // a version its vendor-signed bundle installed has no manifest: its proof is the bundle's signature and sealed JageHubVersion
    const std::string named = words.empty() ? current_version(setup.home, error) : words[0];
    std::vector<build::InstalledHub> hubs;
    std::vector<std::string> problems;
    (void)build::list_hubs(setup.home, hubs, problems, error);
    const auto bundle = std::find_if(hubs.begin(), hubs.end(), [&](const build::InstalledHub& h) { return h.manifest.hub_version == named && h.proof == build::kProofBundle; });
    bool platform_ok = true;
    if (bundle != hubs.end()) {
        x = *bundle;
        error.clear();
        if (!check_bundle_version(x.folder, x.manifest.hub_version, build::hub_vendor_team(), system_bundle_code(), mismatches, error)) return out.refuse("verify", error);
        note = "the bundle's own signature, as its install checked it";
    } else {
        error.clear();
        if (!build::verify_hub(setup.home, words.empty() ? std::string_view() : std::string_view(words[0]), x, mismatches, error)) return out.refuse("verify", error);
        if (x.proof == build::kProofSetup) note = "installed by its setup without the Hub key's signature: compared with the manifest recorded then";
        else platform_ok = !setup.platform_check || setup.platform_check(x.folder, note, error);
        if (!platform_ok) mismatches.push_back(error);
    }
    j::Array mm;
    for (const std::string& m : mismatches) mm.emplace_back(clean_line(m, 400));
    const j::Value v(j::Object{{"version", j::Value(x.manifest.hub_version)}, {"commit", j::Value(x.manifest.hub_commit)}, {"key", j::Value(x.key)},
                               {"platform", j::Value(platform_ok ? note : std::string())}, {"mismatches", j::Value(std::move(mm))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    for (const std::string& m : mismatches) std::printf("%s\n", clean_line(m, 400).c_str());
    std::printf("JAGE Hub %s %s\n", x.manifest.hub_version.c_str(), mismatches.empty() ? "verifies" : "does not verify");
    return mismatches.empty() ? 0 : 1;
}

int cmd_settings(std::span<const std::string_view> args) {
    Out out(args);
    const std::string state = state_directory();
    std::vector<std::pair<std::string, j::Value>> writes;
    for (const std::string_view a : args) {
        if (a == "--json") { out.json = true; continue; }
        const std::size_t eq = a.find('=');
        const std::string_view key = a.substr(0, eq), value = eq == std::string_view::npos ? std::string_view() : a.substr(eq + 1);
        if (eq == std::string_view::npos) return usage("a setting is <key>=<value>: " + clean_line(a, 200));
        if (key == "channel" && (value == "stable" || value == "nightly")) writes.emplace_back("channel", j::Value(value));
        else if (key == "check_feeds" && (value == "true" || value == "false")) writes.emplace_back("check_feeds", j::Value(value == "true"));
        else if (key == "source") {
            if (!value.empty()) {
                std::vector<build::FeedSource> feeds;
                std::string error;
                if (!build::read_feed_sources(engine_home(), feeds, error)) return out.refuse("settings", error);
                if (std::none_of(feeds.begin(), feeds.end(), [&](const build::FeedSource& f) { return f.name == value; }))
                    return out.refuse("settings", "no configured feed is named " + clean_word(value) + ": feed list names them");
            }
            writes.emplace_back("source", j::Value(value));
        } else {
            return usage("unknown setting " + clean_line(a, 200) + ": channel=stable|nightly, source=<feed>, check_feeds=true|false");
        }
    }
    for (auto& [key, value] : writes)
        if (!write_setting(state, key, std::move(value))) return out.refuse("settings", "cannot write " + settings_path(state) + ": hub.log says why");
    const UpdateSetup setup = update_setup(state, engine_home());
    const j::Value v(j::Object{{"channel", j::Value(setup.channel)}, {"source", j::Value(setup.source)}, {"check_feeds", j::Value(check_feeds(read_settings(state)))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("channel %s\nsource %s\ncheck_feeds %s\n", setup.channel.c_str(), setup.source.empty() ? "(the feed JAGE Hub was installed from)" : setup.source.c_str(),
                check_feeds(read_settings(state)) ? "true" : "false");
    return 0;
}

std::string_view kind_word(build::codesign::Kind k) { return build::codesign::kind_name(k); }

int cmd_pack(std::span<const std::string_view> args) {
    Out out(args);
    build::HubPackOptions o;
    bool without_publisher = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool value = i + 1 < args.size() && !args[i + 1].empty();
        if (a == "--json") out.json = true;
        else if (a == kWithoutPublisher) without_publisher = true;
        else if (a == "--root" && value) o.root = std::string(args[++i]);
        else if (a == "--out" && value) o.out = std::string(args[++i]);
        else if (a == "--channel" && value) o.channel = std::string(args[++i]);
        else if (a == kWithoutHubKey) o.without_signature = true;
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (o.root.empty() || o.out.empty() || o.channel.empty()) return usage("pack needs --root, --out and --channel");
    build::HubPackResult r;
    std::string error;
    build::SigningKey seed;
    std::vector<build::SigningKey> previous;
    // a real Hub key vouches for the vendor's platform signature too: the folder is judged before a byte is packed
    const bool real = o.without_signature || (build::hub_signing_keys(seed, previous, error) && seed.public_hex() != build::hub_development_key().public_hex());
    std::string note;
    if (without_publisher) {
        if (!real) return out.refuse("pack", std::string(kWithoutPublisher) + " is a release's own switch and takes the real Hub key" + (error.empty() ? std::string() : ": " + error), 3);
        if (!check_unsigned_folder(o.root, folder_system(o.root), release_inputs_from_environment(), note, error)) return out.refuse("pack", error, 3);
    } else if (real && !check_vendor_folder(o.root, folder_system(o.root), release_inputs_from_environment(), system_sign_tools(), note, error)) {
        return out.refuse("pack", "a release is packed only from a folder with the vendor's release signature: " + error, 3);
    }
    error.clear();
    // the seed comes from JAGE_HUB_SIGNING_KEY in the environment alone, read by the package library and never written anywhere
    if (!build::pack_hub(o, r, error)) return out.refuse("pack", error);
    const build::HubManifest& m = r.manifest;
    if (without_publisher && !m.system.starts_with("windows")) {
        (void)platform::remove_file(r.archive);
        return out.refuse("pack", std::string(kWithoutPublisher) + " is for a Windows Hub alone, and this folder's program says it is for " + m.system, 3);
    }
    j::Array keys;
    for (const std::string& k : m.keys) keys.emplace_back(k);
    const j::Value v(j::Object{{"archive", j::Value(r.archive)}, {"file", j::Value(build::hub_file_name(m))}, {"sha256", j::Value(r.sha256)}, {"size", j::Value(r.size)},
                               {"key", j::Value(r.key)}, {"development", j::Value(r.development)}, {"version", j::Value(m.hub_version)}, {"commit", j::Value(m.hub_commit)},
                               {"system", j::Value(m.system)}, {"channel", j::Value(m.channel)}, {"window", j::Value(m.window)},
                               {"engine", j::Value(j::Object{{"version", j::Value(m.engine_version)}, {"commit", j::Value(m.engine_commit)}})},
                               {"contract", j::Value(j::Object{{"min", j::Value(m.contract_min)}, {"max", j::Value(m.contract_max)}})}, {"keys", j::Value(std::move(keys))},
                               {"files", j::Value(static_cast<std::int64_t>(m.files.size()))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    const std::string by = r.key.empty() ? std::string("without the Hub key's signature") : "signed with the Hub key " + r.key + (r.development ? " (the development key)" : "");
    std::printf("packed JAGE Hub %s (%s, %s) into %s, %zu files, %s\n", m.hub_version.c_str(), m.system.c_str(), m.channel.c_str(), r.archive.c_str(), m.files.size(), by.c_str());
    return 0;
}

int cmd_publish(std::span<const std::string_view> args) {
    Out out(args);
    std::vector<std::string> archives;
    std::string feed;
    std::uint32_t keep = 0;
    bool bridge = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool value = i + 1 < args.size() && !args[i + 1].empty();
        if (a == "--json") out.json = true;
        else if (a == "--bridge") bridge = true;
        else if (a == "--feed" && value) feed = std::string(args[++i]);
        else if (a == "--keep" && value) {
            const std::string_view n = args[++i];
            const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), keep);
            if (ec != std::errc() || end != n.data() + n.size() || keep > 10000) return usage("--keep takes a whole number up to 10000");
        } else if (!a.starts_with("-")) archives.emplace_back(a);
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (feed.empty()) return usage("publish needs --feed <folder>");
    for (const std::string& a : archives)
        if (std::string(platform::file_name(a)).find(kUnsignedMark) != std::string::npos)
            return out.refuse("publish", a + " is a dry run without the vendor's signature (its name carries " + std::string(kUnsignedMark) + "): no listing names one", 3);
    // what is published is the copy that was checked: its Hub key signature over every file, then its platform signature
    platform::ScopedTempDir copies("hub-publish", true, platform::kTempPrefix, false);
    std::vector<std::string> checked;
    std::string error;
    const ReleaseInputs vendor = release_inputs_from_environment();
    const SignTools tools = system_sign_tools();
    for (std::size_t i = 0; i < archives.size(); ++i) {
        const std::string copy = platform::join(copies.path(), std::to_string(i) + ".jageexport");
        std::vector<std::uint8_t> bytes;
        if (!platform::read_file(archives[i], bytes) || !platform::write_file(copy, bytes)) return out.refuse("publish", "cannot read " + archives[i]);
        std::string note;
        if (!check_publishable(copy, core::build_platform(), vendor, tools, note, error)) {
            for (std::size_t at = error.find(copy); at != std::string::npos; at = error.find(copy, at + archives[i].size())) error.replace(at, copy.size(), archives[i]);
            return out.refuse("publish", error, 3);
        }
        checked.push_back(copy);
    }
    std::vector<build::HubListingEntry> added;
    if (!build::publish_hub(feed, checked, keep, bridge, added, error)) return out.refuse("publish", error);
    j::Array rows;
    for (const build::HubListingEntry& e : added)
        rows.emplace_back(j::Object{{"file", j::Value(e.file)}, {"system", j::Value(e.system)}, {"version", j::Value(e.hub_version)}, {"channel", j::Value(e.channel)},
                                    {"sequence", j::Value(e.sequence)}, {"key", j::Value(e.key)}, {"bridge", j::Value(e.bridge)}});
    const j::Value v(j::Object{{"feed", j::Value(feed)}, {"added", j::Value(std::move(rows))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    for (const build::HubListingEntry& e : added) std::printf("published %s as sequence %llu\n", e.file.c_str(), static_cast<unsigned long long>(e.sequence));
    if (added.empty()) std::printf("renewed the JAGE Hub listing of %s\n", feed.c_str());
    return 0;
}

// The signing step after a release: each archive its download carried without a signature gets the Hub key's, and the feed lists the signed one.
int cmd_seal(std::span<const std::string_view> args) {
    Out out(args);
    std::vector<std::string> archives;
    std::string feed;
    std::uint32_t days = build::kListingDays;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--json") out.json = true;
        else if (a == "--feed" && i + 1 < args.size() && !args[i + 1].empty()) feed = std::string(args[++i]);
        else if (a == "--days" && i + 1 < args.size()) {
            const std::string_view n = args[++i];
            const auto read = std::from_chars(n.data(), n.data() + n.size(), days);
            if (read.ec != std::errc{} || read.ptr != n.data() + n.size() || days == 0 || days > 1000) return usage("--days is a number from 1 to 1000");
        }
        else if (!a.starts_with("-")) archives.emplace_back(a);
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (feed.empty() || archives.empty()) return usage("seal needs an archive and --feed <folder>");
    platform::ScopedTempDir copies("hub-seal", true, platform::kTempPrefix, false);
    const ReleaseInputs vendor = release_inputs_from_environment();
    std::vector<std::string> ready;
    j::Array rows;
    std::string error, note;
    for (std::size_t i = 0; i < archives.size(); ++i) {
        const std::string copy = platform::join(copies.path(), std::to_string(i) + ".jageexport");
        build::HubPackResult r;
        if (!build::sign_carried_archive(archives[i], copy, r, error)) return out.refuse("seal", error);
        if (!check_sealed(copy, core::build_platform(), vendor, system_sign_tools(), note, error)) {
            for (std::size_t at = error.find(copy); at != std::string::npos; at = error.find(copy, at + archives[i].size())) error.replace(at, copy.size(), archives[i]);
            return out.refuse("seal", error, 3);
        }
        ready.push_back(copy);
        rows.emplace_back(j::Object{{"archive", j::Value(archives[i])}, {"file", j::Value(build::hub_file_name(r.manifest))}, {"system", j::Value(r.manifest.system)},
                                    {"version", j::Value(r.manifest.hub_version)}, {"commit", j::Value(r.manifest.hub_commit)}, {"key", j::Value(r.key)}, {"sha256", j::Value(r.sha256)},
                                    {"size", j::Value(r.size)}, {"note", j::Value(note)}});
    }
    std::vector<build::HubListingEntry> added;
    if (!build::publish_hub(feed, ready, 0, false, added, error, days)) return out.refuse("seal", error);
    for (std::size_t i = 0; i < rows.size() && i < added.size(); ++i) rows[i].as_object().emplace_back("sequence", j::Value(added[i].sequence));
    const j::Value v(j::Object{{"feed", j::Value(feed)}, {"sealed", j::Value(std::move(rows))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    for (const build::HubListingEntry& e : added) std::printf("sealed %s as sequence %llu\n", e.file.c_str(), static_cast<unsigned long long>(e.sequence));
    return 0;
}

// The engine folder of a release archive as one package of the class public, signed with JAGE_EXPORT_SIGNING_KEY or a build tree's development key.
int cmd_engine_pack(std::span<const std::string_view> args) {
    Out out(args);
    build::EnginePackOptions o;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool v = i + 1 < args.size() && !args[i + 1].empty();
        if (a == "--json") out.json = true;
        else if (a == "--root" && v) o.root = std::string(args[++i]);
        else if (a == "--out" && v) o.out = std::string(args[++i]);
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (o.root.empty() || o.out.empty()) return usage("engine-pack needs --root <engine folder> and --out <archive>");
    o.platform_names = &engine_system_names;
    build::ExportPackResult r;
    std::string error;
    if (!build::pack_engine(o, r, error)) return out.refuse("engine-pack", error);
    const j::Value v(j::Object{{"archive", j::Value(r.archive)}, {"system", j::Value(r.manifest.system)}, {"version", j::Value(r.manifest.engine_version)}, {"commit", j::Value(r.manifest.engine_commit)},
                               {"signing", j::Value(r.signing)}, {"files", j::Value(static_cast<std::uint64_t>(r.manifest.files.size()))}, {"size", j::Value(r.size)}, {"sha256", j::Value(r.sha256)}});
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("packed engine %s (%s) for %s, %llu bytes, signed with the %s key\n  %s\n", r.manifest.engine_version.c_str(), r.manifest.engine_commit.c_str(), r.manifest.system.c_str(),
                static_cast<unsigned long long>(r.size), r.signing.c_str(), r.archive.c_str());
    return 0;
}

// Engine packages named in the signed index of a folder feed, whose earlier entries stay.
int cmd_engine_list(std::span<const std::string_view> args) {
    Out out(args);
    std::vector<std::string> archives;
    std::string feed, error;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--json") out.json = true;
        else if (a == "--feed" && i + 1 < args.size() && !args[i + 1].empty()) feed = std::string(args[++i]);
        else if (!a.starts_with("-")) archives.emplace_back(a);
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (feed.empty()) return usage("engine-list needs --feed <folder>");
    std::vector<build::FeedEntry> added;
    if (!archives.empty() && !build::add_to_feed(feed, archives, {}, 0, added, error)) return out.refuse("engine-list", error);
    build::FeedIndex index;
    if (!build::read_feed_index(feed, {}, engine_home(), index, error)) return out.refuse("engine-list", error);
    j::Array rows;
    for (const build::FeedEntry& e : index.packages)
        rows.emplace_back(j::Object{{"file", j::Value(e.file)}, {"system", j::Value(e.platform)}, {"version", j::Value(e.engine_version)}, {"commit", j::Value(e.engine_commit)},
                                    {"size", j::Value(e.size)}, {"sha256", j::Value(e.sha256)}, {"sequence", j::Value(e.sequence)}});
    const j::Value v(j::Object{{"feed", j::Value(feed)}, {"class", j::Value(index.access)}, {"generation", j::Value(index.generation)}, {"packages", j::Value(std::move(rows))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("the list of %s names %zu packages, generation %llu\n", feed.c_str(), index.packages.size(), static_cast<unsigned long long>(index.generation));
    return 0;
}

// The signed lists of a release and the files of it that lie beside them, read with the keys this program trusts.
int cmd_released(std::span<const std::string_view> args) {
    Out out(args);
    std::string feed, error;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--json") out.json = true;
        else if (a == "--feed" && i + 1 < args.size() && !args[i + 1].empty()) feed = std::string(args[++i]);
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (feed.empty()) return usage("released needs --feed <folder>");
    j::Array engines, hubs;
    const auto judged = [&](const std::string& file, const std::string& path, std::uint64_t size, const std::string& sha256, std::vector<std::string>& mismatches) {
        std::vector<std::uint8_t> bytes;
        if (!platform::read_file(path, bytes)) { error = "cannot read " + path; return false; }
        if (bytes.size() != size || core::sha256(std::span<const std::uint8_t>(bytes)).hex() != sha256) { error = file + " is another file than the list names"; return false; }
        if (!mismatches.empty()) { error = file + " does not match its signed manifest: " + mismatches.front(); return false; }
        return true;
    };
    build::FeedIndex index;
    if (!build::read_feed_index(feed, {}, engine_home(), index, error)) return out.refuse("released", error);
    for (const build::FeedEntry& e : index.packages) {
        const std::string path = platform::join(feed, e.file);
        const bool there = platform::exists(path);
        build::InstalledEngine x;
        std::vector<std::string> mismatches;
        if (there && (!build::verify_engine_archive(path, x, mismatches, error) || !judged(e.file, path, e.size, e.sha256, mismatches))) return out.refuse("released", error, 3);
        if (there && (x.manifest.engine_version != e.engine_version || x.manifest.engine_commit != e.engine_commit)) return out.refuse("released", e.file + " is another engine than the list names", 3);
        engines.emplace_back(j::Object{{"file", j::Value(e.file)}, {"system", j::Value(e.platform)}, {"version", j::Value(e.engine_version)}, {"commit", j::Value(e.engine_commit)},
                                       {"sequence", j::Value(e.sequence)}, {"checked", j::Value(there)}});
    }
    std::string text;
    std::vector<std::string> signatures;
    bool none = false;
    build::HubListing listing;
    if (!build::read_hub_listing_files(feed, text, signatures, none, error) || (!none && !build::parse_hub_listing(text, signatures, listing, error))) return out.refuse("released", error);
    const ReleaseInputs vendor = release_inputs_from_environment();
    for (const build::HubListingEntry& e : listing.files) {
        const std::string path = platform::join(platform::join(feed, build::kHubFolder), e.file);
        const bool there = platform::exists(path);
        build::HubManifest m;
        std::string key, note;
        std::vector<std::string> mismatches;
        if (there && (!build::verify_hub_archive(path, m, key, mismatches, error) || !judged(e.file, path, e.size, e.sha256, mismatches) ||
                      !check_sealed(path, core::build_platform(), vendor, system_sign_tools(), note, error)))
            return out.refuse("released", error, 3);
        if (there && (m.hub_version != e.hub_version || m.system != e.system || key != e.key)) return out.refuse("released", e.file + " is another JAGE Hub than the list names", 3);
        hubs.emplace_back(j::Object{{"file", j::Value(e.file)}, {"system", j::Value(e.system)}, {"version", j::Value(e.hub_version)}, {"sequence", j::Value(e.sequence)}, {"checked", j::Value(there)},
                                    {"note", j::Value(note)}});
    }
    const std::size_t named = engines.size() + hubs.size();
    const j::Value v(j::Object{{"feed", j::Value(feed)}, {"generation", j::Value(index.generation)}, {"engines", j::Value(std::move(engines))}, {"hub_generation", j::Value(listing.generation)},
                               {"hub_expires", j::Value(listing.expires)}, {"hubs", j::Value(std::move(hubs))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("the lists of %s name %zu files, and those beside them verify\n", feed.c_str(), named);
    return 0;
}

int cmd_sign(std::span<const std::string_view> args) {
    Out out(args);
    std::vector<std::string> words;
    bool dry_run = false;
    for (const std::string_view a : args) {
        if (a == "--json") out.json = true;
        else if (a == "--dry-run") dry_run = true;
        else if (!a.starts_with("-") && words.empty()) words.emplace_back(a);
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (words.empty()) return usage("sign needs an install folder or a disk image");
    SignResult r;
    std::string error;
    if (!sign_hub(words[0], core::build_platform(), dry_run, r, error)) return out.refuse("sign", error, r.refused_vendor ? 3 : 1);
    j::Array files;
    for (const SignedFile& f : r.files) {
        const build::codesign::Report& p = f.report;
        files.emplace_back(j::Object{{"path", j::Value(f.path)}, {"kind", j::Value(kind_word(f.kind))}, {"mode", j::Value(build::codesign::mode_name(p.mode))},
                                     {"signer", j::Value(p.signer)}, {"issuer", j::Value(p.issuer)}, {"team", j::Value(p.team)}, {"key", j::Value(p.key)},
                                     {"timestamped", j::Value(p.timestamped)}, {"notarized", j::Value(p.notarized)}, {"stapled", j::Value(p.stapled)}, {"skipped", j::Value(p.skipped)}});
    }
    const j::Value v(j::Object{{"system", j::Value(r.system)}, {"mode", j::Value(r.dry_run ? "dry-run" : "release")}, {"dry_run", j::Value(r.dry_run)},
                               {"signed", j::Value(std::move(files))}, {"note", j::Value(r.note)}});
    int code = 0;
    if (out.answer(v, code)) return code;
    for (const SignedFile& f : r.files)
        std::printf("signed %s (%s) by %s%s%s\n", f.path.c_str(), std::string(kind_word(f.kind)).c_str(), f.report.signer.empty() ? "no one named" : f.report.signer.c_str(),
                    f.report.notarized ? ", notarised" : "", f.report.stapled ? ", stapled" : "");
    if (!r.note.empty()) std::printf("%s\n", r.note.c_str());
    return 0;
}

j::Value strings(const std::vector<std::string>& list) {
    j::Array a;
    for (const std::string& x : list) a.emplace_back(x);
    return j::Value(std::move(a));
}

int cmd_install(std::span<const std::string_view> args) {
    Out out(args);
    std::string from;
    bool older = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--json") out.json = true;
        else if (args[i] == "--older") older = true;
        else if (args[i] == "--from" && i + 1 < args.size() && !args[i + 1].empty()) from = std::string(args[++i]);
        else return usage("unexpected " + clean_line(args[i], 200));
    }
    const std::string home = engine_home();
    Installed x;
    std::string error;
    const FreeBytes free_bytes = [](std::string_view path, std::uint64_t& n) { return platform::free_disk_bytes(path, n); };
    if (!from.empty() && platform::is_regular_file(from)) {
        const bool script = is_install_script(from);
        if (script ? !install_script(home, from, free_bytes, x, error, older) : !install_archive(home, from, free_bytes, x, error, older)) return out.refuse("install", error);
    } else if (!from.empty()) {
        // a feed folder, a feed service's URL or a configured feed's name: its newest JAGE Hub on the stable channel
        build::HubInstallOptions o;
        o.from = from;
        o.use = true;
        o.older = older;
        o.home = home;
        o.platform_check = own_platform_check();
        build::InstalledHub h;
        if (!build::install_hub(o, h, error)) return out.refuse("install", error);
        x = Installed{h.manifest.hub_version, h.manifest.hub_commit, h.folder, h.proof, {}};
    } else {
        const InstallSource own = own_install_source();
        if (const std::string newer = own.kind == InstallKind::None || older ? std::string() : newer_current_hub(home); !newer.empty())
            return out.refuse("install", "JAGE Hub " + newer + " is installed and newer than this " + std::string(hub_version()) + ": --older installs this one all the same");
        if (own.kind == InstallKind::Bundle) {
            BundleInstall b{home, own.path, std::string(hub_version()), std::string(hub_build_commit()), build::hub_vendor_team(), true, system_bundle_code(), free_bytes};
            if (!install_bundle(b, x, error)) return out.refuse("install", error);
        } else if (own.kind == InstallKind::Resource) {
            std::vector<std::uint8_t> bytes;
            (void)setup_archive(bytes);
            if (!install_carried(home, bytes, free_bytes, x, error, older)) return out.refuse("install", error);
        } else {
            return out.refuse("install", "this program carries no JAGE Hub to install: jage-hub hub install --from <archive, feed folder, URL or name>");
        }
    }
    if (!integrate(home, core::build_platform(), hub_integration_roots(), x.entries, error)) return out.refuse("install", "JAGE Hub " + x.version + " is installed, its system entries are not: " + error);
    const j::Value v(j::Object{{"version", j::Value(x.version)}, {"commit", j::Value(x.commit)}, {"folder", j::Value(x.folder)}, {"proof", j::Value(x.proof)},
                               {"current", j::Value(true)}, {"entries", strings(x.entries)}});
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("JAGE Hub %s is installed in %s and current\n", x.version.c_str(), x.folder.c_str());
    if (const std::string_view line = terminal_sentence(core::build_platform()); !line.empty()) std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
    return 0;
}

bool stdin_terminal() {
#if defined(_WIN32)
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(fileno(stdin)) != 0;
#endif
}

// a person at a terminal answers y or yes; anything else, or no terminal, is no
bool ask_yes(const std::string& question) {
    if (!stdin_terminal()) return false;
    std::printf("%s [y/N] ", question.c_str());
    std::fflush(stdout);
    char line[16] = {};
    if (std::fgets(line, sizeof line, stdin) == nullptr) return false;
    const std::string answer(line);
    return answer.starts_with("y") || answer.starts_with("Y");
}

// Windows removes no running program but moves it: this one leaves the folder that goes. `dir` is where it lies then, `from` where it lay.
bool move_own_program_out(const std::string& going, std::string& from, std::string& dir, std::string& error) {
    dir = platform::executable_directory();
#if defined(_WIN32)
    const std::string program = platform::executable_path();
    if (!build::program_runs_below(program, going)) return true;
    const std::string folder = platform::join(platform::temp_directory(), "jage-hub-uninstall-" + std::to_string(platform::current_process_id()));
    if (!platform::create_directories(folder) || !platform::rename(program, platform::join(folder, platform::file_name(program)))) {
        (void)platform::remove_empty_directory(folder);
        error = "nothing is removed: this program lies in " + going + " and cannot leave it; use Uninstall on JAGE Hub's About page or in Windows' list of apps";
        return false;
    }
    from = program;
    dir = folder;
#else
    (void)going, (void)from, (void)error;
#endif
    return true;
}

#if defined(_WIN32)
// Runs a script after this program without a window: a program of a shell without any console would open a console window of its own.
void start_script_hidden(const std::string& script) {
    std::string shell;
    if (!platform::get_env("ComSpec", shell) || shell.empty()) shell = "C:/Windows/System32/cmd.exe";
    const std::string line = "\"" + shell + "\" /d /s /c \"\"" + script + "\"\"";
    std::wstring wide(static_cast<std::size_t>(::MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), nullptr, 0)), L'\0');
    (void)::MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), wide.data(), static_cast<int>(wide.size()));
    STARTUPINFOW start{};
    start.cb = sizeof start;
    PROCESS_INFORMATION made{};
    if (!::CreateProcessW(nullptr, wide.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &made)) return;
    ::CloseHandle(made.hThread);
    ::CloseHandle(made.hProcess);
}
#endif

// a program that lies in %TEMP% for the uninstall removes its own folder `dir` once it ended, through a script beside that folder
void remove_own_copy_later([[maybe_unused]] const std::string& dir) {
#if defined(_WIN32)
    if (std::string(platform::file_name(dir)).rfind("jage-hub-uninstall-", 0) != 0) return;
    const std::string script = dir + ".cmd";
    std::string folder = dir;
    for (char& c : folder) if (c == '/') c = '\\';
    const std::string text = "@chcp 65001 >nul\r\n@ping -n 4 127.0.0.1 >nul\r\n@rmdir /s /q \"" + folder + "\"\r\n@del \"%~f0\"\r\n";
    if (!platform::write_text(script, text)) return;
    start_script_hidden(script);
#endif
}

int cmd_uninstall(std::span<const std::string_view> args) {
    Out out(args);
    enum class Engines : unsigned char { Ask, Keep, Remove } engines = Engines::Ask;
    std::uint32_t after = 0;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--json") out.json = true;
        else if (args[i] == "--keep-engines" && engines != Engines::Remove) engines = Engines::Keep;
        else if (args[i] == "--remove-engines" && engines != Engines::Keep) engines = Engines::Remove;
        else if (args[i] == "--after-process" && i + 1 < args.size()) {
            const std::string_view n = args[++i];
            const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), after);
            if (ec != std::errc() || end != n.data() + n.size() || after == 0) return usage("--after-process takes a process id");
        } else {
            return usage("unexpected " + clean_line(args[i], 200));
        }
    }
    // the window that asked ends first, so nothing of the Hub runs from what goes
    if (after != 0)
        for (int i = 0; i < 600 && platform::process_alive(after); ++i) platform::sleep_ns(100'000'000);
    if (after != 0 && platform::process_alive(after)) return out.refuse("uninstall", "the JAGE Hub window " + std::to_string(after) + " did not end within 60 s: quit it, then uninstall again");
    if (after == 0 && build::hub_window_runs()) return out.refuse("uninstall", "JAGE Hub's window runs: quit it first, or use Uninstall on its About page");
    const std::string home = engine_home(), state = state_directory();
    if (const std::vector<std::string> blockers = uninstall_blockers(home, state); !blockers.empty())
        return out.refuse("uninstall", "nothing is removed while " + blockers.front() + (blockers.size() > 1 ? " and " + std::to_string(blockers.size() - 1) + " more" : std::string()) +
                                           ": end it, then uninstall again");
    UninstallPlan plan;
    std::string error;
    // the engines go on a person's yes at a terminal, or with --remove-engines; a script without it keeps them
    bool engines_too = engines == Engines::Remove;
    if (engines == Engines::Ask && !out.json) {
        UninstallPlan all;
        if (!plan_uninstall(home, state, true, all, error)) return out.refuse("uninstall", error);
        engines_too = ask_yes("Remove the engines (" + std::to_string(all.engines.size()) + "), the tool home " + all.tools + ", the downloads and the feeds too? Projects stay either way.");
    }
    if (!plan_uninstall(home, state, engines_too, plan, error)) return out.refuse("uninstall", error);
    const std::string note = outside_copy_note(core::build_platform(), home, platform::executable_path());
    close_log();
    UninstallResult r;
    std::string lay_at, lies_in;
    if (!move_own_program_out(plan.hub_folder, lay_at, lies_in, error)) return out.refuse("uninstall", error);
    const bool ok = run_uninstall(plan, hub_integration_roots(), r, error);
    // an uninstall that stopped before the folders leaves the Hub whole
    if (!ok && !lay_at.empty() && platform::is_directory(platform::parent_path(lay_at))) (void)platform::rename(platform::join(lies_in, platform::file_name(lay_at)), lay_at);
    remove_own_copy_later(lies_in);
    j::Value v(j::Object{{"removed", strings(r.removed)}, {"entries", strings(r.entries)}, {"kept", strings(plan.kept)}, {"failed", strings(r.failed)},
                         {"versions", strings(plan.hub_versions)}, {"engines", strings(plan.engines_too ? plan.engines : std::vector<std::string>{})},
                         {"engines_removed", j::Value(plan.engines_too)}, {"note", j::Value(note)}});
    if (!ok) return out.refuse("uninstall", error);
    int code = 0;
    if (out.answer(v, code)) return code;
    for (const std::string& x : r.removed) std::printf("removed %s\n", x.c_str());
    for (const std::string& x : plan.kept) std::printf("kept %s\n", x.c_str());
    if (!plan.engines_too) std::printf("the engines, the tool home and the downloads stay: jage-hub hub uninstall --remove-engines removes them\n");
    if (!note.empty()) std::printf("%s\n", note.c_str());
    return 0;
}

int cmd_setup(std::span<const std::string_view> args) {
    Out out(args);
    std::string window, archive, file;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const bool value = i + 1 < args.size() && !args[i + 1].empty();
        if (args[i] == "--json") out.json = true;
        else if (args[i] == "--window" && value) window = std::string(args[++i]);
        else if (args[i] == "--archive" && value) archive = std::string(args[++i]);
        else if (args[i] == "--out" && value) file = std::string(args[++i]);
        else return usage("unexpected " + clean_line(args[i], 200));
    }
    if (window.empty() || archive.empty() || file.empty()) return usage("setup needs --window, --archive and --out");
    std::string error;
    if (!make_setup_program(window, archive, file, error)) return out.refuse("setup", error);
    std::vector<std::uint8_t> bytes;
    (void)platform::read_file(file, bytes);
    const j::Value v(j::Object{{"setup", j::Value(file)}, {"size", j::Value(static_cast<std::uint64_t>(bytes.size()))}});
    int code = 0;
    if (out.answer(v, code)) return code;
    std::printf("wrote the setup program %s with %s as its resource\n", file.c_str(), archive.c_str());
    return 0;
}

int cmd_hub(std::span<const std::string_view> args) {
    if (args.empty()) return usage("hub needs status, check, update, use, versions, verify, settings, pack, publish, sign, install, uninstall or setup");
    const std::string_view sub = args[0];
    const std::span<const std::string_view> rest = args.subspan(1);
    if (sub == "status") return cmd_status(rest);
    if (sub == "check") return cmd_check(rest);
    if (sub == "update") return cmd_update(rest);
    if (sub == "use") return cmd_use(rest);
    if (sub == "versions") return cmd_versions(rest);
    if (sub == "verify") return cmd_verify(rest);
    if (sub == "settings") return cmd_settings(rest);
    if (sub == "pack") return cmd_pack(rest);
    if (sub == "publish") return cmd_publish(rest);
    if (sub == "seal") return cmd_seal(rest);
    if (sub == "engine-pack") return cmd_engine_pack(rest);
    if (sub == "engine-list") return cmd_engine_list(rest);
    if (sub == "released") return cmd_released(rest);
    if (sub == "sign") return cmd_sign(rest);
    if (sub == "install") return cmd_install(rest);
    if (sub == "uninstall") return cmd_uninstall(rest);
    if (sub == "setup") return cmd_setup(rest);
    return usage("unknown hub command " + clean_line(sub, 200));
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("hub", "hub",
             "JAGE Hub itself: its status and trusted keys, the check of its update source, the update with its signatures checked before the switch and the way back, "
             "the installed versions, use and verify one, the settings of its channel and source, its package packed, published, sealed and signed, an engine's release folder packed and listed for the public source, the signed lists of a release checked with their files, its first install, "
             "its uninstall and the Windows setup program",
             jage::hub::kUsage, &jage::hub::cmd_hub, None);
