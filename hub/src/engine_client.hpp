#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "jage/core/json.hpp"
#include "jage/platform/operations.hpp"

namespace jage::hub {

// The contract majors this Hub speaks; kContractMin rises only by a decision of its own.
inline constexpr std::int64_t kContractMin = 1;
inline constexpr std::int64_t kContractMax = 1;

// The time limits of a call: a query has one, an operation has Cancel instead.
struct Limits {
    int query_ms = 30'000;
    int fix_ms = 600'000;   // a doctor fix and a package removal write and install; they have no --progress, so a limit stands in for Cancel
    int feed_ms = 600'000;  // a feed read: the engine waits up to 70 s per feed; Cancel ends it sooner
    int tail_chars = 2000;
    int drain_ms = 2000;                     // how long a pipe is read after the child ended
    std::size_t output_bytes = 16u << 20;    // a stream longer than this is a broken answer
};

// The three readings of the first run of `jage contract --json`.
enum class Reading : std::uint8_t { Contract, BeforeHub, DoesNotStart };
[[nodiscard]] std::string_view reading_name(Reading r) noexcept;

struct Handshake {
    Reading reading = Reading::DoesNotStart;
    std::int64_t major = 0, minor = 0;
    std::string version, commit, system, profile;
    std::vector<std::string> features;
    std::string version_text;  // BeforeHub: the first line `jage version` printed
    std::string output;        // DoesNotStart: the last characters the engine wrote
    std::string why;           // DoesNotStart: what happened
    [[nodiscard]] bool lists(std::string_view feature) const;
};

// Where an engine stands with this Hub: the rows of the table in 4.6.
enum class Standing : std::uint8_t { Speaks, BeforeHub, OlderMajor, NewerMajor, DoesNotStart };
[[nodiscard]] Standing standing(const Handshake& h) noexcept;
// The row's line: empty for an engine the Hub speaks with, else "built before JAGE Hub", "needs a newer JAGE Hub" and the others.
[[nodiscard]] std::string standing_text(const Handshake& h);

// Whether a control that needs a feature is offered, and the sentence of a disabled one.
struct Gate {
    bool offered = false;
    std::string sentence;
};
[[nodiscard]] Gate gate(const Handshake& h, std::string_view feature);

// The features of 4.5 the Hub reads, of one contract major: how each is called and the members the Hub reads with their types.
enum class CallKind : std::uint8_t { Query, Operation, Launch };
struct Member {
    std::string path;    // "platforms[].state"
    std::string type;    // "string", "integer", "number", "boolean", "array", "object", with ", open set" or ", or null"
    bool added = false;  // added by a minor after the feature's first: checked for its type where present
};
struct FeatureSpec {
    std::string id;
    CallKind kind = CallKind::Query;
    std::string group;  // the operation group of an Operation
    std::vector<Member> members;
};
// The parameters every command line of the contract is built from; a builder reads the ones its feature takes.
struct Params {
    std::string folder, project, platform, name, template_id, text, version, to, finding, created_from, archives, device;
    std::vector<std::string> feeds, names, platforms, key_files, parts;
    std::vector<std::string> accept;  // "<licence id>=<hash prefix>" of a text a person accepted in the licence dialog
    bool offline = false, dry_run = false;
    std::int64_t started_at_ms = -1;
};
// One adapter per contract major: the feature table and the command lines of that major.
class ContractAdapter {
public:
    virtual ~ContractAdapter() = default;
    [[nodiscard]] virtual std::int64_t major() const noexcept = 0;
    [[nodiscard]] virtual std::span<const FeatureSpec> features() const = 0;
    // The arguments after the program; false for a feature this adapter does not call, or with `refusal` for parameters no line can carry.
    [[nodiscard]] virtual bool line(std::string_view feature, const Params& p, std::vector<std::string>& args, std::string& refusal) const = 0;
    [[nodiscard]] const FeatureSpec* find(std::string_view feature) const;
};
// The adapter of a major, null outside kContractMin to kContractMax.
[[nodiscard]] const ContractAdapter* adapter_for(std::int64_t major);

// Every feature id the Hub uses with the first engine version and contract number recorded with it (tests/contract/recorded, written by tools/record_contract.py).
struct FirstVersion {
    std::string_view feature, version, contract;
};
[[nodiscard]] std::span<const FirstVersion> first_versions() noexcept;
[[nodiscard]] std::string_view first_version(std::string_view feature) noexcept;
// The sentence of a control whose feature the engine does not list: "needs engine <version> or newer (contract <major>.<minor>)".
[[nodiscard]] std::string needs_engine(std::string_view feature);

// Checks the members the Hub reads of `feature` in `value` (the whole output, or an operation's last record); empty when they parse.
[[nodiscard]] std::string check_members(const FeatureSpec& spec, const core::json::Value& value);

// Closed: the gate is shut; Refused: the engine or the adapter said no; Defect: exit 2 on a listed feature; Broken: no usable answer; Cancelled: a person ended it.
enum class Failure : std::uint8_t { None, Closed, Refused, Defect, Broken, Cancelled };
// The answer of a call: the engine's JSON unchanged, or why there is none.
struct Answer {
    Failure failure = Failure::None;
    std::string sentence;      // what the Hub shows for a failure
    core::json::Value value;   // a query's output; an operation's last record
    std::string command_line;  // for the log
    bool started = false;      // the engine's program ran, so a write may have begun
    [[nodiscard]] bool ok() const noexcept { return failure == Failure::None; }
};

// The one place that starts an engine's jage and reads its JSON; it never reads a file of the engine by a path of its own.
class EngineClient {
public:
    // `program`: an absolute path, never looked up in PATH. `working_directory`: the folder every query runs in, run_directory(state) so no
    // bare name an engine reads names a folder by chance. A query blocks its caller up to its limit: never call one on the window's thread.
    EngineClient(std::string program, Limits limits, std::string working_directory);
    // <home>/<commit>/engine/bin/jage.
    [[nodiscard]] static std::string program_of(std::string_view home, std::string_view commit);
    // The SHA-256 of an installed engine's signed manifest, the key of the cached handshake beside its commit; empty when it cannot be read.
    [[nodiscard]] static std::string manifest_sha256(std::string_view home, std::string_view commit);

