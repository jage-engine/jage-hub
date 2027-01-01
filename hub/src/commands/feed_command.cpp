#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engines.hpp"
#include "projects.hpp"
#include "public_source.hpp"
#include "jage/core/command.hpp"
#include "jage/core/json.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::string_view kUsage =
    "list [--json] | add <name> <folder or https URL> [--token-file <file>] [--pin <sha256>] [--json] | add --access <file> [--name <name>] [--json] | add --public [--json] | "
    "remove <name> [--json]";

int usage(std::string_view why) {
    std::printf("%.*s\nusage: jage-hub feed %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(kUsage.size()), kUsage.data());
    return 2;
}

int refuse(std::string_view what, std::string_view sentence) {
    std::printf("%.*s failed: %s\n", static_cast<int>(what.size()), what.data(), clean_line(sentence, 2000).c_str());
    return 1;
}

std::string row_text(const FeedRow& f) {
    std::string text = f.name + ": " + f.location;
    if (f.open_source) return text + ", the public source of the open engine";
    if (!f.token_file.empty()) text += ", token file " + f.token_file;
    if (!f.pin.empty()) text += ", pin " + f.pin;
    return text;
}

int cmd_list(std::span<const std::string_view> args) {
    bool json = false;
    for (const std::string_view a : args) {
        if (a == "--json") json = true;
        else return usage("unexpected " + clean_line(a, 200));
    }
    std::vector<FeedRow> rows;
    std::string error;
    if (!configured_feeds(engine_home(), rows, error)) return refuse("feed list", error);
    if (json) {
        j::Array feeds;
        for (const FeedRow& f : rows) feeds.push_back(feed_json(f));
        std::printf("%s", j::write(j::Value(j::Object{{"feeds", j::Value(std::move(feeds))}})).c_str());
        return 0;
    }
    for (const FeedRow& f : rows) std::printf("%s\n", row_text(f).c_str());
    if (rows.empty()) std::printf("no feed is configured: jage-hub feed add <name> <folder or https URL>, or jage-hub feed add --access <file>\n");
    return 0;
}

int cmd_add(std::span<const std::string_view> args) {
    std::vector<std::string> words;
    std::string access, name, token_file, pin;
    bool json = false, open_source = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == "--access") { if (!has_value) return usage("--access needs an access file"); access = std::string(args[++i]); }
        else if (a == "--name") { if (!has_value) return usage("--name needs a name"); name = std::string(args[++i]); }
        else if (a == "--token-file") { if (!has_value) return usage("--token-file needs a file"); token_file = std::string(args[++i]); }
        else if (a == "--pin") { if (!has_value) return usage("--pin needs a SHA-256"); pin = std::string(args[++i]); }
        else if (a == "--public") open_source = true;
        else if (a == "--json") json = true;
        else if (!a.starts_with("-")) words.emplace_back(a);
        else return usage("unexpected " + clean_line(a, 200));
    }
    FeedRow row;
    std::string error;
    if (open_source) {
        if (!words.empty() || !access.empty() || !name.empty() || !token_file.empty() || !pin.empty()) return usage("--public takes no name, folder or file: the source is compiled into JAGE Hub");
        std::vector<FeedRow> rows;
        if (!add_public_source(state_directory(), engine_home(), error) || !configured_feeds(engine_home(), rows, error)) return refuse("feed add", error);
        for (FeedRow& f : rows)
            if (f.open_source || f.location == public_source().location) row = std::move(f);
    } else if (!access.empty()) {
        if (!words.empty() || !token_file.empty() || !pin.empty()) return usage("an access file names the location, the token and the pin itself");
        if (!add_feed_from_access(engine_home(), access, name, row, error)) return refuse("feed add", error);
    } else {
        if (words.size() != 2 || !name.empty()) return usage("add needs a name and a folder or https URL, --access <file> or --public");
        if (!add_feed(engine_home(), words[0], words[1], token_file, pin, row, error)) return refuse("feed add", error);
    }
    if (json) {
        std::printf("%s", j::write(feed_json(row)).c_str());
        return 0;
    }
    std::printf("added the feed %s\n", row_text(row).c_str());
    return 0;
}

int cmd_remove(std::span<const std::string_view> args) {
    std::string name;
    bool json = false;
    for (const std::string_view a : args) {
        if (a == "--json") json = true;
        else if (!a.starts_with("-") && name.empty()) name = std::string(a);
        else return usage("unexpected " + clean_line(a, 200));
    }
    if (name.empty()) return usage("remove needs a feed's name");
    std::string error;
    if (!remove_configured_feed(state_directory(), engine_home(), name, error)) return refuse("feed remove", error);
    if (json) {
        std::printf("%s", j::write(j::Value(j::Object{{"removed", j::Value(clean_word(name))}})).c_str());
        return 0;
    }
    std::printf("removed the feed %s\n", clean_word(name).c_str());
    return 0;
}

int cmd_feed(std::span<const std::string_view> args) {
    if (args.empty()) return usage("feed needs list, add or remove");
    const std::string_view sub = args[0];
    const std::span<const std::string_view> rest = args.subspan(1);
    if (sub == "list") return cmd_list(rest);
    if (sub == "add") return cmd_add(rest);
    if (sub == "remove") return cmd_remove(rest);
    return usage("unknown feed command " + clean_line(sub, 200));
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("feed", "hub",
             "the feeds this user's engines come from (<home>/feeds.json): list them, add a folder or an https URL with a token file and a certificate pin, or the "
             "access file a feed service gave, which names all three; remove one by name; --public brings back the public source of the open engine after a removal. A token is "
             "read at each use and never printed",
             jage::hub::kUsage, &jage::hub::cmd_feed, None);
