#include "settings.h"
#include <stdio.h>
#include <wchar.h>

/* ---------------------------------------------------------------- presets */

const WCHAR *TierName(Tier t) {
    return t == TIER_HIGH ? L"High" : t == TIER_MEDIUM ? L"Medium" : L"Low";
}

/* The tier comes from the GPU that does the work (the one owning the captured
 * monitor), its encoder, and the CPU. Integrated GPUs share the game's GPU, so
 * they get Low unless the CPU is a modern 8+ thread part (newer iGPUs). */
Tier DetectTier(const HwInfo &hw) {
    if (!hw.hwEncoder) return TIER_LOW;
    if (!hw.dedicatedGpu) return hw.threads >= 8 ? TIER_MEDIUM : TIER_LOW;
    if (hw.vramMB < 2048) return TIER_LOW;
    if (hw.vramMB >= 6144 && hw.threads >= 8) return TIER_HIGH;
    return TIER_MEDIUM;
}

int MaxFps(const HwInfo &hw) {
    /* Desktop capture cannot give more new frames than the screen shows. 59 Hz = 59.94, record 60. */
    int r = hw.refreshHz;
    if (r <= 0) r = 60;
    if (r >= 59 && r <= 61) r = 60;
    return r > 240 ? 240 : r;
}

void OutputSize(int screenW, int screenH, int targetH, int *w, int *h) {
    if (screenW <= 0 || screenH <= 0) { *w = *h = 0; return; }
    if (targetH <= 0 || targetH >= screenH) { *w = screenW & ~1; *h = screenH & ~1; return; }
    int ow = (int)((long long)screenW * targetH * 2 / screenH + 1) / 2;   /* rounded */
    *w = ow & ~1;
    *h = targetH & ~1;
}

int BitrateFor(Tier t, int w, int h, int fps) {
    /* bits per pixel per frame: H.264 hardware encoders look clean around these values */
    double bpp = t == TIER_HIGH ? 0.16 : t == TIER_MEDIUM ? 0.12 : 0.14;
    double kbps = (double)w * h * fps * bpp / 1000.0;
    int r = (int)(kbps / 500.0 + 0.5) * 500;
    if (r < 2000) r = 2000;
    if (r > 80000) r = 80000;
    return r;
}

VideoConfig PresetVideo(Tier t, const HwInfo &hw) {
    VideoConfig v = {};
    int fpsCap = MaxFps(hw);
    v.rc = RC_VBR;
    v.keyframeSec = 2;
    v.qp = 23;
    if (t == TIER_LOW) {
        v.height = 720;
        v.fps = hw.hwEncoder ? 60 : 30;   /* software encoding: keep the CPU alive */
        v.qualityVsSpeed = 20;
    } else if (t == TIER_MEDIUM) {
        v.height = 1080;
        v.fps = 60;
        v.qualityVsSpeed = 50;
    } else {
        v.height = 1440;
        v.fps = 60;
        v.qualityVsSpeed = 80;
    }
    if (v.fps > fpsCap) v.fps = fpsCap;
    if (hw.screenH > 0 && v.height >= hw.screenH) v.height = 0;   /* native */
    int w, h;
    OutputSize(hw.screenW, hw.screenH, v.height, &w, &h);
    v.bitrateKbps = BitrateFor(t, w ? w : 1280, h ? h : 720, v.fps);
    return v;
}

VideoConfig ResolveVideo(const Settings &s, const HwInfo &hw) {
    VideoConfig v;
    switch (s.preset) {
    case PRESET_LOW: v = PresetVideo(TIER_LOW, hw); break;
    case PRESET_MEDIUM: v = PresetVideo(TIER_MEDIUM, hw); break;
    case PRESET_HIGH: v = PresetVideo(TIER_HIGH, hw); break;
    case PRESET_CUSTOM: v = s.custom; break;
    default: v = PresetVideo(DetectTier(hw), hw); break;
    }
    int cap = MaxFps(hw);
    if (v.fps > cap) v.fps = cap;
    if (v.fps < 10) v.fps = 10;
    if (hw.screenH > 0 && v.height >= hw.screenH) v.height = 0;
    return v;
}

/* ---------------------------------------------------------------- hotkeys */

