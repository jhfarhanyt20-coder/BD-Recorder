/* spectrum <file.mp4>: what the noise in a recording is made of.
 * Decodes the audio, splits it into 85 ms frames, takes the quietest 30 % as
 * "background" (no speech) and the loudest 20 % as "voice", and prints for both:
 * energy per frequency band and the strongest single tones (hum lines). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

static const int N = 4096;
static const float PI = 3.14159265f;

static void Fft(float *re, float *im) {
    for (int i = 1, j = 0; i < N; i++) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= N; len <<= 1) {
        float a = -2 * PI / len, wr = cosf(a), wi = sinf(a);
        for (int i = 0; i < N; i += len) {
            float cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                int p = i + k, q = p + len / 2;
                float tr = re[q] * cr - im[q] * ci, ti = re[q] * ci + im[q] * cr;
                re[q] = re[p] - tr; im[q] = im[p] - ti; re[p] += tr; im[p] += ti;
                float nr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = nr;
            }
        }
    }
}

static int CmpF(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }

static void Report(const char *name, const double *spec, int rate) {
    printf("%s: energy per band (dB)\n ", name);
    const int edges[] = { 20, 60, 120, 250, 500, 1000, 2000, 4000, 8000, 16000, 24000 };
    for (int b = 0; b + 1 < (int)(sizeof(edges) / sizeof(edges[0])); b++) {
        double e = 0;
        for (int k = 1; k < N / 2; k++) { double f = (double)k * rate / N; if (f >= edges[b] && f < edges[b + 1]) e += spec[k]; }
        printf(" %d-%dHz:%.0f", edges[b], edges[b + 1], 10 * log10(e + 1e-20));
    }
    printf("\n  strongest tones:");
    bool used[N / 2] = {};
    for (int t = 0; t < 8; t++) {
        int best = -1;
        for (int k = 2; k < N / 2 - 2; k++) {
            if (used[k]) continue;
            bool peak = spec[k] > spec[k - 1] && spec[k] >= spec[k + 1] && spec[k] > 4 * (spec[k - 2] + spec[k + 2]) / 2;
            if (peak && (best < 0 || spec[k] > spec[best])) best = k;
        }
        if (best < 0) break;
        for (int k = best - 3; k <= best + 3; k++) if (k > 0 && k < N / 2) used[k] = true;
        printf(" %.0fHz(%.0f)", (double)best * rate / N, 10 * log10(spec[best] + 1e-20));
    }
    printf("\n");
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) { printf("usage: spectrum file.mp4\n"); return 2; }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(argv[1], nullptr, &r))) { printf("cannot open\n"); return 1; }
    const DWORD A = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    r->SetStreamSelection(A, TRUE);
    ComPtr<IMFMediaType> t;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    r->SetCurrentMediaType(A, nullptr, t.Get());
    ComPtr<IMFMediaType> cur;
    r->GetCurrentMediaType(A, &cur);
    int rate = (int)MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    int ch = (int)MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, 2);
    size_t cap = (size_t)rate * 1200, n = 0;
    float *x = (float *)malloc(cap * sizeof(float));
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
    int frames = (int)(n / N);
    if (frames < 10) { printf("too short\n"); return 1; }
    float *rms = (float *)malloc(frames * sizeof(float)), *sorted = (float *)malloc(frames * sizeof(float));
    for (int i = 0; i < frames; i++) { double e = 0; for (int k = 0; k < N; k++) e += x[i * N + k] * x[i * N + k]; rms[i] = sorted[i] = (float)sqrt(e / N); }
    qsort(sorted, frames, sizeof(float), CmpF);
    float quietMax = sorted[frames * 3 / 10], loudMin = sorted[frames * 8 / 10];
    static double sq[N / 2], sl[N / 2];
    static float re[N], im[N];
    int nq = 0, nl = 0;
    for (int i = 0; i < frames; i++) {
        bool q = rms[i] <= quietMax, l = rms[i] >= loudMin;
        if (!q && !l) continue;
        for (int k = 0; k < N; k++) { float w = 0.5f - 0.5f * cosf(2 * PI * k / N); re[k] = x[i * N + k] * w; im[k] = 0; }
        Fft(re, im);
        for (int k = 0; k < N / 2; k++) { double pw = ((double)re[k] * re[k] + (double)im[k] * im[k]) / N; if (q) sq[k] += pw; else sl[k] += pw; }
        if (q) nq++; else nl++;
    }
    for (int k = 0; k < N / 2; k++) { sq[k] /= nq; sl[k] /= nl; }
    printf("%d frames of 85 ms: background = quietest %d (rms %.1f dB max), voice/loud = loudest %d\n", frames, nq, 20 * log10(quietMax + 1e-9), nl);
    Report("background (no speech)", sq, rate);
    Report("voice / loud parts", sl, rate);
    return 0;
}
