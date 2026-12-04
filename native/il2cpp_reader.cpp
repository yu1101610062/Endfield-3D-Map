#include "il2cpp_reader.hpp"
#include "scene_epoch.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace endfield_map {
namespace {
using Pointer = void*;
using Method = const void*;
using Class = void*;
using Field = void*;
using Type = const void*;
constexpr std::uint32_t static_flag = 0x0010;

struct Api {
    Pointer (*domain_get)();
    Pointer (*domain_assembly_open)(Pointer, const char*);
    Pointer (*assembly_get_image)(Pointer);
    Class (*class_from_name)(Pointer, const char*, const char*);
    Class (*class_get_parent)(Class);
    Class (*class_from_type)(Type);
    Type (*class_get_type)(Class);
    Pointer (*type_get_object)(Type);
    bool (*class_is_valuetype)(Class);
    Method (*class_get_methods)(Class, Pointer*);
    Field (*class_get_fields)(Class, Pointer*);
    const char* (*method_get_name)(Method);
    std::uint32_t (*method_get_param_count)(Method);
    Type (*method_get_param)(Method, std::uint32_t);
    Type (*method_get_return_type)(Method);
    std::uint32_t (*method_get_flags)(Method, std::uint32_t*);
    const char* (*field_get_name)(Field);
    Type (*field_get_type)(Field);
    std::uint32_t (*field_get_flags)(Field);
    void (*field_static_get_value)(Field, Pointer);
    Pointer (*field_get_value_object)(Field, Pointer);
    Class (*object_get_class)(Pointer);
    Pointer (*runtime_invoke)(Method, Pointer, Pointer*, Pointer*);
    Pointer (*object_unbox)(Pointer);
    char* (*type_get_name)(Type);
    void (*free)(Pointer);
    const wchar_t* (*string_chars)(Pointer);
    std::int32_t (*string_length)(Pointer);
    Pointer (*string_new)(const char*);
    Pointer (*thread_current)();
    Pointer (*thread_attach)(Pointer);
    void (*thread_detach)(Pointer);
    std::uint32_t (*gchandle_new)(Pointer, bool);
    void (*gchandle_free)(std::uint32_t);

