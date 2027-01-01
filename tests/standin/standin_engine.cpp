// jage_standin_engine: answers as an engine's jage by replaying a recording of tools/record_contract.py, and records the lines it was started with.
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace j = jage::core::json;
namespace p = jage::platform;

namespace {

std::string slashes(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c == '\\') c = '/';
    return out;
}

std::string member(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

void replace_all(std::string& text, std::string_view from, std::string_view to) {
    if (from.empty()) return;
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) text.replace(at, from.size(), to);
}

// A word as the recording holds it: the test's folders as {work} and {engine}.
std::string recorded_word(std::string_view word, const std::string& work, const std::string& engine) {
    const std::string w = slashes(word);
    const auto under = [&w](const std::string& root) { return !root.empty() && w.starts_with(root) && (w.size() == root.size() || w[root.size()] == '/'); };
    // the deeper folder first: a test may keep its engine below its work folder
    if (engine.size() > work.size() && under(engine)) return "{engine}" + w.substr(engine.size());
    if (under(work)) return "{work}" + w.substr(work.size());
    if (under(engine)) return "{engine}" + w.substr(engine.size());
    return std::string(word);
}

void write_out(std::FILE* f, const std::string& text) {
    if (!text.empty()) std::fwrite(text.data(), 1, text.size(), f);
    std::fflush(f);
}

}  // namespace

