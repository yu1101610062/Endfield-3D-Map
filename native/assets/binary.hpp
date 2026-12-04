#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace endfield_map::assets {
using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;
using Json = nlohmann::json;
inline constexpr size_t allocation_limit = 128u * 1024 * 1024;
inline void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
inline size_t checked_size(std::uint64_t value, size_t limit = allocation_limit) {
    require(value <= limit, "Resource exceeds allocation budget");
    return static_cast<size_t>(value);
}
inline View slice(View data, size_t offset, size_t length) {
    require(offset <= data.size() && length <= data.size() - offset, "Resource range is out of bounds");
    return data.subspan(offset, length);
}
class Cursor {
  public:
    View data;
    size_t pos = 0;
    bool big = false;
    explicit Cursor(View bytes, bool big_endian = false) : data(bytes), big(big_endian) {}
    void seek(size_t value) {
        require(value <= data.size(), "Invalid resource offset");
        pos = value;
    }
    View take(size_t count) {
        auto value = slice(data, pos, count);
        pos += count;
        return value;
    }
    void skip(size_t count) {
        take(count);
    }
    void align(size_t value = 4) {
        require(value && (value & (value - 1)) == 0, "Invalid alignment");
        const auto padding = (value - pos % value) % value;
        skip(padding);
    }
    template <class T> T get() {
        static_assert(std::is_arithmetic_v<T>);
        std::array<std::uint8_t, sizeof(T)> bytes{};
        auto value = take(sizeof(T));
        std::copy(value.begin(), value.end(), bytes.begin());
        if (big && sizeof(T) > 1)
            std::reverse(bytes.begin(), bytes.end());
        return std::bit_cast<T>(bytes);
    }
    std::string text(size_t count) {
        auto b = take(count);
        return {reinterpret_cast<const char *>(b.data()), b.size()};
    }
    std::string cstr(size_t maximum = 1024 * 1024) {
        const auto start = pos;
        while (pos < data.size() && pos - start <= maximum) {
            if (!data[pos++])
                return std::string(reinterpret_cast<const char *>(data.data() + start), pos - start - 1);
        }
        throw std::runtime_error("Unterminated resource string");
    }
    std::string string32() {
        auto s = text(checked_size(get<std::uint32_t>(), 16 * 1024 * 1024));
        align();
        return s;
    }
};
Bytes read_file(const std::filesystem::path &, size_t limit = allocation_limit);
Bytes read_range(const std::filesystem::path &, std::uint64_t offset, std::uint64_t length, size_t limit = allocation_limit);
void write_file(const std::filesystem::path &, View);
std::string utf8(const std::filesystem::path &);
std::string utf16(View);
std::uint32_t crc32(View);
Bytes brotli_decode(View, size_t limit = allocation_limit);
Bytes lz4_decode(View, size_t expected, bool inverse = false);
} // namespace endfield_map::assets
