#include "MFDecoder.h"
#include <mferror.h>
#include <vector>
#include <algorithm>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mf.lib")

namespace {

HRESULT CreateMediaTypeVideoNV12(IMFMediaType** out) {
    ComPtr<IMFMediaType> mt;
    HR_RETURN(MFCreateMediaType(&mt));
    HR_RETURN(mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    HR_RETURN(mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    *out = mt.Detach();
    return S_OK;
}

HRESULT CreateMediaTypeAudioPCM(IMFMediaType** out) {
    ComPtr<IMFMediaType> mt;
    HR_RETURN(MFCreateMediaType(&mt));
    HR_RETURN(mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio));
    HR_RETURN(mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM));
    HR_RETURN(mt->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16));
    *out = mt.Detach();
    return S_OK;
}

} // namespace

MFDecoder::MFDecoder() {
    static std::atomic<int> initCount{0};
    if (initCount.fetch_add(1) == 0) {
        MFStartup(MF_VERSION);
    }
}

MFDecoder::~MFDecoder() {
    Close();
}

void MFDecoder::Close() {
    m_reader.Reset();
    m_devMgr.Reset();
    m_videoStreamIndex = (DWORD)-1;
    m_audioStreamIndex = (DWORD)-1;
    m_width = m_height = 0;
    m_fps = 0.0;
    m_hardware = false;
    m_hardwareVerified = false;
    m_defaultStride = 0;
    m_audioSampleRate = m_audioChannels = m_audioBitsPerSample = 0;
}

HRESULT MFDecoder::Open(const std::wstring& path, ID3D11Device* dxDevice) {
    Close();
    m_path = path;
    DLOG(L"[MFDecoder] Open path=%s dxDevice=%p", path.c_str(), dxDevice);

    HRESULT hr = Configure(dxDevice, dxDevice != nullptr);
    if (FAILED(hr) && dxDevice != nullptr) {
        DLOG(L"[MFDecoder] hw configure failed 0x%08X, falling back to software", hr);
        Close();
        m_path = path;
        hr = Configure(nullptr, false);
    }
    if (SUCCEEDED(hr)) {
        DLOG(L"[MFDecoder] opened: %ux%u @ %.2f fps  audio=%s sr=%u ch=%u bps=%u  hwClaim=%d",
             m_width, m_height, m_fps,
             HasAudio() ? L"yes" : L"no",
             m_audioSampleRate, m_audioChannels, m_audioBitsPerSample,
             m_hardware ? 1 : 0);
    } else {
        DLOG(L"[MFDecoder] open failed 0x%08X", hr);
    }
    return hr;
}

HRESULT MFDecoder::Configure(ID3D11Device* dxDevice, bool tryHardware) {
    ComPtr<IMFAttributes> attrs;
    HR_RETURN(MFCreateAttributes(&attrs, 4));

    if (tryHardware && dxDevice) {
        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(dxDevice->QueryInterface(IID_PPV_ARGS(&mt)))) {
            mt->SetMultithreadProtected(TRUE);
        }
        HR_RETURN(MFCreateDXGIDeviceManager(&m_resetToken, &m_devMgr));
        HR_RETURN(m_devMgr->ResetDevice(dxDevice, m_resetToken));
        HR_RETURN(attrs->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, m_devMgr.Get()));
        HR_RETURN(attrs->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE));
        HR_RETURN(attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE));
        m_hardware = true;
    } else {
        HR_RETURN(attrs->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE));
        m_hardware = false;
    }

    HR_RETURN(MFCreateSourceReaderFromURL(m_path.c_str(), attrs.Get(), &m_reader));

    HR_RETURN(ConfigureVideo());
    HRESULT ah = ConfigureAudio();
    if (FAILED(ah)) {
        m_audioStreamIndex = (DWORD)-1;
        wchar_t buf[128];
        swprintf_s(buf, L"[MFDecoder] no audio (0x%08X)\n", ah);
        OutputDebugStringW(buf);
    }
    return S_OK;
}

