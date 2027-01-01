#pragma once
#include <cstdint>
#include <string>

namespace jage::hub {

// The card of the first start as it is drawn; a frame draws it again only when one of these changed.
struct StartCard {
    bool on = false, running = false, ready = false, wait = false;
    std::string title, text, trouble, button, step, facts;
    double bar = 0;
    bool operator==(const StartCard&) const = default;
};

// The first start (docs/development.md "The first start"): one button installs the newest engine of the public source, then New project.
struct StartState {
    bool wanted = false;       // Install was pressed before the list of versions was read
    bool ready = false;        // the engine this card installed runs
    std::uint64_t op = 0;      // the running install
    std::string name;          // what it installs: "JAGE 0.4.0" or a file's name
    std::string trouble;       // the last failure in plain words
    std::string note;          // what the person has to know after the Hub's own install
    std::uint64_t have = 0;    // bytes of a stopped download that are here
    StartCard shown;
    std::int64_t drawn_ns = 0;
    bool pending = false;      // the step moved within the throttle
};

}  // namespace jage::hub
