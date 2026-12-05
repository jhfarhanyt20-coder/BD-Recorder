/* BD Recorder - PC probe (Step 0 / re-run after each milestone).
 * Lists hardware/software H.264 + HEVC encoder MFTs, checks that the hardware
 * H.264 encoder accepts a D3D11 device (zero-copy), tests DXGI Desktop
 * Duplication on every output, checks that ID3D11VideoProcessor can do
 * BGRA -> NV12 on the GPU, and prints the default audio devices.
 * Read-only: changes nothing on the PC. Build: tools\probe\build-probe.bat */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <strmif.h>   /* ICodecAPI */
#include <codecapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <stdio.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")

template <class T> static void Rel(T *&p) { if (p) { p->Release(); p = nullptr; } }

static void Ok(bool good, const char *what, HRESULT hr = S_OK) {
    if (good) printf("  [OK]   %s\n", what);
    else printf("  [FAIL] %s (hr=0x%08lX)\n", what, (unsigned long)hr);
}

static void PrintMftString(IMFActivate *a, REFGUID key, const char *label) {
    WCHAR *s = nullptr; UINT32 n = 0;
    if (SUCCEEDED(a->GetAllocatedString(key, &s, &n))) { printf("      %s: %ls\n", label, s); CoTaskMemFree(s); }
}

/* Lists encoders for one output subtype. Returns the first activate (caller releases) when wanted. */
static UINT32 ListEncoders(const GUID &sub, const char *name, UINT32 flags, IMFActivate **firstOut) {
    MFT_REGISTER_TYPE_INFO out = { MFMediaType_Video, sub };
    IMFActivate **acts = nullptr; UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &out, &acts, &count);
    printf("  %s %s encoders: %u%s\n", name, (flags & MFT_ENUM_FLAG_HARDWARE) ? "HARDWARE" : "software",
           count, FAILED(hr) ? " (enum failed)" : "");
    for (UINT32 i = 0; i < count; i++) {
        printf("    #%u\n", i);
        PrintMftString(acts[i], MFT_FRIENDLY_NAME_Attribute, "name");
        PrintMftString(acts[i], MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, "vendor");
        PrintMftString(acts[i], MFT_ENUM_HARDWARE_URL_Attribute, "url");
        if (i == 0 && firstOut) { *firstOut = acts[i]; continue; }
        acts[i]->Release();
    }
    CoTaskMemFree(acts);
    return count;
}

static void ProbeEncoders(ID3D11Device *dev) {
    printf("\n== 1. Media Foundation video encoders ==\n");
    IMFActivate *hwH264 = nullptr;
    UINT32 hwFlags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER;
    UINT32 swFlags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;
    UINT32 nh = ListEncoders(MFVideoFormat_H264, "H.264", hwFlags, &hwH264);
    ListEncoders(MFVideoFormat_HEVC, "HEVC ", hwFlags, nullptr);
    ListEncoders(MFVideoFormat_H264, "H.264", swFlags, nullptr);
    Ok(nh > 0, "hardware H.264 encoder present");
    if (!hwH264) return;

    /* Zero-copy check: does the hardware encoder take our D3D11 device? */
    IMFTransform *mft = nullptr; IMFAttributes *attr = nullptr; IMFDXGIDeviceManager *mgr = nullptr;
    UINT token = 0;
    HRESULT hr = hwH264->ActivateObject(IID_PPV_ARGS(&mft));
    Ok(SUCCEEDED(hr), "activate hardware H.264 encoder", hr);
    if (SUCCEEDED(hr) && SUCCEEDED(mft->GetAttributes(&attr))) {
        UINT32 d3d11Aware = 0, isAsync = 0;
        attr->GetUINT32(MF_SA_D3D11_AWARE, &d3d11Aware);
        attr->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync);
        Ok(d3d11Aware != 0, "encoder is D3D11-aware (MF_SA_D3D11_AWARE)");
        printf("         async MFT: %s\n", isAsync ? "yes" : "no");
        if (isAsync) attr->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
    }
    if (mft && dev) {
        hr = MFCreateDXGIDeviceManager(&token, &mgr);
        if (SUCCEEDED(hr)) hr = mgr->ResetDevice(dev, token);
        if (SUCCEEDED(hr)) hr = mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)mgr);
        Ok(SUCCEEDED(hr), "encoder accepted our D3D11 device (zero-copy path)", hr);

        /* Can it be set up for NV12 1280x720 @60 with the settings we plan? */
        IMFMediaType *outT = nullptr, *inT = nullptr;
        MFCreateMediaType(&outT);
        outT->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        outT->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        outT->SetUINT32(MF_MT_AVG_BITRATE, 8000000);
        outT->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        outT->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        MFSetAttributeSize(outT, MF_MT_FRAME_SIZE, 1280, 720);
        MFSetAttributeRatio(outT, MF_MT_FRAME_RATE, 60, 1);
        MFSetAttributeRatio(outT, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = mft->SetOutputType(0, outT, 0);
        Ok(SUCCEEDED(hr), "output type H.264 High 1280x720@60 8 Mbps", hr);
        if (SUCCEEDED(hr)) {
            bool nv12 = false;
            for (DWORD i = 0; SUCCEEDED(mft->GetInputAvailableType(0, i, &inT)); i++) {
                GUID g; inT->GetGUID(MF_MT_SUBTYPE, &g);
                if (g == MFVideoFormat_NV12) { nv12 = SUCCEEDED(hr = mft->SetInputType(0, inT, 0)); Rel(inT); break; }
                Rel(inT);
            }
            Ok(nv12, "input type NV12 accepted", hr);
        }
        ICodecAPI *codec = nullptr;
        if (SUCCEEDED(mft->QueryInterface(IID_PPV_ARGS(&codec)))) {
            struct { const GUID *g; const char *n; } props[] = {
                { &CODECAPI_AVEncCommonRateControlMode, "rate control mode (CBR/VBR/CQP)" },
                { &CODECAPI_AVEncCommonMeanBitRate, "bitrate" },
                { &CODECAPI_AVEncMPVGOPSize, "GOP size / keyframe interval" },
                { &CODECAPI_AVEncMPVDefaultBPictureCount, "B-frame count" },
                { &CODECAPI_AVLowLatencyMode, "low-latency mode" },
                { &CODECAPI_AVEncVideoEncodeQP, "constant QP" },
                { &CODECAPI_AVEncCommonQualityVsSpeed, "quality vs speed" },
            };
            printf("  ICodecAPI settings supported:\n");
            for (auto &p : props) printf("    %-34s %s\n", p.n, codec->IsSupported(p.g) == S_OK ? "yes" : "no");
            Rel(codec);
        } else printf("  [FAIL] no ICodecAPI on the encoder\n");
        Rel(outT);
    }
    if (mft) mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    Rel(attr); Rel(mgr); Rel(mft);
    hwH264->ShutdownObject(); hwH264->Release();
}

