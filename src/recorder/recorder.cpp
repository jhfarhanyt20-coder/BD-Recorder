#include "recorder.h"
#include "../encoder/h264_util.h"
#include <avrt.h>
#include <evr.h>
#include <mferror.h>
#include <stdlib.h>

/* GPU scheduling priority of our work, -7 (lowest) .. 0. Measured on HD 4600 under a 100 % GPU load:
 * 0, -2 and -4 all cost the game the same ~7 % and none helped the recording, so it stays normal. */
static const INT kGpuPriority = 0;

static void RingAddRef(void *o) { static_cast<IUnknown *>(o)->AddRef(); }
static void RingRelease(void *o) { static_cast<IUnknown *>(o)->Release(); }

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

/* ================================================================ start / stop */

HRESULT Recorder::Start(const EngineOptions &o) {
    if (vthread_) return E_UNEXPECTED;
    opt_ = o;
    ZeroMemory(&st_, sizeof(st_));
    failed_ = sourceLost_ = 0;
    micMuted_ = o.micMuted;
    HRESULT hr;

    /* The device lives on the GPU that shows the picture (Desktop Duplication needs it). */
    int monitor = o.monitor;
    if (o.window) {
        HMONITOR hm = MonitorFromWindow(o.window, MONITOR_DEFAULTTOPRIMARY);
        int idx = FindMonitorIndex(hm);
        if (idx >= 0) monitor = idx;
    }
    hr = FindMonitor(monitor, &mon_);
    if (FAILED(hr)) { LogF("No monitor to capture (hr=0x%08lX)", (unsigned long)hr); return hr; }
    D3D_FEATURE_LEVEL fl;
    hr = D3D11CreateDevice(mon_.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                           D3D11_SDK_VERSION, &dev_, &fl, nullptr);
    if (FAILED(hr)) { LogF("D3D11 device failed: hr=0x%08lX", (unsigned long)hr); Cleanup(); return hr; }
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(dev_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    {   /* our GPU work (copy, scale, colour convert) waits behind the game's: the game is drawn first */
        ComPtr<IDXGIDevice> dx;
        if (SUCCEEDED(dev_.As(&dx))) {
            INT prio = kGpuPriority;
            WCHAR ev[8];   /* measuring only: BDREC_GPU_PRIORITY=-7..0 */
            if (GetEnvironmentVariableW(L"BDREC_GPU_PRIORITY", ev, 8)) prio = _wtoi(ev);
            HRESULT hp = dx->SetGPUThreadPriority(prio);
            LogF("GPU priority for recording work: %d (%s)", prio, SUCCEEDED(hp) ? "set" : "not supported");
        }
    }
    hr = MFCreateDXGIDeviceManager(&mgrToken_, &mgr_);
    if (SUCCEEDED(hr)) hr = mgr_->ResetDevice(dev_.Get(), mgrToken_);
    if (FAILED(hr)) { LogF("DXGI device manager failed: hr=0x%08lX", (unsigned long)hr); Cleanup(); return hr; }

    /* capture source and its size */
    int srcW = 0, srcH = 0;
    if (o.window) {
        hr = wgc_.Start(dev_.Get(), o.window, o.cursor);
        if (FAILED(hr)) { Cleanup(); return hr; }
        wgc_.Size(&srcW, &srcH);
        cap_ = &wgc_;
    } else {
        hr = dup_.Start(dev_.Get(), mon_.output.Get());
        if (FAILED(hr)) { LogF("Screen capture failed: hr=0x%08lX", (unsigned long)hr); Cleanup(); return hr; }
        srcW = dup_.Width();
        srcH = dup_.Height();
        cap_ = &dup_;
    }
    if (srcW < 64 || srcH < 64) { LogF("Capture source too small (%dx%d)", srcW, srcH); Cleanup(); return E_INVALIDARG; }

    int outW, outH;
    OutputSize(srcW, srcH, o.video.height, &outW, &outH);
    fps_ = o.video.fps;
    /* the pointer is drawn by us only for monitor capture; Windows draws it in window capture */
    hr = conv_.Init(dev_.Get(), srcW, srcH, outW, outH, fps_, 12, o.cursor && !o.window);   /* 12 NV12 images in flight: absorbs encoder slow-downs */
    if (FAILED(hr)) { LogF("GPU converter failed: hr=0x%08lX", (unsigned long)hr); Cleanup(); return hr; }

    /* encoder: the one chosen in settings, else the first hardware encoder of this GPU */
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
    hr = pick ? enc_.Init(pick, mgr_.Get(), ep, &Recorder::OnVideoPacket, this) : MF_E_TOPO_CODEC_NOT_FOUND;
    for (UINT32 i = 0; i < n; i++) list[i]->Release();
    CoTaskMemFree(list);
    if (FAILED(hr)) {
        LogF(pick ? "Encoder start failed: hr=0x%08lX" : "No hardware H.264 encoder on this GPU (hr=0x%08lX)", (unsigned long)hr);
        Cleanup();
        return hr;
    }

    /* audio: AAC, if any source is on */
    audioOn_ = o.sysAudio || o.mic;
    if (audioOn_) {
        hr = aac_.Init(&Recorder::OnAudioPacket, this);
        if (SUCCEEDED(hr)) hr = aac_.GetOutputType(&atype_);
        if (FAILED(hr)) { LogF("AAC encoder failed (hr=0x%08lX): recording without sound", (unsigned long)hr); audioOn_ = false; aac_.Shutdown(); atype_.Reset(); }
    }

    SetReplay(o.replaySeconds);
    st_.outW = conv_.OutW();
    st_.outH = conv_.OutH();
    st_.fps = fps_;
    st_.audio = audioOn_;
    LogF("Engine on: %s %dx%d -> %dx%d @ %d fps, %ls, %s %d, audio %s, replay %d s", o.window ? "window" : "monitor",
         srcW, srcH, st_.outW, st_.outH, fps_, st_.encoder,
         o.video.rc == RC_CBR ? "CBR kbps" : o.video.rc == RC_CQP ? "CQP" : "VBR kbps",
         o.video.rc == RC_CQP ? o.video.qp : o.video.bitrateKbps, audioOn_ ? "on" : "off", o.replaySeconds);

    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    QueryPerformanceFrequency(&qpcFreq_);
    QueryPerformanceCounter(&qpcStart_);
    latest_ = -1;
    gthread_ = CreateThread(nullptr, 0, &Recorder::GrabMain, this, 0, nullptr);
    vthread_ = CreateThread(nullptr, 0, &Recorder::VideoMain, this, 0, nullptr);
    if (audioOn_) athread_ = CreateThread(nullptr, 0, &Recorder::AudioMain, this, 0, nullptr);
    if (!vthread_ || !gthread_) { Stop(); return E_FAIL; }
    return S_OK;
}

HRESULT Recorder::Stop() {
    if (!vthread_ && !dev_) return S_OK;
    if (stop_) SetEvent(stop_);
    if (vthread_) { WaitForSingleObject(vthread_, INFINITE); CloseHandle(vthread_); vthread_ = nullptr; }
    if (gthread_) { WaitForSingleObject(gthread_, INFINITE); CloseHandle(gthread_); gthread_ = nullptr; }
    if (athread_) { WaitForSingleObject(athread_, INFINITE); CloseHandle(athread_); athread_ = nullptr; }
    HRESULT hr = enc_.Finish(5000);   /* last video packets still reach the file */
    StopFile();
    Cleanup();
    RecStats s;
    GetStats(&s);
    LogF("Engine off: %lld frames (%lld new, %lld repeated), %lld dropped, %lld late ticks, %lld unchanged ticks skipped",
         s.ticks, s.newFrames, s.repeats, s.dropped, s.late, s.skipped);
    LogF("Timing worst/slow(>8ms): clock wake %.1f ms/%lld, GPU convert %.1f ms/%lld, encoder hand-off %.1f ms/%lld",
         s.maxWakeMs, s.slowWake, s.maxConvMs, s.slowConv, s.maxSubmitMs, s.slowSubmit);
    return hr;
}

void Recorder::Cleanup() {
    enc_.Shutdown();
    aac_.Shutdown();
    if (latest_ >= 0) { conv_.Unref(latest_); latest_ = -1; }
    if (cap_) cap_->Stop();
    cap_ = nullptr;
    conv_.Shutdown();
    AcquireSRWLockExclusive(&route_);
    ring_.Clear();
    replayOn_ = false;
    while (preCount_ > 0) { pre_[preHead_]->Release(); pre_[preHead_] = nullptr; preHead_ = (preHead_ + 1) % kPre; preCount_--; }
    vtype_.Reset();
    atype_.Reset();
    ReleaseSRWLockExclusive(&route_);
    mgr_.Reset();
    dev_.Reset();
    mon_ = MonitorTarget();
    if (stop_) { CloseHandle(stop_); stop_ = nullptr; }
}

/* ================================================================ video thread */

/* The clock thread: one frame to the encoder per tick, never waits for the GPU. */
DWORD WINAPI Recorder::VideoMain(void *p) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<Recorder *>(p)->PaceLoop();
    CoUninitialize();
    return 0;
}

