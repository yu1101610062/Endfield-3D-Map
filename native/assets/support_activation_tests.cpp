#include "support_activation.hpp"
#include <iostream>
using namespace endfield_map::assets;
namespace {
struct Fixture {
    Bytes bytes=Bytes(4);
    template<class T>void put(size_t p,T v){std::memcpy(bytes.data()+p,&v,sizeof(v));}
    unsigned read(size_t p)const{unsigned v;std::memcpy(&v,bytes.data()+p,4);return v;}
    size_t alloc(size_t n){auto p=bytes.size();bytes.resize(p+n);return p;}
    size_t table(unsigned n){auto v=alloc(4+2*n),o=alloc(4+4*n);put<std::uint16_t>(v,4+2*n);
        put<std::uint16_t>(v+2,4+4*n);put<std::int32_t>(o,int(o-v));return o;}
    size_t field(size_t t,unsigned i){auto v=t-int(read(t));put<std::uint16_t>(v+4+2*i,4+4*i);return t+4+4*i;}
    void ref(size_t p,size_t target){put<unsigned>(p,unsigned(target-p));}
    size_t array(size_t t,unsigned i,unsigned n,size_t stride){auto p=alloc(4+n*stride);put<unsigned>(p,n);ref(field(t,i),p);return p+4;}
};
Bytes init_blob(){
    Fixture f;auto top=f.table(8);f.put<unsigned>(0,unsigned(top));
    auto blobs=f.array(top,7,1,4),blob=f.table(5);f.ref(blobs,blob);
    f.put<unsigned>(f.field(blob,1),1);
    auto components=f.array(blob,3,1,8);f.put<unsigned>(components,(64u<<16)|21u);
    auto wrapper=f.table(1);f.ref(f.field(blob,4),wrapper);
    auto names=f.array(wrapper,0,64,1);constexpr char name[]="same-chunk-local-name";
    std::memcpy(f.bytes.data()+names,name,sizeof(name));return f.bytes;
}
Bytes main_rows(bool unbounded=false){
    Fixture f;auto top=f.table(4);f.put<unsigned>(0,unsigned(top));f.put<unsigned>(f.field(top,0),100);
    auto rows=f.array(top,3,1,4),grid=f.table(34);f.ref(rows,grid);f.put<unsigned>(f.field(grid,0),25);
    auto ecs=f.array(grid,9,2,36);
    for(unsigned i=0;i<2;++i){f.put<unsigned>(ecs+36*i,101);f.put<unsigned>(ecs+36*i+4,0);f.put<unsigned>(ecs+36*i+32,7+i);
        f.put<float>(ecs+36*i+8,i?1000.f:300.f);f.put<float>(ecs+36*i+16,64.f);
        f.put<float>(ecs+36*i+20,unbounded?0.f:i?10.f:200.f);}
    return f.bytes;
}
void check(bool v,const char *m){if(!v)throw std::runtime_error(m);}
}
int main(){try{
    const std::map<std::string,Bytes> main={{"authored-main",main_rows()}};const auto init=init_blob();
    auto first=dynamic_activation("any-scene",main,init,101,7);
    auto second=dynamic_activation("any-scene",main,init,101,8);
    const auto name="same-chunk-local-name";
    check(first.at(name).at("provenance").value("ecs_index",99)==0,
          "Another SceneIndex made the first chunk/blob ambiguous");
    check(second.at(name).at("provenance").value("ecs_index",99)==1,
          "Second SceneIndex borrowed the first stream's owner");
    check(first.at(name).at("activation")!=second.at(name).at("activation"),
          "Support deduplication lost its authored stream identity");
    check(first.at(name).at("activation").at("kind")=="unknown",
          "A unique ECS source invented a missing activation owner");
    auto missing=dynamic_activation("any-scene",main,init,101,9);
    check(!missing.at(name).at("provenance").contains("ecs_index"),
          "Missing stream fell back to a neighbouring SceneIndex");
    Json diagnostics;auto selected=dynamic_chunks_for_grids(main,{{0,0}},diagnostics);
    check(selected==std::set<DynamicChunkKey>{{7,101}},
          "Visibility selection used centre-only or map-name/index assumptions");
    selected=dynamic_chunks_for_grids({{"authored-main",main_rows(true)}},{{0,0}},diagnostics);
    check(selected.size()==2,"Unknown visibility bounds silently excluded real chunks");
    check(intersects_level_grids({-.5f,-10000,1},{-.01f,10000,2},{{-1,0}}) &&
          !intersects_level_grids({-.5f,-10000,1},{-.01f,10000,2},{{0,0}}),
          "World grid selection rounded negative coordinates or clipped height");
    std::cout<<"Authored SceneIndex activation isolation passed\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