static ID3D11Device *ProbeGpuAndCapture() {
    printf("\n== 2. GPU adapters, outputs, Desktop Duplication ==\n");
    IDXGIFactory1 *fac = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac)))) { printf("  [FAIL] DXGI factory\n"); return nullptr; }
    ID3D11Device *firstDev = nullptr;
    IDXGIAdapter1 *ad = nullptr;
    for (UINT a = 0; fac->EnumAdapters1(a, &ad) != DXGI_ERROR_NOT_FOUND; a++) {
        DXGI_ADAPTER_DESC1 d; ad->GetDesc1(&d);
        printf("  Adapter %u: %ls  vendor=0x%04X  VRAM=%llu MB  shared=%llu MB%s\n", a, d.Description, d.VendorId,
               (unsigned long long)(d.DedicatedVideoMemory >> 20), (unsigned long long)(d.SharedSystemMemory >> 20),
               (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ? " (software)" : "");
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) { Rel(ad); continue; }

        ID3D11Device *dev = nullptr; ID3D11DeviceContext *ctx = nullptr; D3D_FEATURE_LEVEL fl;
        HRESULT hr = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                       D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                       nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
        Ok(SUCCEEDED(hr), "D3D11 device with VIDEO_SUPPORT", hr);
        if (FAILED(hr)) { Rel(ad); continue; }
        printf("         feature level %X.%X\n", (fl >> 12) & 0xF, (fl >> 8) & 0xF);
        ID3D10Multithread *mt = nullptr;
        if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&mt)))) { mt->SetMultithreadProtected(TRUE); Rel(mt); }

        IDXGIOutput *out = nullptr;
        for (UINT o = 0; ad->EnumOutputs(o, &out) != DXGI_ERROR_NOT_FOUND; o++) {
            DXGI_OUTPUT_DESC od; out->GetDesc(&od);
            DEVMODEW dm = { sizeof(dm) };
            EnumDisplaySettingsW(od.DeviceName, ENUM_CURRENT_SETTINGS, &dm);
            int w = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
            int h = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
            printf("  Output %u: %ls %dx%d @ %lu Hz\n", o, od.DeviceName, w, h, dm.dmDisplayFrequency);

            IDXGIOutput1 *o1 = nullptr; IDXGIOutputDuplication *dup = nullptr;
            hr = out->QueryInterface(IID_PPV_ARGS(&o1));
            if (SUCCEEDED(hr)) hr = o1->DuplicateOutput(dev, &dup);
            Ok(SUCCEEDED(hr), "Desktop Duplication started", hr);
            if (SUCCEEDED(hr)) {
                /* Count frames for ~1 s: shows how often the desktop really updates. */
                int got = 0, timeouts = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
                ULONGLONG t0 = GetTickCount64();
                while (GetTickCount64() - t0 < 1000) {
                    DXGI_OUTDUPL_FRAME_INFO fi; IDXGIResource *res = nullptr;
                    HRESULT h2 = dup->AcquireNextFrame(100, &fi, &res);
                    if (h2 == DXGI_ERROR_WAIT_TIMEOUT) { timeouts++; continue; }
                    if (FAILED(h2)) { printf("  [FAIL] AcquireNextFrame hr=0x%08lX\n", (unsigned long)h2); break; }
                    ID3D11Texture2D *tex = nullptr;
                    if (fmt == DXGI_FORMAT_UNKNOWN && SUCCEEDED(res->QueryInterface(IID_PPV_ARGS(&tex)))) {
                        D3D11_TEXTURE2D_DESC td; tex->GetDesc(&td); fmt = td.Format; Rel(tex);
                    }
                    got++; Rel(res); dup->ReleaseFrame();
                }
                printf("         frames in 1 s: %d (desktop updates only; a still screen gives few)  timeouts: %d\n", got, timeouts);
                printf("         frame format: %s\n", fmt == DXGI_FORMAT_B8G8R8A8_UNORM ? "BGRA8 (expected)" : "other/unknown");
            }
            Rel(dup); Rel(o1); Rel(out);
        }

        /* GPU colour conversion check: BGRA in -> NV12 out on the video processor. */
        ID3D11VideoDevice *vd = nullptr;
        hr = dev->QueryInterface(IID_PPV_ARGS(&vd));
        Ok(SUCCEEDED(hr), "ID3D11VideoDevice", hr);
        if (vd) {
            D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
            cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
            cd.InputWidth = 1920; cd.InputHeight = 1080; cd.OutputWidth = 1280; cd.OutputHeight = 720;
            cd.InputFrameRate = { 60, 1 }; cd.OutputFrameRate = { 60, 1 };
            cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
            ID3D11VideoProcessorEnumerator *en = nullptr;
            hr = vd->CreateVideoProcessorEnumerator(&cd, &en);
            Ok(SUCCEEDED(hr), "video processor enumerator (scale 1080p -> 720p)", hr);
            if (en) {
                UINT fin = 0, fout = 0;
                en->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &fin);
                en->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &fout);
                Ok((fin & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) != 0, "BGRA accepted as input");
                Ok((fout & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) != 0, "NV12 accepted as output");
                ID3D11VideoProcessor *vp = nullptr;
                hr = vd->CreateVideoProcessor(en, 0, &vp);
                Ok(SUCCEEDED(hr), "video processor created", hr);
                Rel(vp); Rel(en);
            }
            Rel(vd);
        }
        Rel(ctx);
        if (!firstDev) firstDev = dev; else Rel(dev);
        Rel(ad);
    }
    Rel(fac);
    return firstDev;
}

