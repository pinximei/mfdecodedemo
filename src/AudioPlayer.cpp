#include "AudioPlayer.h"
#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>
#include <algorithm>
#include <cmath>
#include <cstring>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "avrt.lib")

const CLSID CLSID_MMDeviceEnumerator_local = __uuidof(MMDeviceEnumerator);
const IID IID_IMMDeviceEnumerator_local    = __uuidof(IMMDeviceEnumerator);
const IID IID_IAudioClient_local           = __uuidof(IAudioClient);
const IID IID_IAudioRenderClient_local     = __uuidof(IAudioRenderClient);

AudioPlayer::AudioPlayer() {}
AudioPlayer::~AudioPlayer() { Shutdown(); }

HRESULT AudioPlayer::Initialize(UINT sampleRate, UINT channels, UINT bitsPerSample) {
    Shutdown();

    m_srcSampleRate = sampleRate;
    m_srcChannels = channels;
    m_srcBitsPerSample = bitsPerSample;

    HR_RETURN(CoCreateInstance(CLSID_MMDeviceEnumerator_local, nullptr, CLSCTX_ALL,
                               IID_IMMDeviceEnumerator_local, (void**)m_devEnum.GetAddressOf()));
    HR_RETURN(m_devEnum->GetDefaultAudioEndpoint(eRender, eConsole, &m_device));
    HR_RETURN(m_device->Activate(IID_IAudioClient_local, CLSCTX_ALL, nullptr,
                                 (void**)m_client.GetAddressOf()));
    HR_RETURN(m_client->GetMixFormat(&m_mixFormat));

    REFERENCE_TIME hnsRequested = 200000; // 20 ms
    HR_RETURN(m_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                   AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                   hnsRequested, 0, m_mixFormat, nullptr));

    m_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HR_RETURN(m_client->SetEventHandle(m_event));

    HR_RETURN(m_client->GetBufferSize(&m_bufferFrameCount));
    HR_RETURN(m_client->GetService(IID_IAudioRenderClient_local, (void**)m_render.GetAddressOf()));

    m_running = true;
    m_thread = std::thread(&AudioPlayer::RenderThreadProc, this);
    return S_OK;
}

void AudioPlayer::Shutdown() {
    Stop();
    if (m_event) { CloseHandle(m_event); m_event = nullptr; }
    if (m_mixFormat) { CoTaskMemFree(m_mixFormat); m_mixFormat = nullptr; }
    m_render.Reset();
    m_client.Reset();
    m_device.Reset();
    m_devEnum.Reset();
    {
        std::lock_guard<std::mutex> lk(m_qMutex);
        m_queue.clear();
        m_queuedBytes = 0;
    }
}

void AudioPlayer::Stop() {
    m_running = false;
    m_qCv.notify_all();
    if (m_event) SetEvent(m_event);
    if (m_thread.joinable()) m_thread.join();
    if (m_client) m_client->Stop();
}

void AudioPlayer::Flush() {
    std::lock_guard<std::mutex> lk(m_qMutex);
    m_queue.clear();
    m_queuedBytes = 0;
}

namespace {

// Convert N source channels to M target channels by upmixing (L copy) / downmixing (avg of L+R).
template<typename T>
void RemixToFloat(const T* src, UINT srcChans, float* dst, UINT dstChans, UINT frames, float scale) {
    for (UINT i = 0; i < frames; ++i) {
        float ch[8] = {};
        UINT n = std::min<UINT>(srcChans, 8);
        for (UINT c = 0; c < n; ++c) ch[c] = (float)src[i * srcChans + c] * scale;
        if (srcChans == 1) {
            for (UINT c = 0; c < dstChans; ++c) dst[i * dstChans + c] = ch[0];
        } else if (dstChans == 1) {
            dst[i] = (ch[0] + ch[1]) * 0.5f;
        } else {
            for (UINT c = 0; c < dstChans; ++c) {
                dst[i * dstChans + c] = (c < n) ? ch[c] : 0.f;
            }
        }
    }
}

} // namespace

