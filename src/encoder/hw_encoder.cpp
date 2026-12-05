#include "hw_encoder.h"
#include <strmif.h>
#include <codecapi.h>
#include <mferror.h>

HwEncoder::HwEncoder() {
    idle_ = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    work_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

HwEncoder::~HwEncoder() {
    Shutdown();
    if (idle_) CloseHandle(idle_);
    if (work_) CloseHandle(work_);
}

STDMETHODIMP HwEncoder::QueryInterface(REFIID riid, void **pp) {
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFAsyncCallback)) {
        *pp = static_cast<IMFAsyncCallback *>(this);
        return S_OK;
    }
    *pp = nullptr;
    return E_NOINTERFACE;
}

static void SetU4(ICodecAPI *c, const GUID &g, ULONG v, const char *name) {
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = v;
    HRESULT hr = c->SetValue(&g, &var);
    if (FAILED(hr)) LogF("Encoder setting %s=%lu not accepted (hr=0x%08lX)", name, v, (unsigned long)hr);
}

static void SetBool(ICodecAPI *c, const GUID &g, bool v, const char *name) {
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_BOOL;
    var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    HRESULT hr = c->SetValue(&g, &var);
    if (FAILED(hr)) LogF("Encoder setting %s not accepted (hr=0x%08lX)", name, (unsigned long)hr);
}

void HwEncoder::ApplyCodecSettings(const EncoderParams &p) {
    ComPtr<ICodecAPI> c;
    if (FAILED(mft_.As(&c))) { LogF("Encoder has no ICodecAPI; using its defaults"); return; }
    ULONG mode = p.rc == RC_CBR ? eAVEncCommonRateControlMode_CBR
               : p.rc == RC_CQP ? eAVEncCommonRateControlMode_Quality
                                : eAVEncCommonRateControlMode_PeakConstrainedVBR;
    SetU4(c.Get(), CODECAPI_AVEncCommonRateControlMode, mode, "RateControlMode");
    if (p.rc == RC_CQP) {
        SetU4(c.Get(), CODECAPI_AVEncVideoEncodeQP, (ULONG)p.qp, "QP");
    } else {
        SetU4(c.Get(), CODECAPI_AVEncCommonMeanBitRate, (ULONG)p.bitrateKbps * 1000, "MeanBitRate");
        if (p.rc == RC_VBR) SetU4(c.Get(), CODECAPI_AVEncCommonMaxBitRate, (ULONG)p.bitrateKbps * 1500, "MaxBitRate");
    }
    SetU4(c.Get(), CODECAPI_AVEncMPVGOPSize, (ULONG)(p.fps * p.keyframeSec), "GOPSize");
    SetU4(c.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0, "BFrames");
    SetBool(c.Get(), CODECAPI_AVLowLatencyMode, true, "LowLatency");
    SetU4(c.Get(), CODECAPI_AVEncCommonQualityVsSpeed, (ULONG)p.qualityVsSpeed, "QualityVsSpeed");
}

