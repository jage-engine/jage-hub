#include "commands/passthrough.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

#include "engine_client.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

std::string shown_line(std::string_view line) {
    j::Value v;
    j::ParseError error;
    if (!line.empty() && (line.front() == '{' || line.front() == '[') && j::parse(line, v, error)) return j::write_line(v);
    return clean_line(line, kPassedLine) + "\n";
}

}  // namespace

int refuse_line(std::string_view sentence) {
    std::printf("%s\n", clean_line(sentence, kPassedLine).c_str());
    return 1;
}

void print_engine_lines(std::string_view text) {
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string_view line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const std::string shown = shown_line(line);
        std::fwrite(shown.data(), 1, shown.size(), stdout);
        start = end + 1;
    }
    std::fflush(stdout);
}

int passed_code(int code, int signal, std::string_view engine, std::string_view what) {
    if (signal != 0) return refuse_line(std::string(engine) + " ended " + std::string(what) + " by signal " + std::to_string(signal));
    if (code == 0 || code == 1 || code == 2) return code;
    return refuse_line(std::string(engine) + " ended " + std::string(what) + " with exit code " + std::to_string(code));
}

int print_engine_value(std::string_view out, std::string_view engine, std::string_view what) {
    j::Value v;
    j::ParseError error;
    if (!j::parse(out, v, error)) return refuse_line(std::string(engine) + " printed no JSON for " + std::string(what) + ": " + clean_line(error.message, 400));
    std::printf("%s", j::write(v).c_str());
    return 0;
}

int stream_engine(const std::string& program, const std::vector<std::string>& args, std::string_view engine, std::string_view what, bool json) {
    std::vector<std::string_view> words(args.begin(), args.end());
    platform::Process p;
    if (!platform::is_absolute(program) || !platform::exists(program) || !p.start(platform::ProgramClass::Engine, program, words, platform::current_directory(), true)) return refuse_line("cannot start " + program);
    p.close_stdin();
    std::string out, err;
    bool out_open = true, err_open = true;
    std::int64_t ended_ns = 0;
    const Limits limits;
    const std::int64_t drain_ns = std::int64_t{limits.drain_ms} * 1'000'000;
    while (out_open || err_open) {
        const std::int64_t now = platform::monotonic_ns();
        if (ended_ns == 0 && !p.running()) ended_ns = now;
        if (ended_ns != 0 && now - ended_ns >= drain_ns) break;
        if (out_open && !p.read(out, 20)) out_open = false;
        if (err_open && !p.read_stderr(err, out_open ? 0 : 20)) err_open = false;
        if (const std::size_t cut = out.rfind('\n'); !json && cut != std::string::npos) {
            print_engine_lines(std::string_view(out).substr(0, cut));
            out.erase(0, cut + 1);
        }
        // stderr goes to the log by lines, a line without its end once it is long
        if (const std::size_t cut = err.rfind('\n'); cut != std::string::npos) {
            log_child_stderr(std::string_view(err).substr(0, cut), kPassedLine);
            err.erase(0, cut + 1);
        } else if (err.size() > kPassedLine * 4) {
            log_child_stderr(err, kPassedLine);
            err.clear();
        }
        if (out.size() > limits.output_bytes) {
            p.kill();
            (void)p.wait(5000);
            return refuse_line(std::string(engine) + " printed more than " + std::to_string(limits.output_bytes) + " bytes for " + std::string(what));
        }
    }
    log_child_stderr(err, kPassedLine);
    const int code = p.wait(-1);
    if (json && code == 0 && p.term_signal() == 0) return print_engine_value(out, engine, what);
    print_engine_lines(out);
    return passed_code(code, p.term_signal(), engine, what);
}

}  // namespace jage::hub
