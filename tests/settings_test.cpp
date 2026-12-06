/* Unit tests: tier detection, presets, output size, bitrate, hotkeys, file
 * names, letterbox math, settings.ini round trip, H.264 SPS/PPS extraction. */
#include "../src/settings/settings.h"
#include "../src/encoder/h264_util.h"
#include <stdio.h>
#include <string.h>

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static HwInfo Hw(GpuVendor v, bool ded, UINT vram, int threads, bool enc, int w, int h, int hz) {
    HwInfo x = { v, ded, vram, threads, enc, w, h, hz };
    return x;
}

static void TestTier() {
    /* this PC: i5-4570 + HD 4600 */
    HwInfo me = Hw(VENDOR_INTEL, false, 112, 4, true, 1366, 768, 60);
    CHECK(DetectTier(me) == TIER_LOW);
    CHECK(DetectTier(Hw(VENDOR_INTEL, false, 128, 12, true, 1920, 1080, 60)) == TIER_MEDIUM);   /* modern iGPU laptop */
    CHECK(DetectTier(Hw(VENDOR_NVIDIA, true, 1024, 4, true, 1920, 1080, 60)) == TIER_LOW);      /* GT 710 class */
    CHECK(DetectTier(Hw(VENDOR_NVIDIA, true, 4096, 6, true, 1920, 1080, 60)) == TIER_MEDIUM);   /* GTX 1650 */
    CHECK(DetectTier(Hw(VENDOR_NVIDIA, true, 8192, 16, true, 2560, 1440, 144)) == TIER_HIGH);   /* RTX 3070 */
    CHECK(DetectTier(Hw(VENDOR_NVIDIA, true, 8192, 4, true, 1920, 1080, 144)) == TIER_MEDIUM);  /* weak CPU */
    CHECK(DetectTier(Hw(VENDOR_OTHER, true, 8192, 16, false, 1920, 1080, 60)) == TIER_LOW);     /* no encoder */
}

static void TestPresets() {
    HwInfo me = Hw(VENDOR_INTEL, false, 112, 4, true, 1366, 768, 60);
    VideoConfig low = PresetVideo(TIER_LOW, me);
    CHECK(low.height == 720 && low.fps == 60 && low.rc == RC_VBR && low.keyframeSec == 2);
    CHECK(low.bitrateKbps == 7500);
    VideoConfig med = PresetVideo(TIER_MEDIUM, me);
    CHECK(med.height == 0);                               /* 1080 > 768: native */
    HwInfo fhd = Hw(VENDOR_NVIDIA, true, 4096, 8, true, 1920, 1080, 144);
    VideoConfig m2 = PresetVideo(TIER_MEDIUM, fhd);
    CHECK(m2.height == 0 && m2.fps == 60 && m2.bitrateKbps == 15000);
    HwInfo qhd = Hw(VENDOR_NVIDIA, true, 12288, 16, true, 2560, 1440, 165);
    VideoConfig hi = PresetVideo(TIER_HIGH, qhd);
    CHECK(hi.height == 0 && hi.bitrateKbps == 35500);
    HwInfo uhd = Hw(VENDOR_NVIDIA, true, 12288, 16, true, 3840, 2160, 60);
    CHECK(PresetVideo(TIER_HIGH, uhd).height == 1440);
    /* no hardware encoder: 30 fps */
    CHECK(PresetVideo(TIER_LOW, Hw(VENDOR_OTHER, false, 0, 4, false, 1920, 1080, 60)).fps == 30);
    /* 50 Hz screen: never more fps than the screen */
    CHECK(PresetVideo(TIER_LOW, Hw(VENDOR_INTEL, false, 0, 4, true, 1920, 1080, 50)).fps == 50);
    CHECK(PresetVideo(TIER_LOW, Hw(VENDOR_INTEL, false, 0, 4, true, 1920, 1080, 59)).fps == 60);

    Settings s;
    DefaultSettings(&s);
    CHECK(ResolveVideo(s, me).height == 720);              /* auto on this PC = Low */
    s.preset = PRESET_CUSTOM;
    s.custom.fps = 144;
    s.custom.height = 1080;
    VideoConfig c = ResolveVideo(s, me);
    CHECK(c.fps == 60 && c.height == 0);                   /* clamped to a 60 Hz 768p screen */
}