/* The capture thread: screen images -> GPU NV12. May be slowed by a busy GPU
 * without ever delaying the clock. */
DWORD WINAPI Recorder::GrabMain(void *p) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<Recorder *>(p)->CaptureLoop();
    CoUninitialize();
    return 0;
}

/* newest converted image (holds one reference) */
void Recorder::Publish(int slot) {
    AcquireSRWLockExclusive(&latestLock_);
    int old = latest_;
    latest_ = slot;
    latestFresh_ = true;
    ReleaseSRWLockExclusive(&latestLock_);
    if (old >= 0) conv_.Unref(old);
}

/* the newest image with an extra reference for the caller, or -1 */
int Recorder::TakeLatest(bool *fresh) {
    AcquireSRWLockExclusive(&latestLock_);
    int s = latest_;
    *fresh = latestFresh_;
    latestFresh_ = false;
    if (s >= 0) conv_.Ref(s);
    ReleaseSRWLockExclusive(&latestLock_);
    return s;
}

IMFSample *Recorder::MakeSample(int slot, LONGLONG time, LONGLONG dur) {
    ComPtr<IMFMediaBuffer> buf;
    ComPtr<IMFSample> s;
    ComPtr<IMFTrackedSample> tr;
    HRESULT hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), conv_.Tex(slot), 0, FALSE, &buf);
    if (SUCCEEDED(hr)) {
        ComPtr<IMF2DBuffer> b2;
        DWORD len = 0;
        if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->GetContiguousLength(&len))) buf->SetCurrentLength(len);
        hr = MFCreateVideoSampleFromSurface(nullptr, &s);
    }
    if (SUCCEEDED(hr)) {
        s->AddBuffer(buf.Get());
        s->SetSampleTime(time);
        s->SetSampleDuration(dur);
        hr = s.As(&tr);
    }
    if (SUCCEEDED(hr)) {
        conv_.Ref(slot);
        hr = tr->SetAllocator(&slotFree_, &tokens_[slot]);
        if (FAILED(hr)) conv_.Unref(slot);
    }
    if (FAILED(hr)) {
        static LONG logged = 0;
        if (InterlockedExchange(&logged, 1) == 0) LogF("Frame sample setup failed: hr=0x%08lX", (unsigned long)hr);
        return nullptr;
    }
    return s.Detach();
}