HRESULT MFDecoder::ConfigureVideo() {
    DWORD streamIndex = 0;
    bool found = false;
    while (true) {
        ComPtr<IMFMediaType> nativeType;
        HRESULT hr = m_reader->GetNativeMediaType(streamIndex, 0, &nativeType);
        if (hr == MF_E_INVALIDSTREAMNUMBER) break;
        if (FAILED(hr)) return hr;

        GUID major{};
        nativeType->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Video) {
            m_videoStreamIndex = streamIndex;
            found = true;
            break;
        }
        streamIndex++;
    }
    if (!found) return MF_E_INVALIDSTREAMNUMBER;

    HR_RETURN(m_reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE));
    HR_RETURN(m_reader->SetStreamSelection(m_videoStreamIndex, TRUE));

    ComPtr<IMFMediaType> outType;
    HR_RETURN(CreateMediaTypeVideoNV12(&outType));
    HR_RETURN(m_reader->SetCurrentMediaType(m_videoStreamIndex, nullptr, outType.Get()));

    ComPtr<IMFMediaType> current;
    HR_RETURN(m_reader->GetCurrentMediaType(m_videoStreamIndex, &current));
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &w, &h);
    m_width = w; m_height = h;

    UINT32 num = 0, den = 0;
    if (SUCCEEDED(MFGetAttributeRatio(current.Get(), MF_MT_FRAME_RATE, &num, &den)) && den != 0) {
        m_fps = (double)num / (double)den;
    } else {
        m_fps = 30.0;
    }

    // 取 default stride。如果未设置，按 NV12 行宽 = width 退守。
    UINT32 stride32 = 0;
    if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride32))) {
        m_defaultStride = (LONG)stride32;
    } else {
        LONG s = 0;
        if (SUCCEEDED(MFGetStrideForBitmapInfoHeader(MFVideoFormat_NV12.Data1, m_width, &s))) {
            m_defaultStride = s;
        } else {
            m_defaultStride = (LONG)m_width;
        }
    }
    DLOG(L"[MFDecoder] video stream=%u  %ux%u  stride=%ld  fps=%.2f", m_videoStreamIndex, m_width, m_height, m_defaultStride, m_fps);
    return S_OK;
}

HRESULT MFDecoder::ConfigureAudio() {
    DWORD streamIndex = 0;
    bool found = false;
    while (true) {
        ComPtr<IMFMediaType> nativeType;
        HRESULT hr = m_reader->GetNativeMediaType(streamIndex, 0, &nativeType);
        if (hr == MF_E_INVALIDSTREAMNUMBER) break;
        if (FAILED(hr)) return hr;

        GUID major{};
        nativeType->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Audio) {
            m_audioStreamIndex = streamIndex;
            found = true;
            break;
        }
        streamIndex++;
    }
    if (!found) return MF_E_INVALIDSTREAMNUMBER;

    HR_RETURN(m_reader->SetStreamSelection(m_audioStreamIndex, TRUE));
    ComPtr<IMFMediaType> outType;
    HR_RETURN(CreateMediaTypeAudioPCM(&outType));
    HR_RETURN(m_reader->SetCurrentMediaType(m_audioStreamIndex, nullptr, outType.Get()));

    ComPtr<IMFMediaType> current;
    HR_RETURN(m_reader->GetCurrentMediaType(m_audioStreamIndex, &current));
    UINT32 sr = 0, ch = 0, bps = 0;
    current->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
    current->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
    current->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bps);
    m_audioSampleRate = sr;
    m_audioChannels = ch;
    m_audioBitsPerSample = bps;
    return S_OK;
}

