#include "packet.hpp"
#include "scene.hpp"
namespace endfield_map::assets {
namespace {
template<class T> Json packed(const std::vector<T> &values) {
    Bytes bytes(values.size()*sizeof(T));
    if(!bytes.empty())std::memcpy(bytes.data(),values.data(),bytes.size());
    return Json::binary(std::move(bytes));
}
}
Json scene_packet(const Scene &scene,const std::function<bool()> &cancelled) {
    auto mesh=make_mesh(scene.geometry,cancelled);
    auto packet=scene_metadata(scene);
    packet["mesh"]={{"triangles",packed(mesh.triangles)},{"lines",packed(mesh.lines)},
        {"sides",packed(mesh.sides)},
        {"bounds",{mesh.low.x,mesh.low.y,mesh.low.z,mesh.high.x,mesh.high.y,mesh.high.z}}};
    packet["navigation"]={{"faces",packed(navigation_faces(scene.geometry))},
        {"triangles",packed(scene.geometry.triangles)},{"owners",packed(scene.geometry.triangle_faces)}};
    return packet;
}
Bytes encode_scene_packet(const Scene &scene,const std::function<bool()> &cancelled) {
    auto packet=scene_packet(scene,cancelled);
    cancellation(cancelled);
    auto raw=Json::to_cbor(packet);
    packet=Json();
    return encode_packet(std::move(raw),{},cancelled);
}
}
