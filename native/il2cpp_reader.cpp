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
#include <set>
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
    Class (*class_get_interfaces)(Class, Pointer*);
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
        // Optional for dynamic-resource control validation. Missing support
        // must leave that observation unknown without disabling XYZ sampling.
        class_get_interfaces = reinterpret_cast<decltype(class_get_interfaces)>(
            GetProcAddress(module, "il2cpp_class_get_interfaces"));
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
        auto handle = api.gchandle_new(value, true);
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
    std::map<std::pair<Class, std::string>, ResolvedMethod> uint64_dictionary_reads;
    std::map<std::pair<Class, std::string>, std::vector<std::string>> signature_diagnostics;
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
    const std::vector<std::string> &method_signatures(Class type, const char *name) {
        const auto key = std::make_pair(type, std::string(name));
        if (auto it = signature_diagnostics.find(key); it != signature_diagnostics.end()) return it->second;
        std::vector<std::string> signatures;
        std::size_t depth = 0;
        for (auto current = type; current && depth++ < 48; current = api.class_get_parent(current)) {
            Pointer iterator = nullptr;
            std::size_t count = 0;
            while (auto candidate = api.class_get_methods(current, &iterator)) {
                if (++count > 32768) throw std::runtime_error("Invalid signature diagnostic enumeration");
                if (std::strcmp(api.method_get_name(candidate), name)) continue;
                const auto parameters = api.method_get_param_count(candidate);
                if (parameters > 16 || signatures.size() >= 16) break;
                std::string signature = api.type_name(api.method_get_return_type(candidate)) + " " + name + "(";
                for (std::uint32_t i = 0; i < parameters; ++i) {
                    if (i) signature += ", ";
                    signature += api.type_name(api.method_get_param(candidate, i));
                }
                signature += ")";
                signatures.push_back(std::move(signature));
            }
            if (!signatures.empty()) break;
        }
        return signature_diagnostics.emplace(key, std::move(signatures)).first->second;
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
    Pointer dictionary_reference(Roots &roots, Pointer dictionary, std::uint64_t id,
                                  std::optional<bool> &found, const char *method_name = "TryGetValue") {
        if (!dictionary) return nullptr;
        auto type = api.object_get_class(dictionary);
        const auto key = std::make_pair(type, std::string(method_name));
        auto cached = uint64_dictionary_reads.find(key);
        if (cached == uint64_dictionary_reads.end()) {
            ResolvedMethod getter;
            Pointer iterator = nullptr;
            std::size_t count = 0;
            while (auto candidate = api.class_get_methods(type, &iterator)) {
                if (++count > 32768) throw std::runtime_error("Invalid dictionary method enumeration");
                if (std::strcmp(api.method_get_name(candidate), method_name) ||
                    api.method_get_param_count(candidate) != 2 ||
                    api.type_name(api.method_get_param(candidate, 0)) != "System.UInt64" ||
                    api.type_name(api.method_get_return_type(candidate)) != "System.Boolean") continue;
                std::uint32_t implementation = 0;
                if (api.method_get_flags(candidate, &implementation) & static_flag) continue;
                const auto output = api.method_get_param(candidate, 1);
                const auto output_name = api.type_name(output);
                const auto output_class = api.class_from_type(output);
                if (!output_name.ends_with('&') || !output_class || api.class_is_valuetype(output_class)) continue;
                if (getter.method) throw std::runtime_error("Ambiguous dictionary reference getter");
                getter = {candidate, "System.Boolean", output_name};
            }
            cached = uint64_dictionary_reads.emplace(key, std::move(getter)).first;
        }
        if (!cached->second.method) return nullptr;
        Pointer value = nullptr;
        Pointer args[]{&id, &value};
        auto result = invoke(roots, cached->second, dictionary, args);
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
    std::optional<std::uint64_t> entity_id_value(Pointer object) {
        if (!object) return {};
        const auto type = object_type(object);
        if (type == "System.UInt64") return *static_cast<const std::uint64_t *>(api.object_unbox(object));
        if (type == "System.Int64") {
            auto value = *static_cast<const std::int64_t *>(api.object_unbox(object));
            if (value >= 0) return std::uint64_t(value);
        }
        return {};
    }
    std::optional<std::vector<std::uint64_t>> entity_targets(Roots &roots, Pointer properties) {
        std::vector<std::uint64_t> out;
        bool observed = false;
        auto one = property_value(roots, properties, "target");
        if (one) {
            auto id = entity_id_value(one);
            if (!id) return {};
            observed = true;
            if (*id && *id != UINT64_MAX) out.push_back(*id);
        }
        auto list = property_value(roots, properties, "target_list");
        if (list) {
            const auto type = object_type(list);
            if (!type.starts_with("System.Collections.Generic.List<") &&
                !type.starts_with("System.Collections.Generic.List`1")) return {};
            const auto count = scalar(roots, list, "get_Count");
            if (!count || *count < 0 || *count > 64 || std::floor(*count) != *count) return {};
            auto item = object_method(list, "get_Item", Result::Number, true);
            if (!item.method || (item.result_type != "System.UInt64" && item.result_type != "System.Int64")) return {};
            observed = true;
            for (std::int32_t index = 0; index < *count; ++index) {
                Pointer args[]{&index};
                auto id = entity_id_value(invoke(roots, item, list, args));
                if (!id) return {};
                if (*id && *id != UINT64_MAX) out.push_back(*id);
            }
        }
        if (!observed) return {};
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
    void read_control_targets(Roots &roots, Pointer properties, mechanisms::Observation &out) {
        auto targets = entity_targets(roots, properties);
        if (!targets) return;
        if (out.control_targets && *out.control_targets != *targets) out.control_targets_conflict = true;
        else out.control_targets = std::move(targets);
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
        try {
            const auto dot=name.rfind('.');
            value=dot==std::string::npos ? klass("Gameplay.Beyond.dll", "Beyond.Gameplay.Core", name.c_str()) :
                klass("Gameplay.Beyond.dll",name.substr(0,dot).c_str(),name.substr(dot+1).c_str());
        }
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
    std::optional<Vector> vector_field(Roots &roots, Pointer object, const char *name) {
        const auto boxed = entity_field(roots, object, name, Result::Vector);
        if (!boxed) return {};
        Vector value;
        std::memcpy(value.data(), api.object_unbox(boxed), sizeof(value));
        for (const auto v : value) if (!std::isfinite(v)) return {};
        return value;
    }
    std::optional<std::uint64_t> interaction_uid(Roots &roots, Pointer object) {
        auto getter = object_method(object, "get_instanceUid", Result::Number);
        auto boxed = invoke(roots, getter, object);
        if (!boxed) return {};
        if (getter.result_type == "System.UInt32")
            return *static_cast<const std::uint32_t *>(api.object_unbox(boxed));
        if (getter.result_type == "System.UInt64")
            return *static_cast<const std::uint64_t *>(api.object_unbox(boxed));
        return {};
    }
    std::optional<std::int32_t> interaction_shape(Roots &roots, Pointer object,
                                                 const char *field_name, const char *enum_name) {
        auto boxed = entity_field(roots, object, field_name);
        if (!boxed || canonical_type(object_type(boxed)) != canonical_type(enum_name)) return {};
        // Reading the enum's declared numeric backing field avoids assuming an
        // enum ABI from its size/name or treating an arbitrary object as int32.
        return integer_value(entity_field(roots, boxed, "value__", Result::Number));
    }
    std::vector<Pointer> interaction_list(Roots &roots, Pointer list, std::size_t maximum,
                                         mechanisms::InteractionSiteObservation &out,
                                         std::chrono::steady_clock::time_point deadline) {
        std::vector<Pointer> values;
        if (!list) return values;
        const auto count = scalar(roots, list, "get_Count");
        auto item = object_method(list, "get_Item", Result::Reference, true);
        if (!count || *count < 0 || *count > 4096 || std::floor(*count) != *count || !item.method) {
            out.error += "interaction-list-signature-unavailable; ";
            return values;
        }
        const auto length = static_cast<std::size_t>(*count);
        out.truncated |= length > maximum;
        for (std::uint32_t index = 0; index < (std::min)(length, maximum); ++index) {
            if (std::chrono::steady_clock::now() >= deadline) { out.truncated = true; break; }
            Pointer args[]{&index};
            if (auto value = invoke(roots, item, list, args)) values.push_back(value);
        }
        return values;
    }
    void interaction_world_geometry(Roots &roots, Pointer owner,
                                     mechanisms::InteractionSiteCandidate &site) {
        // Static evidence in shipped Gameplay.Beyond.dll:
        // TriggerObserverComponent._CheckOverlap RVA 0x5555aa0: local center
        // * Root.scale, rotated by Root.transform.rotation, then translated by
        // Root.transform.position. The box uses scaled full size and inverse
        // transform rotation. Sphere uses max(radius * scale), plus the player's
        // radius. m_sphere3/m_box3 are LOCAL ray-test caches, not world bounds.
        // We intentionally do not call _CheckOverlap or any initialization hook.
        auto root = reference(roots, owner, "get_rootCom");
        auto transform = reference(roots, root, "get_transform");
        auto position = vector(roots, transform, "get_position");
        auto scale = vector(roots, root, "get_scale");
        if (!transform || !position || !scale || !site.local_anchor) return;
        auto getter = exact_method(api.object_get_class(transform), "get_rotation", "UnityEngine.Quaternion", {});
        auto boxed = invoke(roots, getter, transform);
        if (!boxed) return;
        mechanisms::InteractionRotation rotation;
        std::memcpy(rotation.data(), api.object_unbox(boxed), sizeof(rotation));
        double norm = 0;
        for (const float value : rotation) {
            if (!std::isfinite(value)) return;
            norm += static_cast<double>(value) * value;
        }
        if (std::abs(norm - 1.0) > 0.002) { site.error += "invalid-world-rotation; "; return; }
        for (const float value : *scale)
            if (value <= 0 || value > 10000) { site.error += "unsupported-scale; "; return; }
        Vector local = *site.local_anchor;
        for (std::size_t axis = 0; axis < 3; ++axis) local[axis] *= (*scale)[axis];
        const Vector q{rotation[0], rotation[1], rotation[2]};
        const auto cross = [](const Vector &a, const Vector &b) -> Vector {
            return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                    a[0] * b[1] - a[1] * b[0]};
        };
        auto twice_cross = cross(q, local);
        for (auto &value : twice_cross) value *= 2;
        const auto rotated_cross = cross(q, twice_cross);
        Vector center;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            center[axis] = (*position)[axis] + local[axis] + rotation[3] * twice_cross[axis] + rotated_cross[axis];
            if (!std::isfinite(center[axis])) return;
        }
        site.world_anchor = center;
        site.world_rotation = rotation;
        site.provenance = "live-trigger-local-geometry+live-root-transform; native-overlap-formula";
        site.evidence.push_back("TriggerObserverComponent._CheckOverlap:RVA=0x5555aa0; box-branch:RVA=0x660b6fc");
        if (site.shape == "sphere" && site.local_radius && *site.local_radius > 0 && *site.local_radius < 10000) {
            Vector radii;
            for (std::size_t axis = 0; axis < 3; ++axis)
                radii[axis] = static_cast<float>(*site.local_radius) * (*scale)[axis];
            site.world_radii = radii;
            site.world_radius = (std::max)({radii[0], radii[1], radii[2]});
            site.geometry_verified = true;
        } else if (site.shape == "box" && site.local_size) {
            auto size = *site.local_size;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                size[axis] *= (*scale)[axis];
                if (!std::isfinite(size[axis]) || size[axis] <= 0 || size[axis] > 100000) return;
            }
            site.world_size = size;
            site.geometry_verified = true;
        }
        // _CheckOverlap tests a body sample and player radius. Even verified
        // world trigger geometry is not yet a reachable feet/stance witness.
        site.usable_for_approach = false;
    }
    void interaction_world_polygon(Roots &roots, Pointer owner, Pointer data,
                                    mechanisms::InteractionSiteCandidate &site,
                                    mechanisms::InteractionSiteObservation &out,
                                    std::chrono::steady_clock::time_point deadline) {
        // MultiTriggerObserverComponent.CheckInPolyRange RVA 0x7e6fd14:
        // first test position + raw center +/- raw size/2 in WORLD axes;
        // then inverse(Translate(position) * Rotate(yaw)) maps the body point
        // into cached convexPolyArea (ANY convex piece). Unlike its box/sphere
        // branch, this deliberately uses neither Root.scale nor full rotation.
        const auto check_budget = [&] {
            if (std::chrono::steady_clock::now() >= deadline) {
                out.truncated = true;
                throw std::runtime_error("interaction-polygon-time-budget");
            }
        };
        check_budget();
        if (!site.local_anchor || !site.local_size) return;
        auto root = reference(roots, owner, "get_rootCom");
        auto transform = reference(roots, root, "get_transform");
        const auto position = vector(roots, transform, "get_position");
        const auto euler = vector(roots, transform, "get_eulerAngles");
        if (!position || !euler) { site.error += "polyline-transform-unavailable; "; return; }
        for (const auto v : *euler) if (!std::isfinite(v)) return;
        Vector lower, upper, center;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const auto size = (*site.local_size)[axis];
            if (size <= 0 || size > 100000 || !std::isfinite((*position)[axis])) return;
            center[axis] = (*position)[axis] + (*site.local_anchor)[axis];
            lower[axis] = center[axis] - size * .5f;
            upper[axis] = center[axis] + size * .5f;
            if (!std::isfinite(lower[axis]) || !std::isfinite(upper[axis])) return;
        }
        const auto area = entity_field(roots, data, "triggerPolyArea", Result::Reference);
        const auto area_count = scalar(roots, area, "get_Count");
        if (!area_count || *area_count < 3) { site.error += "polyline-not-initialized; "; return; }
        const auto convex = entity_field(roots, data, "convexPolyArea", Result::Reference);
        const auto piece_count = scalar(roots, convex, "get_Count");
        constexpr std::size_t max_pieces = 32, max_vertices = 512;
        if (!piece_count || *piece_count <= 0 || std::floor(*piece_count) != *piece_count) {
            site.error += "polyline-convex-cache-unavailable; "; return;
        }
        if (*piece_count > max_pieces) { out.truncated = true; site.error += "polyline-piece-limit; "; return; }
        const auto pieces = interaction_list(roots, convex, max_pieces, out, deadline);
        if (pieces.size() != static_cast<std::size_t>(*piece_count)) return;
        const double yaw = (*euler)[1] * (3.14159265358979323846 / 180.0);
        const double cosine = std::cos(yaw), sine = std::sin(yaw);
        std::vector<std::vector<Vector>> polygons;
        std::size_t vertex_count = 0;
        for (const auto piece : pieces) {
            check_budget();
            const auto count = scalar(roots, piece, "get_Count");
            auto item = exact_method(api.object_get_class(piece), "get_Item", "UnityEngine.Vector2", {"System.Int32"});
            if (!count || *count < 3 || *count > max_vertices || std::floor(*count) != *count || !item.method) {
                site.error += "polyline-vertex-cache-invalid; "; return;
            }
            vertex_count += static_cast<std::size_t>(*count);
            if (vertex_count > max_vertices) { out.truncated = true; site.error += "polyline-vertex-limit; "; return; }
            std::vector<Vector> polygon;
            for (std::int32_t index = 0; index < static_cast<std::int32_t>(*count); ++index) {
                check_budget();
                Pointer args[]{&index};
                auto boxed = invoke(roots, item, piece, args);
                if (!boxed) { site.error += "polyline-vertex-read-failed; "; return; }
                std::array<float, 2> local;
                std::memcpy(local.data(), api.object_unbox(boxed), sizeof(local));
                if (!std::isfinite(local[0]) || !std::isfinite(local[1])) return;
                Vector world{static_cast<float>((*position)[0] + cosine * local[0] + sine * local[1]),
                    center[1], static_cast<float>((*position)[2] - sine * local[0] + cosine * local[1])};
                for (const auto v : world) if (!std::isfinite(v)) return;
                polygon.push_back(world);
            }
            polygons.push_back(std::move(polygon));
        }
        check_budget();
        // Commit only a complete copy. Truncated pieces cannot establish any
        // usable region, even if an earlier convex piece happened to be read.
        site.world_anchor = center;
        site.world_rotation = mechanisms::InteractionRotation{0, 0, 0, 1};
        site.world_bounds_min = lower;
        site.world_bounds_max = upper;
        site.world_polygons = std::move(polygons);
        site.geometry_verified = true;
        site.provenance = "live-SingleTriggerData.convexPolyArea+world-AABB+live-root-yaw; native-polyline-overlap-formula";
        site.evidence.push_back("MultiTriggerObserverComponent.CheckInPolyRange:RVA=0x7e6fd14; polygon-union:RVA=0x4f219e0; body-sample world AABB AND convex-piece union");
    }
    void read_interaction_sites(Roots &roots, Pointer entity, Pointer primary_core,
                                const mechanisms::Request &request, mechanisms::Observation &observation) {
        auto &out = observation.interaction;
        out.entity_id = observation.resolved_entity_id;
        out.sampled_ms = observation.sampled_ms;
        out.entity_loaded = observation.entity_loaded;
        out.source = "client-loaded-interaction-components";
        constexpr std::size_t max_components = 12, max_conditions = 16, max_sites = 48;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
        const auto budget_exhausted = [&] {
            if (std::chrono::steady_clock::now() < deadline) return false;
            out.truncated = true;
            return true;
        };
        auto field = [&](Pointer object, const char *name) { return entity_field(roots, object, name, Result::Reference); };
        // GetPos can synchronize lazily, so read the already-live cached state
        // instead of calling it. Static binary evidence: GetPos(3), RVA
        // 0x45f91a0; _SyncMainCharPosRot 0x4eb47d0; .cctor 0x60eee10.
        auto center = static_reference(roots, world_class, "gameplayCenterManager");
        if (center) {
            out.player_sample_source = "GameplayCenterManager.cached-main-character+live-CENTER_OFFSET/CENTER_RADIUS";
            const auto initialized = boolean_field(roots, center, "m_mainCharPosInit");
            const auto frozen = boolean_field(roots, center, "<isFreeze>k__BackingField");
            const auto mode = interaction_shape(roots, center, "<externalMode>k__BackingField",
                "Beyond.Gameplay.Core.GameplayCenterExternalMode");
            if (initialized && frozen && mode) {
                out.player_sample_is_main_character = *initialized && !*frozen && *mode == 0;
                if (*out.player_sample_is_main_character) {
                    auto static_float = [&](const char *name) -> std::optional<double> {
                        Pointer iterator = nullptr;
                        std::size_t inspected = 0;
                        while (auto item = api.class_get_fields(api.object_get_class(center), &iterator)) {
                            if (++inspected > 128) return {};
                            if (std::strcmp(api.field_get_name(item), name) ||
                                !(api.field_get_flags(item) & static_flag) ||
                                api.type_name(api.field_get_type(item)) != "System.Single") continue;
                            float value = 0;
                            api.field_static_get_value(item, &value);
                            return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
                        }
                        return {};
                    };
                    out.player_gameplay_position = vector_field(roots, center, "m_mainCharPos");
                    out.player_center_offset = static_float("CENTER_OFFSET");
                    out.player_sample_radius = static_float("CENTER_RADIUS");
                    if (out.player_gameplay_position && out.player_center_offset &&
                        std::abs(*out.player_center_offset) < 10 && out.player_sample_radius &&
                        *out.player_sample_radius > 0 && *out.player_sample_radius < 10) {
                        auto position = *out.player_gameplay_position;
                        position[1] += static_cast<float>(*out.player_center_offset);
                        out.player_sample_world = position;
                        out.evidence.push_back("GameplayCenterManager.GetPos(3):RVA=0x45f91a0; MovementComponent.m_logicPos cache + up*CENTER_OFFSET");
                        // Entity.get_position reads RootComponent.m_position,
                        // whereas the trigger centre caches Movement.m_logicPos.
                        // Compare both in this observation; never assume equal
                        // merely because SampleState calls the former 'logic'.
                        if (!budget_exhausted()) {
                            auto character = invoke(roots, method(instance_class, "get_mainCharPtr", Result::Object, true));
                            if (character && boolean(roots, character, "IsValid") == true) {
                                const auto nav_position = vector(roots, character, "get_position");
                                auto movement = reference(roots, character, "get_movementComponent");
                                const auto movement_position = vector_field(roots, movement, "m_logicPos");
                                auto character_root = reference(roots, character, "get_rootCom");
                                auto character_transform = reference(roots, character_root, "get_transform");
                                const auto actor = scalar(roots, character_transform, "GetInstanceID");
                                const auto close = [](const Vector &a, const Vector &b) {
                                    double squared = 0;
                                    for (std::size_t axis = 0; axis < 3; ++axis) {
                                        const double delta = static_cast<double>(a[axis]) - b[axis];
                                        squared += delta * delta;
                                    }
                                    return squared <= .01; // 10 cm, including cached-tick lag.
                                };
                                if (!budget_exhausted() && nav_position && movement_position && actor && last_actor &&
                                    static_cast<std::uintptr_t>(static_cast<std::int64_t>(*actor)) == last_actor &&
                                    close(*movement_position, *out.player_gameplay_position) &&
                                    close(*nav_position, *out.player_gameplay_position)) {
                                    Vector offset;
                                    for (std::size_t axis = 0; axis < 3; ++axis)
                                        offset[axis] = (*out.player_sample_world)[axis] - (*nav_position)[axis];
                                    out.player_body_offset = offset;
                                    out.nav_origin_verified = true;
                                    out.evidence.push_back("same-sample Entity.get_position / Movement.m_logicPos / gameplay-centre agree within 0.1m; current SampleState actor identity matches");
                                }
                            }
                        }
                    }
                }
            }
        }
        // Operation declarations identify actual component programs. Look up
        // each exact live instance without initialization; never substitute the
        // primary core's actions for a secondary operation's declared entry.
        const auto operation_types=mechanisms::interaction_entry_components(request.capabilities);
        if(request.capabilities.empty())return; // independent player-origin sample, no entity queries
        for(const auto &requested_type:operation_types) {
        if(budget_exhausted())break;
        try {
        auto core=object_type(primary_core)==requested_type ? primary_core : component(roots,entity,requested_type.c_str());
        if(!core || object_type(core)!=requested_type || reference(roots,core,"get_entity")!=entity) {
            out.error+="operation-component-identity-unconfirmed:"+requested_type+"; ";continue;
        }
        const auto operation_uid=interaction_uid(roots,core);
        auto append = [&](Pointer comp, Pointer condition, Pointer observer, Pointer multi_data,
                          std::size_t comp_index, std::size_t condition_index, std::size_t geometry_index) {
            if (budget_exhausted() || out.candidates.size() >= max_sites) { out.truncated = true; return; }
            mechanisms::InteractionSiteCandidate site;
            site.sampled_ms = out.sampled_ms;
            if (out.player_sample_world)
                site.tested_player_point = "GameplayCenterManager.GetPos(channel=3); cached-actor-position+live-CENTER_OFFSET";
            site.source = multi_data ? "multi-trigger-observer-data" : "trigger-observer-component";
            site.component_type = object_type(comp);
            site.observer_type = object_type(observer);
            site.requested_operation_component=requested_type;
            site.operation_component_type=object_type(core);
            site.operation_component_uid=operation_uid;
            site.identity = std::to_string(out.entity_id) + ":" + requested_type + ":" +
                            (operation_uid?std::to_string(*operation_uid):"uid-unavailable") + ":" + std::to_string(comp_index) + ":" +
                            std::to_string(condition_index) + ":" + std::to_string(geometry_index);
            const auto condition_type = object_type(condition);
            // Association with this trigger is explicit. Association with a
            // particular desired action/effect remains the planner's job.
            site.bound_to_trigger = condition && !multi_data;
            if (condition_type == "Beyond.Gameplay.Core.ClickTrigger") site.operation_kind = "button";
            else if (condition_type == "Beyond.Gameplay.Core.AttackTrigger") site.operation_kind = "attack";
            else if (condition_type == "Beyond.Gameplay.Core.StepOnTrigger") site.operation_kind = "step_on";
            else if (condition_type == "Beyond.Gameplay.Core.ScanTrigger") site.operation_kind = "scan";
            else site.operation_kind = condition_type;
            site.evidence.push_back("InteractiveCoreComponent.m_triggerComponents -> BaseTriggerComponentForInt.m_triggerConditionList");
            site.evidence.push_back("capability.component -> TryGetComponent(exact Type, initialize=false); actual type and entity owner matched");
            try {
                site.component_uid = interaction_uid(roots, comp);
                site.observer_uid = interaction_uid(roots, observer);
                site.component_enabled = boolean_field(roots, comp, "m_isTriggerCompEnabled");
                site.initialized = boolean(roots, observer, "get_isInitialized");
                site.started = boolean(roots, observer, "get_isStarted");
                site.released = boolean(roots, observer, "get_isReleased");
                site.trigger_enabled = boolean_field(roots, observer, "m_triggerEnabled");
                site.condition_succeeded = boolean(roots, condition, "get_checkConditionSucceed");
                site.check_succeeded_now = boolean(roots, condition, "get_checkSucceed");
                site.locked = boolean(roots, condition, "get_isLocked");
                site.has_logic_cooldown = boolean(roots, condition, "get_hasLogicCd");
                site.condition_failed = boolean(roots, condition, "get_isConditionFailed");
                if (budget_exhausted()) throw std::runtime_error("interaction-sample-time-budget");
                site.option_key = integer_value(invoke(roots,
                    object_method(condition, "get_interactOptionKey", Result::Number), condition));
                site.trigger_id = integer_value(entity_field(roots, condition, "triggerId", Result::Number));
                site.action_trigger_id = site.trigger_id;
                if (site.operation_kind == "button" && site.trigger_id && !budget_exhausted()) {
                    // Metadata resolves this exact field as Dictionary<Int32,
                    // System.Action>. Inspect the delegate; never invoke it.
                    auto actions = field(core, "m_triggerActionDict");
                    auto getter = actions ? exact_method(api.object_get_class(actions), "TryGetValue", "System.Boolean",
                        {"System.Int32", "System.Action&"}) : ResolvedMethod{};
                    Pointer action = nullptr;
                    auto trigger_id = *site.trigger_id;
                    Pointer arguments[]{&trigger_id, &action};
                    auto found = invoke(roots, getter, actions, arguments);
                    roots.keep(action);
                    if (found && *static_cast<const std::uint8_t *>(api.object_unbox(found)) && action) {
                        auto target = reference(roots, action, "get_Target");
                        auto method_info = reference(roots, action, "get_Method");
                        site.action_method = mechanism_string(roots, method_info, "get_Name");
                        site.action_owner = object_type(target);
                        // A multicast Action's get_Method/Target describes only
                        // its last element. Do not turn that into a full binding.
                        auto invocations = field(action, "delegates");
                        const MethodKey key{api.object_get_class(action), "delegates", Result::Reference, false, false};
                        const auto resolved = fields.find(key);
                        const bool single = resolved != fields.end() && resolved->second && !invocations;
                        site.action_bound_to_core = single && target == core && !site.action_method.empty();
                        site.evidence.push_back("exact operation component.m_triggerActionDict[ClickTrigger.triggerId] -> delegate.Method.Name/Target; Target equals this component instance (not invoked)");
                        if (!single) site.error += "delegate-invocation-list-unconfirmed; ";
                    }
                }
                if (budget_exhausted()) throw std::runtime_error("interaction-sample-time-budget");
                if (!multi_data) {
                    site.local_anchor = vector(roots, observer, "get_triggerCenter");
                    site.local_size = vector(roots, observer, "get_triggerSize");
                    site.local_radius = scalar(roots, observer, "get_triggerRadius");
                    site.shape_value = interaction_shape(roots, observer, "m_triggerShape",
                        "Beyond.Gameplay.Core.TriggerObserverComponent.Shape");
                    if (site.shape_value) {
                        switch (*site.shape_value) {
                        case 0: site.shape = "none"; break;
                        case 1: site.shape = "box"; break;
                        case 2: site.shape = "sphere"; break;
                        case 3: site.shape = "polyline"; break;
                        case 4: site.shape = "infinite"; break;
                        default: site.shape = "unknown"; break;
                        }
                    }
                    site.local_check_offset = vector_field(roots, observer, "m_checkOffset");
                    site.interactive_direction_check = boolean_field(roots, observer, "m_interactiveDirectionCheck");
                    site.player_direction_check = boolean_field(roots, observer, "m_playerDirectionCheck");
                    site.check_radius = numeric_field(roots, observer, "m_checkRadius");
                    site.check_height = numeric_field(roots, observer, "m_checkHeight");
                    site.check_angle = numeric_field(roots, observer, "m_checkAngle");
                    site.check_angle_offset = numeric_field(roots, observer, "m_checkAngleOffset");
                    site.leader_in_trigger_now = boolean(roots, observer, "get_isLeaderInTrigger");
                    site.raw_leader_in_trigger_now = boolean(roots, observer, "get_rawIsLeaderInTrigger");
                    if (budget_exhausted()) throw std::runtime_error("interaction-sample-time-budget");
                    // Read the observer's own owner, not the requested author's
                    // entity position. Mismatched ownership remains diagnostic.
                    auto owner = reference(roots, observer, "get_entity");
                    if (owner != entity) site.error += "observer-owner-mismatch; ";
                    else interaction_world_geometry(roots, owner, site);
                    if (site.shape != "sphere" && site.shape != "box")
                        site.error += "unsupported-trigger-geometry; ";
                } else {
                    site.region_trigger_id = integer_value(entity_field(roots, multi_data, "triggerId", Result::Number));
                    auto property = field(condition, "m_propertyStateData");
                    const auto selected_id = integer_value(entity_field(roots, property, "triggerId", Result::Number));
                    site.bound_to_trigger = selected_id && site.region_trigger_id == selected_id;
                    site.shape_value = interaction_shape(roots, multi_data, "shape", "Beyond.Gameplay.EInteractiveTriggerShape");
                    if (site.shape_value) switch (*site.shape_value) {
                    case 0: site.shape = "none"; break;
                    case 1: site.shape = "box"; break;
                    case 2: site.shape = "sphere"; break;
                    case 3: site.shape = "polyline"; break;
                    case 4: site.shape = "infinite"; break;
                    default: site.shape = "unknown"; break;
                    }
                    site.local_anchor = vector_field(roots, multi_data, "center");
                    site.local_size = vector_field(roots, multi_data, "size");
                    site.local_radius = numeric_field(roots, multi_data, "radius");
                    site.local_check_offset = vector_field(roots, multi_data, "checkOffset");
                    site.interactive_direction_check = boolean_field(roots, multi_data, "interactiveDirectionCheck");
                    site.player_direction_check = boolean_field(roots, multi_data, "playerDirectionCheck");
                    site.check_radius = numeric_field(roots, multi_data, "checkRadius");
                    site.check_height = numeric_field(roots, multi_data, "checkHeight");
                    site.check_angle = numeric_field(roots, multi_data, "checkAngle");
                    site.leader_in_trigger_now = boolean_field(roots, multi_data, "isLeaderInTrigger");
                    site.evidence.push_back("InteractiveBaseTrigger._CheckIsLeaderInTrigger:RVA=0x55559a0; PropertyStateData.triggerId -> MultiTriggerObserver.GetTrigger(id):RVA=0x7e70230 (exact selected region)");
                    if (budget_exhausted()) throw std::runtime_error("interaction-sample-time-budget");
                    auto owner = reference(roots, observer, "get_entity");
                    if (owner != entity) site.error += "observer-owner-mismatch; ";
                    else if (site.shape == "polyline")
                        interaction_world_polygon(roots, owner, multi_data, site, out, deadline);
                    else if (site.shape == "box" || site.shape == "sphere") {
                        interaction_world_geometry(roots, owner, site);
                        site.evidence.push_back("MultiTriggerObserverComponent._CheckOverlap:RVA=0x7e717b8; box/sphere use Root scale and full transform rotation");
                    } else site.error += "unsupported-trigger-geometry; ";
                    if (!site.bound_to_trigger) site.error += "multi-trigger-selected-id-mismatch; ";
                }
            } catch (const std::exception &e) { site.error += e.what(); }
            out.candidates.push_back(std::move(site));
        };
        auto components = field(core, "m_triggerComponents");
        // Null and absent are distinct: false is only emitted when this exact
        // field was resolved successfully on the current runtime class.
        if (core) {
            const MethodKey key{api.object_get_class(core), "m_triggerComponents", Result::Reference, false, false};
            if (auto it = fields.find(key); it != fields.end() && it->second)
                if(components || !out.trigger_collection_found)out.trigger_collection_found = components != nullptr;
        }
        if (const auto count = scalar(roots, components, "get_Count"); count && *count >= 0 && *count <= 4096)
            out.trigger_component_count = out.trigger_component_count.value_or(0)+static_cast<std::int32_t>(*count);
        auto component_values = interaction_list(roots, components, max_components, out, deadline);
        for (std::size_t ci = 0; ci < component_values.size(); ++ci) {
            if (budget_exhausted()) break;
            auto comp = component_values[ci];
            auto conditions = interaction_list(roots, field(comp, "m_triggerConditionList"), max_conditions, out, deadline);
            for (std::size_t ti = 0; ti < conditions.size(); ++ti) {
                if (budget_exhausted()) break;
                auto condition = conditions[ti];
                const auto use_multi = boolean_field(roots, condition, "m_useMultiTrigger");
                if (use_multi == true) {
                    auto observer = field(condition, "m_multiObserverComponent");
                    auto property = field(condition, "m_propertyStateData");
                    auto region_id = integer_value(entity_field(roots, property, "triggerId", Result::Number));
                    // The actual leader predicate chooses one region by the
                    // property's id. ClickTrigger.triggerId is a separate action
                    // dictionary key; enumerating all regions would bind unrelated
                    // touch/button areas to the same requested opening action.
                    auto getter = observer ? exact_method(api.object_get_class(observer), "GetTrigger",
                        "Beyond.Gameplay.SingleTriggerData", {"System.Int32"}) : ResolvedMethod{};
                    if (region_id && getter.method && !budget_exhausted()) {
                        Pointer args[]{&*region_id};
                        if (auto selected = invoke(roots, getter, observer, args))
                            append(comp, condition, observer, selected, ci, ti, static_cast<std::uint32_t>(*region_id));
                        else out.error += "multi-trigger-selected-region-unavailable; ";
                    } else out.error += "multi-trigger-selection-signature-unavailable; ";
                } else if (use_multi == false) {
                    if (auto observer = field(condition, "m_observerComponent"))
                        append(comp, condition, observer, nullptr, ci, ti, 0);
                    else out.error += "bound-trigger-observer-unavailable; ";
                } else out.error += "trigger-observer-selection-unavailable; ";
                if (out.candidates.size() >= max_sites) { out.truncated = true; break; }
            }
            if (out.candidates.size() >= max_sites) break;
        }
        } catch(const std::exception &e) {
            out.error+="operation-component:"+requested_type+":"+e.what()+"; ";
        }
        if(out.candidates.size()>=max_sites) {out.truncated=true;break;}
        }
        if (out.candidates.empty()) out.error += "no-bound-interaction-site-observed; ";
        if (out.truncated) out.error += "interaction-candidates-truncated; ";
        out.evidence.push_back("read-only getters/fields; no component initialization; no interaction calls");
    }
    mechanisms::Observation read_player_interaction_origin() {
        mechanisms::Observation out;
        out.sampled_ms=GetTickCount64();
        if(!callback || !last_actor) {out.error="main-character-origin-unavailable";return out;}
        try {
            Roots roots(api);
            read_interaction_sites(roots,nullptr,nullptr,mechanisms::Request{},out);
            out.interaction.source="client-current-main-character-origin";
        }catch(const std::exception &e){out.interaction.error=e.what();}
        return out;
    }
    std::string mechanism_string(Roots &roots, Pointer object, const char *name) {
        auto value = invoke(roots, object_method(object, name, Result::String), object);
        if (!value) return {};
        char text[256]{};
        target_string(text, value);
        return text;
    }
    void read_door_view(Roots &roots, Pointer logic, mechanisms::Observation &out) {
        // These authored doors use the custom model FSM, not Animator's state
        // info (which is empty for their PlayableGraph). Inspect only this door.
        auto ref = [&](Pointer object, const char *name) {
            return entity_field(roots, object, name, Result::Reference);
        };
        auto perform = ref(logic, "m_commonPerformComponent");
        auto proxy = ref(perform, "m_modelViewStateCtrlProxy");
        out.door_model = mechanism_string(roots, proxy, "get_modelId");
        if (boolean(roots, proxy, "get_IsReady") != true ||
            boolean(roots, proxy, "get_IsValid") != true) return;
        auto view = ref(proxy, "m_controller");
        if (boolean_field(roots, view, "m_isReleased") != false ||
            boolean_field(roots, view, "m_isPaused") != false ||
            boolean_field(roots, view, "m_isPlaying") != true) return;
        auto single = [&](Pointer list) -> Pointer {
            if (scalar(roots, list, "get_Count") != 1) return nullptr;
            std::int32_t index = 0;
            Pointer args[]{&index};
            return invoke(roots, object_method(list, "get_Item", Result::Reference, true), list, args);
        };
        auto animator = single(ref(view, "m_modelAnimators"));
        auto machine = single(ref(animator, "m_animStateMachines"));
        if (!machine) return;
        auto state = ref(machine, "m_currentState");
        out.door_view_state = mechanism_string(roots, state, "get_stateName");
        auto transition = boolean_field(roots, machine, "m_isInTransition");
        auto queued = scalar(roots, ref(machine, "m_changeStatesQueue"), "get_Count");
        auto next = ref(machine, "m_nextState");
        if (!transition || !queued ||
            !fields.at({api.object_get_class(machine), "m_nextState", Result::Reference, false, false}))
            return;
        out.door_view_settled = !*transition && *queued == 0 && !next &&
            boolean_field(roots, machine, "m_isPaused") == false &&
            boolean_field(roots, machine, "m_isPlaying") == true &&
            !out.door_view_state.empty(); // Exact open/closed view binding belongs to the capability predicate.
    }
    void read_resource_script(Roots &roots, Pointer scene, Pointer entities,
                              mechanisms::ResourceObservation &out) {
        auto system = reference(roots, scene, "get_scriptControlSys");
        if (!system) return;
        const auto type = api.object_get_class(system);
        std::uint64_t entity_id = out.resolved_entity_id;
        Pointer entity_args[]{&entity_id};
        if (entity_id) {
            auto registered = exact_method(type, "HasRegisterEntity", "System.Boolean", {"System.UInt64"});
            if (auto boxed = invoke(roots, registered, system, entity_args))
                out.script_registered = *static_cast<const std::uint8_t *>(api.object_unbox(boxed)) != 0;
            if (out.script_registered == true) {
                // CheckEntityStatus applies the entity override before the
                // script enable bit. It only reads already registered data.
                auto check = exact_method(type, "CheckEntityStatus", "System.Boolean", {"System.UInt64"});
                if (auto boxed = invoke(roots, check, system, entity_args)) {
                    out.script_enabled = *static_cast<const std::uint8_t *>(api.object_unbox(boxed)) != 0;
                    out.script_requires_default_scope = false;
                    out.source += ";current-script-effective-status";
                    return;
                }
            }
        }
        // GetRuntimeData is intentionally NOT used: it allocates on a miss.
        // Unregistering a streamed root retains its logic-id record and enable
        // bit, while scene reset clears both collections. Read that existing
        // record, requiring initialization and an exact logic-id round trip.
        auto lookup = entity_field(roots, system, "m_logicIdToScriptRuntimeIndexMap");
        auto records = entity_field(roots, system, "m_runtimeScriptControlArrayData", Result::Reference);
        if (!lookup || !records || boolean(roots, lookup, "get_IsCreated") != true) return;
        auto find = exact_method(api.object_get_class(lookup), "TryGetValue", "System.Boolean",
                                 {"System.UInt64", "System.Int32&"});
        auto logic_id = out.request.logic_id;
        std::int32_t index = -1;
        Pointer lookup_args[]{&logic_id, &index};
        auto found = invoke(roots, find, lookup, lookup_args);
        if (!found || !*static_cast<const std::uint8_t *>(api.object_unbox(found))) return;
        const auto length = scalar(roots, records, "get_Length");
        if (index < 0 || !length || *length <= index || *length > 1000000) return;
        auto item = exact_method(api.object_get_class(records), "get_Item",
            "Beyond.Gameplay.Core.DynamicScene.RuntimeScriptControlEntityData", {"System.Int32"});
        Pointer item_args[]{&index};
        auto record = invoke(roots, item, records, item_args);
        if (!record) return;
        const auto recorded_id = entity_id_value(entity_field(roots, record, "logicId", Result::Number));
        if (!recorded_id || *recorded_id != logic_id) {
            out.error += "resident-resource-identity-mismatch; ";
            return;
        }
        if (boolean_field(roots, record, "hasSetEnable") != true) return;
        const auto enabled = boolean_field(roots, record, "enable");
        if (!enabled) return;
        out.identity_matches = true;
        out.source += *enabled ? ";resident-script-raw-enabled" : ";resident-script-raw-disabled";
        if (entity_id) {
            auto override_getter = exact_method(api.object_get_class(entities), "CheckEntityOverrideShouldLoad",
                "System.Boolean", {"System.UInt64", "System.Boolean&"});
            bool value = false;
            Pointer args[]{&entity_id, &value};
            auto override_found = invoke(roots, override_getter, entities, args);
            if (!override_found) {
                out.error += "resource-override-status-unavailable; ";
            } else if (*static_cast<const std::uint8_t *>(api.object_unbox(override_found))) {
                out.script_enabled = value;
                out.script_requires_default_scope = false;
                out.source += ";current-entity-load-override";
            } else {
                out.script_enabled = enabled;
                out.script_requires_default_scope = false;
                out.source += ";resident-script-effective-enable";
            }
        } else {
            // The caller's authored predicate must exclude activity control
            // and non-default resource variants for this resident-only path.
            // Resolve the persistent logical override independently of streaming.
            // A controller redirection has additional visibility composition;
            // do not substitute the controller's value for the source's value.
            auto redirects = entity_field(roots, entities, "m_overrideSourceToController", Result::Reference);
            auto overrides = entity_field(roots, entities, "m_currentOverrideShowState");
            if (!redirects || !overrides || boolean(roots, overrides, "get_IsCreated") != true) {
                out.error += "resident-resource-override-cache-unavailable; ";
                return;
            }
            auto redirect_getter = exact_method(api.object_get_class(redirects), "TryGetValue",
                "System.Boolean", {"System.UInt64", "System.UInt64&"});
            std::uint64_t controller_id = 0;
            Pointer redirect_args[]{&logic_id, &controller_id};
            auto redirected = invoke(roots, redirect_getter, redirects, redirect_args);
            if (!redirected) { out.error += "resource-override-redirection-unconfirmed; "; return; }
            if (*static_cast<const std::uint8_t *>(api.object_unbox(redirected))) {
                out.error += "resource-override-controller-unconfirmed:" + std::to_string(controller_id) + "; ";
                return;
            }
            auto override_getter = exact_method(api.object_get_class(overrides), "TryGetValue",
                "System.Boolean", {"System.UInt64", "System.Boolean&"});
            bool value = false;
            Pointer override_args[]{&logic_id, &value};
            auto override_found = invoke(roots, override_getter, overrides, override_args);
            if (!override_found) { out.error += "resource-logical-override-unconfirmed; "; return; }
            out.script_enabled = *static_cast<const std::uint8_t *>(api.object_unbox(override_found))
                ? std::optional<bool>(value) : enabled;
            out.script_requires_default_scope = true;
            out.source += ";resident-script-logical-override-only";
        }
    }
    bool resource_control_registered(Roots &roots, Pointer scene, Pointer entities,
                                     std::uint64_t entity_id, mechanisms::ResourceObservation &out) {
        const auto type = api.object_get_class(entities);
        auto getter = exact_method(type, "GetRootData",
            "Beyond.Gameplay.Core.DynamicScene.RootCompData&", {"System.UInt64"});
        Pointer entity_args[]{&entity_id};
        auto data = invoke(roots, getter, entities, entity_args);
        auto root = entity_field(roots, data, "rootSystem");
        auto control = entity_field(roots, data, "controlSys");
        constexpr const char *enum_type = "Beyond.Gameplay.Core.DynamicScene.EDynamicSystem";
        if (!root || !control || object_type(root) != enum_type || object_type(control) != enum_type) {
            out.error += "resource-control-system-identity-unavailable; ";
            return false;
        }
        // EDynamicSystem is a byte enum; reflection boxes the exact verified
        // enum fields. No RootCompData offset or numbered controller whitelist.
        const auto root_system = *static_cast<const std::uint8_t *>(api.object_unbox(root));
        const auto control_system = *static_cast<const std::uint8_t *>(api.object_unbox(control));
        if (!root_system) { out.error += "resource-root-system-unregistered; "; return false; }
        std::uint8_t selected = control_system ? control_system : root_system;
        auto get_system = exact_method(api.object_get_class(scene), "GetSystem",
            "Beyond.Gameplay.Core.DynamicScene.DynamicSceneSystemBase", {enum_type});
        Pointer system_args[]{&selected};
        auto system = invoke(roots, get_system, scene, system_args);
        if (!system || !api.class_get_interfaces) {
            out.error += "resource-control-interface-unavailable; "; return false;
        }
        bool status_interface = false;
        std::size_t depth = 0;
        for (auto current = api.object_get_class(system); current && depth++ < 48;
             current = api.class_get_parent(current)) {
            Pointer iterator = nullptr;
            std::size_t count = 0;
            while (auto iface = api.class_get_interfaces(current, &iterator)) {
                if (++count > 8192) throw std::runtime_error("Invalid dynamic-resource interface enumeration");
                if (api.type_name(api.class_get_type(iface)) == "Beyond.Gameplay.Core.DynamicScene.ISubStatusChange")
                    status_interface = true;
            }
        }
        if (!status_interface) { out.error += "resource-control-status-interface-unimplemented; "; return false; }
        const auto system_type = api.object_get_class(system);
        auto check = exact_method(system_type, "CheckEntityStatus", "System.Boolean", {"System.UInt64"});
        std::uint32_t implementation = 0;
        if (!check.method || (api.method_get_flags(check.method, &implementation) & 0x0400u)) {
            out.error += "resource-control-status-method-unimplemented; "; return false;
        }
        auto registered = exact_method(system_type, "HasRegisterEntity", "System.Boolean", {"System.UInt64"});
        auto boxed = invoke(roots, registered, system, entity_args);
        if (!boxed || !*static_cast<const std::uint8_t *>(api.object_unbox(boxed))) {
            out.error += "resource-control-condition-unregistered; "; return false;
        }
        return true;
    }
    void read_resource_control(Roots &roots, Pointer scene, Pointer entities,
                               mechanisms::ResourceObservation &out) {
        if (!out.resolved_entity_id || out.identity_matches != true) return;
        const auto type = api.object_get_class(entities);
        auto entity_id = out.resolved_entity_id;
        std::uint64_t controller_id = 0;
        auto redirect = exact_method(type, "_TryGetOverrideControllerForSource", "System.Boolean",
                                     {"System.UInt64", "System.UInt64&"});
        Pointer redirect_args[]{&entity_id, &controller_id};
        auto redirected = invoke(roots, redirect, entities, redirect_args);
        if (!redirected) { out.error += "resource-control-redirection-unavailable; "; return; }
        ResolvedMethod getter;
        std::uint64_t argument = entity_id;
        std::uint64_t effective_entity_id = entity_id;
        const bool has_controller = *static_cast<const std::uint8_t *>(api.object_unbox(redirected)) != 0;
        if (has_controller) {
            // The native loading path delegates a redirected source to its
            // controller. A missing streamed controller is not known false.
            auto resolve = exact_method(type, "GetEntityIdByLogicId", "System.UInt64", {"System.UInt64"});
            Pointer logic_args[]{&controller_id};
            const auto controller_entity = entity_id_value(invoke(roots, resolve, entities, logic_args));
            if (!controller_id || !controller_entity || !*controller_entity) {
                out.error += "resource-control-controller-unregistered:" + std::to_string(controller_id) + "; ";
                return;
            }
            auto reverse = exact_method(type, "GetLogicIdByEntityId", "System.UInt64", {"System.UInt64"});
            auto resolved = *controller_entity;
            Pointer entity_args[]{&resolved};
            const auto round_trip = entity_id_value(invoke(roots, reverse, entities, entity_args));
            if (!round_trip || *round_trip != controller_id) {
                out.error += "resource-control-controller-identity-mismatch; ";
                return;
            }
            getter = exact_method(type, "_ComputeControllerEffective", "System.Boolean", {"System.UInt64"});
            argument = controller_id;
            effective_entity_id = *controller_entity;
        } else {
            getter = exact_method(type, "_ComputeOverrideVisibility", "System.Boolean", {"System.UInt64"});
        }
        // The helper defaults true when the selected system does not implement
        // ISubStatusChange, whereas normal RefreshLoadStatus defaults false.
        // Require the actual interface and registered condition before invoking
        // it, so unknown or streamed-out controllers cannot become a free pass.
        if (!resource_control_registered(roots, scene, entities, effective_entity_id, out)) return;
        Pointer args[]{&argument};
        auto enabled = invoke(roots, getter, entities, args);
        if (!enabled) { out.error += "resource-common-control-getter-unavailable; "; return; }
        // These read-only methods select RootCompData.controlSys (or rootSys)
        // and dispatch ISubStatusChange.CheckEntityStatus, just as the game's
        // RefreshLoadStatus does. Do NOT call RefreshLoadStatus: that method
        // additionally loads/unloads and changes the scene. Geometry variant
        // and scene visibility predicates are evaluated separately by policy.
        out.control_enabled = *static_cast<const std::uint8_t *>(api.object_unbox(enabled)) != 0;
        out.control_requires_default_scope = false;
        out.source += has_controller ? ";client-common-resource-controller" : ";client-common-resource-control";
    }
    mechanisms::ResourceObservation read_resource(Roots &roots, const mechanisms::ResourceRequest &request) {
        mechanisms::ResourceObservation out;
        out.request = request;
        out.sampled_ms = GetTickCount64();
        out.source = "client-dynamic-resource-getters";
        if (!callback || request.scene.empty() || request.scene.size() > 128 || !request.logic_id) {
            out.error = "reader-not-ready-or-invalid-resource-request";
            return out;
        }
        auto world = static_reference(roots, world_class, "worldInfo");
        const auto current_level = mechanism_string(roots, world, "get_curLevelId");
        if (current_level.empty()) { out.error = "resource-current-scene-unavailable"; return out; }
        out.scene_matches = current_level == request.scene;
        if (out.scene_matches != true) { out.error = "resource-scene-mismatch"; return out; }
        auto manager = static_reference(roots, world_class, "sceneManager");
        auto game_scene = reference(roots, manager, "get_curScene");
        auto scene = reference(roots, game_scene, "GetDynamicStreamingScene");
        if (!scene) { out.error = "dynamic-streaming-scene-unavailable"; return out; }
        out.scene_valid = boolean(roots, scene, "IsValid");
        if (out.scene_valid != true) return out;
        // InitScene receives this exact mapSceneName; a streaming scene's
        // identity is not necessarily the world's map id or the level id.
        const auto scene_map = mechanism_string(roots, game_scene, "get_mapSceneName");
        const auto dynamic_map = mechanism_string(roots, scene, "get_currentMapId");
        if (scene_map.empty() || dynamic_map.empty()) {
            out.scene_matches.reset();
            out.error = "resource-current-map-scope-unconfirmed";
            return out;
        }
        out.scene_matches = scene_map == dynamic_map;
        if (out.scene_matches != true) {
            out.error = "resource-streaming-map-mismatch:scene=" + scene_map + ";dynamic=" + dynamic_map;
            return out;
        }
        auto entities = reference(roots, scene, "get_entitySys");
        if (!entities) { out.error = "dynamic-resource-entity-system-unavailable"; return out; }
        const auto type = api.object_get_class(entities);
        auto resolve = exact_method(type, "GetEntityIdByLogicId", "System.UInt64", {"System.UInt64"});
        auto logic_id = request.logic_id;
        Pointer logic_args[]{&logic_id};
        const auto entity_id = entity_id_value(invoke(roots, resolve, entities, logic_args));
        if (!entity_id) { out.error = "dynamic-resource-lookup-unavailable"; return out; }
        out.resolved_entity_id = *entity_id;
        if (*entity_id) {
            auto resolved = *entity_id;
            Pointer entity_args[]{&resolved};
            auto reverse = exact_method(type, "GetLogicIdByEntityId", "System.UInt64", {"System.UInt64"});
            const auto round_trip = entity_id_value(invoke(roots, reverse, entities, entity_args));
            if (round_trip) out.identity_matches = *round_trip == logic_id;
            if (out.identity_matches != true) {
                out.error = "dynamic-resource-identity-unconfirmed";
                return out;
            }
            auto loaded = exact_method(type, "IsEntityLoaded", "System.Boolean", {"System.UInt64"});
            if (auto boxed = invoke(roots, loaded, entities, entity_args))
                out.loaded = *static_cast<const std::uint8_t *>(api.object_unbox(boxed)) != 0;
            auto getter = exact_method(type, "GetRootData",
                "Beyond.Gameplay.Core.DynamicScene.RootCompData&", {"System.UInt64"});
            // runtime_invoke copies and boxes a returned value-type reference.
            // The ordinary boxed-field API then reads names rather than offsets.
            if (auto data = invoke(roots, getter, entities, entity_args)) {
                out.scene_visible = boolean(roots, data, "get_isSceneVisible");
                const auto state = numeric_field(roots, data, "currentLogicState");
                if (state && *state >= 0 && *state <= double(UINT32_MAX) && std::floor(*state) == *state)
                    out.logic_state = static_cast<std::uint32_t>(*state);
            }
        }
        try { read_resource_control(roots, scene, entities, out); }
        catch (const std::exception &e) {
            out.control_enabled.reset();
            out.control_requires_default_scope.reset();
            out.error += e.what();
        }
        // A zero dynamic entity id means streamed out or unregistered. Preserve
        // null loaded/visible; resident script state can still be authoritative.
        try { read_resource_script(roots, scene, entities, out); }
        catch (const std::exception &e) {
            out.script_enabled.reset();
            out.script_requires_default_scope.reset();
            out.error += e.what();
        }
        return out;
    }
    std::vector<mechanisms::ResourceObservation> read_resources(
        std::span<const mechanisms::ResourceRequest> requests, std::size_t maximum) {
        std::vector<mechanisms::ResourceObservation> observations;
        const auto count = (std::min)({requests.size(), maximum, std::size_t(32)});
        observations.reserve(count);
        const auto started = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < count; ++i) {
            try { Roots roots(api); observations.push_back(read_resource(roots, requests[i])); }
            catch (const std::exception &e) {
                mechanisms::ResourceObservation failure;
                failure.request = requests[i]; failure.sampled_ms = GetTickCount64(); failure.error = e.what();
                observations.push_back(std::move(failure));
            }
            if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(3)) break;
        }
        return observations;
    }
    navchunks::Observation read_navigation_chunk(Roots &roots, const navchunks::Request &request) {
        navchunks::Observation out;
        out.request = request;
        out.sampled_ms = GetTickCount64();
        out.source = "client-navmesh-protocol-getter";
        if (!callback || request.world.empty() || request.world.size() > 128 || !request.tile_id ||
            !std::all_of(request.world.begin(), request.world.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '_';
            })) {
            out.error = "reader-not-ready-or-invalid-navigation-request";
            return out;
        }
        auto manager = static_reference(roots, world_class, "navMeshChunkManager");
        if (!manager) { out.error = "navigation-manager-unavailable"; return out; }
        const auto type = api.object_get_class(manager);
        auto scope_field = [&](const char *name) -> std::optional<std::string> {
            auto value = entity_field(roots, manager, name, Result::String);
            const auto found = fields.find({type, name, Result::String, false, false});
            out.source += ";" + std::string(name) + "=";
            if (found == fields.end() || !found->second) {
                out.source += "missing-or-non-string";
                return {};
            }
            out.source += api.type_name(api.field_get_type(found->second)) + ":";
            if (!value) { out.source += "null"; return {}; }
            char text[257]{};
            target_string(text, value);
            out.source += text;
            return std::string(text);
        };
        // m_curMapName is the resource-world key; m_curMapPath is a resource
        // folder, not a level name. Keep both in diagnostics, but never infer
        // identity from a path suffix or use a stale manager from another map.
        const auto current_world = scope_field("m_curMapName");
        scope_field("m_curMapPath");
        if (!current_world || current_world->empty()) {
            out.error = "navigation-current-world-unavailable";
            return out;
        }
        if (*current_world != request.world) {
            out.error = "navigation-world-mismatch:requested=" + request.world + ";actual=" + *current_world;
            return out;
        }
        auto getter = exact_method(type, "GetSurfaceProtocolID",
            "Beyond.Gameplay.NavMeshChunkManager.NavMeshProtocolID", {"System.UInt64"});
        if (!getter.method) {
            out.error = "navigation-protocol-signature-unavailable";
            for (const auto &signature : method_signatures(type, "GetSurfaceProtocolID")) {
                if (out.error.size() >= 1024) break;
                out.error += ";" + signature;
            }
            return out;
        }
        auto tile_id = request.tile_id;
        Pointer args[]{&tile_id};
        auto protocol = invoke(roots, getter, manager, args);
        if (!protocol) { out.error = "navigation-protocol-unavailable"; return out; }
        // ToString is the game's lossless manifest prefix. Extended scene
        // buckets cannot be represented by oldStateID alone, so preserve the
        // complete decimal/underscore string instead of truncating to uint64.
        auto format = exact_method(api.object_get_class(protocol), "ToString", "System.String", {});
        auto value = invoke(roots, format, protocol);
        if (!value) { out.error = "navigation-protocol-text-unavailable"; return out; }
        char text[257]{};
        target_string(text, value);
        const std::string key(text);
        if (!std::all_of(key.begin(), key.end(), [](unsigned char c) {
                return (c >= '0' && c <= '9') || c == '_';
            })) {
            out.error = "navigation-protocol-text-invalid";
            return out;
        }
        // Retain diagnostic field validation without converting through
        // double (protocols may exceed its exact integer range).
        const auto old_id = entity_id_value(entity_field(roots, protocol, "oldStateID", Result::Number));
        out.source += ";oldStateID=" + (old_id ? std::to_string(*old_id) : "missing-or-non-uint64");
        out.protocol = key;
        return out;
    }
    std::vector<navchunks::Observation> read_navigation_chunks(
        std::span<const navchunks::Request> requests, std::size_t maximum) {
        std::vector<navchunks::Observation> observations;
        const auto count = (std::min)({requests.size(), maximum, std::size_t(16)});
        observations.reserve(count);
        const auto started = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < count; ++i) {
            try { Roots roots(api); observations.push_back(read_navigation_chunk(roots, requests[i])); }
            catch (const std::exception &e) {
                navchunks::Observation failure;
                failure.request = requests[i];
                failure.sampled_ms = GetTickCount64();
                failure.source = "client-navmesh-protocol-getter";
                failure.error = e.what();
                observations.push_back(std::move(failure));
            }
            // Bound complete getter calls; no scene enumeration or loading.
            if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(3)) break;
        }
        return observations;
    }
    mechanisms::MapVarObservation read_map_var(Roots &roots, const mechanisms::MapVarRequest &request) {
        mechanisms::MapVarObservation out;
        out.request = request;
        out.sampled_ms = GetTickCount64();
        if (!callback || request.map_id.empty() || request.map_id.size() > 128 ||
            request.string_key.size() > 256 || (!request.int_key && request.string_key.empty())) {
            out.error = "reader-not-ready-or-invalid-mapvar-request";
            return out;
        }
        auto player = invoke(roots, method(instance_class, "get_player", Result::Reference, true));
        auto system = entity_field(roots, player, "mapVarSystem");
        if (!system) { out.error = "mapvar-system-unavailable"; return out; }
        auto type = api.object_get_class(system);
        out.method_signatures = method_signatures(type, "TryGetMapVar");
        for (const char *name : {"IsMapVarSynced", "TryGetMapVarStringKey", "TryGetMapVarPropKey"}) {
            const auto &signatures = method_signatures(type, name);
            out.method_signatures.insert(out.method_signatures.end(), signatures.begin(), signatures.end());
        }
        out.resolved_map_id = request.map_id;
        out.map_scope_source = "exact-request-map-id";
        // IsMapVarSynced RVA 0x8387340 looks up a map-name dictionary key,
        // not a level id. _Handle_SyncCurMapVar (RVA 0x4942510) stores the
        // received Proto.SC_SCENE_SYNC_CUR_MAP_VAR.MapName in m_curMapStr.
        // WorldInfo exposes current level and containing map separately. Only
        // normalize a request for that exact CURRENT level when both resident
        // current-map sources agree; never guess map names from id prefixes or
        // use the current map for a different level's authored variable.
        auto world = static_reference(roots, world_class, "worldInfo");
        const auto current_level = mechanism_string(roots, world, "get_curLevelId");
        if (!current_level.empty() && request.map_id == current_level) {
            const auto current_map = mechanism_string(roots, world, "get_curMapIdStr");
            char cached_map[257]{};
            if (!current_map.empty() && current_map != request.map_id) {
                if (auto cached = entity_field(roots, system, "m_curMapStr", Result::String))
                    target_string(cached_map, cached);
                if (current_map != cached_map) {
                    out.error = "mapvar-current-level-map-scope-unconfirmed";
                    return out;
                }
                out.resolved_map_id = current_map;
                out.map_scope_source = "current-level-to-map; WorldInfo.curMapIdStr==MapVarSystem.m_curMapStr";
            }
        }
        auto map = roots.keep(api.string_new(out.resolved_map_id.c_str()));
        auto synced = exact_method(type, "IsMapVarSynced", "System.Boolean", {"System.String"});
        if (!synced.method) { out.error = "mapvar-sync-signature-unavailable"; return out; }
        Pointer sync_args[]{map};
        if (auto result = invoke(roots, synced, system, sync_args))
            out.synced = *static_cast<const std::uint8_t *>(api.object_unbox(result)) != 0;
        // A configured default is not a synchronized runtime observation.
        if (out.synced != true) return out;
        bool log_error = false;
        std::int32_t key = request.int_key.value_or(0);
        if (request.int_key) {
            auto read_key = [&](const char *name, std::string &target) {
                auto getter = exact_method(type, name, "System.Boolean",
                    {"System.String", "System.Int32", "System.String&", "System.Boolean"});
                if (!getter.method) return;
                Pointer text = nullptr;
                Pointer arguments[]{map, &key, &text, &log_error};
                auto result = invoke(roots, getter, system, arguments);
                roots.keep(text);
                if (result && *static_cast<const std::uint8_t *>(api.object_unbox(result)) && text) {
                    char buffer[257]{};
                    target_string(buffer, text);
                    target = buffer;
                }
            };
            read_key("TryGetMapVarStringKey", out.resolved_string_key);
            read_key("TryGetMapVarPropKey", out.resolved_property);
            if (!request.string_key.empty() && out.resolved_string_key != request.string_key) {
                out.error = "mapvar-authored-key-mismatch";
                return out;
            }
        } else out.resolved_string_key = request.string_key;
        std::int64_t value = 0;
        std::int32_t narrow_value = 0;
        bool wide = true;
        ResolvedMethod getter;
        Pointer string_key = nullptr;
        if (request.int_key)
            getter = exact_method(type, "TryGetMapVar", "System.Boolean",
                {"System.String", "System.Int32", "System.Int64&", "System.Boolean"});
        else {
            getter = exact_method(type, "TryGetMapVar", "System.Boolean",
                {"System.String", "System.String", "System.Int64&", "System.Boolean"});
            string_key = roots.keep(api.string_new(request.string_key.c_str()));
        }
        if (!getter.method) {
            wide = false;
            getter = request.int_key ? exact_method(type, "TryGetMapVar", "System.Boolean",
                {"System.String", "System.Int32", "System.Int32&", "System.Boolean"}) :
                exact_method(type, "TryGetMapVar", "System.Boolean",
                {"System.String", "System.String", "System.Int32&", "System.Boolean"});
        }
        if (!getter.method) { out.error = "mapvar-value-signature-unavailable"; return out; }
        out.value_signature = std::string("System.Boolean TryGetMapVar(System.String, ") +
            (request.int_key ? "System.Int32, " : "System.String, ") +
            (wide ? "System.Int64&, System.Boolean)" : "System.Int32&, System.Boolean)");
        Pointer arguments[]{map, request.int_key ? static_cast<Pointer>(&key) : string_key,
                            wide ? static_cast<Pointer>(&value) : static_cast<Pointer>(&narrow_value), &log_error};
        if (auto result = invoke(roots, getter, system, arguments))
            out.found = *static_cast<const std::uint8_t *>(api.object_unbox(result)) != 0;
        out.source = "synchronized-client-mapvar-getter";
        if (out.found == true) out.value = wide ? value : std::int64_t(narrow_value);
        return out;
    }
    std::vector<mechanisms::MapVarObservation> read_map_vars(
        std::span<const mechanisms::MapVarRequest> requests, std::size_t maximum) {
        std::vector<mechanisms::MapVarObservation> observations;
        const auto count = (std::min)({requests.size(), maximum, std::size_t(32)});
        observations.reserve(count);
        const auto started = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < count; ++i) {
            try { Roots roots(api); observations.push_back(read_map_var(roots, requests[i])); }
            catch (const std::exception &e) {
                mechanisms::MapVarObservation failure;
                failure.request = requests[i]; failure.sampled_ms = GetTickCount64(); failure.error = e.what();
                observations.push_back(std::move(failure));
            }
            if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(3)) break;
        }
        return observations;
    }
    void read_level_map_vars(Roots &roots, const mechanisms::Request &request,
                             std::uint64_t entity_id, mechanisms::Observation &out) {
        const auto started = std::chrono::steady_clock::now();
        auto budget_exhausted = [&] {
            if (std::chrono::steady_clock::now() - started < std::chrono::milliseconds(3)) return false;
            out.map_var_state.reset(); out.global_var_state.reset();
            out.map_var_binding_verified = out.global_var_binding_verified = false;
            out.error += "resident-variable-budget; ";
            return true;
        };
        auto world = static_reference(roots, world_class, "worldInfo");
        if (!world) { out.error += "resident-world-info-unavailable; "; return; }
        auto game_level = reference(roots, world, "get_curLevel");
        auto level_data = reference(roots, game_level, "get_levelData");
        if (!level_data) { out.error += "resident-current-level-data-unavailable; "; return; }
        // WorldInfo.TryGetLevelInteractive returns InteractiveRootComponent&,
        // i.e. a loaded component, NOT LevelInteractiveData. The existing level
        // lookup dictionary is resident authored identity. Read its field rather
        // than the lazy get_interactiveLookupTable getter, and query only this id.
        // Native metadata confirms Dictionary<UInt64,LevelInteractiveData>.
        auto lookup = entity_field(roots, level_data, "m_interactiveLookupTable", Result::Reference);
        if (!lookup) { out.error += "resident-level-dictionary-unavailable; "; return; }
        out.level_lookup_signatures = method_signatures(api.object_get_class(lookup), "TryGetValue");
        auto level = out_reference(roots, lookup, "TryGetValue", entity_id,
            "Beyond.Gameplay.LevelInteractiveData&", out.level_data_found);
        if (!level) {
            out.error += out.level_data_found == false ? "resident-level-record-not-found; " :
                                                       "resident-level-lookup-signature-unavailable; ";
            return;
        }
        auto id = entity_id_value(entity_field(roots, level, "levelLogicId", Result::Number));
        auto name = entity_field(roots, level, "entityDataIdKey", Result::String);
        if (name) { char buffer[257]{}; target_string(buffer, name); out.level_template = buffer; }
        if (id && name) out.level_identity_matches = *id == entity_id &&
            !request.template_id.empty() && out.level_template == request.template_id;
        if (out.level_identity_matches != true) {
            out.error += "resident-level-identity-unconfirmed; ";
            return;
        }
        // Only this record's own key list authorizes an entity-state fallback.
        // Explicit diagnostic bindings are retained as raw observations only.
        out.map_var_state.reset();
        out.map_var_is_locked.reset();
        if (!out.progress_condition_present) {
            auto condition = entity_field(roots, level, "progressLockCondition", Result::Reference);
            if (fields.at({api.object_get_class(level), "progressLockCondition", Result::Reference, false, false}))
                out.progress_condition_present = condition != nullptr;
            if (condition) out.progress_condition_passes = boolean(roots, condition, "GetResultWithoutListening");
        }
        auto keys = entity_field(roots, level, "mapIntKeyList", Result::Reference);
        const auto count = scalar(roots, keys, "get_Count");
        auto global_keys = entity_field(roots, level, "globalIntKeyList", Result::Reference);
        const auto global_count = scalar(roots, global_keys, "get_Count");
        if (global_count && *global_count >= 0 && *global_count <= 4096 && std::floor(*global_count) == *global_count)
            out.level_global_key_count = static_cast<std::int32_t>(*global_count);
        if (out.level_global_key_count && *out.level_global_key_count > 0 && *out.level_global_key_count <= 32) {
            auto player = invoke(roots, method(instance_class, "get_player", Result::Reference, true));
            auto system = entity_field(roots, player, "globalVar");
            auto global_item = exact_method(api.object_get_class(global_keys), "get_Item", "System.Int32",
                                            {"System.Int32"});
            if (system && global_item.method) {
                const auto type = api.object_get_class(system);
                auto getter = exact_method(type, "TryGetClientVar", "System.Boolean",
                                            {"System.Int32", "System.Int64&"});
                bool wide = true;
                if (!getter.method) {
                    wide = false;
                    getter = exact_method(type, "TryGetClientVar", "System.Boolean",
                                            {"System.Int32", "System.Int32&"});
                }
                if (!getter.method) {
                    out.error += "globalvar-value-signature-unavailable; ";
                    const auto &signatures = method_signatures(type, "TryGetClientVar");
                    out.level_lookup_signatures.insert(out.level_lookup_signatures.end(),
                                                        signatures.begin(), signatures.end());
                }
                bool conflict = false, lock_conflict = false;
                for (std::int32_t index = 0; getter.method && index < *out.level_global_key_count; ++index) {
                    if (index && budget_exhausted()) return;
                    Pointer index_args[]{&index};
                    const auto key = integer_value(invoke(roots, global_item, global_keys, index_args));
                    if (!key) continue;
                    mechanisms::GlobalVarObservation observation;
                    observation.int_key = *key;
                    auto read_name = [&](const char *name, std::string &target) {
                        auto fn = exact_method(type, name, "System.Boolean", {"System.Int32", "System.String&"});
                        if (!fn.method) return;
                        Pointer value = nullptr;
                        Pointer args[]{&observation.int_key, &value};
                        auto result = invoke(roots, fn, system, args);
                        roots.keep(value);
                        if (result && *static_cast<const std::uint8_t *>(api.object_unbox(result)) && value) {
                            char buffer[257]{}; target_string(buffer, value); target = buffer;
                        }
                    };
                    read_name("TryGetGlobalVarPropKey", observation.property);
                    read_name("TryGetStringKeyByIntKey", observation.string_key);
                    std::int64_t value = 0;
                    std::int32_t narrow_value = 0;
                    Pointer args[]{&observation.int_key,
                                  wide ? static_cast<Pointer>(&value) : static_cast<Pointer>(&narrow_value)};
                    if (auto result = invoke(roots, getter, system, args))
                        observation.found = *static_cast<const std::uint8_t *>(api.object_unbox(result)) != 0;
                    if (observation.found == true) {
                        if (!wide) value = narrow_value;
                        observation.value = value;
                        if (observation.property == "state") {
                            if (value < INT32_MIN || value > INT32_MAX) {
                                conflict = true;
                                observation.error = "entity-state-out-of-int32-range";
                            } else {
                                if (out.global_var_state && *out.global_var_state != value) conflict = true;
                                out.global_var_state = static_cast<std::int32_t>(value);
                                out.global_var_binding_verified = true;
                            }
                        } else if (observation.property == "is_locked" && (value == 0 || value == 1)) {
                            if (out.global_var_is_locked && out.global_var_is_locked != (value != 0))
                                lock_conflict = true;
                            out.global_var_is_locked = value != 0;
                        }
                    }
                    out.global_vars.push_back(std::move(observation));
                }
                if (conflict) { out.global_var_state.reset(); out.global_var_binding_verified = false;
                    out.error += "globalvar-state-conflict; "; }
                if (lock_conflict) { out.global_var_is_locked.reset(); out.error += "globalvar-lock-conflict; "; }
            }
        }
        if (count && *count >= 0 && *count <= 4096 && std::floor(*count) == *count)
            out.level_map_key_count = static_cast<std::int32_t>(*count);
        if (!count || *count < 0 || *count > 32 || std::floor(*count) != *count) return;
        auto item = keys ? exact_method(api.object_get_class(keys), "get_Item", "System.Int32", {"System.Int32"})
                         : ResolvedMethod{};
        if (!item.method) return;
        auto map_id = mechanism_string(roots, world, "get_curMapIdStr");
        if (map_id.empty()) return;
        bool conflict = false, locked_conflict = false;
        for (std::int32_t index = 0; index < *count; ++index) {
            if ((index || !out.global_vars.empty()) && budget_exhausted()) return;
            Pointer args[]{&index};
            const auto key = integer_value(invoke(roots, item, keys, args));
            if (!key) continue;
            mechanisms::MapVarRequest binding{map_id, key, {}, {}};
            auto observation = read_map_var(roots, binding);
            // The key belongs to this exact live level record. Resolve its
            // property from the client's auto-name mapping, never from defaults.
            observation.request.property = observation.resolved_property;
            if (observation.value && observation.synced == true) {
                if (observation.resolved_property == "state") {
                    if (*observation.value < INT32_MIN || *observation.value > INT32_MAX) {
                        conflict = true;
                        observation.error = "entity-state-out-of-int32-range";
                    } else {
                        if (out.map_var_state && *out.map_var_state != *observation.value) conflict = true;
                        out.map_var_state = static_cast<std::int32_t>(*observation.value);
                        out.map_var_binding_verified = true;
                    }
                } else if (observation.resolved_property == "is_locked" &&
                           (*observation.value == 0 || *observation.value == 1)) {
                    const bool locked = *observation.value != 0;
                    if (out.map_var_is_locked && out.map_var_is_locked != locked) locked_conflict = true;
                    out.map_var_is_locked = locked;
                }
            }
            out.map_vars.push_back(std::move(observation));
        }
        if (conflict) { out.map_var_state.reset(); out.map_var_binding_verified = false;
            out.error += "mapvar-state-conflict; "; }
        if (locked_conflict) { out.map_var_is_locked.reset(); out.error += "mapvar-lock-conflict; "; }
    }
    mechanisms::Observation read_mechanism(const mechanisms::Request &request) {
        mechanisms::Observation out;
        out.id = request.id;
        out.sampled_ms = GetTickCount64();
        out.interaction.entity_id = request.id;
        out.interaction.sampled_ms = out.sampled_ms;
        out.interaction.source = "client-loaded-interaction-components";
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
        bool state_conflict = false, lock_conflict = false;
        for (std::size_t i = 0; i < (std::min)(request.map_var_bindings.size(), std::size_t(4)); ++i) {
            attempt([&] {
                auto observation = read_map_var(roots, request.map_var_bindings[i]);
                const auto &binding = observation.request;
                // Numeric auto-name mappings are checked against the client's
                // declared property name. String bindings must originate from
                // the versioned authored entity-to-mapvar mapping.
                const bool property_matches = !binding.property.empty() &&
                    (!binding.int_key || observation.resolved_property == binding.property);
                if (property_matches && observation.synced == true && observation.value) {
                    if (binding.property == "state") {
                        if (*observation.value < INT32_MIN || *observation.value > INT32_MAX) {
                            state_conflict = true;
                            observation.error = "entity-state-out-of-int32-range";
                        } else {
                            if (out.map_var_state && *out.map_var_state != *observation.value) state_conflict = true;
                            out.map_var_state = static_cast<std::int32_t>(*observation.value);
                        }
                    } else if (binding.property == "is_locked" &&
                               (*observation.value == 0 || *observation.value == 1)) {
                        const bool locked = *observation.value != 0;
                        if (out.map_var_is_locked && out.map_var_is_locked != locked) lock_conflict = true;
                        out.map_var_is_locked = locked;
                    }
                }
                out.map_vars.push_back(std::move(observation));
            });
        }
        if (state_conflict) { out.map_var_state.reset(); out.error += "mapvar-state-conflict; "; }
        if (lock_conflict) { out.map_var_is_locked.reset(); out.error += "mapvar-lock-conflict; "; }
        auto manager = static_reference(roots, world_class, "entityManager");
        if (!manager) { out.error = "entity-manager-unavailable"; return out; }
        auto entity_id = request.id;
        if (request.script_id) {
            entity_id = 0;
            // Resolve only this requested slot. No entity enumeration, spawning,
            // setters or cached managed handles. Check the complete ABI first.
            attempt([&] {
                auto getter = exact_method(api.object_get_class(manager), "TryGetScriptEntityLogicIdBySlotId",
                                           "System.Boolean", {"System.UInt64", "System.UInt32", "System.UInt64&"});
                if (!getter.method) getter = exact_method(api.object_get_class(manager),
                    "TryGetScriptEntityLogicIdBySlotId", "System.Boolean",
                    {"System.UInt64", "System.Int32", "System.UInt64&"});
                if (!getter.method || request.slot_id > INT32_MAX) return;
                auto script = request.script_id;
                auto slot = request.slot_id;
                Pointer args[]{&script, &slot, &entity_id};
                auto found = invoke(roots, getter, manager, args);
                if (!found || !*static_cast<const std::uint8_t *>(api.object_unbox(found))) entity_id = 0;
            });
            if (!entity_id) { out.error += "script-slot-unresolved"; return out; }
        }
        out.resolved_entity_id = entity_id;
        out.interaction.entity_id = entity_id;
        Pointer data = nullptr, node = nullptr, entity = nullptr, root = nullptr, core = nullptr, logic = nullptr;
        attempt([&] { data = out_reference(roots, manager, "TryGetEntityData", entity_id,
                                           "Beyond.Gameplay.Core.BaseEntityData&", out.data_found); });
        attempt([&] { node = out_reference(roots, manager, "_TryGetNodeById", entity_id,
                                           "Beyond.Gameplay.Core.EntityManager.EntityNode&", out.node_found); });
        if (!node && !data) attempt([&] {
            auto cache = entity_field(roots, manager, "m_serverObjectEnterViewInfoDict", Result::Reference);
            out.pending_server_cache_type = object_type(cache);
            auto info = dictionary_reference(roots, cache, entity_id, out.pending_server_info_found);
            out.pending_server_info_type = object_type(info);
            // A pending enter-view message is not an applied property state.
            // Report only the hit/type until its exact payload semantics have
            // been observed; never construct a BaseEntityData to force loading.
        });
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
                out.server_available_list = integer_list_property(roots, properties, "available_list");
            });
        }
        // Resident authored identity plus synchronized variables survives AOI
        // unloading. This does not set data_valid/entity_loaded or invent locks.
        if (!entity) attempt([&] { read_level_map_vars(roots, request, entity_id, out); });
        if (!entity) {
            out.interaction.entity_loaded = out.entity_loaded;
            out.interaction.error = "entity-not-loaded; interaction-site-unavailable";
            return out;
        }
        attempt([&] { out.entity_disabled = boolean(roots, entity, "get_isDisabled"); });
        attempt([&] { out.entity_released = boolean(roots, entity, "get_markReleased"); });
        attempt([&] {
            auto properties = reference(roots, entity, "get_properties");
            out.entity_property_state = state_property(roots, properties);
            out.entity_is_locked = boolean_property(roots, properties, "is_locked");
            out.available_list = integer_list_property(roots, properties, "available_list");
            if (mechanisms::has_semantic(request.capabilities,"target_state_action")) {
                read_control_targets(roots, properties, out);
                out.switch_once = boolean_property(roots, properties, "is_do_once");
                out.switch_target_state = integer_value(property_value(roots, properties, "target_state"));
            }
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
        auto read_logic = [&](Pointer logic, mechanisms::Observation &out) {
        if (logic) {
            out.component_type = object_type(logic);
            out.component_sampled_ms=GetTickCount64();
            out.component_found=true;
            const auto semantic=mechanisms::component_semantic(out.component_type);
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
            if (semantic == "floor_mask") {
                attempt([&] { out.lift_max_floor = integer_value(entity_field(roots, logic, "m_maxFloor", Result::Number)); });
                attempt([&] { out.lift_moving = boolean_field(roots, logic, "m_moving"); });
            }
            if (semantic == "callable_waypoints" || semantic == "enabled_curve_motion") {
                attempt([&] { out.platform_current_index = integer_value(entity_field(roots, logic, "m_currentIndex", Result::Number)); });
                attempt([&] { out.platform_target_index = integer_value(entity_field(roots, logic, "m_targetIndex", Result::Number)); });
            }
            if (semantic == "target_state_action") {
                attempt([&] {
                    // CommonSwitchComponent's authored config lives on the core
                    // blackboard; its entity blackboard only contains live state.
                    auto properties = entity_field(roots, logic, "<properties>k__BackingField", Result::Reference);
                    read_control_targets(roots, properties, out);
                    if (!out.switch_once) out.switch_once = boolean_property(roots, properties, "is_do_once");
                    if (!out.switch_target_state)
                        out.switch_target_state = integer_value(property_value(roots, properties, "target_state"));
                });
                attempt([&] { out.switch_timed = boolean_field(roots, logic, "m_useCountDown"); });
                // CheckIsNeedSubmit is deliberately not called: it may participate in an interaction.
                attempt([&] {
                    auto config = reference(roots, logic, "get_switchData");
                    auto submit = mechanism_string(roots, config, "get_submitId");
                    auto getter = object_method(config, "get_submitId", Result::String);
                    if (getter.method)
                        out.switch_requires_submission = !submit.empty();
                });
            }
            if (semantic == "two_state_view")
                attempt([&] { read_door_view(roots, logic, out); });
            if (out.component_type == "Beyond.Gameplay.Core.PaintingScrollComponent") {
                out.manual_operation_component=out.component_type;
                out.manual_operation_semantic="exclusive_manual_session";
                std::array<std::optional<bool>, 6> active;
                attempt([&] { active[0] = boolean(roots, logic, "IsInPaintingScroll"); });
                constexpr const char *fields[]{"m_isInteractionActive", "m_isSettling",
                    "m_isInteractionCleanupInProgress", "m_isWaitingDecoProxiesIdle"};
                for (std::size_t index = 0; index < std::size(fields); ++index)
                    attempt([&] { active[index + 1] = boolean_field(roots, logic, fields[index]); });
                attempt([&] {
                    // Several scrolls may edit the same deco. The exact core's
                    // global interaction owner closes that cross-source gap.
                    // Missing metadata is unknown, never an observed null owner.
                    Pointer iterator = nullptr;
                    std::size_t inspected = 0;
                    while (auto candidate = api.class_get_fields(api.object_get_class(logic), &iterator)) {
                        if (++inspected > 128) break;
                        if (std::strcmp(api.field_get_name(candidate), "s_activeInteraction") ||
                            !(api.field_get_flags(candidate) & static_flag) ||
                            canonical_type(api.type_name(api.field_get_type(candidate))) !=
                                "Beyond.Gameplay.Core.PaintingScrollComponent") continue;
                        Pointer owner = nullptr;
                        api.field_static_get_value(candidate, &owner);
                        roots.keep(owner);
                        active[5] = owner != nullptr;
                        break;
                    }
                });
                if (std::any_of(active.begin(), active.end(), [](const auto &value) { return value == true; }))
                    out.manual_operation_active = true;
                else if (std::all_of(active.begin(), active.end(), [](const auto &value) { return value == false; }))
                    out.manual_operation_active = false;
            }
        }
        };
        read_logic(core,out);
        const auto component_deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(2);
        std::set<std::string> requested_components;
        for(const auto &capability:request.capabilities) {
            if(!mechanisms::needs_runtime(capability) || !requested_components.insert(capability.component).second) continue;
            if(out.components.size()>=8 || std::chrono::steady_clock::now()>=component_deadline) {
                out.components_truncated=true;out.error+="component-sample-budget; ";break;
            }
            mechanisms::Observation sample;
            sample.requested_component=capability.component;
            sample.component_sampled_ms=GetTickCount64();
            attempt([&] {
                auto actual=out.core_type==capability.component ? core : component(roots,entity,capability.component.c_str());
                sample.component_found=actual!=nullptr;
                if(actual) {
                    if(actual==core) {
                        static_cast<mechanisms::ComponentObservation&>(sample)=
                            static_cast<const mechanisms::ComponentObservation&>(out);
                        sample.requested_component=capability.component;
                    } else read_logic(actual,sample);
                    if(sample.component_type!=capability.component) {
                        sample.component_found=false;sample.component_error="component-identity-mismatch";
                    }
                }
            });
            if(sample.control_targets) {
                if(out.control_targets && out.control_targets!=sample.control_targets) out.control_targets_conflict=true;
                else out.control_targets=sample.control_targets;
            }
            out.control_targets_conflict|=sample.control_targets_conflict;
            if(!sample.manual_operation_component.empty() && out.manual_operation_component.empty()) {
                out.manual_operation_component=sample.manual_operation_component;
                out.manual_operation_semantic=sample.manual_operation_semantic;
                out.manual_operation_active=sample.manual_operation_active;
            }
            out.components.push_back(static_cast<const mechanisms::ComponentObservation &>(sample));
        }
        try { read_interaction_sites(roots, entity, core, request, out); }
        catch (const std::exception &e) { out.interaction.error += e.what(); }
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
        impl_->uint64_dictionary_reads.clear();
        impl_->signature_diagnostics.clear();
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
mechanisms::Observation Reader::read_player_interaction_origin() {
    return impl_->read_player_interaction_origin();
}
std::vector<mechanisms::MapVarObservation> Reader::read_map_vars(
    std::span<const mechanisms::MapVarRequest> requests, std::size_t maximum) {
    return impl_->read_map_vars(requests, maximum);
}
std::vector<mechanisms::ResourceObservation> Reader::read_resources(
    std::span<const mechanisms::ResourceRequest> requests, std::size_t maximum) {
    return impl_->read_resources(requests, maximum);
}
std::vector<navchunks::Observation> Reader::read_navigation_chunks(
    std::span<const navchunks::Request> requests, std::size_t maximum) {
    return impl_->read_navigation_chunks(requests, maximum);
}
CameraAxes Reader::camera_axes() { return impl_->camera_axes(); }
std::string Reader::last_error() const {
    std::lock_guard lock(impl_->error_lock);
    return impl_->error;
}
}
