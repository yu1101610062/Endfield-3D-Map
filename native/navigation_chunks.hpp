#pragma once
#include <nlohmann/json.hpp>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace endfield_map::navchunks {
// Full protocol text is significant: newer clients append scene-state buckets
// to the legacy numeric ID. Empty means the default tile; null means unknown.
struct Request {
    std::string world;
    std::uint64_t tile_id = 0;
    bool operator==(const Request &) const = default;
};
struct Observation {
    Request request;
    std::optional<std::string> protocol;
    std::uint64_t sampled_ms = 0;
    std::string source, error;
};
using Selection = std::map<std::uint64_t, std::string>;
template<class T> struct Choice {
    std::optional<T> resource;
    bool confirmed = false;
};
template<class T> Choice<T> choose_resource(const std::optional<T> &base,
    const std::map<std::string,T> &variants, const std::optional<std::string> &protocol) {
    if (!protocol) return {base,false};
    if (protocol->empty()) return {base,base.has_value()};
    const auto found = variants.find(*protocol);
    if (found == variants.end()) return {};
    return {found->second,true};
}
inline bool valid_protocol(const std::string &key) {
    if (key.empty()) return true;
    if (key.size() > 256 || key.front() == '_' || key.back() == '_') return false;
    bool separator = false;
    for (const auto c : key) {
        if (c == '_') { if (separator) return false; separator = true; }
        else { if (c < '0' || c > '9') return false; separator = false; }
    }
    return true;
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Request, world, tile_id)
inline void to_json(nlohmann::json &j, const Observation &o) {
    j = {{"request", o.request}, {"protocol", o.protocol ? nlohmann::json(*o.protocol) : nlohmann::json()},
         {"sampled_ms", o.sampled_ms}, {"source", o.source}, {"error", o.error}};
}
inline void from_json(const nlohmann::json &j, Observation &o) {
    j.at("request").get_to(o.request); j.at("sampled_ms").get_to(o.sampled_ms);
    j.at("source").get_to(o.source); j.at("error").get_to(o.error);
    o.protocol.reset();
    if (!j.at("protocol").is_null()) {
        auto key = j.at("protocol").get<std::string>();
        if (valid_protocol(key)) o.protocol = std::move(key);
    }
}
struct Snapshot {
    std::string scene;
    std::uint64_t generation = 0;
    std::vector<Observation> observations;
    Selection selection;
};
}
