#include "mp4_writer.h"

HRESULT Mp4Writer::Open(const WCHAR *path, IMFMediaType *h264, IMFMediaType *aac) {
    ComPtr<IMFAttributes> a;
    HR_RET(MFCreateAttributes(&a, 3));
    a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    a->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    a->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE);
    HR_RET(MFCreateSinkWriterFromURL(path, nullptr, a.Get(), &w_));
    /* same type in and out = pass-through */
    HRESULT hr = w_->AddStream(h264, &video_);
    if (SUCCEEDED(hr)) hr = w_->SetInputMediaType(video_, h264, nullptr);
    hasAudio_ = false;
    if (SUCCEEDED(hr) && aac) {
        HRESULT ha = w_->AddStream(aac, &audio_);
        if (SUCCEEDED(ha)) ha = w_->SetInputMediaType(audio_, aac, nullptr);
        if (SUCCEEDED(ha)) hasAudio_ = true;
        else LogF("MP4: audio stream not accepted (hr=0x%08lX), writing video only", (unsigned long)ha);
    }
    if (SUCCEEDED(hr)) hr = w_->BeginWriting();
    if (FAILED(hr)) {
        LogF("MP4 writer setup failed: hr=0x%08lX", (unsigned long)hr);
        w_.Reset();
        return hr;
    }
    return S_OK;
}

HRESULT Mp4Writer::Write(bool video, IMFSample *s) {
    if (!w_) return E_UNEXPECTED;
    if (!video && !hasAudio_) return S_OK;
    return w_->WriteSample(video ? video_ : audio_, s);
}

HRESULT Mp4Writer::Close() {
    if (!w_) return S_OK;
    HRESULT hr = w_->Finalize();
    if (FAILED(hr)) LogF("MP4 finalize failed: hr=0x%08lX", (unsigned long)hr);
    w_.Reset();
    return hr;
}

IMFSample *CloneSample(IMFSample *s, LONGLONG time) {
    ComPtr<IMFSample> c;
    if (FAILED(MFCreateSample(&c))) return nullptr;
    DWORD n = 0;
    s->GetBufferCount(&n);
    for (DWORD i = 0; i < n; i++) {
        ComPtr<IMFMediaBuffer> b;
        if (SUCCEEDED(s->GetBufferByIndex(i, &b))) c->AddBuffer(b.Get());
    }
    LONGLONG d = 0;
    if (SUCCEEDED(s->GetSampleDuration(&d))) c->SetSampleDuration(d);
    c->SetSampleTime(time);
    if (MFGetAttributeUINT32(s, MFSampleExtension_CleanPoint, FALSE)) c->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    return c.Detach();
}
