#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "packages.hpp"
#include "jage/platform/operations.hpp"

namespace jage::hub {

// What the Packages page shows: every member is what the engine answered, cleaned, or the page's own state.
struct PackagesView {
    std::uint64_t generation = 0;  // an answer of an older read, project or change is dropped
    bool dirty = false, reading = false, rebuild = false;
    std::vector<std::string> folders;  // the projects the choice offers
    std::string folder;                // the project shown
    PackageEngine engine;
    bool listed = false;
    PackageList list;
    std::string list_error;
    bool stored = false;
    PackageStore store;
    std::string store_error;
    std::string search_text, searched_text;
    bool searching = false, searched = false, search_again = false;
    PackageSearch search;
    std::string search_error;
    std::vector<std::pair<std::string, std::string>> key_files;   // the vendor class and the key file used for it
    std::vector<std::pair<std::string, std::string>> key_drafts;  // the vendor class and the path typed into its field
    std::string selected;                                         // the package whose detail shows
    std::vector<std::pair<std::string, PackageInfo>> info;        // package.info of a name, until the next change or Refresh
    std::string info_loading, info_error;
    std::size_t version_choice = 0;  // into version_choices of the selected package; 0 is its locked version
    std::uint64_t op = 0;            // the running operation of the group package
    bool writing = false;            // a removal from the project or the store runs as a query with the fix limit; it is never ended
    std::string write_title;
    bool sweeping = false;           // Remove unused asks every listed project's engine
    bool outdated_reading = false;
    std::shared_ptr<std::atomic<bool>> feed_stop = std::make_shared<std::atomic<bool>>(false);  // Cancel and the quit end every feed read
    std::vector<std::string> result_notes;  // the notes of the last change's result
    std::string line;
    bool line_error = false;
};

// The status bar's text of an operation: its title, step and MiB; a package step counts feeds or packages and names a git source by its host.
[[nodiscard]] std::string operation_text(const platform::OperationState& s);

}  // namespace jage::hub
