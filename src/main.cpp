#include "Common.h"
#include "MFDecoder.h"
#include "D3D11Renderer.h"
#include "AudioPlayer.h"
#include "UI.h"

#include <mfapi.h>
#include <timeapi.h>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>

#pragma comment(lib, "mf")
#pragma comment(lib, "mfplat")
#pragma comment(lib, "winmm")

namespace {

constexpr LONGLONG kHnsPerSec = 10'000'000LL;

// PlaybackEngine: 解码 + 渲染队列 + 音频播放，全部基于工作线程；UI 只负责事件分发与状态显示。
class PlaybackEngine {
public:
    PlaybackEngine(UI* ui, D3D11Renderer* renderer)
        : m_ui(ui), m_renderer(renderer) {}

    ~PlaybackEngine() { Stop(); }

    void OpenFile(const std::wstring& path) {
        Stop();
        m_filePath = path;
        m_ui->ReportStatus(L"已加载: " + path);
    }

    void Start() {
        if (m_filePath.empty()) {
            m_ui->ReportStatus(L"请先选择文件");
            return;
        }
        Stop();
        m_quit = false;
        m_videoEos = false;
        m_audioEos = false;
        m_decoder = std::make_unique<MFDecoder>();
        HRESULT hr = m_decoder->Open(m_filePath, m_renderer->Device());
        if (FAILED(hr)) {
            wchar_t buf[256];
            swprintf_s(buf, L"打开失败: 0x%08X", hr);
            DLOG(L"[engine] decoder open failed 0x%08X", hr);
            m_ui->ReportStatus(buf);
            m_decoder.reset();
            return;
        }
        m_ui->ReportDecoderMode(m_decoder->IsHardware());
        DLOG(L"[engine] decoder.IsHardware()=%d (initial claim, may flip on first frame)",
             m_decoder->IsHardware() ? 1 : 0);

        if (m_decoder->HasAudio()) {
            m_audio = std::make_unique<AudioPlayer>();
            HRESULT ahr = m_audio->Initialize(m_decoder->AudioSampleRate(),
                                              m_decoder->AudioChannels(),
                                              m_decoder->AudioBitsPerSample());
            if (FAILED(ahr)) {
                DLOG(L"[engine] audio init failed 0x%08X, audio disabled", ahr);
                m_audio.reset();
            } else {
                DLOG(L"[engine] audio init ok sr=%u ch=%u bps=%u",
                     m_decoder->AudioSampleRate(),
                     m_decoder->AudioChannels(),
                     m_decoder->AudioBitsPerSample());
            }
        }

        m_decodeThread = std::thread([this] { DecodeLoop(); });
        m_renderThread = std::thread([this] { RenderLoop(); });
        if (m_decoder->HasAudio() && m_audio) {
            m_audioThread = std::thread([this] { AudioLoop(); });
        }
        m_ui->ReportStatus(L"播放中...");
        DLOG(L"[engine] threads started");
    }

    void Stop() {
        m_quit = true;
        m_videoCv.notify_all();
        m_audioCv.notify_all();
        if (m_decodeThread.joinable()) m_decodeThread.join();
        if (m_renderThread.joinable()) m_renderThread.join();
        if (m_audioThread.joinable()) m_audioThread.join();
        m_audio.reset();
        m_decoder.reset();
        m_firstFrameLogged = false;
        {
            std::lock_guard<std::mutex> lk(m_videoMtx);
            m_videoQueue.clear();
        }
        {
            std::lock_guard<std::mutex> lk(m_audioMtx);
            m_audioQueue.clear();
        }
    }

    void OnResize(UINT w, UINT h) {
        if (m_renderer) m_renderer->Resize(w, h);
    }

private:
    void DecodeLoop() {
        while (!m_quit) {
            // 视频
            if (m_decoder->HasVideo()) {
                bool eos = false;
                DecodedFrame f;
                if (m_decoder->ReadVideoFrame(f, eos)) {
                    std::unique_lock<std::mutex> lk(m_videoMtx);
                    m_videoCv.wait(lk, [&] { return m_quit || m_videoQueue.size() < 8; });
                    if (m_quit) break;
                    m_videoQueue.emplace_back(std::move(f));
                    m_videoCv.notify_all();
                } else if (eos) {
                    m_videoEos = true;
                    m_videoCv.notify_all();
                }
            }
            // 音频
            if (m_decoder->HasAudio() && m_audio) {
                bool eos = false;
                AudioFrame af;
                if (m_decoder->ReadAudioFrame(af, eos)) {
                    std::unique_lock<std::mutex> lk(m_audioMtx);
                    m_audioCv.wait(lk, [&] { return m_quit || m_audioQueue.size() < 16; });
                    if (m_quit) break;
                    m_audioQueue.emplace_back(std::move(af));
                    m_audioCv.notify_all();
                } else if (eos) {
                    m_audioEos = true;
                    m_audioCv.notify_all();
                }
            }
            if (m_videoEos && m_audioEos) break;
            if (!m_decoder->HasVideo() && !m_decoder->HasAudio()) break;
        }
    }

