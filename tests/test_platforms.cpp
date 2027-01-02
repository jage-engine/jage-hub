// hub.platforms: what the Platforms page reads of an engine's module, doctor and device answers, and the licence acceptance.
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "platforms.hpp"
#include "standin.hpp"
#include "jage/core/json.hpp"
#include "jage/core/sha256.hpp"
#include "jage/test/test.hpp"

namespace h = jage::hub;
namespace j = jage::core::json;

namespace {

j::Value parsed(std::string_view text) {
    j::Value v;
    j::ParseError error;
    if (!j::parse(text, v, error)) std::printf("    %s\n", error.message.c_str());
    return v;
}

const char* kModules = R"({"tool_home": "/h/tools", "modules": [
  {"platform": "android", "runtime_state": "missing", "state": "missing", "source": "module", "bytes": 0, "parts": [
    {"id": "tool", "title": "Fixture tool", "version": "1.0", "installed_version": "", "state": "missing", "bytes": 0, "folder": "/h/tools/fx/tool/1.0", "licence": "fixture-licence"}],
   "findings": [{"id": "platform.android.tools", "severity": "error", "summary": "parts missing", "detail": "", "fix": "jage engine module install android", "runnable": false}]},
  {"platform": "ios", "runtime_state": "missing", "state": "ready", "source": "environment", "bytes": 0, "parts": [], "findings": []}]})";

const char* kRuntimes = R"({"engine": "0.1.0-dev", "platforms": [
  {"platform": "android", "display_name": "Android", "state": "available", "class": "public", "feed": "f", "file": "a.jageexport", "detail": ""},
  {"platform": "linux", "display_name": "Linux", "state": "available", "class": "public", "feed": "f", "file": "l.jageexport", "detail": ""}],
  "problems": ["the feed gone is not reachable"]})";

const char* kDoctor = R"({"findings": [
  {"id": "platform.android.tools", "severity": "error", "summary": "parts missing", "detail": "", "fix": "jage engine module install android", "runnable": false},
  {"id": "platform.android.csharp", "severity": "warning", "summary": "C# needs the NDK", "detail": "", "fix": "install the ndk part", "runnable": false},
  {"id": "exports.linux", "severity": "warning", "summary": "not installed", "detail": "", "fix": "jage export install linux", "runnable": true},
  {"id": "platform.androidx.other", "severity": "error", "summary": "another platform's", "detail": "", "fix": "", "runnable": false},
  {"id": "exports.linuxx", "severity": "error", "summary": "another platform's", "detail": "", "fix": "", "runnable": false},
  {"id": "disk.home", "severity": "ok", "summary": "space", "detail": "", "fix": "", "runnable": false}]})";

}  // namespace

JAGE_TEST(platforms, the_rows_join_the_modules_and_runtimes_and_place_doctors_findings_by_their_id) {
    const std::vector<h::ModuleRow> modules = h::read_module_list(parsed(kModules));
    const h::Runtimes runtimes = h::read_runtimes(parsed(kRuntimes));
    const std::vector<h::Finding> doctor = h::read_findings(parsed(kDoctor));
    JAGE_CHECK(modules.size() == 2 && modules[0].parts.size() == 1 && modules[0].parts[0].licence == "fixture-licence" && runtimes.problems.size() == 1);
    const std::vector<h::PlatformRow> rows = h::platform_rows(modules, runtimes, doctor);
    // every module platform in its order, then the runtimes only a feed names, with the feed's display name
    JAGE_CHECK(rows.size() == 3 && rows[0].platform == "android" && rows[1].platform == "ios" && rows[2].platform == "linux");
    JAGE_CHECK(rows[0].name == "Android" && rows[1].name == "iOS" && rows[0].has_module && rows[0].has_runtime && !rows[1].has_runtime && !rows[2].has_module);
    // the module's finding once, doctor's other findings of the platform after it; a prefix of another platform is not this one's
    JAGE_CHECK(rows[0].findings.size() == 2 && rows[0].findings[0].id == "platform.android.tools" && rows[0].findings[1].id == "platform.android.csharp");
    JAGE_CHECK(rows[2].findings.size() == 1 && rows[2].findings[0].id == "exports.linux" && rows[1].findings.empty());
    JAGE_CHECK(h::doctor_platforms(modules, runtimes) == std::vector<std::string>({"android", "ios", "linux"}));
    // what is no platform's and not ok stands in the machine section: here the findings of platforms no row shows
    const std::vector<h::Finding> machine = h::machine_findings(doctor, rows);
    JAGE_CHECK(machine.size() == 2 && machine[0].id == "platform.androidx.other" && machine[1].id == "exports.linuxx");
}

