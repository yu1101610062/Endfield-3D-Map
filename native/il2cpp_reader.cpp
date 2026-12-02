#include "il2cpp_reader.hpp"
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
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

std::string hex(std::string_view text) {
    if (text.empty() || text.size() > 48 || text.find('\0') != text.npos) return "-";
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(text.size() * 2);
    for (unsigned char c : text) {
        result += digits[c >> 4];
        result += digits[c & 15];
    }
    return result;
}

using Vector = std::array<float, 3>;
struct Sample {
    std::uint64_t sequence = 0;
    std::uint64_t generation = 0;
    std::optional<double> frame, time, actor, scene, scene_build, level_number;
    std::optional<double> container, region, tier_index, tier;
    std::string clock = "unavailable";
    std::string level, map, scene_name;
    std::optional<Vector> logic, root;
    std::optional<bool> main_hud;
    std::string reason = "read-error";

    SampleState snapshot() const {
        SampleState s;s.sequence=sequence;s.generation=generation;s.received_ms=GetTickCount64();
        s.frame=static_cast<std::uint64_t>(frame.value_or(0));s.game_time=time.value_or(0);
        const auto p=logic?logic:root;s.valid=reason=="ok"&&p.has_value();s.source=logic?1:root?2:0;
        if(p){s.x=(*p)[0];s.y=(*p)[1];s.z=(*p)[2];}
        s.main_hud=main_hud?(*main_hud?1:0):-1;
        s.tier=tier?static_cast<std::int32_t>(*tier):-1;s.tier_index=tier_index?static_cast<std::int32_t>(*tier_index):-1;
        auto copy=[](auto& target,const std::string& text){std::memcpy(target,text.data(),(std::min)(text.size(),sizeof(target)-1));};
        copy(s.scene,level.empty()?scene_name:level);copy(s.map,map);return s;
    }

    std::string packet() const {
        std::array<std::string, 29> fields{
            "v1", std::to_string(sequence), std::to_string(generation), number(frame), number(time), clock,
            reason == "ok" ? "1" : "0", reason, number(actor), number(scene), number(scene_build), hex(scene_name),
            logic ? "1" : "0", "-", "-", "-", root ? "1" : "0", "-", "-", "-",
            hex(level), number(level_number), hex(map), "UnityUpdate", number(container), number(region),
            number(tier_index), number(tier), main_hud ? (*main_hud ? "1" : "0") : "-"
        };
        for (std::size_t i = 0; i < 3; ++i) {
            if (logic) fields[13 + i] = number((*logic)[i]);
            if (root) fields[17 + i] = number((*root)[i]);
        }
        auto join = [&] {
            std::string result;
            for (const auto& field : fields) {
                if (!result.empty()) result += '/';
                result += field;
            }
            return result;
        };
        std::string result = join();
        for (std::size_t index : {11, 22, 20}) {
            if (result.size() <= 470) break;
            fields[index] = "-";
            result = join();
        }
        if (result.size() > 470) throw std::runtime_error("Native sample exceeds the packet limit");
        return result;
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
    Pointer callback = nullptr;
    std::unordered_map<MethodKey, ResolvedMethod, MethodHash> methods;
    std::unordered_map<MethodKey, Field, MethodHash> fields;
    std::uint64_t sequence = 0, generation = 0;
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

    Pointer entity_field(Roots& roots, Pointer object, const char* name) {
        if (!object) return nullptr;
        Class type = api.object_get_class(object);
        MethodKey key{type, name, Result::Object, false, false};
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
                    if (matches(field_type, api.type_name(field_type), Result::Object)) selected = field;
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

    void read_scene(Roots& roots, Pointer transform, Sample& sample) {
        Pointer object = reference(roots, transform, "get_gameObject");
        Pointer scene = invoke(roots, object_method(object, "get_scene", Result::Scene), object);
        if (boolean(roots, scene, "IsValid") != true) return;
        sample.scene = scalar(roots, scene, "get_handle");
        sample.scene_build = scalar(roots, scene, "get_buildIndex");
        sample.scene_name = string(roots, scene, "get_name");
    }

    void read_tier(Roots& roots, Sample& sample) {
        Pointer manager = static_reference(roots, world_class, "mapRegionManager");
        if (!manager) return;
        sample.container = region_id(scalar(roots, manager, "GetCurrentCharInTierContainerId"));
        sample.region = region_id(scalar(roots, manager, "GetCurrentCharInTierId"));
        if (!sample.region) return;
        auto getter = object_method(manager, "GetTierIndex", Result::Number, true);
        std::uint32_t argument = static_cast<std::uint32_t>(*sample.region);
        Pointer arguments[] = {&argument};
        sample.tier_index = region_id(scalar_value(invoke(roots, getter, manager, arguments), getter.result_type));
        sample.tier = (*sample.region == 0 || sample.tier_index == 0) ? 0 : sample.region;
    }

    void connect(HMODULE module) {
        api.load(module);
        if (!api.domain_get()) throw std::runtime_error("IL2CPP domain is not ready");
        Attachment thread(api);
        instance_class = klass("Gameplay.Beyond.dll", "Beyond.Gameplay", "GameInstance");
        world_class = klass("Gameplay.Beyond.dll", "Beyond.Gameplay.Core", "GameWorld");
        time_class = klass("UnityEngine.CoreModule.dll", "UnityEngine", "Time");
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
            if (sample.time) sample.clock = "double";
            else {
                sample.time = static_scalar(roots, time_class, "get_realtimeSinceStartup");
                if (sample.time) sample.clock = "float";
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
            // Root transform and scene details are optional, as in the Lua probe.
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
            if (!last_actor || changed) ++generation;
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
            try { read_tier(roots, sample); } catch (const std::exception&) {}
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
        impl_->set_error(exception.what());
        return false;
    }
}

void* Reader::frame_callback() const { return impl_->callback; }
std::string Reader::sample() { return impl_->read().packet(); }
SampleState Reader::sample_state() { return impl_->read().snapshot(); }
std::string Reader::last_error() const {
    std::lock_guard lock(impl_->error_lock);
    return impl_->error;
}
}
