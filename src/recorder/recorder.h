/* The recording pipeline: Desktop Duplication -> GPU NV12 -> hardware H.264 -> MP4.
 * One D3D11 device for all of it. The capture thread runs under MMCSS "Capture"
 * and wakes on a waitable timer at the target FPS; when the screen did not
 * change it re-sends the last frame instead of capturing again. */
#pragma once
#include "../common/common.h"
#include "../settings/settings.h"
#include "../hwdetect/hwdetect.h"
#include "../capture/dup_capture.h"
#include "../gpu_convert/gpu_convert.h"
#include "../encoder/hw_encoder.h"
#include "../mux/mp4_writer.h"

struct RecordOptions {
    int monitor;
    VideoConfig video;          /* height 0 = native */
    WCHAR encoder[128];         /* "auto" or a friendly name */
    WCHAR path[MAX_PATH];       /* output .mp4 */
};

struct RecStats {
    LONG64 ticks;          /* frames sent to the encoder */
    LONG64 newFrames;      /* ticks with a new screen image */
    LONG64 repeats;        /* ticks that repeated the last image (screen unchanged) */
    LONG64 dropped;        /* frames lost: GPU pool or encoder queue full */
    LONG64 late;           /* timer ticks skipped because the thread woke too late */
    LONG64 packets, bytes; /* encoded output */
    int queue, maxQueue;   /* encoder input queue */
    int outW, outH, fps;
    WCHAR encoder[128];
};

class Recorder {
public:
    Recorder();
    ~Recorder();
    HRESULT Start(const RecordOptions &o);
    HRESULT Stop();
    bool Running() const { return thread_ != nullptr; }
    void GetStats(RecStats *s);
    bool Failed() const { return failed_ != 0; }

private:
    static DWORD WINAPI ThreadMain(void *p);
    void CaptureLoop();
    IMFSample *MakeSample(int slot, LONGLONG time, LONGLONG dur);
    static void OnPacket(void *ctx, IMFSample *s);
    void HandlePacket(IMFSample *s);
    void Cleanup();

    /* Called by Media Foundation when the encoder lets go of an NV12 sample: frees its GPU slot. */
    struct SlotToken : IUnknown {
        int slot;
        STDMETHODIMP QueryInterface(REFIID riid, void **pp) override {
            if (riid == __uuidof(IUnknown)) { *pp = static_cast<IUnknown *>(this); return S_OK; }
            *pp = nullptr;
            return E_NOINTERFACE;
        }
        STDMETHODIMP_(ULONG) AddRef() override { return 2; }
        STDMETHODIMP_(ULONG) Release() override { return 1; }
    };
    struct SlotFree : IMFAsyncCallback {
        Recorder *rec;
        STDMETHODIMP QueryInterface(REFIID riid, void **pp) override;
        STDMETHODIMP_(ULONG) AddRef() override { return 2; }
        STDMETHODIMP_(ULONG) Release() override { return 1; }
        STDMETHODIMP GetParameters(DWORD *, DWORD *) override { return E_NOTIMPL; }
        STDMETHODIMP Invoke(IMFAsyncResult *res) override;
    };

    RecordOptions opt_ = {};
    MonitorTarget mon_;
    ComPtr<ID3D11Device> dev_;
    ComPtr<IMFDXGIDeviceManager> mgr_;
    UINT mgrToken_ = 0;
    DupCapture cap_;
    GpuConvert conv_;
    HwEncoder enc_;
    Mp4Writer mp4_;
    SlotToken tokens_[GpuConvert::kMaxSlots];
    SlotFree slotFree_;
    HANDLE thread_ = nullptr, stop_ = nullptr;
    SRWLOCK statLock_ = SRWLOCK_INIT;
    RecStats st_ = {};
    volatile LONG failed_ = 0, writerFailed_ = 0;
    int fps_ = 60;
};
