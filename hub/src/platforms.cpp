#include "platforms.hpp"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>

#include "jage/build/feed.hpp"
#include "jage/core/sha256.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::size_t kLine = 2000;

std::string text_of(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

std::string line_of(const j::Value& v, std::string_view key) { return clean_line(text_of(v, key), kLine); }

std::int64_t int_of(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Int ? m->as_int() : 0;
}

bool bool_of(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Bool && m->as_bool();
}

const j::Array* array_of(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::Array ? &m->as_array() : nullptr;
}

std::vector<Finding> findings_of(const j::Array* list) {
    std::vector<Finding> out;
    if (list == nullptr) return out;
    for (const j::Value& f : *list) {
        if (f.type() != j::Type::Object) continue;
        out.push_back(Finding{clean_line(text_of(f, "id"), 200), clean_word(text_of(f, "severity")), line_of(f, "summary"), line_of(f, "detail"), line_of(f, "fix"),
                              bool_of(f, "runnable")});
    }
    return out;
}

bool known_id(const std::vector<Finding>& list, std::string_view id) {
    return std::any_of(list.begin(), list.end(), [&](const Finding& f) { return f.id == id; });
}

// The code point at `at` and its length in bytes; 0 bytes for invalid UTF-8.
std::size_t decode(std::string_view s, std::size_t at, char32_t& c) noexcept {
    const auto b = static_cast<unsigned char>(s[at]);
    std::size_t n = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 0;
    if (n == 0 || at + n > s.size()) return 0;
    c = n == 1 ? b : n == 2 ? (b & 0x1Fu) : n == 3 ? (b & 0x0Fu) : (b & 0x07u);
    for (std::size_t i = 1; i < n; ++i) {
        const auto x = static_cast<unsigned char>(s[at + i]);
        if ((x & 0xC0) != 0x80) return 0;
        c = (c << 6) | (x & 0x3Fu);
    }
    constexpr char32_t kLeast[] = {0, 0, 0x80, 0x800, 0x10000};
    if (c < kLeast[n] || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0;
    return n;
}

}  // namespace

std::string display_of(std::string_view platform) {
    if (platform == "ios") return "iOS";
    if (platform == "macos") return "macOS";
    std::string s(platform);
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
    return s;
}

namespace {

struct Unit {
    std::int64_t bytes;
    const char* name;
};
Unit unit_of(std::int64_t bytes) noexcept {
    if (bytes < 1024) return {1, "bytes"};
    if (bytes < 1048576) return {1024, "KiB"};
    if (bytes < 1073741824) return {1048576, "MiB"};
    return {1073741824, "GiB"};
}
std::string in_unit(std::int64_t bytes, Unit u) {
    if (u.bytes == 1) return std::to_string(bytes);
    const std::int64_t tenths = (bytes / u.bytes) * 10 + ((bytes % u.bytes) * 10 + u.bytes / 2) / u.bytes;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

}  // namespace

std::string size_text(std::int64_t bytes) {
    const Unit u = unit_of(bytes);
    return in_unit(bytes, u) + " " + u.name;
}

std::string progress_text(std::int64_t done, std::int64_t total) {
    const Unit u = unit_of(total);
    return in_unit(done, u) + " of " + in_unit(total, u) + " " + u.name;
}

std::int64_t plan_bytes(const ModulePlan& plan) noexcept {
    std::int64_t total = 0;
    for (const PlanPart& p : plan.parts) total += p.size > 0 ? p.size : 0;
    return total;
}

std::vector<Finding> read_findings(const j::Value& v) { return findings_of(array_of(v, "findings")); }

std::vector<ModuleRow> read_module_list(const j::Value& v) {
    std::vector<ModuleRow> out;
    const j::Array* list = array_of(v, "modules");
    if (list == nullptr) return out;
    for (const j::Value& m : *list) {
        if (m.type() != j::Type::Object) continue;
        ModuleRow r{clean_word(text_of(m, "platform")), clean_word(text_of(m, "runtime_state")), clean_word(text_of(m, "state")), clean_word(text_of(m, "source")),
                    int_of(m, "bytes"), {}, findings_of(array_of(m, "findings"))};
        if (const j::Array* parts = array_of(m, "parts"))
            for (const j::Value& p : *parts)
                if (p.type() == j::Type::Object)
                    r.parts.push_back(ModulePart{clean_word(text_of(p, "id")), line_of(p, "title"), clean_word(text_of(p, "version")), clean_word(text_of(p, "installed_version")),
                                                 clean_word(text_of(p, "state")), line_of(p, "folder"), clean_word(text_of(p, "licence")), int_of(p, "bytes")});
        out.push_back(std::move(r));
    }
    return out;
}

Runtimes read_runtimes(const j::Value& v) {
    Runtimes out;
    if (const j::Array* list = array_of(v, "platforms"))
        for (const j::Value& p : *list)
            if (p.type() == j::Type::Object)
                out.platforms.push_back(RuntimeRow{clean_word(text_of(p, "platform")), line_of(p, "display_name"), clean_word(text_of(p, "state")), clean_word(text_of(p, "class")),
                                                   line_of(p, "feed"), line_of(p, "file"), line_of(p, "detail")});
    if (const j::Array* list = array_of(v, "problems"))
        for (const j::Value& p : *list)
            if (p.type() == j::Type::String) out.problems.push_back(clean_line(p.as_string(), kLine));
    return out;
}

DeviceList read_devices(const j::Value& v) {
    DeviceList out{clean_word(text_of(v, "platform")), line_of(v, "tool"), {}, line_of(v, "connect")};
    if (const j::Array* list = array_of(v, "devices"))
        for (const j::Value& d : *list)
            if (d.type() == j::Type::Object)
                out.devices.push_back(Device{line_of(d, "id"), line_of(d, "name"), line_of(d, "model"), clean_word(text_of(d, "state")), line_of(d, "os"), line_of(d, "detail"),
                                             line_of(d, "why"), bool_of(d, "usable"), d.find("asked") == nullptr || bool_of(d, "asked")});
    return out;
}

bool device_waits(const Device& d) noexcept { return !d.asked && d.state == "device" && !d.id.empty(); }

std::string device_line(const Device& d) {
    std::string text = d.name.empty() ? d.id : d.name;
    if (!d.model.empty() && d.model != d.name) text += " (" + d.model + ")";
    if (!d.os.empty()) text += ", " + d.os;
    if (d.usable) return text + ": usable";
    if (device_waits(d)) return text + ": connected";
    return text + ": " + (d.why.empty() ? d.state : d.why);
}

bool lists_devices(std::string_view platform) noexcept { return platform == "android" || platform == "ios"; }

std::string no_device_line(const DeviceList& list, std::string_view platform) {
    if (!list.connect.empty()) return list.connect;
    if (platform == "android")
        return "No device is connected. On the device: Settings, About phone, tap Build number seven times; then Developer options, USB debugging on; "
               "connect the cable and allow USB debugging for this computer.";
    return "No device is connected.";
}

ModulePlan read_module_plan(const j::Value& v) {
    ModulePlan out;
    out.licence_source = line_of(v, "licence_source");
    if (const j::Array* parts = array_of(v, "parts"))
        for (const j::Value& p : *parts)
            if (p.type() == j::Type::Object) out.parts.push_back(PlanPart{clean_word(text_of(p, "id")), line_of(p, "file"), int_of(p, "size")});
    if (const j::Array* list = array_of(v, "licences"))
        for (const j::Value& l : *list)
            if (l.type() == j::Type::Object)
                out.licences.push_back(PlanLicence{clean_word(text_of(l, "id")), line_of(l, "title"), line_of(l, "terms_url"), bool_of(l, "accept")});
    return out;
}

std::vector<LicenceText> read_licences(const j::Value& v) {
    std::vector<LicenceText> out;
    if (const j::Array* list = array_of(v, "licences"))
        for (const j::Value& l : *list)
            if (l.type() == j::Type::Object)
                out.push_back(LicenceText{clean_word(text_of(l, "id")), text_of(l, "sha256"), text_of(l, "text"), line_of(l, "source"), line_of(l, "terms_url"), bool_of(l, "accepted")});
    return out;
}

bool invisible_mark(char32_t c) noexcept {
    struct Range {
        char32_t from, to;
    };
    static constexpr Range kMarks[] = {
        {0x0000, 0x001F}, {0x007F, 0x009F}, {0x00AD, 0x00AD}, {0x034F, 0x034F}, {0x0600, 0x0605}, {0x061C, 0x061C}, {0x06DD, 0x06DD}, {0x070F, 0x070F},
        {0x0890, 0x0891}, {0x08E2, 0x08E2}, {0x115F, 0x1160}, {0x17B4, 0x17B5}, {0x180B, 0x180F}, {0x200B, 0x200F}, {0x2028, 0x202E}, {0x2060, 0x206F},
        {0x3164, 0x3164}, {0xFE00, 0xFE0F}, {0xFEFF, 0xFEFF}, {0xFFA0, 0xFFA0}, {0xFFF0, 0xFFFB}, {0x110BD, 0x110BD}, {0x110CD, 0x110CD},
        {0x13430, 0x1343F}, {0x1BCA0, 0x1BCA3}, {0x1D173, 0x1D17A}, {0xE0000, 0xE0FFF}};
    return std::any_of(std::begin(kMarks), std::end(kMarks), [c](const Range& r) { return c >= r.from && c <= r.to; });
}

namespace {

// One line of a licence with every invisible mark but a tab as U+FFFD; invalid UTF-8 is left to clean_line.
std::string marks_replaced(std::string_view line, bool& marked) {
    std::string out;
    for (std::size_t at = 0; at < line.size();) {
        char32_t c = 0;
        const std::size_t n = decode(line, at, c);
        if (n == 0) {
            out += line[at++];
            continue;
        }
        if (c != U'\t' && invisible_mark(c)) {
            out += "\xef\xbf\xbd";
            marked = true;
        } else {
            out.append(line.substr(at, n));
        }
        at += n;
    }
    return out;
}

}  // namespace

bool shown_as_written(std::string_view text) {
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string_view line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        bool marked = false;
        (void)marks_replaced(line, marked);
        if (marked) return false;
        // clean_line shows a tab as a space and replaces invalid UTF-8 and every character the window would not show as written
        std::string plain(line);
        std::replace(plain.begin(), plain.end(), '\t', ' ');
        if (clean_line(line, line.size() + 1) != plain) return false;
        start = end + 1;
    }
    return true;
}

std::string licence_shown(std::string_view text) {
    std::string out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string_view line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        bool marked = false;
        const std::string replaced = marks_replaced(line, marked);
        out += clean_line(replaced, replaced.size() + 1);
        if (end < text.size()) out += '\n';
        start = end + 1;
    }
    return out;
}

