#include "window_list.h"
#include <dwmapi.h>
#include <string.h>

void ProcessNameOf(HWND h, WCHAR *out, int cch) {
    out[0] = 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return;
    WCHAR path[MAX_PATH];
    DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
        const WCHAR *s = wcsrchr(path, L'\\');
        wcsncpy_s(out, cch, s ? s + 1 : path, _TRUNCATE);
    }
    CloseHandle(p);
}

static bool Pickable(HWND h) {
    if (!IsWindowVisible(h)) return false;
    if (GetWindow(h, GW_OWNER)) return false;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    BOOL cloaked = FALSE;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (cloaked) return false;
    if (GetWindowTextLengthW(h) == 0) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return false;
    WCHAR cls[64];
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"Shell_TrayWnd")) return false;
    RECT r;
    GetWindowRect(h, &r);
    return (r.right - r.left) >= 100 && (r.bottom - r.top) >= 100;
}

struct ListCtx { WinInfo *out; int max, n; };

static BOOL CALLBACK EnumProc(HWND h, LPARAM lp) {
    ListCtx *c = (ListCtx *)lp;
    if (c->n >= c->max || !Pickable(h)) return TRUE;
    WinInfo &w = c->out[c->n];
    w.hwnd = h;
    GetWindowTextW(h, w.title, 256);
    ProcessNameOf(h, w.exe, MAX_PATH);
    c->n++;
    return TRUE;
}

int ListWindows(WinInfo *out, int max) {
    ListCtx c = { out, max, 0 };
    EnumWindows(EnumProc, (LPARAM)&c);
    return c.n;
}

HWND FindTargetWindow(const WCHAR *exe, const WCHAR *title) {
    if (!exe || !*exe) return nullptr;
    static WinInfo list[256];
    int n = ListWindows(list, 256);
    HWND best = nullptr;
    long bestArea = -1;
    for (int i = 0; i < n; i++) {
        if (_wcsicmp(list[i].exe, exe) != 0) continue;
        RECT r;
        GetWindowRect(list[i].hwnd, &r);
        long area = (r.right - r.left) * (r.bottom - r.top);
        if (title && *title && wcscmp(list[i].title, title) == 0) area += 100000000;   /* same title wins */
        if (area > bestArea) { bestArea = area; best = list[i].hwnd; }
    }
    return best;
}
