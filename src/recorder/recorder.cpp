#include "recorder.h"
#include "../encoder/h264_util.h"
#include <avrt.h>
#include <evr.h>
#include <mferror.h>

Recorder::Recorder() {
    slotFree_.rec = this;
    for (int i = 0; i < GpuConvert::kMaxSlots; i++) tokens_[i].slot = i;
}

Recorder::~Recorder() { Stop(); }

STDMETHODIMP Recorder::SlotFree::QueryInterface(REFIID riid, void **pp) {
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFAsyncCallback)) { *pp = static_cast<IMFAsyncCallback *>(this); return S_OK; }
    *pp = nullptr;
    return E_NOINTERFACE;
}

STDMETHODIMP Recorder::SlotFree::Invoke(IMFAsyncResult *res) {
    IUnknown *state = nullptr;
    if (SUCCEEDED(res->GetState(&state)) && state) {
        rec->conv_.Unref(static_cast<SlotToken *>(state)->slot);
        state->Release();
    }
    IUnknown *obj = nullptr;   /* the sample itself: dropping this last reference deletes it */
    if (SUCCEEDED(res->GetObject(&obj)) && obj) obj->Release();
    return S_OK;
}

HRESULT Recorder::Start(const RecordOptions &o) {
    if (thread_) return E_UNEXPECTED;
    opt_ = o;
    ZeroMemory(&st_, sizeof(st_));
    failed_ = writerFailed_ = 0;

    HRESULT hr = FindMonitor(o.monitor, &mon_);
    if (FAILED(hr)) { LogF("No monitor to capture (hr=0x%08lX)", (unsigned long)hr); return hr; }

    /* The device lives on the GPU that owns the monitor: Desktop Duplication needs that. */
    D3D_FEATURE_LEVEL fl;
    hr = D3D11CreateDevice(mon_.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                           D3D11_SDK_VERSION, &dev_, &fl, nullptr);
    if (FAILED(hr)) { LogF("D3D11 device failed: hr=0x%08lX", (unsigned long)hr); Cleanup(); return hr; }
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(dev_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    hr = MFCreateDXGIDeviceManager(&mgrToken_, &mgr_);
    if (SUCCEEDED(hr)) hr = mgr_->ResetDevice(dev_.Get(), mgrToken_);
    if (FAILED(hr)) { LogF("DXGI device manager failed: hr=0x%08lX", (unsigned long)hr); Cleanup(); return hr; }

    hr = cap_.Start(dev_.Get(), mon_.output.Get());
    if (FAILED(hr)) { LogF("Desktop Duplication failed: hr=0x%08lX", (unsigned long)hr); Cleanup(); return hr; }

    int outW, outH;
    OutputSize(cap_.Width(), cap_.Height(), o.video.height, &outW, &outH);
    fps_ = o.video.fps;
    hr = conv_.Init(dev_.Get(), cap_.Width(), cap_.Height(), outW, outH, fps_, 6);
    if (FAILED(hr)) { LogF("GPU converter failed: hr=0x%08lX", (unsigned long)hr); Cleanup(); return hr; }

    /* encoder: the one named in settings, else the first hardware encoder of this GPU */
    IMFActivate **list = nullptr;
    UINT32 n = 0;
    FindH264Encoders(mon_.adapterDesc.AdapterLuid, true, &list, &n);
    IMFActivate *pick = nullptr;
    WCHAR name[128];
    for (UINT32 i = 0; i < n && !pick; i++) {
        EncoderName(list[i], name, 128);
        if (_wcsicmp(o.encoder, L"auto") == 0 || _wcsicmp(o.encoder, name) == 0) pick = list[i];
    }
    if (!pick && n > 0) { pick = list[0]; LogF("Encoder \"%ls\" not found, using the first hardware encoder", o.encoder); }
    if (pick) EncoderName(pick, st_.encoder, 128);
    EncoderParams ep = { conv_.OutW(), conv_.OutH(), fps_, o.video.rc, o.video.bitrateKbps, o.video.qp,
                         o.video.keyframeSec, o.video.qualityVsSpeed };
    hr = pick ? enc_.Init(pick, mgr_.Get(), ep, &Recorder::OnPacket, this) : MF_E_TOPO_CODEC_NOT_FOUND;
    for (UINT32 i = 0; i < n; i++) list[i]->Release();
    CoTaskMemFree(list);
    if (FAILED(hr)) {
        LogF(pick ? "Encoder start failed: hr=0x%08lX" : "No hardware H.264 encoder on this GPU (hr=0x%08lX)", (unsigned long)hr);
        Cleanup();
        return hr;
    }

    st_.outW = conv_.OutW();
    st_.outH = conv_.OutH();
    st_.fps = fps_;
    LogF("Recording %dx%d -> %dx%d @ %d fps, %ls, %s %d kbps, to %ls", cap_.Width(), cap_.Height(), st_.outW, st_.outH,
         fps_, st_.encoder, o.video.rc == RC_CBR ? "CBR" : o.video.rc == RC_CQP ? "CQP" : "VBR",
         o.video.rc == RC_CQP ? o.video.qp : o.video.bitrateKbps, o.path);

    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = CreateThread(nullptr, 0, &Recorder::ThreadMain, this, 0, nullptr);
    if (!thread_) { Cleanup(); return HRESULT_FROM_WIN32(GetLastError()); }
    return S_OK;
}

DWORD WINAPI Recorder::ThreadMain(void *p) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<Recorder *>(p)->CaptureLoop();
    CoUninitialize();
    return 0;
}

