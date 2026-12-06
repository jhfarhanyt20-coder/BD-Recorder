/* voice_eval <speech.wav> <noise.mp4|wav> <outdir>: compares the voice cleanup modes
 * on REAL speech mixed with REAL microphone noise.
 * For Medium, High and AI it prints: delay, noise left between words, noise left
 * under the voice (residual after removing the best-matching clean speech, per
 * 10 ms), voice level, CPU; and writes mix.wav / medium.wav / high.wav / ai.wav. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wrl/client.h>
#include "../../src/audio/voice_fx.h"
using Microsoft::WRL::ComPtr;
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

static const int R = 48000;

static size_t Load(const wchar_t *path, float *x, size_t cap) {
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(path, nullptr, &r))) return 0;
    const DWORD A = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    r->SetStreamSelection(A, TRUE);
    ComPtr<IMFMediaType> t;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, R);
    r->SetCurrentMediaType(A, nullptr, t.Get());
    ComPtr<IMFMediaType> cur;
    r->GetCurrentMediaType(A, &cur);
    int ch = (int)MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, 1);
    size_t n = 0;
    for (;;) {
        DWORD fl = 0; LONGLONG ts = 0; ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(A, 0, nullptr, &fl, &ts, &s)) || (fl & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        if (!s) continue;
        ComPtr<IMFMediaBuffer> b; s->ConvertToContiguousBuffer(&b);
        BYTE *p; DWORD len; b->Lock(&p, nullptr, &len);
        const float *f = (const float *)p;
        for (DWORD i = 0; i < len / 4 / ch && n < cap; i++) x[n++] = f[i * ch];
        b->Unlock();
    }
    return n;
}

static void SaveWav(const wchar_t *path, const float *x, size_t n) {
    FILE *o = _wfopen(path, L"wb");
    if (!o) return;
    unsigned data = (unsigned)(n * 2), v;
    unsigned short u;
    fwrite("RIFF", 1, 4, o); v = 36 + data; fwrite(&v, 4, 1, o); fwrite("WAVEfmt ", 1, 8, o);
    v = 16; fwrite(&v, 4, 1, o); u = 1; fwrite(&u, 2, 1, o); fwrite(&u, 2, 1, o);
    v = R; fwrite(&v, 4, 1, o); v = R * 2; fwrite(&v, 4, 1, o); u = 2; fwrite(&u, 2, 1, o); u = 16; fwrite(&u, 2, 1, o);
    fwrite("data", 1, 4, o); fwrite(&data, 4, 1, o);
    for (size_t i = 0; i < n; i++) { float f = x[i] > 1 ? 1 : x[i] < -1 ? -1 : x[i]; short s = (short)(f * 32767); fwrite(&s, 2, 1, o); }
    fclose(o);
}

static double Db(double e) { return 10 * log10(e + 1e-12); }

int wmain(int argc, wchar_t **argv) {
    if (argc < 4) { printf("usage: voice_eval speech.wav noise.mp4 outdir\n"); return 2; }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    static float sp[R * 60], nz[R * 60], mix[R * 60], out[R * 60];
    size_t ns = Load(argv[1], sp, R * 60), nn = Load(argv[2], nz, R * 60);
    if (!ns || !nn) { printf("cannot read inputs\n"); return 1; }
    size_t n = ns < nn ? ns : nn;
    /* speech at a typical talking level over this mic's noise: active speech -12 dBFS */
    double es = 0; size_t na = 0;
    for (size_t i = 0; i < n; i++) if (fabsf(sp[i]) > 0.01f) { es += (double)sp[i] * sp[i]; na++; }
    float g = (float)(pow(10.0, -12 / 20.0) / sqrt(es / (na ? na : 1)));
    for (size_t i = 0; i < n; i++) { sp[i] *= g; mix[i] = sp[i] + nz[i]; }
    /* 10 ms frames where the clean speech is active / silent */
    const int F = 480;
    size_t frames = n / F;
    static char act[R * 60 / 480];
    for (size_t f = 0; f < frames; f++) {
        double e = 0;
        for (int i = 0; i < F; i++) e += (double)sp[f * F + i] * sp[f * F + i];
        act[f] = Db(e / F) > -35 ? 1 : Db(e / F) < -60 ? 2 : 0;   /* 1 speech, 2 silence */
    }
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%s\\mix.wav", argv[3]);
    SaveWav(p, mix, n);
    {   /* reference: the mix itself */
        double eg = 0, er = 0, ev = 0; int ng = 0, nr = 0;
        for (size_t f = 0; f < frames; f++) {
            for (int i = 0; i < F; i++) {
                size_t k = f * F + i;
                if (act[f] == 2) { eg += (double)mix[k] * mix[k]; ng++; }
                if (act[f] == 1) { er += (double)nz[k] * nz[k]; ev += (double)sp[k] * sp[k]; nr++; }
            }
        }
        printf("%-8s noise between words %6.1f dB | noise under the voice %6.1f dB below the voice\n", "raw mix", Db(eg / ng), Db(ev / er));
    }
    const int modes[] = { 1, 2, VoiceFx::kAi };
    const wchar_t *names[] = { L"medium", L"high", L"ai" };
    for (int m = 0; m < 3; m++) {
        static VoiceFx fx;
        fx.Init(R, modes[m]);
        memcpy(out, mix, n * sizeof(float));
        LARGE_INTEGER fq, a, b;
        QueryPerformanceFrequency(&fq);
        QueryPerformanceCounter(&a);
        for (size_t i = 0; i < n; i += F) fx.Process(out + i, (int)(n - i < (size_t)F ? n - i : F));
        QueryPerformanceCounter(&b);
        double ms = (b.QuadPart - a.QuadPart) * 1000.0 / fq.QuadPart;
        int L = fx.Latency();
        /* delay check: best correlation with the clean speech */
        int best = 0; double bestC = -1;
        for (int lag = 0; lag <= 3000; lag += 8) {
            double c = 0, e = 0;
            for (size_t i = R; i + lag < n && i < n - 3000; i += 3) { c += (double)sp[i] * out[i + lag]; e += (double)out[i + lag] * out[i + lag]; }
            c /= sqrt(e + 1e-12);
            if (c > bestC) { bestC = c; best = lag; }
        }
        /* residual under the voice: per 10 ms frame remove the least-squares fit of the clean speech */
        double eg = 0, er = 0, ev = 0; int ng = 0;
        for (size_t f = 1; f + 1 < frames; f++) {
            if (f * F + L + F >= n) break;
            const float *o = out + f * F + L, *s = sp + f * F;
            if (act[f] == 2) { for (int i = 0; i < F; i++) eg += (double)o[i] * o[i]; ng += F; }
            if (act[f] == 1) {
                double so = 0, ss = 0;
                for (int i = 0; i < F; i++) { so += (double)s[i] * o[i]; ss += (double)s[i] * s[i]; }
                double k = ss > 0 ? so / ss : 0;
                for (int i = 0; i < F; i++) { double r = o[i] - k * s[i]; er += r * r; ev += k * s[i] * k * s[i]; }
            }
        }
        printf("%-8ls noise between words %6.1f dB | noise under the voice %6.1f dB below the voice | delay %4d (reads ahead %4d) | CPU %.3f %% of the whole CPU\n",
               names[m], Db(eg / (ng ? ng : 1)), Db(ev / (er > 0 ? er : 1e-12)), best, L, ms / (n / (double)R * 1000) * 100 / 4);
        swprintf(p, MAX_PATH, L"%s\\%s.wav", argv[3], names[m]);
        SaveWav(p, out + L, n - L);
    }
    return 0;
}
