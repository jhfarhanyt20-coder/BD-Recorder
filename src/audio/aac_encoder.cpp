#include "aac_encoder.h"
#include "audio_source.h"
#include <mferror.h>
#include <wmcodecdsp.h>

HRESULT AacEncoder::Init(AudioPacketFn fn, void *ctx) {
    fn_ = fn;
    ctx_ = ctx;
    HR_RET(CoCreateInstance(CLSID_AACMFTEncoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_)));
    ComPtr<IMFMediaType> out, in;
    HR_RET(MFCreateMediaType(&out));
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate);
    out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 20000);   /* 160 kbps */
    out->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);                 /* raw AAC (what MP4 wants) */
    out->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);
    HR_RET(mft_->SetOutputType(0, out.Get(), 0));
    HR_RET(MFCreateMediaType(&in));
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate);
    in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kAudioRate * 4);
    HR_RET(mft_->SetInputType(0, in.Get(), 0));
    MFT_OUTPUT_STREAM_INFO si = {};
    HR_RET(mft_->GetOutputStreamInfo(0, &si));
    provides_ = (si.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
    outCb_ = si.cbSize ? si.cbSize : 8192;
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return S_OK;
}

void AacEncoder::Drain() {
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob = {};
        ComPtr<IMFSample> s;
        if (!provides_) {
            ComPtr<IMFMediaBuffer> b;
            if (FAILED(MFCreateSample(&s)) || FAILED(MFCreateMemoryBuffer(outCb_, &b))) return;
            s->AddBuffer(b.Get());
            ob.pSample = s.Get();
        }
        DWORD st = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &st);
        if (ob.pEvents) ob.pEvents->Release();
        if (FAILED(hr)) {
            if (hr != MF_E_TRANSFORM_NEED_MORE_INPUT) LogF("AAC ProcessOutput failed: hr=0x%08lX", (unsigned long)hr);
            if (provides_ && ob.pSample) ob.pSample->Release();
            return;
        }
        if (ob.pSample) {
            ob.pSample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            if (fn_) fn_(ctx_, ob.pSample);
            if (provides_) ob.pSample->Release();
        }
    }
}

HRESULT AacEncoder::Encode(const short *pcm, int frames, LONGLONG time) {
    if (!mft_ || frames <= 0) return S_OK;
    DWORD bytes = (DWORD)frames * 4;
    ComPtr<IMFMediaBuffer> b;
    ComPtr<IMFSample> s;
    HR_RET(MFCreateMemoryBuffer(bytes, &b));
    BYTE *p = nullptr;
    HR_RET(b->Lock(&p, nullptr, nullptr));
    memcpy(p, pcm, bytes);
    b->Unlock();
    b->SetCurrentLength(bytes);
    HR_RET(MFCreateSample(&s));
    s->AddBuffer(b.Get());
    s->SetSampleTime(time);
    s->SetSampleDuration((LONGLONG)frames * 10000000 / kAudioRate);
    HRESULT hr = mft_->ProcessInput(0, s.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) { Drain(); hr = mft_->ProcessInput(0, s.Get(), 0); }
    Drain();
    return hr;
}

HRESULT AacEncoder::Flush() {
    if (!mft_) return S_OK;
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    Drain();
    return S_OK;
}

HRESULT AacEncoder::GetOutputType(IMFMediaType **t) { return mft_ ? mft_->GetOutputCurrentType(0, t) : E_UNEXPECTED; }

void AacEncoder::Shutdown() {
    if (mft_) mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    mft_.Reset();
}