struct KeyName { UINT vk; const WCHAR *name; };
static const KeyName kKeys[] = {
    { VK_SPACE, L"Space" }, { VK_TAB, L"Tab" }, { VK_RETURN, L"Enter" }, { VK_BACK, L"Backspace" },
    { VK_INSERT, L"Insert" }, { VK_DELETE, L"Delete" }, { VK_HOME, L"Home" }, { VK_END, L"End" },
    { VK_PRIOR, L"PageUp" }, { VK_NEXT, L"PageDown" }, { VK_UP, L"Up" }, { VK_DOWN, L"Down" },
    { VK_LEFT, L"Left" }, { VK_RIGHT, L"Right" }, { VK_SNAPSHOT, L"PrintScreen" }, { VK_PAUSE, L"Pause" },
    { VK_SCROLL, L"ScrollLock" }, { VK_NUMPAD0, L"Num0" }, { VK_NUMPAD1, L"Num1" }, { VK_NUMPAD2, L"Num2" },
    { VK_NUMPAD3, L"Num3" }, { VK_NUMPAD4, L"Num4" }, { VK_NUMPAD5, L"Num5" }, { VK_NUMPAD6, L"Num6" },
    { VK_NUMPAD7, L"Num7" }, { VK_NUMPAD8, L"Num8" }, { VK_NUMPAD9, L"Num9" }, { VK_MULTIPLY, L"Num*" },
    { VK_ADD, L"Num+" }, { VK_SUBTRACT, L"Num-" }, { VK_DIVIDE, L"Num/" }, { VK_OEM_3, L"`" },
};

static bool Eq(const WCHAR *a, int n, const WCHAR *b) { return (int)wcslen(b) == n && _wcsnicmp(a, b, n) == 0; }

static bool ParseKey(const WCHAR *p, int n, UINT *vk) {
    if (n == 1) {
        WCHAR c = towupper(p[0]);
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) { *vk = c; return true; }
    }
    if ((p[0] == L'F' || p[0] == L'f') && n >= 2 && n <= 3) {
        int f = _wtoi(p + 1);
        if (f >= 1 && f <= 24) { *vk = VK_F1 + f - 1; return true; }
    }
    for (const KeyName &k : kKeys) if (Eq(p, n, k.name)) { *vk = k.vk; return true; }
    return false;
}

bool ParseHotkey(const WCHAR *text, Hotkey *hk) {
    Hotkey r = { 0, 0 };
    if (!text) return false;
    while (*text == L' ') text++;
    if (!*text || _wcsicmp(text, L"none") == 0) { *hk = r; return true; }
    const WCHAR *p = text;
    while (*p) {
        const WCHAR *e = p;
        /* a part ends at '+', except a lone "+" key after "Num" handled by the table */
        while (*e && !(*e == L'+' && e > p && !(e - p == 3 && _wcsnicmp(p, L"Num", 3) == 0))) e++;
        int n = (int)(e - p);
        while (n > 0 && p[n - 1] == L' ') n--;
        if (n <= 0) return false;
        if (Eq(p, n, L"Alt")) r.mods |= MOD_ALT;
        else if (Eq(p, n, L"Ctrl") || Eq(p, n, L"Control")) r.mods |= MOD_CONTROL;
        else if (Eq(p, n, L"Shift")) r.mods |= MOD_SHIFT;
        else if (Eq(p, n, L"Win")) r.mods |= MOD_WIN;
        else {
            if (r.vk) return false;       /* two keys */
            if (!ParseKey(p, n, &r.vk)) return false;
        }
        p = *e ? e + 1 : e;
        while (*p == L' ') p++;
    }
    if (!r.vk) return false;              /* only modifiers */
    *hk = r;
    return true;
}

