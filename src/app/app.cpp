/*
 * BD Recorder - lightweight game & screen recorder (BD Gaming Suite).
 * Tray app: hotkeys start/stop recording, Instant Replay saves the last N
 * seconds, screenshot, mic mute. Settings window in the BD DPI style.
 * The recording itself runs on the GPU (see src/recorder); this file is UI.
 * Nothing in Windows is changed; the only system entry is "Start with Windows"
 * (HKCU Run key), which the user turns on or off.
 */
#include "../recorder/recorder.h"
#include "../capture/window_list.h"
#include "../version.h"
#include "ui.h"
#include "perf.h"
#include "update.h"
#include <windowsx.h>
#include <shlobj.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <dwmapi.h>
#include <stdio.h>

/* ================================================================ ids */
#define WM_TRAY      (WM_APP + 1)
#define WM_APPQUIT   (WM_APP + 2)
#define WM_JOBDONE   (WM_APP + 3)   /* wp: HRESULT ok, lp: job kind */
#define WM_HOOKKEY   (WM_APP + 4)   /* wp: action from the keyboard hook */
#define WM_UPDCHECK  (WM_APP + 5)
#define WM_UPDDONE   (WM_APP + 6)
#define WM_EDITDONE  (WM_APP + 7)

enum { ACT_RECORD = 1, ACT_REPLAYSAVE, ACT_REPLAYTOGGLE, ACT_SHOT, ACT_MIC, ACT_COUNT };
enum { JOB_FILE = 1, JOB_REPLAY = 2 };
enum { TM_UI = 1, TM_PERF = 2, TM_UPDATE = 3, TM_MSG = 4, TM_OSD = 5 };
enum { ID_SHOW = 1001, ID_RECORD, ID_REPLAYSAVE, ID_REPLAYTOGGLE, ID_SHOT, ID_FOLDER, ID_EXIT };

static const REAL W = 880, H = 600, NAVW = 200, CX = 224, CR = 856;
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

/* ================================================================ state */
static HINSTANCE g_inst;
static HWND g_wnd, g_dotWnd, g_osdWnd;
static HICON g_icon, g_iconSm, g_iconRec;
static NOTIFYICONDATAW g_nid;
static WCHAR g_ini[MAX_PATH], g_exe[MAX_PATH], g_dataDir[MAX_PATH];
static double g_ui = 1.0;
static ULONG_PTR g_gdip;

static Settings g_set;
static HwInfo g_hw;
static WCHAR g_gpuName[128];
static WCHAR g_encNames[8][128];
static int g_encCount;

static Recorder *g_rec;
static bool g_recording, g_busy, g_micMuted, g_restartPending;
static ULONGLONG g_recStartTick;
static WCHAR g_curFile[MAX_PATH], g_lastFile[MAX_PATH];
static WCHAR g_msg[200];            /* short status line on Home */
static bool g_msgErr;
static bool g_hkOk[ACT_COUNT];      /* RegisterHotKey worked */
static PerfNow g_perf;
static bool g_perfOpen;
static FILE *g_perfLog;

/* updates */
static char g_updTags[UPD_MAX_TAGS * 16], g_updFetched[UPD_MAX_TAGS * 16], g_updLatest[40];
static int g_updBehind, g_updState;   /* 0 idle, 1 downloading, 2 failed */
static bool g_updChecking, g_updChecked, g_updFailed;
static WCHAR g_updFile[MAX_PATH];

/* UI */
static int g_tab, g_hover, g_drag, g_capHk;
struct Hit { int id; Box b; };
static Hit g_hits[300];
static int g_nhits;
static HWND g_edit;
static WNDPROC g_editOld;
static HFONT g_editFont;
static HHOOK g_kbHook;
static bool g_elevated;             /* this process runs as administrator */
static bool g_adminSeen;            /* an admin window was in front (keys cannot reach us) */
static bool g_adminWarned;
static WCHAR g_adminApp[MAX_PATH];
static HWINEVENTHOOK g_fgHook;
#define WM_REHOOK (WM_USER + 1)     /* hook thread: install the keyboard hook again */
static DWORD g_hookTid;
static HANDLE g_hookThread;

/* hit ids */
enum {
    H_MIN = 1, H_CLOSE, H_TAB = 10,
    H_RECBTN = 100, H_REPLAYSAVE, H_REPLAYTOGGLE, H_SHOT, H_FOLDER, H_MIC, H_OPENLAST, H_SHOWLAST,
    H_PRESET = 120, H_RES = 130, H_FPS = 140, H_RC = 150, H_BITRATE = 160, H_QP, H_KEYF = 170, H_SPEED = 180, H_ENCODER = 190,
    H_SRC = 200, H_MONITOR = 205, H_WINDOW, H_CURSOR,
    H_SYS = 220, H_SYSVOL, H_MICON, H_MICDEV, H_MICVOL, H_MICCLEAN, H_MICNOISE = 230,
    H_HK = 240, H_HOOK = 250,
    H_REPLAYON = 260, H_REPLAYSEC,
    H_OUTDIR = 270, H_OPENDIR, H_PATTERN, H_LOGDIR, H_OPENLOGDIR,
    H_SOUNDS = 280, H_NOTIFY, H_DOT, H_STARTUP, H_PERFLOG, H_OPENLOG, H_UPDATE, H_ADMIN,
};

static const WCHAR *kTabs[] = { L"Home", L"Video", L"Capture", L"Audio", L"Hotkeys", L"Instant Replay", L"Output", L"General" };
static const WCHAR *kTabIcons[] = { IC_HOME, IC_VIDEO, IC_MONITOR, IC_AUDIO, IC_KEYBOARD, IC_REPLAY, IC_FOLDER, IC_SETTINGS };
static const int kNumTabs = 8;

/* ================================================================ helpers */
static void Redraw() { if (g_wnd) InvalidateRect(g_wnd, nullptr, FALSE); }

static void Notify(DWORD col, const WCHAR *title, const WCHAR *sub, UINT ms = 1000);

static void SetStatus(bool err, const WCHAR *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vswprintf(g_msg, 200, fmt, ap);
    va_end(ap);
    g_msgErr = err;
    SetTimer(g_wnd, TM_MSG, 8000, nullptr);
    if (err) Notify(COL_RED, L"BD Recorder", g_msg, 3000);   /* problems: seen in a game too, a bit longer */
    Redraw();
}

static void Sound(int id) {
    if (g_set.sounds) PlaySoundW(MAKEINTRESOURCEW(id), g_inst, SND_RESOURCE | SND_ASYNC | SND_NODEFAULT);
}

/* BD Recorder's own notification (like BD DPI's): a small card in the bottom-right
 * corner of the recorded monitor, gone after about a second. A click-through
 * layered window, never in the recording (excluded from capture, Windows 10 2004+). */
static void Notify(DWORD col, const WCHAR *title, const WCHAR *sub, UINT ms) {
    if (!g_set.notifications || !g_osdWnd) return;
    const int LW = 300, LH = 64;
    int w = (int)(LW * g_ui), h = (int)(LH * g_ui);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    MonitorTarget m;
    DXGI_OUTPUT_DESC od;
    if (SUCCEEDED(FindMonitor(g_set.monitor, &m)) && SUCCEEDED(m.output->GetDesc(&od))) {
        MONITORINFO mi = { sizeof(mi) };
        if (GetMonitorInfoW(od.Monitor, &mi)) wa = mi.rcWork;
    }
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, dib);
    {
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAlias);
        g.Clear(Color(0, 0, 0, 0));
        g.ScaleTransform((REAL)g_ui, (REAL)g_ui);
        FillRR(g, C(0x0A0A0C, 245), 0, 0, LW, LH, 12);
        LineRR(g, C(col, 170), .5f, .5f, LW - 1, LH - 1, 12, 1.2f);
        SolidBrush dot(C(col));
        g.FillEllipse(&dot, 18.0f, 26.0f, 12.0f, 12.0f);
        Txt(g, title, 42, 7, LW - 54, 30, 19, C(COL_TEXT), AL_L, F_HEAD);
        Txt(g, sub, 42, 36, LW - 54, 20, 11.5f, C(COL_DIM), AL_L, F_NUM);
    }
    POINT dst = { wa.right - w - (int)(16 * g_ui), wa.bottom - h - (int)(16 * g_ui) }, src = { 0, 0 };
    SIZE sz = { w, h };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_osdWnd, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    SetWindowPos(g_osdWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetTimer(g_wnd, TM_OSD, ms, nullptr);
}

static void OutDir(WCHAR *dir) {
    if (g_set.outDir[0]) { wcscpy_s(dir, MAX_PATH, g_set.outDir); return; }
    SHGetFolderPathW(nullptr, CSIDL_MYVIDEO, nullptr, 0, dir);
    wcscat_s(dir, MAX_PATH, L"\\BD Recorder");
}

/* log.txt and perf.log: "Logs" inside the output folder unless the user picked a folder.
 * Never AppData or Temp, so PC cleaners do not delete them. */
static void LogDir(WCHAR *dir) {
    if (g_set.logDir[0]) wcscpy_s(dir, MAX_PATH, g_set.logDir);
    else {
        OutDir(dir);
        wcscat_s(dir, MAX_PATH, L"\\Logs");
    }
}

static void OpenLog() {
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    LogDir(dir);
    SHCreateDirectoryExW(nullptr, dir, nullptr);
    swprintf(path, MAX_PATH, L"%s\\log.txt", dir);
    WIN32_FILE_ATTRIBUTE_DATA fa;   /* keep it small: start over past 1 MB */
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 1024 * 1024) DeleteFileW(path);
    LogClose();
    LogOpen(path, false);
}

