#pragma once
#include "binary.hpp"
#include <functional>
#include <map>
#include <optional>

namespace endfield_map::assets {
// Game archive compatibility, not a general-purpose cryptography API.
Bytes chacha20(View source, std::span<const std::uint8_t, 32> key, std::span<const std::uint8_t, 12> nonce,
               std::uint32_t counter = 1);
struct FileEntry {
    std::filesystem::path chunk;
    std::uint64_t offset = 0, length = 0;
    std::optional<std::uint64_t> iv;
    Bytes read(size_t limit = allocation_limit) const;
};
struct Catalog {
    std::uint32_t version = 0;
    std::map<std::string, FileEntry> files;
};
Catalog read_catalog(const std::filesystem::path &data_dir, const std::filesystem::path &index,
                     const std::function<bool(const std::string &)> &select);
std::map<std::string, std::filesystem::path> catalog_paths(const std::filesystem::path &data_dir);
std::pair<std::string, Json> parse_spark(View);
using BundleFiles = std::map<std::string, Bytes>;
BundleFiles unpack_vfs(View);
} // namespace endfield_map::assets
