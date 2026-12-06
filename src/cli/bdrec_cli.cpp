/* bdrec-cli: test tool for the recording engine (no UI).
 *   bdrec-cli --detect          show the PC, the detected tier and every preset
 *   bdrec-cli [options]         record, printing stats once per second
 *     -t <seconds>   default 20 (0 = until Enter)
 *     -p auto|low|medium|high   preset (default auto)
 *     -r <height> -f <fps> -b <kbps> -rc cbr|vbr|cqp -q <qp> -k <keyframe s>   custom video
 *     -m <monitor>   monitor index (default 0)
 *     -w <exe>       capture the window of this program instead (e.g. HD-Player.exe)
 *     -na            no system sound      -mic   add the default microphone
 *     -nc            no mouse pointer
 *     -replay <s>    Instant Replay test: run for -t seconds, then save the last <s> seconds (no recording)
 *     -o <file.mp4>  output (default Videos\BD Recorder\BD-Rec_<date>_<time>.mp4) */
#include "../recorder/recorder.h"
#include "../capture/window_list.h"
#include <shlobj.h>
#include <stdio.h>
#include <conio.h>
#include <mmsystem.h>
#include <math.h>
#pragma comment(lib, "winmm.lib")

/* -selfbeep: a 1 kHz tone from THIS process at 3 s (must not be in the recording) */
static DWORD WINAPI SelfBeep(void *) {
    Sleep(3000);
    static short pcm[48000 / 2];
    for (int i = 0; i < 24000; i++) pcm[i] = (short)(20000 * sin(2 * 3.14159265 * 1000 * i / 48000.0));
    WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 1, 48000, 96000, 2, 16, 0 };
    HWAVEOUT wo;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return 0;
    WAVEHDR h = {};
    h.lpData = (LPSTR)pcm;
    h.dwBufferLength = sizeof(pcm);
    waveOutPrepareHeader(wo, &h, sizeof(h));
    waveOutWrite(wo, &h, sizeof(h));
    Sleep(700);
    waveOutReset(wo);
    waveOutUnprepareHeader(wo, &h, sizeof(h));
    waveOutClose(wo);
    return 0;
}