void Recorder::Measure(double *maxMs, LONG64 *slow, double ms) {
    AcquireSRWLockExclusive(&statLock_);
    if (ms > *maxMs) *maxMs = ms;
    if (ms > 8.0) (*slow)++;
    ReleaseSRWLockExclusive(&statLock_);
}

void Recorder::CaptureLoop() {
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Capture", &task);
    const LONGLONG freq = qpcFreq_.QuadPart;
    const LONGLONG minGap = freq / fps_ * 3 / 4;   /* a faster screen than the recording: do not convert every frame */
    LONGLONG lastConv = 0;
    bool capOk = true;
    ULONGLONG lastRetry = 0;
    const bool dupMode = cap_ == &dup_;
    /* Desktop Duplication must never wait inside AcquireNextFrame: it would hold the
     * shared D3D11 device lock and stall the hardware encoder. So it looks without
     * waiting, and sleeps half a frame on a precise timer in between. Window capture
     * waits on its own FrameArrived event, which holds no lock. */
    const UINT halfMs = (UINT)(500 / fps_) ? (UINT)(500 / fps_) : 1;
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    HANDLE waits[2] = { stop_, timer };

    while (WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
        if (!capOk) {
            if (sourceLost_ || GetTickCount64() - lastRetry < 250) { WaitForSingleObject(stop_, 50); continue; }
            lastRetry = GetTickCount64();
            if (SUCCEEDED(cap_->Restart())) { capOk = true; LogF("Capture back"); }
            continue;
        }
        ID3D11Texture2D *tex = nullptr;
        int w = 0, h = 0;
        HRESULT hr = cap_->Next(&tex, &w, &h, dupMode ? 0 : 50);
        bool ptrMoved = false;
        if (dupMode && conv_.CursorActive()) {
            BYTE *shape;
            int sw, sh;
            if (dup_.TakePointerShape(&shape, &sw, &sh)) conv_.SetPointerShape(shape, sw, sh);
            ptrMoved = dup_.PointerChanged();
            conv_.SetPointer(dup_.PointerVisible(), dup_.PointerPos());
        }
        if (hr == S_OK || (hr == S_FALSE && ptrMoved)) {
            LARGE_INTEGER now, t1;
            QueryPerformanceCounter(&now);
            LONGLONG wait = lastConv + minGap - now.QuadPart;
            if (wait > 0) WaitForSingleObject(stop_, (DWORD)(wait * 1000 / freq) + 1);
            QueryPerformanceCounter(&now);
            int s = hr == S_OK ? conv_.Convert(tex, w, h) : conv_.Recompose();
            QueryPerformanceCounter(&t1);
            double convMs = (double)(t1.QuadPart - now.QuadPart) * 1000.0 / freq;
            Measure(&st_.maxConvMs, &st_.slowConv, convMs);
            if (convMs > 100) LogF("GPU convert took %.0f ms (the GPU was busy)", convMs);
            if (tex) { tex->Release(); cap_->Done(); }
            lastConv = t1.QuadPart;
            if (s >= 0) Publish(s);
            else {
                AcquireSRWLockExclusive(&statLock_);
                st_.dropped++;   /* every GPU slot still in the encoder: this image is skipped */
                ReleaseSRWLockExclusive(&statLock_);
            }
        } else if (hr == S_FALSE && dupMode) {
            LARGE_INTEGER rel;
            rel.QuadPart = -(LONGLONG)halfMs * 10000;
            SetWaitableTimer(timer, &rel, 0, nullptr, nullptr, FALSE);
            WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        } else if (FAILED(hr)) {
            if (cap_->Ended()) {
                if (!sourceLost_) LogF("The captured window was closed");
                InterlockedExchange(&sourceLost_, 1);
            } else LogF("Capture lost (hr=0x%08lX), retrying", (unsigned long)hr);
            cap_->Stop();
            capOk = false;
        }
    }
    if (cap_) cap_->Done();
    if (timer) CloseHandle(timer);
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

void Recorder::PaceLoop() {
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Capture", &task);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);   /* Windows before 10 1803 */
    const LONGLONG fps = fps_, freq = qpcFreq_.QuadPart, start = qpcStart_.QuadPart;
    LONGLONG i = 0, fullSince = -1, stallLog = 0, stallAt = 0;
    HANDLE waits[2] = { stop_, timer };

    for (;;) {
        LONGLONG due = start + i * freq / fps;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (due > now.QuadPart) {
            LARGE_INTEGER rel;
            rel.QuadPart = -((due - now.QuadPart) * 10000000 / freq);
            if (rel.QuadPart == 0) rel.QuadPart = -1;
            SetWaitableTimer(timer, &rel, 0, nullptr, nullptr, FALSE);
            if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) break;
            QueryPerformanceCounter(&now);
            Measure(&st_.maxWakeMs, &st_.slowWake, (double)(now.QuadPart - due) * 1000.0 / freq);
        } else if (WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0) break;

        bool fresh = false;
        int s = TakeLatest(&fresh);
        if (s < 0) { i++; continue; }   /* nothing captured yet */
        /* Woke late (the PC stalled): send the missed ticks too, with the same image,
         * so the file keeps a steady 60 FPS clock with no time gaps. */
        LONGLONG shouldBe = (now.QuadPart - start) * fps / freq;
        if (shouldBe - i > 8)
            LogF("Clock thread was held up %lld ms at %.1f s (the PC or GPU stalled)", (shouldBe - i) * 1000 / fps, i / (double)fps);
        int sends = 1;
        if (shouldBe > i) sends += (int)(shouldBe - i > 8 ? 8 : shouldBe - i);
        if (shouldBe - i > 8) i = shouldBe - 8;   /* a very long stall: keep only the last few */
        /* Encoder behind (GPU busy): spend it only on new images. A tick with an unchanged
         * screen is left out; players simply keep showing the last frame (same picture,
         * same timing), and the encoder catches up sooner. */
        if (!fresh && enc_.QueueDepth() >= 8) {
            AcquireSRWLockExclusive(&statLock_);
            st_.skipped += sends;
            ReleaseSRWLockExclusive(&statLock_);
            i += sends;
            conv_.Unref(s);
            continue;
        }
        for (int k = 0; k < sends; k++) {
            LONGLONG t = i * 10000000 / fps, d = (i + 1) * 10000000 / fps - t;
            LARGE_INTEGER s0, s1;
            QueryPerformanceCounter(&s0);
            IMFSample *smp = MakeSample(s, t, d);
            bool sent = smp && enc_.Submit(smp);
            if (smp) smp->Release();
            QueryPerformanceCounter(&s1);
            Measure(&st_.maxSubmitMs, &st_.slowSubmit, (double)(s1.QuadPart - s0.QuadPart) * 1000.0 / freq);
            int q = enc_.QueueDepth();
            AcquireSRWLockExclusive(&statLock_);
            if (sent) { st_.ticks++; if (fresh && k == 0) st_.newFrames++; else st_.repeats++; }
            else st_.dropped++;
            if (!sent && fullSince < 0) fullSince = i;
            if (sent && fullSince >= 0) {
                LONGLONG ms = (i - fullSince) * 1000 / fps;
                if (ms >= 100) stallLog = ms, stallAt = fullSince;
                fullSince = -1;
            }
            if (k > 0) st_.late++;
            st_.queue = q;
            if (q > st_.maxQueue) st_.maxQueue = q;
            ReleaseSRWLockExclusive(&statLock_);
            if (stallLog) {
                LogF("Encoder could not keep up for %lld ms at %.1f s (GPU busy: queue full, frames lost)", stallLog, stallAt / (double)fps);
                stallLog = 0;
            }
            i++;
        }
        conv_.Unref(s);
        if (enc_.Failed()) { InterlockedExchange(&failed_, 1); break; }
    }
    if (timer) CloseHandle(timer);
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

/* ================================================================ audio thread */

DWORD WINAPI Recorder::AudioMain(void *p) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<Recorder *>(p)->AudioLoop();
    CoUninitialize();
    return 0;
}

