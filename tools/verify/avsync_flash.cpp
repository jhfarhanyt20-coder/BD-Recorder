/* avsync_flash <seconds>: A/V sync test signal. Once a second a square in the
 * middle of the screen turns white and a short 1 kHz beep plays at the same
 * moment. Record the screen meanwhile, then run mp4_verify --sync on the file:
 * it measures the delay between each flash and its beep in the recording. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdlib.h>
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

static bool g_white = false;

static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush(g_white ? RGB(255, 255, 255) : RGB(0, 0, 0));
        FillRect(dc, &r, b);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int) {
    int seconds = cmd && *cmd ? _wtoi(cmd) : 30;
    timeBeginPeriod(1);   /* this test process only; restored at exit */
    WNDCLASSW wc = {};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"AvSyncFlash";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"AvSyncFlash", L"", WS_POPUP | WS_VISIBLE,
                             sw / 2 - 150, sh / 2 - 150, 300, 300, nullptr, nullptr, inst, nullptr);

    /* 60 ms beep, 48 kHz mono 16-bit, ready before the loop starts */
    const int rate = 48000, n = rate * 60 / 1000;
    static short pcm[48000];
    for (int i = 0; i < n; i++) pcm[i] = (short)(20000 * sin(2 * 3.14159265 * 1000 * i / rate));
    WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 1, (DWORD)rate, (DWORD)rate * 2, 2, 16, 0 };
    HWAVEOUT wo = nullptr;
    waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL);
    WAVEHDR hdr = {};
    hdr.lpData = (LPSTR)pcm;
    hdr.dwBufferLength = n * 2;
    waveOutPrepareHeader(wo, &hdr, sizeof(hdr));

    ULONGLONG start = GetTickCount64() + 1000;
    int k = 0;
    MSG msg;
    while (GetTickCount64() < start + (ULONGLONG)seconds * 1000) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        ULONGLONG now = GetTickCount64();
        if (now >= start + (ULONGLONG)k * 1000) {
            g_white = true;
            InvalidateRect(h, nullptr, FALSE);
            UpdateWindow(h);
            waveOutReset(wo);
            waveOutWrite(wo, &hdr, sizeof(hdr));
            k++;
        } else if (g_white && now >= start + (ULONGLONG)(k - 1) * 1000 + 150) {
            g_white = false;
            InvalidateRect(h, nullptr, FALSE);
            UpdateWindow(h);
        }
        Sleep(1);
    }
    waveOutReset(wo);
    waveOutUnprepareHeader(wo, &hdr, sizeof(hdr));
    waveOutClose(wo);
    DestroyWindow(h);
    timeEndPeriod(1);
    return 0;
}
