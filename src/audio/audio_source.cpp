#include "audio_source.h"
#include <ksmedia.h>
#include <functiondiscoverykeys_devpkey.h>
#include <audioclientactivationparams.h>
#include <string.h>

/* Completion handler for ActivateAudioInterfaceAsync (Windows requires it to be agile). */
class ActivateWait : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~ActivateWait() { if (done) CloseHandle(done); }
    STDMETHODIMP QueryInterface(REFIID riid, void **pp) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *pp = static_cast<IActivateAudioInterfaceCompletionHandler *>(this);
        else if (riid == __uuidof(IAgileObject)) *pp = static_cast<IAgileObject *>(this);
        else { *pp = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&refs_);
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation *) override { SetEvent(done); return S_OK; }

private:
    volatile LONG refs_ = 1;
};

/* "Every sound on the PC except BD Recorder's own" (Windows 10 2004+): BD Recorder's
 * start / stop / save sounds stay out of the video. */
static HRESULT ActivateProcessLoopback(IAudioClient **out) {
    AUDIOCLIENT_ACTIVATION_PARAMS ap = {};
    ap.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    ap.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
    ap.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof(ap);
    pv.blob.pBlobData = (BYTE *)&ap;
    ActivateWait *w = new ActivateWait();
    ComPtr<IActivateAudioInterfaceAsyncOperation> op;
    HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, w, &op);
    if (SUCCEEDED(hr)) {
        if (WaitForSingleObject(w->done, 3000) != WAIT_OBJECT_0) hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        else {
            HRESULT ar = E_FAIL;
            ComPtr<IUnknown> unk;
            hr = op->GetActivateResult(&ar, &unk);
            if (SUCCEEDED(hr)) hr = ar;
            if (SUCCEEDED(hr)) hr = unk ? unk->QueryInterface(IID_PPV_ARGS(out)) : E_FAIL;
        }
    }
    w->Release();
    return hr;
}

static void WantFormat(WAVEFORMATEXTENSIBLE *want) {
    ZeroMemory(want, sizeof(*want));
    want->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    want->Format.nChannels = 2;
    want->Format.nSamplesPerSec = kAudioRate;
    want->Format.wBitsPerSample = 32;
    want->Format.nBlockAlign = 8;
    want->Format.nAvgBytesPerSec = kAudioRate * 8;
    want->Format.cbSize = sizeof(*want) - sizeof(WAVEFORMATEX);
    want->Samples.wValidBitsPerSample = 32;
    want->dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    want->SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
}

HRESULT AudioSource::Start(bool loopback, const WCHAR *deviceId, LONGLONG start100ns) {
    Stop();
    start100_ = start100ns;
    const REFERENCE_TIME buf = 2000000;   /* 200 ms device buffer */
    WAVEFORMATEXTENSIBLE want;
    WantFormat(&want);
    if (loopback && !(deviceId && *deviceId)) {
        HRESULT hp = ActivateProcessLoopback(&client_);
        if (SUCCEEDED(hp)) {
            if (!event_) event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            hp = client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                     AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                         AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                     buf, 0, &want.Format, nullptr);
            if (SUCCEEDED(hp)) hp = client_->SetEventHandle(event_);   /* required by the API; we still read on our own clock */
            if (SUCCEEDED(hp)) hp = client_->GetService(IID_PPV_ARGS(&capture_));
            if (SUCCEEDED(hp)) hp = client_->Start();
            if (SUCCEEDED(hp)) {
                convert_ = false;
                writePos_ = -1;
                excludesSelf_ = true;
                return S_OK;
            }
        }
        static LONG once = 0;
        if (InterlockedExchange(&once, 1) == 0)
            LogF("PC sound: recording BD Recorder's own sounds too (needs Windows 10 2004+; hr=0x%08lX)", (unsigned long)hp);
        capture_.Reset();
        client_.Reset();
    }
    excludesSelf_ = false;
    ComPtr<IMMDeviceEnumerator> en;
    HR_RET(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)));
    ComPtr<IMMDevice> dev;
    HRESULT hr = (deviceId && *deviceId) ? en->GetDevice(deviceId, &dev) : E_FAIL;
    if (FAILED(hr)) hr = en->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, &dev);
    if (FAILED(hr)) return hr;
    HR_RET(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client_));

    /* ask for float stereo 48 kHz and let Windows convert */
    DWORD flags = (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
    hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                             flags | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, buf, 0,
                             &want.Format, nullptr);
    convert_ = false;
    if (FAILED(hr)) {
        /* fall back to the device's own format and convert ourselves */
        client_.Reset();
        HR_RET(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client_));
        WAVEFORMATEX *mix = nullptr;
        HR_RET(client_->GetMixFormat(&mix));
        srcRate_ = (int)mix->nSamplesPerSec;
        srcCh_ = mix->nChannels;
        srcBits_ = mix->wBitsPerSample;
        srcFloat_ = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                    (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                     ((WAVEFORMATEXTENSIBLE *)mix)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, buf, 0, mix, nullptr);
        CoTaskMemFree(mix);
        if (FAILED(hr)) { client_.Reset(); return hr; }
        convert_ = true;
        resamplePos_ = 0;
    }
    HR_RET(client_->GetService(IID_PPV_ARGS(&capture_)));
    HR_RET(client_->Start());
    writePos_ = -1;
    return S_OK;
}

void AudioSource::Stop() {
    if (client_) client_->Stop();
    capture_.Reset();
    client_.Reset();
}

AudioSource::~AudioSource() {
    Stop();
    if (event_) CloseHandle(event_);
}

