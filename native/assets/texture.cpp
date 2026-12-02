#include "scene.hpp"
#include "bcn.h"
#include "astc.h"
#include "etc.h"
#include <cmath>

namespace endfield_map::assets {
Image decode_texture(const BundleFiles &files, const std::string &name) {
    auto textures = bundle_objects(files, 28);
    if (textures.size() > 1) {
        Json matching = Json::array();
        for (auto &t : textures)
            if (t.value("m_Name", "") == name)
                matching.push_back(std::move(t));
        textures = std::move(matching);
    }
    require(textures.size() == 1, "Expected one installed map texture");
    const auto &t = textures[0];
    auto width = t.at("m_Width").get<int>(), height = t.at("m_Height").get<int>();
    require(width > 0 && height > 0 && width <= 16384 && height <= 16384, "Invalid texture dimensions");
    const auto pixels = checked_size(std::uint64_t(width) * height, allocation_limit / 4);
    Image out{unsigned(width), unsigned(height), Bytes(pixels * 4)};
    View src;
    if (t.at("m_StreamData").value("size", 0u)) {
        auto &stream = t.at("m_StreamData");
        std::string path = stream.at("path");
        path = path.substr(path.find_last_of('/') + 1);
        auto it = files.find(path);
        require(it != files.end(), "Texture stream not found in its bundle");
        src = slice(it->second, stream.at("offset").get<size_t>(), stream.at("size").get<size_t>());
    } else {
        require(t.at("image data").is_binary(), "Invalid embedded texture data");
        src = t.at("image data").get_binary();
    }
    const int fmt = t.at("m_TextureFormat");
    bool bgra = true;
    int success = 0;
    auto *dest = reinterpret_cast<std::uint32_t *>(out.rgba.data());
    auto blocks = [&](unsigned bw, unsigned bh, unsigned bytes) {
        require(src.size() >= size_t((width + bw - 1) / bw) * ((height + bh - 1) / bh) * bytes,
                "Truncated texture blocks");
    };
    switch (fmt) {
    case 4:
    case 14: // Unity RGBA32 / BGRA32
        require(src.size() >= pixels * 4, "Truncated texture pixels");
        std::copy_n(src.begin(), pixels * 4, out.rgba.begin());
        bgra = fmt == 14;
        success = 1;
        break;
    case 3:
        require(src.size() >= pixels * 3, "Truncated RGB pixels");
        for (size_t i = 0; i < pixels; ++i) {
            std::copy_n(src.begin() + i * 3, 3, out.rgba.begin() + i * 4);
            out.rgba[i * 4 + 3] = 255;
        }
        bgra = false;
        success = 1;
        break;
    case 1:
        require(src.size() >= pixels, "Truncated alpha texture");
        for (size_t i = 0; i < pixels; ++i) {
            out.rgba[i * 4] = out.rgba[i * 4 + 1] = out.rgba[i * 4 + 2] = 255;
            out.rgba[i * 4 + 3] = src[i];
        }
        bgra = false;
        success = 1;
        break;
    case 10:
        blocks(4, 4, 8);
        success = decode_bc1(src.data(), width, height, dest);
        break;
    case 12:
        blocks(4, 4, 16);
        success = decode_bc3(src.data(), width, height, dest);
        break;
    case 24:
        blocks(4, 4, 16);
        success = decode_bc6(src.data(), width, height, dest);
        break;
    case 25:
        blocks(4, 4, 16);
        success = decode_bc7(src.data(), width, height, dest);
        break;
    case 26:
        blocks(4, 4, 8);
        success = decode_bc4(src.data(), width, height, dest);
        break;
    case 27:
        blocks(4, 4, 16);
        success = decode_bc5(src.data(), width, height, dest);
        break;
    case 34:
        blocks(4, 4, 8);
        success = decode_etc1(src.data(), width, height, dest);
        break;
    case 45:
        blocks(4, 4, 8);
        success = decode_etc2(src.data(), width, height, dest);
        break;
    case 47:
        blocks(4, 4, 16);
        success = decode_etc2a8(src.data(), width, height, dest);
        break;
    default:
        if (fmt >= 48 && fmt <= 59) {
            constexpr unsigned block[] = {4, 5, 6, 8, 10, 12};
            auto b = block[(fmt - 48) % 6];
            blocks(b, b, 16);
            success = decode_astc(src.data(), width, height, b, b, dest);
        } else
            throw std::runtime_error("Unsupported installed map texture format " + std::to_string(fmt));
    }
    require(success != 0, "Map texture decoding failed");
    if (bgra)
        for (size_t i = 0; i < pixels; ++i)
            std::swap(out.rgba[i * 4], out.rgba[i * 4 + 2]);
    // Unity's first row is the bottom row. All consumers use top-left RGBA.
    for (unsigned y = 0; y < out.height / 2; ++y)
        std::swap_ranges(out.rgba.begin() + size_t(y) * width * 4,
                         out.rgba.begin() + size_t(y + 1) * width * 4,
                         out.rgba.begin() + size_t(out.height - y - 1) * width * 4);
    return out;
}
} // namespace endfield_map::assets