JAGE_TEST(platforms, a_rows_button_follows_the_runtime_and_the_tools_and_a_closed_gate_offers_none) {
    const std::vector<h::ModuleRow> modules = h::read_module_list(parsed(kModules));
    h::Runtimes runtimes = h::read_runtimes(parsed(kRuntimes));
    std::vector<h::PlatformRow> rows = h::platform_rows(modules, runtimes, {});
    // the runtime offered and the tools missing: one button installs both
    h::RowState s = h::row_state(rows[0], true, {});
    JAGE_CHECK(s.action == h::RowAction::Install && s.button == "Install Android" && !s.verify_remove);
    JAGE_CHECK(s.text == "runtime available; tools missing");
    // the tools' download from the module's plan, in the unit of its size
    std::vector<std::pair<std::string, h::Answer>> plans(1);
    plans[0].first = "android";
    plans[0].second.value = parsed(R"({"parts": [{"id": "tool", "file": "t.zip", "size": 1073741824}, {"id": "kit", "file": "k.tar.gz", "size": 2147483648}], "licences": []})");
    h::place_downloads(rows, plans);
    JAGE_CHECK(h::row_state(rows[0], true, {}).text == "runtime available; tools missing, 3.0 GiB to download" && rows[1].download == -1);
    // the feed does not offer the runtime: the tools alone
    runtimes.platforms[0].state = "needs-licence";
    runtimes.platforms[0].detail = "the class nda needs its key";
    rows = h::platform_rows(modules, runtimes, {});
    s = h::row_state(rows[0], true, {});
    JAGE_CHECK(s.action == h::RowAction::InstallTools && s.button == "Install Android tools" && s.text == "runtime needs-licence: the class nda needs its key; tools missing");
    // a part of another version: Update
    std::vector<h::ModuleRow> update = modules;
    update[0].state = "update";
    update[0].bytes = 1048576;
    rows = h::platform_rows(update, runtimes, {});
    s = h::row_state(rows[0], true, {});
    JAGE_CHECK(s.action == h::RowAction::Update && s.verify_remove);
    // all in place: Verify and Remove, no install
    std::vector<h::ModuleRow> ready = modules;
    ready[0].state = "ready";
    ready[0].runtime_state = "installed";
    ready[0].bytes = 3 * 1048576;
    rows = h::platform_rows(ready, runtimes, {});
    s = h::row_state(rows[0], true, {});
    JAGE_CHECK(s.action == h::RowAction::None && s.verify_remove && s.text == "runtime installed; tools ready (3.0 MiB in the tool home)");
    // tools from the environment are not the module's to remove
    JAGE_CHECK(!h::row_state(rows[1], true, {}).verify_remove && h::row_state(rows[1], true, {}).text == "no feed offers its runtime; tools from the environment: ready");
    // a desktop runtime the feed offers, and no feed at all
    JAGE_CHECK(h::row_state(rows[2], true, {}).action == h::RowAction::InstallRuntime);
    const std::vector<h::PlatformRow> bare = h::platform_rows(modules, h::Runtimes{}, {});
    JAGE_CHECK(h::row_state(bare[1], false, {}).action == h::RowAction::AddFeed && h::row_state(bare[1], false, {}).text.starts_with("no runtime: add a source on the Engines page"));
    // an engine without module.list: the gate's sentence and no tools button; its runtime still installs
    rows = h::platform_rows(modules, h::read_runtimes(parsed(kRuntimes)), {});
    s = h::row_state(rows[0], true, "needs engine 0.1.0-dev or newer (contract 1.11)");
    JAGE_CHECK(s.action == h::RowAction::InstallRuntime && !s.verify_remove && s.text == "runtime available; tools: needs engine 0.1.0-dev or newer (contract 1.11)");
}

JAGE_TEST(platforms, a_fix_runs_only_for_a_runnable_finding_of_its_own_row) {
    const std::vector<h::ModuleRow> modules = h::read_module_list(parsed(kModules));
    const std::vector<h::PlatformRow> rows = h::platform_rows(modules, h::read_runtimes(parsed(kRuntimes)), h::read_findings(parsed(kDoctor)));
    h::Finding f = rows[0].findings[0];
    JAGE_CHECK(h::fix_route(rows[0], f) == h::FixRoute::None);
    f.runnable = true;
    JAGE_CHECK(h::fix_route(rows[0], f) == h::FixRoute::Module && h::fix_route(rows[2], f) == h::FixRoute::None);
    // the runtime's finding is the runtime install, and only while a feed offers it
    JAGE_CHECK(h::fix_route(rows[2], rows[2].findings[0]) == h::FixRoute::Runtime);
    h::PlatformRow installed = rows[2];
    installed.runtime.state = "installed";
    JAGE_CHECK(h::fix_route(installed, rows[2].findings[0]) == h::FixRoute::None);
}

