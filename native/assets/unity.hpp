#pragma once
#include "archive.hpp"
namespace endfield_map::assets {
struct TypeNode {
    std::string type, name;
    int size = -1;
    unsigned flags = 0, level = 0;
    std::vector<size_t> children;
};
struct UnityType {
    int class_id = 0;
    std::vector<TypeNode> nodes;
};
struct UnityObject {
    std::int64_t id;
    size_t offset, size, type;
};
class SerializedFile {
    View bytes;
    std::vector<UnityType> types;
    bool big = false;

  public:
    unsigned format = 0;
    std::string unity_version;
    std::vector<UnityObject> objects;
    // External PPtr file IDs are one-based indices into this serialized table.
    std::vector<std::string> external_names;
    explicit SerializedFile(View);
    int class_id(const UnityObject &object) const {
        return types.at(object.type).class_id;
    }
    Json read(const UnityObject &) const;
    // Read selected top-level fields from the embedded TypeTree. Stops at the
    // final requested field; unrelated managed-reference tails are not parsed.
    Json read_fields(const UnityObject &, const std::vector<std::string> &) const;
};
Json bundle_objects(const BundleFiles &, int class_id);
} // namespace endfield_map::assets
