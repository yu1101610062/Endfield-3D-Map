// Independent HUD-owned D3D11 device. No hooks, shared game devices or game APIs.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
static double elapsed(Clock::time_point a){return std::chrono::duration<double,std::milli>(Clock::now()-a).count();}
struct Failure { HRESULT hr; };
static void checked(HRESULT hr){if(FAILED(hr))throw Failure{hr};}
struct Vertex {float x,y,z;uint32_t color;};
struct Constants {float row[3][4];float options[4];};
static const char* SHADER=R"(
cbuffer Projection:register(b0){float4 m0;float4 m1;float4 m2;float4 options;};
struct V{float3 p:POSITION;float4 c:COLOR;};
struct O{float4 p:SV_POSITION;float4 c:COLOR;};
O vs_main(V i){O o;float3 p=i.p;
 if(options.x==1)p.y=options.y;
 o.p=float4(dot(m0,float4(p,1)),dot(m1,float4(p,1)),dot(m2,float4(p,1))-options.z,1);
 o.c=i.c;
 if(options.x==1)o.c=float4(8,13,17,65)/255;
 if(options.x==2)o.c=float4(min(i.c.rgb*1.18+12./255,1),235./255);
 return o;}
float4 ps_main(O i):SV_TARGET{return float4(i.c.rgb*i.c.a,i.c.a);}
)";