HRESULT HwEncoder::Init(IMFActivate *act, IMFDXGIDeviceManager *mgr, const EncoderParams &p, PacketFn fn, void *ctx) {
    fn_ = fn;
    ctx_ = ctx;
    act_ = act;
    failed_ = draining_ = stopEvents_ = 0;
    HR_RET(act->ActivateObject(IID_PPV_ARGS(&mft_)));

    ComPtr<IMFAttributes> attr;
    HR_RET(mft_->GetAttributes(&attr));
    UINT32 async = 0;
    attr->GetUINT32(MF_TRANSFORM_ASYNC, &async);
    if (!async) {
        LogF("This encoder is synchronous (software); not supported by the GPU path");
        return MF_E_UNSUPPORTED_SERVICE;
    }
    HR_RET(attr->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE));
    attr->SetUINT32(MF_LOW_LATENCY, TRUE);
    HR_RET(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)mgr));

    DWORD nIn = 0, nOut = 0;
    mft_->GetStreamCount(&nIn, &nOut);
    if (mft_->GetStreamIDs(1, &inId_, 1, &outId_) == E_NOTIMPL) { inId_ = 0; outId_ = 0; }

    ApplyCodecSettings(p);

    ComPtr<IMFMediaType> out;
    HR_RET(MFCreateMediaType(&out));
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)(p.rc == RC_CQP ? 20000000 : p.bitrateKbps * 1000));
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, p.width, p.height);
    MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, p.fps, 1);
    MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    out->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    out->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    out->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    out->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    HR_RET(mft_->SetOutputType(outId_, out.Get(), 0));

    ComPtr<IMFMediaType> in;
    bool found = false;
    for (DWORD i = 0; SUCCEEDED(mft_->GetInputAvailableType(inId_, i, &in)); i++, in.Reset()) {
        GUID sub;
        if (SUCCEEDED(in->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) { found = true; break; }
    }
    if (!found) { LogF("Encoder does not take NV12"); return MF_E_INVALIDMEDIATYPE; }
    MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, p.width, p.height);
    MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, p.fps, 1);
    MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    in->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    in->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    HR_RET(mft_->SetInputType(inId_, in.Get(), 0));

    if (p.rc != RC_CQP) {   /* some encoders reset the bitrate when the types are set */
        ComPtr<ICodecAPI> c;
        if (SUCCEEDED(mft_.As(&c))) SetU4(c.Get(), CODECAPI_AVEncCommonMeanBitRate, (ULONG)p.bitrateKbps * 1000, "MeanBitRate");
    }

    MFT_OUTPUT_STREAM_INFO si = {};
    HR_RET(mft_->GetOutputStreamInfo(outId_, &si));
    providesSamples_ = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    outCb_ = si.cbSize ? si.cbSize : (DWORD)(p.width * p.height * 3 / 2);

    HR_RET(mft_.As(&gen_));
    HR_RET(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    HR_RET(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    feederStop_ = 0;
    feeder_ = CreateThread(nullptr, 0, &HwEncoder::FeederMain, this, 0, nullptr);
    if (!feeder_) return E_FAIL;
    ResetEvent(idle_);
    HRESULT hr = gen_->BeginGetEvent(this, nullptr);
    if (FAILED(hr)) { SetEvent(idle_); return hr; }
    return S_OK;
}

DWORD WINAPI HwEncoder::FeederMain(void *p) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<HwEncoder *>(p)->FeederLoop();
    CoUninitialize();
    return 0;
}

/* hands queued frames to the encoder whenever it asks for input */
void HwEncoder::FeederLoop() {
    for (;;) {
        WaitForSingleObject(work_, INFINITE);
        if (feederStop_) break;
        for (;;) {
            IMFSample *s = nullptr;
            AcquireSRWLockExclusive(&lock_);
            if (need_ > 0 && qCount_ > 0) {
                s = q_[qHead_];
                q_[qHead_] = nullptr;
                qHead_ = (qHead_ + 1) % kQueue;
                qCount_--;
                need_--;
            }
            ReleaseSRWLockExclusive(&lock_);
            if (!s) break;
            AcquireSRWLockExclusive(&mftLock_);
            HRESULT hr = mft_->ProcessInput(inId_, s, 0);
            ReleaseSRWLockExclusive(&mftLock_);
            s->Release();
            if (FAILED(hr)) LogF("Encoder ProcessInput failed: hr=0x%08lX", (unsigned long)hr);
        }
    }
}

bool HwEncoder::Submit(IMFSample *s) {
    bool ok = false;
    AcquireSRWLockExclusive(&lock_);
    if (mft_ && !draining_ && !failed_ && qCount_ < kQueue) {
        s->AddRef();
        q_[(qHead_ + qCount_) % kQueue] = s;
        qCount_++;
        ok = true;
    }
    ReleaseSRWLockExclusive(&lock_);
    if (ok) SetEvent(work_);
    return ok;
}

int HwEncoder::QueueDepth() {
    AcquireSRWLockShared(&lock_);
    int n = qCount_;
    ReleaseSRWLockShared(&lock_);
    return n;
}

void HwEncoder::PullOutput() {
    MFT_OUTPUT_DATA_BUFFER ob = {};
    ob.dwStreamID = outId_;
    ComPtr<IMFSample> mine;
    if (!providesSamples_) {
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(MFCreateSample(&mine)) || FAILED(MFCreateMemoryBuffer(outCb_, &buf))) return;
        mine->AddBuffer(buf.Get());
        ob.pSample = mine.Get();
    }
    DWORD status = 0;
    AcquireSRWLockExclusive(&mftLock_);
    HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        /* the encoder wants its output type confirmed again (often with the SPS/PPS added) */
        ComPtr<IMFMediaType> t;
        if (SUCCEEDED(mft_->GetOutputAvailableType(outId_, 0, &t))) mft_->SetOutputType(outId_, t.Get(), 0);
        MFT_OUTPUT_STREAM_INFO si = {};
        if (SUCCEEDED(mft_->GetOutputStreamInfo(outId_, &si)))
            providesSamples_ = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    }
    ReleaseSRWLockExclusive(&mftLock_);
    if (ob.pEvents) ob.pEvents->Release();
    if (FAILED(hr)) {
        if (hr != MF_E_TRANSFORM_STREAM_CHANGE && hr != MF_E_TRANSFORM_NEED_MORE_INPUT)
            LogF("Encoder ProcessOutput failed: hr=0x%08lX", (unsigned long)hr);
        if (providesSamples_ && ob.pSample && !mine) ob.pSample->Release();
        return;
    }
    if (ob.pSample && fn_) fn_(ctx_, ob.pSample);
    if (ob.pSample && !mine) ob.pSample->Release();
}

