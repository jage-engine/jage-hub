#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine_client.hpp"
#include "new_project.hpp"
#include "platforms.hpp"
#include "projects.hpp"

namespace jage::hub {

// What the New project page shows: the engines that speak the contract, the chosen one's gallery and the live check.
struct NewProjectView {
    std::uint64_t generation = 0;  // an answer of an older read or of another engine is dropped
    bool dirty = false, reading = false, rebuild = false, read_done = false;
    // every installed engine with its handshake, each read on a thread of its own so an engine that does not answer delays no other
    struct Known {
        InstalledEngineRef engine;
        std::shared_ptr<EngineClient> client;
        bool done = false;
    };
    std::vector<Known> known;
    bool gallery_started = false;
    std::vector<InstalledEngineRef> offered;  // the engines the choice offers: those with the contract
    std::vector<std::string> left_out;        // a line for each installed engine the choice does not offer
    std::string engine;                       // the commit whose gallery is shown
    std::string chosen;                       // the commit a person or a request chose; empty: the current engine, else the newest
    std::shared_ptr<EngineClient> client;     // the chosen engine's, with its handshake
    std::string folder;                       // the chosen engine's folder, where its pictures lie
    std::string gate;                         // why the chosen engine shows no gallery, empty when it does
    std::vector<TemplateCard> templates;
    std::size_t templates_more = 0;           // the templates of the answer past the page's bound
    std::vector<ModuleRow> modules;           // the chosen engine's modules, for what a template needs
    bool modules_read = false;
    std::string selected;                     // the template id chosen
    std::string name, location;
    std::string target_location, location_refusal;  // the location resolved to a full path, or why it is not one
    std::string line;
    bool line_error = false;
    std::string incomplete_folder;  // a Create that ended without its answer: the folder "Show" opens
    // the live check: `jage new --check` of the engine, at most one in flight, 300 ms after the last change
    struct Asked {
        std::string engine, template_id, name, folder;
        bool operator==(const Asked&) const = default;
    };
    Asked answered;                // what the shown answer is of
    NewCheck answer;
    bool has_answer = false;
    std::string check_error;       // the check gave no answer: the engine's or the limit's sentence
    bool checking = false, check_due = false, checking_shown = false;
    std::int64_t changed_ns = 0, check_started_ns = 0;
    std::uint64_t checks_started = 0;
    // Create: `jage new` as a write, never ended in the middle, then the editor
    bool writing = false;
    std::string write_title;
    std::int64_t started_at_ms = -1;  // the click of the last Create, the editor's --started-at
    // Cancel of the page and the quit end every read of the page: the gallery and the check
    std::shared_ptr<std::atomic<bool>> read_stop = std::make_shared<std::atomic<bool>>(false);
    // pictures load on a fixed number of threads, one picture each, the rest waits in turn
    struct PictureLoad {
        std::string source, file;
        std::uint32_t width = 0, height = 0;
    };
    std::vector<PictureLoad> picture_queue;
    std::size_t pictures_loading = 0;
    std::vector<std::string> pictures_asked;    // the picture sources a load was started for
    std::vector<std::string> pictures_failed;   // the files that did not decode: their cards show "No picture"
    std::vector<std::string> picture_refusals;  // the sentences already logged, once each
    float picture_scale = 0;                    // the window's scale the pictures were asked at
};

}  // namespace jage::hub
