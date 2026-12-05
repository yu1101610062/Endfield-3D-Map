#include "bridges.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <numbers>

namespace endfield_map::assets {
namespace {
using Id = std::int64_t;
using Matrix = std::array<std::array<double, 4>, 4>;
Matrix identity() {
    Matrix m{};
    for (int i = 0; i < 4; ++i)
        m[i][i] = 1;
    return m;
}
Matrix multiply(const Matrix &a, const Matrix &b) {
    Matrix m{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k)
                m[i][j] += a[i][k] * b[k][j];
    return m;
}
bool finite(Point p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
Point point(const Json &j) {
    Point p{j.at("x"), j.at("y"), j.at("z")};
    require(finite(p), "Nonfinite bridge coordinate");
    return p;
}
void scale_valid(Point scale) {
    require(finite(scale) && scale.x > 0 && scale.y > 0 && scale.z > 0 && scale.x <= 100 && scale.y <= 100 &&
                scale.z <= 100,
            "Unsupported bridge scale");
}
Matrix quaternion(const Json &q) {
    double x = q.at("x"), y = q.at("y"), z = q.at("z"), w = q.at("w");
    double n = x * x + y * y + z * z + w * w;
    require(std::isfinite(n) && n > 1e-12, "Invalid bridge quaternion");
    Matrix m = identity();
    m[0][0] = 1 - 2 * (y * y + z * z) / n;
    m[0][1] = 2 * (x * y - z * w) / n;
    m[0][2] = 2 * (x * z + y * w) / n;
    m[1][0] = 2 * (x * y + z * w) / n;
    m[1][1] = 1 - 2 * (x * x + z * z) / n;
    m[1][2] = 2 * (y * z - x * w) / n;
    m[2][0] = 2 * (x * z - y * w) / n;
    m[2][1] = 2 * (y * z + x * w) / n;
    m[2][2] = 1 - 2 * (x * x + y * y) / n;
    return m;
}
Matrix trs(Matrix rotation, Point position, Point scale) {
    require(finite(position), "Invalid bridge position");
    scale_valid(scale);
    std::array<double, 3> s{scale.x, scale.y, scale.z}, p{position.x, position.y, position.z};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j)
            rotation[i][j] *= s[j];
        rotation[i][3] = p[i];
    }
    return rotation;
}
Matrix euler(Point rotation) {
    require(finite(rotation), "Invalid bridge Euler angles");
    double x = rotation.x * std::numbers::pi / 180, y = rotation.y * std::numbers::pi / 180,
           z = rotation.z * std::numbers::pi / 180;
    auto rx = identity(), ry = identity(), rz = identity();
    rx[1][1] = rx[2][2] = std::cos(x);
    rx[1][2] = -std::sin(x);
    rx[2][1] = std::sin(x);
    ry[0][0] = ry[2][2] = std::cos(y);
    ry[0][2] = std::sin(y);
    ry[2][0] = -std::sin(y);
    rz[0][0] = rz[1][1] = std::cos(z);
    rz[0][1] = -std::sin(z);
    rz[1][0] = std::sin(z);
    // Unity's Euler order is Z, X, Y for column vectors.
    return multiply(ry, multiply(rx, rz));
}
Point transform(const Matrix &m, Point p) {
    std::array<double, 4> v{p.x, p.y, p.z, 1}, out{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 4; ++j)
            out[i] += m[i][j] * v[j];
    Point result{float(out[0]), float(out[1]), float(out[2])};
    require(finite(result), "Bridge transform overflow");
    return result;
}
Id local_reference(const Json &j) {
    require(j.at("m_FileID").get<int>() == 0, "External bridge hierarchy reference");
    return j.at("m_PathID").get<Id>();
}
bool enabled(const Json &j) {
    if (j.is_boolean())
        return j.get<bool>();
    return j.get<int>() != 0;
}
std::string navigation_path(const Json &j) {
    auto path = j.get<std::string>();
    std::replace(path.begin(), path.end(), '\\', '/');
    std::transform(path.begin(), path.end(), path.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    // NavMeshMoveableSurface owns the reference. Authored surfaces may live
    // under Interactive or other navmesh subdirectories; the directory name
    // does not describe a different navigation capability. The resolved asset
    // still has to contain exactly one supported NavMeshData object below.
    require(path.starts_with("assets/beyond/dynamicassets/gameplay/ai/navmesh/") &&
                path.ends_with(".asset") && path.find("..") == path.npos,
            "Unsupported bridge navigation path");
    return path;
}
} // namespace

DoorVolume door_envelope(const Json &shape, Point position, Point rotation, Point scale) {
    require(shape.at("shape").get<int>() == 1, "Door model has no authored box envelope");
    auto size = point(shape.at("size"));
    require(size.x > 0 && size.y > 0 && size.z > 0 && size.x < 1000 && size.y < 1000 && size.z < 1000,
            "Invalid door envelope");
    auto world = trs(euler(rotation), position, scale);
    DoorVolume box;
    box.center = transform(world, point(shape.at("center")));
    std::array<float, 3> half{size.x * .5f, size.y * .5f, size.z * .5f};
    for (int k = 0; k < 3; ++k) {
        box.axes[k] = {float(world[0][k] * half[k]), float(world[1][k] * half[k]),
                       float(world[2][k] * half[k])};
        const auto v = box.axes[k];
        require(finite(v) && std::hypot(v.x, v.y, v.z) > .0001f && std::hypot(v.x, v.y, v.z) < 500,
                "Invalid transformed door envelope");
    }
    return box;
}
std::vector<DoorVolume> door_volumes(const BundleFiles &prefab, Point position, Point rotation, Point scale,
                                   bool model_root_replaced) {
    const auto instance = trs(euler(rotation), position, scale);
    std::vector<DoorVolume> result;
    for (const auto &[name, bytes] : prefab) {
        if (name.ends_with(".resS") || name.ends_with(".resource"))
            continue;
        SerializedFile file(bytes);
        std::map<Id, Json> transforms, objects;
        std::map<Id, Id> by_object;
        std::vector<Json> colliders;
        for (const auto &o : file.objects) {
            int type = file.class_id(o);
            if (type != 1 && type != 4 && type != 65)
                continue;
            auto tree = file.read(o);
            if (type == 1)
                objects.emplace(o.id, std::move(tree));
            if (type == 4) {
                require(by_object.emplace(local_reference(tree.at("m_GameObject")), o.id).second,
                        "Duplicate door transform");
                transforms.emplace(o.id, std::move(tree));
            }
            if (type == 65 && enabled(tree.at("m_Enabled")) && !enabled(tree.at("m_IsTrigger")) &&
                (tree.value("m_ColliderOptions", 0) == 0 || tree.value("m_ColliderOptions", 0) == 4))
                colliders.push_back(std::move(tree));
        }
        for (const auto &c : colliders) {
            Matrix hierarchy = identity();
            std::set<Id> visited;
            bool active = true;
            for (Id id = by_object.at(local_reference(c.at("m_GameObject"))); id;) {
                require(visited.size() < 128 && visited.insert(id).second, "Cyclic door hierarchy");
                const auto &t = transforms.at(id);
                active &= enabled(objects.at(local_reference(t.at("m_GameObject"))).at("m_IsActive"));
                auto parent=local_reference(t.at("m_Father"));
                if(parent || !model_root_replaced)
                    hierarchy = multiply(trs(quaternion(t.at("m_LocalRotation")), point(t.at("m_LocalPosition")),
                                         point(t.at("m_LocalScale"))),
                                     hierarchy);
                id = parent;
            }
            if (!active)
                continue;
            auto world = multiply(instance, hierarchy);
            auto size = point(c.at("m_Size"));
            require(size.x > 0 && size.y > 0 && size.z > 0, "Invalid door box");
            DoorVolume box;
            box.center = transform(world, point(c.at("m_Center")));
            const std::array<float, 3> half{size.x * .5f, size.y * .5f, size.z * .5f};
            for (int k = 0; k < 3; ++k) {
                box.axes[k] = {float(world[0][k] * half[k]), float(world[1][k] * half[k]),
                               float(world[2][k] * half[k])};
                const auto v = box.axes[k];
                require(finite(v) && std::hypot(v.x, v.y, v.z) > .0001f && std::hypot(v.x, v.y, v.z) < 500,
                        "Invalid transformed door size");
            }
            for (int a = 0; a < 3; ++a)
                for (int b = a + 1; b < 3; ++b) {
                    const auto u = box.axes[a], v = box.axes[b];
                    require(std::abs(u.x * v.x + u.y * v.y + u.z * v.z) <
                                .001f * std::hypot(u.x, u.y, u.z) * std::hypot(v.x, v.y, v.z),
                            "Sheared door box unsupported");
                }
            result.push_back(box);
        }
    }
    require(!result.empty() && result.size() <= 128, "No supported closed-door box colliders");
    return result;
}
DoorVolume navigation_obstacle_box(const Json &obstacle,Point position,Point rotation,Point scale) {
    require(obstacle.at("obstacleShape")==0,"Unsupported navigation obstacle shape");
    auto vector=[](const Json &a) {require(a.is_array() && a.size()==3,"Invalid obstacle vector");
        Point p{a[0],a[1],a[2]};require(finite(p),"Invalid obstacle coordinate");return p;};
    const auto size=vector(obstacle.at("size"));
    require(size.x>0 && size.y>0 && size.z>0 && size.x<1000 && size.y<1000 && size.z<1000,
            "Invalid navigation obstacle dimensions");
    auto world=multiply(trs(euler(rotation),position,scale),
                        trs(euler(vector(obstacle.at("localRotation"))),vector(obstacle.at("localCenter")),{1,1,1}));
    DoorVolume box;box.center=transform(world,{});
    const std::array<float,3> half{size.x*.5f,size.y*.5f,size.z*.5f};
    for(int k=0;k<3;++k)box.axes[k]={float(world[0][k]*half[k]),float(world[1][k]*half[k]),float(world[2][k]*half[k])};
    // OBB gates cannot represent shear from rotated non-uniform scaling.
    for(int i=0;i<3;++i)for(int k=i+1;k<3;++k) {
        const auto a=box.axes[i],b=box.axes[k];
        require(std::abs(a.x*b.x+a.y*b.y+a.z*b.z)<=1e-4f*std::hypot(a.x,a.y,a.z)*std::hypot(b.x,b.y,b.z),
                "Sheared navigation obstacle unsupported");
    }
    return box;
}

BridgeGeometry bridge_navigation(const BundleFiles &prefab,
                                 const std::function<BundleFiles(const std::string &)> &resolve,
                                 Point instance_position, Point instance_euler, Point instance_scale,
                                 bool allow_inactive, bool model_root_replaced) {
    const Matrix instance = trs(euler(instance_euler), instance_position, instance_scale);
    BridgeGeometry out;
    bool found = false;
    for (const auto &[name, bytes] : prefab) {
        if (name.ends_with(".resS") || name.ends_with(".resource"))
            continue;
        SerializedFile file(bytes);
        std::map<Id, Json> game_objects, transforms;
        std::map<Id, Id> transform_for_game_object;
        std::vector<Json> components;
        for (const auto &object : file.objects) {
            auto type = file.class_id(object);
            if (type != 1 && type != 4 && type != 114)
                continue;
            auto tree = file.read(object);
            if (type == 1)
                game_objects.emplace(object.id, std::move(tree));
            else if (type == 4) {
                auto go = local_reference(tree.at("m_GameObject"));
                require(go && transform_for_game_object.emplace(go, object.id).second,
                        "Ambiguous bridge Transform");
                transforms.emplace(object.id, std::move(tree));
            } else if (tree.contains("navmeshDataPath"))
                components.push_back(std::move(tree));
        }
        for (const auto &component : components) {
            require(!found, "Ambiguous bridge navigation surfaces");
            require(enabled(component.at("m_Enabled")) && enabled(component.at("snapLink")),
                    "Bridge navigation snapping is disabled");
            auto path = navigation_path(component.at("navmeshDataPath"));
            require(component.at("navmeshDataType").get<int>() == 0, "Unsupported bridge navigation type");
            auto go = local_reference(component.at("m_GameObject"));
            auto it = transform_for_game_object.find(go);
            require(it != transform_for_game_object.end(), "Missing bridge Transform");
            Matrix hierarchy = identity();
            std::set<Id> visited;
            for (Id id = it->second; id;) {
                require(visited.size() < 128 && visited.insert(id).second, "Cyclic bridge hierarchy");
                auto ti = transforms.find(id);
                require(ti != transforms.end(), "Missing bridge ancestor");
                const auto &t = ti->second;
                auto gi = game_objects.find(local_reference(t.at("m_GameObject")));
                require(gi != game_objects.end() && (allow_inactive || enabled(gi->second.at("m_IsActive"))),
                        "Inactive bridge ancestor");
                auto local = trs(quaternion(t.at("m_LocalRotation")), point(t.at("m_LocalPosition")),
                                 point(t.at("m_LocalScale")));
                auto parent=local_reference(t.at("m_Father"));
                if(parent || !model_root_replaced)hierarchy = multiply(local, hierarchy);
                id = parent;
            }
            auto world = multiply(instance, hierarchy);
            auto nav = bundle_objects(resolve(path), 238);
            require(nav.size() == 1, "Expected one movable navigation object");
            // VAND vertices are local to BridgeRoot. NavMeshData.m_Position and
            // m_Rotation describe the original bake, not an additional instance
            // transform. Applying them again displaces the bridge a second time.
            out.faces = navigation_faces(navigation_tiles(nav.front()));
            require(!out.faces.empty() && out.faces.size() <= 4096, "Invalid bridge navigation size");
            for (auto &face : out.faces)
                for (unsigned k = 0; k < face.count; ++k)
                    face.points[k] = transform(world, face.points[k]);
            out.snap_extent_local = point(component.at("snapExtent"));
            auto extent = out.snap_extent_local;
            require(extent.x > 0 && extent.y > 0 && extent.z > 0 && extent.x <= 10 && extent.y <= 10 &&
                        extent.z <= 10,
                    "Invalid bridge snap extent");
            std::array<double, 3> e{extent.x, extent.y, extent.z}, bounds{};
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    bounds[i] += std::abs(world[i][j]) * e[j];
            out.snap_extent = {float(bounds[0]), float(bounds[1]), float(bounds[2])};
            require(finite(out.snap_extent) && out.snap_extent.x <= 4 && out.snap_extent.y <= 4 &&
                        out.snap_extent.z <= 4,
                    "Unsupported bridge snap extent");
            found = true;
        }
    }
    require(found, "Missing authored bridge navigation");
    return out;
}
} // namespace endfield_map::assets