STDMETHODIMP HwEncoder::Invoke(IMFAsyncResult *res) {
    ComPtr<IMFMediaEvent> ev;
    HRESULT hr = gen_->EndGetEvent(res, &ev);
    if (FAILED(hr)) {
        if (hr != MF_E_SHUTDOWN) LogF("Encoder event failed: hr=0x%08lX", (unsigned long)hr);
        InterlockedExchange(&failed_, 1);
        SetEvent(idle_);
        return S_OK;
    }
    MediaEventType type = MEUnknown;
    ev->GetType(&type);
    bool again = true;
    switch (type) {
    case METransformNeedInput:
        AcquireSRWLockExclusive(&lock_);
        need_++;
        ReleaseSRWLockExclusive(&lock_);
        SetEvent(work_);
        break;
    case METransformHaveOutput:
        PullOutput();
        break;
    case METransformDrainComplete:
        again = false;
        break;
    case MEError: {
        HRESULT st = S_OK;
        ev->GetStatus(&st);
        LogF("Encoder reported an error: hr=0x%08lX", (unsigned long)st);
        InterlockedExchange(&failed_, 1);
        again = false;
        break;
    }
    default:
        break;
    }
    if (again && !stopEvents_) {
        if (FAILED(gen_->BeginGetEvent(this, nullptr))) { InterlockedExchange(&failed_, 1); SetEvent(idle_); }
    } else {
        SetEvent(idle_);
    }
    return S_OK;
}

HRESULT HwEncoder::Finish(DWORD timeoutMs) {
    if (!mft_) return S_OK;
    /* let the encoder take what is still queued (it asks for input as it goes) */
    ULONGLONG t0 = GetTickCount64();
    while (QueueDepth() > 0 && !failed_ && GetTickCount64() - t0 < timeoutMs / 2) Sleep(5);
    InterlockedExchange(&draining_, 1);
    AcquireSRWLockExclusive(&mftLock_);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, inId_);
    HRESULT hr = mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, inId_);
    ReleaseSRWLockExclusive(&mftLock_);
    if (FAILED(hr)) { LogF("Encoder drain failed: hr=0x%08lX", (unsigned long)hr); return hr; }
    if (WaitForSingleObject(idle_, timeoutMs) != WAIT_OBJECT_0) {
        LogF("Encoder drain timed out after %lu ms", timeoutMs);
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    return failed_ ? E_FAIL : S_OK;
}

void HwEncoder::ForceKeyframe() {
    AcquireSRWLockExclusive(&mftLock_);
    ComPtr<ICodecAPI> c;
    if (mft_ && SUCCEEDED(mft_.As(&c))) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_UI4;
        v.ulVal = 1;
        HRESULT hr = c->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
        if (FAILED(hr)) LogF("Encoder cannot force a keyframe (hr=0x%08lX); the file starts at the next one", (unsigned long)hr);
    }
    ReleaseSRWLockExclusive(&mftLock_);
}

HRESULT HwEncoder::GetOutputType(IMFMediaType **t) {
    AcquireSRWLockExclusive(&mftLock_);
    HRESULT hr = mft_ ? mft_->GetOutputCurrentType(outId_, t) : E_UNEXPECTED;
    ReleaseSRWLockExclusive(&mftLock_);
    return hr;
}

void HwEncoder::Shutdown() {
    if (feeder_) {
        InterlockedExchange(&feederStop_, 1);
        SetEvent(work_);
        WaitForSingleObject(feeder_, 5000);
        CloseHandle(feeder_);
        feeder_ = nullptr;
    }
    if (!mft_) return;
    InterlockedExchange(&stopEvents_, 1);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    ComPtr<IMFShutdown> sd;
    if (SUCCEEDED(mft_.As(&sd))) sd->Shutdown();         /* ends a pending event request */
    WaitForSingleObject(idle_, 2000);
    mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    AcquireSRWLockExclusive(&lock_);
    while (qCount_ > 0) { q_[qHead_]->Release(); q_[qHead_] = nullptr; qHead_ = (qHead_ + 1) % kQueue; qCount_--; }
    need_ = 0;
    ReleaseSRWLockExclusive(&lock_);
    gen_.Reset();
    mft_.Reset();
    if (act_) act_->ShutdownObject();
    act_.Reset();
}
