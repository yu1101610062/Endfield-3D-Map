#include "scene.hpp"
#include <cmath>

namespace endfield_map::assets {
Image Installation::patch(const Scene &scene, int tier, std::array<int, 4> box, unsigned atlas,
                          const Cancel &cancel) {
    require(atlas > 0 && atlas <= 16384 && box[2] > box[0] && box[3] > box[1],
            "Invalid floor patch rectangle");
    Image out{unsigned(box[2] - box[0]), unsigned(box[3] - box[1]),
              Bytes(checked_size(std::uint64_t(box[2] - box[0]) * (box[3] - box[1]) * 4))};
    auto rects = plan_rectangles(scene.config, tier);
    auto &b = scene.config.at("basic");
    auto lo = b.at("worldRectLeftBottom"), hi = b.at("worldRectRightTop");
    double sx = atlas / (hi["x"].get<double>() - lo["x"].get<double>()),
           sy = atlas / (hi["y"].get<double>() - lo["y"].get<double>());
    require(std::isfinite(sx) && std::isfinite(sy) && sx > 0 && sy > 0, "Invalid patch map extent");
    std::map<std::string, std::string> mapping;
    for (auto &[path, bundle] : scene_artwork.at(scene.id))
        mapping[std::filesystem::path(path).stem().string()] = bundle;
    for (auto &[name, rect] : rects.items()) {
        auto a = rect.at("worldLeftBottom"), z = rect.at("worldRightTop");
        int x0 = int(std::nearbyint((a["x"].get<double>() - lo["x"].get<double>()) * sx)),
            y0 = int(std::nearbyint((hi["y"].get<double>() - z["y"].get<double>()) * sy));
        int x1 = int(std::nearbyint((z["x"].get<double>() - lo["x"].get<double>()) * sx)),
            y1 = int(std::nearbyint((hi["y"].get<double>() - a["y"].get<double>()) * sy));
        int left = std::max(x0, box[0]), top = std::max(y0, box[1]), right = std::min(x1, box[2]),
            bottom = std::min(y1, box[3]);
        if (left >= right || top >= bottom)
            continue;
        cancellation(cancel);
        auto image = decode_texture(unpack_vfs(files.at(mapping.at(name)).read()), name);
        // Area filter only the intersecting destination pixels. Neither a whole
        // floor atlas nor a full game screenshot is allocated for recognition.
        const double dx = double(image.width) / (x1 - x0), dy = double(image.height) / (y1 - y0);
        for (int y = top; y < bottom; ++y) {
            cancellation(cancel);
            double ya = (y - y0) * dy, yb = (y + 1 - y0) * dy;
            for (int x = left; x < right; ++x) {
                double xa = (x - x0) * dx, xb = (x + 1 - x0) * dx;
                std::array<double, 4> sum{};
                double total = 0;
                for (int iy = int(std::floor(ya)); iy < int(std::ceil(yb)); ++iy)
                    for (int ix = int(std::floor(xa)); ix < int(std::ceil(xb)); ++ix) {
                        if (ix < 0 || iy < 0 || ix >= int(image.width) || iy >= int(image.height))
                            continue;
                        auto weight = std::max(0., std::min(xb, double(ix + 1)) - std::max(xa, double(ix))) *
                                      std::max(0., std::min(yb, double(iy + 1)) - std::max(ya, double(iy)));
                        total += weight;
                        for (int c = 0; c < 4; ++c)
                            sum[c] += image.rgba[(size_t(iy) * image.width + ix) * 4 + c] * weight;
                    }
                if (total > 0)
                    for (int c = 0; c < 4; ++c)
                        out.rgba[(size_t(y - box[1]) * out.width + x - box[0]) * 4 + c] =
                            std::uint8_t(std::clamp(std::nearbyint(sum[c] / total), 0., 255.));
            }
        }
    }
    return out;
}
} // namespace endfield_map::assets
