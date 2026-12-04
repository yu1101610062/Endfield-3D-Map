// Diagnostic only, never installed. Called by the offline test bridge on Unity's main thread.
#include "il2cpp_reader.hpp"
#include "mechanisms/policy.hpp"
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>
namespace {
template <class T> nlohmann::json optional_json(const std::optional<T> &value) {
    return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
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
// Optional wrapper: {"resource_version":29286495,"requests":[...]}. The version
// is a caller/fixture input for policy verification, never detected by this probe.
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
        plan.version = input.is_object() ? input.at("resource_version").get<std::uint32_t>() : 29286495u;
        std::vector<endfield_map::mechanisms::Request> requests;
        for (auto &entry : entries) {
            endfield_map::mechanisms::Request request;
            if (!entry.at("id").is_number_unsigned()) return 0;
            request.id = entry.at("id").get<std::uint64_t>();
            request.kind = entry.at("kind").get<std::string>();
            request.template_id = entry.value("template_id", std::string{});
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
                                {"resource_version", plan.version},
                                {"version_source", input.is_object() ? "diagnostic-request-override" : "diagnostic-fixture"},
                                {"version_detected_from_process", false},
                                {"requested_count", requests.size()}, {"read_count", observations.size()},
                                {"observations", nlohmann::json::array()}};
        for (const auto &o : observations) {
            nlohmann::json row = {{"id", o.id}, {"sampled_ms", o.sampled_ms},
                                 {"actual_template", o.actual_template}, {"component_type", o.component_type},
                                 {"core_type", o.core_type}, {"error", o.error}};
#define RAW_FIELD(name) row[#name] = optional_json(o.name)
            RAW_FIELD(node_found); RAW_FIELD(data_found); RAW_FIELD(data_valid);
            RAW_FIELD(server_destroyed); RAW_FIELD(entity_loaded); RAW_FIELD(entity_disabled);
            RAW_FIELD(entity_released); RAW_FIELD(info_locked_gameplay); RAW_FIELD(root_locked_gameplay);
            RAW_FIELD(root_locked_progress); RAW_FIELD(root_original_locked);
            RAW_FIELD(root_completely_uninteractable); RAW_FIELD(logic_interactable);
            RAW_FIELD(expanded); RAW_FIELD(logic_can_interact); RAW_FIELD(logic_pass_show_options);
            RAW_FIELD(can_trigger_by_button); RAW_FIELD(has_electric_power);
            RAW_FIELD(server_state); RAW_FIELD(logic_state); RAW_FIELD(countdown);
            RAW_FIELD(server_is_locked); RAW_FIELD(entity_is_locked); RAW_FIELD(entity_property_state);
            RAW_FIELD(server_available_list); RAW_FIELD(available_list);
            RAW_FIELD(progress_condition_present); RAW_FIELD(progress_condition_passes);
            RAW_FIELD(logic_initialized); RAW_FIELD(logic_started); RAW_FIELD(logic_released);
            RAW_FIELD(logic_hidden); RAW_FIELD(logic_paused); RAW_FIELD(logic_enabled);
            RAW_FIELD(lift_max_floor); RAW_FIELD(lift_moving);
            RAW_FIELD(platform_current_index); RAW_FIELD(platform_target_index);
#undef RAW_FIELD
            result["observations"].push_back(std::move(row));
        }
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
