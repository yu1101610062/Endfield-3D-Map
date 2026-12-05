#pragma once
#include "win32_raii.hpp"
#include "sample_state.hpp"
#include "mechanisms/reader_types.hpp"
#include "navigation_chunks.hpp"
#include <array>

namespace endfield_map::mechanisms {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Request, id, kind, template_id, script_id, slot_id, map_var_bindings,
                                   capabilities)
}

namespace endfield_map::display {
using namespace mechanisms;
using Json = nlohmann::json;
constexpr unsigned magic = 0x44504645, version = 2;

// One producer, one consumer. Only the owner of the slot touches the payload.
// A slow peer cannot make the Unity callback wait or grow a message queue.
struct Mailbox {
    volatile LONG bytes;
    std::array<std::uint8_t, 8 * 1024 * 1024> data;
    bool busy() {
        return InterlockedCompareExchange(&bytes, 0, 0) != 0;
    }
    void send(const Json &value) {
        auto packet = Json::to_cbor(value);
        if (packet.size() > data.size() || busy())
            throw std::runtime_error("Display channel full");
        std::memcpy(data.data(), packet.data(), packet.size());
        InterlockedExchange(&bytes, LONG(packet.size()));
    }
    Json receive() {
        const auto n = InterlockedCompareExchange(&bytes, 0, 0);
        if (!n)
            return {};
        if (n < 0 || size_t(n) > data.size())
            throw std::runtime_error("Invalid display packet");
        std::vector<std::uint8_t> copy(data.begin(), data.begin() + n);
        InterlockedExchange(&bytes, 0);
        return Json::from_cbor(copy);
    }
};
struct Shared {
    unsigned signature, protocol, size, owner_pid;
    std::uint64_t session;
    volatile LONG stop, sequence, frames, ready;
    SampleState sample;
    Mailbox requests, observations;
    void publish(const SampleState &value) {
        InterlockedIncrement(&sequence);
        sample = value;
        InterlockedIncrement(&sequence);
    }
    bool read(SampleState &value) {
        LONG before = InterlockedCompareExchange(&sequence, 0, 0);
        if (before & 1)
            return false;
        value = sample;
        return before == InterlockedCompareExchange(&sequence, 0, 0) && valid_sample(value);
    }
};
struct Queries {
    std::string scene;
    std::uint64_t generation = 0, revision = 0;
    std::vector<Request> devices, inspection;
    std::vector<MapVarRequest> variables;
    std::vector<ResourceRequest> resources;
    bool player = false;
    std::vector<navchunks::Request> navigation;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Queries, scene, generation, revision, devices, inspection, variables, resources,
                                   player, navigation)

struct Batch {
    std::uint64_t revision = 0;
    size_t first = 0, inspection_first = 0, variable_first = 0, resource_first = 0;
    std::vector<Observation> devices, inspection;
    std::vector<MapVarObservation> variables;
    std::vector<ResourceObservation> resources;
    std::optional<Observation> player;
    size_t navigation_first = 0;
    std::vector<navchunks::Observation> navigation;
    Json encode() const {
        auto rows = [](const auto &values) {
            auto data = Json::array();
            for (const auto &value : values)
                data.push_back(observation_json(value));
            return data;
        };
        return {{"revision", revision},           {"first", first},
                {"devices", rows(devices)},       {"inspection_first", inspection_first},
                {"inspection", rows(inspection)}, {"variable_first", variable_first},
                {"variables", variables},         {"resource_first", resource_first},
                {"resources", resources},         {"player", player ? observation_json(*player) : Json()},
                {"navigation_first", navigation_first}, {"navigation", navigation}};
    }
};
} // namespace endfield_map::display