bool MFDecoder::ReadVideoFrame(DecodedFrame& out, bool& outEos) {
    outEos = false;
    if (!m_reader || m_videoStreamIndex == (DWORD)-1) { outEos = true; return false; }

    while (true) {
        DWORD streamFlags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        HRESULT hr = m_reader->ReadSample(m_videoStreamIndex, 0, nullptr, &streamFlags, &ts, &sample);
        if (FAILED(hr)) {
            DLOG(L"[MFDecoder] ReadSample(video) failed 0x%08X", hr);
            outEos = true; return false;
        }
        if (streamFlags & MF_SOURCE_READERF_ENDOFSTREAM) { outEos = true; return false; }
        if (streamFlags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            ComPtr<IMFMediaType> current;
            if (SUCCEEDED(m_reader->GetCurrentMediaType(m_videoStreamIndex, &current))) {
                UINT32 w = 0, h = 0;
                MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &w, &h);
                m_width = w; m_height = h;
                UINT32 s32 = 0;
                if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &s32))) {
                    m_defaultStride = (LONG)s32;
                }
                DLOG(L"[MFDecoder] media type changed -> %ux%u stride=%ld", m_width, m_height, m_defaultStride);
            }
        }
        if (!sample) continue;

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf))) continue;

        out.ptsHns = ts;
        out.width = m_width;
        out.height = m_height;

        // 试硬解路径：sample buffer 是 DXGI buffer
        if (m_hardware) {
            ComPtr<IMFDXGIBuffer> dxgi;
            if (SUCCEEDED(buf.As(&dxgi))) {
                ComPtr<ID3D11Texture2D> tex;
                UINT subIdx = 0;
                if (SUCCEEDED(dxgi->GetResource(IID_PPV_ARGS(&tex)))) {
                    dxgi->GetSubresourceIndex(&subIdx);
                    out.texture = tex;
                    out.subresourceIndex = subIdx;
                    out.isHardware = true;
                    // 关键：保住 sample/buffer 引用直到帧渲染完，否则 MF 会复用 pool slice 覆盖数据
                    out.sample = sample;
                    out.buffer = buf;
                    if (!m_hardwareVerified) {
                        D3D11_TEXTURE2D_DESC d{}; tex->GetDesc(&d);
                        DLOG(L"[MFDecoder] hardware confirmed: tex %ux%u fmt=%d arr=%u sub=%u bind=0x%X usage=%d",
                             d.Width, d.Height, d.Format, d.ArraySize, subIdx, d.BindFlags, d.Usage);
                        m_hardwareVerified = true;
                    }
                    return true;
                }
            }
            // QI 失败说明 SourceReader 在用软解 decoder（或包了 software MFT）。降级。
            if (!m_hardwareVerified) {
                DLOG(L"[MFDecoder] hardware claim FALSE -> falling back to software (no IMFDXGIBuffer)");
                m_hardware = false;
                m_hardwareVerified = true;
            }
        }

        // 软解路径：拿 CPU NV12，按 stride 复制为紧排列
        out.isHardware = false;
        BYTE* p = nullptr; DWORD cur = 0, maxLen = 0;
        if (SUCCEEDED(buf->Lock(&p, &maxLen, &cur))) {
            LONG srcStride = m_defaultStride > 0 ? m_defaultStride : (LONG)m_width;
            UINT planeY = (UINT)srcStride * m_height;
            UINT planeUV = (UINT)srcStride * (m_height / 2);
            UINT total = planeY + planeUV;
            // 紧排列输出 stride = width
            out.stride = m_width;
            out.cpuPlane.resize((size_t)m_width * m_height * 3 / 2);
            BYTE* dst = out.cpuPlane.data();
            if (cur >= total) {
                for (UINT y = 0; y < m_height; ++y) {
                    memcpy(dst + (size_t)y * m_width, p + (size_t)y * srcStride, m_width);
                }
                BYTE* dstUV = dst + (size_t)m_width * m_height;
                BYTE* srcUV = p + (size_t)srcStride * m_height;
                for (UINT y = 0; y < m_height / 2; ++y) {
                    memcpy(dstUV + (size_t)y * m_width, srcUV + (size_t)y * srcStride, m_width);
                }
            } else {
                // buffer 比预期小，按 (cur*2/3 / height) 估算 stride
                LONG estStride = (LONG)(cur * 2 / 3 / m_height);
                if (estStride < (LONG)m_width) estStride = (LONG)m_width;
                for (UINT y = 0; y < m_height; ++y) {
                    UINT off = y * (UINT)estStride;
                    if (off + m_width > cur) break;
                    memcpy(dst + (size_t)y * m_width, p + off, m_width);
                }
            }
            buf->Unlock();
            return true;
        }
    }
}

bool MFDecoder::ReadAudioFrame(AudioFrame& out, bool& outEos) {
    outEos = false;
    if (!m_reader || m_audioStreamIndex == (DWORD)-1) { outEos = true; return false; }

    while (true) {
        DWORD streamFlags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        HRESULT hr = m_reader->ReadSample(m_audioStreamIndex, 0, nullptr, &streamFlags, &ts, &sample);
        if (FAILED(hr)) { outEos = true; return false; }
        if (streamFlags & MF_SOURCE_READERF_ENDOFSTREAM) { outEos = true; return false; }
        if (!sample) continue;

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf))) continue;

        BYTE* p = nullptr; DWORD cur = 0, maxLen = 0;
        if (SUCCEEDED(buf->Lock(&p, &maxLen, &cur))) {
            out.pcm.assign(p, p + cur);
            buf->Unlock();
        }
        out.ptsHns = ts;
        out.sampleRate = m_audioSampleRate;
        out.channels = m_audioChannels;
        out.bitsPerSample = m_audioBitsPerSample;
        return true;
    }
}
