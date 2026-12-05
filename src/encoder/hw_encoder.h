/* Hardware H.264 encoder (Media Foundation async MFT: Intel Quick Sync, NVIDIA
 * NVENC, AMD AMF). Takes NV12 D3D11 textures (IMFDXGIDeviceManager, no CPU
 * readback) and hands out encoded H.264 samples through a callback.
 * Event driven: METransformNeedInput / METransformHaveOutput arrive on a Media
 * Foundation work-queue thread, so nothing here polls or spins. Submit() only
 * queues: a feeder thread hands frames to the encoder, so the caller never
 * waits for the GPU. */
#pragma once
#include "../common/common.h"
#include "../settings/settings.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>

struct EncoderParams {
    int width, height, fps;
    RateControl rc;
    int bitrateKbps, qp, keyframeSec, qualityVsSpeed;
};

typedef void (*PacketFn)(void *ctx, IMFSample *sample);

class HwEncoder : public IMFAsyncCallback {
public:
    HwEncoder();
    ~HwEncoder();
    HRESULT Init(IMFActivate *act, IMFDXGIDeviceManager *mgr, const EncoderParams &p, PacketFn fn, void *ctx);
    /* Queues one NV12 sample (thread-safe). false = queue full, frame dropped. */
    bool Submit(IMFSample *s);
    /* Feeds what is queued, drains the encoder and waits for the last packet. */
    HRESULT Finish(DWORD timeoutMs);
    void Shutdown();
    /* Current H.264 output type (has the SPS/PPS once the encoder produced them). */
    HRESULT GetOutputType(IMFMediaType **t);
    int QueueDepth();
    /* the next frame becomes a keyframe (a recording can start right away) */
    void ForceKeyframe();
    bool Failed() const { return failed_ != 0; }

    /* IMFAsyncCallback (object is owned by its creator; refcount is not used for lifetime) */
    STDMETHODIMP QueryInterface(REFIID riid, void **pp) override;
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP GetParameters(DWORD *, DWORD *) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(IMFAsyncResult *res) override;

private:
    static DWORD WINAPI FeederMain(void *p);
    void FeederLoop();
    void PullOutput();
    void ApplyCodecSettings(const EncoderParams &p);

    static const int kQueue = 48;   /* deep enough to ride out ~0.8 s of a GPU-heavy moment */
    ComPtr<IMFActivate> act_;
    ComPtr<IMFTransform> mft_;
    ComPtr<IMFMediaEventGenerator> gen_;
    SRWLOCK lock_ = SRWLOCK_INIT;      /* input queue + need_ (held for microseconds only) */
    SRWLOCK mftLock_ = SRWLOCK_INIT;   /* calls into the MFT (may block while the GPU is busy) */
    HANDLE work_ = nullptr, feeder_ = nullptr;
    volatile LONG feederStop_ = 0;
    IMFSample *q_[kQueue] = {};
    int qHead_ = 0, qCount_ = 0, need_ = 0;
    DWORD inId_ = 0, outId_ = 0;
    bool providesSamples_ = true;
    DWORD outCb_ = 0;
    HANDLE idle_ = nullptr;            /* set when no event request is pending */
    volatile LONG draining_ = 0, failed_ = 0, stopEvents_ = 0;
    PacketFn fn_ = nullptr;
    void *ctx_ = nullptr;
};
