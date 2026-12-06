/* mp4_verify <file.mp4> [frame.bmp] [--sync]
 * Reads a recording with the Media Foundation source reader and reports:
 * codec, size, frame count, duration, average fps, timestamp gaps (dropped
 * frames show as gaps), keyframe interval; optionally saves the middle frame
 * as a .bmp to check colours and scaling by eye. Also decodes the audio
 * (length, start, level). --sync: measures A/V offset on a recording of
 * avsync_flash (white flash + beep once a second). Read-only. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <math.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

static void SaveBmp(const wchar_t *path, const BYTE *bgra, int w, int h, LONG stride) {
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = {};
    ih.biSize = sizeof(ih);
    ih.biWidth = w;
    ih.biHeight = -h;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    DWORD img = (DWORD)w * h * 4;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + img;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wr;
    WriteFile(f, &fh, sizeof(fh), &wr, nullptr);
    WriteFile(f, &ih, sizeof(ih), &wr, nullptr);
    for (int y = 0; y < h; y++) WriteFile(f, bgra + (LONGLONG)y * stride, w * 4, &wr, nullptr);
    CloseHandle(f);
}


static bool g_timeline = false;
static const DWORD kV = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
static const DWORD kA = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;

/* decodes the audio: prints length / start / level; collects beep onsets (seconds) */
static int AudioPass(const wchar_t *path, double *onsets, int maxOnsets) {
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(path, nullptr, &r))) return 0;
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(r->SetStreamSelection(kA, TRUE))) return 0;
    ComPtr<IMFMediaType> t;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    if (FAILED(r->SetCurrentMediaType(kA, nullptr, t.Get()))) { printf("audio: cannot decode\n"); return 0; }
    ComPtr<IMFMediaType> cur;
    r->GetCurrentMediaType(kA, &cur);
    UINT32 rate = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    UINT32 ch = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, 2);
    double first = -1, peak = 0, sumSq = 0;
    long long clips = 0;
    double firstClip = 0, lastClip = 0;
    static float blk[20000];
    int nBlk = 0, blkN = 0;
    double blkSum = 0;
    long long total = 0;
    int n = 0;
    double quietSince = 0, pos = 0;
    bool quiet = true;
    const int kBlock = 240;
    static float gBuf[240];
    int gN = 0;
    for (;;) {
        DWORD fl = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(kA, 0, nullptr, &fl, &ts, &s)) || (fl & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        if (!s) continue;
        if (first < 0) { first = ts / 1e7; pos = first; }
        ComPtr<IMFMediaBuffer> b;
        s->ConvertToContiguousBuffer(&b);
        BYTE *p = nullptr;
        DWORD len = 0;
        b->Lock(&p, nullptr, &len);
        const float *f = (const float *)p;
        DWORD frames = len / 4 / ch;
        pos = ts / 1e7;
        for (DWORD i = 0; i < frames; i++) {
            float v = fabsf(f[i * ch]);
            if (v > peak) peak = v;
            if (v >= 0.98f || (ch > 1 && fabsf(f[i * ch + 1]) >= 0.98f)) { if (!clips) firstClip = pos + (double)i / rate; clips++; lastClip = pos + (double)i / rate; }
            sumSq += (double)v * v;
            /* 1 kHz tone detector (Goertzel over 5 ms blocks): ignores other sounds */
            gBuf[gN++] = f[i * ch];
            if (gN == kBlock) {
                double coeff = 2 * cos(2 * 3.14159265358979 * 1000.0 / rate), s1 = 0, s2 = 0;
                for (int k = 0; k < kBlock; k++) { double s0 = gBuf[k] + coeff * s1 - s2; s2 = s1; s1 = s0; }
                double mag = sqrt(s1 * s1 + s2 * s2 - coeff * s1 * s2) * 2 / kBlock;
                double tm = pos + ((double)i + 1 - kBlock) / rate;
                if (mag > 0.12) {
                    if (quiet && tm - quietSince > 0.3 && n < maxOnsets) onsets[n++] = tm;
                    quiet = false;
                    quietSince = tm;
                } else if (!quiet && tm - quietSince > 0.05) quiet = true;
                gN = 0;
            }
        }
        for (DWORD i = 0; i < frames; i++) {   /* 100 ms level blocks */
            blkSum += (double)f[i * ch] * f[i * ch];
            if (++blkN == (int)rate / 10) { if (nBlk < 20000) blk[nBlk++] = (float)sqrt(blkSum / blkN); blkSum = 0; blkN = 0; }
        }
        b->Unlock();
        total += frames;
    }
    if (g_timeline && nBlk > 0) {   /* --timeline: level every 0.5 s (max of five 100 ms blocks) */
        printf("timeline (dB every 0.5 s):");
        for (int i = 0; i < nBlk; i += 5) {
            float m = 0;
            for (int j = i; j < i + 5 && j < nBlk; j++) if (blk[j] > m) m = blk[j];
            printf("%s %4.0f", (i / 5) % 10 ? "" : "\n ", 20 * log10(m + 1e-9));
        }
        printf("\n");
    }
    if (nBlk > 10) {   /* quietest 10 % of 100 ms blocks = background noise; loudest 10 % = voice / action */
        for (int i = 1; i < nBlk; i++) { float v = blk[i]; int j = i - 1; while (j >= 0 && blk[j] > v) { blk[j + 1] = blk[j]; j--; } blk[j + 1] = v; }
        printf("levels: background (quietest 10%%) %.1f dB, loud parts (loudest 10%%) %.1f dB\n",
               20 * log10(blk[nBlk / 10] + 1e-9), 20 * log10(blk[nBlk * 9 / 10] + 1e-9));
    }
    if (clips) printf("clipping: %lld samples at full scale, first at %.2f s, last at %.2f s\n", clips, firstClip, lastClip);
    else printf("clipping: none\n");
    printf("audio: %.3f s decoded, starts at %.0f ms, peak %.2f, rms %.4f%s\n", (double)total / rate, first * 1000, peak,
           total ? sqrt(sumSq / total) : 0.0, peak < 0.001 ? "  (SILENT)" : "");
    return n;
}

