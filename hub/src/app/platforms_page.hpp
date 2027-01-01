#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "platforms.hpp"
#include "projects.hpp"

namespace jage::hub {

// What the Platforms page shows: every member is what the chosen engine answered, cleaned, or the page's own state.
struct PlatformsView {
    std::uint64_t generation = 0;  // an answer of an older read or of another engine is dropped
    bool dirty = false, reading = false, rebuild = false;
    std::vector<InstalledEngineRef> engines;  // the engines the choice offers
    std::string engine;                       // the commit chosen; empty: the current engine
    bool read_done = false;
    PlatformsRead read;
    bool feeds = false;  // a feed is configured in the home
    std::vector<ModuleRow> modules;
    Runtimes runtimes;
    bool doctor_reading = false;  // doctor runs after the rows are shown, with the feeds read
    std::vector<PlatformRow> rows;
    std::vector<Finding> machine;  // doctor's findings that are no platform's
    std::vector<std::string> problems;
    std::string line;
    bool line_error = false;
    struct Devices {
        std::string platform;
        bool listed = false, reading = false;
        DeviceList list;
        std::string error;
        std::string checking;         // the id of the device a check runs for
        std::string check_id, check_error;  // the device whose last check failed, and why
    };
    std::vector<Devices> devices;
    std::uint64_t devices_generation = 0;
    // an install: the plan and the licence texts read first, then the licence dialog when a text asks a person's acceptance
    bool asking = false;
    std::string asking_text;          // the read a person waits for, beside its Cancel
    std::uint64_t asking_generation = 0;  // a read for an engine no longer chosen is dropped
    bool licence_open = false;
    std::shared_ptr<EngineClient> install_client;  // the engine an install was asked of: every step of it runs there
    std::string install_platform;
    bool install_runtime = false;  // the runtime is installed first, then the tools
    ModulePlan plan;
    std::vector<LicenceText> licences;  // the texts that ask for acceptance now
    std::vector<std::string> licence_refusals;
    std::string opened_terms;         // the terms page the dialog asked the system to open
    std::uint64_t op = 0;     // the page's running operation: a runtime or a module install, or a module's fix
    bool writing = false;     // a module's removal: a query with the fix limit, never ended
    std::string write_title;
    // Cancel beside a read and the quit end every read of the page: the rows, doctor, the licence texts, a verify, the devices
    std::shared_ptr<std::atomic<bool>> read_stop = std::make_shared<std::atomic<bool>>(false);
};

}  // namespace jage::hub
