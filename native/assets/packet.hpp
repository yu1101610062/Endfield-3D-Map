#pragma once
#include "binary.hpp"
#include <functional>

namespace endfield_map::assets {
inline constexpr size_t packet_transport_limit = 128u * 1024 * 1024;
inline constexpr size_t packet_decoded_limit = 512u * 1024 * 1024;
inline constexpr size_t packet_header_size = 40;
struct PacketLimits {
    size_t transport = packet_transport_limit;
    size_t decoded = packet_decoded_limit;
};
// The caller can move a CBOR buffer in. The encoder owns it while compressing and
// does not retain a second copy of the uncompressed scene.
Bytes encode_packet(Bytes raw_cbor, PacketLimits = {}, const std::function<bool()> &cancelled = {});
// Also accepts legacy unwrapped CBOR. Limits may be tightened, never enlarged.
Bytes decode_packet(View, PacketLimits = {});
Json decode_packet_json(View, PacketLimits = {});
struct Scene;
// Shared by the real worker and offline process-budget validation.
Json scene_packet(const Scene &, const std::function<bool()> &cancelled = {});
Bytes encode_scene_packet(const Scene &, const std::function<bool()> &cancelled = {});
} // namespace endfield_map::assets