static void Fmt(WCHAR *out, int cch, double sec) {
    int s = (int)sec;
    if (s >= 3600) swprintf(out, cch, L"%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else swprintf(out, cch, L"%02d:%02d", s / 60, s % 60);
}

static HWND TargetWindow() {
    if (g_set.captureMode != 1) return nullptr;
    return FindTargetWindow(g_set.windowExe, g_set.windowTitle);
}

/* {app}: the captured program, else the program in front */
static void AppName(WCHAR *out, int cch) {
    out[0] = 0;
    HWND h = g_set.captureMode == 1 ? TargetWindow() : GetForegroundWindow();
    if (h && h != g_wnd) ProcessNameOf(h, out, cch);
    WCHAR *dot = wcsrchr(out, L'.');
    if (dot) *dot = 0;
}

static void NewPath(WCHAR *path, const WCHAR *prefix, const WCHAR *ext) {
    WCHAR dir[MAX_PATH], name[160], app[MAX_PATH];
    OutDir(dir);
    SHCreateDirectoryExW(nullptr, dir, nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    AppName(app, MAX_PATH);
    if (prefix) {
        WCHAR pat[160];
        swprintf(pat, 160, L"%s_{date}_{time}", prefix);
        ExpandFileName(pat, t, app, name, 160);
    } else ExpandFileName(g_set.namePattern, t, app, name, 160);
    swprintf(path, MAX_PATH, L"%s\\%s%s", dir, name, ext);
    for (int i = 2; GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && i < 1000; i++)
        swprintf(path, MAX_PATH, L"%s\\%s_%d%s", dir, name, i, ext);
}

static double FreeGB() {
    WCHAR dir[MAX_PATH];
    OutDir(dir);
    SHCreateDirectoryExW(nullptr, dir, nullptr);
    ULARGE_INTEGER free;
    if (!GetDiskFreeSpaceExW(dir, &free, nullptr, nullptr)) return -1;
    return free.QuadPart / 1073741824.0;
}

static VideoConfig Video() { return ResolveVideo(g_set, g_hw); }

static void SaveAll() { SaveSettings(g_ini, &g_set); }

/* ================================================================ engine */
static bool EngineNeeded() { return g_recording || g_set.replayEnabled; }

static bool StartEngine() {
    if (g_rec->Running()) return true;
    EngineOptions o = {};
    o.monitor = g_set.monitor;
    o.window = TargetWindow();
    if (g_set.captureMode == 1 && !o.window) {
        SetStatus(true, L"The window to record (%s) is not open. Open it, or switch Capture to Full screen.",
               g_set.windowExe[0] ? g_set.windowExe : L"none chosen");
        Sound(207);
        return false;
    }
    o.video = ResolveVideo(g_set, g_hw);
    wcscpy_s(o.encoder, g_set.encoder);
    o.cursor = g_set.cursor;
    o.sysAudio = g_set.sysAudio;
    o.sysVolume = g_set.sysVolume;
    o.mic = g_set.mic;
    wcscpy_s(o.micDevice, g_set.micDevice);
    o.micVolume = g_set.micVolume;
    o.micClean = g_set.micClean;
    o.micNoise = g_set.micNoise;
    o.micMuted = g_micMuted;
    o.replaySeconds = g_set.replayEnabled ? g_set.replaySeconds : 0;
    HRESULT hr = g_rec->Start(o);
    if (FAILED(hr)) {
        if (!g_hw.hwEncoder)
            SetStatus(true, L"No hardware video encoder found on this PC (Intel Quick Sync / NVIDIA NVENC / AMD). Update the graphics driver.");
        else {
            WCHAR ld[MAX_PATH];
            LogDir(ld);
            SetStatus(true, L"Could not start the recorder (error 0x%08lX). See log.txt in %s.", (unsigned long)hr, ld);
        }
        Sound(207);
        return false;
    }
    if (g_set.perfLog) {
        WCHAR p[MAX_PATH];
        WCHAR ld[MAX_PATH];
        LogDir(ld);
        swprintf(p, MAX_PATH, L"%s\\perf.log", ld);
        g_perfLog = _wfopen(p, L"a, ccs=UTF-8");
        if (g_perfLog) {
            SYSTEMTIME t;
            GetLocalTime(&t);
            RecStats st;
            g_rec->GetStats(&st);
            fwprintf(g_perfLog, L"\n# %04u-%02u-%02u %02u:%02u:%02u  %dx%d @ %d fps  %s\n# time  cpu%%  gpu3d%%  encode%%  own_gpu%%  frames  dropped  late  queue\n",
                     t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, st.outW, st.outH, st.fps, st.encoder);
        }
    }
    SetTimer(g_wnd, TM_PERF, 2000, nullptr);
    SetTimer(g_wnd, TM_UI, 500, nullptr);
    return true;
}

static void StopEngine() {
    if (!g_rec->Running()) return;
    g_rec->Stop();
    KillTimer(g_wnd, TM_PERF);
    if (g_perfLog) { fclose(g_perfLog); g_perfLog = nullptr; }
}

/* make the engine match the settings (only when no file is being written) */
static void EngineSync() {
    if (g_busy) return;
    if (g_recording) { g_restartPending = true; return; }
    if (g_restartPending && g_rec->Running()) { StopEngine(); g_restartPending = false; }
    g_restartPending = false;
    if (EngineNeeded()) StartEngine();
    else StopEngine();
}

static void SettingsChanged() {
    ClampSettings(&g_set);
    SaveAll();
    if (g_rec->Running()) g_restartPending = true;
    EngineSync();
    Redraw();
}

/* ================================================================ tray / dot */
static void UpdateTray() {
    g_nid.uFlags = NIF_TIP | NIF_ICON;
    g_nid.hIcon = g_recording ? g_iconRec : g_iconSm;
    if (g_recording) swprintf(g_nid.szTip, 128, L"BD Recorder  |  Recording");
    else if (g_set.replayEnabled && g_rec->Running()) swprintf(g_nid.szTip, 128, L"BD Recorder  |  Instant Replay on");
    else swprintf(g_nid.szTip, 128, L"BD Recorder  |  Ready");
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

static HICON MakeRecIcon() {
    int s = GetSystemMetrics(SM_CXSMICON);
    Bitmap bmp(s, s, PixelFormat32bppARGB);
    {
        Graphics g(&bmp);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.Clear(Color(0, 0, 0, 0));
        SolidBrush bg(C(0x0A0A0C));
        g.FillEllipse(&bg, 0.0f, 0.0f, (REAL)s - 1, (REAL)s - 1);
        SolidBrush r(C(COL_RED));
        REAL m = s * 0.18f;
        g.FillEllipse(&r, m, m, s - 2 * m - 1, s - 2 * m - 1);
    }
    HICON h = nullptr;
    bmp.GetHICON(&h);
    return h;
}

/* small "REC 00:12" overlay; excluded from the recording itself (Windows 10 2004+) */
static void UpdateDot() {
    bool show = g_set.recDot && g_recording;
    if (!show) { ShowWindow(g_dotWnd, SW_HIDE); return; }
    int w = (int)(118 * g_ui), h = (int)(34 * g_ui);
    MonitorTarget m;
    RECT mr = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (SUCCEEDED(FindMonitor(g_set.monitor, &m))) {
        DXGI_OUTPUT_DESC od;
        if (SUCCEEDED(m.output->GetDesc(&od))) mr = od.DesktopCoordinates;
    }
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, dib);
    {
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAlias);
        g.Clear(Color(0, 0, 0, 0));
        g.ScaleTransform((REAL)g_ui, (REAL)g_ui);
        FillRR(g, C(0x0A0A0C, 200), 0, 0, 118, 34, 17);
        bool blink = (GetTickCount64() / 500) % 2 == 0;
        SolidBrush r(C(COL_RED, blink ? 255 : 120));
        g.FillEllipse(&r, 12.0f, 11.0f, 12.0f, 12.0f);
        WCHAR t[32], b[40];
        RecStats st;
        g_rec->GetStats(&st);
        Fmt(t, 32, st.recSeconds);
        swprintf(b, 40, L"REC %s", t);
        Txt(g, b, 30, 0, 86, 34, 14, C(COL_TEXT), AL_L, F_NUM, FontStyleBold);
    }
    POINT dst = { mr.left + (int)(16 * g_ui), mr.top + (int)(16 * g_ui) }, src = { 0, 0 };
    SIZE sz = { w, h };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_dotWnd, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    SetWindowPos(g_dotWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

/* ================================================================ actions */
struct Job { int kind; WCHAR path[MAX_PATH]; };

static DWORD WINAPI JobThread(void *p) {
    Job *j = (Job *)p;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT hr = j->kind == JOB_FILE ? g_rec->StopFile() : g_rec->SaveReplay(j->path);
    CoUninitialize();
    PostMessageW(g_wnd, WM_JOBDONE, (WPARAM)hr, (LPARAM)j->kind);
    delete j;
    return 0;
}

static void RunJob(int kind, const WCHAR *path) {
    Job *j = new Job();
    j->kind = kind;
    wcscpy_s(j->path, path ? path : L"");
    HANDLE t = CreateThread(nullptr, 0, JobThread, j, 0, nullptr);
    if (t) CloseHandle(t);
    else { delete j; PostMessageW(g_wnd, WM_JOBDONE, (WPARAM)E_FAIL, kind); }
}

static void StartRecording() {
    if (g_recording || g_busy) return;
    double gb = FreeGB();
    if (gb >= 0 && gb < 1.0) {
        SetStatus(true, L"Less than 1 GB free in the output folder. Free some space or pick another folder (Output).");
        Sound(207);
        return;
    }
    if (g_restartPending) { StopEngine(); g_restartPending = false; }
    if (!StartEngine()) return;
    NewPath(g_curFile, nullptr, L".mp4");
    if (FAILED(g_rec->StartFile(g_curFile))) { SetStatus(true, L"Could not start the file."); Sound(207); EngineSync(); return; }
    g_recording = true;
    g_recStartTick = GetTickCount64();
    Sound(201);
    {
        WCHAR hk[64], sub[96];
        FormatHotkey(g_set.hkRecord, hk, 64);
        swprintf(sub, 96, L"%s stops and saves", hk);
        Notify(COL_RED, L"Recording", sub);
    }
    SetStatus(false, L"Recording to %s", wcsrchr(g_curFile, L'\\') + 1);
    if (gb >= 0 && gb < 5) SetStatus(true, L"Recording, but only %.1f GB free in the output folder.", gb);
    UpdateTray();
    UpdateDot();
    SetTimer(g_wnd, TM_UI, 500, nullptr);
}

static void StopRecording() {
    if (!g_recording || g_busy) return;
    g_recording = false;
    g_busy = true;
    Sound(202);
    Notify(COL_DIM, L"Stopped", L"Saving the video...");
    SetStatus(false, L"Saving...");
    UpdateTray();
    UpdateDot();
    RunJob(JOB_FILE, nullptr);
}

static void ToggleRecording() { if (g_recording) StopRecording(); else StartRecording(); }

static void SaveReplay() {
    if (!g_set.replayEnabled) { SetStatus(true, L"Instant Replay is off. Turn it on first (Alt+Shift+F10 by default)."); Sound(207); return; }
    if (!g_rec->Running() || g_busy) return;
    WCHAR p[MAX_PATH];
    NewPath(p, L"BD-Replay", L".mp4");
    wcscpy_s(g_lastFile, p);
    g_busy = true;
    SetStatus(false, L"Saving replay...");
    RunJob(JOB_REPLAY, p);
}

static void ToggleReplay() {
    if (g_busy) return;
    g_set.replayEnabled = !g_set.replayEnabled;
    SaveAll();
    if (g_rec->Running() && g_recording) g_rec->SetReplay(g_set.replayEnabled ? g_set.replaySeconds : 0);
    else if (g_rec->Running() && g_set.replayEnabled) g_rec->SetReplay(g_set.replaySeconds);
    EngineSync();
    bool on = g_set.replayEnabled && g_rec->Running();
    if (g_set.replayEnabled && !on) { g_set.replayEnabled = false; SaveAll(); }
    Sound(on ? 205 : 206);
    {
        WCHAR hk[64], sub[96];
        FormatHotkey(g_set.hkReplaySave, hk, 64);
        swprintf(sub, 96, L"%s saves the last %d s", hk, g_set.replaySeconds);
        if (on) Notify(COL_GREEN, L"Instant Replay on", sub);
        else Notify(COL_DIM2, L"Instant Replay off", L"Nothing is kept in memory");
    }
    SetStatus(false, on ? L"Instant Replay is on." : L"Instant Replay is off.");
    UpdateTray();
    Redraw();
}

static void ToggleMic() {
    g_micMuted = !g_micMuted;
    g_rec->SetMicMuted(g_micMuted);
    Sound(208);
    SetStatus(false, g_micMuted ? L"Microphone muted." : L"Microphone on.");
    Notify(g_micMuted ? COL_RED : COL_GREEN, g_micMuted ? L"Mic muted" : L"Mic on", g_set.mic ? L"" : L"The mic is not recorded (Audio tab)");
}

static bool EncoderClsid(const WCHAR *mime, CLSID *clsid) {
    UINT n = 0, size = 0;
    GetImageEncodersSize(&n, &size);
    if (!size) return false;
    ImageCodecInfo *info = (ImageCodecInfo *)malloc(size);
    bool ok = false;
    if (info && GetImageEncoders(n, size, info) == Ok)
        for (UINT i = 0; i < n; i++)
            if (!wcscmp(info[i].MimeType, mime)) { *clsid = info[i].Clsid; ok = true; break; }
    free(info);
    return ok;
}

static void Screenshot() {
    RECT r = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    HWND tw = TargetWindow();
    if (tw) {
        if (FAILED(DwmGetWindowAttribute(tw, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(tw, &r);
    } else {
        MonitorTarget m;
        DXGI_OUTPUT_DESC od;
        if (SUCCEEDED(FindMonitor(g_set.monitor, &m)) && SUCCEEDED(m.output->GetDesc(&od))) r = od.DesktopCoordinates;
    }
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT);
    if (g_set.cursor) {
        CURSORINFO ci = { sizeof(ci) };
        ICONINFO ii;
        if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && GetIconInfo(ci.hCursor, &ii)) {
            DrawIconEx(mem, ci.ptScreenPos.x - r.left - (int)ii.xHotspot, ci.ptScreenPos.y - r.top - (int)ii.yHotspot, ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
            if (ii.hbmMask) DeleteObject(ii.hbmMask);
            if (ii.hbmColor) DeleteObject(ii.hbmColor);
        }
    }
    SelectObject(mem, old);
    WCHAR path[MAX_PATH];
    NewPath(path, L"BD-Shot", L".png");
    CLSID png;
    bool ok = false;
    {
        Bitmap b(bmp, nullptr);
        ok = EncoderClsid(L"image/png", &png) && b.Save(path, &png, nullptr) == Ok;
    }
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    if (ok) {
        Sound(204);
        wcscpy_s(g_lastFile, path);
        SetStatus(false, L"Screenshot saved: %s", wcsrchr(path, L'\\') + 1);
        Notify(COL_ACCENT, L"Screenshot saved", wcsrchr(path, L'\\') + 1);
    } else {
        Sound(207);
        SetStatus(true, L"Could not save the screenshot.");
    }
}

static void DoAction(int a) {
    switch (a) {
    case ACT_RECORD: ToggleRecording(); break;
    case ACT_REPLAYSAVE: SaveReplay(); break;
    case ACT_REPLAYTOGGLE: ToggleReplay(); break;
    case ACT_SHOT: Screenshot(); break;
    case ACT_MIC: ToggleMic(); break;
    }
}

/* ================================================================ hotkeys */
static Hotkey *HkOf(int a) {
    switch (a) {
    case ACT_RECORD: return &g_set.hkRecord;
    case ACT_REPLAYSAVE: return &g_set.hkReplaySave;
    case ACT_REPLAYTOGGLE: return &g_set.hkReplayToggle;
    case ACT_SHOT: return &g_set.hkScreenshot;
    default: return &g_set.hkMicMute;
    }
}

static void UnregisterAll() {
    for (int a = 1; a < ACT_COUNT; a++) UnregisterHotKey(g_wnd, a);
}

static DWORD g_lastVk;

static LRESULT CALLBACK KbProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) && !g_capHk) {
        KBDLLHOOKSTRUCT *k = (KBDLLHOOKSTRUCT *)lp;
        UINT mods = 0;
        if (GetAsyncKeyState(VK_MENU) & 0x8000) mods |= MOD_ALT;
        if (GetAsyncKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
        if (GetAsyncKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
        if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) mods |= MOD_WIN;
        bool repeat = k->vkCode == g_lastVk;   /* held key: act once */
        g_lastVk = k->vkCode;
        if (!repeat)
            for (int a = 1; a < ACT_COUNT; a++) {
                Hotkey *h = HkOf(a);
                if (h->vk && h->vk == k->vkCode && h->mods == mods) PostMessageW(g_wnd, WM_HOOKKEY, a, 0);
            }
    } else if (code == HC_ACTION && (wp == WM_KEYUP || wp == WM_SYSKEYUP)) {
        g_lastVk = 0;   /* released: the next press counts again */
    }
    return CallNextHookEx(g_kbHook, code, wp, lp);
}

/* The newest low-level hook is called first. Games / emulators that install their
 * own hook later (BlueStacks keymapping) could take a key before us, so the hook is
 * installed again each time another window comes to the front. */
static DWORD WINAPI HookThread(void *) {
    g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, g_inst, 0);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message == WM_REHOOK) {
            if (g_kbHook) UnhookWindowsHookEx(g_kbHook);
            g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, g_inst, 0);
        }
    }
    if (g_kbHook) UnhookWindowsHookEx(g_kbHook);
    g_kbHook = nullptr;
    return 0;
}