    void load(HMODULE module) {
        if (!module) throw std::runtime_error("GameAssembly.dll is not loaded");
#define MAP_LINK(name) \
        name = reinterpret_cast<decltype(name)>(GetProcAddress(module, "il2cpp_" #name)); \
        if (!name) throw std::runtime_error("Missing IL2CPP export: " #name)
        MAP_LINK(domain_get);
        MAP_LINK(domain_assembly_open);
        MAP_LINK(assembly_get_image);
        MAP_LINK(class_from_name);
        MAP_LINK(class_get_parent);
        MAP_LINK(class_from_type);
        MAP_LINK(class_get_type);
        MAP_LINK(type_get_object);
        MAP_LINK(class_is_valuetype);
        MAP_LINK(class_get_methods);
        MAP_LINK(class_get_fields);
        MAP_LINK(method_get_name);
        MAP_LINK(method_get_param_count);
        MAP_LINK(method_get_param);
        MAP_LINK(method_get_return_type);
        MAP_LINK(method_get_flags);
        MAP_LINK(field_get_name);
        MAP_LINK(field_get_type);
        MAP_LINK(field_get_flags);
        MAP_LINK(field_static_get_value);
        MAP_LINK(field_get_value_object);
        MAP_LINK(object_get_class);
        MAP_LINK(runtime_invoke);
        MAP_LINK(object_unbox);
        MAP_LINK(type_get_name);
        MAP_LINK(free);
        MAP_LINK(string_chars);
        MAP_LINK(string_length);
        MAP_LINK(string_new);
        MAP_LINK(thread_current);
        MAP_LINK(thread_attach);
        MAP_LINK(thread_detach);
        MAP_LINK(gchandle_new);
        MAP_LINK(gchandle_free);
#undef MAP_LINK
    }

    std::string type_name(Type type) const {
        char* text = type_get_name(type);
        if (!text) throw std::runtime_error("IL2CPP returned an empty type name");
        std::string result(text);
        free(text);
        return result;
    }
};

struct Attachment {
    Api& api;
    Pointer attached = nullptr;
    explicit Attachment(Api& value) : api(value) {
        if (api.thread_current()) return;
        Pointer domain = api.domain_get();
        if (!domain) throw std::runtime_error("IL2CPP domain is not ready");
        attached = api.thread_attach(domain);
        if (!attached) throw std::runtime_error("Cannot attach the metadata thread");
    }
    ~Attachment() { if (attached) api.thread_detach(attached); }
};

// Pin every object returned by a managed call until the current sample ends.
// Only metadata pointers are cached between frames.
struct Roots {
    Api& api;
    std::vector<std::uint32_t> handles;
    explicit Roots(Api& value) : api(value) { handles.reserve(24); }
    ~Roots() { for (const auto handle : handles) api.gchandle_free(handle); }
    Pointer keep(Pointer value) {
        if (!value) return nullptr;
        auto handle = api.gchandle_new(value, false);
        if (!handle) throw std::runtime_error("Cannot retain a sampled managed object");
        try { handles.push_back(handle); }
        catch (...) { api.gchandle_free(handle); throw; }
        return value;
    }
};

enum class Result { Reference, Object, Boolean, Number, Vector, String, Scene, Void };
bool numeric_type(std::string_view name) {
    return name == "System.Int32" || name == "System.UInt32" ||
           name == "System.Int64" || name == "System.UInt64" ||
           name == "System.Single" || name == "System.Double";
}

struct ResolvedMethod {
    Method method = nullptr;
    std::string result_type;
    std::string argument_type;
};

struct MethodKey {
    Class klass;
    std::string name;
    Result result;
    bool is_static;
    bool tier_argument;
    bool operator==(const MethodKey&) const = default;
};
struct MethodHash {
    std::size_t operator()(const MethodKey& key) const {
        return std::hash<Pointer>{}(key.klass) ^ (std::hash<std::string>{}(key.name) << 1) ^
               (static_cast<std::size_t>(key.result) << 3) ^ (key.is_static << 8) ^
               (key.tier_argument << 9);
    }
};

std::string number(std::optional<double> value) {
    if (!value || !std::isfinite(*value)) return "-";
    std::ostringstream result;
    result.imbue(std::locale::classic());
    result << std::setprecision(17) << *value;
    return result.str();
}

using Vector = std::array<float, 3>;
struct Sample {
    std::uint64_t sequence = 0;
    std::uint64_t generation = 0;
    std::optional<double> frame, time, actor, level_number;
    std::optional<double> tier_index, tier;
    std::string level, map, scene_name;
    std::optional<Vector> logic, root, facing;
    CameraAxes camera{};
    std::optional<bool> main_hud;
    TrackingTarget target;
    std::string reason = "read-error";

    SampleState snapshot() const {
        SampleState s;s.sequence=sequence;s.generation=generation;s.received_ms=GetTickCount64();
        s.frame=static_cast<std::uint64_t>(frame.value_or(0));s.game_time=time.value_or(0);
        const auto p=logic?logic:root;s.valid=reason=="ok"&&p.has_value();s.source=logic?1:root?2:0;
        if(p){s.x=(*p)[0];s.y=(*p)[1];s.z=(*p)[2];}
        if (facing) s.facing = HorizontalDirection::from((*facing)[0], (*facing)[2]);
        s.camera = camera;
        s.camera_ms = s.received_ms;
        s.main_hud=main_hud?(*main_hud?1:0):-1;
        s.tier=tier?static_cast<std::int32_t>(*tier):-1;s.tier_index=tier_index?static_cast<std::int32_t>(*tier_index):-1;
        auto copy=[](auto& target,const std::string& text){std::memcpy(target,text.data(),(std::min)(text.size(),sizeof(target)-1));};
        copy(s.scene,level.empty()?scene_name:level);copy(s.map,map);s.target=target;return s;
    }
};

bool executable(Pointer address) {
    MEMORY_BASIC_INFORMATION info{};
    if (!address || !VirtualQuery(address, &info, sizeof(info)) || info.State != MEM_COMMIT ||
        (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    DWORD protection = info.Protect & 0xff;
    return protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
           protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}
}

struct Reader::Impl {
    Api api{};
    Class instance_class = nullptr, world_class = nullptr, time_class = nullptr;
    Class camera_class = nullptr;
    Pointer callback = nullptr;
    std::unordered_map<MethodKey, ResolvedMethod, MethodHash> methods;
    std::unordered_map<MethodKey, Field, MethodHash> fields;
    std::unordered_map<Class, ResolvedMethod> target_methods;
    std::map<std::pair<Class, std::string>, ResolvedMethod> exact_methods;
    std::map<std::string, Class> mechanism_classes;
    Class custom_mark_class = nullptr;
    std::uint64_t sequence = 0, generation = 0;
    SceneEpoch scene_epoch;
    std::uintptr_t last_actor = 0;
    std::string last_scene;
    mutable std::mutex error_lock;
    std::string error;

    void set_error(std::string value) {
        std::lock_guard lock(error_lock);
        error = std::move(value);
    }

    Class klass(const char* assembly_name, const char* space, const char* name) {
        Pointer assembly = api.domain_assembly_open(api.domain_get(), assembly_name);
        if (!assembly) throw std::runtime_error(std::string("Assembly is not ready: ") + assembly_name);
        Class value = api.class_from_name(api.assembly_get_image(assembly), space, name);
        if (!value) throw std::runtime_error(std::string("Missing game class: ") + space + "." + name);
        return value;
    }

    bool matches(Type type, std::string_view name, Result expected) {
        switch (expected) {
        case Result::Boolean: return name == "System.Boolean";
        case Result::Number: return numeric_type(name);
        case Result::Vector: return name == "UnityEngine.Vector3";
        case Result::String: return name == "System.String";
        case Result::Scene: return name == "UnityEngine.SceneManagement.Scene";
        case Result::Void: return name == "System.Void";
        case Result::Object: {
            // Runtime-invoke boxes value-type entity handles. Keep that box and
            // unbox its receiver when invoking IsValid/position/root getters.
            return api.class_from_type(type) && !numeric_type(name) && name != "System.Void" &&
                   name != "System.Boolean" && name != "System.String" &&
                   name != "System.IntPtr" && name != "System.UIntPtr" &&
                   name.find('&') == name.npos && name.find('*') == name.npos;
        }
        case Result::Reference: {
            Class result_class = api.class_from_type(type);
            return result_class && !api.class_is_valuetype(result_class);
        }
        }
        return false;
    }

    ResolvedMethod method(Class type, const char* name, Result result, bool is_static = false,
                          bool tier_argument = false) {
        MethodKey key{type, name, result, is_static, tier_argument};
        if (auto found = methods.find(key); found != methods.end()) return found->second;
        ResolvedMethod selected;
        std::size_t depth = 0;
        for (Class current = type; current && depth++ < 48; current = api.class_get_parent(current)) {
            Pointer iterator = nullptr;
            std::size_t count = 0;
            while (Method candidate = api.class_get_methods(current, &iterator)) {
                if (++count > 32768) throw std::runtime_error("Invalid IL2CPP method enumeration");
                if (std::strcmp(api.method_get_name(candidate), name) != 0 ||
                    api.method_get_param_count(candidate) != (tier_argument ? 1u : 0u)) continue;
                std::uint32_t implementation_flags = 0;
                bool candidate_static = (api.method_get_flags(candidate, &implementation_flags) & static_flag) != 0;
                if (candidate_static != is_static) continue;
                Type return_type = api.method_get_return_type(candidate);
                auto return_name = api.type_name(return_type);
                if (!matches(return_type, return_name, result)) continue;
                std::string argument;
                if (tier_argument) {
                    argument = api.type_name(api.method_get_param(candidate, 0));
                    if (argument != "System.Int32" && argument != "System.UInt32") continue;
                }
                if (selected.method) throw std::runtime_error(std::string("Ambiguous read method: ") + name);
                selected = {candidate, std::move(return_name), std::move(argument)};
            }
            if (selected.method) break;
        }
        methods.emplace(std::move(key), selected);
        return selected;
    }

    Pointer invoke(Roots& roots, const ResolvedMethod& method, Pointer object = nullptr,
                   Pointer* arguments = nullptr) {
        if (!method.method) return nullptr;
        Pointer receiver = object;
        if (receiver && api.class_is_valuetype(api.object_get_class(receiver))) receiver = api.object_unbox(receiver);
        Pointer exception = nullptr;
        Pointer value = api.runtime_invoke(method.method, receiver, arguments, &exception);
        if (exception) throw std::runtime_error(std::string("Game getter raised an exception: ") +
                                              api.method_get_name(method.method));
        return roots.keep(value);
    }

    ResolvedMethod object_method(Pointer object, const char* name, Result expected, bool argument = false) {
        return object ? method(api.object_get_class(object), name, expected, false, argument) : ResolvedMethod{};
    }

    Pointer reference(Roots& roots, Pointer object, const char* name) {
        return invoke(roots, object_method(object, name, Result::Reference), object);
    }

    Pointer entity_object(Roots& roots, Pointer object, const char* name) {
        return invoke(roots, object_method(object, name, Result::Object), object);
    }

    Pointer entity_field(Roots& roots, Pointer object, const char* name, Result expected = Result::Object) {
        if (!object) return nullptr;
        Class type = api.object_get_class(object);
        MethodKey key{type, name, expected, false, false};
        Field selected = nullptr;
        if (auto found = fields.find(key); found != fields.end()) selected = found->second;
        else {
            std::size_t depth = 0;
            for (Class current = type; current && !selected && depth++ < 48; current = api.class_get_parent(current)) {
                Pointer iterator = nullptr;
                std::size_t count = 0;
                while (Field field = api.class_get_fields(current, &iterator)) {
                    if (++count > 8192) throw std::runtime_error("Invalid IL2CPP field enumeration");
                    if (std::strcmp(api.field_get_name(field), name) != 0 ||
                        (api.field_get_flags(field) & static_flag)) continue;
                    Type field_type = api.field_get_type(field);
                    if (matches(field_type, api.type_name(field_type), expected)) selected = field;
                    break;
                }
            }
            fields.emplace(std::move(key), selected);
        }
        // field_get_value_object receives the managed object, including its
        // object header. Unlike runtime_invoke, its receiver is never unboxed.
        // The API also boxes a value-type field result for normal invocation.
        return selected ? roots.keep(api.field_get_value_object(selected, object)) : nullptr;
    }

    Pointer static_reference(Roots& roots, Class type, const char* name) {
        Pointer iterator = nullptr;
        std::size_t count = 0;
        while (Field field = api.class_get_fields(type, &iterator)) {
            if (++count > 8192) throw std::runtime_error("Invalid IL2CPP field enumeration");
            if (std::strcmp(api.field_get_name(field), name) != 0) continue;
            if (!(api.field_get_flags(field) & static_flag)) return nullptr;
            Type field_type = api.field_get_type(field);
            if (!matches(field_type, api.type_name(field_type), Result::Reference)) return nullptr;
            Pointer result = nullptr;
            api.field_static_get_value(field, &result);
            return roots.keep(result);
        }
        return nullptr;
    }

    std::optional<bool> boolean(Roots& roots, Pointer object, const char* name) {
        Pointer result = invoke(roots, object_method(object, name, Result::Boolean), object);
        if (!result) return {};
        return *static_cast<const std::uint8_t*>(api.object_unbox(result)) != 0;
    }

    std::optional<bool> static_boolean(Roots& roots, Class type, const char* name) {
        Pointer result = invoke(roots, method(type, name, Result::Boolean, true));
        if (!result) return {};
        return *static_cast<const std::uint8_t*>(api.object_unbox(result)) != 0;
    }

    std::optional<double> scalar_value(Pointer boxed, const std::string& type) {
        if (!boxed) return {};
        Pointer value = api.object_unbox(boxed);
        double result = 0;
        if (type == "System.Int32") result = *static_cast<const std::int32_t*>(value);
        else if (type == "System.UInt32") result = *static_cast<const std::uint32_t*>(value);
        else if (type == "System.Int64") result = static_cast<double>(*static_cast<const std::int64_t*>(value));
        else if (type == "System.UInt64") result = static_cast<double>(*static_cast<const std::uint64_t*>(value));
        else if (type == "System.Single") result = *static_cast<const float*>(value);
        else if (type == "System.Double") result = *static_cast<const double*>(value);
        else return {};
        return std::isfinite(result) ? std::optional<double>(result) : std::nullopt;
    }

    std::optional<double> scalar(Roots& roots, Pointer object, const char* name) {
        auto getter = object_method(object, name, Result::Number);
        return scalar_value(invoke(roots, getter, object), getter.result_type);
    }

    std::optional<double> static_scalar(Roots& roots, Class type, const char* name) {
        auto getter = method(type, name, Result::Number, true);
        return scalar_value(invoke(roots, getter), getter.result_type);
    }

    std::optional<Vector> vector(Roots& roots, Pointer object, const char* name) {
        Pointer boxed = invoke(roots, object_method(object, name, Result::Vector), object);
        if (!boxed) return {};
        Vector result;
        std::memcpy(result.data(), api.object_unbox(boxed), sizeof(result));
        for (float component : result) if (!std::isfinite(component)) return {};
        return result;
    }

    CameraAxes camera_axes() {
        if (!camera_class) return {};
        try {
            Roots roots(api);
            auto camera = invoke(roots, method(camera_class, "get_main", Result::Reference, true));
            auto transform = reference(roots, camera, "get_transform");
            auto right = vector(roots, transform, "get_right");
            auto up = vector(roots, transform, "get_up");
            if (right && up) return {*right, *up};
        } catch (const std::exception&) {}
        return {};
    }

    std::string string(Roots& roots, Pointer object, const char* name) {
        Pointer boxed = invoke(roots, object_method(object, name, Result::String), object);
        if (!boxed) return {};
        const auto length = api.string_length(boxed);
        if (length <= 0 || length > 48) return {};
        std::array<char, 192> buffer{};
        int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, api.string_chars(boxed), length,
                                        buffer.data(), static_cast<int>(buffer.size()), nullptr, nullptr);
        return count > 0 && count <= 48 ? std::string(buffer.data(), count) : std::string{};
    }

    static std::optional<double> region_id(std::optional<double> value) {
        return value && *value >= 0 && *value <= 2147483647 && std::floor(*value) == *value
               ? value : std::nullopt;
    }

    template <size_t N> void target_string(char (&dest)[N], Pointer str) {
        if (!str) throw std::runtime_error("Missing target string");
        const auto n = api.string_length(str);
        if (n < 0 || n >= int(N)) throw std::runtime_error("Target string too long");
        if (!n) return;
        int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, api.string_chars(str), n,
                                       dest, int(N - 1), nullptr, nullptr);
        if (count <= 0) throw std::runtime_error("Invalid target string");
        dest[count] = 0;
    }
    TrackingTarget read_target(Roots &roots) {
        TrackingTarget t;
        auto player = invoke(roots, method(instance_class, "get_player", Result::Reference, true));
        auto manager = entity_field(roots, player, "mapManager");
        if (!manager) { std::strcpy(t.error,"map-manager"); return t; }
        auto key = invoke(roots, object_method(manager, "get_trackingMarkInstId", Result::String), manager);
        target_string(t.key, key);
        if (!t.key[0]) { t.status = TrackingStatus::none; return t; }
        Class c = api.object_get_class(manager);
        auto [entry, fresh] = target_methods.try_emplace(c);
        if (fresh) {
            Pointer it = nullptr;
            size_t count = 0;
            while (auto m = api.class_get_methods(c, &it)) {
                if (++count > 32768) throw std::runtime_error("Invalid target methods");
                if (std::strcmp(api.method_get_name(m), "GetMarkInstRuntimeData") ||
                    api.method_get_param_count(m) != 2) continue;
                std::uint32_t flags = 0;
                if (api.method_get_flags(m, &flags) & static_flag) continue;
                if (api.type_name(api.method_get_return_type(m)) != "System.Boolean" ||
                    api.type_name(api.method_get_param(m, 0)) != "System.String" ||
                    api.type_name(api.method_get_param(m, 1)) != "Beyond.Gameplay.MarkInstRuntimeData&") continue;
                if (entry->second.method) throw std::runtime_error("Ambiguous target getter");
                entry->second = {m, "System.Boolean", {}};
            }
        }
        if (!entry->second.method) { std::strcpy(t.error,"runtime-data-signature"); return t; }
        Pointer data = nullptr;
        Pointer args[]{key, &data};
        auto found = invoke(roots, entry->second, manager, args);
        roots.keep(data);
        if (!found || !*static_cast<const bool *>(api.object_unbox(found)) || !data) {
            t.status = TrackingStatus::pending; return t;
        }
        char id[256]{};
        target_string(id, entity_field(roots, data, "instId", Result::String));
        auto active = entity_field(roots, data, "m_isTracking", Result::Boolean);
        if (std::strcmp(t.key, id) || !active || !*static_cast<const bool *>(api.object_unbox(active))) {
            t.status = TrackingStatus::pending; return t;
        }
        auto pos = entity_field(roots, data, "position", Result::Vector);
        if (!pos) return t;
        Vector p{};
        std::memcpy(p.data(), api.object_unbox(pos), sizeof(p));
        t.x = p[0]; t.y = p[1]; t.z = p[2];
        target_string(t.scene, entity_field(roots, data, "levelId", Result::String));
        target_string(t.map, entity_field(roots, data, "mapId", Result::String));
        auto integer = [&](const char *name) {
            auto value = entity_field(roots, data, name, Result::Number);
            auto field = fields.at({api.object_get_class(data), name, Result::Number, false, false});
            auto v = field ? region_id(scalar_value(value, api.type_name(api.field_get_type(field)))) : std::nullopt;
            return v ? static_cast<int>(*v) : -1;
        };
        t.tier = integer("tierId"); t.tier_index = integer("tierIndex");
        for (auto type = api.object_get_class(data); type; type = api.class_get_parent(type))
            if (type == custom_mark_class) { t.custom = 1; break; }
        auto label = t.custom ? entity_field(roots, data, "note", Result::String) : nullptr;
        // A user note is optional and can exceed the fixed snapshot budget.
        if (label) { try { target_string(t.label, label); } catch (...) { t.label[0] = 0; } }
        t.status = TrackingStatus::tracked;
        return valid_target(t) ? t : TrackingTarget{};
    }

    void read_scene(Roots& roots, Pointer transform, Sample& sample) {
        Pointer object = reference(roots, transform, "get_gameObject");
        Pointer scene = invoke(roots, object_method(object, "get_scene", Result::Scene), object);
        if (boolean(roots, scene, "IsValid") != true) return;
        sample.scene_name = string(roots, scene, "get_name");
    }

    void read_tier(Roots& roots, Sample& sample) {
        Pointer manager = static_reference(roots, world_class, "mapRegionManager");
        if (!manager) return;
        const auto region = region_id(scalar(roots, manager, "GetCurrentCharInTierId"));
        if (!region) return;
        auto getter = object_method(manager, "GetTierIndex", Result::Number, true);
        std::uint32_t argument = static_cast<std::uint32_t>(*region);
        Pointer arguments[] = {&argument};
        sample.tier_index = region_id(scalar_value(invoke(roots, getter, manager, arguments), getter.result_type));
        sample.tier = (*region == 0 || sample.tier_index == 0) ? 0 : region;
    }

    static std::string canonical_type(std::string name) {
        // IL2CPP versions render nested type separators as '+' or '.'. This
        // normalization does not relax the namespace, type or by-ref contract.
        std::replace(name.begin(), name.end(), '+', '.');
        std::replace(name.begin(), name.end(), '/', '.');
        return name;
    }
    std::string object_type(Pointer object) {
        return object ? api.type_name(api.class_get_type(api.object_get_class(object))) : std::string{};
    }
    ResolvedMethod exact_method(Class type, const char *name, const char *result,
                                 std::initializer_list<const char *> arguments) {
        std::string signature = std::string(name) + "->" + result;
        for (const auto *argument : arguments) signature += "|" + std::string(argument);
        auto key = std::make_pair(type, signature);
        if (auto it = exact_methods.find(key); it != exact_methods.end()) return it->second;
        ResolvedMethod selected;
        std::size_t depth = 0;
        for (auto current = type; current && depth++ < 48; current = api.class_get_parent(current)) {
            Pointer iterator = nullptr;
            std::size_t count = 0;
            while (auto candidate = api.class_get_methods(current, &iterator)) {
                if (++count > 32768) throw std::runtime_error("Invalid mechanism method enumeration");
                if (std::strcmp(api.method_get_name(candidate), name) ||
                    api.method_get_param_count(candidate) != arguments.size()) continue;
                std::uint32_t implementation = 0;
                if ((api.method_get_flags(candidate, &implementation) & static_flag) ||
                    canonical_type(api.type_name(api.method_get_return_type(candidate))) != canonical_type(result))
                    continue;
                bool match = true;
                std::uint32_t i = 0;
                for (const char *argument : arguments)
                    match &= canonical_type(api.type_name(api.method_get_param(candidate, i++))) ==
                             canonical_type(argument);
                if (!match) continue;
                if (selected.method) throw std::runtime_error(std::string("Ambiguous mechanism read: ") + name);
                selected = {candidate, result, {}};
            }
            if (selected.method) break;
        }
        exact_methods.emplace(std::move(key), selected);
        return selected;
    }
    Pointer out_reference(Roots &roots, Pointer object, const char *name, std::uint64_t id,
                           const char *out_type, std::optional<bool> &found) {
        if (!object) return nullptr;
        auto getter = exact_method(api.object_get_class(object), name, "System.Boolean",
                                  {"System.UInt64", out_type});
        if (!getter.method) return nullptr;
        Pointer value = nullptr;
        Pointer args[]{&id, &value};
        auto result = invoke(roots, getter, object, args);
        // Retain the out-reference even if a malformed call returned false.
        roots.keep(value);
        if (!result) return nullptr;
        found = *static_cast<const std::uint8_t *>(api.object_unbox(result)) != 0;
        return *found ? value : nullptr;
    }
    std::optional<std::int32_t> integer_value(Pointer object) {
        if (!object) return {};
        auto value = scalar_value(object, object_type(object));
        if (!value || std::floor(*value) != *value || *value < INT32_MIN || *value > INT32_MAX) return {};
        return static_cast<std::int32_t>(*value);
    }
    Pointer property_value(Roots &roots, Pointer properties, const char *name) {
        if (!properties) return nullptr;
        auto getter = exact_method(api.object_get_class(properties), "TryGetVariable", "System.Boolean",
                                   {"System.String", "Beyond.Gameplay.ParamVariable&", "System.Boolean"});
        if (!getter.method) return nullptr;
        auto key = roots.keep(api.string_new(name));
        Pointer variable = nullptr;
        std::uint8_t show_warning = 0;
        Pointer args[]{key, &variable, &show_warning};
        auto found = invoke(roots, getter, properties, args);
        roots.keep(variable);
        if (!found || !*static_cast<const std::uint8_t *>(api.object_unbox(found)) || !variable) return nullptr;
        // rawValue is System.Object: decode its actual boxed primitive type,
        // never a presumed ParamValue/ParamVariable layout.
        return reference(roots, variable, "get_rawValue");
    }
    std::optional<std::int32_t> state_property(Roots &roots, Pointer properties) {
        return integer_value(property_value(roots, properties, "state"));
    }
    std::optional<bool> boolean_property(Roots &roots, Pointer properties, const char *name) {
        auto value = property_value(roots, properties, name);
        if (!value || object_type(value) != "System.Boolean") return {};
        return *static_cast<const std::uint8_t *>(api.object_unbox(value)) != 0;
    }
    std::optional<std::vector<std::int32_t>> integer_list_property(Roots &roots, Pointer properties,
                                                                 const char *name) {
        auto list = property_value(roots, properties, name);
        if (!list) return {};
        const auto type_name = object_type(list);
        if (!type_name.starts_with("System.Collections.Generic.List<") &&
            !type_name.starts_with("System.Collections.Generic.List`1")) return {};
        auto count = scalar(roots, list, "get_Count");
        if (!count || *count < 0 || *count > 64 || std::floor(*count) != *count) return {};
        auto item = object_method(list, "get_Item", Result::Boolean, true);
        bool booleans = item.method != nullptr;
        if (!item.method) item = object_method(list, "get_Item", Result::Number, true);
        if (!item.method || (!booleans && item.result_type != "System.Int32" &&
                             item.result_type != "System.UInt32")) return {};
        std::vector<std::int32_t> values;
        values.reserve(static_cast<std::size_t>(*count));
        for (std::int32_t index = 0; index < *count; ++index) {
            Pointer args[]{&index};
            auto value = invoke(roots, item, list, args);
            if (!value) return {};
            if (booleans) values.push_back(*static_cast<const std::uint8_t *>(api.object_unbox(value)) ? 1 : 0);
            else {
                auto integer = integer_value(value);
                if (!integer) return {};
                values.push_back(*integer);
            }
        }
        return values;
    }
    Class mechanism_class(const std::string &name) {
        if (auto it = mechanism_classes.find(name); it != mechanism_classes.end()) return it->second;
        Class value = nullptr;
        try { value = klass("Gameplay.Beyond.dll", "Beyond.Gameplay.Core", name.c_str()); }
        catch (const std::exception &) {}
        mechanism_classes.emplace(name, value);
        return value;
    }
    Pointer component(Roots &roots, Pointer entity, const char *name) {
        if (!entity) return nullptr;
        auto type = mechanism_class(name);
        if (!type) return nullptr;
        auto getter = exact_method(api.object_get_class(entity), "TryGetComponent", "System.Boolean",
                                  {"System.Type", "Beyond.Gameplay.Core.BaseComponent&", "System.Boolean"});
        if (!getter.method) return nullptr;
        auto type_object = roots.keep(api.type_get_object(api.class_get_type(type)));
        Pointer value = nullptr;
        std::uint8_t initialize = 0;
        Pointer args[]{type_object, &value, &initialize};
        auto found = invoke(roots, getter, entity, args);
        roots.keep(value);
        return found && *static_cast<const std::uint8_t *>(api.object_unbox(found)) ? value : nullptr;
    }
    std::optional<bool> locked_by_type(Roots &roots, Pointer root, std::int32_t flag) {
        if (!root) return {};
        auto getter = exact_method(api.object_get_class(root), "IsLockedByType", "System.Boolean",
                                  {"Beyond.Gameplay.Core.InteractiveRootComponent.EInteractiveLockType"});
        if (!getter.method) return {};
        Pointer args[]{&flag};
        auto boxed = invoke(roots, getter, root, args);
        return boxed ? std::optional<bool>(*static_cast<const std::uint8_t *>(api.object_unbox(boxed)) != 0)
                     : std::nullopt;
    }
    std::optional<bool> boolean_field(Roots &roots, Pointer object, const char *name) {
        auto value = entity_field(roots, object, name, Result::Boolean);
        return value ? std::optional<bool>(*static_cast<const std::uint8_t *>(api.object_unbox(value)) != 0)
                     : std::nullopt;
    }
    std::optional<double> numeric_field(Roots &roots, Pointer object, const char *name) {
        return object ? [&]() {
            auto value = entity_field(roots, object, name, Result::Number);
            return value ? scalar_value(value, object_type(value)) : std::optional<double>{};
        }() : std::optional<double>{};
    }
    std::string mechanism_string(Roots &roots, Pointer object, const char *name) {
        auto value = invoke(roots, object_method(object, name, Result::String), object);
        if (!value) return {};
        char text[256]{};
        target_string(text, value);
        return text;
    }
    mechanisms::Observation read_mechanism(const mechanisms::Request &request) {
        mechanisms::Observation out;
        out.id = request.id;
        out.sampled_ms = GetTickCount64();
        auto attempt = [&](auto &&call) {
            try { call(); }
            catch (const std::exception &e) {
                if (out.error.size() < 384) {
                    if (!out.error.empty()) out.error += "; ";
                    out.error += e.what();
                }
            }
        };
        if (!callback || !request.id) { out.error = "reader-not-ready-or-invalid-id"; return out; }
        Roots roots(api);
        auto manager = static_reference(roots, world_class, "entityManager");
        if (!manager) { out.error = "entity-manager-unavailable"; return out; }
        Pointer data = nullptr, node = nullptr, entity = nullptr, root = nullptr, core = nullptr, logic = nullptr;
        attempt([&] { data = out_reference(roots, manager, "TryGetEntityData", request.id,
                                           "Beyond.Gameplay.Core.BaseEntityData&", out.data_found); });
        attempt([&] { node = out_reference(roots, manager, "_TryGetNodeById", request.id,
                                           "Beyond.Gameplay.Core.EntityManager.EntityNode&", out.node_found); });
        if (node) {
            attempt([&] { entity = entity_field(roots, node, "<entity>k__BackingField", Result::Reference);
                            out.entity_loaded = entity != nullptr; });
            if (!data) attempt([&] { data = reference(roots, node, "get_data"); });
        }
        if (data) {
            attempt([&] { out.data_valid = boolean(roots, data, "get_isValid"); });
            attempt([&] { out.server_destroyed = boolean(roots, data, "get_isServerDestroyed"); });
            attempt([&] { out.actual_template = mechanism_string(roots, data, "get_templateId"); });
            attempt([&] { out.info_locked_gameplay = boolean(roots, data, "IsLockedByGameplay"); });
            attempt([&] {
                auto level_data = reference(roots, data, "get_inLevelData");
                if (!level_data) return;
                auto condition = entity_field(roots, level_data, "progressLockCondition", Result::Reference);
                auto field_key = MethodKey{api.object_get_class(level_data), "progressLockCondition", Result::Reference, false, false};
                if (fields.at(field_key)) out.progress_condition_present = condition != nullptr;
                if (condition) out.progress_condition_passes = boolean(roots, condition, "GetResultWithoutListening");
            });
            attempt([&] {
                auto server = reference(roots, data, "get_serverData");
                auto properties = reference(roots, server, "get_properties");
                out.server_state = state_property(roots, properties);
                out.server_is_locked = boolean_property(roots, properties, "is_locked");
                if (request.kind == "lift") out.server_available_list = integer_list_property(roots, properties, "available_list");
            });
        }
        if (!entity) return out;
        attempt([&] { out.entity_disabled = boolean(roots, entity, "get_isDisabled"); });
        attempt([&] { out.entity_released = boolean(roots, entity, "get_markReleased"); });
        attempt([&] {
            auto properties = reference(roots, entity, "get_properties");
            out.entity_property_state = state_property(roots, properties);
            out.entity_is_locked = boolean_property(roots, properties, "is_locked");
            if (request.kind == "lift") out.available_list = integer_list_property(roots, properties, "available_list");
        });
        attempt([&] { root = reference(roots, entity, "get_interactive"); });
        if (root) {
            attempt([&] { out.root_locked_gameplay = boolean(roots, root, "get_isLockedByGameplay"); });
            attempt([&] { out.root_locked_progress = locked_by_type(roots, root, 2); });
            attempt([&] { out.root_original_locked = boolean(roots, root, "get_isOriginalInteractLocked"); });
            attempt([&] { out.root_completely_uninteractable = boolean(roots, root, "get_completelyUnInteractable"); });
        }
        attempt([&] { core = reference(roots, entity, "get_interactiveCoreCom"); out.core_type = object_type(core); });
        if (core) attempt([&] { out.logic_interactable = boolean(roots, core, "get_isInteractable"); });
        static const std::map<std::string_view, std::vector<const char *>> known{
            {"bridge", {"RainbowMushroomTimeLimited", "RainbowMushroomComponent"}},
            {"rope", {"InteractiveVerticalRopeComponent"}},
            {"lift", {"LifterCoreComponent"}},
            {"platform", {"ManualMovePlatformComponent", "InteractiveMovingPlatformComponent"}},
            {"jump", {"JumpMushroomComponent", "SpringJumpMachineComponent", "SporeMushroomComponent"}},
            {"switch", {"SwitchMushroomComponent", "InteractiveLifterButtonComponent",
                         "InteractiveSwitchCommonNoElectricComponent", "InteractiveSwitchAttackComponent",
                         "InteractiveSwitchMultiStateComponent"}}};
        if (auto kinds = known.find(request.kind); kinds != known.end())
            for (const char *name : kinds->second) {
                attempt([&] { logic = component(roots, entity, name); });
                if (logic) break;
            }
        if (!logic) logic = core;
        if (logic) {
            out.component_type = object_type(logic);
            attempt([&] { out.logic_state = integer_value(invoke(roots, object_method(logic, "get_propertyState", Result::Number), logic)); });
            attempt([&] { out.logic_can_interact = boolean(roots, logic, "CanInteract"); });
            attempt([&] { out.logic_pass_show_options = boolean(roots, logic, "get_logicPassShowInteractOptions"); });
            attempt([&] { out.can_trigger_by_button = boolean(roots, logic, "get_canBeTriggeredByButton"); });
            attempt([&] { out.expanded = boolean_field(roots, logic, "m_isExpanded"); });
            attempt([&] { out.countdown = numeric_field(roots, logic, "m_countdownTime"); });
            attempt([&] { out.has_electric_power = boolean_field(roots, logic, "m_haveEnoughElectricPower"); });
            attempt([&] { out.logic_initialized = boolean(roots, logic, "get_isInitialized"); });
            attempt([&] { out.logic_started = boolean(roots, logic, "get_isStarted"); });
            attempt([&] { out.logic_released = boolean(roots, logic, "get_isReleased"); });
            attempt([&] { out.logic_hidden = boolean(roots, logic, "get_isHidden"); });
            attempt([&] { out.logic_paused = boolean(roots, logic, "get_isPaused"); });
            attempt([&] { out.logic_enabled = boolean(roots, logic, "get_enabled"); });
            if (request.kind == "lift") {
                attempt([&] { out.lift_max_floor = integer_value(entity_field(roots, logic, "m_maxFloor", Result::Number)); });
                attempt([&] { out.lift_moving = boolean_field(roots, logic, "m_moving"); });
            }
            if (request.kind == "platform") {
                attempt([&] { out.platform_current_index = integer_value(entity_field(roots, logic, "m_currentIndex", Result::Number)); });
                attempt([&] { out.platform_target_index = integer_value(entity_field(roots, logic, "m_targetIndex", Result::Number)); });
            }
        }
        return out;
    }
    std::vector<mechanisms::Observation> read_mechanisms(std::span<const mechanisms::Request> requests,
                                                        std::size_t maximum) {
        std::vector<mechanisms::Observation> observations;
        const auto count = (std::min)({requests.size(), maximum, std::size_t(32)});
        observations.reserve(count);
        const auto started = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < count; ++i) {
            try { observations.push_back(read_mechanism(requests[i])); }
            catch (const std::exception &e) {
                mechanisms::Observation failure;
                failure.id = requests[i].id; failure.sampled_ms = GetTickCount64(); failure.error = e.what();
                observations.push_back(std::move(failure));
            }
            // Soft budget between complete entities; a managed getter cannot
            // safely be interrupted mid-call. No scene/entity enumeration.
            if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(3)) break;
        }
        return observations;
    }

