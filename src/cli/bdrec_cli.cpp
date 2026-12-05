/* bdrec-cli: test tool for the recording engine (milestone M1).
 *   bdrec-cli --detect                         show the PC, the detected tier and every preset
 *   bdrec-cli [options]                        record, printing stats once per second
 *     -t <seconds>   default 20 (0 = until Enter)
 *     -p auto|low|medium|high|custom   default auto
 *     -r <height>    custom: output height, 0 = native
 *     -f <fps>       custom
 *     -b <kbps>      custom
 *     -rc cbr|vbr|cqp, -q <qp>, -k <keyframe seconds>   custom
 *     -m <monitor>   default 0
 *     -o <file.mp4>  default: Videos\BD Recorder\<pattern>.mp4
 * Giving any custom option switches the preset to custom (unset values: 720p60 VBR 8 Mbps). */
#include "../recorder/recorder.h"
#include <shlobj.h>
#include <stdio.h>
#include <conio.h>

static double FileTimeSec(const FILETIME &f) { return (double)(((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime) / 1e7; }

static double CpuSeconds() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return FileTimeSec(k) + FileTimeSec(u);
}

static void PrintVideo(const wchar_t *label, const VideoConfig &v, const HwInfo &hw) {
    int w, h;
    OutputSize(hw.screenW, hw.screenH, v.height, &w, &h);
    wprintf(L"  %-8s %4dx%-4d @ %3d fps  %s %s  keyframe %ds  speed/quality %d\n", label, w, h, v.fps,
            v.rc == RC_CBR ? L"CBR" : v.rc == RC_CQP ? L"CQP" : L"VBR",
            v.rc == RC_CQP ? L"(QP)" : L"", v.keyframeSec, v.qualityVsSpeed);
    if (v.rc != RC_CQP) wprintf(L"           bitrate %.1f Mbps  (%.1f GB per hour)\n", v.bitrateKbps / 1000.0, v.bitrateKbps * 3600.0 / 8 / 1e6);
    else wprintf(L"           QP %d\n", v.qp);
}

int wmain(int argc, wchar_t **argv) {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    LogOpen(nullptr, true);

    Settings s;
    DefaultSettings(&s);
    RecordOptions o = {};
    int seconds = 20;
    bool detect = false, custom = false;
    int presetArg = PRESET_AUTO;
    for (int a = 1; a < argc; a++) {
        const wchar_t *k = argv[a], *v = a + 1 < argc ? argv[a + 1] : L"";
        if (!wcscmp(k, L"--detect")) { detect = true; continue; }
        if (!wcscmp(k, L"-t")) { seconds = _wtoi(v); a++; }
        else if (!wcscmp(k, L"-p")) {
            const wchar_t *n[] = { L"auto", L"low", L"medium", L"high", L"custom" };
            for (int i = 0; i < 5; i++) if (!_wcsicmp(v, n[i])) presetArg = i;
            a++;
        }
        else if (!wcscmp(k, L"-r")) { s.custom.height = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-f")) { s.custom.fps = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-b")) { s.custom.bitrateKbps = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-q")) { s.custom.qp = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-k")) { s.custom.keyframeSec = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-rc")) { s.custom.rc = !_wcsicmp(v, L"cbr") ? RC_CBR : !_wcsicmp(v, L"cqp") ? RC_CQP : RC_VBR; custom = true; a++; }
        else if (!wcscmp(k, L"-m")) { s.monitor = _wtoi(v); a++; }
        else if (!wcscmp(k, L"-o")) { wcsncpy_s(o.path, v, _TRUNCATE); a++; }
        else { wprintf(L"Unknown option %s\n", k); return 2; }
    }

    HwInfo hw;
    WCHAR gpu[128] = L"";
    if (FAILED(DetectHardware(s.monitor, &hw, gpu, 128))) { wprintf(L"Hardware detection failed\n"); return 1; }
    Tier tier = DetectTier(hw);
    wprintf(L"PC: %s (%s, %u MB VRAM), %d CPU threads, screen %dx%d @ %d Hz, hardware H.264: %s\n", gpu,
            hw.dedicatedGpu ? L"dedicated" : L"integrated", hw.vramMB, hw.threads, hw.screenW, hw.screenH, hw.refreshHz,
            hw.hwEncoder ? L"yes" : L"NO");
    wprintf(L"Detected tier: %s\n", TierName(tier));
    if (detect) {
        PrintVideo(L"Low", PresetVideo(TIER_LOW, hw), hw);
        PrintVideo(L"Medium", PresetVideo(TIER_MEDIUM, hw), hw);
        PrintVideo(L"High", PresetVideo(TIER_HIGH, hw), hw);
        return 0;
    }

    if (custom) {
        s.preset = PRESET_CUSTOM;
        ClampSettings(&s);
    } else s.preset = presetArg;

    o.monitor = s.monitor;
    o.video = ResolveVideo(s, hw);
    wcscpy_s(o.encoder, s.encoder);
    if (!o.path[0]) {
        WCHAR dir[MAX_PATH];
        SHGetFolderPathW(nullptr, CSIDL_MYVIDEO, nullptr, 0, dir);
        wcscat_s(dir, L"\\BD Recorder");
        SHCreateDirectoryExW(nullptr, dir, nullptr);
        SYSTEMTIME t;
        GetLocalTime(&t);
        WCHAR name[160];
        ExpandFileName(s.namePattern, t, nullptr, name, 160);
        swprintf(o.path, MAX_PATH, L"%s\\%s.mp4", dir, name);
    }

    Recorder rec;
    HRESULT hr = rec.Start(o);
    if (FAILED(hr)) { wprintf(L"Start failed: 0x%08lX\n", (unsigned long)hr); return 1; }

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    double cpu0 = CpuSeconds();
    ULONGLONG t0 = GetTickCount64(), tPrev = t0;
    double cpuPrev = cpu0;
    for (int sec = 1; seconds == 0 || sec <= seconds; sec++) {
        while (GetTickCount64() - t0 < (ULONGLONG)sec * 1000) {
            Sleep(50);
            if (seconds == 0 && _kbhit() && _getch() == '\r') goto done;
        }
        if (rec.Failed()) { wprintf(L"Recording failed, stopping\n"); break; }
        RecStats st;
        rec.GetStats(&st);
        ULONGLONG tn = GetTickCount64();
        double c = CpuSeconds();
        double pct = (c - cpuPrev) / ((tn - tPrev) / 1000.0) / si.dwNumberOfProcessors * 100.0;
        cpuPrev = c;
        tPrev = tn;
        wprintf(L"%3ds  frames %6lld (new %6lld, repeat %5lld)  dropped %lld  late %lld  queue %d/%d  %6.1f MB  CPU %.2f%%\n",
                sec, st.ticks, st.newFrames, st.repeats, st.dropped, st.late, st.queue, st.maxQueue, st.bytes / 1048576.0, pct);
    }
done:
    double wall = (GetTickCount64() - t0) / 1000.0;
    double cpuAll = (CpuSeconds() - cpu0) / wall / si.dwNumberOfProcessors * 100.0;
    hr = rec.Stop();
    RecStats st;
    rec.GetStats(&st);
    wprintf(L"\nResult: %s\n", SUCCEEDED(hr) ? L"OK" : L"ERROR");
    wprintf(L"  file      %s\n", o.path);
    wprintf(L"  video     %dx%d @ %d fps, %s\n", st.outW, st.outH, st.fps, st.encoder);
    wprintf(L"  frames    %lld in %.1f s = %.2f fps (expected %d)\n", st.ticks, wall, st.ticks / wall, st.fps);
    wprintf(L"  new/rep   %lld new images, %lld repeats of an unchanged screen\n", st.newFrames, st.repeats);
    wprintf(L"  dropped   %lld   late ticks %lld   max encoder queue %d\n", st.dropped, st.late, st.maxQueue);
    wprintf(L"  size      %.1f MB = %.2f Mbps average\n", st.bytes / 1048576.0, st.bytes * 8 / wall / 1e6);
    wprintf(L"  CPU       %.2f %% of the whole CPU (Task Manager style), average while recording\n", cpuAll);
    MFShutdown();
    CoUninitialize();
    return SUCCEEDED(hr) ? 0 : 1;
}
