#include "software.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace endfield_map::presentation {
Surface::Surface() : dc_(CreateCompatibleDC(nullptr)) {
    win32::check(dc_ != nullptr, "Create map memory DC");
}
Surface::~Surface() {
    if (previous)
        SelectObject(dc_, previous);
    if (bitmap)
        DeleteObject(bitmap);
    DeleteDC(dc_);
}
void Surface::resize(int width, int height) {
    if (w == width && h == height)
        return;
    if (width < 1 || height < 1 || width > 4096 || height > 4096)
        throw std::runtime_error("Invalid map surface size");
    BITMAPINFO info{};
    auto &bi = info.bmiHeader;
    bi.biSize = sizeof(bi);
    bi.biWidth = width;
    bi.biHeight = -height;
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;
    void *bits = nullptr;
    auto next = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    win32::check(next != nullptr, "Allocate map DIB");
    auto old = SelectObject(dc_, next);
    if (!old) {
        DeleteObject(next);
        throw std::runtime_error("Select map DIB");
    }
    if (!previous)
        previous = old;
    if (bitmap)
        DeleteObject(bitmap);
    bitmap = next;
    pixels_ = static_cast<unsigned *>(bits);
    w = width;
    h = height;
}

namespace {
// Multiply two channels in parallel. Inputs and output use little-endian BGRA.
unsigned scale_pair(unsigned c, unsigned a) {
    unsigned p = (c & 0x00ff00ffu) * a + 0x00800080u;
    return ((p + ((p >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
}
unsigned scale_color(unsigned c, unsigned a) {
    return scale_pair(c, a) | (scale_pair(c >> 8, a) << 8);
}
unsigned bgra(unsigned rgba) {
    return (rgba & 0xff00ff00u) | ((rgba & 255) << 16) | ((rgba >> 16) & 255);
}
unsigned premul(unsigned rgb, unsigned a) {
    return (a << 24) | scale_color(rgb & 0xffffffu, a);
}
void over(unsigned &dst, unsigned src) {
    dst = src + scale_color(dst, 255 - (src >> 24));
}
int edge(float v, int lo, int hi) {
    return int(std::ceil(std::clamp(v - .5f, float(lo), float(hi))));
}
struct V {
    float x, y, z, band;
};
// Half-open spans at pixel centers. Both UI and mesh triangles share the same
// edge convention, so a translucent quad never blends twice on its diagonal.
template <class F> void spans(V a, V b, V c, RECT clip, F draw) {
    if (a.y > b.y)
        std::swap(a, b);
    if (b.y > c.y)
        std::swap(b, c);
    if (a.y > b.y)
        std::swap(a, b);
    int top = edge(a.y, clip.top, clip.bottom), bottom = edge(c.y, clip.top, clip.bottom);
    if (top >= bottom)
        return;
    const float dx = (c.x - a.x) / (c.y - a.y);
    int middle = edge(b.y, top, bottom);
    auto half = [&](V u, V v, int start, int end) {
        if (start >= end)
            return;
        float step = (v.x - u.x) / (v.y - u.y);
        for (int y = start; y < end; ++y) {
            float l = a.x + (y + .5f - a.y) * dx, r = u.x + (y + .5f - u.y) * step;
            int x0 = edge(std::min(l, r), clip.left, clip.right);
            int x1 = edge(std::max(l, r), clip.left, clip.right);
            if (x0 < x1)
                draw(y, x0, x1);
        }
    };
    half(a, b, top, middle);
    half(b, c, middle, bottom);
}
// ImGui emits image and flat background rectangles as two indexed
// triangles. Walk those rows just once and reuse the horizontal lookup.
bool rectangle(Surface &dst, RECT clip, ImVec2 origin, const ImDrawVert *vertices, const ImDrawIdx *idx,
               const assets::Image *plan) {
    if (idx[0] != idx[3] || idx[2] != idx[4])
        return false;
    auto &a = vertices[idx[0]], &b = vertices[idx[1]], &c = vertices[idx[2]], &d = vertices[idx[5]];
    if (a.col != b.col || a.col != c.col || a.col != d.col || a.pos.x != d.pos.x || b.pos.x != c.pos.x ||
        a.pos.y != b.pos.y || c.pos.y != d.pos.y || a.pos.x >= c.pos.x || a.pos.y >= c.pos.y)
        return false;
    if (!plan && (a.uv.x != c.uv.x || a.uv.y != c.uv.y))
        return false;
    float x0 = a.pos.x - origin.x, y0 = a.pos.y - origin.y;
    int l = edge(x0, clip.left, clip.right), r = edge(c.pos.x - origin.x, clip.left, clip.right);
    int top = edge(y0, clip.top, clip.bottom), bottom = edge(c.pos.y - origin.y, clip.top, clip.bottom);
    unsigned alpha = a.col >> 24;
    if (!plan) {
        unsigned src = premul(bgra(a.col), alpha);
        for (int y = top; y < bottom; ++y) {
            auto *row = dst.pixels() + y * dst.width();
            if (alpha == 255)
                std::fill(row + l, row + r, src);
            else
                for (int x = l; x < r; ++x)
                    over(row[x], src);
        }
        return true;
    }
    float sx = plan->width / (c.pos.x - a.pos.x), sy = plan->height / (c.pos.y - a.pos.y);
    static thread_local int offsets[4096];
    for (int x = l; x < r; ++x)
        offsets[x] = 4 * std::clamp(int((x + .5f - x0) * sx), 0, int(plan->width) - 1);
    for (int y = top; y < bottom; ++y) {
        auto *row = dst.pixels() + y * dst.width();
        int source = std::clamp(int((y + .5f - y0) * sy), 0, int(plan->height) - 1);
        auto *pixels = plan->rgba.data() + size_t(source) * plan->width * 4;
        for (int x = l; x < r; ++x) {
            unsigned rgba;
            std::memcpy(&rgba, pixels + offsets[x], 4);
            if (rgba >> 24)
                over(row[x], premul(bgra(rgba), ((rgba >> 24) * alpha + 127) / 255));
        }
    }
    return true;
}
void ui_triangle(Surface &dst, RECT clip, ImVec2 origin, const ImDrawVert &va, const ImDrawVert &vb,
                 const ImDrawVert &vc, const ImTextureData *atlas, const assets::Image *plan) {
    auto vertex = [&](const ImDrawVert &v) { return V{v.pos.x - origin.x, v.pos.y - origin.y, 0, 0}; };
    V a = vertex(va), b = vertex(vb), c = vertex(vc);
    int stride = dst.width();
    unsigned rgb = bgra(va.col), alpha = va.col >> 24;
    bool flat = va.col == vb.col && va.col == vc.col;
    bool solid = va.uv.x == vb.uv.x && va.uv.x == vc.uv.x && va.uv.y == vb.uv.y && va.uv.y == vc.uv.y;
    if (flat && solid) {
        unsigned src = premul(rgb, alpha);
        spans(a, b, c, clip, [&](int y, int l, int r) {
            auto *row = dst.pixels() + y * stride;
            if (alpha == 255)
                std::fill(row + l, row + r, src);
            else
                for (int x = l; x < r; ++x)
                    over(row[x], src);
        });
        return;
    }
    float det = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (std::abs(det) < 1e-7f)
        return;
    auto gradient = [&](float p, float q, float r) {
        return ImVec2{((q - p) * (c.y - a.y) - (r - p) * (b.y - a.y)) / det,
                      ((r - p) * (b.x - a.x) - (q - p) * (c.x - a.x)) / det};
    };
    auto da = gradient(float(alpha), float(vb.col >> 24), float(vc.col >> 24));
    int w = plan ? int(plan->width) : atlas->Width, h = plan ? int(plan->height) : atlas->Height;
    auto du = gradient(va.uv.x * w, vb.uv.x * w, vc.uv.x * w),
         dv = gradient(va.uv.y * h, vb.uv.y * h, vc.uv.y * h);
    spans(a, b, c, clip, [&](int y, int l, int r) {
        auto *row = dst.pixels() + y * stride;
        float dx = l + .5f - a.x, dy = y + .5f - a.y;
        float u = va.uv.x * w + dx * du.x + dy * du.y, v = va.uv.y * h + dx * dv.x + dy * dv.y;
        float opacity = alpha + dx * da.x + dy * da.y;
        for (int x = l; x < r; ++x, u += du.x, v += dv.x, opacity += da.x) {
            unsigned coverage = flat ? alpha : unsigned(std::clamp(opacity, 0.f, 255.f));
            unsigned tint = rgb;
            if (!solid) {
                int pixel = std::clamp(int(v), 0, h - 1) * w + std::clamp(int(u), 0, w - 1);
                if (plan) {
                    unsigned c32;
                    std::memcpy(&c32, plan->rgba.data() + pixel * 4, 4);
                    tint = bgra(c32);
                    coverage = (coverage * (c32 >> 24) + 127) / 255;
                } else {
                    int bytes = atlas->BytesPerPixel;
                    coverage = (coverage * atlas->Pixels[(pixel + 1) * bytes - 1] + 127) / 255;
                }
            }
            if (coverage)
                over(row[x], premul(tint, coverage));
        }
    });
}
std::array<const std::vector<assets::Vertex> *, 3> streams(const assets::RenderMesh &m) {
    return {&m.triangles, &m.sides, &m.lines};
}
float radius(Point half, Point axis) {
    return half.x * std::abs(axis.x) + half.y * std::abs(axis.y) + half.z * std::abs(axis.z);
}
unsigned shade(unsigned rgba, float opacity, float distance) {
    unsigned color = bgra(rgba);
    if (distance >= 0) {
        float other = std::clamp((distance - 1.125f) / 3.375f, 0.f, 1.f);
        other *= other * (3 - 2 * other);
        float grey = .2126f * (rgba & 255) + .7152f * ((rgba >> 8) & 255) + .0722f * ((rgba >> 16) & 255);
        auto channel = [&](int shift) {
            return unsigned(std::lerp(float((color >> shift) & 255), grey, .12f * other) *
                            (1.f - .08f * other));
        };
        color = channel(0) | (channel(8) << 8) | (channel(16) << 16);
    }
    return premul(color, unsigned((rgba >> 24) * opacity));
}
} // namespace

void Software::index(const assets::RenderMesh &mesh) {
    auto data = streams(mesh);
    for (unsigned k = 0; k < data.size(); ++k) {
        // Asset order follows navigation ownership, so adjacent primitives
        // can be far apart. Bucket once by world cell, then cull whole cells
        // against each projected viewport, depth range and section slab.
        const auto &source = *data[k];
        auto &vertices = spatial[k];
        auto &out = groups[k];
        out.clear();
        vertices.resize(source.size());
        unsigned step = k == 2 ? 2 : 3;
        std::unordered_map<std::uint64_t, unsigned> cells;
        std::vector<unsigned> buckets;
        buckets.reserve(source.size() / step);
        auto cell = [](float x) {
            return std::uint64_t(int(std::floor(std::clamp(x, -1.e7f, 1.e7f) / 16))) & 0x1fffff;
        };
        for (unsigned i = 0; i < source.size(); i += step) {
            auto p = source[i].position;
            auto key = cell(p.x) | (cell(p.z) << 21) | (cell(p.y) << 42);
            auto [it, added] = cells.try_emplace(key, unsigned(out.size()));
            if (added)
                out.push_back({});
            out[it->second].end += step;
            buckets.push_back(it->second);
        }
        unsigned cursor = 0;
        for (auto &g : out) {
            auto count = g.end;
            g.first = g.end = cursor;
            cursor += count;
        }
        cursor = 0;
        for (auto bucket : buckets) {
            auto &g = out[bucket];
            std::copy_n(source.data() + cursor, step, vertices.data() + g.end);
            cursor += step;
            g.end += step;
        }
        for (auto &g : out) {
            auto i = g.first, end = g.end;
            auto lo = vertices[i].position, hi = lo;
            for (unsigned j = i + 1; j < end; ++j) {
                auto p = vertices[j].position;
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            g.center = mul(add(lo, hi), .5f);
            g.half = mul(sub(hi, lo), .5f);
        }
    }
}
void Software::map(const DrawPass &pass, RECT clip) {
    TimingScope measure(state().map_time[pass.mode]);
    const auto &v = pass.view;
    const auto &basis = v.basis;
    const float cx = v.rect.x + v.rect.w * .5f - pass.target.x,
                cy = v.rect.y + v.rect.h * .5f - pass.target.y;
    const float band = pass.mode == 2 ? 80.f : pass.mode == 3 ? v.height_band : FLT_MAX;
    const int stride = clip.right - clip.left, height = clip.bottom - clip.top;
    auto &layer = layers[pass.mode];
    const auto matrix = v.matrix(pass.target, pass.opacity, pass.mode);
    auto composite = [&]() {
        for (int y = 0; y < height; ++y) {
            auto *to = color.pixels() + (y + clip.top) * color.width() + clip.left;
            auto *from = layer.pixels.data() + y * stride;
            for (int x = 0; x < stride; ++x)
                if (from[x])
                    over(to[x], from[x]);
        }
    };
    if (layer.valid && layer.matrix == matrix && layer.floor_patch == pass.floor_patch && EqualRect(&layer.clip, &clip)) {
        composite();
        return;
    }
    layer.valid = true;
    layer.matrix = matrix;
    layer.floor_patch = pass.floor_patch;
    layer.clip = clip;
    layer.pixels.assign(size_t(stride) * height, 0u);
    depth.assign(size_t(stride) * height, -FLT_MAX);
    const int base = clip.top * stride + clip.left;
    auto project = [&](Point p) {
        Point d = sub(p, v.center);
        return V{cx + dot(d, basis.right) * v.scale, cy - dot(d, basis.up) * v.scale, dot(d, basis.forward),
                 pass.mode == 2 ? d.z : d.y};
    };
    auto plot = [&](int offset, float z, float delta, unsigned ink) {
        offset -= base;
        if (z >= depth[offset] && std::abs(z) <= v.depth * .5f && std::abs(delta) <= band) {
            depth[offset] = z;
            layer.pixels[offset] = ink;
        }
    };
    for (unsigned k = 0; k < spatial.size(); ++k) {
        if (k == 1 && pass.mode == 1)
            continue;
        const auto &vertices = spatial[k];
        for (const auto &g : groups[k]) {
            auto center = project(g.center);
            if (std::abs(center.x - cx) > v.rect.w * .5f + radius(g.half, basis.right) * v.scale ||
                std::abs(center.y - cy) > v.rect.h * .5f + radius(g.half, basis.up) * v.scale ||
                std::abs(center.z) > v.depth * .5f + radius(g.half, basis.forward) ||
                std::abs(center.band) > band + (pass.mode == 2 ? g.half.z : g.half.y))
                continue;
            for (unsigned i = g.first; i < g.end; i += k == 2 ? 2 : 3) {
                if (pass.mode == 2 && k == 0 && vertices[i].position.y == vertices[i + 1].position.y &&
                    vertices[i].position.y == vertices[i + 2].position.y)
                    continue;
                auto a = project(vertices[i].position), b = project(vertices[i + 1].position);
                auto c = k == 2 ? b : project(vertices[i + 2].position);
                if (std::max({a.x, b.x, c.x}) < clip.left || std::min({a.x, b.x, c.x}) >= clip.right ||
                    std::max({a.y, b.y, c.y}) < clip.top || std::min({a.y, b.y, c.y}) >= clip.bottom ||
                    std::min({a.band, b.band, c.band}) > band || std::max({a.band, b.band, c.band}) < -band)
                    continue;
                if (k != 2 && (edge(std::min({a.y, b.y, c.y}), clip.top, clip.bottom) ==
                               edge(std::max({a.y, b.y, c.y}), clip.top, clip.bottom)))
                    continue;
                float distance = v.main_floor ? std::abs(vertices[i].position.y - *v.main_floor) : -1.f;
                unsigned ink = shade(vertices[i].color, pass.opacity, distance);
                if (k == 2) {
                    float dx = b.x - a.x, dy = b.y - a.y;
                    float start = 0, end = 1;
                    auto cut = [&](float x, float d, float lo, float hi) {
                        if (std::abs(d) < 1e-6f)
                            return x >= lo && x < hi;
                        float t = (lo - x) / d, u = (hi - x) / d;
                        start = std::max(start, std::min(t, u));
                        end = std::min(end, std::max(t, u));
                        return start <= end;
                    };
                    if (!cut(a.x, dx, float(clip.left), float(clip.right)) ||
                        !cut(a.y, dy, float(clip.top), float(clip.bottom)))
                        continue;
                    int steps =
                        std::max(1, int(std::ceil((end - start) * std::max(std::abs(dx), std::abs(dy)))));
                    for (int n = 0; n <= steps; ++n) {
                        float t = start + (end - start) * n / steps;
                        int x = int(a.x + dx * t), y = int(a.y + dy * t);
                        if (x >= clip.left && x < clip.right && y >= clip.top && y < clip.bottom)
                            plot(y * stride + x, a.z + (b.z - a.z) * t + .035f,
                                 a.band + (b.band - a.band) * t, ink);
                    }
                    continue;
                }
                float bx = b.x - a.x, by = b.y - a.y, cx1 = c.x - a.x, cy1 = c.y - a.y;
                float det = bx * cy1 - by * cx1;
                if (std::abs(det) < 1e-6f)
                    continue;
                float zx = ((b.z - a.z) * cy1 - (c.z - a.z) * by) / det,
                      zy = ((c.z - a.z) * bx - (b.z - a.z) * cx1) / det;
                float sx = ((b.band - a.band) * cy1 - (c.band - a.band) * by) / det;
                float sy = ((c.band - a.band) * bx - (b.band - a.band) * cx1) / det;
                spans(a, b, c, clip, [&](int y, int l, int r) {
                    float dx = l + .5f - a.x, dy = y + .5f - a.y;
                    float z = a.z + zx * dx + zy * dy, delta = a.band + sx * dx + sy * dy;
                    for (int x = l; x < r; ++x, z += zx, delta += sx)
                        plot(y * stride + x, z, delta, ink);
                });
            }
        }
    }
    // Highlight the actual visible surface in the same depth buffer as the
    // map. A UI triangle drawn afterwards would paint over nearer storeys.
    // This pass only blends color: it never creates an occluding depth layer.
    if (pass.mode == 0 && pass.floor_patch) {
        auto tint = [&](int x, int y, float z, unsigned ink) {
            if (x < clip.left || x >= clip.right || y < clip.top || y >= clip.bottom ||
                std::abs(z) > v.depth * .5f) return;
            const auto offset = (y-clip.top)*stride + x-clip.left;
            if (z >= depth[offset] - .08f) over(layer.pixels[offset],ink);
        };
        const auto fill = premul(bgra(IM_COL32(45,235,209,255)),unsigned(36*pass.opacity));
        for (const auto &tri : pass.floor_patch->fill) {
            const auto a=project(tri[0]), b=project(tri[1]), c=project(tri[2]);
            const float bx=b.x-a.x, by=b.y-a.y, cx1=c.x-a.x, cy1=c.y-a.y;
            const float det=bx*cy1-by*cx1;
            if (std::abs(det)<1e-6f) continue;
            const float zx=((b.z-a.z)*cy1-(c.z-a.z)*by)/det;
            const float zy=((c.z-a.z)*bx-(b.z-a.z)*cx1)/det;
            spans(a,b,c,clip,[&](int y,int l,int r) {
                float z=a.z+zx*(l+.5f-a.x)+zy*(y+.5f-a.y);
                for(int x=l;x<r;++x,z+=zx) tint(x,y,z,fill);
            });
        }
        const auto outline=premul(bgra(IM_COL32(134,255,226,255)),unsigned(210*pass.opacity));
        for (const auto &edge : pass.floor_patch->outline) {
            const auto a=project(edge[0]),b=project(edge[1]);
            const float dx=b.x-a.x,dy=b.y-a.y;
            float start=0,end=1;
            auto cut=[&](float x,float d,float lo,float hi) {
                if(std::abs(d)<1e-6f)return x>=lo&&x<hi;
                const float t=(lo-x)/d,u=(hi-x)/d;
                start=std::max(start,std::min(t,u));end=std::min(end,std::max(t,u));
                return start<=end;
            };
            if(!cut(a.x,dx,float(clip.left),float(clip.right)) ||
               !cut(a.y,dy,float(clip.top),float(clip.bottom))) continue;
            const int steps=std::max(1,int(std::ceil((end-start)*std::max(std::abs(dx),std::abs(dy)))));
            int previous_x=INT_MIN,previous_y=INT_MIN;
            for(int n=0;n<=steps;++n) {
                const float t=start+(end-start)*n/steps;
                const int x=int(a.x+dx*t),y=int(a.y+dy*t);
                if(x==previous_x&&y==previous_y)continue;
                previous_x=x;previous_y=y;
                tint(x,y,a.z+(b.z-a.z)*t,outline);
            }
        }
    }
    composite();
}
bool Software::render(const Frame &frame) {
    if (!frame.visible || !frame.draw)
        return false;
    auto &draw = *frame.draw;
    bool dirty = indexed.lock() != frame.mesh || last_plan.lock() != frame.plan || !color.pixels();
    if (indexed.lock() != frame.mesh) {
        for (auto &layer : layers)
            layer.valid = false;
        if (frame.mesh)
            index(*frame.mesh);
    }
    if (!frame.mesh) {
        spatial = {};
        groups = {};
    }
    indexed = frame.mesh;
    last_plan = frame.plan;
    if (draw.Textures)
        for (auto *tex : *draw.Textures) {
            if (tex->Status == ImTextureStatus_OK)
                continue;
            dirty = true;
            if (tex->Status == ImTextureStatus_WantDestroy) {
                tex->SetTexID(ImTextureID_Invalid);
                tex->SetStatus(ImTextureStatus_Destroyed);
            } else {
                tex->SetTexID(reinterpret_cast<ImTextureID>(tex));
                tex->SetStatus(ImTextureStatus_OK);
            }
        }
    // Compare actual output commands, including camera transforms and scissor
    // rectangles. Navigation and input still advance on a static display.
    current.clear();
    auto append = [&](const auto *p, size_t count = 1) {
        if (!count)
            return;
        auto *bytes = reinterpret_cast<const unsigned char *>(p);
        current.insert(current.end(), bytes, bytes + count * sizeof(*p));
    };
    append(&frame.rect);
    for (auto *list : draw.CmdLists) {
        append(&list->VtxBuffer.Size);
        append(list->VtxBuffer.Data, list->VtxBuffer.Size);
        append(&list->IdxBuffer.Size);
        append(list->IdxBuffer.Data, list->IdxBuffer.Size);
        for (auto &cmd : list->CmdBuffer) {
            append(&cmd.ClipRect);
            append(&cmd.VtxOffset);
            append(&cmd.IdxOffset);
            append(&cmd.ElemCount);
            auto id = cmd.GetTexID();
            append(&id);
            if (cmd.UserCallback == Ui::map_callback) {
                auto &p = *static_cast<const DrawPass *>(cmd.UserCallbackData);
                auto matrix = p.view.matrix(p.target, p.opacity, p.mode);
                append(&matrix);
                const auto *patch = p.floor_patch.get();
                append(&patch);
            }
        }
    }
    if (!dirty && previous == current)
        return false;
    color.resize(int(std::ceil(frame.rect.w)), int(std::ceil(frame.rect.h)));
    std::fill_n(color.pixels(), size_t(color.width()) * color.height(), 0u);
    auto o = draw.DisplayPos;
    for (auto *list : draw.CmdLists)
        for (auto &cmd : list->CmdBuffer) {
            RECT clip{
                edge(cmd.ClipRect.x - o.x, 0, color.width()), edge(cmd.ClipRect.y - o.y, 0, color.height()),
                edge(cmd.ClipRect.z - o.x, 0, color.width()), edge(cmd.ClipRect.w - o.y, 0, color.height())};
            if (clip.left >= clip.right || clip.top >= clip.bottom)
                continue;
            if (cmd.UserCallback) {
                if (cmd.UserCallback == Ui::map_callback && frame.scene)
                    map(*static_cast<const DrawPass *>(cmd.UserCallbackData), clip);
                continue;
            }
            auto id = cmd.GetTexID();
            auto *atlas = id == plan_id ? nullptr : reinterpret_cast<const ImTextureData *>(id);
            auto *plan = id == plan_id && frame.plan ? &frame.plan->image : nullptr;
            if (!atlas && (!plan || plan->rgba.empty()))
                continue;
            auto *vertices = list->VtxBuffer.Data + cmd.VtxOffset;
            auto *indices = list->IdxBuffer.Data + cmd.IdxOffset;
            for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
                if (i + 5 < cmd.ElemCount && rectangle(color, clip, o, vertices, indices + i, plan)) {
                    i += 3;
                    continue;
                }
                ui_triangle(color, clip, o, vertices[indices[i]], vertices[indices[i + 1]],
                            vertices[indices[i + 2]], atlas, plan);
            }
        }
    previous.swap(current);
    return true;
}
} // namespace endfield_map::presentation