    void connect(HMODULE module) {
        api.load(module);
        if (!api.domain_get()) throw std::runtime_error("IL2CPP domain is not ready");
        Attachment thread(api);
        instance_class = klass("Gameplay.Beyond.dll", "Beyond.Gameplay", "GameInstance");
        try { custom_mark_class = klass("Gameplay.Beyond.dll", "Beyond.Gameplay", "CustomMarkInstRuntimeData"); }
        catch (const std::exception&) { custom_mark_class = nullptr; }
        world_class = klass("Gameplay.Beyond.dll", "Beyond.Gameplay.Core", "GameWorld");
        time_class = klass("UnityEngine.CoreModule.dll", "UnityEngine", "Time");
        try { camera_class = klass("UnityEngine.CoreModule.dll", "UnityEngine", "Camera"); }
        catch (const std::exception&) { camera_class = nullptr; }
        Class synchronization = klass("UnityEngine.CoreModule.dll", "UnityEngine", "UnitySynchronizationContext");
        auto update = method(synchronization, "ExecuteTasks", Result::Void, true);
        if (!update.method) throw std::runtime_error("Unity ExecuteTasks signature is unavailable");
        Pointer code = nullptr;
        // The first pointer is the method body in the Unity IL2CPP MethodInfo ABI.
        // All class, field and return layouts are obtained through exported APIs.
        std::memcpy(&code, update.method, sizeof(code));
        if (!executable(code)) throw std::runtime_error("Unity ExecuteTasks has no executable method body");
        if (!method(instance_class, "get_instance", Result::Reference, true).method)
            throw std::runtime_error("Required static GameInstance.get_instance signature is unavailable");
        if (!method(instance_class, "get_isInGameplay", Result::Boolean, true).method)
            throw std::runtime_error("Required static GameInstance.get_isInGameplay signature is unavailable");
        if (!method(instance_class, "get_playerController", Result::Reference, true).method)
            throw std::runtime_error("Required static GameInstance.get_playerController signature is unavailable");
        if (!method(time_class, "get_frameCount", Result::Number, true).method)
            throw std::runtime_error("Required static Time.get_frameCount signature is unavailable");
        callback = code;
    }

