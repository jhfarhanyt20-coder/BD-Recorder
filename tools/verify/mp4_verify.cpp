/* mp4_verify <file.mp4> [frame.bmp]
 * Reads a recording with the Media Foundation source reader and reports:
 * codec, size, frame count, duration, average fps, timestamp gaps (dropped
 * frames show as gaps), keyframe interval; optionally saves the middle frame
 * as a .bmp to check colours and scaling by eye. Read-only. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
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

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) { printf("usage: mp4_verify file.mp4 [frame.bmp]\n"); return 2; }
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
            if (diff > frameDur * 3 / 2) { gaps++; missing += (diff + frameDur / 2) / frameDur - 1; }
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

    if (argc >= 3) {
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
        for (;;) {
            DWORD flags = 0;
            LONGLONG t = 0;
            ComPtr<IMFSample> s;
            if (FAILED(r2->ReadSample(V, 0, nullptr, &flags, &t, &s)) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
            if (!s || n++ < want) continue;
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
                SaveBmp(argv[2], p, (int)w, (int)h, stride);
                b2->Unlock2D();
            } else {
                DWORD len = 0;
                stride = (LONG)MFGetAttributeUINT32(cur.Get(), MF_MT_DEFAULT_STRIDE, cw * 4);
                s->ConvertToContiguousBuffer(&b);
                b->Lock(&p, nullptr, &len);
                SaveBmp(argv[2], p, (int)w, (int)h, stride);
                b->Unlock();
            }
            printf("decoded stride %ld bytes (%u px buffer width)\n", stride, cw);
            printf("saved frame %lld (t=%.3f s) to %ls\n", want, t / 1e7, argv[2]);
            break;
        }
    }
    MFShutdown();
    return 0;
}
