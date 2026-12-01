#pragma once
#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
namespace probe {
inline std::string jsonquote(std::string_view s) {
    std::ostringstream out; out << '"';
    for (unsigned char c:s) {
        if(c=='"'||c=='\\') out << '\\' << char(c);
        else if(c<32) out << "\\u00" << std::hex << std::setw(2) << std::setfill('0') << unsigned(c);
        else out << char(c);
    }
    out << '"'; return out.str();
}
inline std::optional<double> number(std::string_view s) {
    if(s=="-") return {};
    double n=0;
    auto [end,ec]=std::from_chars(s.data(),s.data()+s.size(),n);
    if(ec!=std::errc{}||end!=s.data()+s.size()||!std::isfinite(n)) throw std::runtime_error("invalid number");
    return n;
}
inline std::string jnumber(std::optional<double> n) {
    if(!n) return "null";
    std::ostringstream out;out.imbue(std::locale::classic());out<<std::setprecision(17)<<*n;return out.str();
}
inline std::optional<std::string> unhex(std::string_view h) {
    if(h=="-") return {};
    if(h.empty()||h.size()>96||h.size()%2)throw std::runtime_error("invalid hex size");
    auto nib=[](char c){if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;throw std::runtime_error("invalid hex");};
    std::string s;
    for(size_t i=0;i<h.size();i+=2){char c=char(nib(h[i])*16+nib(h[i+1]));if(!c)throw std::runtime_error("NUL");s+=c;}
    return s;
}
inline std::string jstring(const std::optional<std::string>& s){return s?jsonquote(*s):"null";}
struct Sample {
    std::vector<std::string_view> f;
    std::optional<double> sequence,generation,frame,time,actor,scene,build,level_number;
    std::optional<double> tier_container,tier_region,tier_index,character_tier;
    std::optional<std::string> scene_name,level,map;
    std::optional<std::array<double,3>> logic,root;
    std::optional<bool> main_hud;
    bool valid=false;
    explicit Sample(std::string_view path) {
        if(path.size()>470)throw std::runtime_error("packet too large");
        for(size_t at=0;;){auto end=path.find('/',at);f.push_back(path.substr(at,end==path.npos?end:end-at));if(end==path.npos)break;at=end+1;}
        if((f.size()!=24 && f.size()!=28 && f.size()!=29)||f[0]!="v1")throw std::runtime_error("protocol version/field count");
        if(f[23]!="TailTick"&&f[23]!="UnityUpdate"&&f[23]!="initialization"&&f[23]!="lifecycle")throw std::runtime_error("phase");
        sequence=number(f[1]);generation=number(f[2]);frame=number(f[3]);time=number(f[4]);
        if(!sequence||!generation||*sequence<0||*generation<0||std::floor(*sequence)!=*sequence||std::floor(*generation)!=*generation)throw std::runtime_error("invalid sequence");
        if(f[5]!="double"&&f[5]!="float"&&f[5]!="unavailable")throw std::runtime_error("clock kind");
        if(f[6]!="0"&&f[6]!="1")throw std::runtime_error("valid flag");valid=f[6]=="1";
        constexpr std::string_view reasons[]={"ok","disabled","not-in-gameplay","no-character","identity-changed","no-finite-position","read-error","lua-update-unavailable","callback-register-failed","awaiting-tail-tick"};
        bool known=false;for(auto r:reasons)known|=r==f[7];if(!known)throw std::runtime_error("reason");
        actor=number(f[8]);scene=number(f[9]);build=number(f[10]);scene_name=unhex(f[11]);
        auto vec=[&](size_t at)->std::optional<std::array<double,3>>{
            if(f[at]!="0"&&f[at]!="1")throw std::runtime_error("vector flag");
            if(f[at]=="0") {for(size_t i=1;i<=3;i++)if(f[at+i]!="-")throw std::runtime_error("invalid absent vector");return {};}
            std::array<double,3> v{};for(size_t i=0;i<3;i++){auto n=number(f[at+1+i]);if(!n)throw std::runtime_error("missing vector scalar");v[i]=*n;}return v;
        };
        logic=vec(12);root=vec(16);level=unhex(f[20]);level_number=number(f[21]);map=unhex(f[22]);
        if(f.size()>=28){
            auto id = [](std::string_view field) {
                auto n = number(field);
                if(n && (*n<0 || *n>2147483647 || std::floor(*n)!=*n)) throw std::runtime_error("invalid tier ID");
                return n;
            };
            tier_container=id(f[24]); tier_region=id(f[25]); tier_index=id(f[26]); character_tier=id(f[27]);
        }
        if(f.size()==29 && f[28]!="-"){
            if(f[28]!="0" && f[28]!="1")throw std::runtime_error("main HUD flag");
            main_hud=f[28]=="1";
        }
        if(valid!=(bool(logic)||bool(root))||(valid&&f[7]!="ok")||(!valid&&f[7]=="ok"))throw std::runtime_error("inconsistent validity");
    }
    static std::string vector_json(const std::optional<std::array<double,3>>& v){
        if(!v)return "null";return "{\"x\":"+jnumber((*v)[0])+",\"y\":"+jnumber((*v)[1])+",\"z\":"+jnumber((*v)[2])+"}";
    }
    std::string json(unsigned long pid,unsigned long long epoch_ms,std::string_view session="test") const {
        std::string source=logic?"mainCharacter.position":root?"mainCharacter.rootCom.transform.position":"";
        std::optional<double> delta;
        if(logic&&root)delta=std::hypot((*logic)[0]-(*root)[0],(*logic)[1]-(*root)[1],(*logic)[2]-(*root)[2]);
        if(delta&&!std::isfinite(*delta))delta={};
        return "{\"schema\":1,\"phase\":"+jsonquote(f[23])+",\"session_id\":"+jsonquote(session)+",\"pid\":"+std::to_string(pid)+",\"received_utc_ms\":"+std::to_string(epoch_ms)+
          ",\"valid\":"+(valid?"true":"false")+",\"reason\":"+jsonquote(f[7])+",\"sequence\":"+jnumber(sequence)+",\"generation\":"+jnumber(generation)+
          ",\"source_frame\":"+jnumber(frame)+",\"sample_monotonic_s\":"+jnumber(time)+",\"clock\":"+jsonquote(f[5])+
          ",\"actor_transform_instance_id\":"+jnumber(actor)+",\"level_id\":"+jstring(level)+",\"level_id_num\":"+jnumber(level_number)+",\"map_id\":"+jstring(map)+
          ",\"tier_container_id\":"+jnumber(tier_container)+",\"tier_region_id\":"+jnumber(tier_region)+",\"tier_region_index\":"+jnumber(tier_index)+
          ",\"character_tier\":"+jnumber(character_tier)+",\"tier_state\":"+jsonquote(!character_tier?"unknown":*character_tier==0?"surface":"layer")+
          ",\"main_hud\":"+(main_hud?(*main_hud?"true":"false"):"null")+
          ",\"ui_state\":"+jsonquote(!main_hud?"unknown":*main_hud?"main-hud":"not-main-hud")+
          ",\"unity_scene\":{\"handle\":"+jnumber(scene)+",\"build_index\":"+jnumber(build)+",\"name\":"+jstring(scene_name)+"}"+
          ",\"source\":"+(source.empty()?"null":jsonquote(source))+",\"position\":"+vector_json(logic?logic:root)+
          ",\"logic_position\":"+vector_json(logic)+",\"root_position\":"+vector_json(root)+",\"logic_root_distance\":"+jnumber(delta)+"}\n";
    }
};
}
