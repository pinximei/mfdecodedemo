#include "D3D11Renderer.h"
#include "MFDecoder.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>

#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "d3dcompiler")
#pragma comment(lib, "d2d1")
#pragma comment(lib, "dwrite")

namespace {
const char* kVS = R"(
struct VSIn  { float2 pos : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VSOut main(VSIn v) {
    VSOut o;
    o.pos = float4(v.pos, 0.0, 1.0);
    o.uv  = v.uv;
    return o;
}
)";
const char* kPS = R"(
Texture2D<float>  texY  : register(t0);
Texture2D<float2> texUV : register(t1);
SamplerState samp : register(s0);

float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
    float  Y  = texY.Sample(samp, uv).r;
    float2 UV = texUV.Sample(samp, uv).rg;
    float u = UV.x - 0.5;
    float v = UV.y - 0.5;
    Y = 1.164 * (Y - 0.0625);
    float r = saturate(Y + 1.596 * v);
    float g = saturate(Y - 0.391 * u - 0.813 * v);
    float b = saturate(Y + 2.018 * u);
    return float4(r, g, b, 1.0);
}
)";

struct V { float x, y, u, v; };
}

D3D11Renderer::D3D11Renderer() {}
D3D11Renderer::~D3D11Renderer() {}

HRESULT D3D11Renderer::Init(HWND hwnd) {
    m_hwnd = hwnd;
    HR_RETURN(CreateDeviceAndSwapchain(hwnd));
    HR_RETURN(CreateShaders());
    HR_RETURN(CreateD2D());
    HR_RETURN(EnsureBackbufferRTV());
    return S_OK;
}

HRESULT D3D11Renderer::CreateDeviceAndSwapchain(HWND hwnd) {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                    fls, _countof(fls), D3D11_SDK_VERSION,
                                    &m_device, &got, &m_ctx);
    if (FAILED(hr)) {
        flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HR_RETURN(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                    fls, _countof(fls), D3D11_SDK_VERSION,
                                    &m_device, &got, &m_ctx));
    }

    ComPtr<IDXGIDevice> dxgiDev;
    HR_RETURN(m_device.As(&dxgiDev));
    ComPtr<IDXGIAdapter> adapter;
    HR_RETURN(dxgiDev->GetAdapter(&adapter));
    ComPtr<IDXGIFactory2> factory;
    HR_RETURN(adapter->GetParent(IID_PPV_ARGS(&factory)));

    RECT rc; GetClientRect(hwnd, &rc);
    m_width = (std::max<LONG>)(rc.right - rc.left, 1);
    m_height = (std::max<LONG>)(rc.bottom - rc.top, 1);

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = m_width;
    sd.Height = m_height;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    HRESULT hr2 = factory->CreateSwapChainForHwnd(m_device.Get(), hwnd, &sd, nullptr, nullptr, &m_swap);
    if (FAILED(hr2)) {
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        sd.BufferCount = 1;
        HR_RETURN(factory->CreateSwapChainForHwnd(m_device.Get(), hwnd, &sd, nullptr, nullptr, &m_swap));
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    return S_OK;
}

HRESULT D3D11Renderer::CreateShaders() {
    ComPtr<ID3DBlob> vsBlob, psBlob, err;
    HRESULT hr = D3DCompile(kVS, strlen(kVS), "vs", nullptr, nullptr, "main", "vs_4_0",
                            0, 0, &vsBlob, &err);
    if (FAILED(hr)) {
        if (err) OutputDebugStringA((const char*)err->GetBufferPointer());
        return hr;
    }
    err.Reset();
    hr = D3DCompile(kPS, strlen(kPS), "ps", nullptr, nullptr, "main", "ps_4_0",
                    0, 0, &psBlob, &err);
    if (FAILED(hr)) {
        if (err) OutputDebugStringA((const char*)err->GetBufferPointer());
        return hr;
    }
    HR_RETURN(m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs));
    HR_RETURN(m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps));

    D3D11_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    HR_RETURN(m_device->CreateInputLayout(el, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_layout));

    V verts[6] = {
        { -1.f, -1.f, 0.f, 1.f },
        { -1.f,  1.f, 0.f, 0.f },
        {  1.f,  1.f, 1.f, 0.f },
        { -1.f, -1.f, 0.f, 1.f },
        {  1.f,  1.f, 1.f, 0.f },
        {  1.f, -1.f, 1.f, 1.f },
    };
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(verts);
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA srd{}; srd.pSysMem = verts;
    HR_RETURN(m_device->CreateBuffer(&bd, &srd, &m_vbo));

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    HR_RETURN(m_device->CreateSamplerState(&sd, &m_sampler));

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    HR_RETURN(m_device->CreateRasterizerState(&rd, &m_raster));
    return S_OK;
}

