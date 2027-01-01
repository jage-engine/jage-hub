#pragma once
#include <cstdint>
#include <string_view>

#include "engines.hpp"
#include "jage/core/progress.hpp"

namespace jage::hub {

// Each step of the home tier as one progress record.
class Records final : public StepSink {
public:
    explicit Records(core::Progress& p) : p_(p) {}
    bool step(std::string_view step, std::uint64_t done, std::uint64_t total) override { return p_.step(step, done, total); }
private:
    core::Progress& p_;
};

}  // namespace jage::hub
