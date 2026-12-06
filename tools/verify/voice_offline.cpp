/* voice_offline <in.mp4|wav> <out.wav> [strength 0..2]: runs a recording's audio
 * (first channel) through BD Recorder's voice cleanup and writes a 48 kHz mono WAV,
 * to compare settings on real microphone audio. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <wrl/client.h>
#include "../../src/audio/voice_fx.h"
using Microsoft::WRL::ComPtr;
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) { printf("usage: voice_offline in out.wav [strength]\n"); return 2; }
    int strength = argc > 3 ? _wtoi(argv[3]) : 1;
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
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    r->SetCurrentMediaType(A, nullptr, t.Get());
    ComPtr<IMFMediaType> cur;
    r->GetCurrentMediaType(A, &cur);
    int ch = (int)MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, 2);
    size_t cap = 48000u * 1200, n = 0;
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
    static VoiceFx fx;
    fx.Init(48000, strength);
    for (size_t i = 0; i < n; i += 480) fx.Process(x + i, (int)(n - i < 480 ? n - i : 480));
    FILE *o = _wfopen(argv[2], L"wb");
    if (!o) return 1;
    unsigned dataBytes = (unsigned)(n * 2), v;
    unsigned short u;
    fwrite("RIFF", 1, 4, o); v = 36 + dataBytes; fwrite(&v, 4, 1, o); fwrite("WAVEfmt ", 1, 8, o);
    v = 16; fwrite(&v, 4, 1, o); u = 1; fwrite(&u, 2, 1, o); u = 1; fwrite(&u, 2, 1, o);
    v = 48000; fwrite(&v, 4, 1, o); v = 96000; fwrite(&v, 4, 1, o); u = 2; fwrite(&u, 2, 1, o); u = 16; fwrite(&u, 2, 1, o);
    fwrite("data", 1, 4, o); fwrite(&dataBytes, 4, 1, o);
    for (size_t i = 0; i < n; i++) { float f = x[i] > 1 ? 1 : x[i] < -1 ? -1 : x[i]; short s = (short)(f * 32767); fwrite(&s, 2, 1, o); }
    fclose(o);
    printf("processed %.1f s, mains detected %d Hz\n", n / 48000.0, fx.Mains());
    return 0;
}