void FormatHotkey(Hotkey hk, WCHAR *out, int cch) {
    if (!hk.vk) { wcsncpy_s(out, cch, L"None", _TRUNCATE); return; }
    WCHAR key[24] = L"?";
    if ((hk.vk >= 'A' && hk.vk <= 'Z') || (hk.vk >= '0' && hk.vk <= '9')) swprintf(key, 24, L"%c", (WCHAR)hk.vk);
    else if (hk.vk >= VK_F1 && hk.vk <= VK_F24) swprintf(key, 24, L"F%u", hk.vk - VK_F1 + 1);
    else for (const KeyName &k : kKeys) if (k.vk == hk.vk) { wcsncpy_s(key, 24, k.name, _TRUNCATE); break; }
    swprintf(out, cch, L"%s%s%s%s%s", (hk.mods & MOD_CONTROL) ? L"Ctrl+" : L"", (hk.mods & MOD_ALT) ? L"Alt+" : L"",
             (hk.mods & MOD_SHIFT) ? L"Shift+" : L"", (hk.mods & MOD_WIN) ? L"Win+" : L"", key);
}

/* ---------------------------------------------------------------- file names */

static void Put(WCHAR *out, int cch, int *n, const WCHAR *s) {
    while (*s && *n < cch - 1) out[(*n)++] = *s++;
}

void ExpandFileName(const WCHAR *pattern, const SYSTEMTIME &t, const WCHAR *app, WCHAR *out, int cch) {
    int n = 0;
    WCHAR b[32];
    for (const WCHAR *p = pattern; *p && n < cch - 1;) {
        if (*p == L'{') {
            const WCHAR *e = wcschr(p, L'}');
            if (e) {
                int k = (int)(e - p - 1);
                const WCHAR *tok = p + 1;
                bool ok = true;
                if (Eq(tok, k, L"date")) swprintf(b, 32, L"%04u-%02u-%02u", t.wYear, t.wMonth, t.wDay);
                else if (Eq(tok, k, L"time")) swprintf(b, 32, L"%02u-%02u-%02u", t.wHour, t.wMinute, t.wSecond);
                else if (k == 4 && wcsncmp(tok, L"YYYY", 4) == 0) swprintf(b, 32, L"%04u", t.wYear);
                else if (k == 2 && wcsncmp(tok, L"MM", 2) == 0) swprintf(b, 32, L"%02u", t.wMonth);
                else if (k == 2 && wcsncmp(tok, L"DD", 2) == 0) swprintf(b, 32, L"%02u", t.wDay);
                else if (k == 2 && wcsncmp(tok, L"hh", 2) == 0) swprintf(b, 32, L"%02u", t.wHour);
                else if (k == 2 && wcsncmp(tok, L"mm", 2) == 0) swprintf(b, 32, L"%02u", t.wMinute);
                else if (k == 2 && wcsncmp(tok, L"ss", 2) == 0) swprintf(b, 32, L"%02u", t.wSecond);
                else if (Eq(tok, k, L"app")) { b[0] = 0; Put(out, cch, &n, (app && *app) ? app : L"Desktop"); }
                else ok = false;
                if (ok) { Put(out, cch, &n, b); p = e + 1; continue; }
            }
        }
        out[n++] = *p++;
    }
    out[n] = 0;
    for (int i = 0; i < n; i++) {
        WCHAR c = out[i];
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) out[i] = L'_';
    }
    while (n > 0 && (out[n - 1] == L' ' || out[n - 1] == L'.')) out[--n] = 0;   /* Windows strips these */
    if (n == 0) wcsncpy_s(out, cch, L"BD-Rec", _TRUNCATE);
}

/* ---------------------------------------------------------------- geometry */

void FitRect(int srcW, int srcH, int dstW, int dstH, RECT *r) {
    if (srcW <= 0 || srcH <= 0) { SetRect(r, 0, 0, dstW, dstH); return; }
    long long a = (long long)srcW * dstH, b = (long long)dstW * srcH;
    int w, h;
    if (a > b) { w = dstW; h = (int)((long long)dstW * srcH * 2 / srcW + 1) / 2; }   /* wider: bars top/bottom */
    else { h = dstH; w = (int)((long long)dstH * srcW * 2 / srcH + 1) / 2; }          /* taller: bars left/right */
    /* within 1 % of the target: fill it (1366x768 -> 1280x720 is 0.1 % off) */
    if (w >= dstW * 99 / 100) w = dstW;
    if (h >= dstH * 99 / 100) h = dstH;
    w &= ~1; h &= ~1;
    int x = ((dstW - w) / 2) & ~1, y = ((dstH - h) / 2) & ~1;
    SetRect(r, x, y, x + w, y + h);
}