struct Device {
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> constants;ComPtr<ID3D11DepthStencilState> depth;
    ComPtr<ID3D11RasterizerState> raster;ComPtr<IDXGIAdapter3> adapter3;
    D3D_FEATURE_LEVEL feature{};DXGI_ADAPTER_DESC adapter{};
    UINT samples=1;std::mutex mutex;
    Device(){
        const D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_10_1};
        // Deliberately do not substitute WARP and report it as a GPU backend.
        checked(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,levels,2,
            D3D11_SDK_VERSION,&device,&feature,&context));
        ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> selected;
        checked(device.As(&dxgi));checked(dxgi->GetAdapter(&selected));checked(selected->GetDesc(&adapter));
        selected.As(&adapter3);
        ComPtr<ID3DBlob> vsblob,psblob,error;
        checked(D3DCompile(SHADER,strlen(SHADER),nullptr,nullptr,nullptr,"vs_main","vs_4_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&vsblob,&error));
        checked(D3DCompile(SHADER,strlen(SHADER),nullptr,nullptr,nullptr,"ps_main","ps_4_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&psblob,&error));
        checked(device->CreateVertexShader(vsblob->GetBufferPointer(),vsblob->GetBufferSize(),nullptr,&vs));
        checked(device->CreatePixelShader(psblob->GetBufferPointer(),psblob->GetBufferSize(),nullptr,&ps));
        const D3D11_INPUT_ELEMENT_DESC elements[]={
            {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"COLOR",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,12,D3D11_INPUT_PER_VERTEX_DATA,0}};
        checked(device->CreateInputLayout(elements,2,vsblob->GetBufferPointer(),vsblob->GetBufferSize(),&layout));
        D3D11_BUFFER_DESC cb{};cb.ByteWidth=sizeof(Constants);cb.Usage=D3D11_USAGE_DEFAULT;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        checked(device->CreateBuffer(&cb,nullptr,&constants));
        D3D11_DEPTH_STENCIL_DESC ds{};ds.DepthEnable=TRUE;ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;ds.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
        checked(device->CreateDepthStencilState(&ds,&depth));
        D3D11_RASTERIZER_DESC rs{};rs.FillMode=D3D11_FILL_SOLID;rs.CullMode=D3D11_CULL_NONE;rs.DepthClipEnable=TRUE;rs.MultisampleEnable=TRUE;
        checked(device->CreateRasterizerState(&rs,&raster));
        UINT colorQuality=0,depthQuality=0;
        if(SUCCEEDED(device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM,4,&colorQuality))&&
           SUCCEEDED(device->CheckMultisampleQualityLevels(DXGI_FORMAT_D32_FLOAT,4,&depthQuality))&&colorQuality&&depthQuality)samples=4;
    }
    ~Device(){if(context){context->ClearState();context->Flush();}}
};
static std::weak_ptr<Device> sharedDevice;
static std::mutex creationMutex;
static std::shared_ptr<Device> device(){std::lock_guard<std::mutex> lock(creationMutex);auto p=sharedDevice.lock();if(!p){p=std::make_shared<Device>();sharedDevice=p;}return p;}

struct Target {
    int width=0,height=0;ComPtr<ID3D11Texture2D> color,resolve,staging,depth;
    ComPtr<ID3D11RenderTargetView> rtv;ComPtr<ID3D11DepthStencilView> dsv;
    uint64_t bytes=0;
    Target(Device& d,int w,int h):width(w),height(h){
        D3D11_TEXTURE2D_DESC t{};t.Width=w;t.Height=h;t.MipLevels=1;t.ArraySize=1;t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        t.SampleDesc.Count=d.samples;t.Usage=D3D11_USAGE_DEFAULT;t.BindFlags=D3D11_BIND_RENDER_TARGET;
        checked(d.device->CreateTexture2D(&t,nullptr,&color));checked(d.device->CreateRenderTargetView(color.Get(),nullptr,&rtv));
        t.Format=DXGI_FORMAT_D32_FLOAT;t.BindFlags=D3D11_BIND_DEPTH_STENCIL;
        checked(d.device->CreateTexture2D(&t,nullptr,&depth));checked(d.device->CreateDepthStencilView(depth.Get(),nullptr,&dsv));
        t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.SampleDesc.Count=1;t.BindFlags=0;
        checked(d.device->CreateTexture2D(&t,nullptr,&resolve));
        t.Usage=D3D11_USAGE_STAGING;t.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        checked(d.device->CreateTexture2D(&t,nullptr,&staging));
        bytes=uint64_t(w)*h*(8*d.samples+8);
    }
};
struct Scene {
    std::shared_ptr<Device> d;ComPtr<ID3D11Buffer> vertices,triangles,edges,sides,grid;
    UINT triangleCount=0,edgeCount=0,sideCount=0,gridCount=0;
    uint64_t geometryBytes=0;float ground=0;std::array<std::unique_ptr<Target>,2> targets;
    template<class T> ComPtr<ID3D11Buffer> buffer(const std::vector<T>& v,UINT bind){
        ComPtr<ID3D11Buffer> result;if(v.empty())return result;
        if(v.size()>UINT_MAX/sizeof(T))throw Failure{E_INVALIDARG};
        D3D11_BUFFER_DESC desc{};desc.ByteWidth=UINT(v.size()*sizeof(T));desc.Usage=D3D11_USAGE_IMMUTABLE;desc.BindFlags=bind;
        D3D11_SUBRESOURCE_DATA data{};data.pSysMem=v.data();checked(d->device->CreateBuffer(&desc,&data,&result));
        geometryBytes+=desc.ByteWidth;return result;
    }
    Target& target(int w,int h){
        if(targets[0]&&targets[0]->width==w&&targets[0]->height==h)return *targets[0];
        if(targets[1]&&targets[1]->width==w&&targets[1]->height==h){std::swap(targets[0],targets[1]);return *targets[0];}
        targets[1]=std::move(targets[0]);targets[0]=std::make_unique<Target>(*d,w,h);return *targets[0];
    }
};
struct Info {uint32_t feature,samples,hardware,reserved;uint64_t geometryBytes,targetBytes,processVideoBytes;wchar_t adapter[128];};
struct Timing {double submitMs,waitReadbackMs,totalMs;};
extern "C" __declspec(dllexport) int map_gpu_version(){return 1;}

extern "C" __declspec(dllexport) void* map_gpu_create(
    const float* positions,int64_t vertexCount,const int64_t* starts,int64_t faceCount,
    const uint32_t* colors,const uint32_t* sideColors,const int64_t* edgeStarts,const int64_t* sourceEdges,int64_t boundaryCount,
    const float* bounds,int32_t* error){
    if(error)*error=0;
    try {
        if(!positions||!starts||!colors||!sideColors||!edgeStarts||!bounds||vertexCount<3||vertexCount>10000000||
           faceCount<1||faceCount>2000000||boundaryCount<0||boundaryCount>6000000||(boundaryCount&&!sourceEdges))throw Failure{E_INVALIDARG};
        for(int64_t i=0;i<vertexCount*3;++i)if(!std::isfinite(positions[i]))throw Failure{E_INVALIDARG};
        for(int i=0;i<6;++i)if(!std::isfinite(bounds[i]))throw Failure{E_INVALIDARG};
        auto scene=std::make_unique<Scene>();scene->d=device();scene->ground=bounds[1]-2;
        std::lock_guard<std::mutex> lock(scene->d->mutex);
        std::vector<Vertex> vertices(static_cast<size_t>(vertexCount));std::vector<uint32_t> triangles,edges;std::vector<Vertex> sides,grid;
        triangles.reserve(size_t(vertexCount)*3);edges.reserve(size_t(boundaryCount)*2);
        auto point=[&](int64_t p,uint32_t color,float dy=0.f){return Vertex{positions[p*3],positions[p*3+1]+dy,positions[p*3+2],color};};
        for(int64_t f=0;f<faceCount;++f){
            const int64_t a=starts[f],b=starts[f+1];
            if(a<0||b>vertexCount||b-a<3||edgeStarts[f]<0||edgeStarts[f+1]<edgeStarts[f]||edgeStarts[f+1]>boundaryCount)throw Failure{E_INVALIDARG};
            for(int64_t p=a;p<b;++p)vertices[size_t(p)]=point(p,colors[f]);
            for(int64_t p=a+1;p+1<b;++p){triangles.push_back(UINT(a));triangles.push_back(UINT(p));triangles.push_back(UINT(p+1));}
            for(int64_t e=edgeStarts[f];e<edgeStarts[f+1];++e){
                const int64_t p=sourceEdges[e*3],q=sourceEdges[e*3+1];
                if(p<a||p>=b||q<a||q>=b)throw Failure{E_INVALIDARG};
                edges.push_back(UINT(p));edges.push_back(UINT(q));
                if(sourceEdges[e*3+2]){
                    const Vertex p0=point(p,sideColors[f]),q0=point(q,sideColors[f]),p1=point(p,sideColors[f],-1.5f),q1=point(q,sideColors[f],-1.5f);
                    sides.insert(sides.end(),{p0,q0,q1,p0,q1,p1});
                }
            }
        }
        for(int i=0;i<7;++i){float x=bounds[0]+(bounds[3]-bounds[0])*i/6,z=bounds[2]+(bounds[5]-bounds[2])*i/6;
            grid.insert(grid.end(),{{x,scene->ground,bounds[2],0x449d947cU},{x,scene->ground,bounds[5],0x449d947cU},
                {bounds[0],scene->ground,z,0x449d947cU},{bounds[3],scene->ground,z,0x449d947cU}});}
        scene->triangleCount=UINT(triangles.size());scene->edgeCount=UINT(edges.size());scene->sideCount=UINT(sides.size());scene->gridCount=UINT(grid.size());
        scene->vertices=scene->buffer(vertices,D3D11_BIND_VERTEX_BUFFER);scene->triangles=scene->buffer(triangles,D3D11_BIND_INDEX_BUFFER);
        scene->edges=scene->buffer(edges,D3D11_BIND_INDEX_BUFFER);scene->sides=scene->buffer(sides,D3D11_BIND_VERTEX_BUFFER);scene->grid=scene->buffer(grid,D3D11_BIND_VERTEX_BUFFER);
        return scene.release();
    }catch(const Failure& e){if(error)*error=int32_t(e.hr);}catch(...){if(error)*error=int32_t(E_FAIL);}return nullptr;
}

extern "C" __declspec(dllexport) int32_t map_gpu_render(void* handle,int width,int height,const float* matrix,uint8_t* output,int stride,Timing* timing){
    try{
        if(!handle||!matrix||!output||width<1||height<1||width>4096||height>4096||stride<width*4)throw Failure{E_INVALIDARG};
        for(int i=0;i<12;++i)if(!std::isfinite(matrix[i]))throw Failure{E_INVALIDARG};
        const auto began=Clock::now();auto& s=*static_cast<Scene*>(handle);std::lock_guard<std::mutex> lock(s.d->mutex);
        auto& d=*s.d;auto& target=s.target(width,height);auto* c=d.context.Get();
        const float clear[4]={0,0,0,0};c->ClearRenderTargetView(target.rtv.Get(),clear);c->ClearDepthStencilView(target.dsv.Get(),D3D11_CLEAR_DEPTH,1,0);
        ID3D11RenderTargetView* rtv=target.rtv.Get();c->OMSetRenderTargets(1,&rtv,target.dsv.Get());c->OMSetDepthStencilState(d.depth.Get(),0);
        c->OMSetBlendState(nullptr,nullptr,0xffffffff);c->RSSetState(d.raster.Get());
        D3D11_VIEWPORT vp{0,0,float(width),float(height),0,1};c->RSSetViewports(1,&vp);
        c->IASetInputLayout(d.layout.Get());c->VSSetShader(d.vs.Get(),nullptr,0);c->PSSetShader(d.ps.Get(),nullptr,0);
        ID3D11Buffer* constant=d.constants.Get();c->VSSetConstantBuffers(0,1,&constant);
        Constants value{};memcpy(value.row,matrix,sizeof(value.row));value.options[1]=s.ground;
        auto bind=[&](ID3D11Buffer* buffer){UINT pitch=sizeof(Vertex),offset=0;c->IASetVertexBuffers(0,1,&buffer,&pitch,&offset);};
        auto settings=[&](float mode,float bias){value.options[0]=mode;value.options[2]=bias;c->UpdateSubresource(d.constants.Get(),0,nullptr,&value,0,0);};
        bind(s.grid.Get());settings(0,0);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);c->Draw(s.gridCount,0);
        bind(s.vertices.Get());c->IASetIndexBuffer(s.triangles.Get(),DXGI_FORMAT_R32_UINT,0);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        settings(1,0);c->DrawIndexed(s.triangleCount,0,0);
        // Grid and projected shadows are orientation aids, not occluders. A
        // free orbit can look up from below this plane; keep real geometry
        // visible there instead of allowing its artificial shadow to hide it.
        c->ClearDepthStencilView(target.dsv.Get(),D3D11_CLEAR_DEPTH,1,0);
        settings(0,0);c->DrawIndexed(s.triangleCount,0,0);
        if(s.sideCount){bind(s.sides.Get());c->Draw(s.sideCount,0);}
        bind(s.vertices.Get());settings(2,1e-6f);c->IASetIndexBuffer(s.edges.Get(),DXGI_FORMAT_R32_UINT,0);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);c->DrawIndexed(s.edgeCount,0,0);
        c->OMSetRenderTargets(0,nullptr,nullptr);
        if(d.samples>1)c->ResolveSubresource(target.resolve.Get(),0,target.color.Get(),0,DXGI_FORMAT_R8G8B8A8_UNORM);
        else c->CopyResource(target.resolve.Get(),target.color.Get());
        c->CopyResource(target.staging.Get(),target.resolve.Get());const double submit=elapsed(began);
        D3D11_MAPPED_SUBRESOURCE mapped{};checked(c->Map(target.staging.Get(),0,D3D11_MAP_READ,0,&mapped));
        // MSAA resolves premultiplied colors. Return straight RGBA exactly once,
        // before the existing LayeredSurface performs its final premultiplication.
        for(int y=0;y<height;++y){const auto* source=static_cast<uint8_t*>(mapped.pData)+size_t(y)*mapped.RowPitch;auto* dest=output+size_t(y)*stride;
            for(int x=0;x<width;++x){const unsigned a=source[x*4+3];dest[x*4+3]=uint8_t(a);
                for(int k=0;k<3;++k)dest[x*4+k]=a?uint8_t(std::min(255u,(unsigned(source[x*4+k])*255+a/2)/a)):0;}}
        c->Unmap(target.staging.Get(),0);c->ClearState();
        if(timing){timing->submitMs=submit;timing->totalMs=elapsed(began);timing->waitReadbackMs=timing->totalMs-submit;}
        return 0;
    }catch(const Failure& e){return int32_t(e.hr);}catch(...){return int32_t(E_FAIL);}
}

extern "C" __declspec(dllexport) int32_t map_gpu_info(void* handle,Info* out){
    if(!handle||!out)return int32_t(E_INVALIDARG);auto& s=*static_cast<Scene*>(handle);std::lock_guard<std::mutex> lock(s.d->mutex);memset(out,0,sizeof(*out));
    out->feature=s.d->feature;out->samples=s.d->samples;out->hardware=1;out->geometryBytes=s.geometryBytes;
    for(const auto& target:s.targets)if(target)out->targetBytes+=target->bytes;
    if(s.d->adapter3){DXGI_QUERY_VIDEO_MEMORY_INFO info{};if(SUCCEEDED(s.d->adapter3->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)))out->processVideoBytes=info.CurrentUsage;}
    wcsncpy_s(out->adapter,s.d->adapter.Description,_TRUNCATE);return 0;
}
extern "C" __declspec(dllexport) void map_gpu_destroy(void* handle){try{delete static_cast<Scene*>(handle);}catch(...){}}
