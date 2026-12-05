/* AAC-LC encoder (Media Foundation's built-in MFT, 48 kHz stereo, 160 kbps).
 * Cheap on the CPU: a fraction of a percent. */
#pragma once
#include "../common/common.h"
#include <mfapi.h>
#include <mftransform.h>

typedef void (*AudioPacketFn)(void *ctx, IMFSample *s);

class AacEncoder {
public:
    HRESULT Init(AudioPacketFn fn, void *ctx);
    /* pcm: interleaved stereo int16; time in 100 ns units */
    HRESULT Encode(const short *pcm, int frames, LONGLONG time);
    HRESULT Flush();
    HRESULT GetOutputType(IMFMediaType **t);
    void Shutdown();

private:
    void Drain();
    ComPtr<IMFTransform> mft_;
    DWORD outCb_ = 0;
    bool provides_ = false;
    AudioPacketFn fn_ = nullptr;
    void *ctx_ = nullptr;
};