void AudioSource::Put(const float *s, int frames) {
    for (int i = 0; i < frames; i++) {
        int w = (int)(((writePos_ % kRing) + kRing) % kRing);
        ring_[w * 2] = s[i * 2];
        ring_[w * 2 + 1] = s[i * 2 + 1];
        writePos_++;
    }
}

static float SampleAt(const BYTE *p, int bits, bool isFloat) {
    if (isFloat) return bits == 64 ? (float)*(const double *)p : *(const float *)p;
    switch (bits) {
    case 16: return *(const short *)p / 32768.0f;
    case 24: { int v = (p[0] << 8) | (p[1] << 16) | (p[2] << 24); return v / 2147483648.0f; }
    case 32: return *(const int *)p / 2147483648.0f;
    default: return 0;
    }
}

void AudioSource::PutConverted(const BYTE *data, UINT32 frames, bool silent) {
    if (!convert_) {
        if (silent) {
            static const float zero[1024] = {};
            for (UINT32 done = 0; done < frames;) { UINT32 n = frames - done > 512 ? 512 : frames - done; Put(zero, n); done += n; }
        } else Put((const float *)data, (int)frames);
        return;
    }
    /* own conversion: any channels -> stereo, any rate -> 48 kHz (linear) */
    int bps = srcBits_ / 8, stride = bps * srcCh_;
    double step = (double)srcRate_ / kAudioRate;
    int out = 0;
    for (UINT32 i = 0; i < frames; i++) {
        float l = 0, r = 0;
        if (!silent) {
            const BYTE *f = data + (size_t)i * stride;
            l = SampleAt(f, srcBits_, srcFloat_);
            r = srcCh_ > 1 ? SampleAt(f + bps, srcBits_, srcFloat_) : l;
        }
        /* emit output samples that fall between the previous and this input sample */
        while (resamplePos_ < 1.0) {
            float t = (float)resamplePos_;
            tmp_[out * 2] = lastL_ + (l - lastL_) * t;
            tmp_[out * 2 + 1] = lastR_ + (r - lastR_) * t;
            if (++out == 4096) { Put(tmp_, out); out = 0; }
            resamplePos_ += step;
        }
        resamplePos_ -= 1.0;
        lastL_ = l;
        lastR_ = r;
    }
    if (out) Put(tmp_, out);
}

bool AudioSource::Poll() {
    if (!capture_) return false;
    for (;;) {
        UINT32 next = 0;
        HRESULT hr = capture_->GetNextPacketSize(&next);
        if (FAILED(hr)) { Stop(); return false; }   /* device removed / format changed */
        if (next == 0) return true;
        BYTE *data = nullptr;
        UINT32 frames = 0;
        DWORD fl = 0;
        UINT64 devPos = 0, qpc100 = 0;
        hr = capture_->GetBuffer(&data, &frames, &fl, &devPos, &qpc100);
        if (FAILED(hr)) { Stop(); return false; }
        /* where this packet belongs on the timeline */
        LONGLONG at = ((LONGLONG)qpc100 - start100_) * kAudioRate / 10000000;
        if (qpc100 == 0 || (fl & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) at = writePos_ < 0 ? 0 : writePos_;
        if (writePos_ < 0 || at > writePos_ + kAudioRate / 100 || at < writePos_ - kAudioRate / 100) {
            /* first packet, or more than 10 ms off (silence ended, glitch, drift): re-anchor */
            if (writePos_ >= 0 && at > writePos_) {
                static const float zero[1024] = {};   /* the gap is silence */
                LONGLONG gap = at - writePos_;
                if (gap > kRing) { writePos_ = at - kRing; gap = kRing; }
                while (gap > 0) { int n = gap > 512 ? 512 : (int)gap; Put(zero, n); gap -= n; }
            } else {
                writePos_ = at;
            }
            if (validFrom_ < writePos_ - kRing) validFrom_ = writePos_ - kRing;
            if (writePos_ < validFrom_ || validFrom_ == 0) validFrom_ = writePos_;
        }
        PutConverted(data, frames, (fl & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
        capture_->ReleaseBuffer(frames);
    }
}

void AudioSource::Read(float *dst, LONGLONG pos, int n) {
    LONGLONG lo = writePos_ - kRing + 1;
    if (lo < validFrom_) lo = validFrom_;
    for (int i = 0; i < n; i++) {
        LONGLONG p = pos + i;
        if (writePos_ >= 0 && p >= lo && p < writePos_ && p >= 0) {
            int r = (int)(p % kRing);
            dst[i * 2] = ring_[r * 2];
            dst[i * 2 + 1] = ring_[r * 2 + 1];
        } else {
            dst[i * 2] = dst[i * 2 + 1] = 0;
        }
    }
}

int ListMicrophones(WCHAR ids[][256], WCHAR names[][128], int max) {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return 0;
    if (FAILED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col))) return 0;
    UINT n = 0;
    col->GetCount(&n);
    int out = 0;
    for (UINT i = 0; i < n && out < max; i++) {
        ComPtr<IMMDevice> d;
        ComPtr<IPropertyStore> ps;
        LPWSTR id = nullptr;
        if (FAILED(col->Item(i, &d)) || FAILED(d->GetId(&id))) continue;
        wcsncpy_s(ids[out], 256, id, _TRUNCATE);
        CoTaskMemFree(id);
        names[out][0] = 0;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR)
            wcsncpy_s(names[out], 128, pv.pwszVal, _TRUNCATE);
        PropVariantClear(&pv);
        out++;
    }
    return out;
}
