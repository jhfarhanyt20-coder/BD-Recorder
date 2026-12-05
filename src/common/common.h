/* Shared basics: Windows headers, ComPtr, logging, HRESULT checks. */
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

/* log.cpp: to a file and/or the console. Thread-safe. */
void LogOpen(const wchar_t *path, bool console);
void LogF(const char *fmt, ...);
void LogClose();

#define HR_RET(expr)                                                                          \
    do {                                                                                      \
        HRESULT hr_ = (expr);                                                                 \
        if (FAILED(hr_)) {                                                                    \
            LogF("%s failed: hr=0x%08lX (%s:%d)", #expr, (unsigned long)hr_, __FILE__, __LINE__); \
            return hr_;                                                                       \
        }                                                                                     \
    } while (0)
