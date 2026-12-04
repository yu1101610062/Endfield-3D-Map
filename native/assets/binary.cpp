#include "binary.hpp"
#include <fstream>
#include <brotli/decode.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace endfield_map::assets {
Bytes read_range(const std::filesystem::path &path, std::uint64_t offset, std::uint64_t length, size_t limit) {
    const auto size = std::filesystem::file_size(path);
    require(offset <= size && length <= size - offset, "File slice is out of bounds");
    Bytes result(checked_size(length, limit));
    std::ifstream input(path, std::ios::binary);
    require(input.good(), "Cannot open resource");
    input.seekg(static_cast<std::streamoff>(offset));
    input.read(reinterpret_cast<char *>(result.data()), static_cast<std::streamsize>(result.size()));
    require(input.good() || (input.eof() && input.gcount() == static_cast<std::streamsize>(result.size())),
            "Truncated resource");
    return result;
}
Bytes read_file(const std::filesystem::path &path, size_t limit) {
    auto size = checked_size(std::filesystem::file_size(path), limit);
    return read_range(path, 0, size, limit);
}
void write_file(const std::filesystem::path &path, View bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(out.good(), "Cannot write output");
}
std::string utf8(const std::filesystem::path &path) {
    auto s = path.u8string();
    return {reinterpret_cast<const char *>(s.data()), s.size()};
}
std::string utf16(View bytes) {
    require(bytes.size() % 2 == 0 && bytes.size() <= INT_MAX, "Invalid UTF-16 resource");
    std::wstring value(bytes.size() / 2, L'\0');
    std::memcpy(value.data(), bytes.data(), bytes.size());
    auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                    static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    require(size || value.empty(), "Invalid UTF-16 text");
    std::string out(size, '\0');
    if (size)
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                            out.data(), size, nullptr, nullptr);
    return out;
}
std::uint32_t crc32(View bytes) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> out{};
        for (unsigned i = 0; i < 256; ++i) {
            auto n = i;
            for (int j = 0; j < 8; ++j)
                n = (n >> 1) ^ ((n & 1) ? 0xedb88320 : 0);
            out[i] = n;
        }
        return out;
    }();
    std::uint32_t crc = 0xffffffff;
    for (auto b : bytes)
        crc = table[(crc ^ b) & 255] ^ (crc >> 8);
    return crc ^ 0xffffffff;
}
Bytes brotli_decode(View source, size_t limit) {
    auto *decoder = BrotliDecoderCreateInstance(nullptr, nullptr, nullptr);
    require(decoder != nullptr, "Cannot allocate Brotli decoder");
    struct Cleanup {
        BrotliDecoderState *p;
        ~Cleanup() {
            BrotliDecoderDestroyInstance(p);
        }
    } cleanup{decoder};
    size_t available = source.size();
    const auto *input = source.data();
    Bytes result;
    std::array<std::uint8_t, 65536> block;
    for (;;) {
        size_t space = block.size();
        auto *output = block.data();
        const auto status =
            BrotliDecoderDecompressStream(decoder, &available, &input, &space, &output, nullptr);
        const size_t produced = block.size() - space;
        require(result.size() <= limit && produced <= limit - result.size(),
                "Brotli expansion budget exceeded");
        result.insert(result.end(), block.begin(), block.begin() + produced);
        if (status == BROTLI_DECODER_RESULT_SUCCESS) {
            require(!available, "Trailing Brotli bytes");
            return result;
        }
        require(status != BROTLI_DECODER_RESULT_ERROR && status != BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT,
                "Corrupt or truncated Brotli stream");
    }
}
Bytes lz4_decode(View source, size_t expected, bool inverse) {
    checked_size(expected);
    Cursor input(source);
    Bytes out;
    out.reserve(expected);
    auto extend = [&](size_t n) {
        if (n == 15) {
            std::uint8_t v;
            do {
                v = input.get<std::uint8_t>();
                require(n <= expected && v <= expected - n, "LZ4 length overflow");
                n += v;
            } while (v == 255);
        }
        return n;
    };
    while (input.pos < source.size()) {
        auto token = input.get<std::uint8_t>();
        size_t literal = inverse ? ((token & 3) | ((token & 0x30) >> 2)) : token >> 4;
        size_t match = inverse ? (((token >> 2) & 3) | ((token & 0xc0) >> 4)) : token & 15;
        literal = extend(literal);
        require(literal <= expected - out.size(), "LZ4 literal exceeds output");
        auto bytes = input.take(literal);
        out.insert(out.end(), bytes.begin(), bytes.end());
        if (input.pos == source.size())
            break;
        input.big = inverse;
        const auto distance = input.get<std::uint16_t>();
        require(distance && distance <= out.size(), "Invalid LZ4 match offset");
        match = extend(match);
        require(match <= expected - out.size() && 4 <= expected - out.size() - match,
                "LZ4 match exceeds output");
        match += 4;
        for (size_t i = 0; i < match; ++i)
            out.push_back(out[out.size() - distance]);
    }
    require(out.size() == expected, "LZ4 decoded size mismatch");
    return out;
}
} // namespace endfield_map::assets
