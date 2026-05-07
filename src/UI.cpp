#include "UI.h"
#include <CommCtrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <strsafe.h>

#pragma comment(lib, "comctl32")
#pragma comment(lib, "comdlg32")

namespace {
constexpr int kBtnH = 32;
constexpr int kBtnW = 110;
constexpr int kPadding = 8;
constexpr int kStatusH = 28;
constexpr UINT_PTR kTimerStatus = 1;

const wchar_t* kClassName = L"WinHardDecodeMain";

UI* g_ui = nullptr;

enum {
    IDC_OPEN = 1001,
    IDC_PLAY = 1002,
    IDC_STOP = 1003,
    IDC_RENDER = 1004,
    IDC_STATUS = 1005,
};
}

UI::UI() {}
UI::~UI() {
    if (m_hwnd) DestroyWindow(m_hwnd);
}

HRESULT UI::Create(HINSTANCE hInst, int nCmdShow, const Callbacks& cbs) {
    m_hInst = hInst;
    m_cb = cbs;
    g_ui = this;

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &UI::MainWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc)) return HRESULT_FROM_WIN32(GetLastError());

    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc{ 0, 0, 1280, 760 };
    AdjustWindowRect(&rc, style, FALSE);

    m_hwnd = CreateWindowExW(0, kClassName, L"Windows MediaFoundation 硬解码 Demo",
                             style, CW_USEDEFAULT, CW_USEDEFAULT,
                             rc.right - rc.left, rc.bottom - rc.top,
                             nullptr, nullptr, hInst, this);
    if (!m_hwnd) return HRESULT_FROM_WIN32(GetLastError());

    m_btnOpen = CreateWindowExW(0, L"BUTTON", L"打开 H.264...",
                                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                0, 0, 0, 0, m_hwnd, (HMENU)IDC_OPEN, hInst, nullptr);
    m_btnPlay = CreateWindowExW(0, L"BUTTON", L"播放",
                                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_DISABLED,
                                0, 0, 0, 0, m_hwnd, (HMENU)IDC_PLAY, hInst, nullptr);
    m_btnStop = CreateWindowExW(0, L"BUTTON", L"停止",
                                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_DISABLED,
                                0, 0, 0, 0, m_hwnd, (HMENU)IDC_STOP, hInst, nullptr);
    m_renderHwnd = CreateWindowExW(0, L"STATIC", L"",
                                   WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
                                   0, 0, 0, 0, m_hwnd, (HMENU)IDC_RENDER, hInst, nullptr);
    m_status = CreateWindowExW(0, L"STATIC", L"就绪",
                               WS_CHILD | WS_VISIBLE | SS_LEFT,
                               0, 0, 0, 0, m_hwnd, (HMENU)IDC_STATUS, hInst, nullptr);

    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    SendMessageW(m_btnOpen, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(m_btnPlay, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(m_btnStop, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(m_status, WM_SETFONT, (WPARAM)font, TRUE);

    Layout();
    ShowWindow(m_hwnd, nCmdShow);
    UpdateWindow(m_hwnd);

    SetTimer(m_hwnd, kTimerStatus, 250, nullptr);
    return S_OK;
}

int UI::RunMessageLoop() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}

void UI::Quit() {
    if (m_hwnd) PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
}

LRESULT CALLBACK UI::MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = reinterpret_cast<UI*>(((CREATESTRUCTW*)lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
        if (self) self->m_hwnd = hwnd;
    }
    UI* self = reinterpret_cast<UI*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->HandleMessage(msg, wp, lp);
}

LRESULT UI::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        Layout();
        if (m_cb.onResize) {
            RECT rc; GetClientRect(m_renderHwnd, &rc);
            m_cb.onResize(rc.right - rc.left, rc.bottom - rc.top);
        }
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDC_OPEN) {
            wchar_t buf[MAX_PATH] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = m_hwnd;
            ofn.lpstrFilter = L"H.264 / 视频文件\0*.h264;*.264;*.mp4;*.mkv;*.ts;*.m4v;*.avi;*.mov\0所有文件\0*.*\0";
            ofn.lpstrFile = buf;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&ofn)) {
                if (m_cb.onOpen) m_cb.onOpen(buf);
                EnableWindow(m_btnPlay, TRUE);
                EnableWindow(m_btnStop, TRUE);
            }
        } else if (id == IDC_PLAY) {
            if (m_cb.onStart) m_cb.onStart();
        } else if (id == IDC_STOP) {
            if (m_cb.onStop) m_cb.onStop();
        }
        return 0;
    }
    case WM_DRAWITEM: {
        // 渲染区由 D3D11 直接绘制，这里仅返回避免闪烁
        auto* di = (DRAWITEMSTRUCT*)lp;
        if (di && di->CtlID == IDC_RENDER) {
            return TRUE;
        }
        break;
    }
    case WM_ERASEBKGND: {
        return 1;
    }
    case WM_TIMER:
        if (wp == kTimerStatus) {
            UpdateStatusBar();
        }
        return 0;
    case WM_CLOSE:
        if (m_cb.onClose) m_cb.onClose();
        DestroyWindow(m_hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(m_hwnd, kTimerStatus);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(m_hwnd, msg, wp, lp);
}

void UI::Layout() {
    RECT rc; GetClientRect(m_hwnd, &rc);
    int W = rc.right - rc.left;
    int H = rc.bottom - rc.top;

    int y = kPadding;
    SetWindowPos(m_btnOpen, nullptr, kPadding, y, kBtnW, kBtnH, SWP_NOZORDER);
    SetWindowPos(m_btnPlay, nullptr, kPadding * 2 + kBtnW, y, kBtnW, kBtnH, SWP_NOZORDER);
    SetWindowPos(m_btnStop, nullptr, kPadding * 3 + kBtnW * 2, y, kBtnW, kBtnH, SWP_NOZORDER);

    int barTop = y + kBtnH + kPadding;
    int statusTop = H - kStatusH;
    int renderH = statusTop - barTop;
    if (renderH < 100) renderH = 100;

    SetWindowPos(m_renderHwnd, nullptr, 0, barTop, W, renderH, SWP_NOZORDER);
    SetWindowPos(m_status, nullptr, kPadding, statusTop + 4, W - 2 * kPadding, kStatusH - 4, SWP_NOZORDER);
}

void UI::UpdateStatusBar() {
    wchar_t buf[512];
    std::wstring extra;
    {
        std::lock_guard<std::mutex> lk(m_textMutex);
        extra = m_statusText;
    }
    StringCchPrintfW(buf, 512,
        L"  解码: %s   显示帧率: %.1f fps   UI 帧率: %.1f fps   %s",
        m_isHardware.load() ? L"硬解 (D3D11/MFT)" : L"软解 (CPU)",
        m_displayFps.load(), m_uiFps.load(), extra.c_str());
    SetWindowTextW(m_status, buf);
}

void UI::ReportDisplayFps(double fps) { m_displayFps.store(fps); }
void UI::ReportUiFps(double fps) { m_uiFps.store(fps); }
void UI::ReportDecoderMode(bool hw) { m_isHardware.store(hw); }
void UI::ReportStatus(const std::wstring& s) {
    std::lock_guard<std::mutex> lk(m_textMutex);
    m_statusText = s;
}
void UI::RequestRedraw() {
    if (m_status) InvalidateRect(m_status, nullptr, FALSE);
}
