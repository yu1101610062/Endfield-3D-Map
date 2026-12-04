#include "archive.hpp"
#include "format_parameters.hpp"
#include <set>

namespace endfield_map::assets {
Bytes chacha20(View source, std::span<const std::uint8_t, 32> key, std::span<const std::uint8_t, 12> nonce,
               std::uint32_t counter) {
    std::array<std::uint32_t, 16> state{0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
    std::memcpy(state.data() + 4, key.data(), 32);
    state[12] = counter;
    std::memcpy(state.data() + 13, nonce.data(), 12);
    Bytes out(source.size());
    for (size_t at = 0; at < source.size(); at += 64) {
        auto x = state;
        auto quarter = [&](int a, int b, int c, int d) {
            x[a] += x[b];
            x[d] = std::rotl(x[d] ^ x[a], 16);
            x[c] += x[d];
            x[b] = std::rotl(x[b] ^ x[c], 12);
            x[a] += x[b];
            x[d] = std::rotl(x[d] ^ x[a], 8);
            x[c] += x[d];
            x[b] = std::rotl(x[b] ^ x[c], 7);
        };
        for (int round = 0; round < 10; ++round) {
            quarter(0, 4, 8, 12);
            quarter(1, 5, 9, 13);
            quarter(2, 6, 10, 14);
            quarter(3, 7, 11, 15);
            quarter(0, 5, 10, 15);
            quarter(1, 6, 11, 12);
            quarter(2, 7, 8, 13);
            quarter(3, 4, 9, 14);
        }
        for (int i = 0; i < 16; ++i)
            x[i] += state[i];
        const auto *block = reinterpret_cast<const std::uint8_t *>(x.data());
        for (size_t i = 0; i < std::min(size_t(64), source.size() - at); ++i)
            out[at + i] = source[at + i] ^ block[i];
        require(++state[12] != 0 || source.size() - at <= 64, "ChaCha counter exhausted");
    }
    return out;
}
Bytes FileEntry::read(size_t limit) const {
    auto bytes = read_range(chunk, offset, length, limit);
    if (!iv)
        return bytes;
    std::array<std::uint8_t, 12> nonce{};
    nonce[0] = 3;
    std::memcpy(nonce.data() + 4, &*iv, 8);
    return chacha20(bytes, parameters::catalog_key, nonce);
}
std::map<std::string, std::filesystem::path> catalog_paths(const std::filesystem::path &data) {
    std::map<std::string, std::filesystem::path> out;
    for (auto scope : {L"StreamingAssets", L"Persistent"}) {
        auto root = data / scope / L"VFS";
        if (!std::filesystem::is_directory(root))
            continue;
        for (auto &group : std::filesystem::directory_iterator(root))
            if (group.is_directory())
                for (auto &file : std::filesystem::directory_iterator(group.path()))
                    if (file.path().extension() == L".blc")
                        out[utf8(file.path().stem())] = file.path();
    }
    return out;
}
Catalog read_catalog(const std::filesystem::path &data, const std::filesystem::path &index,
                     const std::function<bool(const std::string &)> &select) {
    auto raw = read_file(index);
    require(raw.size() >= 20, "Truncated BLC index");
    std::array<std::uint8_t, 12> nonce;
    std::copy_n(raw.begin(), 12, nonce.begin());
    auto bytes = chacha20(View(raw).subspan(12), parameters::catalog_key, nonce);
    require(bytes.size() >= 8, "Truncated BLC content");
    Cursor crc(View(bytes).last(4));
    require(crc32(View(bytes).first(bytes.size() - 4)) == crc.get<std::uint32_t>(), "BLC CRC mismatch");
    Cursor r(View(bytes).first(bytes.size() - 4));
    Catalog out;
    auto raw_ver = r.get<std::int32_t>();
    auto code_ver = raw_ver < 11 ? raw_ver : 3;
    out.version = raw_ver < 11 ? r.get<std::uint32_t>() : static_cast<std::uint32_t>(raw_ver);
    const size_t tag = code_ver <= 3 ? 0 : (code_ver >= 5 ? 8 : 4);
    auto name_length = r.get<std::uint16_t>();
    r.skip(name_length + 8 + 4 + 8 + 1);
    auto chunks = checked_size(r.get<std::uint32_t>(), 1000000);
    for (size_t i = 0; i < chunks; ++i) {
        auto id = r.take(16);
        std::string filename;
        for (auto b : id) {
            filename += "0123456789ABCDEF"[b >> 4];
            filename += "0123456789ABCDEF"[b & 15];
        }
        filename += ".chk";
        r.skip(16 + 8 + 1 + tag);
        auto files = checked_size(r.get<std::uint32_t>(), 1000000);
        auto chunk = data / L"Persistent" / L"VFS" / index.stem() / filename;
        if (!std::filesystem::is_regular_file(chunk))
            chunk = data / L"StreamingAssets" / L"VFS" / index.stem() / filename;
        for (size_t j = 0; j < files; ++j) {
            auto length = r.get<std::uint16_t>();
            auto name = r.text(length);
            std::replace(name.begin(), name.end(), '\\', '/');
            r.skip(8 + 16 + 16);
            FileEntry entry{chunk, r.get<std::uint64_t>(), r.get<std::uint64_t>(), {}};
            r.skip(1);
            if (r.get<std::uint8_t>())
                entry.iv = r.get<std::uint64_t>();
            r.skip(tag);
            if (select(name))
                require(out.files.emplace(std::move(name), std::move(entry)).second, "Duplicate BLC file");
        }
    }
    return out;
}

namespace {
struct Field {
    std::string name;
    int type = 0, t2 = -1, t3 = -1, hash = 0, hash2 = 0;
};
class Spark {
    Cursor r;
    std::map<int, std::vector<Field>> beans;
    std::map<int, std::map<int, std::string>> enums;
    size_t remaining = 2000000;
    void spend() {
        require(remaining > 0, "Spark object budget exceeded");
        --remaining;
    }
    size_t count() {
        return checked_size(r.get<std::uint32_t>(), 1000000);
    }
    int hash() {
        r.align();
        return r.get<std::int32_t>();
    }
    std::string offset_string() {
        auto off = r.get<std::int32_t>();
        if (off == -1)
            return {};
        auto saved = r.pos;
        r.seek(static_cast<size_t>(off));
        auto value = r.cstr();
        r.seek(saved);
        return value;
    }
    Json scalar(int type, int h, int depth) {
        require(depth < 64, "Spark nesting too deep");
        spend();
        switch (type) {
        case 0:
            return r.get<std::uint8_t>() != 0;
        case 1:
            return r.get<std::uint8_t>();
        case 2:
        case 6:
            return r.get<std::int32_t>();
        case 3:
            r.align(8);
            return r.get<std::int64_t>();
        case 4:
            return r.get<float>();
        case 5:
            r.align(8);
            return r.get<double>();
        case 7:
            return offset_string();
        case 8: {
            auto off = r.get<std::int32_t>();
            if (off == -1)
                return nullptr;
            auto saved = r.pos;
            r.seek(static_cast<size_t>(off));
            auto value = bean(h, depth + 1);
            r.seek(saved);
            return value;
        }
        default:
            throw std::runtime_error("Unsupported Spark scalar");
        }
    }
    Json map(int kt, int vt, int h, int depth) {
        require(depth < 64, "Spark nesting too deep");
        const auto n = count();
        r.skip(n * 8);
        Json out = Json::object();
        for (size_t i = 0; i < n; ++i) {
            auto k = scalar(kt, 0, depth + 1);
            std::string key = kt == 7 ? k.get<std::string>() : k.dump();
            auto value = scalar(vt, h, depth + 1);
            if (vt == 6) {
                int v = value.get<int>();
                auto &e = enums.at(h);
                value = e.contains(v) ? Json(e.at(v)) : Json(std::to_string(v));
            }
            if (vt == 0)
                r.align();
            require(!out.contains(key), "Duplicate Spark map key");
            out[std::move(key)] = std::move(value);
        }
        return out;
    }
    Json bean(int h, int depth) {
        require(depth < 64, "Spark nesting too deep");
        spend();
        auto &fields = beans.at(h);
        Json out = Json::object();
        for (size_t i = 0; i < fields.size(); ++i) {
            auto &f = fields[i];
            Json value;
            if (f.type == 9 || f.type == 10) {
                auto offset = r.get<std::int32_t>();
                auto saved = r.pos;
                if (offset != -1) {
                    r.seek(static_cast<size_t>(offset));
                    if (f.type == 9) {
                        auto n = count();
                        value = Json::array();
                        for (size_t j = 0; j < n; ++j)
                            value.push_back(scalar(f.t2, f.hash, depth + 1));
                    } else
                        value = map(f.t2, f.t3, f.hash2, depth + 1);
                    r.seek(saved);
                }
            } else
                value = scalar(f.type, f.hash, depth + 1);
            if (f.type == 0 && i + 1 < fields.size() && fields[i + 1].type != 0)
                r.align();
            out[f.name] = std::move(value);
        }
        return out;
    }

  public:
    explicit Spark(View data) : r(data) {}
    std::pair<std::string, Json> run() {
        auto types = r.get<std::uint32_t>(), root = r.get<std::uint32_t>(), data = r.get<std::uint32_t>();
        r.seek(types);
        const auto n = count();
        for (size_t i = 0; i < n; ++i) {
            auto type = r.get<std::uint8_t>();
            r.align();
            int h = r.get<std::int32_t>();
            r.cstr();
            r.align();
            auto members = count();
            if (type == 6) {
                auto &e = enums[h];
                for (size_t j = 0; j < members; ++j) {
                    auto name = r.cstr();
                    r.align();
                    auto id = r.get<int>();
                    e[id] = std::move(name);
                }
            } else if (type == 8) {
                auto &b = beans[h];
                for (size_t j = 0; j < members; ++j) {
                    Field f;
                    f.name = r.cstr();
                    f.type = r.get<std::uint8_t>();
                    if (f.type == 6 || f.type == 8)
                        f.hash = hash();
                    else if (f.type == 9) {
                        f.t2 = r.get<std::uint8_t>();
                        if (f.t2 == 6 || f.t2 == 8)
                            f.hash = hash();
                    } else if (f.type == 10) {
                        f.t2 = r.get<std::uint8_t>();
                        f.t3 = r.get<std::uint8_t>();
                        if (f.t2 == 6 || f.t2 == 8)
                            f.hash = hash();
                        if (f.t3 == 6 || f.t3 == 8)
                            f.hash2 = hash();
                    }
                    b.push_back(std::move(f));
                }
            } else
                throw std::runtime_error("Unsupported Spark definition");
        }
        r.seek(root);
        int type = r.get<std::uint8_t>();
        auto name = r.cstr();
        int h = 0, kt = 0, vt = 0, h2 = 0;
        if (type == 6 || type == 8)
            h = hash();
        if (type == 10) {
            kt = r.get<std::uint8_t>();
            vt = r.get<std::uint8_t>();
            if (kt == 6 || kt == 8)
                h = hash();
            if (vt == 6 || vt == 8)
                h2 = hash();
        }
        r.seek(data);
        if (type == 8)
            return {name, bean(h, 0)};
        if (type == 10)
            return {name, map(kt, vt, h2, 0)};
        throw std::runtime_error("Unsupported Spark root");
    }
};
} // namespace
std::pair<std::string, Json> parse_spark(View bytes) {
    return Spark(bytes).run();
}
} // namespace endfield_map::assets