static void ApplyHotkeys() {
    UnregisterAll();
    if (g_hookThread) {
        PostThreadMessageW(g_hookTid, WM_QUIT, 0, 0);
        WaitForSingleObject(g_hookThread, 1000);
        CloseHandle(g_hookThread);
        g_hookThread = nullptr;
    }
    for (int a = 1; a < ACT_COUNT; a++) g_hkOk[a] = true;
    if (g_capHk) return;   /* while a hotkey is being typed, nothing is registered */
    if (g_set.keyboardHook) {
        g_hookThread = CreateThread(nullptr, 0, HookThread, nullptr, 0, &g_hookTid);
        return;
    }
    for (int a = 1; a < ACT_COUNT; a++) {
        Hotkey *h = HkOf(a);
        if (h->vk) g_hkOk[a] = RegisterHotKey(g_wnd, a, h->mods | MOD_NOREPEAT, h->vk) != 0;
    }
}

static bool IsModifier(UINT vk) {
    return vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN ||
           vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_LMENU || vk == VK_RMENU;
}

/* a key pressed while a hotkey box waits */
static void HotkeyTyped(UINT vk) {
    int a = g_capHk;
    if (IsModifier(vk)) return;
    if (vk == VK_ESCAPE) { g_capHk = 0; ApplyHotkeys(); Redraw(); return; }
    Hotkey nh = { 0, 0 };
    if (vk != VK_BACK && vk != VK_DELETE) {
        if (GetKeyState(VK_MENU) & 0x8000) nh.mods |= MOD_ALT;
        if (GetKeyState(VK_CONTROL) & 0x8000) nh.mods |= MOD_CONTROL;
        if (GetKeyState(VK_SHIFT) & 0x8000) nh.mods |= MOD_SHIFT;
        if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) nh.mods |= MOD_WIN;
        nh.vk = vk;
        WCHAR t[64];
        Hotkey back;
        FormatHotkey(nh, t, 64);
        if (!ParseHotkey(t, &back) || back.vk != vk) { SetStatus(true, L"That key cannot be used. Try another one."); return; }
        for (int b = 1; b < ACT_COUNT; b++)
            if (b != a && HkOf(b)->vk == nh.vk && HkOf(b)->mods == nh.mods) {
                SetStatus(true, L"%s is already used by another action.", t);
                return;
            }
    }
    *HkOf(a) = nh;
    g_capHk = 0;
    SaveAll();
    ApplyHotkeys();
    if (nh.vk && !g_set.keyboardHook && !g_hkOk[a]) SetStatus(true, L"Another program already uses this key. Pick another, or turn on the keyboard hook.");
    Redraw();
}

/* ================================================================ admin / startup */
static bool TokenElevated(HANDLE proc) {
    HANDLE t;
    if (!OpenProcessToken(proc, TOKEN_QUERY, &t)) return false;
    TOKEN_ELEVATION e = {};
    DWORD r = 0;
    bool el = GetTokenInformation(t, TokenElevation, &e, sizeof(e), &r) && e.TokenIsElevated;
    CloseHandle(t);
    return el;
}

/* does this window belong to a program running as administrator? */
static bool WindowIsAdmin(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    HANDLE t;
    bool admin;
    if (!OpenProcessToken(p, TOKEN_QUERY, &t)) admin = GetLastError() == ERROR_ACCESS_DENIED;   /* only admin tokens are closed to us */
    else {
        TOKEN_ELEVATION e = {};
        DWORD r = 0;
        admin = GetTokenInformation(t, TokenElevation, &e, sizeof(e), &r) && e.TokenIsElevated;
        CloseHandle(t);
    }
    CloseHandle(p);
    return admin;
}

/* start this exe again as administrator (Windows shows its admin prompt) */
static bool RelaunchAsAdmin(const WCHAR *args) {
    SHELLEXECUTEINFOW se = { sizeof(se) };
    se.lpVerb = L"runas";
    se.lpFile = g_exe;
    se.lpParameters = args;
    se.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&se) != FALSE;
}

