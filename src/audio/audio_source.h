/* One WASAPI endpoint: system sound (loopback of an output device) or a mic.
 * Every packet carries the QPC time it was captured; samples are placed on the
 * recording's timeline by that time (not by when they arrive), so sound stays
 * in sync after silence, device hiccups and clock drift. Float stereo 48 kHz.
 * Windows converts the format when it can (AUTOCONVERTPCM); else we do. */
#pragma once
#include "../common/common.h"
#include <mmdeviceapi.h>
#include <audioclient.h>

static const int kAudioRate = 48000;

class AudioSource {
public:
    ~AudioSource();
    /* deviceId null/empty = the default device. start100ns = timeline zero (QPC in 100 ns units). */
    HRESULT Start(bool loopback, const WCHAR *deviceId, LONGLONG start100ns);
    void Stop();
    /* Moves everything the device has onto the timeline. false = device gone (restart later). */
    bool Poll();
    /* Timeline frames [pos, pos+n) as stereo floats; silence where nothing was captured. */
    void Read(float *dst, LONGLONG pos, int n);
    bool Running() const { return client_ != nullptr; }
    /* system sound without BD Recorder's own sounds (process loopback, Windows 10 2004+) */
    bool ExcludesSelf() const { return excludesSelf_; }

private:
    void Put(const float *stereo, int frames);
    void PutConverted(const BYTE *data, UINT32 frames, bool silent);

    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    HANDLE event_ = nullptr;
    bool excludesSelf_ = false;
    LONGLONG start100_ = 0;
    bool convert_ = false;
    int srcRate_ = kAudioRate, srcCh_ = 2, srcBits_ = 32;
    bool srcFloat_ = true;
    double resamplePos_ = 0;
    float lastL_ = 0, lastR_ = 0;
    static const int kRing = kAudioRate * 2;   /* 2 s */
    float ring_[kRing * 2];
    LONGLONG writePos_ = -1;                    /* timeline frame of the next sample */
    LONGLONG validFrom_ = 0;
    float tmp_[4096 * 2];
};

/* Lists capture devices (microphones): fills ids/names, returns the count. */
int ListMicrophones(WCHAR ids[][256], WCHAR names[][128], int max);