    void RenderLoop() {
        using clock = std::chrono::steady_clock;
        auto fpsWindowStart = clock::now();
        int framesInWindow = 0;
        double fps = 0.0;

        // 节奏策略：让 Present(1) 的 vsync 当唯一节拍器。
        // 视频 ~60fps，显示器 60Hz，解码远快于实时，队列持续有帧；
        // RenderLoop 阻塞拿帧 → 立即 Present(1) → vsync 锁定显示节奏，
        // 整条流水线稳定 60Hz，无双重节流导致的 vsync miss 抖动。
        // 队列满兜底：若 PTS 已落后实时 >200ms，丢帧追赶，避免观感延迟。
        DLOG(L"[render] vsync-driven mode (Present(1, 0) as pacing source)");

        LONGLONG firstPts = -1;
        auto playStart = clock::now();

        while (!m_quit) {
            DecodedFrame f;
            {
                std::unique_lock<std::mutex> lk(m_videoMtx);
                m_videoCv.wait(lk, [&] {
                    return m_quit || !m_videoQueue.empty() || m_videoEos;
                });
                if (m_quit) break;
                if (m_videoQueue.empty()) {
                    if (m_videoEos) break;
                    continue;
                }
                f = std::move(m_videoQueue.front());
                m_videoQueue.pop_front();
                m_videoCv.notify_all();
            }

            if (firstPts < 0) {
                firstPts = f.ptsHns;
                playStart = clock::now();
            }
            // 仅做"严重落后丢帧"，不做主动等待——节奏交给 vsync。
            LONGLONG relHns = f.ptsHns - firstPts;
            auto target = playStart + std::chrono::microseconds(relHns / 10);
            auto now = clock::now();
            if (now - target > std::chrono::milliseconds(200)) {
                continue;
            }

            if (!m_firstFrameLogged) {
                m_firstFrameLogged = true;
                DLOG(L"[engine] first video frame: %ux%u  isHardware=%d  pts=%lld  cpuPlane=%zu",
                     f.width, f.height, f.isHardware ? 1 : 0, f.ptsHns, f.cpuPlane.size());
                m_ui->ReportDecoderMode(f.isHardware);
            }

            wchar_t l1[128], l2[128];
            swprintf_s(l1, L"%s  %ux%u",
                       f.isHardware ? L"HW DECODE" : L"SW DECODE",
                       f.width, f.height);
            swprintf_s(l2, L"显示 %.1f fps", fps);
            int frameNum = ++m_renderedTotal;
            if (frameNum <= 10 || frameNum % 60 == 0) {
                DLOG(L"[engine] render frame #%d pts=%lld  hw=%d", frameNum, f.ptsHns, f.isHardware ? 1 : 0);
            }
            HRESULT prh = m_renderer->Render(f, l1, l2);
            if (FAILED(prh) && prh != E_FAIL) {
                DLOG(L"[engine] Render failed 0x%08X frame #%d", prh, frameNum);
            }

            ++framesInWindow;
            auto elapsed = clock::now() - fpsWindowStart;
            if (elapsed >= std::chrono::milliseconds(500)) {
                double secs = std::chrono::duration<double>(elapsed).count();
                fps = framesInWindow / secs;
                m_ui->ReportDisplayFps(fps);
                framesInWindow = 0;
                fpsWindowStart = clock::now();
            }
            ++m_uiFrames;
        }
        m_ui->ReportStatus(L"播放结束");
    }

    void AudioLoop() {
        while (!m_quit) {
            AudioFrame af;
            {
                std::unique_lock<std::mutex> lk(m_audioMtx);
                m_audioCv.wait(lk, [&] {
                    return m_quit || !m_audioQueue.empty() || m_audioEos;
                });
                if (m_quit) break;
                if (m_audioQueue.empty()) {
                    if (m_audioEos) break;
                    continue;
                }
                af = std::move(m_audioQueue.front());
                m_audioQueue.pop_front();
                m_audioCv.notify_all();
            }
            if (m_audio) m_audio->Submit(af.pcm.data(), af.pcm.size());
        }
    }

public:
    void TickUiFps() {
        // 由 UI 线程定期调用以计算 UI 帧率
        using clock = std::chrono::steady_clock;
        auto now = clock::now();
        if (m_lastUiTick.time_since_epoch().count() == 0) {
            m_lastUiTick = now;
            m_uiFramesLastTick = m_uiFrames.load();
            return;
        }
        auto dt = std::chrono::duration<double>(now - m_lastUiTick).count();
        if (dt >= 0.5) {
            int frames = m_uiFrames.load() - m_uiFramesLastTick;
            double f = frames / dt;
            m_ui->ReportUiFps(f);
            m_lastUiTick = now;
            m_uiFramesLastTick = m_uiFrames.load();
        }
    }

private:
    UI* m_ui = nullptr;
    D3D11Renderer* m_renderer = nullptr;
    std::wstring m_filePath;