static DWORD RunHidden(const WCHAR *cmdline) {
    WCHAR c[2048];
    wcsncpy_s(c, cmdline, _TRUNCATE);
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(nullptr, c, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return (DWORD)-1;
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

static bool TaskExists() { return RunHidden(L"schtasks.exe /Query /TN \"BD Recorder\"") == 0; }

static void XmlEscape(const WCHAR *in, WCHAR *out, int cch) {
    int n = 0;
    for (; *in && n < cch - 7; in++) {
        const WCHAR *r = *in == L'&' ? L"&amp;" : *in == L'<' ? L"&lt;" : *in == L'>' ? L"&gt;" : nullptr;
        if (r) while (*r) out[n++] = *r++;
        else out[n++] = *in;
    }
    out[n] = 0;
}

/* logon task with "highest privileges": starts BD Recorder as admin with no prompt at every logon.
 * Runs on battery too and never times out (schtasks' own defaults would stop it). */
static bool CreateAdminTask() {
    WCHAR user[256], exe[MAX_PATH * 2], uesc[300], tmp[MAX_PATH], xmlPath[MAX_PATH];
    DWORD n = 256;
    if (!GetUserNameW(user, &n)) return false;
    WCHAR dom[256] = L"";
    DWORD dn = 256;
    GetEnvironmentVariableW(L"USERDOMAIN", dom, dn);
    WCHAR full[520];
    swprintf(full, 520, L"%s\\%s", dom, user);
    XmlEscape(full, uesc, 300);
    XmlEscape(g_exe, exe, MAX_PATH * 2);
    static WCHAR xml[4096];
    swprintf(xml, 4096,
             L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
             L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
             L"<RegistrationInfo><Description>Starts BD Recorder in the tray as administrator (so hotkeys work over admin games/emulators).</Description></RegistrationInfo>\r\n"
             L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>%s</UserId></LogonTrigger></Triggers>\r\n"
             L"<Principals><Principal id=\"Author\"><UserId>%s</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
             L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
             L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>7</Priority></Settings>\r\n"
             L"<Actions Context=\"Author\"><Exec><Command>%s</Command><Arguments>/tray</Arguments></Exec></Actions>\r\n"
             L"</Task>\r\n", uesc, uesc, exe);
    GetTempPathW(MAX_PATH, tmp);
    swprintf(xmlPath, MAX_PATH, L"%sbdrec_task.xml", tmp);
    HANDLE f = CreateFileW(xmlPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w;
    WORD bom = 0xFEFF;
    WriteFile(f, &bom, 2, &w, nullptr);
    WriteFile(f, xml, (DWORD)wcslen(xml) * 2, &w, nullptr);
    CloseHandle(f);
    WCHAR cmd[MAX_PATH + 80];
    swprintf(cmd, MAX_PATH + 80, L"schtasks.exe /Create /TN \"BD Recorder\" /XML \"%s\" /F", xmlPath);
    bool ok = RunHidden(cmd) == 0;
    DeleteFileW(xmlPath);
    LogF("Admin logon task %s", ok ? "created" : "could not be created");
    return ok;
}

static bool RunKeyOn() {
    HKEY k;
    bool on = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        on = RegQueryValueExW(k, L"BD Recorder", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
        RegCloseKey(k);
    }
    return on;
}

static bool StartupOn() { return RunKeyOn() || TaskExists(); }

static void SetRunKey(bool on) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    if (on) {
        WCHAR v[MAX_PATH + 16];
        swprintf(v, MAX_PATH + 16, L"\"%s\" /tray", g_exe);
        RegSetValueExW(k, L"BD Recorder", 0, REG_SZ, (BYTE *)v, (DWORD)(wcslen(v) + 1) * 2);
    } else RegDeleteValueW(k, L"BD Recorder");
    RegCloseKey(k);
}

/* "Start with Windows": a Run entry normally; as admin, a logon task (no admin prompt at logon) */
static void SetStartup(bool on) {
    if (g_set.runAsAdmin && g_elevated) {
        SetRunKey(false);
        if (on) { if (!CreateAdminTask()) SetRunKey(true); }
        else if (TaskExists()) RunHidden(L"schtasks.exe /Delete /TN \"BD Recorder\" /F");
    } else {
        if (g_elevated && TaskExists()) RunHidden(L"schtasks.exe /Delete /TN \"BD Recorder\" /F");
        SetRunKey(on);
    }
}

/* a new window came to the front */
static void CALLBACK ForegroundChanged(HWINEVENTHOOK, DWORD, HWND h, LONG, LONG, DWORD, DWORD) {
    if (g_hookThread) PostThreadMessageW(g_hookTid, WM_REHOOK, 0, 0);
    if (g_elevated || !h || h == g_wnd) return;
    if (!WindowIsAdmin(h)) return;
    ProcessNameOf(h, g_adminApp, MAX_PATH);
    if (!g_adminApp[0]) wcscpy_s(g_adminApp, L"A program");
    bool first = !g_adminSeen;
    g_adminSeen = true;
    if (first) LogF("%ls runs as administrator: hotkeys cannot reach BD Recorder while it is in front", g_adminApp);
    if (!g_adminWarned && !g_set.runAsAdmin) {
        g_adminWarned = true;
        /* one important message, shown even when notifications are off */
        NOTIFYICONDATAW n = g_nid;
        n.uFlags = NIF_INFO;
        n.dwInfoFlags = NIIF_WARNING;
        swprintf(n.szInfoTitle, 64, L"Hotkeys blocked by %s", g_adminApp);
        swprintf(n.szInfo, 256, L"%s runs as administrator, so Windows hides its keys from BD Recorder. Click here and turn on \"Run as administrator\".", g_adminApp);
        Shell_NotifyIconW(NIM_MODIFY, &n);
        SetStatus(true, L"%s runs as administrator: hotkeys can't reach BD Recorder while it is in front. Turn on General > Run as administrator.", g_adminApp);
    }
    Redraw();
}

/* ================================================================ updates */
static DWORD WINAPI UpdCheckThread(void *) {
    bool ok = UpdFetchTags(g_updFetched, sizeof(g_updFetched));
    PostMessageW(g_wnd, WM_UPDCHECK, ok, 0);
    return 0;
}
static void CheckForUpdates() {
    if (g_updChecking) return;
    g_updChecking = true;
    HANDLE t = CreateThread(nullptr, 0, UpdCheckThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t); else g_updChecking = false;
}
static DWORD WINAPI UpdDownloadThread(void *) {
    bool ok = UpdDownload(g_updLatest, g_updFile, MAX_PATH);
    PostMessageW(g_wnd, WM_UPDDONE, ok, 0);
    return 0;
}

/* ================================================================ painting */
static void AddHit(int id, REAL x, REAL y, REAL w, REAL h) {
    if (g_nhits < 300) g_hits[g_nhits++] = { id, { x, y, w, h } };
}

static int HitTest(REAL x, REAL y) {
    for (int i = g_nhits - 1; i >= 0; i--) if (In(g_hits[i].b, x, y)) return g_hits[i].id;
    return 0;
}

static void Section(Graphics &g, const WCHAR *title, REAL y) {
    Txt(g, title, CX, y, 400, 22, 12, C(COL_DIM), AL_L, F_HEAD);
}

static void Label(Graphics &g, const WCHAR *label, const WCHAR *sub, REAL y, REAL h = 40, REAL w = 224) {
    if (sub) {
        Txt(g, label, CX, y + 2, w, h / 2, 14, C(COL_TEXT));
        Txt(g, sub, CX, y + h / 2 - 2, w, h / 2, 11, C(COL_DIM2));
    } else Txt(g, label, CX, y, w, h, 14, C(COL_TEXT));
}

/* chips: a row of choices; disabled bit i = (dis >> i) & 1 */
static void Chips(Graphics &g, REAL y, int idBase, const WCHAR **labels, int n, int sel, unsigned dis = 0, REAL x0 = CX + 230, REAL cw = 0) {
    REAL avail = CR - x0, gap = 6;
    if (cw <= 0) cw = (avail - gap * (n - 1)) / n;
    if (cw > 96) cw = 96;
    for (int i = 0; i < n; i++) {
        REAL x = x0 + i * (cw + gap);
        bool d = (dis >> i) & 1, s = i == sel, hv = g_hover == idBase + i;
        FillRR(g, s ? C(COL_ACCENT, 40) : C(hv && !d ? COL_CARD2 : COL_CARD), x, y + 6, cw, 28, 7);
        LineRR(g, s ? C(COL_ACCENT) : C(COL_LINE), x + .5f, y + 6.5f, cw - 1, 27, 7);
        Txt(g, labels[i], x, y + 6, cw, 28, 12.5f, d ? C(COL_DIM2) : s ? C(COL_ACCENT) : C(COL_TEXT), AL_C, F_HEAD);
        if (!d) AddHit(idBase + i, x, y + 6, cw, 28);
    }
}

static void ToggleRow(Graphics &g, REAL y, int id, const WCHAR *label, const WCHAR *sub, bool on) {
    Label(g, label, sub, y, 40, CR - CX - 60);   /* the toggle sits at the far right: room for the text */
    Toggle(g, CR - 44, y + 9, on, g_hover == id);
    AddHit(id, CX, y, CR - CX, 40);
}

static void SliderRow(Graphics &g, REAL y, int id, const WCHAR *label, const WCHAR *value, double frac) {
    Label(g, label, nullptr, y);
    REAL x0 = CX + 230, x1 = CR - 150;
    frac = frac < 0 ? 0 : frac > 1 ? 1 : frac;
    FillRR(g, C(0x24242A), x0, y + 18, x1 - x0, 4, 2);
    FillRR(g, C(COL_ACCENT), x0, y + 18, (REAL)((x1 - x0) * frac), 4, 2);
    SolidBrush k(C(g_hover == id || g_drag == id ? 0xFFFFFF : 0xDADAE2));
    g.FillEllipse(&k, (REAL)(x0 + (x1 - x0) * frac - 8), y + 12, 16.0f, 16.0f);
    Txt(g, value, x1 + 12, y, CR - x1 - 12, 40, 12.5f, C(COL_TEXT), AL_R, F_NUM);
    AddHit(id, x0 - 10, y + 4, x1 - x0 + 20, 32);
}

static void ValueBox(Graphics &g, REAL y, int id, const WCHAR *label, const WCHAR *sub, const WCHAR *value, const WCHAR *icon = IC_CHEVRON) {
    Label(g, label, sub, y);
    REAL x0 = CX + 230;
    bool hv = g_hover == id;
    FillRR(g, C(hv ? COL_CARD2 : COL_CARD), x0, y + 5, CR - x0, 30, 7);
    LineRR(g, C(hv ? 0x4A4A54 : COL_LINE), x0 + .5f, y + 5.5f, CR - x0 - 1, 29, 7);
    Txt(g, value, x0 + 12, y + 5, CR - x0 - 44, 30, 12.5f, C(COL_TEXT));
    Icon(g, icon, CR - 32, y + 5, 28, 30, 11, C(COL_DIM));
    AddHit(id, x0, y + 5, CR - x0, 30);
}

static void SmallButton(Graphics &g, int id, const WCHAR *icon, const WCHAR *label, REAL x, REAL y, REAL w, REAL h, bool primary = false) {
    Box b = { x, y, w, h };
    if (primary) Button(g, b, icon, label, COL_ACCENT, 0x000000, g_hover == id);
    else Button(g, b, icon, label, 0, COL_TEXT, g_hover == id, true);
    AddHit(id, x, y, w, h);
}

static void PaintHome(Graphics &g) {
    RecStats st;
    g_rec->GetStats(&st);
    bool running = g_rec->Running();
    WCHAR b[200], t[40];
    VideoConfig v = Video();

    /* record card */
    FillRR(g, C(COL_CARD), CX, 60, CR - CX, 150, 12);
    REAL bx = CX + 24, by = 84;
    bool hv = g_hover == H_RECBTN;
    SolidBrush ring(C(g_recording ? COL_RED : hv ? 0x2A2A32 : 0x1E1E24));
    g.FillEllipse(&ring, bx, by, 100.0f, 100.0f);
    if (g_recording) {
        SolidBrush w(C(0xFFFFFF));
        g.FillRectangle(&w, bx + 36, by + 36, 28.0f, 28.0f);
    } else {
        SolidBrush r(C(COL_RED));
        g.FillEllipse(&r, bx + 30, by + 30, 40.0f, 40.0f);
    }
    AddHit(H_RECBTN, bx, by, 100, 100);
    WCHAR hk[64];
    FormatHotkey(g_set.hkRecord, hk, 64);
    if (g_recording) {
        Fmt(t, 40, st.recSeconds);
        swprintf(b, 200, L"REC  %s", t);
        Txt(g, b, bx + 124, 82, 360, 44, 30, C(COL_RED), AL_L, F_NUM, FontStyleBold);
        swprintf(b, 200, L"%.1f MB  \x00B7  %dx%d @ %d FPS  \x00B7  dropped %lld", st.fileBytes / 1048576.0, st.outW, st.outH, st.fps, st.dropped);
        Txt(g, b, bx + 126, 126, 480, 22, 13, C(COL_TEXT));
        swprintf(b, 200, L"Press %s or the button to stop and save", hk);
    } else if (g_busy) {
        Txt(g, L"Saving...", bx + 124, 82, 360, 44, 30, C(COL_TEXT), AL_L, F_HEAD);
        b[0] = 0;
    } else {
        Txt(g, L"Ready to record", bx + 124, 82, 400, 44, 28, C(COL_TEXT), AL_L, F_HEAD);
        int w, h;
        OutputSize(g_hw.screenW, g_hw.screenH, v.height, &w, &h);
        swprintf(b, 200, L"%s  \x00B7  %dx%d @ %d FPS  \x00B7  %s%s", g_set.captureMode == 1 ? L"One window" : L"Full screen",
                 w, h, v.fps, g_set.sysAudio ? L"PC sound" : L"no PC sound", g_set.mic ? L" + mic" : L"");
        Txt(g, b, bx + 126, 126, 500, 22, 13, C(COL_TEXT));
        swprintf(b, 200, L"Press %s anywhere (even in a game) to start", hk);
    }
    Txt(g, b, bx + 126, 150, 500, 22, 12, C(COL_DIM));

    /* replay card */
    FillRR(g, C(COL_CARD), CX, 222, CR - CX, 84, 12);
    Icon(g, IC_REPLAY, CX + 18, 222, 30, 84, 20, C(g_set.replayEnabled && running ? COL_GREEN : COL_DIM2));
    WCHAR hs[64], ht[64];
    FormatHotkey(g_set.hkReplaySave, hs, 64);
    FormatHotkey(g_set.hkReplayToggle, ht, 64);
    if (g_set.replayEnabled && running) {
        swprintf(b, 200, L"Instant Replay on  \x00B7  %.0f of %d s kept  \x00B7  %.0f MB RAM", st.replaySeconds, g_set.replaySeconds, st.replayBytes / 1048576.0);
        Txt(g, b, CX + 58, 236, 420, 24, 15, C(COL_TEXT), AL_L, F_HEAD);
        swprintf(b, 200, L"%s saves the last %d seconds  \x00B7  %s turns it off", hs, g_set.replaySeconds, ht);
    } else {
        Txt(g, L"Instant Replay off", CX + 58, 236, 420, 24, 15, C(COL_TEXT), AL_L, F_HEAD);
        swprintf(b, 200, L"%s turns it on: the last %d seconds stay ready to save", ht, g_set.replaySeconds);
    }
    Txt(g, b, CX + 58, 262, 420, 22, 12, C(COL_DIM));
    SmallButton(g, H_REPLAYTOGGLE, nullptr, g_set.replayEnabled ? L"Turn off" : L"Turn on", CR - 236, 246, 100, 36);
    if (g_set.replayEnabled && running) SmallButton(g, H_REPLAYSAVE, IC_SAVE, L"Save", CR - 128, 246, 112, 36, true);

    /* quick actions */
    REAL qy = 320, qw = (CR - CX - 24) / 4;
    SmallButton(g, H_SHOT, IC_CAMERA, L"Screenshot", CX, qy, qw, 38);
    SmallButton(g, H_FOLDER, IC_FOLDER, L"Open folder", CX + (qw + 8), qy, qw, 38);
    SmallButton(g, H_MIC, IC_MIC, !g_set.mic ? L"Mic off" : g_micMuted ? L"Mic muted" : L"Mic on", CX + 2 * (qw + 8), qy, qw, 38);
    SmallButton(g, H_OPENLAST, IC_VIDEO, L"Last file", CX + 3 * (qw + 8), qy, qw, 38);

    /* where files are saved (automatically, no dialog) */
    {
        WCHAR dir[MAX_PATH];
        OutDir(dir);
        Icon(g, IC_FOLDER, CX, 366, 24, 30, 13, C(COL_DIM));
        swprintf(b, 200, L"Saves automatically to:  %s", dir);
        Txt(g, b, CX + 28, 366, CR - CX - 150, 30, 12.5f, C(COL_TEXT));
        SmallButton(g, H_OUTDIR, nullptr, L"Change", CR - 110, 366, 110, 30);
    }

    /* this PC */
    const REAL py = 26;   /* the card sits below the folder line */
    FillRR(g, C(COL_CARD), CX, 374 + py, CR - CX, 112, 12);
    Txt(g, L"THIS PC", CX + 18, 380 + py, 200, 20, 11, C(COL_DIM2), AL_L, F_HEAD);
    swprintf(b, 200, L"%s  \x00B7  %d CPU threads  \x00B7  screen %dx%d @ %d Hz", g_gpuName, g_hw.threads, g_hw.screenW, g_hw.screenH, g_hw.refreshHz);
    Txt(g, b, CX + 18, 398 + py, CR - CX - 36, 22, 13, C(COL_TEXT));
    swprintf(b, 200, L"Encoder: %s", g_encCount ? g_encNames[0] : L"none found (hardware encoding unavailable)");
    Txt(g, b, CX + 18, 418 + py, CR - CX - 36, 22, 13, C(g_encCount ? COL_TEXT : COL_RED));
    const WCHAR *pn[] = { L"Auto", L"Low", L"Medium", L"High", L"Custom" };
    int w, h;
    OutputSize(g_hw.screenW, g_hw.screenH, v.height, &w, &h);
    swprintf(b, 200, L"Preset: %s%s%s%s  \x00B7  %dx%d @ %d FPS  \x00B7  %s", pn[g_set.preset], g_set.preset == PRESET_AUTO ? L" (" : L"",
             g_set.preset == PRESET_AUTO ? TierName(DetectTier(g_hw)) : L"", g_set.preset == PRESET_AUTO ? L")" : L"", w, h, v.fps,
             v.rc == RC_CQP ? L"CQP" : v.rc == RC_CBR ? L"CBR" : L"VBR");
    if (v.rc != RC_CQP) swprintf(b + wcslen(b), 200 - wcslen(b), L" %.1f Mbps", v.bitrateKbps / 1000.0);
    Txt(g, b, CX + 18, 438 + py, CR - CX - 36, 22, 13, C(COL_TEXT));
    if (running && g_perfOpen) {
        if (g_perf.haveGpu)
            swprintf(b, 200, L"Live: BD Recorder CPU %.1f%%  \x00B7  GPU 3D (game) %.0f%%  \x00B7  video encoder %.0f%%  \x00B7  dropped %lld", g_perf.cpu, g_perf.gpu3d, g_perf.gpuEncode, st.dropped);
        else swprintf(b, 200, L"Live: BD Recorder CPU %.1f%%  \x00B7  dropped %lld", g_perf.cpu, st.dropped);
        Txt(g, b, CX + 18, 460 + py, CR - CX - 36, 22, 12.5f, C(COL_GREEN));
    } else Txt(g, L"Recording runs on the graphics chip: capture, scaling and encoding never touch the CPU.", CX + 18, 460 + py, CR - CX - 36, 22, 12, C(COL_DIM));

    /* status */
    if (g_msg[0]) {
        FillRR(g, C(g_msgErr ? 0x2A1014 : 0x0E2018), CX, 524, CR - CX, 44, 10);
        Txt(g, g_msg, CX + 16, 524, CR - CX - 32, 44, 12.5f, C(g_msgErr ? COL_RED : COL_GREEN));
    }
}

static unsigned ResDisabled() {
    static const int hs[] = { 0, 1080, 900, 720, 540 };
    unsigned d = 0;
    for (int i = 1; i < 5; i++) if (hs[i] >= g_hw.screenH) d |= 1u << i;
    return d;
}

static void PaintVideo(Graphics &g) {
    VideoConfig v = Video();
    WCHAR b[160];
    Section(g, L"QUALITY PRESET", 58);
    WCHAR autoName[32];
    swprintf(autoName, 32, L"Auto (%s)", TierName(DetectTier(g_hw)));
    const WCHAR *pn[] = { autoName, L"Low", L"Medium", L"High", L"Custom" };
    Label(g, L"Preset", L"Auto picks one for this PC", 80);
    Chips(g, 80, H_PRESET, pn, 5, g_set.preset, 0, CX + 230, 120);

    Section(g, L"PICTURE", 134);
    static const int hs[] = { 0, 1080, 900, 720, 540 };
    WCHAR nat[24];
    swprintf(nat, 24, L"Native %dp", g_hw.screenH);
    const WCHAR *rn[] = { nat, L"1080p", L"900p", L"720p", L"540p" };
    int rsel = 0;
    for (int i = 1; i < 5; i++) if (v.height == hs[i]) rsel = i;
    Label(g, L"Resolution", L"Same shape as your screen", 156);
    Chips(g, 156, H_RES, rn, 5, rsel, ResDisabled());
    static const int fs[] = { 24, 30, 48, 60, 120, 144 };
    const WCHAR *fn[] = { L"24", L"30", L"48", L"60", L"120", L"144" };
    int fsel = -1;
    unsigned fd = 0;
    for (int i = 0; i < 6; i++) { if (v.fps == fs[i]) fsel = i; if (fs[i] > MaxFps(g_hw)) fd |= 1u << i; }
    swprintf(b, 160, L"Your screen shows %d Hz", g_hw.refreshHz);
    Label(g, L"Frames per second", b, 200);
    Chips(g, 200, H_FPS, fn, 6, fsel, fd);

    Section(g, L"QUALITY", 254);
    const WCHAR *rcn[] = { L"CBR", L"VBR", L"CQP" };
    Label(g, L"Rate control", v.rc == RC_CQP ? L"Fixed quality, size varies" : v.rc == RC_CBR ? L"Fixed bitrate" : L"Bitrate with headroom", 276);
    Chips(g, 276, H_RC, rcn, 3, v.rc, 0, CX + 230, 96);
    if (v.rc == RC_CQP) {
        swprintf(b, 160, L"QP %d", v.qp);
        SliderRow(g, 320, H_QP, L"Quality (lower = better)", b, (35.0 - v.qp) / 20.0);
    } else {
        swprintf(b, 160, L"%.1f Mbps \x00B7 %.1f GB/h", v.bitrateKbps / 1000.0, v.bitrateKbps * 3600.0 / 8 / 1e6);
        SliderRow(g, 320, H_BITRATE, L"Bitrate", b, (v.bitrateKbps - 2000) / 78000.0);
    }
    const WCHAR *kn[] = { L"1 s", L"2 s", L"3 s", L"5 s" };
    static const int ks[] = { 1, 2, 3, 5 };
    int ksel = -1;
    for (int i = 0; i < 4; i++) if (v.keyframeSec == ks[i]) ksel = i;
    Label(g, L"Keyframe every", L"2 s suits YouTube and editors", 364);
    Chips(g, 364, H_KEYF, kn, 4, ksel, 0, CX + 230, 80);
    const WCHAR *sn[] = { L"Fastest", L"Balanced", L"Best" };
    int ssel = v.qualityVsSpeed < 35 ? 0 : v.qualityVsSpeed < 65 ? 1 : 2;
    Label(g, L"Encoder effort", L"Fastest = least GPU load", 408);
    Chips(g, 408, H_SPEED, sn, 3, ssel, 0, CX + 230, 96);

    Section(g, L"ENCODER", 462);
    WCHAR enc[160];
    if (!_wcsicmp(g_set.encoder, L"auto")) swprintf(enc, 160, L"Auto (%s)", g_encCount ? g_encNames[0] : L"none found");
    else wcscpy_s(enc, g_set.encoder);
    ValueBox(g, 484, H_ENCODER, L"Video encoder", L"Hardware: H.264", enc);
    Txt(g, L"Changes apply to the next recording. MP4 (H.264 + AAC) plays everywhere and opens in any editor.", CX, 540, CR - CX, 22, 11.5f, C(COL_DIM2));
}

static void PaintCapture(Graphics &g) {
    WCHAR b[300];
    Section(g, L"WHAT TO RECORD", 58);
    const WCHAR *sn[] = { L"Full screen", L"One window" };
    Label(g, L"Source", L"The whole screen, as it is", 80);
    Chips(g, 80, H_SRC, sn, 2, g_set.captureMode, WgcCapture::Supported() ? 0 : 2, CX + 230, 130);
    if (g_set.captureMode == 0) {
        MonitorTarget m;
        if (SUCCEEDED(FindMonitor(g_set.monitor, &m)))
            swprintf(b, 300, L"Monitor %d  \x00B7  %dx%d @ %d Hz", g_set.monitor + 1, m.width, m.height, m.refreshHz);
        else swprintf(b, 300, L"Monitor %d", g_set.monitor + 1);
        ValueBox(g, 124, H_MONITOR, L"Monitor", nullptr, b);
    } else {
        HWND w = TargetWindow();
        if (g_set.windowExe[0]) swprintf(b, 300, L"%s  \x00B7  %s%s", g_set.windowTitle[0] ? g_set.windowTitle : L"", g_set.windowExe, w ? L"" : L"  (not open now)");
        else wcscpy_s(b, L"Choose a window...");
        ValueBox(g, 124, H_WINDOW, L"Window", L"Found again by its program", b);
    }
    ToggleRow(g, 168, H_CURSOR, L"Record the mouse pointer", nullptr, g_set.cursor);

    Section(g, L"HOW IT WORKS", 230);
    const WCHAR *lines[] = {
        L"Full screen: Desktop Duplication copies the finished screen on the graphics chip. Works with every game",
        L"in a window or borderless window. Exclusive fullscreen and protected video (Netflix etc.) can come out black.",
        L"One window: Windows Graphics Capture records only that window, even if something covers it. Good for",
        L"BlueStacks. On Windows 10 a thin yellow border marks the captured window (Windows draws it, it is not recorded).",
    };
    for (int i = 0; i < 4; i++) Txt(g, lines[i], CX, 252 + i * 22, CR - CX, 22, 12, C(COL_DIM));
}

static void PaintAudio(Graphics &g) {
    WCHAR b[300];
    Section(g, L"PC SOUND", 58);
    ToggleRow(g, 80, H_SYS, L"Record PC sound", L"Game, music, everything you hear", g_set.sysAudio);
    swprintf(b, 300, L"%d %%", g_set.sysVolume);
    if (g_set.sysAudio) SliderRow(g, 124, H_SYSVOL, L"PC sound volume", b, g_set.sysVolume / 200.0);

    Section(g, L"MICROPHONE", 186);
    ToggleRow(g, 208, H_MICON, L"Record the microphone", L"Your voice, mixed in", g_set.mic);
    if (g_set.mic) {
        WCHAR ids[16][256], names[16][128];
        int n = ListMicrophones(ids, names, 16);
        wcscpy_s(b, L"Default microphone");
        for (int i = 0; i < n; i++) if (!wcscmp(ids[i], g_set.micDevice)) wcscpy_s(b, names[i]);
        ValueBox(g, 252, H_MICDEV, L"Microphone", nullptr, b);
        swprintf(b, 300, L"%d %%", g_set.micVolume);
        SliderRow(g, 296, H_MICVOL, L"Mic volume (boost)", b, g_set.micVolume / 200.0);
        ToggleRow(g, 340, H_MICCLEAN, L"Clean up my voice", L"Noise reduction + level evener + boost, built in (about 0.1 % CPU)", g_set.micClean);
        if (g_set.micClean) {
            const WCHAR *nn[] = { L"Low", L"Medium", L"High", L"AI (best)" };
            Label(g, L"Noise reduction", g_set.micNoise == 3 ? L"AI: also under your voice, ~0.6 % CPU" : L"High = quietest background", 384);
            Chips(g, 384, H_MICNOISE, nn, 4, g_set.micNoise, 0, CX + 230, 96);
        }
        WCHAR hk[64];
        FormatHotkey(g_set.hkMicMute, hk, 64);
        swprintf(b, 300, L"%s mutes and unmutes the mic while recording.", hk);
        Txt(g, b, CX, 436, CR - CX, 22, 12, C(COL_DIM));
    }
    Txt(g, L"Sound is AAC 48 kHz stereo 160 kbps. Picture and sound use the same clock, so they stay in sync.", CX, 540, CR - CX, 22, 11.5f, C(COL_DIM2));
}

static void PaintHotkeys(Graphics &g) {
    Section(g, L"HOTKEYS (WORK IN GAMES TOO)", 58);
    const WCHAR *names[] = { nullptr, L"Start / stop recording", L"Save Instant Replay", L"Instant Replay on / off", L"Screenshot", L"Mute microphone" };
    for (int a = 1; a < ACT_COUNT; a++) {
        REAL y = 80 + (a - 1) * 46;
        Label(g, names[a], nullptr, y);
        REAL x0 = CX + 230;
        int id = H_HK + a;
        bool cap = g_capHk == a, hv = g_hover == id;
        FillRR(g, C(cap ? 0x0E2430 : hv ? COL_CARD2 : COL_CARD), x0, y + 4, 220, 32, 7);
        LineRR(g, C(cap ? COL_ACCENT : COL_LINE), x0 + .5f, y + 4.5f, 219, 31, 7);
        WCHAR t[64];
        if (cap) wcscpy_s(t, L"Press a key...");
        else FormatHotkey(*HkOf(a), t, 64);
        Txt(g, t, x0, y + 4, 220, 32, 14, C(cap ? COL_ACCENT : COL_TEXT), AL_C, F_NUM, FontStyleBold);
        AddHit(id, x0, y + 4, 220, 32);
        if (!cap && HkOf(a)->vk && !g_set.keyboardHook && !g_hkOk[a])
            Txt(g, L"used by another program", x0 + 230, y, CR - x0 - 230, 40, 11.5f, C(COL_RED));
    }
    Txt(g, L"Click a box, then press any key or combination (a single key like F2 works too).", CX, 316, CR - CX, 22, 12, C(COL_DIM));
    Txt(g, L"Esc cancels, Backspace clears. Avoid keys your game or BlueStacks keymap uses.", CX, 338, CR - CX, 22, 12, C(COL_DIM));
    Section(g, L"IF A GAME BLOCKS THE HOTKEYS", 380);
    ToggleRow(g, 402, H_HOOK, L"Use the keyboard hook", L"Listens to keys without taking them from the game", g_set.keyboardHook);
    if (g_adminSeen && !g_elevated) {
        WCHAR b[300];
        swprintf(b, 300, L"%s runs as administrator: Windows hides its keys from BD Recorder.", g_adminApp);
        Txt(g, b, CX, 456, CR - CX, 22, 12.5f, C(COL_RED));
        Txt(g, L"Fix: General > Run as administrator (one admin prompt; no prompt at Windows start).", CX, 478, CR - CX, 22, 12.5f, C(COL_RED));
    }
}

static void PaintReplay(Graphics &g) {
    WCHAR b[200];
    Section(g, L"INSTANT REPLAY", 58);
    ToggleRow(g, 80, H_REPLAYON, L"Instant Replay", L"Keep the last seconds ready to save", g_set.replayEnabled);
    swprintf(b, 200, L"%d s", g_set.replaySeconds);
    SliderRow(g, 124, H_REPLAYSEC, L"Length", b, (g_set.replaySeconds - 15) / 105.0);
    VideoConfig v = Video();
    unsigned ram = ReplayRamMB(v.rc == RC_CQP ? 20000 : v.bitrateKbps, g_set.replaySeconds);
    swprintf(b, 200, L"Uses about %u MB of RAM at the current quality%s.", ram, v.rc == RC_CQP ? L" (CQP: estimated)" : L"");
    Txt(g, b, CX, 170, CR - CX, 22, 12.5f, C(COL_TEXT));
    WCHAR hs[64], ht[64];
    FormatHotkey(g_set.hkReplaySave, hs, 64);
    FormatHotkey(g_set.hkReplayToggle, ht, 64);
    swprintf(b, 200, L"%s saves the last %d seconds as a new MP4.  %s turns Instant Replay on or off.", hs, g_set.replaySeconds, ht);
    Txt(g, b, CX, 196, CR - CX, 22, 12, C(COL_DIM));
    Txt(g, L"How it works: the video is already encoded on the graphics chip; the finished packets wait in RAM.", CX, 236, CR - CX, 22, 12, C(COL_DIM));
    Txt(g, L"Saving copies them into a file: nothing is encoded twice. A clip always starts on a keyframe.", CX, 258, CR - CX, 22, 12, C(COL_DIM));
    Txt(g, L"While it is on, the graphics chip works as if recording, so the cost is the same as recording.", CX, 280, CR - CX, 22, 12, C(COL_DIM));
}

static void PaintOutput(Graphics &g) {
    WCHAR b[400], dir[MAX_PATH];
    Section(g, L"WHERE FILES GO", 58);
    OutDir(dir);
    double gb = FreeGB();
    swprintf(b, 400, L"%.0f GB free", gb < 0 ? 0 : gb);
    ValueBox(g, 80, H_OUTDIR, L"Folder", b, dir, IC_FOLDER);
    SmallButton(g, H_OPENDIR, IC_FOLDER, L"Open folder", CR - 140, 124, 140, 34);
    VideoConfig v = Video();
    if (v.rc != RC_CQP && gb > 0) {
        swprintf(b, 400, L"At %.1f Mbps there is room for about %.1f hours of video.", v.bitrateKbps / 1000.0, gb * 8 * 1024 / (v.bitrateKbps / 1000.0 + 0.16) / 3600);
        Txt(g, b, CX, 126, 400, 30, 12, C(COL_DIM));
    }
    Section(g, L"FILE NAMES", 184);
    ValueBox(g, 206, H_PATTERN, L"Name pattern", L"{date} {time} {app}", g_set.namePattern, IC_EDIT);
    SYSTEMTIME t;
    GetLocalTime(&t);
    WCHAR name[160], app[MAX_PATH];
    AppName(app, MAX_PATH);
    ExpandFileName(g_set.namePattern, t, app, name, 160);
    swprintf(b, 400, L"Next file: %s.mp4", name);
    Txt(g, b, CX, 250, CR - CX, 22, 12.5f, C(COL_TEXT));
    Txt(g, L"Replays are named BD-Replay_<date>_<time>.mp4, screenshots BD-Shot_<date>_<time>.png.", CX, 274, CR - CX, 22, 12, C(COL_DIM));
    Section(g, L"LOGS", 316);
    WCHAR ld[MAX_PATH];
    LogDir(ld);
    ValueBox(g, 338, H_LOGDIR, L"Logs folder", g_set.logDir[0] ? L"Chosen by you" : L"\"Logs\" inside the video folder", ld, IC_FOLDER);
    SmallButton(g, H_OPENLOGDIR, IC_FOLDER, L"Open logs", CR - 140, 382, 140, 34);
    Txt(g, L"log.txt and perf.log. Kept out of AppData and Temp, so PC cleaners do not delete them.", CX, 386, 470, 30, 12, C(COL_DIM));
}

static void PaintGeneral(Graphics &g) {
    WCHAR b[200];
    Section(g, L"FEEDBACK", 58);
    ToggleRow(g, 80, H_SOUNDS, L"Sounds", L"Short sound on start, stop, save", g_set.sounds);
    ToggleRow(g, 124, H_NOTIFY, L"Notifications", L"Small card bottom-right, gone in 1 s", g_set.notifications);
    ToggleRow(g, 168, H_DOT, L"REC indicator on screen", L"Tiny red dot; never in the video", g_set.recDot);
    Section(g, L"APP", 222);
    ToggleRow(g, 244, H_STARTUP, L"Start with Windows", L"Waits in the tray", g_set.startWithWindows);
    ToggleRow(g, 288, H_PERFLOG, L"Performance log", L"CPU / GPU / dropped frames to perf.log", g_set.perfLog);
    if (g_set.perfLog) SmallButton(g, H_OPENLOG, IC_CHART, L"Open log", CR - 190, 292, 130, 32);
    WCHAR asub[200];
    if (g_set.runAsAdmin && g_elevated) wcscpy_s(asub, L"On: hotkeys also work over admin games / emulators");
    else if (g_set.runAsAdmin) wcscpy_s(asub, L"On, but the admin prompt was refused: restart BD Recorder");
    else if (g_adminSeen) swprintf(asub, 200, L"Needed here: %s runs as administrator", g_adminApp);
    else wcscpy_s(asub, L"Only needed if a game / emulator runs as admin (e.g. BlueStacks)");
    ToggleRow(g, 332, H_ADMIN, L"Run as administrator", asub, g_set.runAsAdmin);
    if (g_adminSeen && !g_set.runAsAdmin) FillRR(g, C(COL_RED), CX - 12, 342, 3, 20, 1.5f);
    Section(g, L"VERSION", 386);
    swprintf(b, 200, L"BD Recorder %s  \x00B7  BD Gaming Suite  \x00B7  by Jamil Hussain (JH Farhan), BDCoder AI", BDREC_VERSION_W);
    Txt(g, b, CX, 408, CR - CX, 24, 13, C(COL_TEXT));
    const WCHAR *ut = g_updState == 1 ? L"Downloading..." : g_updBehind > 0 ? L"Update now" : L"Check for updates";
    if (g_updChecking) wcscpy_s(b, L"Checking...");
    else if (g_updState == 2) wcscpy_s(b, L"The update could not be downloaded.");
    else if (g_updBehind > 0) { WCHAR w[40]; MultiByteToWideChar(CP_UTF8, 0, g_updLatest, -1, w, 40); swprintf(b, 200, L"New version %s is available.", w); }
    else if (g_updFailed) wcscpy_s(b, L"Could not reach GitHub.");
    else if (g_updChecked) wcscpy_s(b, L"You have the newest version.");
    else b[0] = 0;
    Txt(g, b, CX, 436, 400, 34, 12.5f, C(g_updBehind > 0 ? COL_GREEN : COL_DIM));
    SmallButton(g, H_UPDATE, IC_DOWNLOAD, ut, CR - 190, 436, 190, 34, g_updBehind > 0);
    Txt(g, L"Settings: %APPDATA%\\BD Recorder. Logs: Output tab. BD Recorder never changes Windows settings.", CX, 540, CR - CX, 22, 11.5f, C(COL_DIM2));
}

static void PaintMain(Graphics &g) {
    g_nhits = 0;
    WCHAR sub[64];
    swprintf(sub, 64, L"v%s", BDREC_VERSION_W);
    TitleBar(g, W, L"BD Recorder", sub, g_hover == H_MIN ? 1 : g_hover == H_CLOSE ? 2 : 0, true);
    AddHit(H_MIN, W - 92, 0, 46, 44);
    AddHit(H_CLOSE, W - 46, 0, 46, 44);
    SolidBrush nav(C(COL_PANEL));
    g.FillRectangle(&nav, 0.0f, 44.0f, NAVW, H - 44);
    for (int i = 0; i < kNumTabs; i++) {
        REAL y = 58 + i * 44;
        bool s = g_tab == i, hv = g_hover == H_TAB + i;
        if (s || hv) FillRR(g, C(s ? COL_CARD2 : COL_CARD), 10, y, NAVW - 20, 38, 8);
        if (s) FillRR(g, C(COL_ACCENT), 10, y + 9, 3, 20, 1.5f);
        Icon(g, kTabIcons[i], 22, y, 28, 38, 14, C(s ? COL_ACCENT : COL_DIM));
        Txt(g, kTabs[i], 56, y, NAVW - 66, 38, 13.5f, C(s ? COL_TEXT : COL_DIM), AL_L, F_HEAD);
        AddHit(H_TAB + i, 10, y, NAVW - 20, 38);
    }
    if (g_recording) {
        SolidBrush r(C(COL_RED));
        g.FillEllipse(&r, 24.0f, H - 40, 10.0f, 10.0f);
        Txt(g, L"Recording", 42, H - 50, 140, 30, 12.5f, C(COL_RED), AL_L, F_HEAD);
    } else if (g_set.replayEnabled && g_rec->Running()) {
        SolidBrush r(C(COL_GREEN));
        g.FillEllipse(&r, 24.0f, H - 40, 10.0f, 10.0f);
        Txt(g, L"Replay on", 42, H - 50, 140, 30, 12.5f, C(COL_GREEN), AL_L, F_HEAD);
    }
    switch (g_tab) {
    case 0: PaintHome(g); break;
    case 1: PaintVideo(g); break;
    case 2: PaintCapture(g); break;
    case 3: PaintAudio(g); break;
    case 4: PaintHotkeys(g); break;
    case 5: PaintReplay(g); break;
    case 6: PaintOutput(g); break;
    default: PaintGeneral(g); break;
    }
}

/* ================================================================ editing */
static void ToCustom() {
    if (g_set.preset != PRESET_CUSTOM) {
        g_set.custom = Video();
        g_set.preset = PRESET_CUSTOM;
    }
}

static int Menu(const WCHAR **items, int n, int checked) {
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < n; i++) AppendMenuW(m, MF_STRING | (i == checked ? MF_CHECKED : 0), i + 1, items[i]);
    POINT p;
    GetCursorPos(&p);
    int r = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    return r - 1;
}

static bool PickFolder(WCHAR *dest, const WCHAR *title) {
    IFileDialog *fd = nullptr;
    bool ok = false;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fd)))) return false;
    DWORD o;
    fd->GetOptions(&o);
    fd->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    fd->SetTitle(title);
    if (SUCCEEDED(fd->Show(g_wnd))) {
        IShellItem *it = nullptr;
        if (SUCCEEDED(fd->GetResult(&it))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                wcsncpy_s(dest, MAX_PATH, p, _TRUNCATE);
                CoTaskMemFree(p);
                ok = true;
            }
            it->Release();
        }
    }
    fd->Release();
    return ok;
}