/* ---------------------------------------------------------------- settings.ini */

void DefaultSettings(Settings *s) {
    ZeroMemory(s, sizeof(*s));
    s->preset = PRESET_AUTO;
    s->custom.height = 720; s->custom.fps = 60; s->custom.rc = RC_VBR; s->custom.bitrateKbps = 8000;
    s->custom.qp = 23; s->custom.keyframeSec = 2; s->custom.qualityVsSpeed = 50;
    wcscpy_s(s->encoder, L"auto");
    s->monitor = 0;
    s->cursor = true;
    s->sysAudio = true; s->sysVolume = 100;
    s->mic = false; s->micVolume = 100;
    s->micClean = true; s->micNoise = 3;   /* AI (RNNoise): best, ~0.5 % CPU on an i5-4570 */
    s->hkRecord = { MOD_ALT, VK_F9 };
    s->hkReplaySave = { MOD_ALT, VK_F10 };
    s->hkReplayToggle = { MOD_ALT | MOD_SHIFT, VK_F10 };
    s->hkScreenshot = { MOD_ALT, VK_F12 };
    s->hkMicMute = { MOD_ALT, VK_F8 };
    s->keyboardHook = false;
    s->replayEnabled = false; s->replaySeconds = 30;
    wcscpy_s(s->namePattern, L"BD-Rec_{date}_{time}");
    s->sounds = true; s->notifications = true; s->recDot = false; s->startWithWindows = false; s->perfLog = false; s->runAsAdmin = false;
}

static int Clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void ClampSettings(Settings *s) {
    s->preset = Clamp(s->preset, PRESET_AUTO, PRESET_CUSTOM);
    VideoConfig &v = s->custom;
    if (v.height != 0) v.height = Clamp(v.height, 240, 4320) & ~1;
    v.fps = Clamp(v.fps, 10, 240);
    v.rc = (RateControl)Clamp(v.rc, RC_CBR, RC_CQP);
    v.bitrateKbps = Clamp(v.bitrateKbps, 1000, 150000);
    v.qp = Clamp(v.qp, 10, 51);
    v.keyframeSec = Clamp(v.keyframeSec, 1, 10);
    v.qualityVsSpeed = Clamp(v.qualityVsSpeed, 0, 100);
    s->monitor = Clamp(s->monitor, 0, 15);
    s->captureMode = Clamp(s->captureMode, 0, 1);
    s->sysVolume = Clamp(s->sysVolume, 0, 200);
    s->micVolume = Clamp(s->micVolume, 0, 200);
    s->micNoise = Clamp(s->micNoise, 0, 3);   /* 3 = AI (RNNoise) */
    s->replaySeconds = Clamp(s->replaySeconds, 15, 120);
    if (!s->namePattern[0]) wcscpy_s(s->namePattern, L"BD-Rec_{date}_{time}");
    if (!s->encoder[0]) wcscpy_s(s->encoder, L"auto");
}

static const WCHAR *kPresetNames[] = { L"auto", L"low", L"medium", L"high", L"custom" };
static const WCHAR *kRcNames[] = { L"cbr", L"vbr", L"cqp" };

static int ReadInt(const WCHAR *ini, const WCHAR *sec, const WCHAR *key, int def) {
    return (int)GetPrivateProfileIntW(sec, key, def, ini);
}
static bool ReadBool(const WCHAR *ini, const WCHAR *sec, const WCHAR *key, bool def) {
    return ReadInt(ini, sec, key, def ? 1 : 0) != 0;
}
static void ReadStr(const WCHAR *ini, const WCHAR *sec, const WCHAR *key, WCHAR *out, int cch) {
    WCHAR def[512];
    wcsncpy_s(def, out, _TRUNCATE);
    GetPrivateProfileStringW(sec, key, def, out, cch, ini);
}
static int ReadEnum(const WCHAR *ini, const WCHAR *sec, const WCHAR *key, const WCHAR **names, int n, int def) {
    WCHAR b[32] = L"";
    GetPrivateProfileStringW(sec, key, L"", b, 32, ini);
    for (int i = 0; i < n; i++) if (_wcsicmp(b, names[i]) == 0) return i;
    return def;
}
static void ReadHotkey(const WCHAR *ini, const WCHAR *key, Hotkey *hk) {
    WCHAR b[64] = L"";
    GetPrivateProfileStringW(L"Hotkeys", key, L"", b, 64, ini);
    Hotkey h;
    if (b[0] && ParseHotkey(b, &h)) *hk = h;   /* a bad value keeps the default */
}