void Recorder::AudioLoop() {
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &task);
    const LONGLONG freq = qpcFreq_.QuadPart, start = qpcStart_.QuadPart;
    /* timeline zero in the 100 ns QPC units WASAPI stamps its packets with */
    const LONGLONG start100 = (start / freq) * 10000000 + (start % freq) * 10000000 / freq;
    AudioSource *sys = opt_.sysAudio ? new AudioSource() : nullptr;
    AudioSource *mic = opt_.mic ? new AudioSource() : nullptr;
    if (sys && FAILED(sys->Start(true, nullptr, start100))) LogF("System sound capture not available right now");
    else if (sys) LogF("PC sound: %s", sys->ExcludesSelf() ? "everything except BD Recorder's own sounds" : "everything (BD Recorder's sounds included)");
    if (mic && FAILED(mic->Start(false, opt_.micDevice, start100))) LogF("Microphone not available right now");

    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    LARGE_INTEGER due;
    due.QuadPart = -100000;   /* 10 ms */
    SetWaitableTimer(timer, &due, 10, nullptr, nullptr, FALSE);
    HANDLE waits[2] = { stop_, timer };

    const int kDelay = kAudioRate * 80 / 1000;   /* mix 80 ms behind "now": every device has delivered by then */
    const int kMax = 4800;
    static float mix[kMax * 2], tmp[kMax * 2], mono[kMax];
    static VoiceFx voice;
    const bool clean = mic && opt_.micClean;
    if (clean) voice.Init(kAudioRate, opt_.micNoise);
    static short pcm[kMax * 2];
    const float sysGain = opt_.sysVolume / 100.0f, micGain = opt_.micVolume / 100.0f;
    LONGLONG produced = 0;
    ULONGLONG lastRetry = GetTickCount64();

    for (;;) {
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, 50);
        if (w == WAIT_OBJECT_0) break;
        if (sys && !sys->Poll() && GetTickCount64() - lastRetry > 2000) { lastRetry = GetTickCount64(); sys->Start(true, nullptr, start100); }
        if (mic && !mic->Poll() && GetTickCount64() - lastRetry > 2000) { lastRetry = GetTickCount64(); mic->Start(false, opt_.micDevice, start100); }
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        LONGLONG target = (now.QuadPart - start) * kAudioRate / freq - kDelay;
        while (target - produced > 0) {
            int n = (int)(target - produced > kMax ? kMax : target - produced);
            for (int k = 0; k < n * 2; k++) mix[k] = 0;
            AudioSource *src[2] = { sys, mic };
            float gain[2] = { sysGain, micMuted_ ? 0.0f : micGain };
            for (int j = 0; j < 2; j++) {
                if (!src[j]) continue;
                if (j == 1 && clean) {
                    /* the voice chain delays by kLatency: read that much ahead so the voice stays in sync */
                    src[j]->Read(tmp, produced + VoiceFx::kLatency, n);
                    for (int k = 0; k < n; k++) mono[k] = 0.5f * (tmp[k * 2] + tmp[k * 2 + 1]);
                    voice.Process(mono, n);
                    for (int k = 0; k < n; k++) { mix[k * 2] += mono[k] * gain[j]; mix[k * 2 + 1] += mono[k] * gain[j]; }
                    continue;
                }
                src[j]->Read(tmp, produced, n);
                for (int k = 0; k < n * 2; k++) mix[k] += tmp[k] * gain[j];
            }
            for (int k = 0; k < n * 2; k++) {
                float v = mix[k];
                v = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
                pcm[k] = (short)(v * 32767.0f);
            }
            aac_.Encode(pcm, n, produced * 10000000 / kAudioRate);
            produced += n;
        }
    }
    aac_.Flush();
    delete sys;
    delete mic;
    if (timer) CloseHandle(timer);
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

