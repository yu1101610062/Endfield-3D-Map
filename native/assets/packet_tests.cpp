#include "packet.hpp"
#include "scene.hpp"
#include <iostream>

using namespace endfield_map::assets;
namespace {
void check(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}
template <class F> void rejects(F test, const char *message) {
    bool rejected = false;
    try { test(); } catch (const std::exception &) { rejected = true; }
    check(rejected, message);
}
void put(Bytes &out, size_t at, std::uint64_t value, size_t count) {
    for (size_t i = 0; i < count; ++i)
        out.at(at + i) = static_cast<std::uint8_t>(value >> (i * 8));
}
void repair_payload_crc(Bytes &packet) {
    put(packet, 36, crc32(View(packet).subspan(packet_header_size)), 4);
}
} // namespace
int main() {
    try {
        // Exercise JSON metadata and native binary payload through the same public API.
        const Json scene = {{"scene_id", "fixture"}, {"navigation", Json::binary(Bytes(2 * 1024 * 1024, 37))},
                            {"metadata", Json::array({{{"component", "fixture.Component"}, {"enabled", true}}})}};
        const auto raw = Json::to_cbor(scene);
        const auto compressed = encode_packet(raw);
        check(compressed.size() < raw.size() / 8 && compressed.at(10) == 1,
              "Large repetitive scene was not compressed");
        check(decode_packet(compressed) == raw && decode_packet_json(compressed) == scene,
              "Compressed scene lost binary data or metadata");
        check(decode_packet_json(raw) == scene, "Legacy raw CBOR compatibility failed");
        Scene loaded;
        loaded.id="renamed-scene";
        loaded.geometry.faces.push_back({{{0,2,0},{0,2,4},{4,2,0}},3});
        loaded.geometry.triangles=loaded.geometry.faces.front().points;
        loaded.geometry.triangle_faces={0};
        auto wire=decode_packet_json(encode_scene_packet(loaded));
        check(wire.at("scene_id")==loaded.id && wire.at("navigation").at("faces").get_binary().size()==sizeof(NavigationFace) &&
                  wire.at("navigation").at("triangles").get_binary().size()==3*sizeof(Point) &&
                  wire.at("mesh").at("triangles").get_binary().size()==3*sizeof(Vertex),
              "Production scene packet lost its geometry or identity");
        check(wire==scene_packet(loaded),"Production scene packet changed when encoded");

        const Json plan = {{"width", 2}, {"height", 1}, {"rgba", Json::binary(Bytes{0, 1, 2, 3, 4, 5, 6, 7})}};
        const auto small = encode_packet(Json::to_cbor(plan));
        check(small.at(10) == 0 && decode_packet_json(small) == plan, "Stored small plan failed");
        check(decode_packet(encode_packet({})).empty(), "Empty binary payload did not roundtrip");

        Bytes random(8192);
        std::uint32_t seed = 0x12345678;
        for (auto &v : random) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; v = std::uint8_t(seed); }
        const auto stored = encode_packet(random);
        check(stored.at(10) == 0 && decode_packet(stored) == random, "Incompressible payload was enlarged unnecessarily");

        // Tightened limits reproduce an over-cap raw scene without a huge test allocation.
        PacketLimits limits{64 * 1024, 4 * 1024 * 1024};
        check(raw.size() > limits.transport && encode_packet(raw, limits).size() <= limits.transport,
              "A compressible over-cap raw scene could not cross IPC");
        rejects([&] { encode_packet(random, {4096, 16384}); }, "Incompressible over-cap packet was accepted");
        rejects([&] { encode_packet(random, {16384, 4096}); }, "Encoder ignored original-size budget");
        rejects([&] { decode_packet(compressed, {compressed.size(), 4096}); }, "Decoder ignored original-size budget");
        rejects([&] { decode_packet(stored, {4096, 16384}); }, "Decoder ignored transport budget");
        rejects([&] { decode_packet(raw, {packet_transport_limit + 1, packet_decoded_limit}); },
                "Caller enlarged the hard transport budget");
        rejects([&] { decode_packet(raw, {packet_transport_limit, packet_decoded_limit + 1}); },
                "Caller enlarged the hard expansion budget");
        rejects([&] { encode_packet(raw, {}, [] { return true; }); }, "Packet cancellation ignored");

        for (const auto at : {size_t(1), size_t(8), size_t(10), size_t(12), size_t(32), size_t(36)}) {
            auto bad = compressed; bad[at] ^= 0x40;
            rejects([&] { decode_packet(bad); }, "Corrupt packet header was accepted");
        }
        auto bad = compressed;
        bad.back() ^= 1;
        rejects([&] { decode_packet(bad); }, "Corrupt compressed payload was accepted");
        bad = compressed; bad.pop_back();
        rejects([&] { decode_packet(bad); }, "Truncated payload was accepted");
        bad = compressed; bad.push_back(0);
        rejects([&] { decode_packet(bad); }, "Trailing payload byte was accepted");
        put(bad, 24, bad.size() - packet_header_size, 8); repair_payload_crc(bad);
        rejects([&] { decode_packet(bad); }, "Trailing compressed stream was accepted after outer CRC repair");
        bad = compressed; put(bad, 16, raw.size() - 1, 8);
        rejects([&] { decode_packet(bad); }, "Too-small declared original length was accepted");
        bad = compressed; put(bad, 16, raw.size() + 1, 8);
        rejects([&] { decode_packet(bad); }, "Too-large declared original length was accepted");
        bad = compressed; put(bad, 16, std::uint64_t(packet_decoded_limit) + 1, 8);
        rejects([&] { decode_packet(bad); }, "Over-budget header reached decompression");
        bad = small; put(bad, 16, 0, 8);
        rejects([&] { decode_packet(bad); }, "Stored length mismatch was accepted");
        bad.assign(compressed.begin(), compressed.begin() + 15);
        rejects([&] { decode_packet(bad); }, "Truncated packet header was accepted");
        rejects([&] { decode_packet_json(Bytes{0x01, 0x02}); }, "Trailing legacy CBOR was accepted");
        rejects([&] { decode_packet_json(Bytes{0xff}); }, "Malformed legacy CBOR was accepted");
        std::cout << "Packet compression, legacy CBOR, allocation budgets and corruption checks passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