void LoadSettings(const WCHAR *ini, Settings *s) {
    s->preset = ReadEnum(ini, L"Video", L"Preset", kPresetNames, 5, s->preset);
    WCHAR res[16] = L"";
    GetPrivateProfileStringW(L"Video", L"Resolution", L"", res, 16, ini);
    if (_wcsicmp(res, L"native") == 0) s->custom.height = 0;
    else if (res[0]) s->custom.height = _wtoi(res);
    s->custom.fps = ReadInt(ini, L"Video", L"FPS", s->custom.fps);
    s->custom.rc = (RateControl)ReadEnum(ini, L"Video", L"RateControl", kRcNames, 3, s->custom.rc);
    s->custom.bitrateKbps = ReadInt(ini, L"Video", L"BitrateKbps", s->custom.bitrateKbps);
    s->custom.qp = ReadInt(ini, L"Video", L"QP", s->custom.qp);
    s->custom.keyframeSec = ReadInt(ini, L"Video", L"KeyframeSec", s->custom.keyframeSec);
    s->custom.qualityVsSpeed = ReadInt(ini, L"Video", L"QualityVsSpeed", s->custom.qualityVsSpeed);
    ReadStr(ini, L"Video", L"Encoder", s->encoder, 128);

    s->monitor = ReadInt(ini, L"Capture", L"Monitor", s->monitor);
    s->cursor = ReadBool(ini, L"Capture", L"Cursor", s->cursor);
    s->captureMode = ReadInt(ini, L"Capture", L"Mode", s->captureMode);
    ReadStr(ini, L"Capture", L"WindowExe", s->windowExe, MAX_PATH);
    ReadStr(ini, L"Capture", L"WindowTitle", s->windowTitle, 256);

    s->sysAudio = ReadBool(ini, L"Audio", L"System", s->sysAudio);
    s->sysVolume = ReadInt(ini, L"Audio", L"SystemVolume", s->sysVolume);
    s->mic = ReadBool(ini, L"Audio", L"Mic", s->mic);
    ReadStr(ini, L"Audio", L"MicDevice", s->micDevice, 256);
    s->micVolume = ReadInt(ini, L"Audio", L"MicVolume", s->micVolume);
    s->micClean = ReadBool(ini, L"Audio", L"MicClean", s->micClean);
    s->micNoise = ReadInt(ini, L"Audio", L"MicNoise", s->micNoise);

    ReadHotkey(ini, L"Record", &s->hkRecord);
    ReadHotkey(ini, L"ReplaySave", &s->hkReplaySave);
    ReadHotkey(ini, L"ReplayToggle", &s->hkReplayToggle);
    ReadHotkey(ini, L"Screenshot", &s->hkScreenshot);
    ReadHotkey(ini, L"MicMute", &s->hkMicMute);
    s->keyboardHook = ReadBool(ini, L"Hotkeys", L"KeyboardHook", s->keyboardHook);

    s->replayEnabled = ReadBool(ini, L"Replay", L"Enabled", s->replayEnabled);
    s->replaySeconds = ReadInt(ini, L"Replay", L"Seconds", s->replaySeconds);

    ReadStr(ini, L"Output", L"Folder", s->outDir, MAX_PATH);
    ReadStr(ini, L"Output", L"Pattern", s->namePattern, 128);
    ReadStr(ini, L"Output", L"LogFolder", s->logDir, MAX_PATH);

    s->sounds = ReadBool(ini, L"General", L"Sounds", s->sounds);
    s->notifications = ReadBool(ini, L"General", L"Notifications", s->notifications);
    s->recDot = ReadBool(ini, L"General", L"RecDot", s->recDot);
    s->startWithWindows = ReadBool(ini, L"General", L"StartWithWindows", s->startWithWindows);
    s->perfLog = ReadBool(ini, L"General", L"PerfLog", s->perfLog);
    s->runAsAdmin = ReadBool(ini, L"General", L"RunAsAdmin", s->runAsAdmin);
    ClampSettings(s);
}