std::string acceptance(const LicenceText& l, std::string& refusal) {
    refusal.clear();
    const std::string hash = core::sha256(l.text).hex();
    if (hash != l.sha256) {
        refusal = "the licence " + l.id + " the engine gave does not hash to the SHA-256 it names: nothing is accepted";
        return {};
    }
    if (!shown_as_written(l.text)) {
        refusal = "the licence " + l.id + " holds characters JAGE Hub cannot show as written: read it with jage engine module licence, accept it there";
        return {};
    }
    if (l.id.empty() || l.id.find_first_of("= ") != std::string::npos) {
        refusal = "the licence id " + l.id + " is no word --accept-licence takes";
        return {};
    }
    return l.id + "=" + hash.substr(0, 12);
}

std::vector<PlatformRow> platform_rows(const std::vector<ModuleRow>& modules, const Runtimes& runtimes, const std::vector<Finding>& doctor) {
    std::vector<PlatformRow> rows;
    const auto row_for = [&](const std::string& platform) -> PlatformRow& {
        for (PlatformRow& r : rows)
            if (r.platform == platform) return r;
        rows.push_back(PlatformRow{platform, display_of(platform), false, {}, false, {}, {}});
        return rows.back();
    };
    for (const ModuleRow& m : modules) {
        if (m.platform.empty()) continue;
        PlatformRow& r = row_for(m.platform);
        r.has_module = true;
        r.module = m;
        r.findings = m.findings;
    }
    for (const RuntimeRow& rt : runtimes.platforms) {
        if (rt.platform.empty()) continue;
        PlatformRow& r = row_for(rt.platform);
        r.has_runtime = true;
        r.runtime = rt;
        if (!rt.display_name.empty()) r.name = rt.display_name;
    }
    for (PlatformRow& r : rows)
        for (const Finding& f : doctor)
            if ((f.id.starts_with("platform." + r.platform + ".") || f.id == "exports." + r.platform) && !known_id(r.findings, f.id)) r.findings.push_back(f);
    return rows;
}

