// Unity serialization layout cross-checked with UnityPy (MIT). Only the data
// formats used by the map are interpreted; there is no embedded Python runtime.
#include "unity.hpp"
#include "unity_strings.hpp"

namespace endfield_map::assets {
namespace {
size_t count(Cursor &r, size_t maximum = 1000000) {
    return checked_size(r.get<std::uint32_t>(), maximum);
}
std::string tree_string(View table, std::uint32_t offset) {
    if (offset & 0x80000000) {
        auto it = unity_common_strings.find(offset & 0x7fffffff);
        if (it == unity_common_strings.end())
            throw std::runtime_error("Unknown Unity common string " + std::to_string(offset & 0x7fffffff));
        return it->second;
    }
    Cursor r(table);
    r.seek(offset);
    return r.cstr();
}
std::vector<TypeNode> type_tree(Cursor &r, unsigned version) {
    const auto n = count(r, 100000), length = count(r, 16 * 1024 * 1024);
    const size_t stride = version >= 19 ? 32 : 24;
    auto raw = r.take(n * stride), strings = r.take(length);
    Cursor nodes(raw, r.big);
    std::vector<TypeNode> result;
    result.reserve(n);
    std::vector<size_t> parents;
    for (size_t i = 0; i < n; ++i) {
        nodes.skip(2);
        auto level = nodes.get<std::uint8_t>();
        nodes.skip(1);
        auto type = nodes.get<std::uint32_t>(), name = nodes.get<std::uint32_t>();
        auto size = nodes.get<std::int32_t>();
        nodes.skip(4);
        auto flags = nodes.get<std::uint32_t>();
        if (version >= 19)
            nodes.skip(8);
        require(level <= parents.size() && (i || !level), "Invalid TypeTree depth");
        result.push_back({tree_string(strings, type), tree_string(strings, name), size, flags, level, {}});
        parents.resize(level);
        if (level)
            result[parents.back()].children.push_back(i);
        parents.push_back(i);
    }
    return result;
}
class TreeReader {
    Cursor r;
    const std::vector<TypeNode> &nodes;
    size_t budget = 4000000;
    Json value(size_t i, int depth) {
        require(depth < 64 && budget, "Unity object budget exceeded");
        --budget;
        const auto &n = nodes.at(i);
        const auto &t = n.type;
        bool align = (n.flags & 0x4000) != 0;
        Json out;
        if (t == "SInt8")
            out = r.get<std::int8_t>();
        else if (t == "UInt8" || t == "char")
            out = r.get<std::uint8_t>();
        else if (t == "bool")
            out = r.get<std::uint8_t>() != 0;
        else if (t == "short" || t == "SInt16")
            out = r.get<std::int16_t>();
        else if (t == "unsigned short" || t == "UInt16")
            out = r.get<std::uint16_t>();
        else if (t == "int" || t == "SInt32")
            out = r.get<std::int32_t>();
        else if (t == "unsigned int" || t == "UInt32" || t == "Type*")
            out = r.get<std::uint32_t>();
        else if (t == "long long" || t == "SInt64")
            out = r.get<std::int64_t>();
        else if (t == "unsigned long long" || t == "UInt64" || t == "FileSize")
            out = r.get<std::uint64_t>();
        else if (t == "float")
            out = r.get<float>();
        else if (t == "double")
            out = r.get<double>();
        else if (t == "string")
            out = r.string32();
        else if (t == "TypelessData") {
            auto size = count(r, allocation_limit);
            auto b = r.take(size);
            out = Json::binary(Bytes(b.begin(), b.end()));
        } else if (!n.children.empty() && nodes[n.children[0]].type == "Array") {
            auto &a = nodes[n.children[0]];
            require(a.children.size() == 2, "Malformed TypeTree array");
            align = align || (a.flags & 0x4000);
            auto size = count(r, allocation_limit);
            auto subtype = a.children[1];
            auto &element = nodes[subtype];
            if ((element.type == "UInt8" || element.type == "char" || element.type == "SInt8") &&
                !(element.flags & 0x4000)) {
                auto b = r.take(size);
                out = Json::binary(Bytes(b.begin(), b.end()));
            } else {
                require(size <= budget, "Unity array budget exceeded");
                out = Json::array();
                for (size_t j = 0; j < size; ++j)
                    out.push_back(value(subtype, depth + 1));
            }
        } else {
            require(!n.children.empty() || n.size == 0, "Unsupported Unity leaf type");
            out = Json::object();
            for (auto child : n.children) {
                auto name = nodes[child].name;
                require(!out.contains(name), "Duplicate Unity field");
                out[name] = value(child, depth + 1);
            }
        }
        if (align)
            r.align();
        return out;
    }