int main() {
    const std::vector<std::string> argv = p::process_arguments();
    // the process a run with linger_ms leaves behind: it holds the stand-in's stderr until its time is up
    if (argv.size() == 3 && argv[1] == "--standin-linger") {
        long long ms = 0;
        (void)std::from_chars(argv[2].data(), argv[2].data() + argv[2].size(), ms);
        p::sleep_ns(ms * 1'000'000);
        return 0;
    }
    const std::string here = p::executable_directory();
    std::string text;
    j::Value config;
    j::ParseError error;
    if (!p::read_text(p::join(here, "standin.json"), text) || !j::parse(text, config, error)) {
        std::fprintf(stderr, "jage_standin_engine: no standin.json beside %s\n", here.c_str());
        return 97;
    }
    const std::string recording = member(config, "recording");
    const std::string work = slashes(member(config, "work"));
    const std::string engine = slashes(member(config, "engine"));
    const std::string user = slashes(member(config, "user"));
    std::vector<std::string> words;
    j::Array raw;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        words.push_back(recorded_word(argv[i], work, engine));
        raw.emplace_back(argv[i]);
    }
    // the same line started again takes the next recorded run of it: a remove, then the remove of nothing
    std::size_t earlier = 0;
    j::Array recorded_words;
    for (const std::string& w : words) recorded_words.emplace_back(w);
    const j::Value these(std::move(recorded_words));
    const std::string calls = member(config, "calls");
    if (!calls.empty() && p::read_text(calls, text)) {
        std::size_t start = 0;
        while (start < text.size()) {
            const std::size_t end = std::min(text.find('\n', start), text.size());
            j::Value seen;
            if (j::parse(std::string_view(text).substr(start, end - start), seen, error) && seen.find("words") != nullptr && j::write(*seen.find("words")) == j::write(these)) ++earlier;
            start = end + 1;
        }
    }
    if (!calls.empty()) {
        p::AppendFile f;
        std::string serial;
        if (words.size() > 1 && words[1] == "devices" && p::get_env("ANDROID_SERIAL", serial)) raw.emplace_back("ANDROID_SERIAL=" + serial);
        j::Object line;
        line.emplace_back("args", j::Value(std::move(raw)));
        line.emplace_back("words", these);
        line.emplace_back("cwd", j::Value(p::current_directory()));
        if (!f.open(calls) || !f.write(j::write_line(j::Value(std::move(line))))) std::fprintf(stderr, "jage_standin_engine: cannot write %s\n", calls.c_str());
    }
    std::vector<p::FileInfo> files;
    if (!p::list_directory(recording, files)) {
        std::fprintf(stderr, "jage_standin_engine: cannot read the recording %s\n", recording.c_str());
        return 97;
    }
    std::vector<j::Value> matches;
    for (const p::FileInfo& file : files) {
        if (file.directory || p::extension(file.name) != ".json") continue;
        j::Value doc;
        if (!p::read_text(p::join(recording, file.name), text) || !j::parse(text, doc, error) || member(doc, "format") != "jage-contract-recording") continue;
        const j::Value* runs = doc.find("runs");
        if (runs == nullptr || runs->type() != j::Type::Array) continue;
        for (const j::Value& run : runs->as_array()) {
            const j::Value* args = run.find("args");
            if (args == nullptr || args->type() != j::Type::Array || args->as_array().size() != words.size()) continue;
            bool same = true;
            for (std::size_t i = 0; i < words.size() && same; ++i) same = args->as_array()[i].type() == j::Type::String && args->as_array()[i].as_string() == words[i];
            if (same) matches.push_back(run);
        }
    }
    if (!matches.empty()) {
        const j::Value& run = matches[std::min(earlier, matches.size() - 1)];
        if (const j::Value* linger = run.find("linger_ms"); linger != nullptr && linger->type() == j::Type::Int) {
            // never destroyed, so it outlives this process; its process id goes to the linger file
            auto* left = new p::Process();
            const std::string ms = std::to_string(linger->as_int());
            const std::string_view linger_words[] = {"--standin-linger", ms};
            // linger_apart: in a process group or job of its own, out of reach of the tree the stand-in runs in
            const j::Value* apart = run.find("linger_apart");
            const p::ProcessTree tree = apart != nullptr && apart->type() == j::Type::Bool && apart->as_bool() ? p::ProcessTree::Whole : p::ProcessTree::Child;
            if (!left->start(p::ProgramClass::Engine, p::executable_path(), linger_words, {}, false, {}, tree) || !p::write_text(member(config, "linger"), std::to_string(left->pid()))) {
                std::fprintf(stderr, "jage_standin_engine: cannot leave a process behind\n");
                return 97;
            }
        }
        if (const j::Value* hang = run.find("hang_ms"); hang != nullptr && hang->type() == j::Type::Int) p::sleep_ns(hang->as_int() * 1'000'000);
        // files: what the engine's run wrote, made empty where they are not there yet, so the folder stands as the engine left it
        if (const j::Value* written = run.find("files"); written != nullptr && written->type() == j::Type::Array)
            for (const j::Value& wrote : written->as_array()) {
                if (wrote.type() != j::Type::String) continue;
                std::string path = wrote.as_string();
                replace_all(path, "{work}", work);
                replace_all(path, "{engine}", engine);
                if (p::exists(path)) continue;
                if (!p::create_directories(std::string(p::parent_path(path))) || !p::write_text(path, "")) {
                    std::fprintf(stderr, "jage_standin_engine: cannot write %s\n", path.c_str());
                    return 97;
                }
            }
        // gone_after: the program renames itself away, so the next start of it fails as a removed engine's does
        if (const j::Value* gone = run.find("gone_after"); gone != nullptr && gone->type() == j::Type::Bool && gone->as_bool()) {
            const std::string self = p::executable_path();
            if (!p::rename(self, self + ".gone")) {
                std::fprintf(stderr, "jage_standin_engine: cannot rename %s\n", self.c_str());
                return 97;
            }
        }
        std::string out = member(run, "stdout"), err = member(run, "stderr");
        for (std::string* s : {&out, &err}) {
            replace_all(*s, "{work}", work);
            replace_all(*s, "{engine}", engine);
            replace_all(*s, "{user}", user);
        }
        write_out(stdout, out);
        write_out(stderr, err);
        // hang_after_ms: the records are out and the run keeps going, as an install between two steps
        if (const j::Value* after = run.find("hang_after_ms"); after != nullptr && after->type() == j::Type::Int) p::sleep_ns(after->as_int() * 1'000'000);
        const j::Value* code = run.find("exit");
        return code != nullptr && code->type() == j::Type::Int ? static_cast<int>(code->as_int()) : 0;
    }
    std::string line;
    for (const std::string& w : words) line += " " + w;
    std::fprintf(stderr, "jage_standin_engine: %s holds no answer to:%s\n", recording.c_str(), line.c_str());
    return 97;
}
