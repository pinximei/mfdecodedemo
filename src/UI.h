#pragma once

#include "Common.h"
#include <functional>
#include <mutex>

class UI {
public:
    struct Callbacks {
        std::function<void(const std::wstring&)> onOpen;     // user picked a file
        std::function<void()> onStart;                       // user clicked Play
        std::function<void()> onStop;                        // user clicked Stop
        std::function<void()> onClose;                       // window destroyed
        std::function<void(UINT, UINT)> onResize;            // render area resized
    };

    UI();
    ~UI();

    HRESULT Create(HINSTANCE hInst, int nCmdShow, const Callbacks& cbs);
    int RunMessageLoop();

    HWND MainWindow() const { return m_hwnd; }
    HWND RenderTarget() const { return m_renderHwnd; }

    // Thread-safe metric updates; UI thread refreshes the status bar on a timer.
    void ReportDisplayFps(double fps);
    void ReportUiFps(double fps);
    void ReportStatus(const std::wstring& text);
    void ReportDecoderMode(bool hardware);

    void RequestRedraw();
    void Quit();

private:
    static LRESULT CALLBACK MainWndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);

    void Layout();
    void UpdateStatusBar();

    HINSTANCE m_hInst = nullptr;
    HWND m_hwnd = nullptr;
    HWND m_renderHwnd = nullptr;
    HWND m_btnOpen = nullptr;
    HWND m_btnPlay = nullptr;
    HWND m_btnStop = nullptr;
    HWND m_status = nullptr;

    Callbacks m_cb;

    std::atomic<double> m_displayFps{0.0};
    std::atomic<double> m_uiFps{0.0};
    std::atomic<bool> m_isHardware{false};
    std::wstring m_statusText;
    std::mutex m_textMutex;
};