/* white flashes in the middle of the picture (seconds) */
static int FlashPass(const wchar_t *path, double *flashes, int maxN) {
    ComPtr<IMFAttributes> a;
    MFCreateAttributes(&a, 1);
    a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(path, a.Get(), &r))) return 0;
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    r->SetStreamSelection(kV, TRUE);
    ComPtr<IMFMediaType> t;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    r->SetCurrentMediaType(kV, nullptr, t.Get());
    ComPtr<IMFMediaType> cur;
    r->GetCurrentMediaType(kV, &cur);
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h);
    int n = 0;
    bool white = false;
    double maxLum = 0;
    long frames = 0;
    for (;;) {
        DWORD fl = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(kV, 0, nullptr, &fl, &ts, &s)) || (fl & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        if (!s) continue;
        ComPtr<IMFMediaBuffer> b;
        s->GetBufferByIndex(0, &b);
        ComPtr<IMF2DBuffer> b2;
        BYTE *p = nullptr;
        LONG stride = 0;
        bool locked2d = SUCCEEDED(b.As(&b2)) && SUCCEEDED(b2->Lock2D(&p, &stride));
        if (!locked2d) {
            DWORD len = 0;
            if (FAILED(b->Lock(&p, nullptr, &len))) continue;
            stride = (LONG)MFGetAttributeUINT32(cur.Get(), MF_MT_DEFAULT_STRIDE, w * 4);
            if (len < (DWORD)(stride * (LONG)h)) stride = (LONG)(len / h);
        }
        frames++;
        double sum = 0;
        int cnt = 0;
        for (UINT32 y = h / 2 - 20; y < h / 2 + 20; y += 4)
            for (UINT32 x = w / 2 - 20; x < w / 2 + 20; x += 4) {
                const BYTE *px = p + (LONGLONG)y * stride + x * 4;
                sum += (px[0] + px[1] + px[2]) / 3.0;
                cnt++;
            }
        if (locked2d) b2->Unlock2D(); else b->Unlock();
        double lum = sum / cnt;
        if (lum > maxLum) maxLum = lum;
        if (!white && lum > 180) { white = true; if (n < maxN) flashes[n++] = ts / 1e7; }
        else if (white && lum < 60) white = false;
    }
    printf("video: %ld frames decoded, brightest centre %.0f of 255\n", frames, maxLum);
    return n;
}