HRESULT D3D11Renderer::CreateD2D() {
    HR_RETURN(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&m_d2dFactory)));
    ComPtr<IDXGIDevice> dxgiDev;
    HR_RETURN(m_device.As(&dxgiDev));
    HR_RETURN(m_d2dFactory->CreateDevice(dxgiDev.Get(), &m_d2dDevice));
    HR_RETURN(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_d2dCtx));

    HR_RETURN(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown**>(m_dwriteFactory.GetAddressOf())));
    HR_RETURN(m_dwriteFactory->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                18.0f, L"en-us", &m_textFormat));
    return S_OK;
}

HRESULT D3D11Renderer::EnsureBackbufferRTV() {
    if (!m_swap) return E_FAIL;
    m_rtv.Reset();
    m_d2dTarget.Reset();
    if (m_d2dCtx) m_d2dCtx->SetTarget(nullptr);

    ComPtr<ID3D11Texture2D> back;
    HR_RETURN(m_swap->GetBuffer(0, IID_PPV_ARGS(&back)));
    HR_RETURN(m_device->CreateRenderTargetView(back.Get(), nullptr, &m_rtv));

    ComPtr<IDXGISurface> surf;
    HR_RETURN(back.As(&surf));
    auto bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    HR_RETURN(m_d2dCtx->CreateBitmapFromDxgiSurface(surf.Get(), bp, &m_d2dTarget));
    m_d2dCtx->SetTarget(m_d2dTarget.Get());

    if (!m_brushFg) {
        HR_RETURN(m_d2dCtx->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &m_brushFg));
        HR_RETURN(m_d2dCtx->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.55f), &m_brushBg));
    }
    return S_OK;
}

void D3D11Renderer::Resize(UINT w, UINT h) {
    std::lock_guard<std::mutex> lk(m_mutex);
    if (!m_swap || w == 0 || h == 0) return;
    if (w == m_width && h == m_height) return;
    m_width = w; m_height = h;
    m_rtv.Reset();
    m_d2dTarget.Reset();
    if (m_d2dCtx) m_d2dCtx->SetTarget(nullptr);
    HR_LOG(m_swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0), "ResizeBuffers");
    HR_LOG(EnsureBackbufferRTV(), "EnsureBackbufferRTV after resize");
    DLOG(L"[Renderer] Resize done %ux%u", w, h);
}

HRESULT D3D11Renderer::EnsureCpuTexture(UINT w, UINT h) {
    if (m_cpuTex && w == m_cpuW && h == m_cpuH) return S_OK;
    m_cpuTex.Reset();
    m_cpuTexY.Reset();
    m_cpuTexUV.Reset();
    m_cpuSrvY.Reset();
    m_cpuSrvUV.Reset();
    m_cpuW = w; m_cpuH = h;

    // 软解路径：用两张普通的 R8 / R8G8 default 纹理（更兼容、避免驱动对 NV12+SRV+DYNAMIC 的限制）
    D3D11_TEXTURE2D_DESC dy{};
    dy.Width = w; dy.Height = h;
    dy.MipLevels = 1; dy.ArraySize = 1;
    dy.Format = DXGI_FORMAT_R8_UNORM;
    dy.SampleDesc.Count = 1;
    dy.Usage = D3D11_USAGE_DEFAULT;
    dy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    HR_RETURN(m_device->CreateTexture2D(&dy, nullptr, &m_cpuTexY));
    HR_RETURN(m_device->CreateShaderResourceView(m_cpuTexY.Get(), nullptr, &m_cpuSrvY));

    D3D11_TEXTURE2D_DESC duv{};
    duv.Width = w / 2; duv.Height = h / 2;
    duv.MipLevels = 1; duv.ArraySize = 1;
    duv.Format = DXGI_FORMAT_R8G8_UNORM;
    duv.SampleDesc.Count = 1;
    duv.Usage = D3D11_USAGE_DEFAULT;
    duv.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    HR_RETURN(m_device->CreateTexture2D(&duv, nullptr, &m_cpuTexUV));
    HR_RETURN(m_device->CreateShaderResourceView(m_cpuTexUV.Get(), nullptr, &m_cpuSrvUV));
    return S_OK;
}

