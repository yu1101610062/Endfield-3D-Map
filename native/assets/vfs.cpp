// Endfield VFS compatibility port of the MIT EndfieldStudio source vendored in
// third_party/EndfieldStudio. Attribution and original license remain there.
#include "archive.hpp"
#include "format_parameters.hpp"

namespace endfield_map::assets {
namespace {
std::uint32_t cat16(unsigned high, unsigned low) {
    return (high & 65535) << 16 | (low & 65535);
}
std::uint64_t cat32(std::uint32_t high, std::uint32_t low) {
    return std::uint64_t(high) << 32 | low;
}
std::uint32_t unpack_size(unsigned a, unsigned b) {
    return std::rotr(cat16(a ^ b ^ 0xa121, b), 18) ^ 0xf74324ee;
}
std::uint32_t byte_swap(std::uint32_t x) {
    return (x >> 24) | ((x >> 8) & 0xff00) | ((x << 8) & 0xff0000) | (x << 24);
}
struct Cipher {
    std::array<std::uint8_t, 176> key{};
    Cipher() {
        std::copy(parameters::VFSAESKey.begin(), parameters::VFSAESKey.end(), key.begin());
        std::uint8_t rc = 1;
        for (size_t pos = 16; pos < key.size(); pos += 4) {
            std::array<std::uint8_t, 4> w;
            std::copy_n(key.begin() + pos - 4, 4, w.begin());
            if (pos % 16 == 0) {
                std::rotate(w.begin(), w.begin() + 1, w.end());
                for (auto &b : w)
                    b = parameters::VFSAESSBox[b];
                w[0] ^= rc;
                rc = xtime(rc);
            }
            for (size_t i = 0; i < 4; ++i)
                key[pos + i] = w[i] ^ key[pos - 16 + i];
        }
    }
    static std::uint8_t xtime(std::uint8_t x) {
        return static_cast<std::uint8_t>((x << 1) ^ ((x & 128) ? 0x1b : 0));
    }
    std::array<std::uint8_t, 16> block(std::array<std::uint8_t, 16> s) const {
        for (int i = 0; i < 16; ++i)
            s[i] ^= key[i];
        for (int round = 1; round <= 10; ++round) {
            for (auto &b : s)
                b = parameters::VFSAESSBox[b];
            auto old = s;
            for (int col = 0; col < 4; ++col)
                for (int row = 0; row < 4; ++row)
                    s[col * 4 + row] = old[((col + row) % 4) * 4 + row];
            if (round < 10)
                for (int col = 0; col < 4; ++col) {
                    auto *a = s.data() + col * 4;
                    auto t = a[0] ^ a[1] ^ a[2] ^ a[3];
                    auto u = a[0];
                    a[0] ^= t ^ xtime(a[0] ^ a[1]);
                    a[1] ^= t ^ xtime(a[1] ^ a[2]);
                    a[2] ^= t ^ xtime(a[2] ^ a[3]);
                    a[3] ^= t ^ xtime(a[3] ^ u);
                }
            for (int i = 0; i < 16; ++i)
                s[i] ^= key[round * 16 + i];
        }
        return s;
    }
    void decrypt(std::span<std::uint8_t> bytes) const {
        auto iv = parameters::VFSAESIV;
        for (size_t pos = 0; pos < bytes.size(); pos += 16) {
            auto stream = block(iv);
            for (size_t i = 0; i < std::min(size_t(16), bytes.size() - pos); ++i)
                bytes[pos + i] ^= stream[i];
            for (int i = 0; i < 16; ++i) {
                auto b = static_cast<std::uint8_t>(stream[i] ^ (31 * i) ^
                                                   (0xf19ab7752cdd0196ULL >> ((i * 8) & 0x38)));
                iv[i] = parameters::VFSAESSBox[std::rotl(b, 3)];
            }
        }
    }
    void sparse(Bytes &bytes) const {
        if (bytes.size() <= 256) {
            decrypt(bytes);
            return;
        }
        auto blocks = bytes.size() / 16;
        auto step = blocks > 256 ? 1 : 256 / blocks;
        std::array<std::uint8_t, 256> sample{};
        for (size_t i = 0; i < std::min(blocks, size_t(256)); ++i)
            std::copy_n(bytes.begin() + i * 16, step, sample.begin() + i * step);
        decrypt(sample);
        for (size_t i = 0; i < std::min(blocks, size_t(256)); ++i)
            std::copy_n(sample.begin() + i * step, step, bytes.begin() + i * 16);
    }
};
struct Block {
    size_t raw, compressed;
    unsigned flags;
};
struct Node {
    size_t offset, size;
    std::string name;
};
} // namespace
BundleFiles unpack_vfs(View source) {
    Cursor r(source, true);
    auto a = r.get<std::uint32_t>(), b = r.get<std::uint32_t>();
    require(b == (((4 * (a ^ 0x4a92f0cd)) & 0xffff0000) ^ std::rotr(a ^ 0x4a92f0cd, 14) ^ 0xd8b1e637),
            "Unsupported VFS header");
    auto c2 = r.get<std::uint16_t>();
    auto f2 = r.get<std::uint32_t>();
    auto enc = r.get<std::uint32_t>() ^ f2;
    auto s2 = r.get<std::uint32_t>();
    auto f1 = r.get<std::uint32_t>();
    auto u1 = r.get<std::uint16_t>();
    r.skip(4);
    auto u2 = r.get<std::uint16_t>();
    auto s1 = r.get<std::uint32_t>();
    auto c1 = r.get<std::uint16_t>();
    r.skip(1);
    auto compressed = checked_size(unpack_size(c1, c2), 64 * 1024 * 1024),
         raw = checked_size(unpack_size(u1, u2), 64 * 1024 * 1024);
    auto declared = std::uint32_t(std::rotr(cat32(s1 ^ s2 ^ 0xdad76848, s2), 18) ^ 0xa4f1a11747816520ULL);
    auto flags = f1 ^ f2 ^ 0xa7f49310;
    size_t header = enc >= 7 ? 48 : 40;
    require(!(flags & 128) || declared >= compressed, "Invalid VFS trailing metadata");
    size_t info_offset = (flags & 128) ? declared - compressed : header;
    auto part = slice(source, info_offset, compressed);
    Bytes metadata(part.begin(), part.end());
    static const Cipher cipher;
    if (flags & 63) {
        cipher.sparse(metadata);
        metadata = lz4_decode(metadata, raw);
    }
    Cursor info(metadata, true);
    auto encoded = info.get<std::uint32_t>() ^ byte_swap(0x8a7bf723);
    size_t count =
        checked_size(std::rotr(cat16((encoded & 65535) ^ (encoded >> 16), encoded), 18) ^ 0x91ce0a4f, 10000);
    std::vector<Block> blocks;
    size_t total = 0, packed = 0, largest = 0;
    for (size_t i = 0; i < count; ++i) {
        auto x = info.get<std::uint16_t>(), y = info.get<std::uint16_t>(), z = info.get<std::uint16_t>();
        auto ef = info.get<std::uint16_t>() ^ 0x9cd6;
        auto w = info.get<std::uint16_t>();
        auto fl = std::uint16_t(((ef & 255) ^ (ef >> 8)) << 8 | (ef & 255));
        fl = static_cast<std::uint16_t>(z ^ std::rotl(fl, 14) ^ 0x523f);
        require(!(fl & 128), "Unreadable protected navigation block");
        require(fl == 0 || fl == 5, "Unsupported VFS block codec");
        Block block{checked_size(unpack_size(x, z)), checked_size(unpack_size(y, w)), fl};
        require(fl || block.raw == block.compressed, "VFS plain block size mismatch");
        total = checked_size(total + block.raw);
        packed = checked_size(packed + block.compressed);
        largest = std::max(largest, block.raw + block.compressed);
        blocks.push_back(block);
    }
    encoded = info.get<std::uint32_t>() ^ byte_swap(0x5de50a6b);
    count =
        checked_size(std::rotr(cat16((encoded & 65535) ^ (encoded >> 16), encoded), 18) ^ 0xe4c1d9f2, 10000);
    std::vector<Node> nodes;
    size_t node_bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        info.get<std::uint32_t>();
        auto x = info.get<std::uint32_t>(), y = info.get<std::uint32_t>(), z = info.get<std::uint32_t>();
        auto name = info.cstr(64);
        for (size_t n = 0; n < name.size(); ++n)
            name[n] ^= static_cast<char>(n ^ 0x97);
        auto w = info.get<std::uint32_t>();
        auto offset = checked_size(std::rotl(cat32(z ^ y ^ 0xdad76848, y), 14) ^ 0xa4f1a11747816520ULL);
        auto size = checked_size(std::rotl(cat32(x ^ w ^ 0xdad76848, w), 14) ^ 0xa4f1a11747816520ULL);
        require(offset <= total && size <= total - offset, "VFS entry outside data");
        node_bytes = checked_size(node_bytes + size);
        // Names are logical identifiers only; never used as extraction paths.
        nodes.push_back({offset, size, std::move(name)});
    }
    checked_size(total + node_bytes + largest);
    size_t start = header;
    if (!(flags & 128))
        start += (flags & 512) ? (compressed + 15) & ~size_t(15) : compressed;
    size_t end = (flags & 128) ? info_offset : source.size();
    require(start <= end && packed <= end - start, "VFS data is truncated");
    Bytes result;
    result.reserve(total);
    for (auto block : blocks) {
        auto data = slice(source, start, block.compressed);
        start += block.compressed;
        Bytes bytes(data.begin(), data.end());
        if (block.flags == 5) {
            cipher.sparse(bytes);
            bytes = lz4_decode(bytes, block.raw, true);
        }
        result.insert(result.end(), bytes.begin(), bytes.end());
    }
    BundleFiles files;
    for (auto &node : nodes) {
        auto bytes = slice(result, node.offset, node.size);
        require(files.emplace(node.name, Bytes(bytes.begin(), bytes.end())).second, "Duplicate VFS entry");
    }
    return files;
}
} // namespace endfield_map::assets