/* ================================================================ packets */

void Recorder::OnVideoPacket(void *ctx, IMFSample *s) { static_cast<Recorder *>(ctx)->Route(true, s); }
void Recorder::OnAudioPacket(void *ctx, IMFSample *s) { static_cast<Recorder *>(ctx)->Route(false, s); }

void Recorder::WriteLocked(bool video, IMFSample *s, LONGLONG t) {
    IMFSample *c = CloneSample(s, t - fileBase_);
    if (!c) return;
    HRESULT hr = file_->Write(video, c);
    c->Release();
    if (FAILED(hr)) LogF("MP4 write failed: hr=0x%08lX", (unsigned long)hr);
    DWORD n = 0;
    s->GetTotalLength(&n);
    fileBytes_ += n;
    if (video && t > fileLast_) fileLast_ = t;
}

bool Recorder::OpenFileLocked(LONGLONG base) {
    Mp4Writer *w = new Mp4Writer();
    if (FAILED(w->Open(filePath_, vtype_.Get(), atype_.Get()))) {
        delete w;
        filePending_ = false;
        InterlockedExchange(&failed_, 1);
        return false;
    }
    file_ = w;
    filePending_ = false;
    fileBase_ = fileLast_ = base;
    fileBytes_ = 0;
    /* audio that arrived just before the first keyframe was encoded */
    for (int i = 0; i < preCount_; i++) {
        int k = (preHead_ + i) % kPre;
        if (preT_[k] >= base) WriteLocked(false, pre_[k], preT_[k]);
    }
    return true;
}