static void SyncReport(const double *fl, int nf, const double *on, int no) {
    double sum = 0, mn = 1e9, mx = -1e9;
    int pairs = 0;
    for (int i = 0; i < nf; i++) {
        double best = 1e9;
        for (int j = 0; j < no; j++) if (fabs(on[j] - fl[i]) < fabs(best)) best = on[j] - fl[i];
        if (fabs(best) > 0.15) continue;   /* a beep belongs to a flash only if it is close */
        sum += best;
        if (best < mn) mn = best;
        if (best > mx) mx = best;
        pairs++;
    }
    printf("sync: %d flashes, %d beeps, %d pairs\n", nf, no, pairs);
    printf("  flashes:");
    for (int i = 0; i < nf && i < 30; i++) printf(" %.3f", fl[i]);
    printf("\n  beeps:  ");
    for (int i = 0; i < no && i < 30; i++) printf(" %.3f", on[i]);
    printf("\n");
    if (pairs) printf("sync: audio vs video offset avg %+.0f ms, min %+.0f ms, max %+.0f ms (+ = sound later than picture)\n",
                      sum / pairs * 1000, mn * 1000, mx * 1000);
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) { printf("usage: mp4_verify file.mp4 [frame.bmp] [--sync]\n"); return 2; }
    bool sync = false;
    const wchar_t *bmp = nullptr;
    bool gapList = false;
    double atSec = -1;
    for (int i = 2; i < argc; i++) {
        if (!wcscmp(argv[i], L"--sync")) sync = true;
        else if (!wcscmp(argv[i], L"--gaps")) gapList = true;
        else if (!wcscmp(argv[i], L"--timeline")) g_timeline = true;
        else if (!wcscmp(argv[i], L"--at") && i + 1 < argc) atSec = _wtof(argv[++i]);
        else bmp = argv[i];
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(argv[1], nullptr, &r))) { printf("cannot open file\n"); return 1; }
    const DWORD V = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;

    ComPtr<IMFMediaType> nat;
    r->GetNativeMediaType(V, 0, &nat);
    GUID sub = {};
    UINT32 w = 0, h = 0, fn = 0, fd = 1;
    nat->GetGUID(MF_MT_SUBTYPE, &sub);
    MFGetAttributeSize(nat.Get(), MF_MT_FRAME_SIZE, &w, &h);
    MFGetAttributeRatio(nat.Get(), MF_MT_FRAME_RATE, &fn, &fd);
    UINT32 prof = MFGetAttributeUINT32(nat.Get(), MF_MT_MPEG2_PROFILE, 0);
    printf("video: %s %ux%u, type says %.2f fps, profile %u\n", sub == MFVideoFormat_H264 ? "H.264" : "other", w, h,
           fd ? (double)fn / fd : 0.0, prof);
    PROPVARIANT dur;
    PropVariantInit(&dur);
    if (SUCCEEDED(r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &dur)))
        printf("duration: %.3f s\n", dur.uhVal.QuadPart / 1e7);
    ComPtr<IMFMediaType> as;
    if (SUCCEEDED(r->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &as))) printf("audio: present\n");
    else printf("audio: none\n");

    /* pass 1: compressed samples, timestamps and keyframes (no decoding) */
    LONGLONG prev = -1, first = -1, last = 0, frameDur = 0;
    long long frames = 0, gaps = 0, missing = 0, keys = 0, maxGapMs = 0;
    static double gapAt[400];
    static long long gapMs[400];
    int gapN = 0;
    long long lastKey = -1, maxKeyGap = 0;
    for (;;) {
        DWORD flags = 0;
        LONGLONG t = 0;
        ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(V, 0, nullptr, &flags, &t, &s)) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        if (!s) continue;
        LONGLONG d = 0;
        s->GetSampleDuration(&d);
        if (!frameDur && d) frameDur = d;
        if (first < 0) first = t;
        if (prev >= 0 && frameDur) {
            LONGLONG diff = t - prev;
            if (diff > frameDur * 3 / 2) {
                gaps++;
                missing += (diff + frameDur / 2) / frameDur - 1;
                if (gapN < 400) { gapAt[gapN] = prev / 1e7; gapMs[gapN] = diff / 10000; gapN++; }
            }
            if (diff / 10000 > maxGapMs) maxGapMs = diff / 10000;
        }
        if (MFGetAttributeUINT32(s.Get(), MFSampleExtension_CleanPoint, 0)) {
            if (lastKey >= 0 && frames - lastKey > maxKeyGap) maxKeyGap = frames - lastKey;
            lastKey = frames;
            keys++;
        }
        prev = t;
        last = t + d;
        frames++;
    }
    double span = (last - first) / 1e7;
    printf("frames: %lld over %.3f s = %.2f fps average\n", frames, span, span > 0 ? frames / span : 0.0);
    printf("timestamp gaps: %lld (about %lld frames missing), largest step %lld ms\n", gaps, missing, maxGapMs);
    printf("keyframes: %lld, longest keyframe interval %lld frames\n", keys, maxKeyGap ? maxKeyGap : frames);
    if (gapList && gapN) {
        printf("gaps (time s : length ms):");
        for (int i = 0; i < gapN; i++) printf("%s %.1f:%lld", i % 10 ? "" : "\n ", gapAt[i], gapMs[i]);
        printf("\n");
    }

    static double onsets[4096], flashes[4096];
    int no = AudioPass(argv[1], onsets, 4096);
    if (sync) SyncReport(flashes, FlashPass(argv[1], flashes, 4096), onsets, no);
    if (bmp) {
        /* pass 2: decode the middle frame to RGB32 and save it */
        ComPtr<IMFAttributes> a;
        MFCreateAttributes(&a, 1);
        a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        ComPtr<IMFSourceReader> r2;
        MFCreateSourceReaderFromURL(argv[1], a.Get(), &r2);
        ComPtr<IMFMediaType> rgb;
        MFCreateMediaType(&rgb);
        rgb->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        rgb->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        r2->SetCurrentMediaType(V, nullptr, rgb.Get());
        long long want = frames / 2, n = 0;
        if (atSec >= 0) {   /* --at <seconds>: jump close to that time first */
            PROPVARIANT pos;
            PropVariantInit(&pos);
            pos.vt = VT_I8;
            pos.hVal.QuadPart = (LONGLONG)((atSec > 3 ? atSec - 3 : 0) * 1e7);
            r2->SetCurrentPosition(GUID_NULL, pos);
        }
        for (;;) {
            DWORD flags = 0;
            LONGLONG t = 0;
            ComPtr<IMFSample> s;
            if (FAILED(r2->ReadSample(V, 0, nullptr, &flags, &t, &s)) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
            if (!s) continue;
            if (atSec >= 0 ? t / 1e7 < atSec : n++ < want) continue;
            want = n;
            /* the decoder pads rows (1366 wide -> aligned stride): use the real stride */
            ComPtr<IMFMediaType> cur;
            r2->GetCurrentMediaType(V, &cur);
            UINT32 cw = w, ch = h;
            MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &cw, &ch);
            ComPtr<IMFMediaBuffer> b;
            s->GetBufferByIndex(0, &b);
            ComPtr<IMF2DBuffer> b2;
            BYTE *p = nullptr;
            LONG stride = 0;
            if (SUCCEEDED(b.As(&b2)) && SUCCEEDED(b2->Lock2D(&p, &stride))) {
                SaveBmp(bmp, p, (int)w, (int)h, stride);
                b2->Unlock2D();
            } else {
                DWORD len = 0;
                stride = (LONG)MFGetAttributeUINT32(cur.Get(), MF_MT_DEFAULT_STRIDE, cw * 4);
                s->ConvertToContiguousBuffer(&b);
                b->Lock(&p, nullptr, &len);
                SaveBmp(bmp, p, (int)w, (int)h, stride);
                b->Unlock();
            }
            printf("decoded stride %ld bytes (%u px buffer width)\n", stride, cw);
            printf("saved frame %lld (t=%.3f s) to %ls\n", want, t / 1e7, bmp);
            break;
        }
    }
    MFShutdown();
    return 0;
}
