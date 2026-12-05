#include "supports.hpp"
#include "prefab_supports.hpp"
#include "traversal/jump.hpp"
#include <atomic>
#include <future>
#include <thread>

namespace endfield_map::assets {
// The static collision cache was previously used only for obstruction tests.
// Authored NavMesh can omit perfectly physical standing surfaces on ordinary
// scene meshes. Recover those from the same base-partition collider resources;
// never infer a bridge from endpoints or promote a conditional dynamic model.
void Installation::static_supports(Scene &scene, const Cancel &cancel) {
    auto &counts = scene.support_diagnostics["static"];
    counts = {{"complete", false}, {"generator_revision", support_generator_revision}};
    const auto info = levels.find(scene.id);
    require(info != levels.end() && info->second.valid && !info->second.grids.empty(),
            "Missing static support scene grids");
    const auto physics = read_prefab_support_physics_policy(*this, cancel);
    const auto world = info->second.seamless ? scene.id.substr(0, scene.id.find('_')) : scene.id;
    const auto prefix = "Data/Streaming/PC/" + world + "/Streaming/";
    const std::string hashes = "Data/ExtendData/Main/StringPathHash.bin";
    std::set<std::string> required{hashes};
    for (auto [x, z] : info->second.grids)
        for (const auto *kind : {"Init", "Streaming"})
            required.insert(prefix + kind + "ChunkData_" + std::to_string(x) + "_" + std::to_string(z) +
                            "_0_0.bytes");
    std::map<std::string, FileEntry> sources;
    auto locate = [&] {
        for (const auto &[group, index] : indexes) {
            cancellation(cancel);
            auto catalog = read_catalog(data, index, [&](const auto &name) { return required.contains(name); });
            if (catalog.files.empty()) continue;
            require(catalog.version == version, "Static support catalog version changed");
            for (auto &[name, entry] : catalog.files) sources.emplace(name, std::move(entry));
        }
    };
    locate();
    auto decode = [](const FileEntry &entry) {
        auto raw = entry.read(); Cursor r(raw); const auto size = r.get<unsigned>();
        return lz4_decode(r.take(raw.size() - 4), size, true);
    };
    struct Instance { SupportShape shape; std::string chunk; };
    std::vector<Instance> instances;
    auto count = [&](const char *key, size_t n = 1) { counts[key] = counts.value(key, size_t{}) + n; };
    for (auto [x, z] : info->second.grids) {
        cancellation(cancel);
        const auto suffix = "ChunkData_" + std::to_string(x) + "_" + std::to_string(z) + "_0_0.bytes";
        const auto init = sources.find(prefix + "Init" + suffix), stream = sources.find(prefix + "Streaming" + suffix);
        if (init == sources.end() || stream == sources.end()) { count("missing_chunks"); continue; }
        try {
            auto shapes = support_shapes(decode(init->second), decode(stream->second), counts, cancel, physics);
            for (auto &shape : shapes) {
                // Match the existing full-solid static cache exactly. Singles
                // and option combinations it cannot represent are not promoted.
                if (!static_support_collider(shape, physics)) continue;
                instances.push_back({std::move(shape), stream->first});
            }
            count("chunks");
        } catch (const std::exception &e) {
            cancellation(cancel); count("failed_chunks"); counts["last_chunk_error"] = e.what();
        }
    }
    std::set<std::uint64_t> wanted;
    for (const auto &i : instances) if (!i.shape.collider.box) wanted.insert(i.shape.collider.mesh);
    const auto paths = collision_paths(sources.at(hashes).read(256u * 1024 * 1024), wanted);
    required.clear();
    for (const auto &[key, path] : paths)
        if (auto bundle = collision_assets.find(path); bundle != collision_assets.end()) required.insert(bundle->second);
    locate();
    std::map<std::uint64_t, std::vector<const Instance *>> by_mesh;
    for (const auto &i : instances) by_mesh[i.shape.collider.box ? 0 : i.shape.collider.mesh].push_back(&i);
    std::vector<SupportPatch> patches;
    size_t bytes = 0;
    for (const auto &[key, rows] : by_mesh) {
        cancellation(cancel);
        std::vector<Point> mesh;
        std::string path;
        try {
            if (!key) mesh = collision_box();
            else {
                path = paths.at(key); const auto split = path.rfind("##");
                require(split != path.npos, "Invalid static support mesh path");
                mesh = collision_mesh(unpack_vfs(sources.at(collision_assets.at(path)).read()), path.substr(split + 2));
            }
        } catch (const std::exception &e) {
            cancellation(cancel); count("omitted_mesh_instances", rows.size()); counts["last_mesh_error"] = e.what();
            continue;
        }
        for (const auto *instance : rows) {
            cancellation(cancel);
            const auto &s = instance->shape;
            std::vector<Point> solid;
            solid.reserve(mesh.size());
            for (auto p : mesh) solid.push_back(collision_transform(s.collider, p));
            SupportPatch patch;
            patch.faces = support_faces(solid, cancel);
            // Recover constructed standing planes. A tiny facet on a curved
            // rock is not a floor plane merely because its normal points up.
            // Connected coplanar facets share the area test, so subdivision
            // density never excludes a genuinely flat floor or ramp.
            const auto radius=traversal::Movement{}.body_radius;
            count("small_nonstanding_plane_faces",prune_small_planar_supports(
                patch.faces,3.14159265358979323846f*radius*radius,cancel));
            if (patch.faces.empty()) continue;
            patch.id = support_id(scene.id, instance->chunk, s.row, s.shape);
            patch.name = s.name; patch.chunk = instance->chunk; patch.row = s.row; patch.shape = s.shape;
            patch.activation = {{"kind", "always"}};
            // A merged static actor can contain thousands of property keys.
            // Per-shape copies of that list dwarf the actual floor geometry.
            patch.provenance = {{"kind", s.provenance.at("kind")}, {"physics_layer", s.physics_layer},
                {"flags",s.flags},{"shape_flags",s.layer},{"shape_tag",s.tag}};
            patch.provenance["source"] = "authored-static-base-partition";
            patch.provenance["navigation_only"] = true;
            patch.provenance["mesh_path"] = path;
            patch.provenance["mesh_key"] = key;
            patch.provenance["generator_revision"] = support_generator_revision;
            patch.provenance["collision_role"] = "standing-footprint; full-solid-in-static-cache";
            // Full standing topology is needed for footprint clearance even
            // after faces already covered by NavMesh are pruned. Walls and
            // undersides remain in the existing static obstacle cache.
            for (const auto &face : patch.faces)
                for (unsigned i = 0; i < 3; ++i) patch.collision.push_back(face.points[i]);
            merge_coplanar_support_faces(patch.faces,cancel);
            bytes += patch.faces.size() * sizeof(NavigationFace) + patch.collision.size() * sizeof(Point);
            require(bytes <= 2 * support_byte_budget, "Static support extraction budget exceeded");
            patches.push_back(std::move(patch));
        }
    }
    count("candidate_patches", patches.size());
    Geometry restricted;
    for(const auto &face:scene.geometry.faces)if(face.area)restricted.faces.push_back(face);
    if(!restricted.faces.empty()) {
        // Keep the full physical footprint where ordinary navigation merely
        // duplicates it, but never restore authored water/forbidden areas
        // through the footprint union used to join two recovered floors.
        remove_covered_support_faces(patches,restricted,counts,cancel,.2f,0.f,true);
        for(auto &patch:patches) {
            patch.collision.clear();
            for(const auto &face:patch.faces)for(unsigned k=1;k+1<face.count;++k)
                for(auto p:{face.points[0],face.points[k],face.points[k+1]})patch.collision.push_back(p);
            merge_coplanar_support_faces(patch.faces,cancel);
        }
    }
    // NavMesh is voxelized and eroded for the agent, while the physical mesh
    // reaches the actual edges. Prune its already-represented rim as well; this
    // is only a removal tolerance and never creates or widens a support face.
    remove_covered_support_faces(patches, scene.geometry, counts, cancel, .2f, .41f, true);
    std::atomic<size_t> next_patch=0, no_standing_sample=0;
    auto filter_patch=[&](SupportPatch &patch) {
        cancellation(cancel);
        if(patch.faces.empty())return;
        merge_coplanar_support_faces(patch.faces,cancel);
        const SupportFootprintIndex footprint(patch.collision,cancel);
        std::vector<Point> uncovered_triangles;
        for(const auto &face:patch.faces)for(unsigned k=1;k+1<face.count;++k)
            for(auto p:{face.points[0],face.points[k],face.points[k+1]})uncovered_triangles.push_back(p);
        const SupportFootprintIndex uncovered(uncovered_triangles,cancel);
        const auto radius=traversal::Movement{}.body_radius;
        auto useful=[&](Point p) {
            // Do not generate graph nodes for thin subtraction slivers whose
            // footprint is already predominantly represented by authored nav.
            // Test the union, so a tessellated real missing floor still fits.
            return (uncovered.contains(p,radius) || uncovered.contains_steps(p,radius,.39f)) &&
                   (footprint.contains(p,radius) || footprint.contains_steps(p,radius,.39f));
        };
        std::erase_if(patch.faces,[&](const auto &face) {
            double area=0;
            for(unsigned k=1;k+1<face.count;++k) {
                const auto a=face.points[0],b=face.points[k],c=face.points[k+1];
                area+=std::abs(double(b.x-a.x)*(c.z-a.z)-double(b.z-a.z)*(c.x-a.x))*.5;
            }
            if(area<.0001) {++no_standing_sample;return true;}
            Point center{};
            for(unsigned k=0;k<face.count;++k) {
                center.x+=face.points[k].x/face.count;center.y+=face.points[k].y/face.count;
                center.z+=face.points[k].z/face.count;
            }
            if(useful(center))return false;
            // Match the planner's existing centre refinement. This discards
            // decorative ledges with no usable standing sample, not triangles
            // simply because their own inradius is small.
            for(unsigned k=0;k<face.count;++k) {
                const auto a=face.points[k],b=face.points[(k+1)%face.count];
                for(auto anchor:{a,Point{(a.x+b.x)*.5f,(a.y+b.y)*.5f,(a.z+b.z)*.5f}})
                    for(float t:{.25f,.5f,.75f,1.f}) {
                        Point p{center.x+t*(anchor.x-center.x),center.y+t*(anchor.y-center.y),
                                center.z+t*(anchor.z-center.z)};
                        if(useful(p))return false;
                    }
            }
            ++no_standing_sample;return true;
        });
        // Filtering invalidates local triangle neighbours. Regenerate through
        // the same winding/adjacency builder without changing the footprint.
        std::vector<Point> retained;
        for(const auto &face:patch.faces)for(unsigned k=1;k+1<face.count;++k)
            for(auto p:{face.points[0],face.points[k],face.points[k+1]})retained.push_back(p);
        patch.faces=support_faces(retained,cancel);
        merge_coplanar_support_faces(patch.faces,cancel);
    };
    const unsigned workers=std::min(6u,std::max(1u,std::thread::hardware_concurrency()));
    std::vector<std::future<void>> jobs;
    for(unsigned i=0;i<workers;++i)jobs.push_back(std::async(std::launch::async,[&] {
        for(auto index=next_patch.fetch_add(1);index<patches.size();index=next_patch.fetch_add(1))
            filter_patch(patches[index]);
    }));
    std::exception_ptr failure;
    for(auto &job:jobs)try {job.get();}catch(...) {if(!failure)failure=std::current_exception();}
    if(failure)std::rethrow_exception(failure);
    count("no_standing_sample_faces",no_standing_sample.load());
    counts["footprint_workers"]=workers;
    std::erase_if(patches, [](const auto &p) { return p.faces.empty(); });
    deduplicate_support_patches(patches, counts, cancel);
    bytes = 0;
    auto size = [](const auto &p) {
        return p.faces.size() * sizeof(NavigationFace) + p.collision.size() * sizeof(Point) +
               p.activation.dump().size() + p.provenance.dump().size() + p.name.size() + p.chunk.size() + 256;
    };
    for (const auto &p : patches) { bytes += size(p); count("faces", p.faces.size()); }
    counts["payload_bytes"] = bytes;
    // Dynamic and recovered static layers have independent bounded budgets.
    // A scene with a large existing dynamic layer must not lose every new
    // static floor simply because that unrelated layer used most of its cap.
    require(bytes <= support_byte_budget, "Static support worker payload exceeds budget");
    for (const auto &p : scene.supports) bytes += size(p);
    counts["combined_payload_bytes"] = bytes;
    count("patches", patches.size());
    for (auto &p : patches) scene.supports.push_back(std::move(p));
    std::sort(scene.supports.begin(), scene.supports.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
    counts["complete"] = counts.value("missing_chunks", 0) == 0 && counts.value("failed_chunks", 0) == 0 &&
                         counts.value("omitted_mesh_instances", 0) == 0 && counts.value("unsupported_bodies", 0) == 0;
    // Totals describe the payload actually delivered to the worker/runtime.
    size_t faces = 0, triangles = 0;
    for (const auto &p : scene.supports) { faces += p.faces.size(); triangles += p.collision.size() / 3; }
    scene.support_diagnostics["patches"] = scene.supports.size();
    scene.support_diagnostics["faces"] = faces;
    scene.support_diagnostics["collision_triangles"] = triangles;
    scene.support_diagnostics["estimated_payload_bytes"] = bytes;
}
} // namespace endfield_map::assets
