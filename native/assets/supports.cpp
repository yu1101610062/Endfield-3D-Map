#include "supports.hpp"
#include <cmath>
#include <numeric>
#include <unordered_map>
#include <deque>
#include <atomic>
#include <future>
#include <thread>

namespace endfield_map::assets {
namespace {
struct Flat {
    View bytes;
    template <class T> T at(size_t p) const { return Cursor(slice(bytes, p, sizeof(T))).get<T>(); }
    size_t ref(size_t p) const {
        require(p != 0, "Missing support reference");
        auto offset = at<unsigned>(p);
        require(offset <= bytes.size() && p < bytes.size() - offset, "Invalid support reference");
        return p + offset;
    }
    std::vector<size_t> table(size_t p) const {
        auto v = std::int64_t(p) - at<std::int32_t>(p);
        require(v >= 0 && size_t(v) < bytes.size(), "Invalid support table");
        auto n = at<std::uint16_t>(size_t(v));
        require(n >= 4 && n % 2 == 0 && n < 1024, "Invalid support field count");
        std::vector<size_t> fields;
        for (size_t i = 4; i < n; i += 2) {
            auto offset = at<std::uint16_t>(size_t(v) + i);
            fields.push_back(offset ? p + offset : 0);
        }
        return fields;
    }
    std::vector<size_t> vector(size_t p) const {
        p = ref(p);
        auto n = checked_size(at<unsigned>(p), 1000000);
        slice(bytes, p + 4, n * 4);
        std::vector<size_t> rows;
        rows.reserve(n);
        for (size_t i = 0; i < n; ++i)
            rows.push_back(ref(p + 4 + i * 4));
        return rows;
    }
    std::string string(size_t p) const {
        p = ref(p);
        auto s = slice(bytes, p + 4, checked_size(at<unsigned>(p), 32768));
        return {reinterpret_cast<const char *>(s.data()), s.size()};
    }
    std::map<unsigned, size_t> properties(const std::vector<size_t> &row) const {
        if (row.size() < 4 || !row[3])
            return {};
        auto object = table(ref(row[3]));
        if (object.size() < 6 || !object[3] || !object[5])
            return {};
        auto keys = ref(object[3]);
        auto values = vector(object[5]);
        require(at<unsigned>(keys) == values.size(), "Support property count mismatch");
        std::map<unsigned, size_t> result;
        for (size_t i = 0; i < values.size(); ++i)
            require(result.emplace(at<unsigned>(keys + 4 + 4 * i), values[i]).second,
                    "Duplicate support property");
        return result;
    }
    View blob(size_t p) const {
        auto a = table(p), b = table(ref(a.at(0)));
        auto q = ref(b.at(0));
        return slice(bytes, q + 4, at<unsigned>(q));
    }
};
using Matrix = std::array<std::array<float, 3>, 3>;
Point point(Cursor &r) { return {r.get<float>(), r.get<float>(), r.get<float>()}; }
bool valid(Point p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
           std::abs(p.x) < 1e6f && std::abs(p.y) < 1e6f && std::abs(p.z) < 1e6f;
}
Matrix rotation(Cursor &r) {
    auto x = r.get<float>(), y = r.get<float>(), z = r.get<float>(), w = r.get<float>();
    require(std::abs(x * x + y * y + z * z + w * w - 1) < .001f, "Invalid support quaternion");
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
             {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
             {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}}};
}
void increment(Json &counts, const char *key, size_t n = 1) {
    counts[key] = counts.value(key, size_t{}) + n;
}
ColliderShape pose(Point origin, const Matrix &root, Point local, const Matrix &rot, Point scale) {
    require(valid(origin) && valid(local) && valid(scale) && scale.x > 0 && scale.y > 0 && scale.z > 0 &&
                scale.x < 2000 && scale.y < 2000 && scale.z < 2000, "Invalid support pose");
    ColliderShape shape;
    shape.matrix = root;
    shape.position = origin;
    shape.position = collision_transform(shape, local);
    std::array<float, 3> s{scale.x, scale.y, scale.z};
    for (int x = 0; x < 3; ++x)
        for (int y = 0; y < 3; ++y) {
            shape.matrix[x][y] = 0;
            for (int z = 0; z < 3; ++z)
                shape.matrix[x][y] += root[x][z] * rot[z][y] * s[y];
        }
    return shape;
}
Point normal(Point a, Point b, Point c) {
    Point u{b.x - a.x, b.y - a.y, b.z - a.z}, v{c.x - a.x, c.y - a.y, c.z - a.z};
    return {u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
}
bool standing(Point a, Point b, Point c) {
    const auto n = normal(a, b, c);
    const auto length = std::sqrt(double(n.x) * n.x + double(n.y) * n.y + double(n.z) * n.z);
    // cos(46 degrees), matching the actual character slope limit. Winding is
    // significant: the underside of a thin roof is never a standing surface.
    return length > 1e-6 && n.y >= .694658370459 * length;
}
bool valid_support_face(const NavigationFace &face) {
    if(face.count<3 || face.count>6 || face.area>=32)return false;
    for(unsigned k=0;k<face.count;++k)if(!valid(face.points[k]))return false;
    const auto n=normal(face.points[0],face.points[1],face.points[2]);
    const double length=std::sqrt(double(n.x)*n.x+double(n.y)*n.y+double(n.z)*n.z);
    if(length<=1e-8)return false;
    for(unsigned k=1;k+1<face.count;++k)
        if(!standing(face.points[0],face.points[k],face.points[k+1]))return false;
    for(unsigned k=0;k<face.count;++k) {
        const auto a=face.points[k],b=face.points[(k+1)%face.count],c=face.points[(k+2)%face.count];
        const auto p=face.points[0];
        if(std::abs(double(n.x)*(a.x-p.x)+double(n.y)*(a.y-p.y)+double(n.z)*(a.z-p.z))>length*.001 ||
           normal(a,b,c).y< -1e-6f)return false;
    }
    return true;
}
using VertexKey = std::array<std::uint32_t, 3>;
VertexKey key(Point p) {
    return {std::bit_cast<std::uint32_t>(p.x == 0 ? 0.f : p.x),
            std::bit_cast<std::uint32_t>(p.y == 0 ? 0.f : p.y),
            std::bit_cast<std::uint32_t>(p.z == 0 ? 0.f : p.z)};
}
void join(std::vector<NavigationFace> &faces) {
    using EdgeKey = std::array<VertexKey, 2>;
    std::map<EdgeKey, std::vector<std::pair<unsigned, unsigned>>> edges;
    for (unsigned i = 0; i < faces.size(); ++i) {
        auto &face = faces[i];
        face.neighbours.fill(-1);
        for (unsigned e = 0; e < face.count; ++e) {
            EdgeKey edge{key(face.points[e]), key(face.points[(e + 1) % face.count])};
            std::sort(edge.begin(), edge.end());
            edges[edge].emplace_back(i, e);
        }
    }
    for (const auto &[edge, rows] : edges)
        if (rows.size() == 2) {
            faces[rows[0].first].neighbours[rows[0].second] = std::int32_t(rows[1].first);
            faces[rows[1].first].neighbours[rows[1].second] = std::int32_t(rows[0].first);
        }
}
template <class T> Json packed(const std::vector<T> &values) {
    static_assert(std::is_trivially_copyable_v<T>);
    Bytes bytes(values.size() * sizeof(T));
    if (!bytes.empty())
        std::memcpy(bytes.data(), values.data(), bytes.size());
    return Json::binary(std::move(bytes));
}
template <class T> std::vector<T> unpacked(const Json &j, size_t maximum) {
    require(j.is_binary(), "Missing support binary data");
    const auto &bytes = j.get_binary();
    require(bytes.size() % sizeof(T) == 0 && bytes.size() <= maximum, "Invalid support binary size");
    std::vector<T> values(bytes.size() / sizeof(T));
    if (!bytes.empty())
        std::memcpy(values.data(), bytes.data(), bytes.size());
    return values;
}
} // namespace

std::uint64_t support_id(std::string_view scene, std::string_view chunk, unsigned row, unsigned shape) {
    std::uint64_t hash = 14695981039346656037ULL;
    auto byte = [&](std::uint8_t value) { hash = (hash ^ value) * 1099511628211ULL; };
    for (auto s : {scene, chunk}) {
        for (unsigned char c : s)
            byte(c);
        byte(0);
    }
    for (auto value : {row, shape})
        for (unsigned i = 0; i < 4; ++i)
            byte(std::uint8_t(value >> (i * 8)));
    return support_id_namespace | (hash & 0x00ffffffffffffffULL);
}

SupportShape decode_single_support_collider(View raw, std::uint64_t mesh) {
    require(raw.size() == 72 && mesh, "Invalid dynamic single mesh body");
    Cursor r(raw);
    const auto origin = point(r);
    const auto rot = rotation(r);
    require((r.get<unsigned>() & 0xffffu) == 4, "Unsupported dynamic single collider kind");
    SupportShape shape;
    shape.physics_layer = r.get<unsigned>();
    const auto actor_tag = r.get<unsigned>();
    const auto scale = point(r);
    const auto cooking = r.get<unsigned>();
    require(!(cooking & 1u), "Unverified convex single support collider");
    // ECSCollider::Decode passes +56 as colliderOption and +60 as tag to
    // AttachMesh. +64 combines enabled, trigger and the surface type; +32 in
    // the common header supplies the actor's actual physics layer.
    shape.flags = r.get<unsigned>();
    shape.tag = r.get<unsigned>();
    shape.layer = r.get<unsigned>();
    const auto extra = r.get<unsigned>();
    shape.shape = 0x30000000u;
    shape.collider = pose({}, Matrix{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}, origin, rot, scale);
    shape.collider.mesh = mesh;
    shape.provenance = {{"kind", "single_mesh"}, {"shape_index", 0},
        {"physics_layer", shape.physics_layer}, {"actor_tag", actor_tag}, {"shape_tag", shape.tag},
        {"shape_flags", shape.layer}, {"surface_type", (shape.layer >> 2) & 0xffu},
        {"cooking_options", cooking >> 1}, {"native_extra", extra}};
    return shape;
}

bool supported_ecs_support_collider(const SupportShape &shape, const PrefabSupportPhysicsPolicy &physics) {
    return physics.resource_version && physics.walkable_layers && physics.collidable_layers &&
           !(physics.walkable_layers & ~physics.collidable_layers) && shape.physics_layer < 32 &&
           (physics.collidable_layers & (1u << shape.physics_layer)) &&
           (shape.layer & 3u) == 1u && !(shape.layer & ~0x3ffu) &&
           supported_stationary_support_options(shape.flags);
}

bool walkable_ecs_support_collider(const SupportShape &shape, const PrefabSupportPhysicsPolicy &physics) {
    return supported_ecs_support_collider(shape, physics) &&
           (physics.walkable_layers & (1u << shape.physics_layer));
}

bool static_support_collider(const SupportShape &shape, const PrefabSupportPhysicsPolicy &physics) {
    const auto kind = shape.provenance.value("kind", "");
    return (kind == "compound_box" || kind == "compound_mesh") &&
           walkable_ecs_support_collider(shape, physics) &&
           supported_static_collider(shape.collider.box, shape.layer, shape.flags);
}

std::vector<SupportShape> support_shapes(View init, View streaming, Json &counts, const Cancel &cancel,
                                       const PrefabSupportPhysicsPolicy &physics) {
    Flat f{init}, g{streaming};
    auto a = f.vector(f.table(f.at<unsigned>(0)).at(5));
    auto b = g.vector(g.table(g.at<unsigned>(0)).at(5));
    require(a.size() == b.size(), "Support chunk pair mismatch");
    std::vector<SupportShape> result;
    for (size_t i = 0; i < a.size(); ++i) {
        if (i % 256 == 0)
            cancellation(cancel);
        try {
            auto init_row = f.table(a[i]), row = g.table(b[i]);
            if (row.size() < 4 || !row[1] || g.at<std::uint8_t>(row[1]) != 5)
                continue;
            auto properties = g.properties(row);
            if (!properties.contains(0x09000000) && !properties.contains(0x05000000))
                continue;
            SupportShape source;
            source.row = unsigned(i);
            source.name = init_row.empty() || !init_row[0] ? "" : f.string(init_row[0]);
            source.provenance = {{"init_row", i}, {"streaming_row", i}, {"property_keys", Json::array()},
                                 {"init_property_keys", Json::array()}};
            for (const auto &[k, v] : properties)
                source.provenance["property_keys"].push_back(k);
            for (const auto &[k, v] : f.properties(init_row))
                source.provenance["init_property_keys"].push_back(k);
            if (init_row.size() > 2 && init_row[2])
                source.provenance["init_field_2"] = f.at<unsigned>(init_row[2]);
            source.activation = {{"kind", "unknown"}, {"reason", "resource-group activation unresolved"}};
            auto append = [&](SupportShape shape, bool single = false) {
                // Preserve existing compound blockers (including Unwalkable
                // boxes), but only the shared verified options AND actual
                // walkable/collidable layer can acquire a standing surface.
                const bool legacy_blocker = !single &&
                    supported_static_collider(shape.collider.box, shape.layer, shape.flags);
                if (!supported_ecs_support_collider(shape, physics) && !legacy_blocker) {
                    increment(counts, "excluded_options_or_trigger");
                    return;
                }
                shape.walkable = walkable_ecs_support_collider(shape, physics);
                shape.provenance["flags"] = shape.flags;
                shape.provenance["layer"] = shape.layer;
                shape.provenance["support_eligible"] = shape.walkable;
                result.push_back(std::move(shape));
            };
            if (auto it = properties.find(0x09000000); it != properties.end()) {
                increment(counts, "compound_bodies");
                auto raw = g.blob(it->second);
                Cursor r(raw);
                auto origin = point(r);
                auto root = rotation(r);
                std::array<unsigned, 9> h{};
                for (auto &v : h)
                    v = r.get<unsigned>();
                size_t prefix = h[3], boxes = h[4], rounds = h[5], other = h[6], meshes = h[7], convex = h[8];
                require(raw.size() == 64 + 28 * prefix + 56 * boxes + 52 * rounds + 48 * other +
                                          60 * (meshes + convex), "Unknown dynamic compound layout");
                increment(counts, "omitted_round_shapes", rounds + other);
                increment(counts, "omitted_convex_shapes", convex);
                for (size_t k = 0; k < boxes + meshes; ++k) {
                    bool box = k < boxes;
                    size_t index = box ? k : k - boxes;
                    r.seek(box ? 64 + 28 * prefix + 56 * index
                               : raw.size() - 60 * (meshes + convex) + 60 * index);
                    auto local = point(r);
                    auto rot = rotation(r);
                    auto flags = r.get<unsigned>();
                    auto tag = r.get<unsigned>();
                    auto layer = r.get<unsigned>();
                    if (!box)
                        r.skip(4);
                    auto scale = point(r);
                    r.skip(4);
                    auto shape = source;
                    shape.collider = pose(origin, root, local, rot, scale);
                    shape.collider.box = box;
                    // Disjoint shape namespaces inside an authored row.
                    shape.shape = (box ? 0x10000000u : 0x20000000u) | unsigned(index);
                    shape.flags = flags;
                    shape.layer = layer;
                    // The common actor header is identical to kind-4 single
                    // bodies: h[1] is +32 physics layer, h[2] the actor tag.
                    shape.physics_layer = h[1];
                    shape.tag = tag;
                    shape.provenance["kind"] = box ? "compound_box" : "compound_mesh";
                    shape.provenance["shape_index"] = index;
                    shape.provenance["physics_layer"] = shape.physics_layer;
                    shape.provenance["actor_tag"] = h[2];
                    shape.provenance["shape_tag"] = tag;
                    shape.provenance["shape_flags"] = layer;
                    shape.provenance["surface_type"] = (layer >> 2) & 0xffu;
                    if (!box) {
                        auto mesh = properties.find(0x09010000 + unsigned(index));
                        require(mesh != properties.end(), "Missing dynamic mesh reference");
                        shape.collider.mesh = g.at<std::uint64_t>(mesh->second);
                        require(shape.collider.mesh != 0, "Null dynamic mesh reference");
                    }
                    append(std::move(shape));
                }
            }
            if (auto it = properties.find(0x05000000); it != properties.end()) {
                increment(counts, "single_bodies");
                auto raw = g.blob(it->second);
                require(raw.size() == 72 && properties.contains(0x05010000), "Unknown dynamic single layout");
                auto shape = decode_single_support_collider(raw, g.at<std::uint64_t>(properties.at(0x05010000)));
                shape.name = source.name;
                shape.row = source.row;
                shape.activation = source.activation;
                shape.provenance.update(source.provenance);
                append(std::move(shape), true);
            }
        } catch (const std::exception &e) {
            increment(counts, "unsupported_bodies");
            counts["last_body_error"] = e.what();
        }
    }
    return result;
}

std::vector<NavigationFace> support_faces(const std::vector<Point> &triangles, const Cancel &cancel) {
    require(triangles.size() % 3 == 0, "Invalid support triangle list");
    std::vector<NavigationFace> result;
    std::set<std::array<VertexKey, 3>> seen;
    for (size_t i = 0; i < triangles.size(); i += 3) {
        if (i % 3072 == 0)
            cancellation(cancel);
        const auto a = triangles[i], b = triangles[i + 1], c = triangles[i + 2];
        require(valid(a) && valid(b) && valid(c), "Invalid support coordinate");
        if (!standing(a, b, c))
            continue;
        std::array<VertexKey, 3> vertices{key(a), key(b), key(c)};
        std::sort(vertices.begin(), vertices.end());
        if (!seen.insert(vertices).second)
            continue;
        NavigationFace face;
        face.count = 3;
        face.points = {a, b, c};
        result.push_back(face);
    }
    join(result);
    return result;
}

void merge_coplanar_support_faces(std::vector<NavigationFace> &faces, const Cancel &cancel) {
    using Edge=std::array<VertexKey,2>;
    std::map<Edge,std::set<unsigned>> edges;
    std::deque<std::pair<unsigned,unsigned>> pending;
    auto edge_key=[](Point a,Point b) {Edge e{key(a),key(b)};std::sort(e.begin(),e.end());return e;};
    auto insert=[&](unsigned i) {
        const auto &f=faces[i];
        for(unsigned e=0;e<f.count;++e) {
            auto &owners=edges[edge_key(f.points[e],f.points[(e+1)%f.count])];
            for(auto j:owners)pending.emplace_back(std::min(i,j),std::max(i,j));
            owners.insert(i);
        }
    };
    auto remove=[&](unsigned i) {
        const auto &f=faces[i];
        for(unsigned e=0;e<f.count;++e) {
            auto it=edges.find(edge_key(f.points[e],f.points[(e+1)%f.count]));
            if(it!=edges.end()) {it->second.erase(i);if(it->second.empty())edges.erase(it);}
        }
    };
    for(unsigned i=0;i<faces.size();++i) {if(i%256==0)cancellation(cancel);insert(i);}
    while(!pending.empty()) {
        cancellation(cancel);
        const auto [i,j]=pending.front();pending.pop_front();
        const auto &a=faces[i],&b=faces[j];
        if(!a.count || !b.count || a.area!=b.area)continue;
        int ea=-1,eb=-1,matches=0;
        for(unsigned x=0;x<a.count;++x)for(unsigned y=0;y<b.count;++y)
            if(key(a.points[x])==key(b.points[(y+1)%b.count]) &&
               key(a.points[(x+1)%a.count])==key(b.points[y])) {ea=int(x);eb=int(y);++matches;}
        if(matches!=1)continue;
        auto n=normal(a.points[0],a.points[1],a.points[2]);
        const double length=std::sqrt(double(n.x)*n.x+double(n.y)*n.y+double(n.z)*n.z);
        if(length<1e-8)continue;
        bool coplanar=true;
        for(unsigned k=0;k<b.count;++k) {
            auto p=b.points[k],o=a.points[0];
            coplanar&=std::abs(n.x*double(p.x-o.x)+n.y*double(p.y-o.y)+n.z*double(p.z-o.z))<=length*.0001;
        }
        if(!coplanar)continue;
        std::vector<Point> poly;
        for(unsigned k=0;k<a.count;++k)poly.push_back(a.points[(unsigned(ea)+1+k)%a.count]);
        for(unsigned k=2;k<b.count;++k)poly.push_back(b.points[(unsigned(eb)+k)%b.count]);
        bool simplified=true;
        while(simplified && poly.size()>3) {
            simplified=false;
            for(size_t k=0;k<poly.size();++k) {
                auto p=poly[(k+poly.size()-1)%poly.size()],q=poly[k],r=poly[(k+1)%poly.size()];
                auto cross=normal(p,q,r);
                const double sq=double(cross.x)*cross.x+double(cross.y)*cross.y+double(cross.z)*cross.z;
                const double span=double(r.x-p.x)*(r.x-p.x)+double(r.y-p.y)*(r.y-p.y)+double(r.z-p.z)*(r.z-p.z);
                const double dot=double(q.x-p.x)*(q.x-r.x)+double(q.y-p.y)*(q.y-r.y)+double(q.z-p.z)*(q.z-r.z);
                if(sq<=1e-12*std::max(1.,span) && dot<=0) {
                    poly.erase(poly.begin()+k);simplified=true;break;
                }
            }
        }
        if(poly.size()>6)continue;
        bool convex=true;
        for(size_t k=0;k<poly.size();++k) {
            auto cross=normal(poly[k],poly[(k+1)%poly.size()],poly[(k+2)%poly.size()]);
            convex&=double(cross.x)*n.x+double(cross.y)*n.y+double(cross.z)*n.z>=-1e-8*length;
        }
        if(!convex)continue;
        auto merged=a;merged.count=unsigned(poly.size());merged.points={};
        std::copy(poly.begin(),poly.end(),merged.points.begin());
        // Floating-point clipping can leave a near-collinear fan triangle.
        // Keep the original valid faces when their merged wire polygon would
        // fail the same standing/convexity rules enforced by the receiver.
        if(!valid_support_face(merged))continue;
        remove(i);remove(j);
        faces[i]=merged;faces[j].count=0;insert(i);
    }
    std::erase_if(faces,[](const auto &f){return !f.count;});
    join(faces);
}

size_t prune_small_planar_supports(std::vector<NavigationFace> &faces, float minimum_area, const Cancel &cancel) {
    require(std::isfinite(minimum_area) && minimum_area>0,"Invalid standing-plane area");
    std::vector<int> component(faces.size(),-1);
    std::vector<double> areas;
    for(size_t i=0;i<faces.size();++i) {
        cancellation(cancel);
        if(component[i]>=0)continue;
        const auto origin=faces[i].points[0],n=normal(origin,faces[i].points[1],faces[i].points[2]);
        const double length=std::sqrt(double(n.x)*n.x+double(n.y)*n.y+double(n.z)*n.z);
        const int id=int(areas.size());areas.push_back(0);
        std::vector<size_t> pending{i};component[i]=id;
        for(size_t k=0;k<pending.size();++k) {
            const auto &f=faces[pending[k]];
            for(unsigned p=1;p+1<f.count;++p)
                areas[id]+=std::abs(normal(f.points[0],f.points[p],f.points[p+1]).y)*.5;
            for(unsigned e=0;e<f.count;++e) {
                const auto j=f.neighbours[e];
                if(j<0 || size_t(j)>=faces.size() || component[j]>=0)continue;
                bool coplanar=true;
                for(unsigned p=0;p<faces[j].count;++p) {
                    const auto q=faces[j].points[p];
                    coplanar&=std::abs(n.x*double(q.x-origin.x)+n.y*double(q.y-origin.y)+
                                      n.z*double(q.z-origin.z))<=length*.0001;
                }
                if(coplanar) {component[j]=id;pending.push_back(size_t(j));}
            }
        }
    }
    std::vector<NavigationFace> retained;
    for(size_t i=0;i<faces.size();++i)if(areas[component[i]]>=minimum_area)retained.push_back(faces[i]);
    const auto removed=faces.size()-retained.size();faces=std::move(retained);join(faces);return removed;
}

void remove_covered_support_faces(std::vector<SupportPatch> &patches, const Geometry &base, Json &counts,
                                  const Cancel &cancel, float height_tolerance, float boundary_margin, bool clip_partial) {
    constexpr float cell = 8.f;
    std::map<std::pair<int, int>, std::vector<const Face *>> index;
    auto tile = [](float value) { return int(std::floor(value / cell)); };
    for (const auto &face : base.faces) {
        if (face.points.size() < 3)
            continue;
        auto a = face.points[0], b = a;
        for (auto p : face.points) {
            a = {std::min(a.x, p.x), std::min(a.y, p.y), std::min(a.z, p.z)};
            b = {std::max(b.x, p.x), std::max(b.y, p.y), std::max(b.z, p.z)};
        }
        if ((tile(b.x) - tile(a.x) + 1LL) * (tile(b.z) - tile(a.z) + 1LL) > 4096)
            continue;
        for (int x = tile(a.x-boundary_margin); x <= tile(b.x+boundary_margin); ++x)
            for (int z = tile(a.z-boundary_margin); z <= tile(b.z+boundary_margin); ++z)
                index[{x, z}].push_back(&face);
    }
    auto contains = [&](const Face &face, const NavigationFace &tri) {
        const auto a = face.points[0], n = normal(a, face.points[1], face.points[2]);
        if (std::abs(n.y) < 1e-5)
            return false;
        for (unsigned i = 0; i < tri.count; ++i) {
            const auto p = tri.points[i];
            const auto height = a.y - (n.x * (p.x - a.x) + n.z * (p.z - a.z)) / n.y;
            if (std::abs(height - p.y) > height_tolerance)
                return false;
            bool positive = false, negative = false;
            for (size_t e = 0; e < face.points.size(); ++e) {
                const auto u = face.points[e], v = face.points[(e + 1) % face.points.size()];
                auto side = double(v.x - u.x) * (p.z - u.z) - double(v.z - u.z) * (p.x - u.x);
                positive |= side > 1e-5;
                negative |= side < -1e-5;
            }
            if (positive && negative)
                return false;
        }
        return true;
    };
    // A physical triangle may span several adjacent NavMesh polygons. Test
    // their union by convex subtraction, never by summing overlapping areas
    // or checking just the vertices (both can conceal a genuine interior gap).
    using Polygon=std::vector<Point>;
    auto subtract_union = [&](const NavigationFace &tri, float margin) -> std::optional<std::vector<Polygon>> {
        std::set<const Face *> candidates;
        float x0=tri.points[0].x,x1=x0,z0=tri.points[0].z,z1=z0;
        for(unsigned k=1;k<tri.count;++k) {
            x0=std::min(x0,tri.points[k].x);x1=std::max(x1,tri.points[k].x);
            z0=std::min(z0,tri.points[k].z);z1=std::max(z1,tri.points[k].z);
        }
        if((std::int64_t(tile(x1))-tile(x0)+1)*(std::int64_t(tile(z1))-tile(z0)+1)>4096)return {};
        for(int x=tile(x0);x<=tile(x1);++x)for(int z=tile(z0);z<=tile(z1);++z)
            if(auto it=index.find({x,z});it!=index.end())candidates.insert(it->second.begin(),it->second.end());
        auto area=[](const Polygon &p) {
            double value=0;
            for(size_t k=1;k+1<p.size();++k)
                value+=(double(p[k].x)-p[0].x)*(double(p[k+1].z)-p[0].z)-
                       (double(p[k].z)-p[0].z)*(double(p[k+1].x)-p[0].x);
            return value*.5;
        };
        std::vector<Polygon> remaining{Polygon(tri.points.begin(),tri.points.begin()+tri.count)};
        for(auto face:candidates) {
            const auto origin=face->points[0],n=normal(origin,face->points[1],face->points[2]);
            if(std::abs(n.y)<1e-5)continue;
            bool coplanar=true;
            for(unsigned k=0;k<tri.count;++k) {
                const auto p=tri.points[k];
                const auto height=origin.y-(n.x*(p.x-origin.x)+n.z*(p.z-origin.z))/n.y;
                coplanar&=std::abs(height-p.y)<=height_tolerance;
            }
            if(!coplanar)continue;
            const auto orientation=area(face->points);
            if(std::abs(orientation)<1e-8)continue;
            const double sign=orientation>0?1:-1;
            std::vector<Polygon> next;
            for(auto piece:remaining) {
                for(size_t e=0;e<face->points.size() && !piece.empty();++e) {
                    const auto a=face->points[e],b=face->points[(e+1)%face->points.size()];
                    const double dx=double(b.x)-a.x,dz=double(b.z)-a.z;
                    auto side=[&](Point p) {return sign*(dx*(p.z-a.z)-dz*(p.x-a.x))+
                        double(margin)*std::hypot(dx,dz);};
                    Polygon inside,outside;
                    for(size_t k=0;k<piece.size();++k) {
                        const auto p=piece[k],q=piece[(k+1)%piece.size()];
                        const double d=side(p),f=side(q);
                        (d>=0?inside:outside).push_back(p);
                        if((d>=0)!=(f>=0)) {
                            const double t=d/(d-f);
                            Point cut{float(p.x+t*(q.x-p.x)),float(p.y+t*(q.y-p.y)),float(p.z+t*(q.z-p.z))};
                            inside.push_back(cut);outside.push_back(cut);
                        }
                    }
                    if(std::abs(area(outside))>1e-7)next.push_back(std::move(outside));
                    piece=std::move(inside);
                }
            }
            remaining=std::move(next);
            if(remaining.empty())return remaining;
            // Conservatively retain pathological fragments instead of making
            // coverage approximate or allocating an unbounded arrangement.
            if(remaining.size()>256)return {};
        }
        return remaining;
    };
    std::atomic<size_t> next_patch=0,covered_count=0,complexity_count=0;
    auto prune=[&](SupportPatch &patch) {
        cancellation(cancel);
        std::vector<NavigationFace> retained;
        for(const auto &face:patch.faces) {
            cancellation(cancel);
            auto it = index.find({tile(face.points[0].x), tile(face.points[0].z)});
            bool covered=false;
            if (it != index.end()) for (auto base_face : it->second)
                if (contains(*base_face, face)) {
                    covered=true;break;
                }
            if(covered) {++covered_count;continue;}
            auto remaining=subtract_union(face,boundary_margin);
            if(remaining && remaining->empty()) {++covered_count;continue;}
            if(!clip_partial) {retained.push_back(face);continue;}
            // The removal margin only eliminates redundant edge rims. Any
            // retained surface is clipped against the real NavMesh boundary,
            // so no artificial seam is inserted between old and new ground.
            // Non-walkable authored areas participate too: a triangle crossing
            // their boundary must not turn water/forbidden polygons into floor.
            if(boundary_margin>0)remaining=subtract_union(face,0.f);
            if(!remaining) {++complexity_count;continue;}
            for(const auto &poly:*remaining)for(size_t k=1;k+1<poly.size();++k) {
                if(!standing(poly[0],poly[k],poly[k+1]))continue;
                NavigationFace fragment;fragment.count=3;
                fragment.points={poly[0],poly[k],poly[k+1]};retained.push_back(fragment);
            }
        }
        patch.faces=std::move(retained);
        join(patch.faces);
    };
    const unsigned workers=patches.size()>1024?std::min(6u,std::max(1u,std::thread::hardware_concurrency())):1u;
    if(workers==1)for(auto &patch:patches)prune(patch);
    else {
        std::vector<std::future<void>> jobs;
        for(unsigned i=0;i<workers;++i)jobs.push_back(std::async(std::launch::async,[&] {
            for(auto i=next_patch.fetch_add(1);i<patches.size();i=next_patch.fetch_add(1))prune(patches[i]);
        }));
        std::exception_ptr failure;
        for(auto &job:jobs)try {job.get();}catch(...) {if(!failure)failure=std::current_exception();}
        if(failure)std::rethrow_exception(failure);
    }
    increment(counts,"covered_faces",covered_count.load());
    increment(counts,"coverage_complexity_omitted",complexity_count.load());
}

void to_json(Json &j, const SupportPatch &p) {
    static_assert(sizeof(Point) == 12 && sizeof(NavigationFace) == 104);
    static_assert(std::endian::native == std::endian::little);
    j = {{"id", p.id}, {"name", p.name}, {"chunk", p.chunk}, {"row", p.row}, {"shape", p.shape},
         {"resource_group", p.resource_group}, {"activation", p.activation}, {"provenance", p.provenance},
         {"encoding", "le-f32-nav104-point12-v1"}, {"faces", packed(p.faces)}, {"collision", packed(p.collision)}};
}
void deduplicate_support_patches(std::vector<SupportPatch> &patches, Json &counts, const Cancel &cancel) {
    std::sort(patches.begin(), patches.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
    std::map<std::uint64_t, std::vector<size_t>> buckets;
    std::vector<SupportPatch> unique;
    for (auto &patch : patches) {
        cancellation(cancel);
        std::uint64_t hash = 14695981039346656037ULL;
        auto digest = [&](const void *value, size_t size) {
            auto bytes = static_cast<const std::uint8_t *>(value);
            for (size_t i = 0; i < size; ++i)
                hash = (hash ^ bytes[i]) * 1099511628211ULL;
        };
        digest(patch.collision.data(), patch.collision.size() * sizeof(Point));
        digest(patch.faces.data(), patch.faces.size() * sizeof(NavigationFace));
        auto &bucket = buckets[hash];
        auto equivalent = [&](size_t index) {
            const auto &other = unique[index];
            if (patch.resource_group != other.resource_group || patch.activation != other.activation ||
                patch.faces.size() != other.faces.size() || patch.collision.size() != other.collision.size())
                return false;
            return (patch.faces.empty() || std::memcmp(patch.faces.data(), other.faces.data(),
                                                      patch.faces.size() * sizeof(NavigationFace)) == 0) &&
                   (patch.collision.empty() || std::memcmp(patch.collision.data(), other.collision.data(),
                                                          patch.collision.size() * sizeof(Point)) == 0);
        };
        auto found = std::find_if(bucket.begin(), bucket.end(), equivalent);
        if (found != bucket.end()) {
            auto &aliases = unique[*found].provenance["duplicate_sources"];
            if (!aliases.is_array())
                aliases = Json::array();
            aliases.push_back({{"id", patch.id}, {"chunk", patch.chunk}, {"row", patch.row},
                               {"shape", patch.shape}, {"name", patch.name}});
            increment(counts, "duplicate_patches");
        } else {
            bucket.push_back(unique.size());
            unique.push_back(std::move(patch));
        }
    }
    patches = std::move(unique);
}
namespace {
constexpr float footprint_cell_size = 4.f;
int footprint_cell(float x) { return int(std::floor(x / footprint_cell_size)); }
}
SupportFootprintIndex::SupportFootprintIndex(const std::vector<Point> &collision, const Cancel &cancel)
    : faces(support_faces(collision, cancel)), components(faces.size()) {
    std::iota(components.begin(), components.end(), 0);
    auto root = [&](unsigned i) {
        while (components[i] != i) {
            components[i] = components[components[i]];
            i = components[i];
        }
        return i;
    };
    for (unsigned i = 0; i < faces.size(); ++i)
        for (unsigned e = 0; e < faces[i].count; ++e)
            if (faces[i].neighbours[e] >= 0) {
                auto a = root(i), b = root(unsigned(faces[i].neighbours[e]));
                if (a != b)
                    components[b] = a;
            }
    for (unsigned i = 0; i < faces.size(); ++i)
        components[i] = root(i);
    size_t entries = 0;
    auto insert = [&](auto &cells, auto &large, unsigned index, Point a, Point b) {
        const int x0 = footprint_cell(std::min(a.x, b.x)), x1 = footprint_cell(std::max(a.x, b.x)),
                  z0 = footprint_cell(std::min(a.z, b.z)), z1 = footprint_cell(std::max(a.z, b.z));
        const auto n = (std::int64_t(x1) - x0 + 1) * (std::int64_t(z1) - z0 + 1);
        // Rare unusually large faces are scanned on demand instead of expanding
        // an unbounded cell table. The footprint check remains conservative.
        if (n > 4096 || entries + size_t(n) > 1000000) {
            large.push_back(index);
            return;
        }
        entries += size_t(n);
        for (int x = x0; x <= x1; ++x)
            for (int z = z0; z <= z1; ++z)
                cells[{x, z}].push_back(index);
    };
    for (unsigned i = 0; i < faces.size(); ++i) {
        if (i % 256 == 0)
            cancellation(cancel);
        const auto &f = faces[i];
        auto low = f.points[0], high = low;
        for (unsigned k = 0; k < f.count; ++k) {
            const auto p = f.points[k];
            low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
            if (f.neighbours[k] < 0) {
                const auto index = unsigned(boundaries.size());
                const auto q = f.points[(k + 1) % f.count];
                boundaries.push_back({p, q});
                boundary_components.push_back(components[i]);
                insert(boundary_cells, large_boundaries, index, p, q);
            }
        }
        insert(face_cells, large_faces, i, low, high);
    }
}
void SupportFootprintIndex::append_corridor_faces(std::vector<NavigationFace> &out,Point a,Point b,
                                                 float radius,Point offset) const {
    a={a.x-offset.x,a.y-offset.y,a.z-offset.z};b={b.x-offset.x,b.y-offset.y,b.z-offset.z};
    const int x0=footprint_cell(std::min(a.x,b.x)-radius),x1=footprint_cell(std::max(a.x,b.x)+radius),
              z0=footprint_cell(std::min(a.z,b.z)-radius),z1=footprint_cell(std::max(a.z,b.z)+radius);
    if((std::int64_t(x1)-x0+1)*(std::int64_t(z1)-z0+1)>4096)return;
    std::vector<unsigned> candidates=large_faces;
    for(int x=x0;x<=x1;++x)for(int z=z0;z<=z1;++z)
        if(auto it=face_cells.find({x,z});it!=face_cells.end())candidates.insert(candidates.end(),it->second.begin(),it->second.end());
    std::sort(candidates.begin(),candidates.end());candidates.erase(std::unique(candidates.begin(),candidates.end()),candidates.end());
    for(auto i:candidates) {
        auto face=faces[i];
        for(unsigned k=0;k<face.count;++k) {
            face.points[k].x+=offset.x;face.points[k].y+=offset.y;face.points[k].z+=offset.z;
        }
        out.push_back(face);
    }
}
bool SupportFootprintIndex::contains(Point feet, float radius, float height_tolerance) const {
    if (!valid(feet) || !std::isfinite(radius) || radius <= 0 || radius > 4 ||
        !std::isfinite(height_tolerance) || height_tolerance < 0 || height_tolerance > 1)
        return false;
    std::vector<unsigned> candidates = large_faces;
    if (auto it = face_cells.find({footprint_cell(feet.x), footprint_cell(feet.z)}); it != face_cells.end())
        candidates.insert(candidates.end(), it->second.begin(), it->second.end());
    std::set<unsigned> possible;
    for (auto index : candidates) {
        const auto &f = faces[index];
        const auto a = f.points[0], b = f.points[1], c = f.points[2];
        const auto determinant = double(b.x - a.x) * (c.z - a.z) - double(b.z - a.z) * (c.x - a.x);
        if (std::abs(determinant) <= 1e-8)
            continue;
        const auto u = (double(feet.x - a.x) * (c.z - a.z) - double(feet.z - a.z) * (c.x - a.x)) / determinant;
        const auto v = (double(b.x - a.x) * (feet.z - a.z) - double(b.z - a.z) * (feet.x - a.x)) / determinant;
        if (u >= -1e-6 && v >= -1e-6 && u + v <= 1.000001 &&
            std::abs(a.y + u * (b.y - a.y) + v * (c.y - a.y) - feet.y) <= height_tolerance)
            possible.insert(components[index]);
    }
    if (possible.empty())
        return false;
    auto exclude = [&](unsigned index) {
        auto component = boundary_components[index];
        if (!possible.contains(component))
            return;
        const auto a = boundaries[index][0], b = boundaries[index][1];
        const double dx = b.x - a.x, dz = b.z - a.z, px = feet.x - a.x, pz = feet.z - a.z;
        const auto length = dx * dx + dz * dz;
        const auto t = length > 1e-12 ? std::clamp((px * dx + pz * dz) / length, 0., 1.) : 0.;
        const auto x = px - t * dx, z = pz - t * dz;
        if (x * x + z * z < double(radius) * radius - 1e-8)
            possible.erase(component);
    };
    for (auto index : large_boundaries)
        exclude(index);
    for (int x = footprint_cell(feet.x - radius); x <= footprint_cell(feet.x + radius); ++x)
        for (int z = footprint_cell(feet.z - radius); z <= footprint_cell(feet.z + radius); ++z)
            if (auto it = boundary_cells.find({x, z}); it != boundary_cells.end())
                for (auto index : it->second)
                    exclude(index);
    return !possible.empty();
}
bool SupportFootprintIndex::contains_steps(Point feet, float radius, float step_height) const {
    if (!valid(feet) || !std::isfinite(radius) || radius <= 0 || radius > 4 ||
        !std::isfinite(step_height) || step_height <= 0 || step_height > 1) return false;
    std::vector<unsigned> candidates = large_faces;
    for (int x = footprint_cell(feet.x-radius); x <= footprint_cell(feet.x+radius); ++x)
        for (int z = footprint_cell(feet.z-radius); z <= footprint_cell(feet.z+radius); ++z)
            if (auto it=face_cells.find({x,z}); it!=face_cells.end())
                candidates.insert(candidates.end(),it->second.begin(),it->second.end());
    std::sort(candidates.begin(),candidates.end());
    candidates.erase(std::unique(candidates.begin(),candidates.end()),candidates.end());
    std::vector<NavigationFace> nearby;
    nearby.reserve(candidates.size());
    for(auto index:candidates)nearby.push_back(faces[index]);
    return support_corridor_contains(nearby,feet,feet,radius,step_height);
}
bool support_corridor_contains(const std::vector<NavigationFace> &faces,Point feet,Point destination,
                               float radius,float step_height) {
    if(!valid(feet) || !valid(destination) || !std::isfinite(radius) || radius<=0 || radius>4 ||
       !std::isfinite(step_height) || step_height<=0 || step_height>1)return false;
    const double path_x=destination.x-feet.x,path_z=destination.z-feet.z;
    const double path_length=path_x*path_x+path_z*path_z;
    auto relative_height=[&](Point p) {
        const double t=path_length>1e-12?((p.x-feet.x)*path_x+(p.z-feet.z)*path_z)/path_length:0;
        return double(p.y)-feet.y-t*(destination.y-feet.y);
    };
    std::vector<std::vector<Point>> polygons;
    auto cross=[](Point a,Point b,Point p) {
        return double(b.x-a.x)*(p.z-a.z)-double(b.z-a.z)*(p.x-a.x);
    };
    auto clip_height=[&](std::vector<Point> poly,float y,bool above) {
        std::vector<Point> out;
        for(size_t i=0;i<poly.size();++i) {
            const auto a=poly[i],b=poly[(i+1)%poly.size()];
            const auto ha=relative_height(a),hb=relative_height(b);
            const bool ia=above?ha>=y:ha<=y,ib=above?hb>=y:hb<=y;
            if(ia)out.push_back(a);
            if(ia!=ib) {
                const float t=float((y-ha)/(hb-ha));
                out.push_back({a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,a.z+(b.z-a.z)*t});
            }
        }
        return out;
    };
    bool centre=false;
    const float low_x=std::min(feet.x,destination.x)-radius-.001f;
    const float high_x=std::max(feet.x,destination.x)+radius+.001f;
    const float low_z=std::min(feet.z,destination.z)-radius-.001f;
    const float high_z=std::max(feet.z,destination.z)+radius+.001f;
    for(const auto &f:faces) {
        if(f.count<3 || f.count>6)return false;
        // Spatial cells are deliberately coarse and can contain thousands of
        // unrelated triangles. Only polygons touching the swept disk's bounds
        // can cover its centre or conceal a boundary inside that disk. Keep
        // intersecting large polygons intact; do not clip or sample coverage.
        float min_x=INFINITY,max_x=-INFINITY,min_z=INFINITY,max_z=-INFINITY;
        for(unsigned k=0;k<f.count;++k) {
            min_x=std::min(min_x,f.points[k].x);max_x=std::max(max_x,f.points[k].x);
            min_z=std::min(min_z,f.points[k].z);max_z=std::max(max_z,f.points[k].z);
        }
        if(max_x<low_x || min_x>high_x || max_z<low_z || min_z>high_z)continue;
        std::vector<Point> poly(f.points.begin(),f.points.begin()+f.count);
        poly=clip_height(std::move(poly),-step_height,true);
        poly=clip_height(std::move(poly),step_height,false);
        if(poly.size()<3)continue;
        double area=0;
        for(size_t i=1;i+1<poly.size();++i)area+=cross(poly[0],poly[i],poly[i+1]);
        if(std::abs(area)<1e-9)continue;
        if(area<0)std::reverse(poly.begin(),poly.end());
        bool inside=true;
        for(size_t i=0;i<poly.size();++i)
            inside &= cross(poly[i],poly[(i+1)%poly.size()],feet)>=-1e-8;
        centre |= inside;
        polygons.push_back(std::move(poly));
    }
    if(!centre)return false;
    // A swept disk is inside a polygon union iff its starting centre is covered
    // and no exposed union boundary enters its capsule. Clip each edge against every
    // other polygon, offset infinitesimally outward so duplicate/same-side
    // edges cannot conceal a real outside boundary or a hole.
    for(size_t i=0;i<polygons.size();++i)for(size_t e=0;e<polygons[i].size();++e) {
        const auto a=polygons[i][e],b=polygons[i][(e+1)%polygons[i].size()];
        const double dx=b.x-a.x,dz=b.z-a.z,length=std::hypot(dx,dz);
        if(length<1e-8)continue;
        auto close=[&](double lo,double hi) {
            auto point_distance=[](double x,double z,double ax,double az,double bx,double bz) {
                const double vx=bx-ax,vz=bz-az,n=vx*vx+vz*vz;
                const double t=n>1e-16?std::clamp(((x-ax)*vx+(z-az)*vz)/n,0.,1.):0;
                return std::hypot(x-ax-t*vx,z-az-t*vz);
            };
            const double ax=a.x+lo*dx,az=a.z+lo*dz,bx=a.x+hi*dx,bz=a.z+hi*dz;
            const double den=(bx-ax)*path_z-(bz-az)*path_x;
            if(std::abs(den)>1e-12) {
                const double ex=feet.x-ax,ez=feet.z-az;
                const double t=(ex*path_z-ez*path_x)/den,u=(ex*(bz-az)-ez*(bx-ax))/den;
                if(t>=0 && t<=1 && u>=0 && u<=1)return true;
            }
            return std::min({point_distance(feet.x,feet.z,ax,az,bx,bz),
                             point_distance(destination.x,destination.z,ax,az,bx,bz),
                             point_distance(ax,az,feet.x,feet.z,destination.x,destination.z),
                             point_distance(bx,bz,feet.x,feet.z,destination.x,destination.z)})<radius-1e-5;
        };
        if(!close(0,1))continue;
        const double offset_x=dz/length*1e-4,offset_z=-dx/length*1e-4;
        std::vector<std::pair<double,double>> covered;
        for(size_t j=0;j<polygons.size();++j)if(i!=j) {
            double lo=0,hi=1;
            for(size_t k=0;k<polygons[j].size() && lo<=hi;++k) {
                const auto c=polygons[j][k],d=polygons[j][(k+1)%polygons[j].size()];
                const auto start=cross(c,d,a)+double(d.x-c.x)*offset_z-double(d.z-c.z)*offset_x;
                const auto delta=cross(c,d,b)-cross(c,d,a);
                if(std::abs(delta)<1e-12) { if(start<0)hi=-1; }
                else if(delta>0)lo=std::max(lo,-start/delta);
                else hi=std::min(hi,-start/delta);
            }
            if(lo<=hi)covered.emplace_back(lo,hi);
        }
        std::sort(covered.begin(),covered.end());
        double end=0;
        for(auto [lo,hi]:covered) {
            if(lo>end+1e-8 && close(end,lo))return false;
            end=std::max(end,hi);
        }
        if(end<1-1e-8 && close(end,1))return false;
    }
    return true;
}
void from_json(const Json &j, SupportPatch &patch) {
    SupportPatch p;
    p.id = j.at("id");
    require((p.id & 0xff00000000000000ULL) == support_id_namespace, "Invalid support ID namespace");
    p.name = j.at("name");
    p.chunk = j.at("chunk");
    require(p.name.size() <= 32768 && p.chunk.size() <= 1024, "Invalid support source name");
    p.row = j.at("row");
    p.shape = j.at("shape");
    p.resource_group = j.value("resource_group", std::uint64_t{});
    p.activation = j.at("activation");
    p.provenance = j.at("provenance");
    require(p.activation.is_object() && p.provenance.is_object() &&
                j.at("encoding") == "le-f32-nav104-point12-v1", "Invalid support metadata");
    p.faces = unpacked<NavigationFace>(j.at("faces"), support_byte_budget);
    p.collision = unpacked<Point>(j.at("collision"), support_byte_budget);
    require(p.collision.size() % 3 == 0 &&
                p.faces.size() * sizeof(NavigationFace) + p.collision.size() * sizeof(Point) <= support_byte_budget,
            "Support geometry budget exceeded");
    for (const auto &face : p.faces) {
        require(valid_support_face(face),"Invalid support face");
        for (auto neighbour : face.neighbours)
            require(neighbour >= -1 && neighbour < std::int64_t(p.faces.size()), "Invalid support adjacency");
    }
    for (auto vertex : p.collision)
        require(valid(vertex), "Invalid support collision");
    patch = std::move(p);
}
} // namespace endfield_map::assets
