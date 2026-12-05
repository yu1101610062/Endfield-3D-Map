// Diagnostic only, never installed. Called by the offline test bridge on Unity's main thread.
#include "il2cpp_reader.hpp"
#include "mechanisms/policy.hpp"
#include "mechanisms/interaction_json.hpp"
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>
namespace {
template <class T> nlohmann::json optional_json(const std::optional<T> &value) {
    return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
}
endfield_map::mechanisms::MapVarRequest mapvar_request(const nlohmann::json &entry) {
    endfield_map::mechanisms::MapVarRequest request;
    request.map_id = entry.at("map_id").get<std::string>();
    if (entry.contains("int_key") && !entry.at("int_key").is_null())
        request.int_key = entry.at("int_key").get<std::int32_t>();
    request.string_key = entry.value("string_key", std::string{});
    request.property = entry.value("property", std::string{});
    return request;
}
nlohmann::json mapvar_json(const endfield_map::mechanisms::MapVarObservation &observation) {
    return {{"map_id", observation.request.map_id}, {"int_key", optional_json(observation.request.int_key)},
        {"string_key", observation.request.string_key}, {"property", observation.request.property},
        {"sampled_ms", observation.sampled_ms}, {"synced", optional_json(observation.synced)},
        {"found", optional_json(observation.found)}, {"value", optional_json(observation.value)},
        {"resolved_string_key", observation.resolved_string_key},
        {"resolved_map_id", observation.resolved_map_id}, {"map_scope_source", observation.map_scope_source},
        {"resolved_property", observation.resolved_property}, {"source", observation.source},
        {"value_signature", observation.value_signature}, {"method_signatures", observation.method_signatures},
        {"error", observation.error}};
}
const char *availability_name(endfield_map::mechanisms::Availability value) {
    using A = endfield_map::mechanisms::Availability;
    switch (value) {
    case A::closed: return "closed";
    case A::open: return "open";
    case A::blocked: return "blocked";
    default: return "unknown";
    }
}
}
extern "C" __declspec(dllexport) unsigned MapReadSample(char *output, unsigned capacity) noexcept {
    try {
        static endfield_map::Reader reader;
        if (!reader.frame_callback() && !reader.connect(GetModuleHandleW(L"GameAssembly.dll")))
            return 0;
        auto s = reader.sample_state();
        auto &t = s.target;
        nlohmann::json j = {{"valid", s.valid},
                            {"scene", s.scene},
                            {"generation", s.generation},
                            {"player", {s.x, s.y, s.z}},
                            {"tier", s.tier},
                            {"tier_index", s.tier_index},
                            {"error", reader.last_error()},
                            {"target",
                             {{"status", int(t.status)},
                              {"key", t.key},
                              {"scene", t.scene},
                              {"position", {t.x, t.y, t.z}},
                              {"custom", bool(t.custom)},
                              {"tier", t.tier},
                              {"tier_index", t.tier_index},
                              {"label", t.label},
                              {"error", t.error}}}};
        auto text = j.dump();
        if (text.size() + 1 > capacity)
            return 0;
        std::memcpy(output, text.c_str(), text.size() + 1);
        return unsigned(text.size());
    } catch (...) {
        return 0;
    }
}

