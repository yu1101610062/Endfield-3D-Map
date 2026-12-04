#include "assets/archive.hpp"
#include "assets/connections.hpp"
#include "assets/collision.hpp"
#include <cmath>
#include <iostream>
using namespace endfield_map::assets;
void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
template <class F> void rejects(F action) {
    bool rejected = false;
    try {
        action();
    } catch (const std::exception &) {
        rejected = true;
    }
    check(rejected, "Malformed input was accepted");
}
int main() {
    try {
        // Retained installed LevelData wall record (resource 29286495), with
        // the enclosing list count narrowed to this one complete group.
        const std::string wall_hex="2b0100000008028819e7c47232b743264af0c4c0794b420000d0410094b03f0200000000ff000000000000000000010000000a028819e7c47232b743264af0c4c07947420000c8410050c23e000172f2b0437272bd43ffffffff02000000a1fbe3c41344f0c46f37eac43850f0c4000000400000a0400200000072f2b04372f2b643feffffff2d3451d309000000925f0100";
        Bytes wall_bytes;
        for(size_t i=0;i<wall_hex.size();i+=2)wall_bytes.push_back(std::uint8_t(std::stoul(wall_hex.substr(i,2),nullptr,16)));
        auto walls=collision_walls(wall_bytes);
        check(walls.size()==1 && walls[0].id==90002 && walls[0].flags==2 &&
              std::abs(walls[0].low-353.8941f)<.001f && std::abs(walls[0].x0+1823.8634f)<.001f,
              "Authored air wall lost its shape or scripted condition");
        wall_bytes.pop_back();rejects([&]{collision_walls(wall_bytes);});
        Json collision_counts=Json::object();rejects([&]{collision_shapes(Bytes(16),Bytes(16),29286495,collision_counts);});
        const std::string bridge_hex="1ab6aa030004000000b6aa030003000000d9691509cdf46366971a3f5d050000009700fa4c01040000803f00c6aa0300";
        Bytes bridge_bytes;
        for(size_t i=0;i<bridge_hex.size();i+=2)bridge_bytes.push_back(std::uint8_t(std::stoul(bridge_hex.substr(i,2),nullptr,16)));
        check(interactive_model_reference(bridge_bytes,240310,240310)==240326,
              "Variable template prefix displaced authored Wuling bridge model");
        bridge_bytes.pop_back();rejects([&]{interactive_model_reference(bridge_bytes,240310,240310);});
        std::array<std::uint8_t, 32> key{};
        for (unsigned i = 0; i < 32; ++i)
            key[i] = static_cast<std::uint8_t>(i);
        std::array<std::uint8_t, 12> nonce{};
        nonce[3] = 9;
        nonce[7] = 0x4a;
        auto block = chacha20(Bytes(64), key, nonce, 1);
        const std::array<std::uint8_t, 16> reference{0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15,
                                                     0x50, 0x0f, 0xdd, 0x1f, 0xa3, 0x20, 0x71, 0xc4};
        check(std::equal(reference.begin(), reference.end(), block.begin()),
              "RFC8439 ChaCha20 vector mismatch");
        const std::string input = "123456789";
        check(crc32(View(reinterpret_cast<const std::uint8_t *>(input.data()), input.size())) == 0xcbf43926,
              "CRC vector mismatch");
        const Bytes expected{'a', 'b', 'c', 'd', 'a', 'b', 'c', 'd'};
        check(lz4_decode(Bytes{0x40, 'a', 'b', 'c', 'd', 4, 0}, 8) == expected, "LZ4 match mismatch");
        check(lz4_decode(Bytes{0x10, 'a', 'b', 'c', 'd', 0, 4}, 8, true) == expected, "Inverse LZ4 mismatch");
        rejects([] { lz4_decode(Bytes{0, 0, 0}, 4); });
        rejects([] { lz4_decode(Bytes{0xf0, 255}, 8); });
        rejects([] { lz4_decode(Bytes{0x40, 'a', 'b', 'c', 'd'}, 3); });
        rejects([] { unpack_vfs(Bytes(8)); });
        rejects([] { parse_spark(Bytes(12)); });
        rejects([] {
            Cursor r(Bytes{});
            r.get<int>();
        });
        rejects([] { brotli_decode(Bytes{255, 255, 255}); });
        check(brotli_decode(Bytes{0x0b, 0x02, 0x80, 'h', 'e', 'l', 'l', 'o', 0x03}) ==
                  Bytes({'h', 'e', 'l', 'l', 'o'}),
              "Brotli vector mismatch");
        Connection lift{"lift", 42200021008ULL, 0, {{1, 2, 3}, {1, 32, 3}}, {{123, {4, 2, 3}, 0, true}}};
        auto packet = Json::from_cbor(Json::to_cbor(Json(lift)));
        auto decoded = packet.get<Connection>();
        check(decoded.source == lift.source && decoded.points.at(1).y == 32 &&
                  decoded.buttons.at(0).inferred && decoded.buttons.at(0).position.x == 4,
              "Device path metadata changed in transit");
        packet["buttons"][0]["stop"] = 2;
        rejects([&] { packet.get<Connection>(); });
        packet["points"] = Json::array();
        packet["buttons"] = Json::array();
        rejects([&] { packet.get<Connection>(); });
        Connection bridge{"bridge", 101, 0, {{0, 0, 0}, {30, 8, 0}}};
        NavigationFace deck;
        deck.count = 3;
        deck.points = {Point{0, 0, 0}, Point{30, 8, 0}, Point{30, 8, 3}};
        bridge.deck.push_back(deck);
        packet = Json::from_cbor(Json::to_cbor(Json(bridge)));
        auto restored_bridge = packet.get<Connection>();
        check(restored_bridge.deck.size() == 1 && restored_bridge.deck[0].points[1].y == 8 &&
                  restored_bridge.deck[0].neighbours[0] == -1,
              "Conditional bridge deck lost its shape or topology in transit");
        packet["deck"][0]["neighbours"][0] = 999;
        rejects([&] { packet.get<Connection>(); });
        packet["deck"] = Json::array();
        rejects([&] { packet.get<Connection>(); });
        check(classify_template("int_lifter_button").at(0) == "switch",
              "A lift button was classified as a second lift");
        std::cout << "Native archive and device metadata tests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
