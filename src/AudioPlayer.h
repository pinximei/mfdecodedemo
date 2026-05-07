#pragma once

#include "Common.h"
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <thread>

class AudioPlayer {
public:
    AudioPlayer();
    ~AudioPlayer();

    // Initialize WASAPI for the requested PCM format. Performs format conversion
    // internally if the device's mix format differs.
    HRESULT Initialize(UINT sampleRate, UINT channels, UINT bitsPerSample);
    void Shutdown();

    // Push a chunk of decoded PCM data (must match Initialize-time format).
    void Submit(const BYTE* data, size_t bytes);

    // Drop any queued audio (used on stop).
    void Flush();

    void Stop();

private:
    void RenderThreadProc();

    ComPtr<IMMDeviceEnumerator> m_devEnum;
    ComPtr<IMMDevice> m_device;
    ComPtr<IAudioClient> m_client;
    ComPtr<IAudioRenderClient> m_render;

    WAVEFORMATEX* m_mixFormat = nullptr;
    UINT m_srcSampleRate = 0;
    UINT m_srcChannels = 0;
    UINT m_srcBitsPerSample = 0;

    UINT32 m_bufferFrameCount = 0;
    HANDLE m_event = nullptr;

    std::thread m_thread;
    std::atomic<bool> m_running{false};

    std::mutex m_qMutex;
    std::condition_variable m_qCv;
    std::deque<std::vector<BYTE>> m_queue; // pre-converted to mix format
    size_t m_queuedBytes = 0;
    static constexpr size_t kMaxQueueBytes = 4 * 1024 * 1024; // 4 MB cap
};