std::vector<Finding> machine_findings(const std::vector<Finding>& doctor, const std::vector<PlatformRow>& rows) {
    std::vector<Finding> out;
    for (const Finding& f : doctor)
        if (f.severity != "ok" && std::none_of(rows.begin(), rows.end(), [&](const PlatformRow& r) { return known_id(r.findings, f.id); })) out.push_back(f);
    return out;
}

std::vector<std::string> doctor_platforms(const std::vector<ModuleRow>& modules, const Runtimes& runtimes) {
    std::vector<std::string> out;
    for (const ModuleRow& m : modules)
        if (!m.platform.empty()) out.push_back(m.platform);
    for (const RuntimeRow& r : runtimes.platforms)
        if (!r.platform.empty()) out.push_back(r.platform);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

bool runtime_installed(const PlatformRow& row) noexcept {
    return (row.has_runtime && row.runtime.state == "installed") || (row.has_module && row.module.runtime_state == "installed");
}

bool runtime_offered(const PlatformRow& row) noexcept { return row.has_runtime && row.runtime.state == "available"; }

bool tools_missing(const PlatformRow& row) noexcept { return row.has_module && !row.module.parts.empty() && row.module.state == "missing"; }

RowState row_state(const PlatformRow& row, bool feeds, std::string_view module_gate) {
    RowState s;
    const bool installed = runtime_installed(row);
    std::string runtime;
    if (installed) runtime = "runtime installed";
    else if (row.has_runtime && !row.runtime.state.empty()) runtime = "runtime " + row.runtime.state + (row.runtime.detail.empty() ? std::string() : ": " + row.runtime.detail);
    else if (!feeds) runtime = "no runtime: add a source on the Engines page";
    else runtime = "no feed offers its runtime";
    std::string tools;
    if (!module_gate.empty()) tools = "tools: " + std::string(module_gate);
    else if (!row.has_module || row.module.parts.empty()) tools = row.has_module ? "tools from the " + (row.module.source.empty() ? std::string("system") : row.module.source) + ": " + row.module.state : std::string();
    else if (row.module.state == "ready") tools = "tools ready (" + (row.module.source == "environment" ? std::string("from the environment") : size_text(row.module.bytes) + " in the tool home") + ")";
    else tools = "tools " + row.module.state + (row.download >= 0 ? ", " + size_text(row.download) + " to download" : std::string());
    s.text = tools.empty() ? runtime : runtime + "; " + tools;
    const bool tools_needed = module_gate.empty() && tools_missing(row);
    if (tools_needed && runtime_offered(row)) {
        s.action = RowAction::Install;
        s.button = "Install " + row.name;
    } else if (tools_needed) {
        s.action = RowAction::InstallTools;
        s.button = "Install " + row.name + " tools";
    } else if (module_gate.empty() && row.has_module && row.module.state == "update") {
        s.action = RowAction::Update;
        s.button = "Update";
    } else if (!installed && runtime_offered(row)) {
        s.action = RowAction::InstallRuntime;
        s.button = "Install the runtime";
    } else if (!installed && !feeds) {
        s.action = RowAction::AddFeed;
        s.button = "Engines page";
    }
    // Verify and Remove act on the parts this engine put into the tool home
    s.verify_remove = module_gate.empty() && row.has_module && row.module.source == "module" && row.module.bytes > 0;
    return s;
}

FixRoute fix_route(const PlatformRow& row, const Finding& f) noexcept {
    if (!f.runnable) return FixRoute::None;
    if (f.id == "exports." + row.platform) return runtime_offered(row) ? FixRoute::Runtime : FixRoute::None;
    if (f.id.starts_with("platform." + row.platform + ".") && row.has_module) return FixRoute::Module;
    return FixRoute::None;
}

std::string device_list_gate(const Handshake& engine) {
    if (engine.major > 1 || engine.minor >= 20) return {};
    return "needs an engine of contract 1.20 or newer, which lists devices without speaking to them";
}

std::string device_list_gate(const PlatformsRead& read) {
    if (!read.devices_gate.empty() || !read.client) return read.devices_gate;
    return device_list_gate(read.client->known());
}

PlatformsRead read_platforms(std::string_view state, std::string_view home, const InstalledEngineRef& engine, const std::atomic<bool>* stop) {
    PlatformsRead out;
    out.engine = engine;
    out.client = std::make_shared<EngineClient>(engine_client(state, home, engine));
    const EngineClient& c = *out.client;
    out.engine_line = standing_text(c.known());
    const auto gate_of = [&](std::string_view feature) {
        const Gate g = c.gate(feature);
        return g.offered ? std::string() : g.sentence;
    };
    out.module_gate = gate_of("module.list");
    out.runtime_gate = gate_of("export.available");
    out.doctor_gate = gate_of("doctor");
    out.devices_gate = gate_of("devices");
    out.fix_gate = gate_of("module.fix");
    std::vector<ModuleRow> modules;
    if (out.module_gate.empty()) {
        out.modules = c.query("module.list", Params{}, stop);
        if (out.modules.ok()) modules = read_module_list(out.modules.value);
    }
    if (out.runtime_gate.empty() && out.modules.failure != Failure::Cancelled) out.runtimes = c.query("export.available", Params{}, stop);
    if (c.gate("module.plan").offered)
        for (const ModuleRow& m : modules) {
            if (m.parts.empty() || (m.state != "missing" && m.state != "update") || (stop != nullptr && stop->load())) continue;
            Params p;
            p.platform = m.platform;
            out.plans.emplace_back(m.platform, c.query("module.plan", p, stop));
        }
    return out;
}

Answer read_doctor(const EngineClient& client, const std::vector<std::string>& platforms, const std::atomic<bool>* stop) {
    Params p;
    p.platforms = platforms;
    return client.query("doctor", p, stop);
}

void place_downloads(std::vector<PlatformRow>& rows, const std::vector<std::pair<std::string, Answer>>& plans) {
    for (PlatformRow& r : rows)
        for (const auto& [platform, answer] : plans)
            if (platform == r.platform && answer.ok()) r.download = plan_bytes(read_module_plan(answer.value));
}

}  // namespace jage::hub