IMFSample *Recorder::MakeSample(int slot, LONGLONG time, LONGLONG dur) {
    static LONG logged = 0;
    ComPtr<IMFMediaBuffer> buf;
    ComPtr<IMFSample> s;
    ComPtr<IMFTrackedSample> tr;
    const char *step = "MFCreateDXGISurfaceBuffer";
    HRESULT hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), conv_.Tex(slot), 0, FALSE, &buf);
    if (SUCCEEDED(hr)) {
        ComPtr<IMF2DBuffer> b2;
        DWORD len = 0;
        if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->GetContiguousLength(&len))) buf->SetCurrentLength(len);
        step = "MFCreateVideoSampleFromSurface";
        hr = MFCreateVideoSampleFromSurface(nullptr, &s);
    }
    if (SUCCEEDED(hr)) {
        s->AddBuffer(buf.Get());
        s->SetSampleTime(time);
        s->SetSampleDuration(dur);
        step = "IMFTrackedSample";
        hr = s.As(&tr);
    }
    if (SUCCEEDED(hr)) {
        conv_.Ref(slot);
        step = "SetAllocator";
        hr = tr->SetAllocator(&slotFree_, &tokens_[slot]);
        if (FAILED(hr)) conv_.Unref(slot);
    }
    if (FAILED(hr)) {
        if (InterlockedExchange(&logged, 1) == 0) LogF("Sample setup failed at %s: hr=0x%08lX", step, (unsigned long)hr);
        return nullptr;
    }
    return s.Detach();
}

void Recorder::CaptureLoop() {
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Capture", &task);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);   /* Windows before 10 1803 */

    LARGE_INTEGER freq, start, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    const LONGLONG fps = fps_;
    LONGLONG i = 0;
    int last = -1;
    bool capOk = true;
    ULONGLONG lastRetry = 0;
    HANDLE waits[2] = { stop_, timer };

    for (;;) {
        LONGLONG due = start.QuadPart + i * freq.QuadPart / fps;
        QueryPerformanceCounter(&now);
        if (due > now.QuadPart) {
            LARGE_INTEGER rel;
            rel.QuadPart = -((due - now.QuadPart) * 10000000 / freq.QuadPart);
            if (rel.QuadPart == 0) rel.QuadPart = -1;
            SetWaitableTimer(timer, &rel, 0, nullptr, nullptr, FALSE);
            if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) break;
        } else {
            if (WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0) break;
            LONGLONG behind = (now.QuadPart - due) * fps / freq.QuadPart;
            if (behind >= 2) {   /* woke far too late (system stall): skip, don't burst */
                AcquireSRWLockExclusive(&statLock_);
                st_.late += behind;
                ReleaseSRWLockExclusive(&statLock_);
                i += behind;
            }
        }

        bool fresh = false, drop = false;
        if (capOk) {
            ID3D11Texture2D *tex = nullptr;
            HRESULT hr = cap_.Next(&tex);
            if (hr == S_OK) {
                int s = conv_.Convert(tex);
                tex->Release();
                cap_.Done();
                if (s >= 0) { if (last >= 0) conv_.Unref(last); last = s; fresh = true; }
                else drop = true;
            } else if (FAILED(hr)) {
                LogF("Capture lost (hr=0x%08lX), retrying", (unsigned long)hr);
                cap_.Stop();
                capOk = false;
            }
        } else if (GetTickCount64() - lastRetry > 250) {
            lastRetry = GetTickCount64();
            if (SUCCEEDED(cap_.Start(dev_.Get(), mon_.output.Get()))) {
                capOk = true;
                LogF("Capture back: %dx%d", cap_.Width(), cap_.Height());
                conv_.SetInput(cap_.Width(), cap_.Height());
            }
        }

        if (last >= 0) {
            LONGLONG t = i * 10000000 / fps, d = (i + 1) * 10000000 / fps - t;
            IMFSample *smp = MakeSample(last, t, d);
            bool sent = smp && enc_.Submit(smp);
            if (smp) smp->Release();
            int q = enc_.QueueDepth();
            AcquireSRWLockExclusive(&statLock_);
            if (sent) { st_.ticks++; if (fresh) st_.newFrames++; else st_.repeats++; }
            if (!sent || drop) st_.dropped++;
            st_.queue = q;
            if (q > st_.maxQueue) st_.maxQueue = q;
            ReleaseSRWLockExclusive(&statLock_);
        }
        if (enc_.Failed() || writerFailed_) { InterlockedExchange(&failed_, 1); break; }
        i++;
    }
    if (last >= 0) conv_.Unref(last);
    cap_.Stop();
    if (timer) CloseHandle(timer);
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

