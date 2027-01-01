#include "plain_words.hpp"

#include <initializer_list>

namespace jage::hub {

Trouble trouble_of(std::string_view s) noexcept {
    const auto holds = [s](std::initializer_list<std::string_view> words) {
        for (const std::string_view w : words)
            if (s.find(w) != std::string_view::npos) return true;
        return false;
    };
    // the more exact sentence first: a certificate and an index share the words of a package's signature
    if (holds({"answers with a certificate that does not verify", "its certificate did not verify"})) return Trouble::OtherServer;
    if (holds({"no platform TLS", "has no TLS for an https download", "cannot open https addresses"})) return Trouble::NoSecureLine;
    if (holds({"an older index is refused"}) || (holds({"JAGE Hub listing of feed"}) && holds({" expired "}))) return Trouble::OldList;
    const bool unsigned_text = holds({"does not verify", "verifies with no key", "carries no signature"});
    if (unsigned_text && holds({"/v1/index", "/v1/hub", "listing", "list of versions at "})) return Trouble::BadList;
    if (unsigned_text || holds({"with another size or SHA-256 than its index names", "does not match its signed manifest"})) return Trouble::BadPackage;
    if (holds({" is busy for this account", " is busy (", " answered 5"})) return Trouble::Busy;
    if (holds({"was cut;", "stalled: no byte", "stays for the next call"})) return Trouble::Cut;
    if (holds({"does not answer", "sent nothing for", "cannot connect to", "no valid answer from"})) return Trouble::NoAnswer;
    if (holds({" has no /v1/index", " for /v1/index", "/v1/index is no ", " has no list of versions", " is no list of versions", " for the file engines.json"})) return Trouble::NoList;
    if (holds({" has no /v1/packages/", " for /v1/packages/", " has no file ", " for the file ", "names no place for the file "})) return Trouble::NoFile;
    if (holds({" to the disk", "cannot write "})) return Trouble::Disk;
    return Trouble::None;
}

std::string plain_words(Trouble trouble, std::string_view server) {
    const std::string who(server);
    switch (trouble) {
        case Trouble::NoAnswer: return who + " does not answer. Check your network connection, then try again.";
        case Trouble::Cut: return "The connection broke off. What has arrived stays on your disk: Go on downloads the rest.";
        case Trouble::OldList: return who + " sent an older list of versions than this computer has read before, so JAGE Hub does not use it. Try again in an hour, or install from a file.";
        case Trouble::BadList: return who + " sent a list of versions with a wrong signature, so JAGE Hub does not use it. Try again in an hour, or install from a file.";
        case Trouble::BadPackage: return "The file that arrived is not the one that was signed, so JAGE Hub installed nothing. Try again, or install from a file.";
        case Trouble::OtherServer: return "Another computer answered in place of the download server, so JAGE Hub downloaded nothing. A guest network can do that: try again in another network.";
        case Trouble::Busy: return who + " is busy. Try again in a minute.";
        case Trouble::NoList: return who + " has no list of versions at the moment. Try again in an hour, or install from a file.";
        case Trouble::NoFile: return who + " does not have this version at the moment. Try again in an hour, or install from a file.";
        case Trouble::NoSecureLine: return "This JAGE Hub cannot download over a secure connection on this system. Download the engine with your browser, then install from that file.";
        case Trouble::Disk: return "JAGE Hub could not write the engine to your disk. Make room on it, then try again.";
        case Trouble::None: break;
    }
    return {};
}

std::string plain_words_of_file(Trouble trouble) {
    if (trouble == Trouble::BadPackage || trouble == Trouble::BadList) return "This file is not signed for JAGE or was changed, so JAGE Hub installed nothing. Choose another file.";
    if (trouble == Trouble::Disk) return plain_words(trouble, {});
    return {};
}

}  // namespace jage::hub
