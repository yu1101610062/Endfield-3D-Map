#include "graphics.hpp"
#include "ui.hpp"
#include "shaders/dx11.hpp"
#include "MinHook.h"
#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <imgui_impl_dx11.h>
#include <map>
#include <mutex>

namespace endfield_map::presentation {
namespace {
using Microsoft::WRL::ComPtr;
void hr(HRESULT result) {
    if (FAILED(result))
        throw std::runtime_error("DX11 map rendering failed: " +
                                 std::to_string(static_cast<unsigned>(result)));
}
ComPtr<ID3DBlob> compile(const char *source, const char *entry, const char *profile) {
    ComPtr<ID3DBlob> code, error;
    auto result = D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, entry, profile,
                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &error);
    if (FAILED(result))
        throw std::runtime_error(
            error ? std::string(static_cast<const char *>(error->GetBufferPointer()), error->GetBufferSize())
                  : "Shader compilation failed");
    return code;
}
DXGI_FORMAT unorm(DXGI_FORMAT f) {
    if (f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_R8G8B8A8_TYPELESS)
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    if (f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_TYPELESS)
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    return f;
}
struct ContextScope {
    ID3D11DeviceContext1 *context;
    ComPtr<ID3DDeviceContextState> original;
    ContextScope(ID3D11DeviceContext1 *c, ID3DDeviceContextState *owned) : context(c) {
        TimingScope measured{state().cpu_context};
        context->SwapDeviceContextState(owned, &original);
    }
    ~ContextScope() {
        TimingScope measured{state().cpu_context};
        context->SwapDeviceContextState(original.Get(), nullptr);
    }
};
class Renderer final : public Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11DeviceContext1> context1;
    ComPtr<ID3DDeviceContextState> owned_state;
    std::unique_ptr<Ui> ui;
    ComPtr<ID3D11VertexShader> map_vs, composite_vs;
    ComPtr<ID3D11PixelShader> map_ps, composite_ps, roi_ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> constants, triangles, lines, sides;
    UINT triangle_count = 0, line_count = 0, side_count = 0, samples = 1;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11DepthStencilState> depth_on, depth_off;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Texture2D> color, resolved, depth, original, plan_image;
    ComPtr<ID3D11RenderTargetView> color_rtv;
    ComPtr<ID3D11DepthStencilView> depth_dsv;
    ComPtr<ID3D11ShaderResourceView> color_srv, original_srv, plan_srv;
    unsigned target_w = 0, target_h = 0;
    DXGI_FORMAT original_format = DXGI_FORMAT_UNKNOWN;
    std::shared_ptr<const SceneData> uploaded;
    std::shared_ptr<const PlanData> uploaded_plan;
    Frame current;
    struct Timer {
        ComPtr<ID3D11Query> disjoint, start, end;
        bool pending = false;
    };
    std::array<Timer, 4> timers;
    Timer *timer = nullptr;
    void begin_timing() {
        timer = nullptr;
        for (auto &t : timers) {
            if (t.pending) {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT info{};
                UINT64 a = 0, b = 0;
                if (context->GetData(t.disjoint.Get(), &info, sizeof(info), D3D11_ASYNC_GETDATA_DONOTFLUSH) !=
                    S_OK)
                    continue;
                if (context->GetData(t.start.Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                    context->GetData(t.end.Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
                    continue;
                t.pending = false;
                if (!info.Disjoint && info.Frequency && b >= a)
                    state().gpu.add(std::uint64_t(double(b - a) * 1e9 / info.Frequency));
            }
            if (!timer && !t.pending)
                timer = &t;
        }
        if (timer) {
            if (!timer->disjoint) {
                D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
                hr(device->CreateQuery(&q, &timer->disjoint));
                q.Query = D3D11_QUERY_TIMESTAMP;
                hr(device->CreateQuery(&q, &timer->start));
                hr(device->CreateQuery(&q, &timer->end));
            }
            context->Begin(timer->disjoint.Get());
            context->End(timer->start.Get());
        }
    }
    void end_timing() {
        if (timer) {
            context->End(timer->end.Get());
            context->End(timer->disjoint.Get());
            timer->pending = true;
            timer = nullptr;
        }
    }
    struct RoiSlot {
        ComPtr<ID3D11Texture2D> staging;
        ComPtr<ID3D11Query> ready;
        bool pending = false;
        SampleState sample;
        std::uint64_t captured = 0;
    };
    std::array<RoiSlot, 3> roi_slots;
    ComPtr<ID3D11Texture2D> roi_source, roi_target;
    ComPtr<ID3D11ShaderResourceView> roi_source_srv;
    ComPtr<ID3D11RenderTargetView> roi_target_rtv;
    unsigned roi_w = 0, roi_h = 0;
    DXGI_FORMAT roi_format = DXGI_FORMAT_UNKNOWN;
    ULONGLONG next_roi = 0;
    void roi(ID3D11Texture2D *back, const D3D11_TEXTURE2D_DESC &desc, float mode) {
        auto &s = state();
        if (!s.needs_roi) {
            for (auto &slot : roi_slots)
                slot.pending = false;
            return;
        }
        for (auto &slot : roi_slots)
            if (slot.pending &&
                context->GetData(slot.ready.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                auto hr_map =
                    context->Map(slot.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
                if (hr_map == DXGI_ERROR_WAS_STILL_DRAWING)
                    continue;
                hr(hr_map);
                auto frame = std::make_shared<RoiFrame>();
                frame->sample = slot.sample;
                frame->captured_ms = slot.captured;
                frame->image = {480, 430, assets::Bytes(ipc_roi_bytes)};
                for (unsigned row = 0; row < 430; ++row)
                    std::memcpy(frame->image.rgba.data() + row * 480 * 4,
                                static_cast<const std::uint8_t *>(mapped.pData) +
                                    size_t(row) * mapped.RowPitch,
                                480 * 4);
                context->Unmap(slot.staging.Get(), 0);
                slot.pending = false;
                if (GetTickCount64() - frame->captured_ms <= 700)
                    publish_roi(frame);
            }
        auto sample = s.read_sample();
        if (GetTickCount64() < next_roi || !sample.valid || sample.main_hud == 0 || sample.tier >= 0)
            return;
        auto slot =
            std::find_if(roi_slots.begin(), roi_slots.end(), [](auto &slot) { return !slot.pending; });
        if (slot == roi_slots.end())
            return;
        next_roi = GetTickCount64() + 250;
        const unsigned w = std::min(desc.Width, unsigned(std::lround(desc.Height * 480. / 1440))),
                       h = std::min(desc.Height, unsigned(std::lround(desc.Height * 430. / 1440)));
        if (w < 110 || !h)
            return;
        if (w != roi_w || h != roi_h || unorm(desc.Format) != roi_format) {
            roi_source_srv.Reset();
            roi_source.Reset();
            D3D11_TEXTURE2D_DESC t{};
            t.Width = w;
            t.Height = h;
            t.MipLevels = 1;
            t.ArraySize = 1;
            t.SampleDesc.Count = 1;
            t.Format = unorm(desc.Format);
            t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            hr(device->CreateTexture2D(&t, nullptr, &roi_source));
            hr(device->CreateShaderResourceView(roi_source.Get(), nullptr, &roi_source_srv));
            roi_w = w;
            roi_h = h;
            roi_format = t.Format;
        }
        if (!roi_target) {
            D3D11_TEXTURE2D_DESC t{};
            t.Width = 480;
            t.Height = 430;
            t.MipLevels = 1;
            t.ArraySize = 1;
            t.SampleDesc.Count = 1;
            t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            t.BindFlags = D3D11_BIND_RENDER_TARGET;
            hr(device->CreateTexture2D(&t, nullptr, &roi_target));
            hr(device->CreateRenderTargetView(roi_target.Get(), nullptr, &roi_target_rtv));
            t.BindFlags = 0;
            t.Usage = D3D11_USAGE_STAGING;
            t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            D3D11_QUERY_DESC q{D3D11_QUERY_EVENT, 0};
            for (auto &item : roi_slots) {
                hr(device->CreateTexture2D(&t, nullptr, &item.staging));
                hr(device->CreateQuery(&q, &item.ready));
            }
        }
        D3D11_BOX box{0, 0, 0, w, h, 1};
        context->CopySubresourceRegion(roi_source.Get(), 0, 0, 0, 0, back, 0, &box);
        context->OMSetRenderTargets(1, roi_target_rtv.GetAddressOf(), nullptr);
        context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        context->OMSetDepthStencilState(depth_off.Get(), 0);
        context->RSSetState(raster.Get());
        D3D11_VIEWPORT vp{0, 0, 480, 430, 0, 1};
        D3D11_RECT scissor{0, 0, 480, 430};
        context->RSSetViewports(1, &vp);
        context->RSSetScissorRects(1, &scissor);
        std::array<float, 16> params{mode, 200, 0, 0};
        context->UpdateSubresource(constants.Get(), 0, nullptr, params.data(), 0, 0);
        context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(composite_vs.Get(), nullptr, 0);
        context->PSSetShader(roi_ps.Get(), nullptr, 0);
        context->GSSetShader(nullptr, nullptr, 0);
        context->HSSetShader(nullptr, nullptr, 0);
        context->DSSetShader(nullptr, nullptr, 0);
        context->PSSetSamplers(0, 1, sampler.GetAddressOf());
        context->PSSetShaderResources(0, 1, roi_source_srv.GetAddressOf());
        context->Draw(3, 0);
        ID3D11ShaderResourceView *empty = nullptr;
        context->PSSetShaderResources(0, 1, &empty);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(slot->staging.Get(), roi_target.Get());
        context->End(slot->ready.Get());
        slot->pending = true;
        slot->sample = sample;
        slot->captured = GetTickCount64();
    }
    static constexpr size_t ipc_roi_bytes = 480 * 430 * 4;
    void diagnostic(ID3D11Texture2D *back, const D3D11_TEXTURE2D_DESC &desc) {
        if (!state().diagnostic_capture.exchange(false))
            return;
        if (unorm(desc.Format) != DXGI_FORMAT_R8G8B8A8_UNORM &&
            unorm(desc.Format) != DXGI_FORMAT_B8G8R8A8_UNORM)
            return;
        auto t = desc;
        t.Usage = D3D11_USAGE_STAGING;
        t.BindFlags = 0;
        t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        t.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        hr(device->CreateTexture2D(&t, nullptr, &staging));
        context->CopyResource(staging.Get(), back);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        hr(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        auto image = std::make_shared<assets::Image>();
        image->width = desc.Width;
        image->height = desc.Height;
        image->rgba.resize(size_t(desc.Width) * desc.Height * 4);
        for (unsigned row = 0; row < desc.Height; ++row)
            std::memcpy(image->rgba.data() + size_t(row) * desc.Width * 4,
                        static_cast<const std::uint8_t *>(mapped.pData) + size_t(row) * mapped.RowPitch,
                        desc.Width * 4);
        context->Unmap(staging.Get(), 0);
        if (unorm(desc.Format) == DXGI_FORMAT_B8G8R8A8_UNORM)
            for (size_t at = 0; at < image->rgba.size(); at += 4)
                std::swap(image->rgba[at], image->rgba[at + 2]);
        state().diagnostic_image.store(image);
    }
    void surfaces(unsigned w, unsigned h, DXGI_FORMAT format) {
        format = unorm(format);
        if (w == target_w && h == target_h && format == original_format)
            return;
        color.Reset();
        resolved.Reset();
        depth.Reset();
        original.Reset();
        color_rtv.Reset();
        depth_dsv.Reset();
        color_srv.Reset();
        original_srv.Reset();
        D3D11_TEXTURE2D_DESC t{};
        t.Width = w;
        t.Height = h;
        t.MipLevels = 1;
        t.ArraySize = 1;
        t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        t.SampleDesc.Count = samples;
        t.Usage = D3D11_USAGE_DEFAULT;
        t.BindFlags = D3D11_BIND_RENDER_TARGET;
        hr(device->CreateTexture2D(&t, nullptr, &color));
        hr(device->CreateRenderTargetView(color.Get(), nullptr, &color_rtv));
        t.Format = DXGI_FORMAT_D32_FLOAT;
        t.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        hr(device->CreateTexture2D(&t, nullptr, &depth));
        hr(device->CreateDepthStencilView(depth.Get(), nullptr, &depth_dsv));
        t.SampleDesc.Count = 1;
        t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        hr(device->CreateTexture2D(&t, nullptr, &resolved));
        hr(device->CreateShaderResourceView(resolved.Get(), nullptr, &color_srv));
        t.Format = format;
        hr(device->CreateTexture2D(&t, nullptr, &original));
        hr(device->CreateShaderResourceView(original.Get(), nullptr, &original_srv));
        target_w = w;
        target_h = h;
        original_format = format;
    }
    ComPtr<ID3D11Buffer> vertex_buffer(const std::vector<assets::Vertex> &v) {
        ComPtr<ID3D11Buffer> result;
        if (v.empty())
            return result;
        assets::require(v.size() <= assets::allocation_limit / sizeof(assets::Vertex),
                        "Mesh GPU budget exceeded");
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = UINT(v.size() * sizeof(assets::Vertex));
        d.Usage = D3D11_USAGE_IMMUTABLE;
        d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = v.data();
        hr(device->CreateBuffer(&d, &data, &result));
        return result;
    }
    void mesh(const std::shared_ptr<const SceneData> &scene) {
        if (uploaded == scene)
            return;
        triangles.Reset();
        lines.Reset();
        sides.Reset();
        triangle_count = line_count = side_count = 0;
        uploaded = scene;
        if (!scene)
            return;
        triangles = vertex_buffer(scene->mesh.triangles);
        lines = vertex_buffer(scene->mesh.lines);
        sides = vertex_buffer(scene->mesh.sides);
        triangle_count = UINT(scene->mesh.triangles.size());
        line_count = UINT(scene->mesh.lines.size());
        side_count = UINT(scene->mesh.sides.size());
    }

  public:
    Renderer(IDXGISwapChain *swap) {
        hr(swap->GetDevice(IID_PPV_ARGS(&device)));
        device->GetImmediateContext(&context);
        hr(context.As(&context1));
        ComPtr<ID3D11Device1> device1;
        hr(device.As(&device1));
        auto level = device->GetFeatureLevel();
        D3D_FEATURE_LEVEL selected;
        hr(device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device),
                                             &selected, &owned_state));
        auto mv = compile(shaders::map, "vs_main", "vs_5_0"), mp = compile(shaders::map, "ps_main", "ps_5_0"),
             cv = compile(shaders::composite, "vs_main", "vs_5_0"),
             cp = compile(shaders::composite, "ps_main", "ps_5_0");
        auto rp = compile(shaders::composite, "ps_roi", "ps_5_0");
        hr(device->CreatePixelShader(rp->GetBufferPointer(), rp->GetBufferSize(), nullptr, &roi_ps));
        hr(device->CreateVertexShader(mv->GetBufferPointer(), mv->GetBufferSize(), nullptr, &map_vs));
        hr(device->CreatePixelShader(mp->GetBufferPointer(), mp->GetBufferSize(), nullptr, &map_ps));
        hr(device->CreateVertexShader(cv->GetBufferPointer(), cv->GetBufferSize(), nullptr, &composite_vs));
        hr(device->CreatePixelShader(cp->GetBufferPointer(), cp->GetBufferSize(), nullptr, &composite_ps));
        const D3D11_INPUT_ELEMENT_DESC elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        hr(device->CreateInputLayout(elements, 2, mv->GetBufferPointer(), mv->GetBufferSize(), &layout));
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = 64;
        cb.Usage = D3D11_USAGE_DEFAULT;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        hr(device->CreateBuffer(&cb, nullptr, &constants));
        D3D11_BLEND_DESC bd{};
        auto &b = bd.RenderTarget[0];
        b.BlendEnable = TRUE;
        b.SrcBlend = D3D11_BLEND_ONE;
        b.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        b.BlendOp = D3D11_BLEND_OP_ADD;
        b.SrcBlendAlpha = D3D11_BLEND_ONE;
        b.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        b.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        b.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        hr(device->CreateBlendState(&bd, &blend));
        D3D11_DEPTH_STENCIL_DESC dd{};
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        hr(device->CreateDepthStencilState(&dd, &depth_on));
        dd.DepthEnable = FALSE;
        hr(device->CreateDepthStencilState(&dd, &depth_off));
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.ScissorEnable = TRUE;
        rd.DepthClipEnable = TRUE;
        rd.MultisampleEnable = TRUE;
        hr(device->CreateRasterizerState(&rd, &raster));
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        hr(device->CreateSamplerState(&sd, &sampler));
        UINT color_quality = 0, depth_quality = 0;
        if (SUCCEEDED(device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &color_quality)) &&
            SUCCEEDED(device->CheckMultisampleQualityLevels(DXGI_FORMAT_D32_FLOAT, 4, &depth_quality)) &&
            color_quality && depth_quality)
            samples = 4;
        DXGI_SWAP_CHAIN_DESC desc{};
        hr(swap->GetDesc(&desc));
        ui = std::make_unique<Ui>(desc.OutputWindow);
        ui->activate();
        assets::require(ImGui_ImplDX11_Init(device.Get(), context.Get()), "Cannot initialize native DX11 UI");
    }
    ~Renderer() {
        if (ui) {
            ui->activate();
            ImGui_ImplDX11_Shutdown();
        }
    }
    ImTextureID plan_texture(const std::shared_ptr<const PlanData> &plan) override {
        if (plan != uploaded_plan) {
            plan_srv.Reset();
            plan_image.Reset();
            uploaded_plan = plan;
            D3D11_TEXTURE2D_DESC t{};
            t.Width = plan->image.width;
            t.Height = plan->image.height;
            t.MipLevels = 1;
            t.ArraySize = 1;
            t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            t.SampleDesc.Count = 1;
            t.Usage = D3D11_USAGE_IMMUTABLE;
            t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{};
            data.pSysMem = plan->image.rgba.data();
            data.SysMemPitch = t.Width * 4;
            hr(device->CreateTexture2D(&t, &data, &plan_image));
            hr(device->CreateShaderResourceView(plan_image.Get(), nullptr, &plan_srv));
        }
        return reinterpret_cast<ImTextureID>(plan_srv.Get());
    }
    void draw_map(const DrawPass &p) override {
        auto transform = p.view.matrix(p.target, p.opacity, p.mode);
        context->UpdateSubresource(constants.Get(), 0, nullptr, transform.data(), 0, 0);
        context->VSSetConstantBuffers(0, 1, constants.GetAddressOf());
        context->IASetInputLayout(layout.Get());
        context->VSSetShader(map_vs.Get(), nullptr, 0);
        context->PSSetShader(map_ps.Get(), nullptr, 0);
        context->GSSetShader(nullptr, nullptr, 0);
        context->HSSetShader(nullptr, nullptr, 0);
        context->DSSetShader(nullptr, nullptr, 0);
        context->OMSetRenderTargets(1, color_rtv.GetAddressOf(), depth_dsv.Get());
        context->OMSetDepthStencilState(depth_on.Get(), 0);
        float factor[4]{};
        context->OMSetBlendState(blend.Get(), factor, 0xffffffff);
        context->RSSetState(raster.Get());
        // The inset overlaps the overview. Give each its own depth range in the shared attachment.
        D3D11_VIEWPORT vp{
            0, 0, float(target_w), float(target_h), p.mode == 3 ? 0.f : .5f, p.mode == 3 ? .49f : 1.f};
        context->RSSetViewports(1, &vp);
        D3D11_RECT clip{LONG(p.view.rect.x - p.target.x), LONG(p.view.rect.y - p.target.y),
                        LONG(p.view.rect.x + p.view.rect.w - p.target.x),
                        LONG(p.view.rect.y + p.view.rect.h - p.target.y)};
        context->RSSetScissorRects(1, &clip);
        UINT stride = sizeof(assets::Vertex), offset = 0;
        auto draw = [&](ID3D11Buffer *buffer, UINT count, D3D11_PRIMITIVE_TOPOLOGY type) {
            if (!count)
                return;
            context->IASetPrimitiveTopology(type);
            context->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
            context->Draw(count, 0);
        };
        draw(triangles.Get(), triangle_count, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        if (p.mode != 1)
            draw(sides.Get(), side_count, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        draw(lines.Get(), line_count, D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
        context->OMSetRenderTargets(1, color_rtv.GetAddressOf(), nullptr);
    }
    bool present(IDXGISwapChain *swap, DXGI_COLOR_SPACE_TYPE space) {
        TimingScope cpu_time{state().cpu};
        ui->activate();
        ContextScope scope(context1.Get(), owned_state.Get());
        ImGui_ImplDX11_NewFrame();
        ComPtr<ID3D11Texture2D> back;
        hr(swap->GetBuffer(0, IID_PPV_ARGS(&back)));
        D3D11_TEXTURE2D_DESC desc{};
        back->GetDesc(&desc);
        float mode = space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 2.f
                     : space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ||
                             desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
                         ? 1.f
                         : 0.f;
        begin_timing();
        roi(back.Get(), desc, mode);
        {
            TimingScope measured{state().cpu_ui};
            current = ui->frame(desc.Width, desc.Height, *this, "DX11");
        }
        if (!current.visible) {
            end_timing();
            return false;
        }
        mesh(current.scene);
        auto r = current.rect;
        unsigned x = unsigned(std::max(0.f, std::floor(r.x))), y = unsigned(std::max(0.f, std::floor(r.y))),
                 w = std::min(unsigned(std::ceil(r.w)), desc.Width - x),
                 h = std::min(unsigned(std::ceil(r.h)), desc.Height - y);
        if (!w || !h) {
            end_timing();
            return false;
        }
        surfaces(w, h, desc.Format);
        D3D11_BOX box{x, y, 0, x + w, y + h, 1};
        context->CopySubresourceRegion(original.Get(), 0, 0, 0, 0, back.Get(), 0, &box);
        float transparent[4]{};
        context->ClearRenderTargetView(color_rtv.Get(), transparent);
        context->ClearDepthStencilView(depth_dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
        context->OMSetRenderTargets(1, color_rtv.GetAddressOf(), nullptr);
        ImGui_ImplDX11_RenderDrawData(current.draw);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        if (samples > 1)
            context->ResolveSubresource(resolved.Get(), 0, color.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        else
            context->CopyResource(resolved.Get(), color.Get());
        ComPtr<ID3D11RenderTargetView> back_rtv;
        hr(device->CreateRenderTargetView(back.Get(), nullptr, &back_rtv));
        context->OMSetRenderTargets(1, back_rtv.GetAddressOf(), nullptr);
        context->OMSetDepthStencilState(depth_off.Get(), 0);
        context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        context->RSSetState(raster.Get());
        D3D11_VIEWPORT vp{float(x), float(y), float(w), float(h), 0, 1};
        context->RSSetViewports(1, &vp);
        D3D11_RECT scissor{LONG(x), LONG(y), LONG(x + w), LONG(y + h)};
        context->RSSetScissorRects(1, &scissor);
        assets::require(space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ||
                            space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
                            space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,
                        "Unsupported game color space");
        std::array<float, 16> parameters{mode, 200,
                                         desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                                 desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
                                             ? 1.f
                                             : 0.f,
                                         0};
        context->UpdateSubresource(constants.Get(), 0, nullptr, parameters.data(), 0, 0);
        context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(composite_vs.Get(), nullptr, 0);
        context->PSSetShader(composite_ps.Get(), nullptr, 0);
        context->GSSetShader(nullptr, nullptr, 0);
        context->HSSetShader(nullptr, nullptr, 0);
        context->DSSetShader(nullptr, nullptr, 0);
        ID3D11ShaderResourceView *resources[]{original_srv.Get(), color_srv.Get()};
        context->PSSetShaderResources(0, 2, resources);
        context->PSSetSamplers(0, 1, sampler.GetAddressOf());
        context->Draw(3, 0);
        ID3D11ShaderResourceView *empty[2]{};
        context->PSSetShaderResources(0, 2, empty);
        end_timing();
        diagnostic(back.Get(), desc);
        state().backend = 1;
        state().drawn_frames.fetch_add(1);
        return true;
    }
};
using Present = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT);
using Present1 = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);
using Resize = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ColorSpace = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain3 *, DXGI_COLOR_SPACE_TYPE);
Present original_present = nullptr;
Present1 original_present1 = nullptr;
Resize original_resize = nullptr;
ColorSpace original_color = nullptr;
std::mutex render_lock;
IDXGISwapChain *active_swap = nullptr;
std::unique_ptr<Renderer> renderer;
std::map<IDXGISwapChain *, DXGI_COLOR_SPACE_TYPE> spaces;
ULONGLONG retry = 0;
thread_local bool inside = false;
bool render(IDXGISwapChain *swap, UINT flags) {
    if (flags & DXGI_PRESENT_TEST)
        return false;
    std::unique_lock lock(render_lock, std::try_to_lock);
    if (!lock.owns_lock())
        return false;
    if (!state().enabled) {
        renderer.reset();
        active_swap = nullptr;
        set_input_regions(false, true, {}, {});
        return false;
    }
    if (GetTickCount64() < retry)
        return false;
    try {
        DXGI_SWAP_CHAIN_DESC d{};
        hr(swap->GetDesc(&d));
        DWORD pid = 0;
        GetWindowThreadProcessId(d.OutputWindow, &pid);
        if (pid != GetCurrentProcessId() ||
            (!IsWindowVisible(d.OutputWindow) && !state().diagnostic_background))
            return false;
        // Vulkan's Windows driver may also present through DXGI. Observe only
        // swapchains backed by a real D3D11 device, without reporting a failure.
        if (active_swap != swap) {
            ComPtr<ID3D11Device> actual;
            if (FAILED(swap->GetDevice(IID_PPV_ARGS(&actual))))
                return false;
            renderer.reset();
            renderer = std::make_unique<Renderer>(swap);
            active_swap = swap;
        }
        auto it = spaces.find(swap);
        return renderer->present(swap,
                                 it == spaces.end() ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 : it->second);
    } catch (const std::exception &e) {
        state().fail(e.what());
        renderer.reset();
        active_swap = nullptr;
        set_input_regions(false, true, {}, {});
        retry = GetTickCount64() + 5000;
        return false;
    }
}
HRESULT STDMETHODCALLTYPE present(IDXGISwapChain *swap, UINT interval, UINT flags) {
    if (inside)
        return original_present(swap, interval, flags);
    inside = true;
    render(swap, flags);
    auto result = original_present(swap, interval, flags);
    inside = false;
    return result;
}
HRESULT STDMETHODCALLTYPE present1(IDXGISwapChain1 *swap, UINT interval, UINT flags,
                                   const DXGI_PRESENT_PARAMETERS *params) {
    if (inside)
        return original_present1(swap, interval, flags, params);
    inside = true;
    bool drawn = render(swap, flags);
    DXGI_PRESENT_PARAMETERS all{};
    auto result = original_present1(swap, interval, flags, drawn ? &all : params);
    inside = false;
    return result;
}
HRESULT STDMETHODCALLTYPE resize(IDXGISwapChain *swap, UINT count, UINT w, UINT h, DXGI_FORMAT format,
                                 UINT flags) {
    std::lock_guard lock(render_lock);
    if (active_swap == swap) {
        renderer.reset();
        active_swap = nullptr;
    }
    return original_resize(swap, count, w, h, format, flags);
}
HRESULT STDMETHODCALLTYPE color_space(IDXGISwapChain3 *swap, DXGI_COLOR_SPACE_TYPE value) {
    auto result = original_color(swap, value);
    if (SUCCEEDED(result)) {
        std::lock_guard lock(render_lock);
        spaces[swap] = value;
    }
    return result;
}
template <class T> bool hook(void *target, void *callback, T *original) {
    auto status = MH_CreateHook(target, callback, reinterpret_cast<void **>(original));
    return status == MH_OK && MH_EnableHook(target) == MH_OK;
}
} // namespace
bool install_dx11() {
    // Inspect the system implementation rather than loading an EFMI proxy DLL.
    HMODULE d3d = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!d3d)
        return false;
    using Create = decltype(&D3D11CreateDeviceAndSwapChain);
    auto create = reinterpret_cast<Create>(GetProcAddress(d3d, "D3D11CreateDeviceAndSwapChain"));
    if (!create)
        return false;
    auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = instance;
    cls.lpszClassName = L"EndfieldMap.DXGI.Probe";
    RegisterClassW(&cls);
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 16, 16, nullptr, nullptr,
                                  instance, nullptr);
    if (!window)
        return false;
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 2;
    desc.BufferDesc.Width = 16;
    desc.BufferDesc.Height = 16;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = window;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap;
    D3D_FEATURE_LEVEL level;
    auto result = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc,
                         &swap, &device, &level, &context);
    bool ok = false;
    if (SUCCEEDED(result)) {
        auto table = *reinterpret_cast<void ***>(swap.Get());
        ok = hook(table[8], reinterpret_cast<void *>(&present), &original_present) &&
             hook(table[13], reinterpret_cast<void *>(&resize), &original_resize);
        ComPtr<IDXGISwapChain1> s1;
        if (SUCCEEDED(swap.As(&s1))) {
            auto v = *reinterpret_cast<void ***>(s1.Get());
            ok = hook(v[22], reinterpret_cast<void *>(&present1), &original_present1) && ok;
        }
        ComPtr<IDXGISwapChain3> s3;
        if (SUCCEEDED(swap.As(&s3))) {
            auto v = *reinterpret_cast<void ***>(s3.Get());
            ok = hook(v[38], reinterpret_cast<void *>(&color_space), &original_color) && ok;
        }
    }
    swap.Reset();
    context.Reset();
    device.Reset();
    DestroyWindow(window);
    UnregisterClassW(cls.lpszClassName, instance);
    return ok;
}
} // namespace endfield_map::presentation
