#include "packet.hpp"
#include <brotli/decode.h>
#include <brotli/encode.h>
#include <memory>

namespace endfield_map::assets {
namespace {
// 0xff cannot start a standalone CBOR value, so this envelope cannot be
// confused with the old raw-CBOR wire format.
constexpr std::array<std::uint8_t, 8> magic{0xff, 'E', 'F', 'M', 'P', 'K', 'T', 0x1a};
constexpr std::uint16_t version = 1, stored = 0, brotli = 1;
void validate_limits(PacketLimits limits) {
    require(limits.transport >= packet_header_size && limits.transport <= packet_transport_limit &&
                limits.decoded <= packet_decoded_limit,
            "Invalid packet allocation limits");
}
void put(Bytes &out, size_t at, std::uint64_t value, size_t count) {
    for (size_t i = 0; i < count; ++i)
        out[at + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
std::uint64_t get(View in, size_t at, size_t count) {
    std::uint64_t value = 0;
    for (size_t i = 0; i < count; ++i)
        value |= std::uint64_t(in[at + i]) << (i * 8);
    return value;
}
void checkpoint(const std::function<bool()> &cancelled) {
    require(!cancelled || !cancelled(), "Packet encoding cancelled");
}
void header(Bytes &out, std::uint16_t algorithm, size_t raw_size, std::uint32_t raw_crc) {
    std::copy(magic.begin(), magic.end(), out.begin());
    put(out, 8, version, 2);
    put(out, 10, algorithm, 2);
    put(out, 12, 0, 4); // Reserved flags must remain zero.
    put(out, 16, raw_size, 8);
    put(out, 24, out.size() - packet_header_size, 8);
    put(out, 32, raw_crc, 4);
    put(out, 36, crc32(View(out).subspan(packet_header_size)), 4);
}
bool append(Bytes &out, View chunk, size_t limit) {
    if (chunk.size() > limit - out.size())
        return false;
    const auto required = out.size() + chunk.size();
    if (required > out.capacity())
        out.reserve(std::min(limit, std::max(required, out.capacity() * 2)));
    out.insert(out.end(), chunk.begin(), chunk.end());
    return true;
}
bool compress(View raw, Bytes &out, size_t limit, const std::function<bool()> &cancelled) {
    std::unique_ptr<BrotliEncoderState, decltype(&BrotliEncoderDestroyInstance)> encoder(
        BrotliEncoderCreateInstance(nullptr, nullptr, nullptr), BrotliEncoderDestroyInstance);
    require(bool(encoder), "Cannot allocate packet compressor");
    // Fast encoding and a 1 MiB window keep the worker's temporary memory small.
    require(BrotliEncoderSetParameter(encoder.get(), BROTLI_PARAM_QUALITY, 1) &&
                BrotliEncoderSetParameter(encoder.get(), BROTLI_PARAM_LGWIN, 20),
            "Cannot configure packet compressor");
    out.reserve(std::min(limit, packet_header_size + raw.size() / 4 + 4096));
    out.resize(packet_header_size);
    std::array<std::uint8_t, 65536> buffer;
    size_t offset = 0;
    do {
        size_t available = std::min(size_t(1024 * 1024), raw.size() - offset);
        const auto count = available;
        const auto *input = raw.data() + offset;
        const auto operation = offset + count == raw.size() ? BROTLI_OPERATION_FINISH : BROTLI_OPERATION_PROCESS;
        do {
            checkpoint(cancelled);
            size_t space = buffer.size();
            auto *output = buffer.data();
            require(BrotliEncoderCompressStream(encoder.get(), operation, &available, &input, &space,
                                                &output, nullptr),
                    "Packet compression failed");
            if (!append(out, View(buffer).first(buffer.size() - space), limit))
                return false;
        } while (available || BrotliEncoderHasMoreOutput(encoder.get()) ||
                 (operation == BROTLI_OPERATION_FINISH && !BrotliEncoderIsFinished(encoder.get())));
        offset += count;
    } while (offset < raw.size());
    return true;
}
} // namespace

Bytes encode_packet(Bytes raw, PacketLimits limits, const std::function<bool()> &cancelled) {
    validate_limits(limits);
    checked_size(raw.size(), limits.decoded);
    checkpoint(cancelled);
    const auto raw_crc = crc32(raw);
    if (raw.size() >= 1024) {
        Bytes compressed;
        if (compress(raw, compressed, limits.transport, cancelled) &&
            compressed.size() - packet_header_size < raw.size()) {
            header(compressed, brotli, raw.size(), raw_crc);
            return compressed;
        }
    }
    require(raw.size() <= limits.transport - packet_header_size, "Packet exceeds IPC transport budget");
    const auto raw_size = raw.size();
    raw.insert(raw.begin(), packet_header_size, 0);
    header(raw, stored, raw_size, raw_crc);
    return raw;
}

Bytes decode_packet(View encoded, PacketLimits limits) {
    validate_limits(limits);
    checked_size(encoded.size(), limits.transport);
    require(!encoded.empty(), "Empty IPC packet");
    if (encoded.front() != magic.front()) {
        checked_size(encoded.size(), limits.decoded);
        return Bytes(encoded.begin(), encoded.end()); // Legacy CBOR; JSON parser validates its syntax.
    }
    require(encoded.size() >= packet_header_size, "Truncated packet header");
    require(std::equal(magic.begin(), magic.end(), encoded.begin()), "Invalid packet magic");
    require(get(encoded, 8, 2) == version, "Unsupported packet version");
    const auto algorithm = get(encoded, 10, 2);
    require(algorithm == stored || algorithm == brotli, "Unsupported packet compression algorithm");
    require(get(encoded, 12, 4) == 0, "Unsupported packet flags");
    const auto raw_size = checked_size(get(encoded, 16, 8), limits.decoded);
    const auto payload_size = checked_size(get(encoded, 24, 8), limits.transport - packet_header_size);
    require(payload_size == encoded.size() - packet_header_size, "Packet payload length mismatch");
    const auto payload = encoded.subspan(packet_header_size);
    require(crc32(payload) == get(encoded, 36, 4), "Packet payload checksum mismatch");
    Bytes result;
    if (algorithm == stored) {
        require(raw_size == payload_size, "Stored packet length mismatch");
        result.assign(payload.begin(), payload.end());
    } else {
        std::unique_ptr<BrotliDecoderState, decltype(&BrotliDecoderDestroyInstance)> decoder(
            BrotliDecoderCreateInstance(nullptr, nullptr, nullptr), BrotliDecoderDestroyInstance);
        require(bool(decoder), "Cannot allocate packet decompressor");
        result.resize(raw_size); // One bounded allocation, no growing expansion buffer.
        size_t available = payload.size(), space = result.size();
        const auto *input = payload.data();
        auto *output = result.data();
        const auto status = BrotliDecoderDecompressStream(decoder.get(), &available, &input, &space, &output, nullptr);
        require(status == BROTLI_DECODER_RESULT_SUCCESS && available == 0 && space == 0,
                "Corrupt packet or decompressed length mismatch");
    }
    require(crc32(result) == get(encoded, 32, 4), "Packet original checksum mismatch");
    return result;
}

Json decode_packet_json(View encoded, PacketLimits limits) {
    auto raw = decode_packet(encoded, limits);
    return Json::from_cbor(raw); // Strict mode rejects trailing CBOR and malformed legacy packets.
}
} // namespace endfield_map::assets