HRESULT D3D11Renderer::UploadNV12FromCpu(const DecodedFrame& f) {
    if (f.cpuPlane.empty() || f.width == 0 || f.height == 0) return E_INVALIDARG;
    HR_RETURN(EnsureCpuTexture(f.width, f.height));
    UINT srcStride = f.stride ? f.stride : f.width;
    const BYTE* y = f.cpuPlane.data();
    const BYTE* uv = y + (size_t)srcStride * f.height;

    // Y 平面
    m_ctx->UpdateSubresource(m_cpuTexY.Get(), 0, nullptr, y, srcStride, srcStride * f.height);
    // UV 平面：宽度按字节数 = f.width（因为 NV12 是交错 UV 字节对，row 跨度 = stride）
    m_ctx->UpdateSubresource(m_cpuTexUV.Get(), 0, nullptr, uv, srcStride, srcStride * (f.height / 2));

    m_lastSrvY = m_cpuSrvY;
    m_lastSrvUV = m_cpuSrvUV;
    return S_OK;
}

HRESULT D3D11Renderer::EnsureSrvForFrame(const DecodedFrame& f) {
    if (!f.texture) return E_INVALIDARG;
    D3D11_TEXTURE2D_DESC desc{};
    f.texture->GetDesc(&desc);

    if (!(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) || desc.ArraySize > 1) {
        if (!m_hwFallbackTex[0] || m_hwFallbackW != desc.Width || m_hwFallbackH != desc.Height) {
            for (UINT i = 0; i < kHwFallbackRing; ++i) {
                m_hwFallbackTex[i].Reset();
                m_hwFallbackSrvY[i].Reset();
                m_hwFallbackSrvUV[i].Reset();

                D3D11_TEXTURE2D_DESC d2 = desc;
                d2.ArraySize = 1;
                d2.MipLevels = 1;
                d2.Usage = D3D11_USAGE_DEFAULT;
                d2.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                d2.CPUAccessFlags = 0;
                d2.MiscFlags = 0;
                HR_RETURN(m_device->CreateTexture2D(&d2, nullptr, &m_hwFallbackTex[i]));

                D3D11_SHADER_RESOURCE_VIEW_DESC sy{};
                sy.Format = DXGI_FORMAT_R8_UNORM;
                sy.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                sy.Texture2D.MipLevels = 1;
                HR_RETURN(m_device->CreateShaderResourceView(m_hwFallbackTex[i].Get(), &sy, &m_hwFallbackSrvY[i]));

                D3D11_SHADER_RESOURCE_VIEW_DESC suv{};
                suv.Format = DXGI_FORMAT_R8G8_UNORM;
                suv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                suv.Texture2D.MipLevels = 1;
                HR_RETURN(m_device->CreateShaderResourceView(m_hwFallbackTex[i].Get(), &suv, &m_hwFallbackSrvUV[i]));
            }
            m_hwFallbackW = desc.Width; m_hwFallbackH = desc.Height;
            m_hwFallbackIdx = 0;
            DLOG(L"[Renderer] hw-fallback NV12 ring created %ux%u x%u (orig fmt=%d arr=%u bind=0x%X)",
                 desc.Width, desc.Height, kHwFallbackRing, desc.Format, desc.ArraySize, desc.BindFlags);
        }

        UINT slot = m_hwFallbackIdx;
        m_hwFallbackIdx = (m_hwFallbackIdx + 1) % kHwFallbackRing;

        D3D11_BOX box{};
        box.left = 0; box.right = desc.Width;
        box.top = 0; box.bottom = desc.Height;
        box.front = 0; box.back = 1;
        m_ctx->CopySubresourceRegion(m_hwFallbackTex[slot].Get(), 0, 0, 0, 0,
                                     f.texture.Get(), f.subresourceIndex, &box);
        m_lastSrvY = m_hwFallbackSrvY[slot];
        m_lastSrvUV = m_hwFallbackSrvUV[slot];
        return S_OK;
    }

    ComPtr<ID3D11ShaderResourceView> srvY, srvUV;
    D3D11_SHADER_RESOURCE_VIEW_DESC sy{};
    sy.Format = DXGI_FORMAT_R8_UNORM;
    sy.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sy.Texture2D.MipLevels = 1;
    HR_RETURN(m_device->CreateShaderResourceView(f.texture.Get(), &sy, &srvY));

    D3D11_SHADER_RESOURCE_VIEW_DESC suv{};
    suv.Format = DXGI_FORMAT_R8G8_UNORM;
    suv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    suv.Texture2D.MipLevels = 1;
    HR_RETURN(m_device->CreateShaderResourceView(f.texture.Get(), &suv, &srvUV));

    m_lastSrvY = srvY;
    m_lastSrvUV = srvUV;
    return S_OK;
}

