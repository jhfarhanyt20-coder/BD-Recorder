/* Finds monitors (with the GPU that owns each), H.264 encoders for a GPU, and
 * fills HwInfo for the automatic preset. */
#pragma once
#include "../common/common.h"
#include "../settings/settings.h"
#include <dxgi1_2.h>
#include <mfobjects.h>
#include <mftransform.h>

struct MonitorTarget {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput1> output;
    DXGI_ADAPTER_DESC1 adapterDesc;
    WCHAR deviceName[32];
    int width, height, refreshHz;
};

/* index counts outputs across all GPUs, in DXGI order (the primary monitor is normally 0). */
HRESULT FindMonitor(int index, MonitorTarget *m);
int CountMonitors();
/* index of the output that shows this monitor, -1 if none */
int FindMonitorIndex(HMONITOR hm);

GpuVendor VendorFromId(UINT vendorId);

/* H.264 encoders. hardware=true: only hardware encoders on the GPU with this LUID
 * (falls back to all hardware encoders when Windows cannot filter by GPU).
 * Caller releases each IMFActivate and CoTaskMemFree's the array. */
HRESULT FindH264Encoders(const LUID &adapter, bool hardware, IMFActivate ***list, UINT32 *count);
void EncoderName(IMFActivate *a, WCHAR *out, int cch);

/* Everything the presets need, for the monitor that will be recorded. */
HRESULT DetectHardware(int monitorIndex, HwInfo *hw, WCHAR *gpuName, int gpuNameCch);