static LRESULT CALLBACK EditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { PostMessageW(g_wnd, WM_EDITDONE, 1, 0); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { PostMessageW(g_wnd, WM_EDITDONE, 0, 0); return 0; }
    if (msg == WM_KILLFOCUS) PostMessageW(g_wnd, WM_EDITDONE, 1, 0);
    if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
    return CallWindowProcW(g_editOld, h, msg, wp, lp);
}

static void BeginEditPattern() {
    if (g_edit) return;
    REAL x0 = CX + 230;
    int x = (int)((x0 + 10) * g_ui), y = (int)((206 + 11) * g_ui), w = (int)((CR - x0 - 50) * g_ui), h = (int)(20 * g_ui);
    if (!g_editFont) g_editFont = CreateFontW(-(int)(14 * g_ui), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_edit = CreateWindowExW(0, L"EDIT", g_set.namePattern, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, x, y, w, h, g_wnd, nullptr, g_inst, nullptr);
    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_editFont, TRUE);
    SendMessageW(g_edit, EM_LIMITTEXT, 120, 0);
    g_editOld = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)EditProc);
    SetFocus(g_edit);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);
}

static void EndEdit(bool keep) {
    if (!g_edit) return;
    HWND e = g_edit;
    g_edit = nullptr;
    if (keep) {
        WCHAR t[128];
        GetWindowTextW(e, t, 128);
        if (t[0]) { wcscpy_s(g_set.namePattern, t); SaveAll(); }
    }
    DestroyWindow(e);
    SetFocus(g_wnd);
    Redraw();
}

