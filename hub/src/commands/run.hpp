#pragma once
#include <span>
#include <string>
#include <string_view>

namespace jage::hub {

// The faces of one source set: the console program jage-hub, and on Windows the window program JAGE Hub.exe.
enum class Face : unsigned char { Console, Window };

// The program's entry on its UTF-8 arguments: none opens the window, a command runs and exits with its code (1 a refusal, 2 usage).
int run_main(std::span<const std::string> args, Face face);
// The command dispatch of run_main, without the log it installs first.
int run_command_line(std::span<const std::string> args, Face face);
[[nodiscard]] Face face() noexcept;
// The console program jage-hub beside this program, which the window starts its operations with.
[[nodiscard]] std::string console_program();
// console_program's rule on a program's path: the console program beside it, below it in bin (Windows), else the program itself (macOS bundle).
[[nodiscard]] std::string console_program_for(std::string_view program, bool windows);

}  // namespace jage::hub