    [[nodiscard]] const std::string& program() const noexcept { return program_; }
    // The first run of `jage contract --json` with its three readings; sets this client's handshake. `stop` ends it as a DoesNotStart.
    const Handshake& handshake(const std::atomic<bool>* stop = nullptr);
    // The handshake from <state>/engines.json when it holds `commit` with `manifest_sha256`, else run and recorded there (not a DoesNotStart).
    const Handshake& handshake_cached(std::string_view state, std::string_view commit, std::string_view manifest_sha256, const std::atomic<bool>* stop = nullptr);
    void use_handshake(Handshake h);
    [[nodiscard]] const Handshake& known() const noexcept { return handshake_; }
    [[nodiscard]] Gate gate(std::string_view feature) const { return hub::gate(handshake_, feature); }

    // The command line of a feature as this engine's adapter builds it; empty with `why` when the gate is closed.
    [[nodiscard]] std::vector<std::string> line(std::string_view feature, const Params& p, std::string& why) const;
    // A query: the line run with the query limit, its output checked against the members the Hub reads.
    // `stop` set ends the run as Cancelled.
    [[nodiscard]] Answer query(std::string_view feature, const Params& p, const std::atomic<bool>* stop = nullptr) const;
    // An operation: its description for platform::Operations (the operation adds --progress), with the feature's group.
    [[nodiscard]] bool operation(std::string_view feature, const Params& p, std::string title, platform::OperationDesc& out, std::string& why) const;
    [[nodiscard]] std::uint64_t start(platform::Operations& ops, std::string_view feature, const Params& p, std::string title, std::string& why) const;
    // An ended operation's answer: its last record checked, exit 2 without a record named as a defect with the line `start` ran.
    [[nodiscard]] Answer finished(std::string_view feature, const platform::OperationState& state) const;
    // An engine before the contract has no --progress: `export install <platform>` run with the fix limit in place of Cancel, `keep` asked between
    // reads (false ends the child's tree as Cancel does), stderr in the log; the answer's value is {"line": its last stdout line}.
    [[nodiscard]] Answer install_export_before_contract(std::string_view platform, const std::function<bool()>& keep) const;
    // `jage editor <folder>` started detached, with --created-from and --started-at where the engine lists them; the pid, 0 with `why`.
    [[nodiscard]] std::uint32_t open_editor(std::string_view folder, std::string_view created_from, std::int64_t started_at_ms, std::string& why) const;

