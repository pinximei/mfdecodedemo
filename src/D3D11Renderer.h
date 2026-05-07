#pragma once

#include "Common.h"
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <mutex>

struct DecodedFrame;

class D3D11Renderer {
public:
    D3D11Renderer();
    ~D3D11Renderer();

    HRESULT Init(HWND hwnd);
    void    Resize(UINT w, UINT h);

    // Render one decoded frame and an optional 2-line overlay (e.g. FPS info).
    HRESULT Render(const DecodedFrame& frame, const std::wstring& line1, const std::wstring& line2);

    // Render a blank screen with a single tip string (no decoded frame yet).
    HRESULT RenderEmpty(const std::wstring& tip);

    ID3D11Device* Device() const { return m_device.Get(); }

private:
    HRESULT CreateDeviceAndSwapchain(HWND hwnd);
    HRESULT CreateShaders();
    HRESULT CreateD2D();
    HRESULT EnsureBackbufferRTV();
    HRESULT EnsureCpuTexture(UINT w, UINT h);
    HRESULT UploadNV12FromCpu(const DecodedFrame& f);
    HRESULT EnsureSrvForFrame(const DecodedFrame& f);
    void    DrawText2D(const std::wstring& l1, const std::wstring& l2);

    HWND m_hwnd = nullptr;
    UINT m_width = 0;
    UINT m_height = 0;

    ComPtr<ID3D11Device>          m_device;
    ComPtr<ID3D11DeviceContext>   m_ctx;
    ComPtr<IDXGISwapChain1>       m_swap;
    ComPtr<ID3D11RenderTargetView> m_rtv;

    // Shader pipeline (NV12 -> RGB).
    ComPtr<ID3D11VertexShader>    m_vs;
    ComPtr<ID3D11PixelShader>     m_ps;
    ComPtr<ID3D11InputLayout>     m_layout;
    ComPtr<ID3D11Buffer>          m_vbo;
    ComPtr<ID3D11SamplerState>    m_sampler;
    ComPtr<ID3D11RasterizerState> m_raster;

    // Software path: two plain R8 / R8G8 textures.
    ComPtr<ID3D11Texture2D>           m_cpuTexY;
    ComPtr<ID3D11Texture2D>           m_cpuTexUV;
    ComPtr<ID3D11ShaderResourceView>  m_cpuSrvY;
    ComPtr<ID3D11ShaderResourceView>  m_cpuSrvUV;
    UINT m_cpuW = 0;
    UINT m_cpuH = 0;

    // Hardware fallback path: ring of NV12 textures so GPU 命令队列里的"上一帧 Draw"
    // 不会被"当前帧 Copy"覆盖（避免帧序错乱）。环大小 > swapchain back buffer count。
    static constexpr UINT kHwFallbackRing = 3;
    ComPtr<ID3D11Texture2D>           m_hwFallbackTex[kHwFallbackRing];
    ComPtr<ID3D11ShaderResourceView>  m_hwFallbackSrvY[kHwFallbackRing];
    ComPtr<ID3D11ShaderResourceView>  m_hwFallbackSrvUV[kHwFallbackRing];
    UINT m_hwFallbackW = 0;
    UINT m_hwFallbackH = 0;
    UINT m_hwFallbackIdx = 0;
    // Backwards-compat alias kept for any leftover m_cpuTex reference (safe: never used elsewhere).
    ComPtr<ID3D11Texture2D>           m_cpuTex;

    ComPtr<ID3D11ShaderResourceView>  m_lastSrvY;
    ComPtr<ID3D11ShaderResourceView>  m_lastSrvUV;

    // D2D / DirectWrite for FPS overlay.
    ComPtr<ID2D1Factory1>    m_d2dFactory;
    ComPtr<ID2D1Device>      m_d2dDevice;
    ComPtr<ID2D1DeviceContext> m_d2dCtx;
    ComPtr<ID2D1Bitmap1>     m_d2dTarget;
    ComPtr<IDWriteFactory>   m_dwriteFactory;
    ComPtr<IDWriteTextFormat> m_textFormat;
    ComPtr<ID2D1SolidColorBrush> m_brushFg;
    ComPtr<ID2D1SolidColorBrush> m_brushBg;

    std::mutex m_mutex; // 序列化 Render / Resize / RenderEmpty
};
