#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine_client.hpp"
#include "jage/core/json.hpp"

namespace hubtest {

// The version of a stand-in engine that names no other, whatever engine the Hub is built with.
inline constexpr const char* kStandinVersion = "0.1.0-dev";

// A stand-in engine: jage_standin_engine copied to <root>/engine/bin/jage with its standin.json, replaying one recording folder.
struct Standin {
    std::string root, engine, program, calls, work;
    std::string run;     // an empty folder a test's client runs its queries in
    std::string linger;  // the process id of the process a run with linger_ms left behind
};
// `work` is the test's folder that stands for {work} in the recording.
[[nodiscard]] bool make_standin(const std::string& root, const std::string& recording, const std::string& work, Standin& out);
// An engine package of `commit` with the stand-in, its standin.json and, unless `launcher` is false (an engine of before the selection
// file), the engine's jage-launcher, of `version` or kStandinVersion, signed with the development key into `scratch`, or into the folder feed `feed` when it is named.
[[nodiscard]] bool pack_standin(const std::string& home, const std::string& commit, const std::string& recording, const std::string& work, const std::string& scratch,
                                const std::string& feed, Standin& out, std::string& archive, bool launcher = true, const std::string& version = {});
// The same, installed into `home` through the package library; `use` makes it the current engine.
[[nodiscard]] bool install_standin(const std::string& home, const std::string& commit, const std::string& recording, const std::string& work, const std::string& scratch,
                                   bool use, Standin& out, bool launcher = true);
// The command lines the stand-in was started with, oldest first.
[[nodiscard]] std::vector<std::vector<std::string>> calls(const Standin& s);
// The working directory of the stand-in's last start.
[[nodiscard]] std::string last_cwd(const Standin& s);
// Waits up to 30 s until the stand-in recorded `count` lines (a detached start); a hang guard, not a measure.
[[nodiscard]] bool wait_for_calls(const Standin& s, std::size_t count);

// The recorded contract numbers of tests/contract/recorded, "before" left out, lowest first.
[[nodiscard]] std::vector<std::string> recorded_numbers();
[[nodiscard]] std::string recorded(std::string_view folder);
// A copy of a recording folder into `to`, for a test that rewrites it.
[[nodiscard]] bool copy_recording(std::string_view from, const std::string& to);
[[nodiscard]] bool read_json(const std::string& file, jage::core::json::Value& out);
[[nodiscard]] bool write_json(const std::string& file, const jage::core::json::Value& v);
// Rewrites the stdout of the first run of `feature` in a copied recording.
[[nodiscard]] bool rewrite_stdout(const std::string& folder, std::string_view feature, std::string_view stdout_text, int exit_code);
// The stdout of the run `index` of `feature` in a recording; empty when it has none.
[[nodiscard]] std::string run_stdout(const std::string& folder, std::string_view feature, std::size_t index);
// A copied recording whose `contract --json` names `commit` as the engine's, as the engine a package of that commit installs answers.
[[nodiscard]] bool answer_as(const std::string& folder, std::string_view commit);
// Writes one more feature file into a copied recording: a run of `args` with its stdout, exit code and hang_ms or hang_after_ms.
[[nodiscard]] bool add_run(const std::string& folder, std::string_view feature, const std::vector<std::string>& args, std::string_view stdout_text, int exit_code,
                           std::string_view hang_key = {}, std::int64_t hang = 0);
// Sets a member of the run `index` of `feature` in a copied recording: hang_ms, linger_ms, stderr.
[[nodiscard]] bool set_run_member(const std::string& folder, std::string_view feature, std::size_t index, std::string_view key, jage::core::json::Value value);

// The parameters of a recorded run, {work} replaced by the test's folder.
[[nodiscard]] jage::hub::Params params_of(const jage::core::json::Value& run, const std::string& work);
[[nodiscard]] std::string with_work(std::string_view text, const std::string& work);

// The messages core::emit sent while it lives.
class LogCapture {
public:
    LogCapture();
    ~LogCapture();
    LogCapture(const LogCapture&) = delete;
    LogCapture& operator=(const LogCapture&) = delete;
    [[nodiscard]] bool holds(std::string_view text) const;
    std::vector<std::string> lines;
};

}  // namespace hubtest