    Sample read() {
        Sample sample;
        sample.sequence = ++sequence;
        sample.generation = generation;
        if (!callback) return sample;
        try {
            Roots roots(api);
            sample.frame = static_scalar(roots, time_class, "get_frameCount");
            sample.time = static_scalar(roots, time_class, "get_realtimeSinceStartupAsDouble");
            if (!sample.time) {
                sample.time = static_scalar(roots, time_class, "get_realtimeSinceStartup");
            }
            Pointer instance = invoke(roots, method(instance_class, "get_instance", Result::Reference, true));
            if (!instance || static_boolean(roots, instance_class, "get_isInGameplay") != true) {
                last_actor = 0;
                last_scene.clear();
                sample.reason = "not-in-gameplay";
                set_error({});
                return sample;
            }
            Pointer controller = invoke(roots, method(instance_class, "get_playerController", Result::Reference, true));
            Pointer character = entity_object(roots, controller, "get_mainCharacter");
            if (!character) character = entity_field(roots, controller, "mainCharacter");
            if (!character) character = invoke(roots, method(instance_class, "get_mainCharPtr", Result::Object, true));
            if (!character || boolean(roots, character, "IsValid") != true) {
                last_actor = 0;
                last_scene.clear();
                sample.reason = "no-character";
                set_error(character ? "Current character lacks a valid IsValid result" : "Current character is unavailable");
                return sample;
            }
            Pointer root = reference(roots, character, "get_rootCom");
            Pointer transform = reference(roots, root, "get_transform");
            // Root transform and scene details are optional.
            try {
                sample.actor = scalar(roots, transform, "GetInstanceID");
                read_scene(roots, transform, sample);
            } catch (const std::exception&) {}
            Pointer world = static_reference(roots, world_class, "worldInfo");
            if (world) {
                sample.level = string(roots, world, "get_curLevelId");
                sample.level_number = scalar(roots, world, "get_curLevelIdNum");
                sample.map = string(roots, world, "get_curMapIdStr");
                // Optional, zero-argument Boolean getter on the existing WorldInfo.
                // Read the game's UI state directly; never infer it from cursor or movement.
                // A missing/throwing getter stays unknown and does not invalidate XYZ.
                try { sample.main_hud = boolean(roots, world, "get_inMainHud"); }
                catch (const std::exception&) {}
            }
            // A boxed entity handle has a new allocation address every call.
            // Prefer Unity's instance ID or the stable root object in that case.
            std::uintptr_t identity = 0;
            if (sample.actor) identity = static_cast<std::uintptr_t>(static_cast<std::int64_t>(*sample.actor));
            else if (root) identity = reinterpret_cast<std::uintptr_t>(root);
            else if (!api.class_is_valuetype(api.object_get_class(character)))
                identity = reinterpret_cast<std::uintptr_t>(character);
            else {
                auto hash = scalar(roots, character, "GetHashCode");
                if (!hash) throw std::runtime_error("Current entity has no stable readable identity");
                identity = static_cast<std::uintptr_t>(static_cast<std::int64_t>(*hash));
            }
            if (!identity) identity = 1; // Zero is reserved for an absent previous actor.
            std::string scene = sample.level.empty() ? number(sample.level_number) : sample.level;
            scene += "/" + sample.map;
            bool changed = last_actor && (last_actor != identity || last_scene != scene);
            // Actor replacement (party switch, transient absence or same-map
            // respawn) invalidates one sample, not the whole static map cache.
            generation = scene_epoch.observe(scene);
            sample.generation = generation;
            last_actor = identity;
            last_scene = std::move(scene);
            if (changed) {
                sample.reason = "identity-changed";
                set_error({});
                return sample;
            }
            try { sample.logic = vector(roots, character, "get_position"); } catch (const std::exception&) {}
            try { sample.root = vector(roots, transform, "get_position"); } catch (const std::exception&) {}
            if (!sample.logic && !sample.root) {
                sample.reason = "no-finite-position";
                set_error("Neither current character position getter returned a finite Vector3");
                return sample;
            }
            try { sample.facing = vector(roots, transform, "get_forward"); } catch (const std::exception&) {}
            sample.camera = camera_axes();
            try { read_tier(roots, sample); } catch (const std::exception&) {}
            // Optional tracking failure must not suppress valid player coordinates.
            try { sample.target = read_target(roots); } catch (const std::exception& e) {
                std::strncpy(sample.target.error,e.what(),sizeof(sample.target.error)-1);
            }
            if (!sample.frame || !sample.time) {
                sample.logic.reset();
                sample.root.reset();
                set_error("Unity frame or real-time clock is unavailable");
                return sample;
            }
            sample.reason = "ok";
            set_error(sample.level.empty() && sample.map.empty()
                          ? "Current WorldInfo provides neither a level ID nor a map ID" : "");
            return sample;
        } catch (const std::exception& exception) {
            set_error(exception.what());
            sample.logic.reset();
            sample.root.reset();
            sample.reason = "read-error";
            return sample;
        }
    }
};

Reader::Reader() : impl_(std::make_unique<Impl>()) {}
Reader::~Reader() = default;

bool Reader::connect(HMODULE module) {
    try {
        impl_->connect(module);
        impl_->set_error({});
        return true;
    } catch (const std::exception& exception) {
        impl_->callback = nullptr;
        impl_->methods.clear();
        impl_->fields.clear();
        impl_->exact_methods.clear();
        impl_->mechanism_classes.clear();
        impl_->set_error(exception.what());
        return false;
    }
}

void* Reader::frame_callback() const { return impl_->callback; }
SampleState Reader::sample_state() { return impl_->read().snapshot(); }
std::vector<mechanisms::Observation> Reader::read_mechanisms(std::span<const mechanisms::Request> requests,
                                                            std::size_t maximum) {
    return impl_->read_mechanisms(requests, maximum);
}
CameraAxes Reader::camera_axes() { return impl_->camera_axes(); }
std::string Reader::last_error() const {
    std::lock_guard lock(impl_->error_lock);
    return impl_->error;
}
}