void AudioPlayer::Submit(const BYTE* data, size_t bytes) {
    if (!m_client || !m_mixFormat || bytes == 0) return;

    // Source: PCM int16 (we asked MF for that). Target: m_mixFormat (often float32).
    const UINT srcSampleBytes = m_srcBitsPerSample / 8;
    const UINT srcFrameBytes = srcSampleBytes * m_srcChannels;
    if (srcFrameBytes == 0) return;
    const UINT frames = (UINT)(bytes / srcFrameBytes);
    if (frames == 0) return;

    const WAVEFORMATEXTENSIBLE* ext = nullptr;
    if (m_mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        m_mixFormat->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(m_mixFormat);
    }
    bool dstFloat = (m_mixFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
        (ext && ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);

    std::vector<BYTE> chunk;
    const UINT dstChans = m_mixFormat->nChannels;
    const UINT dstFrameBytes = m_mixFormat->nBlockAlign;

    chunk.resize((size_t)frames * dstFrameBytes);

    if (dstFloat) {
        float* dst = reinterpret_cast<float*>(chunk.data());
        if (m_srcBitsPerSample == 16) {
            const int16_t* src = reinterpret_cast<const int16_t*>(data);
            RemixToFloat<int16_t>(src, m_srcChannels, dst, dstChans, frames, 1.f / 32768.f);
        } else if (m_srcBitsPerSample == 32) {
            const int32_t* src = reinterpret_cast<const int32_t*>(data);
            RemixToFloat<int32_t>(src, m_srcChannels, dst, dstChans, frames, 1.f / 2147483648.f);
        } else {
            return; // unsupported source
        }
    } else {
        // Destination is integer PCM. We only handle 16-bit dst here for simplicity;
        // if mix format is something else, skip.
        if (m_mixFormat->wBitsPerSample != 16 || m_srcBitsPerSample != 16) return;
        const int16_t* src = reinterpret_cast<const int16_t*>(data);
        int16_t* dst = reinterpret_cast<int16_t*>(chunk.data());
        if (m_srcChannels == dstChans) {
            memcpy(dst, src, (size_t)frames * dstFrameBytes);
        } else if (m_srcChannels == 1) {
            for (UINT i = 0; i < frames; ++i)
                for (UINT c = 0; c < dstChans; ++c)
                    dst[i * dstChans + c] = src[i];
        } else {
            for (UINT i = 0; i < frames; ++i) {
                int16_t l = src[i * m_srcChannels + 0];
                int16_t r = src[i * m_srcChannels + 1];
                int16_t m = (int16_t)(((int)l + (int)r) / 2);
                for (UINT c = 0; c < dstChans; ++c) dst[i * dstChans + c] = m;
            }
        }
    }

    std::unique_lock<std::mutex> lk(m_qMutex);
    if (m_queuedBytes + chunk.size() > kMaxQueueBytes) {
        // Drop oldest to bound memory.
        while (!m_queue.empty() && m_queuedBytes + chunk.size() > kMaxQueueBytes) {
            m_queuedBytes -= m_queue.front().size();
            m_queue.pop_front();
        }
    }
    m_queuedBytes += chunk.size();
    m_queue.emplace_back(std::move(chunk));
    m_qCv.notify_one();
}

void AudioPlayer::RenderThreadProc() {
    DWORD taskIdx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &taskIdx);

    if (m_client) m_client->Start();

    const UINT dstFrameBytes = m_mixFormat ? m_mixFormat->nBlockAlign : 4;

    while (m_running.load()) {
        DWORD wr = WaitForSingleObject(m_event, 200);
        if (!m_running.load()) break;
        if (wr != WAIT_OBJECT_0) continue;

        UINT32 padding = 0;
        if (FAILED(m_client->GetCurrentPadding(&padding))) continue;
        UINT32 framesAvailable = m_bufferFrameCount - padding;
        if (framesAvailable == 0) continue;

        BYTE* dst = nullptr;
        if (FAILED(m_render->GetBuffer(framesAvailable, &dst))) continue;

        UINT32 bytesNeeded = framesAvailable * dstFrameBytes;
        UINT32 bytesWritten = 0;

        {
            std::unique_lock<std::mutex> lk(m_qMutex);
            while (bytesWritten < bytesNeeded && !m_queue.empty()) {
                auto& front = m_queue.front();
                UINT32 take = (UINT32)std::min<size_t>(front.size(), bytesNeeded - bytesWritten);
                memcpy(dst + bytesWritten, front.data(), take);
                bytesWritten += take;
                if (take == front.size()) {
                    m_queuedBytes -= front.size();
                    m_queue.pop_front();
                } else {
                    front.erase(front.begin(), front.begin() + take);
                    m_queuedBytes -= take;
                }
            }
        }
        DWORD flags = 0;
        if (bytesWritten < bytesNeeded) {
            memset(dst + bytesWritten, 0, bytesNeeded - bytesWritten);
            flags = AUDCLNT_BUFFERFLAGS_SILENT;
        }
        m_render->ReleaseBuffer(framesAvailable, flags ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
    }

    if (m_client) m_client->Stop();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}