void Recorder::Route(bool video, IMFSample *s) {
    LONGLONG t = 0;
    s->GetSampleTime(&t);
    DWORD bytes = 0;
    s->GetTotalLength(&bytes);
    bool key = video && MFGetAttributeUINT32(s, MFSampleExtension_CleanPoint, FALSE);
    if (video) {
        AcquireSRWLockExclusive(&statLock_);
        st_.packets++;
        st_.bytes += bytes;
        ReleaseSRWLockExclusive(&statLock_);
    }

    AcquireSRWLockExclusive(&route_);
    if (video && !vtype_ && key) {
        /* the H.264 type with SPS/PPS, needed to start any MP4 */
        ComPtr<IMFMediaType> cur, t2;
        if (SUCCEEDED(enc_.GetOutputType(&cur)) && SUCCEEDED(MFCreateMediaType(&t2)) && SUCCEEDED(cur->CopyAllItems(t2.Get()))) {
            UINT32 seqLen = 0;
            if (FAILED(t2->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &seqLen)) || seqLen == 0) {
                ComPtr<IMFMediaBuffer> b;
                BYTE *p = nullptr;
                DWORD n = 0;
                if (SUCCEEDED(s->ConvertToContiguousBuffer(&b)) && SUCCEEDED(b->Lock(&p, nullptr, &n))) {
                    uint8_t seq[512];
                    size_t sl = ExtractSpsPps(p, n, seq, sizeof(seq));
                    b->Unlock();
                    if (sl) t2->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seq, (UINT32)sl);
                }
            }
            vtype_ = t2;
        }
    }
    if (video && !vtype_) { ReleaseSRWLockExclusive(&route_); return; }   /* nothing usable before the first keyframe */

    if (replayOn_) {
        RingEntry e = { s, t, video, key, bytes };
        ring_.Push(e);
    }
    if (!video) {
        if (preCount_ == kPre) { pre_[preHead_]->Release(); pre_[preHead_] = nullptr; preHead_ = (preHead_ + 1) % kPre; preCount_--; }
        int k = (preHead_ + preCount_) % kPre;
        s->AddRef();
        pre_[k] = s;
        preT_[k] = t;
        preCount_++;
    }
    if (filePending_ && key) OpenFileLocked(t);
    else if (file_ && t >= fileBase_) WriteLocked(video, s, t);
    ReleaseSRWLockExclusive(&route_);
}