// The caller must dispatch this diagnostic export on Unity's main thread.
// Input: [{"id":42200021131,"kind":"bridge","template_id":"...","position":[x,y,z]}, ...].
// Optional wrapper: {"requests":[...], "resource_version":...}. A supplied
// version is echoed for diagnostics only. The probe does not detect it.
// Like production, it returns only a bounded prefix; a later call supplies the remainder.
extern "C" __declspec(dllexport) unsigned MapReadMechanisms(const char *request_json, char *output,
                                                            unsigned capacity) noexcept {
    try {
        if (!request_json || !output || capacity < 2 || strnlen_s(request_json, 32769) > 32768) return 0;
        static endfield_map::Reader reader;
        if (!reader.frame_callback() && !reader.connect(GetModuleHandleW(L"GameAssembly.dll"))) return 0;
        auto input = nlohmann::json::parse(request_json);
        const auto &entries = input.is_object() ? input.at("requests") : input;
        if (!entries.is_array() || entries.size() > 32) return 0;
        endfield_map::mechanisms::QueryPlan plan;
        std::optional<std::uint32_t> reported_version;
        if (input.is_object() && input.contains("resource_version"))
            reported_version = input.at("resource_version").get<std::uint32_t>();
        std::vector<endfield_map::mechanisms::Request> requests;
        for (auto &entry : entries) {
            endfield_map::mechanisms::Request request;
            if (!entry.at("id").is_number_unsigned()) return 0;
            request.id = entry.at("id").get<std::uint64_t>();
            request.kind = entry.at("kind").get<std::string>();
            request.template_id = entry.value("template_id", std::string{});
            request.script_id = entry.value("script_id", std::uint64_t{});
            request.slot_id = entry.value("slot_id", std::uint32_t{});
            request.capabilities=entry.value("capabilities",std::vector<endfield_map::mechanisms::Capability>{});
            if(request.capabilities.size()>64) return 0;
            if (entry.contains("map_var_bindings")) {
                const auto &bindings = entry.at("map_var_bindings");
                if (!bindings.is_array() || bindings.size() > 4) return 0;
                for (const auto &binding : bindings) request.map_var_bindings.push_back(mapvar_request(binding));
            }
            if (!request.id || request.kind.size() > 32 || request.template_id.size() > 256) return 0;
            const auto position = entry.value("position", std::array<float, 3>{});
            for (auto value : position) if (!std::isfinite(value) || std::abs(value) > 1e6f) return 0;
            if (!plan.definitions.emplace(request.id, endfield_map::mechanisms::Definition{
                    request, {position[0], position[1], position[2]}}).second) return 0;
            requests.push_back(std::move(request));
        }
        auto sample = reader.sample_state();
        plan.scene = sample.scene;
        plan.generation = sample.generation;
        plan.requests = requests;
        auto observations = reader.read_mechanisms(requests, requests.size());
        nlohmann::json result = {{"scene", sample.scene}, {"generation", sample.generation},
                                {"valid", sample.valid}, {"read_only", true},
                                {"resource_version", optional_json(reported_version)},
                                {"version_source", reported_version ? "diagnostic-request-override" : "unspecified"},
                                {"version_detected_from_process", false},
                                {"requested_count", requests.size()}, {"read_count", observations.size()},
                                {"observations", nlohmann::json::array()}};
        for (const auto &o : observations)
            result["observations"].push_back(endfield_map::mechanisms::observation_json(o));
        const auto interpreted = endfield_map::mechanisms::interpret(plan, observations, GetTickCount64());
        nlohmann::json snapshot = {{"scene", interpreted->scene}, {"generation", interpreted->generation},
                                  {"revision", interpreted->revision}, {"received_ms", interpreted->received_ms},
                                  {"devices", nlohmann::json::array()}, {"controls", nlohmann::json::array()}};
        for (const auto &device : interpreted->devices)
            snapshot["devices"].push_back({{"id", device.id},
                {"availability", availability_name(device.availability)},
                {"can_activate", int(device.can_activate)}, {"permanent_unlock", device.permanent_unlock},
                {"raw_state", device.raw_state}, {"evidence", device.evidence}});
        for (const auto &control : interpreted->controls)
            snapshot["controls"].push_back({{"id", control.id}, {"target", control.target},
                {"position", {control.position.x, control.position.y, control.position.z}},
                {"can_activate", int(control.can_activate)}, {"permanent_unlock", control.permanent_unlock}});
        result["interpreted"] = std::move(snapshot);
        const auto text = result.dump();
        if (text.size() + 1 > capacity) return 0;
        std::memcpy(output, text.c_str(), text.size() + 1);
        return unsigned(text.size());
    } catch (...) {
        return 0;
    }
}

// Unity main thread only. Reads explicitly requested map/key pairs, independent
// of streamed entities. No world enumeration or game-state mutation.
extern "C" __declspec(dllexport) unsigned MapReadMapVars(const char *request_json, char *output,
                                                         unsigned capacity) noexcept {
    try {
        if (!request_json || !output || capacity < 2 || strnlen_s(request_json, 32769) > 32768) return 0;
        static endfield_map::Reader reader;
        if (!reader.frame_callback() && !reader.connect(GetModuleHandleW(L"GameAssembly.dll"))) return 0;
        const auto input = nlohmann::json::parse(request_json);
        if (!input.is_array() || input.size() > 32) return 0;
        std::vector<endfield_map::mechanisms::MapVarRequest> requests;
        for (const auto &entry : input) requests.push_back(mapvar_request(entry));
        const auto sample = reader.sample_state();
        const auto observations = reader.read_map_vars(requests, requests.size());
        nlohmann::json result = {{"scene", sample.scene}, {"generation", sample.generation},
            {"read_only", true}, {"requested_count", requests.size()}, {"read_count", observations.size()},
            {"observations", nlohmann::json::array()}};
        for (const auto &observation : observations) result["observations"].push_back(mapvar_json(observation));
        const auto text = result.dump();
        if (text.size() + 1 > capacity) return 0;
        std::memcpy(output, text.c_str(), text.size() + 1);
        return unsigned(text.size());
    } catch (...) { return 0; }
}
