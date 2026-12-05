#include "perf.h"
#include <pdh.h>
#include <pdhmsg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static PDH_HQUERY g_q;
static PDH_HCOUNTER g_c3d, g_cEnc, g_cOwn;
static ULONGLONG g_lastWall, g_lastCpu;

static ULONGLONG Ft(const FILETIME &f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }

static ULONGLONG OwnCpu() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return Ft(k) + Ft(u);
}

bool PerfOpen() {
    g_lastCpu = OwnCpu();
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    g_lastWall = Ft(now);
    if (PdhOpenQueryW(nullptr, 0, &g_q) != ERROR_SUCCESS) { g_q = nullptr; return false; }
    WCHAR own[96];
    swprintf(own, 96, L"\\GPU Engine(pid_%lu_*)\\Utilization Percentage", GetCurrentProcessId());
    bool ok = PdhAddEnglishCounterW(g_q, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &g_c3d) == ERROR_SUCCESS;
    PdhAddEnglishCounterW(g_q, L"\\GPU Engine(*engtype_VideoEncode)\\Utilization Percentage", 0, &g_cEnc);
    PdhAddEnglishCounterW(g_q, own, 0, &g_cOwn);
    PdhCollectQueryData(g_q);
    if (!ok) { PdhCloseQuery(g_q); g_q = nullptr; }
    return ok;
}

/* sum of every instance of a wildcard counter, capped at 100 */
static double Sum(PDH_HCOUNTER c) {
    if (!c) return 0;
    DWORD size = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &count, nullptr) != PDH_MORE_DATA || !size) return 0;
    PDH_FMT_COUNTERVALUE_ITEM_W *items = (PDH_FMT_COUNTERVALUE_ITEM_W *)malloc(size);
    double s = 0;
    if (items && PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &count, items) == ERROR_SUCCESS)
        for (DWORD i = 0; i < count; i++)
            if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)
                s += items[i].FmtValue.doubleValue;
    free(items);
    return s > 100 ? 100 : s;
}

void PerfSample(PerfNow *p) {
    ZeroMemory(p, sizeof(*p));
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULONGLONG wall = Ft(now), cpu = OwnCpu();
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    if (wall > g_lastWall) p->cpu = (double)(cpu - g_lastCpu) / (wall - g_lastWall) / si.dwNumberOfProcessors * 100.0;
    g_lastWall = wall;
    g_lastCpu = cpu;
    if (g_q && PdhCollectQueryData(g_q) == ERROR_SUCCESS) {
        p->haveGpu = true;
        p->gpu3d = Sum(g_c3d);
        p->gpuEncode = Sum(g_cEnc);
        p->ownGpu = Sum(g_cOwn);
    }
}

void PerfClose() {
    if (g_q) PdhCloseQuery(g_q);
    g_q = nullptr;
}