/* ================================================================ file / replay */

HRESULT Recorder::StartFile(const WCHAR *path) {
    if (!vthread_) return E_UNEXPECTED;
    AcquireSRWLockExclusive(&route_);
    if (file_ || filePending_) { ReleaseSRWLockExclusive(&route_); return E_UNEXPECTED; }
    wcsncpy_s(filePath_, path, _TRUNCATE);
    filePending_ = true;
    fileBytes_ = 0;
    ReleaseSRWLockExclusive(&route_);
    enc_.ForceKeyframe();
    LogF("Recording to %ls", path);
    return S_OK;
}

HRESULT Recorder::StopFile() {
    AcquireSRWLockExclusive(&route_);
    filePending_ = false;
    Mp4Writer *w = file_;
    file_ = nullptr;
    double secs = (fileLast_ - fileBase_) / 1e7;
    LONG64 bytes = fileBytes_;
    ReleaseSRWLockExclusive(&route_);
    if (!w) return S_FALSE;
    HRESULT hr = w->Close();
    delete w;
    LogF("Saved %.1f s, %.1f MB", secs, bytes / 1048576.0);
    return hr;
}

bool Recorder::FileActive() {
    AcquireSRWLockShared(&route_);
    bool a = file_ || filePending_;
    ReleaseSRWLockShared(&route_);
    return a;
}

