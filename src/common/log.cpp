#include "common.h"
#include <stdio.h>
#include <stdarg.h>

static SRWLOCK g_logLock = SRWLOCK_INIT;
static HANDLE g_logFile = INVALID_HANDLE_VALUE;
static bool g_logConsole = false;

void LogOpen(const wchar_t *path, bool console) {
    AcquireSRWLockExclusive(&g_logLock);
    g_logConsole = console;
    if (path && *path) {
        /* shared: another copy of the app (e.g. during an update or an admin restart) can still write */
        g_logFile = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

void LogF(const char *fmt, ...) {
    char buf[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(buf, sizeof(buf), "%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(buf + n, sizeof(buf) - n - 3, fmt, ap);
    va_end(ap);
    if (m < 0) m = 0;
    n += m;
    if (n > (int)sizeof(buf) - 3) n = (int)sizeof(buf) - 3;
    buf[n++] = '\r'; buf[n++] = '\n'; buf[n] = 0;
    AcquireSRWLockExclusive(&g_logLock);
    if (g_logConsole) fputs(buf, stdout);
    if (g_logFile != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(g_logFile, buf, (DWORD)n, &w, nullptr); }
    ReleaseSRWLockExclusive(&g_logLock);
}

void LogClose() {
    AcquireSRWLockExclusive(&g_logLock);
    if (g_logFile != INVALID_HANDLE_VALUE) CloseHandle(g_logFile);
    g_logFile = INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&g_logLock);
}