static void TestSizes() {
    int w, h;
    OutputSize(1366, 768, 720, &w, &h);  CHECK(w == 1280 && h == 720);
    OutputSize(1366, 768, 0, &w, &h);    CHECK(w == 1366 && h == 768);
    OutputSize(1366, 768, 1080, &w, &h); CHECK(w == 1366 && h == 768);
    OutputSize(1920, 1080, 720, &w, &h); CHECK(w == 1280 && h == 720);
    OutputSize(2560, 1080, 720, &w, &h); CHECK(w == 1706 && h == 720);   /* ultrawide, even */
    OutputSize(1920, 1080, 540, &w, &h); CHECK(w == 960 && h == 540);
    OutputSize(1280, 1024, 720, &w, &h); CHECK(w == 900 && h == 720);
    CHECK(BitrateFor(TIER_LOW, 1280, 720, 30) == 4000);
    CHECK(BitrateFor(TIER_LOW, 320, 240, 30) == 2000);    /* floor */

    RECT r;
    FitRect(1366, 768, 1280, 720, &r);  CHECK(r.left == 0 && r.top == 0 && r.right == 1280 && r.bottom == 720);
    FitRect(1920, 1080, 1280, 720, &r); CHECK(r.left == 0 && r.right == 1280 && r.bottom == 720);
    FitRect(1280, 1024, 1280, 720, &r); CHECK(r.top == 0 && r.bottom == 720 && r.right - r.left == 900 && r.left == 190);
    FitRect(2560, 1080, 1280, 720, &r); CHECK(r.left == 0 && r.right == 1280 && r.bottom - r.top == 540 && r.top == 90);
    /* 9:16 crop target later: 1080x1920 from 16:9 = bars top/bottom */
    FitRect(1920, 1080, 1080, 1920, &r); CHECK(r.right - r.left == 1080 && (r.bottom - r.top) == 608);   /* 607.5 -> 608 */
}

static void TestHotkeys() {
    Hotkey h;
    CHECK(ParseHotkey(L"Alt+F9", &h) && h.mods == MOD_ALT && h.vk == VK_F9);
    CHECK(ParseHotkey(L"F2", &h) && h.mods == 0 && h.vk == VK_F2);             /* single key, no modifier */
    CHECK(ParseHotkey(L"f5", &h) && h.mods == 0 && h.vk == VK_F5);
    CHECK(ParseHotkey(L"ctrl + shift + r", &h) && h.mods == (MOD_CONTROL | MOD_SHIFT) && h.vk == 'R');
    CHECK(ParseHotkey(L"Alt+Shift+F10", &h) && h.mods == (MOD_ALT | MOD_SHIFT) && h.vk == VK_F10);
    CHECK(ParseHotkey(L"Num+", &h) && h.vk == VK_ADD && h.mods == 0);
    CHECK(ParseHotkey(L"Ctrl+Num+", &h) && h.vk == VK_ADD && h.mods == MOD_CONTROL);
    CHECK(ParseHotkey(L"PrintScreen", &h) && h.vk == VK_SNAPSHOT);
    CHECK(ParseHotkey(L"None", &h) && h.vk == 0);
    CHECK(!ParseHotkey(L"Alt", &h));
    CHECK(!ParseHotkey(L"Alt+F9+F10", &h));
    CHECK(!ParseHotkey(L"F25", &h));
    CHECK(!ParseHotkey(L"Banana", &h));
    WCHAR b[64];
    Hotkey all[] = { { MOD_ALT, VK_F9 }, { 0, VK_F4 }, { MOD_CONTROL | MOD_ALT | MOD_SHIFT, 'Z' }, { MOD_WIN, VK_HOME }, { 0, VK_ADD } };
    for (Hotkey k : all) {
        FormatHotkey(k, b, 64);
        Hotkey back;
        CHECK(ParseHotkey(b, &back) && back.mods == k.mods && back.vk == k.vk);
    }
    FormatHotkey({ MOD_ALT | MOD_SHIFT, VK_F10 }, b, 64);
    CHECK(wcscmp(b, L"Alt+Shift+F10") == 0);
}

static void TestFileNames() {
    SYSTEMTIME t = {};
    t.wYear = 2026; t.wMonth = 12; t.wDay = 5; t.wHour = 9; t.wMinute = 7; t.wSecond = 3;
    WCHAR o[128];
    ExpandFileName(L"BD-Rec_{date}_{time}", t, nullptr, o, 128);
    CHECK(wcscmp(o, L"BD-Rec_2026-12-05_09-07-03") == 0);
    ExpandFileName(L"{app} {YYYY}{MM}{DD} {hh}.{mm}.{ss}", t, L"HD-Player", o, 128);
    CHECK(wcscmp(o, L"HD-Player 20261205 09.07.03") == 0);
    ExpandFileName(L"{app}", t, nullptr, o, 128);
    CHECK(wcscmp(o, L"Desktop") == 0);
    ExpandFileName(L"a:b/c*{nope}?", t, nullptr, o, 128);
    CHECK(wcscmp(o, L"a_b_c_{nope}_") == 0);
    ExpandFileName(L"  ...", t, nullptr, o, 128);
    CHECK(wcscmp(o, L"BD-Rec") == 0);
    ExpandFileName(L"x{date}", t, nullptr, o, 6);           /* truncation, no overflow */
    CHECK(wcslen(o) == 5);
}