void Recorder::SetReplay(int seconds) {
    AcquireSRWLockExclusive(&route_);
    if (seconds <= 0) {
        ring_.Clear();
        replayOn_ = false;
    } else {
        int need = ReplayCapacity(opt_.video.fps, seconds, opt_.video.keyframeSec);
        if (need > ringCap_) {
            if (ring_.Init(need, RingAddRef, RingRelease)) ringCap_ = need;
        }
        ring_.SetSeconds(seconds);
        replayOn_ = ringCap_ > 0;
    }
    ReleaseSRWLockExclusive(&route_);
}

HRESULT Recorder::SaveReplay(const WCHAR *path) {
    AcquireSRWLockExclusive(&route_);
    if (!replayOn_ || !vtype_) { ReleaseSRWLockExclusive(&route_); return E_PENDING; }
    int cap = ring_.Count();
    RingEntry *e = (RingEntry *)malloc(sizeof(RingEntry) * (cap ? cap : 1));
    int n = e ? ring_.Snapshot(e, cap) : 0;
    ComPtr<IMFMediaType> vt = vtype_, at = atype_;
    ReleaseSRWLockExclusive(&route_);
    if (n == 0) { free(e); return E_PENDING; }

    Mp4Writer w;
    HRESULT hr = w.Open(path, vt.Get(), at.Get());
    LONGLONG base = e[0].time;
    for (int i = 0; i < n; i++) {
        IMFSample *s = static_cast<IMFSample *>(e[i].obj);
        if (SUCCEEDED(hr)) {
            IMFSample *c = CloneSample(s, e[i].time - base);
            if (c) { w.Write(e[i].video, c); c->Release(); }
        }
        s->Release();
    }
    free(e);
    if (SUCCEEDED(hr)) hr = w.Close();
    LogF("Replay saved (%d packets) to %ls: hr=0x%08lX", n, path, (unsigned long)hr);
    return hr;
}

void Recorder::GetStats(RecStats *s) {
    AcquireSRWLockShared(&statLock_);
    *s = st_;
    ReleaseSRWLockShared(&statLock_);
    AcquireSRWLockShared(&route_);
    s->recording = file_ || filePending_;
    s->recSeconds = file_ ? (fileLast_ - fileBase_) / 1e7 : 0;
    s->fileBytes = fileBytes_;
    s->replaySeconds = replayOn_ ? ring_.Seconds() : 0;
    s->replayBytes = replayOn_ ? ring_.Bytes() : 0;
    ReleaseSRWLockShared(&route_);
    s->sourceLost = sourceLost_ != 0;
}
