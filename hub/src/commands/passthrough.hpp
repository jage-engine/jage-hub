#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace jage::hub {

// A command the console program passes to an engine's jage: what the terminal gets of its lines, its value and its end.
// `engine` names the engine ("engine 0.1.0-dev (0123456789ab)"), `what` the command ("package add").

// The longest line of an engine's output a passed command prints or logs, in code points.
inline constexpr std::size_t kPassedLine = 4000;

// The sentence cleaned on stdout; exit 1.
int refuse_line(std::string_view sentence);
// The engine's --json answer parsed and written again whole; a refusal when it is no JSON.
int print_engine_value(std::string_view out, std::string_view engine, std::string_view what);
// Each line of the engine's output: a JSON record written again, any other line cleaned.
void print_engine_lines(std::string_view text);
// The code the Hub ends with for the engine's exit: 0, 1 and 2 pass, anything else is a refusal that names it.
int passed_code(int code, int signal, std::string_view engine, std::string_view what);
// A run with no limit: its lines reach the terminal as they come, or with --json its one value at the end; stderr goes to the log.
int stream_engine(const std::string& program, const std::vector<std::string>& args, std::string_view engine, std::string_view what, bool json);

}  // namespace jage::hub