static void TestIni() {
    WCHAR dir[MAX_PATH], ini[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    swprintf(ini, MAX_PATH, L"%sbdrec_test_%lu.ini", dir, GetCurrentProcessId());
    DeleteFileW(ini);
    Settings a, b;
    DefaultSettings(&a);
    a.preset = PRESET_CUSTOM;
    a.custom.height = 0; a.custom.fps = 30; a.custom.rc = RC_CQP; a.custom.qp = 20; a.custom.keyframeSec = 3;
    a.hkRecord = { 0, VK_F2 };
    a.hkScreenshot = { MOD_CONTROL, 'P' };
    a.mic = true; a.micVolume = 150;
    a.micClean = false; a.micNoise = 2;
    a.replayEnabled = true; a.replaySeconds = 60;
    a.runAsAdmin = true;
    wcscpy_s(a.outDir, L"D:\\BD Recorder");
    wcscpy_s(a.namePattern, L"{app}_{date}");
    wcscpy_s(a.logDir, L"D:\\BD Recoder\\logs");
    CHECK(SaveSettings(ini, &a));
    DefaultSettings(&b);
    LoadSettings(ini, &b);
    CHECK(b.preset == PRESET_CUSTOM && b.custom.height == 0 && b.custom.fps == 30 && b.custom.rc == RC_CQP);
    CHECK(b.custom.qp == 20 && b.custom.keyframeSec == 3);
    CHECK(b.hkRecord.mods == 0 && b.hkRecord.vk == VK_F2);
    CHECK(b.hkScreenshot.mods == MOD_CONTROL && b.hkScreenshot.vk == 'P');
    CHECK(b.mic && b.micVolume == 150 && b.replayEnabled && b.replaySeconds == 60);
    CHECK(b.runAsAdmin);
    CHECK(!b.micClean && b.micNoise == 2);
    CHECK(wcscmp(b.outDir, L"D:\\BD Recorder") == 0 && wcscmp(b.namePattern, L"{app}_{date}") == 0);
    CHECK(wcscmp(b.logDir, L"D:\\BD Recoder\\logs") == 0);

    /* bad values are clamped or ignored */
    WritePrivateProfileStringW(L"Video", L"FPS", L"9999", ini);
    WritePrivateProfileStringW(L"Replay", L"Seconds", L"5", ini);
    WritePrivateProfileStringW(L"Hotkeys", L"Record", L"Alt+Banana", ini);
    WritePrivateProfileStringW(L"Video", L"Preset", L"ultra", ini);
    DefaultSettings(&b);
    LoadSettings(ini, &b);
    CHECK(b.custom.fps == 240 && b.replaySeconds == 15);
    CHECK(b.hkRecord.mods == MOD_ALT && b.hkRecord.vk == VK_F9);   /* default kept */
    CHECK(b.preset == PRESET_AUTO);

    /* empty file = defaults */
    DeleteFileW(ini);
    DefaultSettings(&b);
    LoadSettings(ini, &b);
    CHECK(b.preset == PRESET_AUTO && b.hkRecord.vk == VK_F9 && b.hkReplayToggle.mods == (MOD_ALT | MOD_SHIFT));
}

static void TestH264() {
    const uint8_t au[] = { 0, 0, 0, 1, 0x09, 0xF0,                       /* AUD */
                           0, 0, 0, 1, 0x67, 0x64, 0x00, 0x1F, 0xAC,     /* SPS */
                           0, 0, 1, 0x68, 0xEE, 0x3C, 0x80,              /* PPS (3-byte start code) */
                           0, 0, 0, 1, 0x65, 0x88, 0x84, 0x00 };          /* IDR */
    uint8_t out[64];
    size_t n = ExtractSpsPps(au, sizeof(au), out, sizeof(out));
    const uint8_t want[] = { 0, 0, 0, 1, 0x67, 0x64, 0x00, 0x1F, 0xAC, 0, 0, 0, 1, 0x68, 0xEE, 0x3C, 0x80 };
    CHECK(n == sizeof(want) && memcmp(out, want, n) == 0);
    CHECK(HasIdr(au, sizeof(au)));
    const uint8_t p[] = { 0, 0, 0, 1, 0x41, 0x9A, 0x00 };
    CHECK(!HasIdr(p, sizeof(p)));
    CHECK(ExtractSpsPps(p, sizeof(p), out, sizeof(out)) == 0);
    CHECK(ExtractSpsPps(au, sizeof(au), out, 8) == 0);               /* too small */
}

int main() {
    TestTier();
    TestPresets();
    TestSizes();
    TestHotkeys();
    TestFileNames();
    TestIni();
    TestH264();
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