void Recorder::OnPacket(void *ctx, IMFSample *s) { static_cast<Recorder *>(ctx)->HandlePacket(s); }

void Recorder::HandlePacket(IMFSample *s) {
    DWORD total = 0;
    s->GetTotalLength(&total);
    AcquireSRWLockExclusive(&statLock_);
    st_.packets++;
    st_.bytes += total;
    ReleaseSRWLockExclusive(&statLock_);
    if (writerFailed_) return;

    if (!mp4_.IsOpen()) {
        if (!MFGetAttributeUINT32(s, MFSampleExtension_CleanPoint, FALSE)) return;   /* start on a keyframe */
        ComPtr<IMFMediaType> t;
        if (FAILED(enc_.GetOutputType(&t))) { InterlockedExchange(&writerFailed_, 1); return; }
        UINT32 seqLen = 0;
        if (FAILED(t->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &seqLen)) || seqLen == 0) {
            /* encoder did not put SPS/PPS on the type: take them from the keyframe */
            ComPtr<IMFMediaBuffer> b;
            BYTE *p = nullptr;
            DWORD n = 0;
            if (SUCCEEDED(s->ConvertToContiguousBuffer(&b)) && SUCCEEDED(b->Lock(&p, nullptr, &n))) {
                uint8_t seq[512];
                size_t sl = ExtractSpsPps(p, n, seq, sizeof(seq));
                b->Unlock();
                if (sl) t->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seq, (UINT32)sl);
            }
        }
        if (FAILED(mp4_.Open(opt_.path, t.Get()))) { InterlockedExchange(&writerFailed_, 1); return; }
    }
    HRESULT hr = mp4_.WriteVideo(s);
    if (FAILED(hr)) { LogF("MP4 write failed: hr=0x%08lX", (unsigned long)hr); InterlockedExchange(&writerFailed_, 1); }
}

void Recorder::GetStats(RecStats *s) {
    AcquireSRWLockShared(&statLock_);
    *s = st_;
    ReleaseSRWLockShared(&statLock_);
}

HRESULT Recorder::Stop() {
    if (!thread_ && !dev_) return S_OK;
    if (stop_) SetEvent(stop_);
    if (thread_) { WaitForSingleObject(thread_, INFINITE); CloseHandle(thread_); thread_ = nullptr; }
    HRESULT hr = enc_.Finish(5000);
    HRESULT hw = mp4_.Close();
    Cleanup();
    RecStats s;
    GetStats(&s);
    LogF("Stopped: %lld frames (%lld new, %lld repeated), %lld dropped, %lld late ticks, %.1f MB",
         s.ticks, s.newFrames, s.repeats, s.dropped, s.late, s.bytes / 1048576.0);
    return FAILED(hr) ? hr : hw;
}

void Recorder::Cleanup() {
    enc_.Shutdown();
    cap_.Stop();
    conv_.Shutdown();
    if (mgr_) mgr_.Reset();
    dev_.Reset();
    mon_ = MonitorTarget();
    if (stop_) { CloseHandle(stop_); stop_ = nullptr; }
}
