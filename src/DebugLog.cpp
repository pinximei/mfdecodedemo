#include "Common.h"
#include <stdio.h>
#include <stdarg.h>
#include <share.h>
#include <mutex>

namespace {
FILE* g_logFp = nullptr;
std::mutex g_logMtx;
}

void DebugLogInit() {
    std::lock_guard<std::mutex> lk(g_logMtx);
    if (g_logFp) return;
    // 路径优先级：exe 旁 -> %TEMP% -> 当前目录
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring exeDir = exePath;
    size_t slash = exeDir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) exeDir.resize(slash);
    else exeDir = L".";

    std::wstring path1 = exeDir + L"\\winharddecode.log";
    std::wstring picked;

    g_logFp = _wfsopen(path1.c_str(), L"w, ccs=UTF-8", _SH_DENYNO);
    if (g_logFp) {
        picked = path1;
    } else {
        wchar_t tmp[MAX_PATH] = {};
        DWORD n = GetEnvironmentVariableW(L"TEMP", tmp, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::wstring path2 = std::wstring(tmp) + L"\\winharddecode.log";
            _wfopen_s(&g_logFp, path2.c_str(), L"w, ccs=UTF-8");
            if (g_logFp) picked = path2;
        }
    }
    if (!g_logFp) {
        _wfopen_s(&g_logFp, L"winharddecode.log", L"w, ccs=UTF-8");
        if (g_logFp) picked = L"winharddecode.log";
    }

    if (g_logFp) {
        SYSTEMTIME st; GetLocalTime(&st);
        fwprintf(g_logFp, L"=== winharddecode log opened %04d-%02d-%02d %02d:%02d:%02d  path=%s ===\n",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, picked.c_str());
        fflush(g_logFp);
    }
    OutputDebugStringW((L"[winharddecode] log path=" + picked + L"\n").c_str());
}

void DebugLogShutdown() {
    std::lock_guard<std::mutex> lk(g_logMtx);
    if (g_logFp) { fclose(g_logFp); g_logFp = nullptr; }
}

void DebugLogW(const wchar_t* fmt, ...) {
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)_countof(buf) - 1;

    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t prefix[64];
    swprintf_s(prefix, L"[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    {
        std::lock_guard<std::mutex> lk(g_logMtx);
        if (g_logFp) {
            fputws(prefix, g_logFp);
            fputws(buf, g_logFp);
            if (n == 0 || buf[n - 1] != L'\n') fputwc(L'\n', g_logFp);
            fflush(g_logFp);
        }
    }
    OutputDebugStringW(prefix);
    OutputDebugStringW(buf);
    if (n == 0 || buf[n - 1] != L'\n') OutputDebugStringW(L"\n");
}