  public:
    TreeReader(View bytes, bool big, const std::vector<TypeNode> &tree) : r(bytes, big), nodes(tree) {}
    Json run() {
        require(!nodes.empty(), "Missing embedded TypeTree");
        auto out = value(0, 0);
        require(r.pos == r.data.size(), "Unity object trailing or missing bytes");
        return out;
    }
    Json fields(const std::vector<std::string> &wanted) {
        require(!nodes.empty() && !wanted.empty(), "Missing Unity field selection");
        std::map<std::string, size_t> selected;
        for (const auto &name : wanted)
            require(!name.empty() && selected.emplace(name, 0).second, "Duplicate Unity field selection");
        for (auto child : nodes[0].children)
            if (auto found = selected.find(nodes[child].name); found != selected.end()) ++found->second;
        for (const auto &[name, count] : selected)
            require(count == 1, "Missing or ambiguous Unity selected field");
        Json out = Json::object();
        for (auto child : nodes[0].children) {
            auto decoded = value(child, 1);
            const auto &name = nodes[child].name;
            if (selected.contains(name)) out[name] = std::move(decoded);
            if (out.size() == selected.size()) return out;
        }
        throw std::runtime_error("Incomplete Unity field selection");
    }
};
} // namespace
SerializedFile::SerializedFile(View source) : bytes(source) {
    Cursor r(source, true);
    auto metadata = r.get<std::uint32_t>();
    std::uint64_t size = r.get<std::uint32_t>();
    format = r.get<std::uint32_t>();
    std::uint64_t start = r.get<std::uint32_t>();
    require(format >= 17 && format <= 22, "Unsupported Unity SerializedFile version");
    big = r.get<std::uint8_t>() != 0;
    r.skip(3);
    if (format >= 22) {
        metadata = r.get<std::uint32_t>();
        size = r.get<std::uint64_t>();
        start = r.get<std::uint64_t>();
        r.skip(8);
    }
    require(size == source.size() && start <= size && metadata <= size, "Invalid Unity file bounds");
    r.big = big;
    unity_version = r.cstr();
    r.skip(4);
    bool trees = r.get<std::uint8_t>() != 0;
    auto type_count = count(r, 10000);
    types.reserve(type_count);
    for (size_t i = 0; i < type_count; ++i) {
        UnityType type;
        type.class_id = r.get<std::int32_t>();
        r.skip(1 + 2);
        if (type.class_id == 114)
            r.skip(16);
        r.skip(16);
        if (trees) {
            type.nodes = type_tree(r, format);
            if (format >= 21)
                r.skip(count(r, 10000) * 4);
        }
        types.push_back(std::move(type));
    }
    auto object_count = count(r);
    objects.reserve(object_count);
    for (size_t i = 0; i < object_count; ++i) {
        r.align();
        auto id = r.get<std::int64_t>();
        std::uint64_t offset = format >= 22 ? r.get<std::uint64_t>() : r.get<std::uint32_t>();
        auto length = r.get<std::uint32_t>(), type = r.get<std::uint32_t>();
        require(type < types.size() && offset <= size - start && length <= size - start - offset,
                "Invalid Unity object range");
        objects.push_back({id, size_t(start + offset), length, type});
    }
    // Script-type identifiers precede the external serialized-file table.
    auto scripts = count(r, 65536);
    for (size_t i = 0; i < scripts; ++i) {
        r.skip(4);
        r.skip(8); // format >= 17 always stores the 64-bit local object ID
    }
    auto externals = count(r, 65536);
    for (size_t i = 0; i < externals; ++i) {
        r.cstr(); // historical asset-path string, normally empty
        r.skip(16 + 4); // GUID and external reference type
        auto name = r.cstr();
        require(name.size() <= 4096, "Invalid external Unity path");
        external_names.push_back(std::move(name));
    }
    require(r.pos <= start, "Unity metadata overlaps object data");
}
Json SerializedFile::read(const UnityObject &object) const {
    return TreeReader(slice(bytes, object.offset, object.size), big, types.at(object.type).nodes).run();
}
Json SerializedFile::read_fields(const UnityObject &object, const std::vector<std::string> &fields) const {
    return TreeReader(slice(bytes, object.offset, object.size), big, types.at(object.type).nodes).fields(fields);
}
Json bundle_objects(const BundleFiles &files, int wanted) {
    Json result = Json::array();
    for (const auto &[name, data] : files) {
        if (name.ends_with(".resS") || name.ends_with(".resource"))
            continue;
        SerializedFile file(data);
        for (auto &object : file.objects)
            if (file.class_id(object) == wanted)
                result.push_back(file.read(object));
    }
    return result;
}
} // namespace endfield_map::assets