static double FileTimeSec(const FILETIME &f) { return (double)(((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime) / 1e7; }

static double CpuSeconds() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return FileTimeSec(k) + FileTimeSec(u);
}

static void PrintVideo(const wchar_t *label, const VideoConfig &v, const HwInfo &hw) {
    int w, h;
    OutputSize(hw.screenW, hw.screenH, v.height, &w, &h);
    wprintf(L"  %-8s %4dx%-4d @ %3d fps  %s  keyframe %ds", label, w, h, v.fps, v.rc == RC_CBR ? L"CBR" : v.rc == RC_CQP ? L"CQP" : L"VBR", v.keyframeSec);
    if (v.rc != RC_CQP) wprintf(L"  %.1f Mbps (%.1f GB/hour)\n", v.bitrateKbps / 1000.0, v.bitrateKbps * 3600.0 / 8 / 1e6);
    else wprintf(L"  QP %d\n", v.qp);
}

int wmain(int argc, wchar_t **argv) {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    LogOpen(nullptr, true);

    Settings s;
    DefaultSettings(&s);
    WCHAR path[MAX_PATH] = L"", winExe[MAX_PATH] = L"";
    int seconds = 20, replay = 0;
    bool detect = false, custom = false;
    for (int a = 1; a < argc; a++) {
        const wchar_t *k = argv[a], *v = a + 1 < argc ? argv[a + 1] : L"";
        if (!wcscmp(k, L"--detect")) detect = true;
        else if (!wcscmp(k, L"-na")) s.sysAudio = false;
        else if (!wcscmp(k, L"-mic")) s.mic = true;
        else if (!wcscmp(k, L"-raw")) s.micClean = false;
        else if (!wcscmp(k, L"-mn")) { s.micNoise = _wtoi(v); a++; }   /* mic noise reduction 0..3 (3 = AI) */
        else if (!wcscmp(k, L"-selfbeep")) CloseHandle(CreateThread(nullptr, 0, SelfBeep, nullptr, 0, nullptr));
        else if (!wcscmp(k, L"-nc")) s.cursor = false;
        else if (!wcscmp(k, L"-t")) { seconds = _wtoi(v); a++; }
        else if (!wcscmp(k, L"-replay")) { replay = _wtoi(v); a++; }
        else if (!wcscmp(k, L"-p")) {
            const wchar_t *n[] = { L"auto", L"low", L"medium", L"high" };
            for (int i = 0; i < 4; i++) if (!_wcsicmp(v, n[i])) s.preset = i;
            a++;
        }
        else if (!wcscmp(k, L"-r")) { s.custom.height = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-f")) { s.custom.fps = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-b")) { s.custom.bitrateKbps = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-q")) { s.custom.qp = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-k")) { s.custom.keyframeSec = _wtoi(v); custom = true; a++; }
        else if (!wcscmp(k, L"-rc")) { s.custom.rc = !_wcsicmp(v, L"cbr") ? RC_CBR : !_wcsicmp(v, L"cqp") ? RC_CQP : RC_VBR; custom = true; a++; }
        else if (!wcscmp(k, L"-m")) { s.monitor = _wtoi(v); a++; }
        else if (!wcscmp(k, L"-w")) { wcsncpy_s(winExe, v, _TRUNCATE); a++; }
        else if (!wcscmp(k, L"-o")) { wcsncpy_s(path, v, _TRUNCATE); a++; }
        else { wprintf(L"Unknown option %s\n", k); return 2; }
    }
    if (custom) s.preset = PRESET_CUSTOM;
    ClampSettings(&s);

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

    EngineOptions o = {};
    o.monitor = s.monitor;
    o.video = ResolveVideo(s, hw);
    wcscpy_s(o.encoder, s.encoder);
    o.cursor = s.cursor;
    o.sysAudio = s.sysAudio; o.sysVolume = s.sysVolume;
    o.mic = s.mic; o.micVolume = s.micVolume;
    o.micClean = s.micClean; o.micNoise = s.micNoise;
    o.replaySeconds = replay;
    if (winExe[0]) {
        o.window = FindTargetWindow(winExe, nullptr);
        if (!o.window) { wprintf(L"No window of %s found\n", winExe); return 1; }
    }
    if (!path[0]) {
        WCHAR dir[MAX_PATH];
        SHGetFolderPathW(nullptr, CSIDL_MYVIDEO, nullptr, 0, dir);
        wcscat_s(dir, L"\\BD Recorder");
        SHCreateDirectoryExW(nullptr, dir, nullptr);
        SYSTEMTIME t;
        GetLocalTime(&t);
        WCHAR name[160];
        ExpandFileName(s.namePattern, t, nullptr, name, 160);
        swprintf(path, MAX_PATH, L"%s\\%s.mp4", dir, name);
    }

    Recorder rec;
    HRESULT hr = rec.Start(o);
    if (FAILED(hr)) { wprintf(L"Start failed: 0x%08lX\n", (unsigned long)hr); return 1; }
    if (!replay) rec.StartFile(path);

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    double cpu0 = CpuSeconds(), cpuPrev = cpu0;
    ULONGLONG t0 = GetTickCount64(), tPrev = t0;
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
        wprintf(L"%3ds  frames %6lld (new %6lld, repeat %5lld)  dropped %lld  late %lld  queue %d/%d  file %5.1f MB  replay %4.1f s  CPU %.2f%%\n",
                sec, st.ticks, st.newFrames, st.repeats, st.dropped, st.late, st.queue, st.maxQueue, st.fileBytes / 1048576.0,
                st.replaySeconds, pct);
    }
done:
    double wall = (GetTickCount64() - t0) / 1000.0;
    double cpuAll = (CpuSeconds() - cpu0) / wall / si.dwNumberOfProcessors * 100.0;
    if (replay) {
        HRESULT hs = rec.SaveReplay(path);
        wprintf(L"Replay save: %s\n", SUCCEEDED(hs) ? L"OK" : L"FAILED");
    }
    RecStats st;
    rec.GetStats(&st);
    hr = rec.Stop();
    wprintf(L"\nResult: %s\n", SUCCEEDED(hr) && !rec.Failed() ? L"OK" : L"ERROR");
    wprintf(L"  file      %s\n", path);
    wprintf(L"  video     %dx%d @ %d fps, %s, audio %s\n", st.outW, st.outH, st.fps, st.encoder, st.audio ? L"yes" : L"no");
    wprintf(L"  frames    %lld in %.1f s = %.2f fps (expected %d)\n", st.ticks, wall, st.ticks / wall, st.fps);
    wprintf(L"  new/rep   %lld new images, %lld repeats of an unchanged screen\n", st.newFrames, st.repeats);
    wprintf(L"  dropped   %lld   late ticks %lld   max encoder queue %d   unchanged ticks skipped (encoder busy) %lld\n", st.dropped, st.late, st.maxQueue, st.skipped);
    wprintf(L"  CPU       %.2f %% of the whole CPU (Task Manager style), average\n", cpuAll);
    wprintf(L"  timing    worst/slow(>8ms): clock wake %.1f ms/%lld  GPU convert %.1f ms/%lld  encoder hand-off %.1f ms/%lld\n",
            st.maxWakeMs, st.slowWake, st.maxConvMs, st.slowConv, st.maxSubmitMs, st.slowSubmit);
    MFShutdown();
    CoUninitialize();
    return SUCCEEDED(hr) ? 0 : 1;
}