static void PrintEndpoint(IMMDeviceEnumerator *en, EDataFlow flow, const char *label) {
    IMMDevice *d = nullptr; IPropertyStore *ps = nullptr; IAudioClient *ac = nullptr; WAVEFORMATEX *wf = nullptr;
    if (FAILED(en->GetDefaultAudioEndpoint(flow, eConsole, &d))) { printf("  %s: none\n", label); return; }
    PROPVARIANT pv; PropVariantInit(&pv);
    if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)))
        printf("  %s: %ls\n", label, pv.pwszVal);
    PropVariantClear(&pv);
    if (SUCCEEDED(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&ac)) && SUCCEEDED(ac->GetMixFormat(&wf))) {
        printf("         mix format: %lu Hz, %u ch, %u bit\n", wf->nSamplesPerSec, wf->nChannels, wf->wBitsPerSample);
        CoTaskMemFree(wf);
    }
    Rel(ac); Rel(ps); Rel(d);
}

static void ProbeAudio() {
    printf("\n== 3. Audio (default devices) ==\n");
    IMMDeviceEnumerator *en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) {
        printf("  [FAIL] MMDeviceEnumerator\n"); return;
    }
    PrintEndpoint(en, eRender, "Output (loopback source)");
    PrintEndpoint(en, eCapture, "Microphone");
    Rel(en);
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    OSVERSIONINFOEXW v = { sizeof(v) };
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOEXW *);
    auto rgv = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (rgv) rgv(&v);
    printf("BD Recorder PC probe   Windows %lu.%lu build %lu\n", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    printf("  Desktop Duplication (Win 8+): %s   Windows.Graphics.Capture (1903 = build 18362+): %s\n",
           v.dwMajorVersion >= 10 || (v.dwMajorVersion == 6 && v.dwMinorVersion >= 2) ? "yes" : "no",
           v.dwBuildNumber >= 18362 ? "yes" : "no");

    ID3D11Device *dev = ProbeGpuAndCapture();
    ProbeEncoders(dev);
    ProbeAudio();
    Rel(dev);
    MFShutdown();
    CoUninitialize();
    return 0;
}
