#include "mp4_writer.h"

HRESULT Mp4Writer::Open(const WCHAR *path, IMFMediaType *h264) {
    ComPtr<IMFAttributes> a;
    HR_RET(MFCreateAttributes(&a, 3));
    a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    a->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    a->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE);
    HR_RET(MFCreateSinkWriterFromURL(path, nullptr, a.Get(), &w_));
    HRESULT hr = w_->AddStream(h264, &video_);
    if (SUCCEEDED(hr)) hr = w_->SetInputMediaType(video_, h264, nullptr);   /* same type in and out = pass-through */
    if (SUCCEEDED(hr)) hr = w_->BeginWriting();
    if (FAILED(hr)) {
        LogF("MP4 writer setup failed: hr=0x%08lX", (unsigned long)hr);
        w_.Reset();
        return hr;
    }
    base_ = -1;
    return S_OK;
}

HRESULT Mp4Writer::WriteVideo(IMFSample *s) {
    if (!w_) return E_UNEXPECTED;
    LONGLONG t = 0;
    s->GetSampleTime(&t);
    if (base_ < 0) base_ = t;
    s->SetSampleTime(t - base_);
    return w_->WriteSample(video_, s);
}

HRESULT Mp4Writer::Close() {
    if (!w_) return S_OK;
    HRESULT hr = w_->Finalize();
    if (FAILED(hr)) LogF("MP4 finalize failed: hr=0x%08lX", (unsigned long)hr);
    w_.Reset();
    return hr;
}
