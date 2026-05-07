#pragma once

#include <Windows.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

#define HR_RETURN(hr) do { HRESULT _hr = (hr); if (FAILED(_hr)) { return _hr; } } while(0)
#define HR_LOG(hr, msg) do { HRESULT _hr = (hr); if (FAILED(_hr)) { wchar_t _buf[256]; swprintf_s(_buf, L"[FAIL 0x%08X] %hs\n", _hr, msg); OutputDebugStringW(_buf); } } while(0)

inline std::wstring HrToStr(HRESULT hr) {
    wchar_t buf[64];
    swprintf_s(buf, L"0x%08X", hr);
    return buf;
}

// 全局日志：写到 %TEMP%\winharddecode.log，同步到 OutputDebugString。
void DebugLogInit();
void DebugLogShutdown();
void DebugLogW(const wchar_t* fmt, ...);

#define DLOG(fmt, ...) DebugLogW(fmt, ##__VA_ARGS__)
