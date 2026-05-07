#pragma once

#include "Common.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <d3d11.h>
#include <functional>

struct DecodedFrame {
    ComPtr<ID3D11Texture2D> texture;   // NV12, 当硬解时使用
    UINT subresourceIndex = 0;
    LONGLONG ptsHns = 0;               // 100ns
    UINT width = 0;
    UINT height = 0;
    bool isHardware = false;

    // 硬解关键：必须保住 sample/buffer 引用，否则 MF 解码池会复用 slice，
    // 导致渲染时读到的是后续帧的数据（视觉上是"两帧交替"或顺序错乱）
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buffer;

    // 软解时 NV12 的 CPU 数据
    std::vector<BYTE> cpuPlane;        // 连续 NV12: Y 平面 + UV 交错
    UINT stride = 0;
};

struct AudioFrame {
    std::vector<BYTE> pcm;
    LONGLONG ptsHns = 0;
    UINT sampleRate = 0;
    UINT channels = 0;
    UINT bitsPerSample = 0;
};

class MFDecoder {
public:
    MFDecoder();
    ~MFDecoder();

    // dxDevice: 用于硬解的 D3D11 设备（必须以 BGRA + VideoSupport 标志创建），可为 nullptr 走软解
    HRESULT Open(const std::wstring& path, ID3D11Device* dxDevice);
    void Close();

    // 读取一帧视频（阻塞），eos 标志由返回 nullptr + outEos=true 表达
    bool ReadVideoFrame(DecodedFrame& out, bool& outEos);
    // 读取一帧音频（阻塞）
    bool ReadAudioFrame(AudioFrame& out, bool& outEos);

    bool IsHardware() const { return m_hardware; }
    bool HasVideo() const { return m_videoStreamIndex != (DWORD)-1; }
    bool HasAudio() const { return m_audioStreamIndex != (DWORD)-1; }
    UINT VideoWidth() const { return m_width; }
    UINT VideoHeight() const { return m_height; }
    UINT AudioSampleRate() const { return m_audioSampleRate; }
    UINT AudioChannels() const { return m_audioChannels; }
    UINT AudioBitsPerSample() const { return m_audioBitsPerSample; }
    double FrameRate() const { return m_fps; }

private:
    HRESULT Configure(ID3D11Device* dxDevice, bool tryHardware);
    HRESULT ConfigureVideo();
    HRESULT ConfigureAudio();

    ComPtr<IMFSourceReader> m_reader;
    ComPtr<IMFDXGIDeviceManager> m_devMgr;
    UINT m_resetToken = 0;

    DWORD m_videoStreamIndex = (DWORD)-1;
    DWORD m_audioStreamIndex = (DWORD)-1;

    UINT m_width = 0;
    UINT m_height = 0;
    double m_fps = 0.0;
    bool m_hardware = false;
    bool m_hardwareVerified = false;
    LONG m_defaultStride = 0;

    UINT m_audioSampleRate = 0;
    UINT m_audioChannels = 0;
    UINT m_audioBitsPerSample = 0;

    std::wstring m_path;
};
