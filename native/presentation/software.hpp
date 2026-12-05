#pragma once
#include "ui.hpp"

namespace endfield_map::presentation {
// A top-down, premultiplied BGRA DIB shared by the rasterizer and the desktop.
class Surface {
    HDC dc_ = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    unsigned *pixels_ = nullptr;
    int w = 0, h = 0;

  public:
    Surface();
    ~Surface();
    Surface(const Surface &) = delete;
    Surface &operator=(const Surface &) = delete;
    void resize(int width, int height);
    int width() const {
        return w;
    }
    int height() const {
        return h;
    }
    HDC dc() const {
        return dc_;
    }
    unsigned *pixels() const {
        return pixels_;
    }
};

class Software {
    struct Cluster {
        Point center, half;
        unsigned first, end;
    };
    struct Layer {
        std::vector<unsigned> pixels;
        std::array<float, 16> matrix{};
        RECT clip{};
        bool valid = false;
        std::shared_ptr<const auto_camera::FloorPatch> floor_patch;
    };
    std::array<Layer, 4> layers;
    Surface color;
    std::vector<float> depth;
    std::array<std::vector<Cluster>, 3> groups;
    std::array<std::vector<assets::Vertex>, 3> spatial;
    std::weak_ptr<const assets::RenderMesh> indexed;
    std::weak_ptr<const PlanData> last_plan;
    std::vector<unsigned char> previous, current;
    void index(const assets::RenderMesh &);
    void map(const DrawPass &, RECT clip);

  public:
    // Returns false when the previous DIB still represents this entire frame.
    bool render(const Frame &);
    const Surface &surface() const {
        return color;
    }
};
} // namespace endfield_map::presentation
