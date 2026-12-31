#pragma once
#include "platform.hpp"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace luma {
// Only downsample the presentation surface. Neither the stream, the
// prediction history nor 1:1 mode ever receives the filtered pixels.
class DesktopScale {
    using Vec = std::array<float, 4>;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> horizontal, vertical;
    ComPtr<ID3D11SamplerState> linear;
    ComPtr<ID3D11ShaderResourceView> frameView, columns, rows, intermediate;
    ComPtr<ID3D11RenderTargetView> scratch, scaled;
    ComPtr<ID3D11Texture2D> frame, result;
    ComPtr<ID3D11RasterizerState> clip;
    bool failed = false;
    Size input{}, output{};
    bool compile(ID3D11Device* gpu) {
        // The compiler is optional and loaded from the system directory.
        // The only source compiled is this fixed, in-process shader.
        static constexpr char vsSource[] = R"(
float4 main(uint id : SV_VertexID) : SV_Position {
    float2 p=float2((id << 1) & 2, id & 2);
    return float4(p * float2(2,-2) + float2(-1,1),0,1);
})";
        static constexpr char psSource[] = R"(
Texture2D<float4> frame : register(t0);
Texture2D<float4> table : register(t1);
SamplerState linearClamp : register(s0);
float4 alongX(float4 p : SV_Position) : SV_Target {
    float2 info = table.Load(int3(0,0,0)).xy;
    float y = p.y * info.x;
    float3 sum = 0;
    for (int i=1; i<=int(info.y); ++i) {
        float4 s = table.Load(int3(int(p.x),i,0));
        sum += frame.SampleLevel(linearClamp,float2(s.x,y),0).rgb*s.y;
        sum += frame.SampleLevel(linearClamp,float2(s.z,y),0).rgb*s.w;
    }
    return float4(sum,1);
}
float4 alongY(float4 p : SV_Position) : SV_Target {
    float2 info = table.Load(int3(0,0,0)).xy;
    float x = p.x * info.x;
    float3 sum = 0;
    for (int i=1; i<=int(info.y); ++i) {
        float4 s = table.Load(int3(int(p.y),i,0));
        sum += frame.SampleLevel(linearClamp,float2(x,s.x),0).rgb*s.y;
        sum += frame.SampleLevel(linearClamp,float2(x,s.z),0).rgb*s.w;
    }
    return float4(saturate(sum),1);
})";
        HMODULE dll = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll)
            return false;
        bool ok = false;
        if (auto run = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll, "D3DCompile"))) {
            auto create = [&](const char* entry, ComPtr<ID3D11PixelShader>& out) {
                ComPtr<ID3DBlob> code;
                return SUCCEEDED(run(psSource, sizeof(psSource) - 1, nullptr, nullptr, nullptr, entry,
                                     "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr)) &&
                       SUCCEEDED(gpu->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                                                        nullptr, out.ReleaseAndGetAddressOf()));
            };
            ComPtr<ID3DBlob> a;
            ok = SUCCEEDED(run(vsSource, sizeof(vsSource) - 1, nullptr, nullptr, nullptr, "main", "vs_4_0",
                               D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &a, nullptr)) &&
                 SUCCEEDED(gpu->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr,
                                                   vertex.ReleaseAndGetAddressOf())) &&
                 create("alongX", horizontal) && create("alongY", vertical);
        }
        FreeLibrary(dll);
        return ok;
    }
    // Lanczos-3 is separable. Combine only adjacent, same-sign weights so
    // that linear filtering reconstructs their exact weighted sum. Missing
    // neighbours at either edge are supplied by the clamp sampler.
    static bool axis(ID3D11Device* gpu, unsigned src, unsigned dst, unsigned other,
                     ComPtr<ID3D11ShaderResourceView>& out) {
        constexpr double pi = 3.141592653589793;
        const double step = double(src) / dst;
        auto sinc = [](double x) { return std::abs(x) < 1e-9 ? 1. : std::sin(x) / x; };
        auto kernel = [&](double offset) {
            double phase = pi * offset / step;
            return sinc(phase) * sinc(phase / 3.);
        };
        // One header, two (sample centre, weight) pairs per float4. At
        // most ceil(6 * step) + 1 individual texels fall in the footprint.
        std::vector<Vec> table(dst * (2 + unsigned(std::ceil(3 * step))));
        unsigned height = 1;
        for (unsigned x = 0; x < dst; ++x) {
            const double centre = (x + .5) * step - .5;
            const int end = int(std::floor(centre + 3 * step));
            unsigned samples = 0;
            double total = 0;
            for (int p = int(std::ceil(centre - 3 * step)); p <= end; ++p) {
                double a = kernel(p - centre);
                if (std::abs(a) < 1e-12)
                    continue;
                double b = p < end ? kernel(p + 1 - centre) : 0;
                if (a * b <= 0)
                    b = 0;
                auto& pair = table[(1 + samples / 2) * dst + x];
                unsigned offset = 2 * (samples % 2);
                pair[offset] = float((p + .5 + b / (a + b)) / src);
                pair[offset + 1] = float(a + b);
                total += a + b;
                ++samples;
                if (b)
                    ++p;
            }
            unsigned n = (samples + 1) / 2;
            height = std::max(height, 1 + n);
            for (unsigned i = 1; i <= n; ++i) {
                auto& pair = table[i * dst + x];
                pair[1] /= float(total);
                pair[3] /= float(total);
            }
        }
        table[0] = {1.f / other, float(height - 1), 0, 0};
        D3D11_TEXTURE2D_DESC d{};
        d.Width = dst;
        d.Height = height;
        d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        d.SampleDesc.Count = d.ArraySize = d.MipLevels = 1;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        d.Usage = D3D11_USAGE_IMMUTABLE;
        D3D11_SUBRESOURCE_DATA data{table.data(), UINT(dst * sizeof(Vec)), 0};
        ComPtr<ID3D11Texture2D> texture;
        return SUCCEEDED(gpu->CreateTexture2D(&d, &data, &texture)) &&
               SUCCEEDED(gpu->CreateShaderResourceView(texture.Get(), nullptr, out.ReleaseAndGetAddressOf()));
    }
    bool init(ID3D11Device* gpu, Size src, Size dst) {
        if (!vertical) {
            D3D11_SAMPLER_DESC params{};
            params.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            params.AddressU = params.AddressV = params.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            params.ComparisonFunc = D3D11_COMPARISON_NEVER;
            params.MaxAnisotropy = 1;
            if (FAILED(gpu->CreateSamplerState(&params, &linear)) || !compile(gpu))
                return false;
        }
        if (!frame || src.w != input.w || src.h != input.h) {
            D3D11_TEXTURE2D_DESC d{};
            d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            d.SampleDesc.Count = d.ArraySize = d.MipLevels = 1;
            d.Width = src.w;
            d.Height = src.h;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            if (FAILED(gpu->CreateTexture2D(&d, nullptr, frame.ReleaseAndGetAddressOf())) ||
                FAILED(
                    gpu->CreateShaderResourceView(frame.Get(), nullptr, frameView.ReleaseAndGetAddressOf())))
                return false;
        }
        D3D11_TEXTURE2D_DESC d{};
        // Preserve signed overshoot between passes. Clamping the first
        // pass to UNORM would darken thin letters on a dark background.
        d.Width = dst.w;
        d.Height = src.h;
        d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.SampleDesc.Count = d.ArraySize = d.MipLevels = 1;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> texture;
        if (!axis(gpu, src.w, dst.w, src.h, columns) || !axis(gpu, src.h, dst.h, dst.w, rows) ||
            FAILED(gpu->CreateTexture2D(&d, nullptr, &texture)) ||
            FAILED(gpu->CreateRenderTargetView(texture.Get(), nullptr, scratch.ReleaseAndGetAddressOf())) ||
            FAILED(
                gpu->CreateShaderResourceView(texture.Get(), nullptr, intermediate.ReleaseAndGetAddressOf())))
            return false;
        D3D11_RASTERIZER_DESC rs{};
        rs.CullMode = D3D11_CULL_NONE;
        rs.FillMode = D3D11_FILL_SOLID;
        rs.ScissorEnable = rs.DepthClipEnable = TRUE;
        d.Height = dst.h;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        if ((!clip && FAILED(gpu->CreateRasterizerState(&rs, &clip))) ||
            FAILED(gpu->CreateTexture2D(&d, nullptr, result.ReleaseAndGetAddressOf())) ||
            FAILED(gpu->CreateRenderTargetView(result.Get(), nullptr, scaled.ReleaseAndGetAddressOf())))
            return false;
        input = src;
        output = dst;
        return true;
    }

  public:
    void release() {
        frameView.Reset();
        columns.Reset();
        rows.Reset();
        intermediate.Reset();
        scratch.Reset();
        scaled.Reset();
        result.Reset();
        frame.Reset();
        input = output = {};
    }
    void disable() {
        release();
        failed = true;
    }
    bool supports(ID3D11Device* gpu, Size src, Size dst) const {
        return !failed && gpu && gpu->GetFeatureLevel() >= D3D_FEATURE_LEVEL_10_0 && dst.w && dst.h &&
               src.w && src.h && src.w <= 4096 && src.h <= 4096 && dst.w <= src.w && dst.h <= src.h &&
               src.w <= 8 * dst.w && src.h <= 8 * dst.h;
    }
    bool prepare(ID3D11Device* gpu, Size src, Size dst) {
        if (!supports(gpu, src, dst))
            return false;
        if (input.w == src.w && input.h == src.h && output.w == dst.w && output.h == dst.h)
            return true;
        if (init(gpu, src, dst))
            return true;
        release();
        failed = true;
        return false;
    }
    ID3D11Texture2D* source() const { return frame.Get(); }
    bool draw(ID3D11Device*, ID3D11DeviceContext* c, ID3D11Texture2D* target,
              const D3D11_BOX* dirty = nullptr) {
        if (!frame || !target || !result)
            return false;
        if (dirty && dirty->right == 0) {
            c->CopyResource(target, result.Get());
            return true;
        }
        // The horizontal pass touches exactly the changed source rows.
        // Expand each scaled axis by the filter radius and a rounding guard.
        D3D11_RECT area{};
        if (dirty) {
            area.left = std::max(0, int(dirty->left * output.w / input.w) - 4);
            area.right = std::min(output.w, dirty->right * output.w / input.w + 5);
            area.top = dirty->top;
            area.bottom = dirty->bottom;
            c->RSSetState(clip.Get());
            c->RSSetScissorRects(1, &area);
        }
        auto pass = [&](unsigned h, ID3D11RenderTargetView* rtv, ID3D11PixelShader* ps,
                        ID3D11ShaderResourceView* image, ID3D11ShaderResourceView* weights) {
            D3D11_VIEWPORT vp{0, 0, float(output.w), float(h), 0, 1};
            ID3D11ShaderResourceView* views[]{image, weights};
            c->RSSetViewports(1, &vp);
            c->OMSetRenderTargets(1, &rtv, nullptr);
            c->PSSetShader(ps, nullptr, 0);
            c->PSSetShaderResources(0, 2, views);
            c->Draw(3, 0);
        };
        c->IASetInputLayout(nullptr);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vertex.Get(), nullptr, 0);
        c->PSSetSamplers(0, 1, linear.GetAddressOf());
        pass(input.h, scratch.Get(), horizontal.Get(), frameView.Get(), columns.Get());
        if (dirty) {
            area.top = std::max(0, int(dirty->top * output.h / input.h) - 4);
            area.bottom = std::min(output.h, dirty->bottom * output.h / input.h + 5);
            c->RSSetScissorRects(1, &area);
        }
        pass(output.h, scaled.Get(), vertical.Get(), intermediate.Get(), rows.Get());
        if (dirty)
            c->RSSetState(nullptr);
        // The video processor must be free to write the next picture.
        // DXGI also requires all backbuffer views released before a resize.
        ID3D11ShaderResourceView* views[2]{};
        c->PSSetShaderResources(0, 2, views);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        // Flip-discard buffers never retain the previous picture.
        c->CopyResource(target, result.Get());
        return true;
    }
};
} // namespace luma
