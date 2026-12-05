#include "hwdetect.h"
#include <mfapi.h>
#include <stdio.h>

GpuVendor VendorFromId(UINT v) {
    switch (v) {
    case 0x8086: return VENDOR_INTEL;
    case 0x1002: case 0x1022: return VENDOR_AMD;
    case 0x10DE: return VENDOR_NVIDIA;
    default: return VENDOR_OTHER;
    }
}

static HRESULT EnumOutputs(int want, MonitorTarget *m, int *count) {
    ComPtr<IDXGIFactory1> fac;
    HR_RET(CreateDXGIFactory1(IID_PPV_ARGS(&fac)));
    int idx = 0;
    ComPtr<IDXGIAdapter1> ad;
    for (UINT a = 0; fac->EnumAdapters1(a, &ad) != DXGI_ERROR_NOT_FOUND; a++, ad.Reset()) {
        DXGI_ADAPTER_DESC1 d;
        ad->GetDesc1(&d);
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        ComPtr<IDXGIOutput> out;
        for (UINT o = 0; ad->EnumOutputs(o, &out) != DXGI_ERROR_NOT_FOUND; o++, out.Reset()) {
            DXGI_OUTPUT_DESC od;
            out->GetDesc(&od);
            if (!od.AttachedToDesktop) continue;
            if (m && idx == want) {
                m->adapter = ad;
                HR_RET(out.As(&m->output));
                m->adapterDesc = d;
                wcsncpy_s(m->deviceName, od.DeviceName, _TRUNCATE);
                m->width = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
                m->height = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
                DEVMODEW dm = {};
                dm.dmSize = sizeof(dm);
                m->refreshHz = EnumDisplaySettingsW(od.DeviceName, ENUM_CURRENT_SETTINGS, &dm) ? (int)dm.dmDisplayFrequency : 60;
                if (m->refreshHz <= 1) m->refreshHz = 60;   /* 0/1 = "hardware default" */
                return S_OK;
            }
            idx++;
        }
    }
    if (count) *count = idx;
    return m ? DXGI_ERROR_NOT_FOUND : S_OK;
}

HRESULT FindMonitor(int index, MonitorTarget *m) {
    HRESULT hr = EnumOutputs(index, m, nullptr);
    if (hr == DXGI_ERROR_NOT_FOUND && index != 0) {
        LogF("Monitor %d not found, using monitor 0", index);
        hr = EnumOutputs(0, m, nullptr);
    }
    return hr;
}

int FindMonitorIndex(HMONITOR hm) {
    int n = CountMonitors();
    for (int i = 0; i < n; i++) {
        MonitorTarget m;
        if (FAILED(EnumOutputs(i, &m, nullptr))) break;
        DXGI_OUTPUT_DESC od;
        if (SUCCEEDED(m.output->GetDesc(&od)) && od.Monitor == hm) return i;
    }
    return -1;
}

int CountMonitors() {
    int n = 0;
    EnumOutputs(-1, nullptr, &n);
    return n;
}

typedef HRESULT(WINAPI *MFTEnumEx2Fn)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO *, const MFT_REGISTER_TYPE_INFO *,
                                      IMFAttributes *, IMFActivate ***, UINT32 *);

HRESULT FindH264Encoders(const LUID &adapter, bool hardware, IMFActivate ***list, UINT32 *count) {
    *list = nullptr;
    *count = 0;
    MFT_REGISTER_TYPE_INFO out = { MFMediaType_Video, MFVideoFormat_H264 };
    UINT32 flags = hardware ? (MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER)
                            : (MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER);
    if (hardware) {
        /* Windows 10 1703+: only the encoder that belongs to this GPU (laptops with two GPUs). */
        auto enum2 = (MFTEnumEx2Fn)GetProcAddress(GetModuleHandleW(L"mfplat.dll"), "MFTEnumEx2");
        ComPtr<IMFAttributes> attr;
        if (enum2 && SUCCEEDED(MFCreateAttributes(&attr, 1)) &&
            SUCCEEDED(attr->SetBlob(MFT_ENUM_ADAPTER_LUID, (const UINT8 *)&adapter, sizeof(adapter)))) {
            HRESULT hr = enum2(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &out, attr.Get(), list, count);
            if (SUCCEEDED(hr) && *count > 0) return hr;
            if (*list) CoTaskMemFree(*list);
            *list = nullptr;
            *count = 0;
        }
    }
    return MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &out, list, count);
}

void EncoderName(IMFActivate *a, WCHAR *out, int cch) {
    WCHAR *s = nullptr;
    UINT32 n = 0;
    if (SUCCEEDED(a->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &s, &n))) {
        wcsncpy_s(out, cch, s, _TRUNCATE);
        CoTaskMemFree(s);
    } else wcsncpy_s(out, cch, L"(unnamed encoder)", _TRUNCATE);
}

HRESULT DetectHardware(int monitorIndex, HwInfo *hw, WCHAR *gpuName, int gpuNameCch) {
    ZeroMemory(hw, sizeof(*hw));
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    hw->threads = (int)si.dwNumberOfProcessors;
    MonitorTarget m;
    HR_RET(FindMonitor(monitorIndex, &m));
    hw->gpuVendor = VendorFromId(m.adapterDesc.VendorId);
    hw->vramMB = (UINT)(m.adapterDesc.DedicatedVideoMemory >> 20);
    hw->dedicatedGpu = hw->vramMB >= 512;   /* iGPUs report a small carve-out (HD 4600: 112 MB) */
    hw->screenW = m.width;
    hw->screenH = m.height;
    hw->refreshHz = m.refreshHz;
    if (gpuName) wcsncpy_s(gpuName, gpuNameCch, m.adapterDesc.Description, _TRUNCATE);
    IMFActivate **list = nullptr;
    UINT32 n = 0;
    if (SUCCEEDED(FindH264Encoders(m.adapterDesc.AdapterLuid, true, &list, &n))) {
        hw->hwEncoder = n > 0;
        for (UINT32 i = 0; i < n; i++) list[i]->Release();
        CoTaskMemFree(list);
    }
    return S_OK;
}
