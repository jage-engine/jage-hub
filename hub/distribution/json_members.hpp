#pragma once
// Members of the build's JSON files (manifest.json, chunk indexes): present and of their type, else an error that names them.
#include <cstdint>
#include <string>
#include <string_view>

#include "jage/core/json.hpp"

namespace jage::build::detail {

inline bool object_at(const core::json::Value& v, std::string_view where, std::string& error) {
    if (v.type() == core::json::Type::Object) return true;
    error = std::string(where) + " is not an object";
    return false;
}
inline bool string_member(const core::json::Value& o, const char* key, std::string_view where, std::string& out, std::string& error) {
    const core::json::Value* v = o.find(key);
    if (v == nullptr || v->type() != core::json::Type::String) { error = std::string(where) + " has no string member '" + key + "'"; return false; }
    out = v->as_string();
    return true;
}
inline bool int_member(const core::json::Value& o, const char* key, std::string_view where, std::int64_t& out, std::string& error) {
    const core::json::Value* v = o.find(key);
    if (v == nullptr || v->type() != core::json::Type::Int) { error = std::string(where) + " has no integer member '" + key + "'"; return false; }
    out = v->as_int();
    return true;
}
inline bool size_member(const core::json::Value& o, const char* key, std::string_view where, std::uint64_t& out, std::string& error) {
    std::int64_t i = 0;
    if (!int_member(o, key, where, i, error)) return false;
    if (i < 0) { error = std::string(where) + " has a negative '" + key + "'"; return false; }
    out = static_cast<std::uint64_t>(i);
    return true;
}
inline bool array_member(const core::json::Value& o, const char* key, std::string_view where, const core::json::Value*& out, std::string& error) {
    out = o.find(key);
    if (out == nullptr || out->type() != core::json::Type::Array) { error = std::string(where) + " has no array member '" + key + "'"; return false; }
    return true;
}
inline std::string string_or_empty(const core::json::Value& o, const char* key) { const core::json::Value* v = o.find(key); return v != nullptr ? v->as_string() : std::string(); }

}  // namespace jage::build::detail