JAGE_TEST(platforms, an_acceptance_names_the_hash_of_the_text_shown_and_a_text_not_shown_as_written_is_never_accepted) {
    const std::string text = "Terms \xc2\xa9 2026 & conditions.\r\nAccept them\tfor yourself.\n\nLast line.\n";
    h::LicenceText l{"fixture-licence", jage::core::sha256(text).hex(), text, "http://127.0.0.1:1/repository.xml", "https://example.invalid/terms", false};
    std::string refusal;
    JAGE_CHECK(h::acceptance(l, refusal) == "fixture-licence=" + jage::core::sha256(text).hex().substr(0, 12) && refusal.empty());
    JAGE_CHECK(h::licence_shown(text) == "Terms \xc2\xa9 2026 & conditions.\nAccept them for yourself.\n\nLast line.\n");
    // the engine named another hash: the text is not the one it read
    h::LicenceText other = l;
    other.sha256 = jage::core::sha256(std::string("another text")).hex();
    JAGE_CHECK(h::acceptance(other, refusal).empty() && refusal.find("does not hash") != std::string::npos);
    // a mark that draws nothing or turns other words around: C0, C1, bidi controls and isolates, Cf, line separators, a soft hyphen,
    // tag characters, variation selectors of both blocks, the combining grapheme joiner, Hangul and Mongolian fillers
    const std::vector<std::string> marks = {"\xe2\x80\xae", "\x1b[2J", "\xe2\x80\x8b", "\r", "\xc2\x85", "\xe2\x81\xa6", "\xd8\x80", "\xef\xbf\xb9", "\xf0\x9d\x85\xb3",
                                            "\xe2\x80\xa8", "\xc2\xad", "\xf3\xa0\x81\x81", "\xf3\xa0\x80\x81", "\xef\xb8\x8f", "\xf3\xa0\x84\x80", "\xcd\x8f", "\xe3\x85\xa4",
                                            "\xe1\xa0\x8e"};
    for (const std::string& mark : marks) {
        const std::string bad = "Terms " + mark + "apply\n";
        h::LicenceText b{"fixture-licence", jage::core::sha256(bad).hex(), bad, "", "", false};
        JAGE_CHECK(!h::shown_as_written(bad) && h::acceptance(b, refusal).empty() && refusal.find("cannot show as written") != std::string::npos);
        if (mark != "\r" && mark != "\x1b[2J") JAGE_CHECK(h::licence_shown(bad) == "Terms \xef\xbf\xbd" "apply\n");
    }
    JAGE_CHECK(h::invisible_mark(0xE007F) && h::invisible_mark(0xFEFF) && !h::invisible_mark(U'a') && !h::invisible_mark(0x00A9) && !h::invisible_mark(0x65E5));
    JAGE_CHECK(h::shown_as_written(text));
    // the publisher's text has these classes: ASCII with quotes, parentheses and long lines, blank lines; letters outside ASCII show as written too
    std::string publisher = "Terms and Conditions\n\nThis is the Android Software Development Kit License Agreement\n\n1. Introduction\n\n1.1 The Android \"SDK\" (referred to as the "
                            "\"License Agreement\") is licensed to you subject to the terms of the License Agreement.\n";
    publisher += std::string(831, 'x') + "\n\nJanuary 16, 2019\n";
    JAGE_CHECK(h::shown_as_written(publisher) && h::shown_as_written("Conditions g\xc3\xa9n\xc3\xa9rales \xc3\xbc \xe6\x97\xa5\xe6\x9c\xac\n"));
    // an id the option cannot carry
    h::LicenceText odd = l;
    odd.id = "a=b";
    JAGE_CHECK(h::acceptance(odd, refusal).empty());
}