static bool W(const WCHAR *ini, const WCHAR *sec, const WCHAR *key, const WCHAR *v) {
    return WritePrivateProfileStringW(sec, key, v, ini) != 0;
}
static bool WI(const WCHAR *ini, const WCHAR *sec, const WCHAR *key, int v) {
    WCHAR b[16]; swprintf(b, 16, L"%d", v); return W(ini, sec, key, b);
}
static bool WH(const WCHAR *ini, const WCHAR *key, Hotkey hk) {
    WCHAR b[64]; FormatHotkey(hk, b, 64); return W(ini, L"Hotkeys", key, b);
}

bool SaveSettings(const WCHAR *ini, const Settings *s) {
    bool ok = true;
    WCHAR res[16];
    if (s->custom.height == 0) wcscpy_s(res, L"native"); else swprintf(res, 16, L"%d", s->custom.height);
    ok &= W(ini, L"Video", L"Preset", kPresetNames[s->preset]);
    ok &= W(ini, L"Video", L"Resolution", res);
    ok &= WI(ini, L"Video", L"FPS", s->custom.fps);
    ok &= W(ini, L"Video", L"RateControl", kRcNames[s->custom.rc]);
    ok &= WI(ini, L"Video", L"BitrateKbps", s->custom.bitrateKbps);
    ok &= WI(ini, L"Video", L"QP", s->custom.qp);
    ok &= WI(ini, L"Video", L"KeyframeSec", s->custom.keyframeSec);
    ok &= WI(ini, L"Video", L"QualityVsSpeed", s->custom.qualityVsSpeed);
    ok &= W(ini, L"Video", L"Encoder", s->encoder);
    ok &= WI(ini, L"Capture", L"Monitor", s->monitor);
    ok &= WI(ini, L"Capture", L"Cursor", s->cursor);
    ok &= WI(ini, L"Capture", L"Mode", s->captureMode);
    ok &= W(ini, L"Capture", L"WindowExe", s->windowExe);
    ok &= W(ini, L"Capture", L"WindowTitle", s->windowTitle);
    ok &= WI(ini, L"Audio", L"System", s->sysAudio);
    ok &= WI(ini, L"Audio", L"SystemVolume", s->sysVolume);
    ok &= WI(ini, L"Audio", L"Mic", s->mic);
    ok &= W(ini, L"Audio", L"MicDevice", s->micDevice);
    ok &= WI(ini, L"Audio", L"MicVolume", s->micVolume);
    ok &= WI(ini, L"Audio", L"MicClean", s->micClean);
    ok &= WI(ini, L"Audio", L"MicNoise", s->micNoise);
    ok &= WH(ini, L"Record", s->hkRecord);
    ok &= WH(ini, L"ReplaySave", s->hkReplaySave);
    ok &= WH(ini, L"ReplayToggle", s->hkReplayToggle);
    ok &= WH(ini, L"Screenshot", s->hkScreenshot);
    ok &= WH(ini, L"MicMute", s->hkMicMute);
    ok &= WI(ini, L"Hotkeys", L"KeyboardHook", s->keyboardHook);
    ok &= WI(ini, L"Replay", L"Enabled", s->replayEnabled);
    ok &= WI(ini, L"Replay", L"Seconds", s->replaySeconds);
    ok &= W(ini, L"Output", L"Folder", s->outDir);
    ok &= W(ini, L"Output", L"Pattern", s->namePattern);
    ok &= W(ini, L"Output", L"LogFolder", s->logDir);
    ok &= WI(ini, L"General", L"Sounds", s->sounds);
    ok &= WI(ini, L"General", L"Notifications", s->notifications);
    ok &= WI(ini, L"General", L"RecDot", s->recDot);
    ok &= WI(ini, L"General", L"StartWithWindows", s->startWithWindows);
    ok &= WI(ini, L"General", L"PerfLog", s->perfLog);
    ok &= WI(ini, L"General", L"RunAsAdmin", s->runAsAdmin);
    return ok;
}