    std::unique_ptr<MFDecoder> m_decoder;
    std::unique_ptr<AudioPlayer> m_audio;
    std::thread m_decodeThread, m_renderThread, m_audioThread;
    std::atomic<bool> m_quit{false};
    std::atomic<bool> m_videoEos{false};
    std::atomic<bool> m_audioEos{false};

    std::mutex m_videoMtx, m_audioMtx;
    std::condition_variable m_videoCv, m_audioCv;
    std::deque<DecodedFrame> m_videoQueue;
    std::deque<AudioFrame> m_audioQueue;

    std::atomic<int> m_uiFrames{0};
    int m_uiFramesLastTick = 0;
    std::chrono::steady_clock::time_point m_lastUiTick{};
    bool m_firstFrameLogged = false;
    std::atomic<int> m_renderedTotal{0};
};

} // namespace

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR lpCmdLine, int nCmdShow) {
    DebugLogInit();
    DLOG(L"[main] === wWinMain start cmdline=\"%s\" ===", lpCmdLine ? lpCmdLine : L"");

    // 提高系统计时器精度到 1ms，让追帧时的 sleep_for 抖动从 ~15ms 降到 ~1ms
    timeBeginPeriod(1);

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) { DLOG(L"[main] CoInitializeEx failed 0x%08X", hr); return -1; }
    hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) { DLOG(L"[main] MFStartup failed 0x%08X", hr); CoUninitialize(); return -1; }

    UI ui;
    D3D11Renderer renderer;
    PlaybackEngine engine(&ui, &renderer);

    UI::Callbacks cbs;
    cbs.onOpen   = [&](const std::wstring& p) { engine.OpenFile(p); };
    cbs.onStart  = [&]() { engine.Start(); };
    cbs.onStop   = [&]() { engine.Stop(); };
    cbs.onClose  = [&]() { engine.Stop(); };
    cbs.onResize = [&](UINT w, UINT h) { engine.OnResize(w, h); };

    if (FAILED(ui.Create(hInst, nCmdShow, cbs))) {
        DLOG(L"[main] UI::Create failed");
        MFShutdown();
        CoUninitialize();
        return -1;
    }

    // 在渲染目标 child window 上初始化 D3D11
    HRESULT rinit = renderer.Init(ui.RenderTarget());
    if (FAILED(rinit)) {
        DLOG(L"[main] D3D11Renderer::Init failed 0x%08X", rinit);
        MessageBoxW(ui.MainWindow(), L"D3D11 初始化失败", L"错误", MB_OK | MB_ICONERROR);
        MFShutdown();
        CoUninitialize();
        return -1;
    }

    // 解析命令行参数：支持单个文件路径作为 CLI 参数，自动打开+播放
    std::wstring autoFile;
    if (lpCmdLine && lpCmdLine[0]) {
        std::wstring cl = lpCmdLine;
        // 去除引号
        if (!cl.empty() && cl.front() == L'"') {
            size_t end = cl.find(L'"', 1);
            if (end != std::wstring::npos) autoFile = cl.substr(1, end - 1);
        } else {
            autoFile = cl;
        }
        // 去尾空格
        while (!autoFile.empty() && (autoFile.back() == L' ' || autoFile.back() == L'\t')) autoFile.pop_back();
    }
    if (!autoFile.empty()) {
        DLOG(L"[main] auto-open file: %s", autoFile.c_str());
        engine.OpenFile(autoFile);
        engine.Start();
    }

    // 利用 PeekMessage 主循环以便能驱动 UI fps 统计 + 偶尔重绘空白底
    bool running = true;
    auto lastEmpty = std::chrono::steady_clock::now();
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;

        engine.TickUiFps();

        // 当无视频帧渲染时，仍每 100ms 刷一次黑底，让窗口看起来活的
        auto now = std::chrono::steady_clock::now();
        if (now - lastEmpty > std::chrono::milliseconds(100)) {
            // 仅当渲染线程不在跑时刷空帧。简化：不强制判断，渲染线程在则覆盖。
            lastEmpty = now;
        }

        Sleep(10);
    }

    engine.Stop();
    MFShutdown();
    CoUninitialize();
    timeEndPeriod(1);
    DLOG(L"[main] === wWinMain exit ===");
    DebugLogShutdown();
    return 0;
}