    // The newest command lines this client ran, at most kRanKept, the newest last (tests and the log).
    static constexpr std::size_t kRanKept = 64;
    [[nodiscard]] const std::vector<std::string>& ran() const noexcept { return ran_; }

private:
    std::string program_;
    Limits limits_;
    std::string working_directory_;
    Handshake handshake_;
    mutable std::vector<std::string> ran_;
    mutable std::vector<std::pair<std::uint64_t, std::string>> started_;  // the line of each started operation by its id
    void note(std::string line) const;
    [[nodiscard]] Failure build(std::string_view feature, const Params& p, std::vector<std::string>& args, std::string& why) const;
    [[nodiscard]] Answer defect(std::string_view feature, const std::string& command_line) const;
};

// The record of <state>/engines.json: the handshake of `commit` when its manifest hash is `manifest_sha256`.
[[nodiscard]] bool read_cached_handshake(std::string_view state, std::string_view commit, std::string_view manifest_sha256, Handshake& out);
[[nodiscard]] bool write_cached_handshake(std::string_view state, std::string_view commit, std::string_view manifest_sha256, const Handshake& h);
// Verify and a reinstall forget a commit's record.
bool forget_cached_handshake(std::string_view state, std::string_view commit);
[[nodiscard]] std::string engines_path(std::string_view state);

// A child's stderr into hub.log as an operation's is: a line `<subsystem>: <message>` under its subsystem, any other line under hub.
void log_child_stderr(std::string_view text, std::size_t max_chars);

// One command line as the log writes it: words joined by spaces, a word with a space or a quote quoted.
[[nodiscard]] std::string command_text(std::string_view program, std::span<const std::string> args);

// A run with a time limit: both streams read until the child ended and `drain_ms` after it, at most `output_bytes` each; the child's whole
// tree ended at the limit or past the bytes. A program that is no absolute path is not started.
struct QueryRun {
    bool started = false, timed_out = false, overflow = false, cancelled = false;
    int exit_code = -1, signal = 0;
    std::string out, err;
};
// `keep`, when set, is asked between reads: false ends the tree as the limit does, `cancelled` set. `without_android_serial` leaves that variable out of the child's environment.
[[nodiscard]] QueryRun run_with_limit(std::string_view program, std::span<const std::string> args, int limit_ms, std::string_view working_directory, const Limits& limits,
                                      const std::function<bool()>& keep = {}, bool without_android_serial = false);
// The limit of a query: the fix limit for a write (doctor --fix, new, package remove, a store removal, a module's removal or prune), the feed limit
// for a feed read (doctor without --offline, a module's licence text read from the publisher), else the query limit.
[[nodiscard]] int query_limit(const Limits& limits, std::string_view feature, const Params& p);

// The one helper for every engine- or project-supplied text the list, a terminal or the window shows: invalid UTF-8, control characters (every
// escape sequence) and bidi overrides replaced, at most `max_chars` code points, the start kept (`clean_line`, one line) or the end (`clean_tail`).
[[nodiscard]] std::string clean_line(std::string_view text, std::size_t max_chars);
[[nodiscard]] std::string clean_tail(std::string_view text, std::size_t max_chars);
// An identity value (version, commit, system, profile, feature id): printable ASCII without spaces, at most 64 characters, else replaced by '?'.
[[nodiscard]] std::string clean_word(std::string_view text);
// <state>/run, the owner-only folder the Hub's engine queries run in, emptied of anything a child left there; empty when it cannot be made.
[[nodiscard]] std::string run_directory(std::string_view state);

}  // namespace jage::hub