void D3D11Renderer::DrawText2D(const std::wstring& l1, const std::wstring& l2) {
    if (!m_d2dCtx || !m_d2dTarget) return;
    m_d2dCtx->BeginDraw();
    D2D1_RECT_F bgRect = D2D1::RectF(8.f, 8.f, 380.f, 64.f);
    m_d2dCtx->FillRectangle(bgRect, m_brushBg.Get());
    if (!l1.empty()) {
        D2D1_RECT_F r1 = D2D1::RectF(16.f, 10.f, 380.f, 32.f);
        m_d2dCtx->DrawTextW(l1.c_str(), (UINT32)l1.size(), m_textFormat.Get(), r1, m_brushFg.Get());
    }
    if (!l2.empty()) {
        D2D1_RECT_F r2 = D2D1::RectF(16.f, 32.f, 380.f, 60.f);
        m_d2dCtx->DrawTextW(l2.c_str(), (UINT32)l2.size(), m_textFormat.Get(), r2, m_brushFg.Get());
    }
    m_d2dCtx->EndDraw();
}

HRESULT D3D11Renderer::Render(const DecodedFrame& frame, const std::wstring& l1, const std::wstring& l2) {
    std::lock_guard<std::mutex> lk(m_mutex);
    if (!m_rtv) return E_FAIL;
    float clear[4] = { 0.05f, 0.05f, 0.07f, 1.f };
    m_ctx->ClearRenderTargetView(m_rtv.Get(), clear);
    m_ctx->OMSetRenderTargets(1, m_rtv.GetAddressOf(), nullptr);

    D3D11_VIEWPORT vp{};
    float windowAspect = (float)m_width / (std::max<UINT>)(m_height, 1u);
    float frameAspect = frame.width && frame.height
                            ? (float)frame.width / (float)frame.height
                            : windowAspect;
    if (frameAspect > windowAspect) {
        vp.Width = (float)m_width;
        vp.Height = m_width / frameAspect;
        vp.TopLeftX = 0;
        vp.TopLeftY = (m_height - vp.Height) * 0.5f;
    } else {
        vp.Height = (float)m_height;
        vp.Width = m_height * frameAspect;
        vp.TopLeftY = 0;
        vp.TopLeftX = (m_width - vp.Width) * 0.5f;
    }
    vp.MaxDepth = 1.f;
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->RSSetState(m_raster.Get());

    if (frame.isHardware && frame.texture) {
        HR_RETURN(EnsureSrvForFrame(frame));
    } else {
        HR_RETURN(UploadNV12FromCpu(frame));
    }

    UINT stride = sizeof(V), offset = 0;
    m_ctx->IASetInputLayout(m_layout.Get());
    m_ctx->IASetVertexBuffers(0, 1, m_vbo.GetAddressOf(), &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    m_ctx->PSSetShader(m_ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = { m_lastSrvY.Get(), m_lastSrvUV.Get() };
    m_ctx->PSSetShaderResources(0, 2, srvs);
    m_ctx->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
    m_ctx->Draw(6, 0);

    ID3D11ShaderResourceView* nulls[2] = { nullptr, nullptr };
    m_ctx->PSSetShaderResources(0, 2, nulls);

    DrawText2D(l1, l2);

    HRESULT pr = m_swap->Present(1, 0);
    if (pr == DXGI_ERROR_DEVICE_REMOVED || pr == DXGI_ERROR_DEVICE_RESET) {
        OutputDebugStringW(L"[Render] device removed/reset\n");
    }
    return pr;
}

HRESULT D3D11Renderer::RenderEmpty(const std::wstring& tip) {
    std::lock_guard<std::mutex> lk(m_mutex);
    if (!m_rtv) return E_FAIL;
    float clear[4] = { 0.07f, 0.07f, 0.09f, 1.f };
    m_ctx->ClearRenderTargetView(m_rtv.Get(), clear);
    m_ctx->OMSetRenderTargets(1, m_rtv.GetAddressOf(), nullptr);
    DrawText2D(tip, L"");
    return m_swap->Present(1, 0);
}