static void SliderTo(int id, REAL x) {
    REAL x0 = CX + 230, x1 = CR - 150;
    double f = (x - x0) / (x1 - x0);
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    switch (id) {
    case H_BITRATE: ToCustom(); g_set.custom.bitrateKbps = ((int)(2000 + f * 78000) + 250) / 500 * 500; break;
    case H_QP: ToCustom(); g_set.custom.qp = (int)(35 - f * 20 + 0.5); break;
    case H_SYSVOL: g_set.sysVolume = ((int)(f * 200) + 2) / 5 * 5; break;
    case H_MICVOL: g_set.micVolume = ((int)(f * 200) + 2) / 5 * 5; break;
    case H_REPLAYSEC: g_set.replaySeconds = ((int)(15 + f * 105) + 2) / 5 * 5; break;
    }
    ClampSettings(&g_set);
    Redraw();
}

static void SliderDone(int id) {
    SaveAll();
    if (id == H_REPLAYSEC && g_rec->Running() && g_set.replayEnabled) {
        if (g_recording) g_rec->SetReplay(g_set.replaySeconds);
        else { g_restartPending = true; EngineSync(); }
    } else SettingsChanged();
}

static void Quit();

static void Click(int id, REAL x) {
    if (id == H_CLOSE) { ShowWindow(g_wnd, SW_HIDE); return; }
    if (id == H_MIN) { ShowWindow(g_wnd, SW_MINIMIZE); return; }
    if (id >= H_TAB && id < H_TAB + kNumTabs) { g_tab = id - H_TAB; if (g_capHk) { g_capHk = 0; ApplyHotkeys(); } Redraw(); return; }
    switch (id) {
    case H_RECBTN: ToggleRecording(); return;
    case H_REPLAYSAVE: SaveReplay(); return;
    case H_REPLAYTOGGLE: ToggleReplay(); return;
    case H_SHOT: Screenshot(); return;
    case H_FOLDER: case H_OPENDIR: {
        WCHAR d[MAX_PATH];
        OutDir(d);
        SHCreateDirectoryExW(nullptr, d, nullptr);
        ShellExecuteW(nullptr, L"open", d, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    case H_MIC:
        if (!g_set.mic) { g_tab = 3; Redraw(); } else ToggleMic();
        return;
    case H_OPENLAST:
        if (g_lastFile[0] && GetFileAttributesW(g_lastFile) != INVALID_FILE_ATTRIBUTES) {
            WCHAR a[MAX_PATH + 16];
            swprintf(a, MAX_PATH + 16, L"/select,\"%s\"", g_lastFile);
            ShellExecuteW(nullptr, L"open", L"explorer.exe", a, nullptr, SW_SHOWNORMAL);
        } else SetStatus(false, L"Nothing recorded yet in this session.");
        return;
    case H_ENCODER: {
        const WCHAR *items[9];
        items[0] = L"Auto (best hardware encoder)";
        for (int i = 0; i < g_encCount; i++) items[i + 1] = g_encNames[i];
        int sel = 0;
        for (int i = 0; i < g_encCount; i++) if (!_wcsicmp(g_set.encoder, g_encNames[i])) sel = i + 1;
        int r = Menu(items, g_encCount + 1, sel);
        if (r == 0) wcscpy_s(g_set.encoder, L"auto");
        else if (r > 0) wcscpy_s(g_set.encoder, g_encNames[r - 1]);
        if (r >= 0) SettingsChanged();
        return;
    }
    case H_MONITOR: {
        int n = CountMonitors();
        if (n > 8) n = 8;
        static WCHAR names[8][96];
        const WCHAR *items[8];
        for (int i = 0; i < n; i++) {
            MonitorTarget m;
            if (SUCCEEDED(FindMonitor(i, &m))) swprintf(names[i], 96, L"Monitor %d  \x00B7  %dx%d @ %d Hz  \x00B7  %s", i + 1, m.width, m.height, m.refreshHz, m.adapterDesc.Description);
            else swprintf(names[i], 96, L"Monitor %d", i + 1);
            items[i] = names[i];
        }
        int r = Menu(items, n, g_set.monitor);
        if (r >= 0 && r != g_set.monitor) {
            g_set.monitor = r;
            DetectHardware(g_set.monitor, &g_hw, g_gpuName, 128);
            SettingsChanged();
        }
        return;
    }
    case H_WINDOW: {
        static WinInfo list[40];
        static WCHAR names[40][300];
        const WCHAR *items[40];
        int n = ListWindows(list, 40);
        if (!n) { SetStatus(true, L"No windows found. Open the game (e.g. BlueStacks) first."); return; }
        for (int i = 0; i < n; i++) {
            swprintf(names[i], 300, L"%.60s  \x00B7  %s", list[i].title, list[i].exe);
            items[i] = names[i];
        }
        int r = Menu(items, n, -1);
        if (r >= 0) {
            wcscpy_s(g_set.windowExe, list[r].exe);
            wcscpy_s(g_set.windowTitle, list[r].title);
            SettingsChanged();
        }
        return;
    }
    case H_CURSOR: g_set.cursor = !g_set.cursor; SettingsChanged(); return;
    case H_SYS: g_set.sysAudio = !g_set.sysAudio; SettingsChanged(); return;
    case H_MICON: g_set.mic = !g_set.mic; SettingsChanged(); return;
    case H_MICCLEAN: g_set.micClean = !g_set.micClean; SettingsChanged(); return;
    case H_MICDEV: {
        static WCHAR ids[16][256], names[16][128];
        const WCHAR *items[17];
        int n = ListMicrophones(ids, names, 16);
        items[0] = L"Default microphone";
        int sel = 0;
        for (int i = 0; i < n; i++) { items[i + 1] = names[i]; if (!wcscmp(ids[i], g_set.micDevice)) sel = i + 1; }
        int r = Menu(items, n + 1, sel);
        if (r == 0) g_set.micDevice[0] = 0;
        else if (r > 0) wcscpy_s(g_set.micDevice, ids[r - 1]);
        if (r >= 0) SettingsChanged();
        return;
    }
    case H_HOOK: g_set.keyboardHook = !g_set.keyboardHook; SaveAll(); ApplyHotkeys(); Redraw(); return;
    case H_REPLAYON: ToggleReplay(); return;
    case H_OUTDIR:
        if (PickFolder(g_set.outDir, L"Folder for recordings")) { SaveAll(); OpenLog(); LogF("Output folder: %ls", g_set.outDir); }
        Redraw();
        return;
    case H_LOGDIR:
        if (PickFolder(g_set.logDir, L"Folder for BD Recorder's logs")) { SaveAll(); OpenLog(); LogF("Log folder: %ls", g_set.logDir); }
        Redraw();
        return;
    case H_OPENLOGDIR: {
        WCHAR d[MAX_PATH];
        LogDir(d);
        SHCreateDirectoryExW(nullptr, d, nullptr);
        ShellExecuteW(nullptr, L"open", d, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    case H_PATTERN: BeginEditPattern(); return;
    case H_SOUNDS: g_set.sounds = !g_set.sounds; SaveAll(); Redraw(); return;
    case H_NOTIFY: g_set.notifications = !g_set.notifications; SaveAll(); Redraw(); return;
    case H_DOT: g_set.recDot = !g_set.recDot; SaveAll(); UpdateDot(); Redraw(); return;
    case H_STARTUP: g_set.startWithWindows = !g_set.startWithWindows; SetStartup(g_set.startWithWindows); SaveAll(); Redraw(); return;
    case H_ADMIN:
        if (!g_set.runAsAdmin) {
            if (g_recording || g_busy) { SetStatus(true, L"Stop the recording first."); return; }
            g_set.runAsAdmin = true;
            SaveAll();
            if (g_elevated) { SetStartup(g_set.startWithWindows); Redraw(); return; }
            if (RelaunchAsAdmin(L"/elevated /show")) { Quit(); return; }   /* the admin copy takes over */
            g_set.runAsAdmin = false;
            SaveAll();
            SetStatus(true, L"Windows did not allow it (the admin prompt was cancelled).");
        } else {
            g_set.runAsAdmin = false;
            SaveAll();
            SetStartup(g_set.startWithWindows);
            if (g_elevated) SetStatus(false, L"BD Recorder stays admin until it is restarted.");
        }
        Redraw();
        return;
    case H_PERFLOG: g_set.perfLog = !g_set.perfLog; SaveAll(); Redraw(); return;
    case H_OPENLOG: {
        WCHAR p[MAX_PATH];
        WCHAR ld[MAX_PATH];
        LogDir(ld);
        swprintf(p, MAX_PATH, L"%s\\perf.log", ld);
        if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) { SetStatus(false, L"No log yet: it is written while recording."); g_tab = 0; Redraw(); return; }
        ShellExecuteW(nullptr, L"open", p, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    case H_UPDATE:
        if (g_updBehind > 0 && g_updState != 1) {
            g_updState = 1;
            HANDLE t = CreateThread(nullptr, 0, UpdDownloadThread, nullptr, 0, nullptr);
            if (t) CloseHandle(t); else g_updState = 2;
        } else CheckForUpdates();
        Redraw();
        return;
    }
    if (id >= H_MICNOISE && id < H_MICNOISE + 4) { g_set.micNoise = id - H_MICNOISE; SettingsChanged(); return; }
    if (id >= H_PRESET && id < H_PRESET + 5) { g_set.preset = id - H_PRESET; SettingsChanged(); return; }
    if (id >= H_RES && id < H_RES + 5) {
        static const int hs[] = { 0, 1080, 900, 720, 540 };
        ToCustom();
        g_set.custom.height = hs[id - H_RES];
        int w, h;
        OutputSize(g_hw.screenW, g_hw.screenH, g_set.custom.height, &w, &h);
        g_set.custom.bitrateKbps = BitrateFor(DetectTier(g_hw), w, h, g_set.custom.fps);
        SettingsChanged();
        return;
    }
    if (id >= H_FPS && id < H_FPS + 6) {
        static const int fs[] = { 24, 30, 48, 60, 120, 144 };
        ToCustom();
        int w, h;
        OutputSize(g_hw.screenW, g_hw.screenH, g_set.custom.height, &w, &h);
        g_set.custom.fps = fs[id - H_FPS];
        g_set.custom.bitrateKbps = BitrateFor(DetectTier(g_hw), w, h, g_set.custom.fps);
        SettingsChanged();
        return;
    }
    if (id >= H_RC && id < H_RC + 3) { ToCustom(); g_set.custom.rc = (RateControl)(id - H_RC); SettingsChanged(); return; }
    if (id >= H_KEYF && id < H_KEYF + 4) { static const int ks[] = { 1, 2, 3, 5 }; ToCustom(); g_set.custom.keyframeSec = ks[id - H_KEYF]; SettingsChanged(); return; }
    if (id >= H_SPEED && id < H_SPEED + 3) { static const int sp[] = { 20, 50, 80 }; ToCustom(); g_set.custom.qualityVsSpeed = sp[id - H_SPEED]; SettingsChanged(); return; }
    if (id >= H_SRC && id < H_SRC + 2) {
        g_set.captureMode = id - H_SRC;
        SettingsChanged();
        if (g_set.captureMode == 1 && !g_set.windowExe[0]) Click(H_WINDOW, x);
        return;
    }
    if (id > H_HK && id < H_HK + ACT_COUNT) { g_capHk = id - H_HK; ApplyHotkeys(); SetFocus(g_wnd); Redraw(); return; }
}

static bool IsSlider(int id) { return id == H_BITRATE || id == H_QP || id == H_SYSVOL || id == H_MICVOL || id == H_REPLAYSEC; }

/* ================================================================ window */
static void ShowMain() {
    ShowWindow(g_wnd, SW_SHOW);
    if (IsIconic(g_wnd)) ShowWindow(g_wnd, SW_RESTORE);
    SetForegroundWindow(g_wnd);
    SetTimer(g_wnd, TM_UI, 500, nullptr);
}

static void TrayMenu() {
    HMENU m = CreatePopupMenu();
    WCHAR t[96], hk[64];
    AppendMenuW(m, MF_STRING, ID_SHOW, L"Open BD Recorder");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    FormatHotkey(g_set.hkRecord, hk, 64);
    swprintf(t, 96, L"%s\t%s", g_recording ? L"Stop recording" : L"Start recording", hk);
    AppendMenuW(m, MF_STRING | (g_busy ? MF_GRAYED : 0), ID_RECORD, t);
    FormatHotkey(g_set.hkReplayToggle, hk, 64);
    swprintf(t, 96, L"Instant Replay\t%s", hk);
    AppendMenuW(m, MF_STRING | (g_set.replayEnabled ? MF_CHECKED : 0), ID_REPLAYTOGGLE, t);
    FormatHotkey(g_set.hkReplaySave, hk, 64);
    swprintf(t, 96, L"Save replay\t%s", hk);
    AppendMenuW(m, MF_STRING | (g_set.replayEnabled && g_rec->Running() ? 0 : MF_GRAYED), ID_REPLAYSAVE, t);
    FormatHotkey(g_set.hkScreenshot, hk, 64);
    swprintf(t, 96, L"Screenshot\t%s", hk);
    AppendMenuW(m, MF_STRING, ID_SHOT, t);
    AppendMenuW(m, MF_STRING, ID_FOLDER, L"Open recordings folder");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"Exit");
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_wnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
}

static void PerfTick() {
    if (!g_perfOpen) g_perfOpen = PerfOpen();
    PerfSample(&g_perf);
    if (g_perfLog && g_rec->Running()) {
        RecStats st;
        g_rec->GetStats(&st);
        SYSTEMTIME t;
        GetLocalTime(&t);
        fwprintf(g_perfLog, L"%02u:%02u:%02u  %5.2f  %5.1f  %5.1f  %5.1f  %7lld  %5lld  %4lld  %2d\n", t.wHour, t.wMinute, t.wSecond, g_perf.cpu,
                 g_perf.gpu3d, g_perf.gpuEncode, g_perf.ownGpu, st.ticks, st.dropped, st.late, st.queue);
        fflush(g_perfLog);
    }
}

static void Quit() {
    if (g_recording) {
        g_recording = false;
        g_rec->StopFile();
    }
    StopEngine();
    DestroyWindow(g_wnd);
}

static LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: PaintBuffered(h, g_ui, PaintMain); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(h, &p);
        REAL x = (REAL)(p.x / g_ui), y = (REAL)(p.y / g_ui);
        if (y < 44 && x < W - 92) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_MOUSEMOVE: {
        REAL x = (REAL)(GET_X_LPARAM(lp) / g_ui), y = (REAL)(GET_Y_LPARAM(lp) / g_ui);
        if (g_drag) { SliderTo(g_drag, x); return 0; }
        int hv = HitTest(x, y);
        if (hv != g_hover) {
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, h, 0 };
            TrackMouseEvent(&t);
            g_hover = hv;
            Redraw();
        }
        return 0;
    }
    case WM_MOUSELEAVE: if (g_hover) { g_hover = 0; Redraw(); } return 0;
    case WM_LBUTTONDOWN: {
        REAL x = (REAL)(GET_X_LPARAM(lp) / g_ui), y = (REAL)(GET_Y_LPARAM(lp) / g_ui);
        int id = HitTest(x, y);
        if (g_edit) EndEdit(true);
        if (IsSlider(id)) { g_drag = id; SetCapture(h); SliderTo(id, x); return 0; }
        Click(id, x);
        return 0;
    }
    case WM_LBUTTONUP:
        if (g_drag) { int id = g_drag; g_drag = 0; ReleaseCapture(); SliderDone(id); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_hover > H_CLOSE) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (g_capHk) { HotkeyTyped((UINT)wp); return 0; }
        break;
    case WM_SYSCHAR:
        if (g_capHk) return 0;
        break;
    case WM_SYSCOMMAND:
        if (g_capHk && (wp & 0xFFF0) == SC_KEYMENU) return 0;   /* F10 / Alt alone must not open the menu */
        break;
    case WM_CTLCOLOREDIT:
        if ((HWND)lp == g_edit) {
            static HBRUSH br = CreateSolidBrush(RGB(0x19, 0x19, 0x1E));
            SetTextColor((HDC)wp, RGB(0xF2, 0xF2, 0xF5));
            SetBkColor((HDC)wp, RGB(0x19, 0x19, 0x1E));
            return (LRESULT)br;
        }
        break;
    case WM_EDITDONE: EndEdit(wp != 0); return 0;
    case WM_HOTKEY: if (wp > 0 && wp < ACT_COUNT) DoAction((int)wp); return 0;
    case WM_HOOKKEY: DoAction((int)wp); return 0;
    case WM_TRAY:
        if (lp == NIN_BALLOONUSERCLICK && g_adminSeen && !g_set.runAsAdmin) { g_tab = 7; ShowMain(); Redraw(); return 0; }
        if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) ShowMain();
        else if (lp == WM_RBUTTONUP) TrayMenu();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_SHOW: ShowMain(); break;
        case ID_RECORD: ToggleRecording(); break;
        case ID_REPLAYSAVE: SaveReplay(); break;
        case ID_REPLAYTOGGLE: ToggleReplay(); break;
        case ID_SHOT: Screenshot(); break;
        case ID_FOLDER: Click(H_FOLDER, 0); break;
        case ID_EXIT: Quit(); break;
        }
        return 0;
    case WM_JOBDONE: {
        HRESULT hr = (HRESULT)wp;
        g_busy = false;
        if (lp == JOB_FILE) {
            wcscpy_s(g_lastFile, g_curFile);
            WIN32_FILE_ATTRIBUTE_DATA fa;
            double mb = GetFileAttributesExW(g_curFile, GetFileExInfoStandard, &fa) ? (((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) / 1048576.0 : 0;
            if (SUCCEEDED(hr)) {
                SetStatus(false, L"Saved: %s  (%.1f MB)", wcsrchr(g_curFile, L'\\') + 1, mb);
                Notify(COL_GREEN, L"Saved", wcsrchr(g_curFile, L'\\') + 1);
            } else {
                SetStatus(true, L"The recording could not be finished (error 0x%08lX).", (unsigned long)hr);
                Sound(207);
            }
        } else {
            if (SUCCEEDED(hr)) {
                Sound(203);
                SetStatus(false, L"Replay saved: %s", wcsrchr(g_lastFile, L'\\') + 1);
                Notify(COL_GREEN, L"Replay saved", wcsrchr(g_lastFile, L'\\') + 1);
            } else {
                Sound(207);
                SetStatus(true, hr == E_PENDING ? L"Nothing to save yet: Instant Replay just started." : L"The replay could not be saved.");
            }
        }
        EngineSync();
        UpdateTray();
        Redraw();
        return 0;
    }
    case WM_TIMER:
        if (wp == TM_UI) {
            if (g_recording) {
                RecStats st;
                g_rec->GetStats(&st);
                if (g_rec->Failed() || st.sourceLost) {
                    StopRecording();
                    SetStatus(true, st.sourceLost ? L"The recorded window was closed: recording stopped and saved." : L"Recording stopped because of an error; the file was saved.");
                    Sound(207);
                }
                UpdateDot();
            } else if (g_rec->Running() && g_rec->Failed()) {
                StopEngine();
                SetStatus(true, L"Instant Replay stopped because of an error.");
                g_set.replayEnabled = false;
                UpdateTray();
            }
            /* refresh only while something changes (recording, replay, saving); idle = no work at all */
            bool live = g_recording || g_busy || g_rec->Running();
            if (live && IsWindowVisible(h) && !IsIconic(h)) Redraw();
            if (!live) KillTimer(h, TM_UI);
        } else if (wp == TM_PERF) PerfTick();
        else if (wp == TM_MSG) { KillTimer(h, TM_MSG); g_msg[0] = 0; Redraw(); }
        else if (wp == TM_OSD) { KillTimer(h, TM_OSD); ShowWindow(g_osdWnd, SW_HIDE); }
        else if (wp == TM_UPDATE) { SetTimer(h, TM_UPDATE, 6 * 3600 * 1000, nullptr); CheckForUpdates(); }
        return 0;
    case WM_UPDCHECK:
        g_updChecking = false;
        g_updFailed = !wp;
        if (wp) {
            g_updChecked = true;
            strcpy_s(g_updTags, g_updFetched);
            g_updBehind = UpdBehind(g_updTags, g_updLatest, sizeof(g_updLatest));
        }
        Redraw();
        return 0;
    case WM_UPDDONE:
        if (wp && (INT_PTR)ShellExecuteW(nullptr, L"open", g_updFile, L"/silent /run", nullptr, SW_SHOWNORMAL) > 32) return 0;
        g_updState = 2;
        Redraw();
        return 0;
    case WM_APPQUIT: Quit(); return 0;
    case WM_CLOSE: ShowWindow(h, SW_HIDE); return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION:
        if (wp && g_recording) { g_recording = false; g_rec->StopFile(); }   /* Windows shuts down: keep the file */
        return 0;
    case WM_DESTROY:
        UnregisterAll();
        if (g_hookThread) PostThreadMessageW(g_hookTid, WM_QUIT, 0, 0);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static LRESULT CALLBACK DotProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, msg, wp, lp);
}

/* ================================================================ main */
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int show) {
    if (cmd && wcsstr(cmd, L"/exit")) {   /* used by the installer / uninstaller */
        HWND w = FindWindowW(L"BDRecorderMain", nullptr);
        if (w) {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
            PostMessageW(w, WM_APPQUIT, 0, 0);
            if (p) { WaitForSingleObject(p, 10000); CloseHandle(p); }
        }
        return 0;
    }
    GetModuleFileNameW(nullptr, g_exe, MAX_PATH);
    SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, g_dataDir);
    wcscat_s(g_dataDir, L"\\BD Recorder");
    CreateDirectoryW(g_dataDir, nullptr);
    swprintf(g_ini, MAX_PATH, L"%s\\settings.ini", g_dataDir);
    g_elevated = TokenElevated(GetCurrentProcess());
    bool elevatedRelaunch = cmd && wcsstr(cmd, L"/elevated");
    {
        /* "Run as administrator": a normal start hands over to an admin copy (one Windows prompt) */
        Settings pre;
        DefaultSettings(&pre);
        LoadSettings(g_ini, &pre);
        if (pre.runAsAdmin && !g_elevated && !elevatedRelaunch && !FindWindowW(L"BDRecorderMain", nullptr)) {
            WCHAR args[64];
            swprintf(args, 64, L"/elevated%s", cmd && wcsstr(cmd, L"/tray") ? L" /tray" : L"");
            if (RelaunchAsAdmin(args)) return 0;
            /* prompt refused: carry on without admin */
        }
    }
    HANDLE mtx = nullptr;
    for (int i = 0; i < 50; i++) {   /* an admin copy waits until the old copy has closed */
        mtx = CreateMutexW(nullptr, TRUE, L"BDREC_single_instance");
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
        CloseHandle(mtx);
        mtx = nullptr;
        if (!elevatedRelaunch) break;
        Sleep(200);
    }
    if (!mtx) {
        HWND w = FindWindowW(L"BDRecorderMain", nullptr);
        if (w) PostMessageW(w, WM_TRAY, 0, WM_LBUTTONUP);
        return 0;
    }

    g_inst = inst;
    SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    GdiplusStartupInput gsi;
    GdiplusStartup(&g_gdip, &gsi, nullptr);

    bool firstRun = GetFileAttributesW(g_ini) == INVALID_FILE_ATTRIBUTES;
    DefaultSettings(&g_set);
    LoadSettings(g_ini, &g_set);
    OpenLog();
    LogF("BD Recorder %s start%s", BDREC_VERSION_STR, g_elevated ? " (as administrator)" : "");
    g_set.startWithWindows = StartupOn();
    if (g_set.runAsAdmin && g_elevated && g_set.startWithWindows && RunKeyOn()) SetStartup(true);   /* move to the admin logon task */
    DetectHardware(g_set.monitor, &g_hw, g_gpuName, 128);
    {
        MonitorTarget m;
        if (SUCCEEDED(FindMonitor(g_set.monitor, &m))) {
            IMFActivate **list = nullptr;
            UINT32 n = 0;
            if (SUCCEEDED(FindH264Encoders(m.adapterDesc.AdapterLuid, true, &list, &n))) {
                for (UINT32 i = 0; i < n; i++) {
                    if (g_encCount < 8) EncoderName(list[i], g_encNames[g_encCount++], 128);
                    list[i]->Release();
                }
                CoTaskMemFree(list);
            }
        }
    }
    LogF("PC: %ls, %d threads, %dx%d@%d, tier %ls, encoders %d", g_gpuName, g_hw.threads, g_hw.screenW, g_hw.screenH, g_hw.refreshHz,
         TierName(DetectTier(g_hw)), g_encCount);
    SaveAll();

    HDC dc = GetDC(nullptr);
    g_ui = GetDeviceCaps(dc, LOGPIXELSY) / 96.0;
    ReleaseDC(nullptr, dc);

    g_icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    g_iconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!g_icon) g_icon = g_iconSm = LoadIconW(nullptr, IDI_APPLICATION);
    g_iconRec = MakeRecIcon();
    if (!g_iconRec) g_iconRec = g_iconSm;

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hIcon = g_icon;
    wc.hIconSm = g_iconSm;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"BDRecorderMain";
    RegisterClassExW(&wc);
    wc.style = 0;
    wc.lpfnWndProc = DotProc;
    wc.lpszClassName = L"BDRecorderDot";
    RegisterClassExW(&wc);

    int ww = (int)(W * g_ui), wh = (int)(H * g_ui);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_wnd = CreateWindowExW(WS_EX_APPWINDOW, L"BDRecorderMain", L"BD Recorder", WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
                            (wa.left + wa.right - ww) / 2, (wa.top + wa.bottom - wh) / 2, ww, wh, nullptr, nullptr, inst, nullptr);
    NiceFrame(g_wnd);
    /* as admin, let the normal installer / a second start still talk to this window */
    ChangeWindowMessageFilterEx(g_wnd, WM_APPQUIT, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_wnd, WM_TRAY, MSGFLT_ALLOW, nullptr);
    g_dotWnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                               L"BDRecorderDot", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
    SetWindowDisplayAffinity(g_dotWnd, 0x11 /* WDA_EXCLUDEFROMCAPTURE, Windows 10 2004+ */);
    g_osdWnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                               L"BDRecorderDot", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
    SetWindowDisplayAffinity(g_osdWnd, 0x11);

    g_rec = new Recorder();

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_wnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = g_iconSm;
    wcscpy_s(g_nid.szTip, L"BD Recorder");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    ApplyHotkeys();
    g_fgHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, ForegroundChanged, 0, 0, WINEVENT_OUTOFCONTEXT);
    ForegroundChanged(nullptr, 0, GetForegroundWindow(), 0, 0, 0, 0);   /* an admin game may already be in front */
    if (g_set.replayEnabled) EngineSync();
    UpdateTray();

    if (cmd && wcsstr(cmd, L"/tray") && !firstRun) show = SW_HIDE;
    if (cmd && wcsstr(cmd, L"/show")) { show = SW_SHOWNORMAL; g_tab = 7; }
    ShowWindow(g_wnd, show);
    if (show != SW_HIDE) SetTimer(g_wnd, TM_UI, 500, nullptr);
    SetTimer(g_wnd, TM_UPDATE, 5000, nullptr);
    if (firstRun) {
        WCHAR hk[64];
        FormatHotkey(g_set.hkRecord, hk, 64);
        SetStatus(false, L"Welcome! Press %s to start and stop recording. Everything can be changed in the tabs on the left.", hk);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_fgHook) UnhookWinEvent(g_fgHook);
    if (g_rec->Running()) g_rec->Stop();
    delete g_rec;
    if (g_hookThread) { WaitForSingleObject(g_hookThread, 1000); CloseHandle(g_hookThread); }
    PerfClose();
    LogF("BD Recorder exit");
    LogClose();
    GdiplusShutdown(g_gdip);
    MFShutdown();
    CoUninitialize();
    if (mtx) CloseHandle(mtx);
    return 0;
}
