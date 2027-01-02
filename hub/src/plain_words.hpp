#pragma once
#include <string>
#include <string_view>

// The package library's refusals in plain words, each with the way to go on (docs/development.md "When a download fails").
namespace jage::hub {

enum class Trouble : unsigned char { None, NoAnswer, Cut, OldList, BadList, BadPackage, OtherServer, Busy, NoList, NoFile, NoSecureLine, Disk };
// What a library sentence means; None when its own words say it best.
[[nodiscard]] Trouble trouble_of(std::string_view sentence) noexcept;

// `server` begins the sentence: "The JAGE download server" or "The source studio".
[[nodiscard]] std::string plain_words(Trouble trouble, std::string_view server);
// The refusal of an archive a person chose.
[[nodiscard]] std::string plain_words_of_file(Trouble trouble);

}  // namespace jage::hub