JAGE_TEST(platforms, sizes_read_in_their_unit_and_a_download_in_the_unit_of_its_total) {
    JAGE_CHECK(h::size_text(265) == "265 bytes" && h::size_text(1536) == "1.5 KiB" && h::size_text(3 * 1048576) == "3.0 MiB");
    JAGE_CHECK(h::size_text(3500000000) == "3.3 GiB" && h::size_text(1073741823) == "1024.0 MiB");
    JAGE_CHECK(h::progress_text(0, 265) == "0 of 265 bytes" && h::progress_text(1048576, 4 * 1048576) == "1.0 of 4.0 MiB" && h::progress_text(512, 2048) == "0.5 of 2.0 KiB");
    JAGE_CHECK(h::progress_text(1073741824, 1395864371) == "1.0 of 1.3 GiB");
}

// Contract 1.19 has no member asked and its engine asked every device; 1.20 lists without speaking to one.
JAGE_TEST(platforms, a_device_that_was_not_asked_reads_connected_and_an_engine_that_asks_every_device_lists_none) {
    const h::DeviceList before = h::read_devices(parsed(hubtest::run_stdout(hubtest::recorded("1.17"), "devices", 0)));
    JAGE_CHECK(before.devices.size() == 7 && before.devices[0].asked && !h::device_waits(before.devices[0]));
    JAGE_CHECK(h::device_line(before.devices[0]) == "Pixel 8a (Pixel_8a), Android API 35: usable");
    const h::DeviceList listed = h::read_devices(parsed(hubtest::run_stdout(hubtest::recorded("1.20"), "devices", 0)));
    const h::DeviceList named = h::read_devices(parsed(hubtest::run_stdout(hubtest::recorded("1.20"), "devices", 2)));
    JAGE_CHECK(listed.devices.size() == 7 && named.devices.size() == 7);
    JAGE_CHECK(!listed.devices[0].asked && !listed.devices[0].usable && h::device_waits(listed.devices[0]) && h::device_line(listed.devices[0]) == "Pixel 8a (Pixel_8a): connected");
    JAGE_CHECK(!listed.devices[3].asked && !h::device_waits(listed.devices[3]) &&
               h::device_line(listed.devices[3]) == "LOCKED: unlock the device and allow USB debugging for this computer");
    JAGE_CHECK(named.devices[0].asked && h::device_line(named.devices[0]) == "Pixel 8a (Pixel_8a), Android API 35: usable" && h::device_waits(named.devices[1]));
    // only an engine that lists without speaking to a device is asked for a list
    for (const std::int64_t minor : {std::int64_t{19}, std::int64_t{20}}) {
        h::PlatformsRead read;
        read.client = std::make_shared<h::EngineClient>("/engine/bin/jage", h::Limits{}, std::string());
        h::Handshake hs;
        hs.reading = h::Reading::Contract;
        hs.version = "0.1.0";
        hs.major = 1;
        hs.minor = minor;
        read.client->use_handshake(hs);
        JAGE_CHECK(h::device_list_gate(read).empty() == (minor == 20));
        read.devices_gate = "needs engine 0.1.0";
        JAGE_CHECK(h::device_list_gate(read) == read.devices_gate);
    }
}

JAGE_TEST(platforms, devices_read_cleaned_with_why_one_is_not_usable_and_the_steps_when_none_is_connected) {
    const h::DeviceList list = h::read_devices(parsed(R"({"platform": "android", "tool": "/sdk/platform-tools/adb", "devices": [
      {"id": "R5CX", "name": "Pixel 8a", "model": "Pixel_8a", "state": "device", "os": "Android API 35", "detail": "", "usable": true, "why": ""},
      {"id": "OLD24", "name": "Old \u202eenohP", "model": "Old_Phone", "state": "device", "os": "Android API 24", "detail": "", "usable": false, "why": "API 24 is below 25"}]})"));
    JAGE_CHECK(list.platform == "android" && list.tool == "/sdk/platform-tools/adb" && list.devices.size() == 2);
    JAGE_CHECK(h::device_line(list.devices[0]) == "Pixel 8a (Pixel_8a), Android API 35: usable");
    JAGE_CHECK(h::device_line(list.devices[1]) == "Old \xef\xbf\xbd" "enohP (Old_Phone), Android API 24: API 24 is below 25");
    JAGE_CHECK(h::lists_devices("android") && h::lists_devices("ios") && !h::lists_devices("macos"));
    JAGE_CHECK(h::no_device_line(h::DeviceList{}, "android").find("USB debugging") != std::string::npos && h::no_device_line(h::DeviceList{}, "ios") == "No device is connected.");
    h::DeviceList none;
    none.connect = "connect it with a cable";
    JAGE_CHECK(h::no_device_line(none, "ios") == "connect it with a cable");
}
