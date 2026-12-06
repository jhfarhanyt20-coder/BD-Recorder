/* BD Recorder settings: the Settings struct, presets (Low / Medium / High),
 * automatic hardware tier detection, hotkey text, file-name pattern and the
 * settings.ini reader/writer. Everything here is pure (no D3D/MF), so it is
 * unit-tested in tests\settings_test.cpp. */
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

enum Tier { TIER_LOW = 0, TIER_MEDIUM = 1, TIER_HIGH = 2 };
enum PresetId { PRESET_AUTO = 0, PRESET_LOW, PRESET_MEDIUM, PRESET_HIGH, PRESET_CUSTOM };
enum RateControl { RC_CBR = 0, RC_VBR = 1, RC_CQP = 2 };
enum GpuVendor { VENDOR_OTHER = 0, VENDOR_INTEL, VENDOR_AMD, VENDOR_NVIDIA };

struct Hotkey { UINT mods; UINT vk; };   /* mods: MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN; vk 0 = none */

/* What the PC has, as far as the presets care. Filled by hwdetect. */
struct HwInfo {
    GpuVendor gpuVendor;     /* GPU that owns the captured monitor */
    bool dedicatedGpu;       /* that GPU has its own video memory (>= 512 MB) */
    UINT vramMB;             /* its dedicated video memory */
    int threads;             /* logical CPU processors */
    bool hwEncoder;          /* a hardware H.264 encoder exists on that GPU */
    int screenW, screenH, refreshHz;
};

/* The video part of a preset (also what "Custom" stores). */
struct VideoConfig {
    int height;              /* output height, 0 = native; never above the screen */
    int fps;
    RateControl rc;
    int bitrateKbps;         /* CBR / VBR */
    int qp;                  /* CQP */
    int keyframeSec;
    int qualityVsSpeed;      /* encoder speed (0 fastest) .. quality (100) */
};

struct Settings {
    int preset;                     /* PresetId */
    VideoConfig custom;             /* used when preset == PRESET_CUSTOM */
    WCHAR encoder[128];             /* L"auto" or an encoder's friendly name */
    int monitor;                    /* 0 = first output */
    int captureMode;                /* 0 = whole monitor, 1 = one window */
    WCHAR windowExe[MAX_PATH];      /* window mode: the program, e.g. HD-Player.exe */
    WCHAR windowTitle[256];         /* window mode: title, used when the exe matches several */
    bool cursor;
    bool sysAudio; int sysVolume;   /* volume 0..200 % */
    bool mic; WCHAR micDevice[256]; int micVolume;   /* micDevice empty = default */
    bool micClean; int micNoise;    /* voice cleanup on/off; noise reduction 0 low 1 medium 2 high 3 AI */
    Hotkey hkRecord, hkReplaySave, hkReplayToggle, hkScreenshot, hkMicMute;
    bool keyboardHook;              /* low-level hook fallback for games that block RegisterHotKey */
    bool replayEnabled; int replaySeconds;
    WCHAR outDir[MAX_PATH];         /* empty = default (Videos\BD Recorder) */
    WCHAR namePattern[128];
    WCHAR logDir[MAX_PATH];         /* empty = "Logs" inside the output folder (never in AppData / Temp) */
    bool sounds, notifications, recDot, startWithWindows, perfLog;
    bool runAsAdmin;                /* needed when the game / emulator runs as admin (e.g. BlueStacks) */
};

/* ---- presets ---- */
Tier DetectTier(const HwInfo &hw);
VideoConfig PresetVideo(Tier t, const HwInfo &hw);
/* The video config that will really be used: Auto -> detected tier, Custom -> custom, clamped to the screen. */
VideoConfig ResolveVideo(const Settings &s, const HwInfo &hw);
/* Output size for a target height, keeping the screen's aspect; even numbers; never above native. */
void OutputSize(int screenW, int screenH, int targetH, int *w, int *h);
int BitrateFor(Tier t, int w, int h, int fps);
int MaxFps(const HwInfo &hw);
const WCHAR *TierName(Tier t);

/* ---- settings.ini ---- */
void DefaultSettings(Settings *s);
void ClampSettings(Settings *s);
void LoadSettings(const WCHAR *ini, Settings *s);   /* missing keys keep their defaults */
bool SaveSettings(const WCHAR *ini, const Settings *s);

/* ---- hotkeys: "Alt+F9", "Ctrl+Shift+R", "None" ---- */
bool ParseHotkey(const WCHAR *text, Hotkey *hk);
void FormatHotkey(Hotkey hk, WCHAR *out, int cch);

/* ---- file names ---- */
/* Tokens: {date}=YYYY-MM-DD {time}=HH-MM-SS {YYYY} {MM} {DD} {hh} {mm} {ss} {app}.
 * Characters Windows does not allow in file names become '_'. No extension added. */
void ExpandFileName(const WCHAR *pattern, const SYSTEMTIME &t, const WCHAR *app, WCHAR *out, int cch);

/* ---- geometry ---- */
/* Largest rect with the source aspect inside dst, centred, even coordinates (letterbox / pillarbox). */
void FitRect(int srcW, int srcH, int dstW, int dstH, RECT *r);
