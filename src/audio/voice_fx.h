/* Microphone voice cleanup, built in (no other software):
 *   1. high-pass 90 Hz        - removes rumble, table knocks, mains hum
 *   2. noise reduction        - learns the steady background (fan, AC, hiss) per
 *                               frequency and lowers it; speech passes
 *   3. compressor             - evens out loud and quiet speech
 *   4. boost + limiter        - louder voice that never clips
 * Mono, 48 kHz, streaming with a fixed latency (kLatency samples): feed the input
 * kLatency samples early and the output lines up with the video.
 * Pure code (no Windows APIs): unit-tested in tests\voice_test.cpp. */
#pragma once

class VoiceFx {
public:
    static const int kFft = 1024;           /* 21.3 ms analysis window */
    static const int kHop = kFft / 2;       /* 50 % overlap */
    static const int kLatency = kFft;       /* samples from input to output */

    /* strength: 0 = low, 1 = medium, 2 = high noise reduction */
    void Init(int sampleRate, int strength);
    void SetStrength(int strength);
    /* processes n samples in place */
    void Process(float *x, int n);

private:
    void Frame();
    void Fft(float *re, float *im, bool inverse);
    float Dynamics(float s);

    int rate_ = 48000;
    float floorGain_ = 0.16f, overSub_ = 1.8f;
    /* high-pass biquad */
    float hb0_, hb1_, hb2_, ha1_, ha2_, hz1_ = 0, hz2_ = 0;
    /* STFT */
    float win_[kFft];
    float inBuf_[kFft];        /* last kFft input samples */
    float outAcc_[kFft];       /* overlap-add accumulator */
    float outQ_[kHop];         /* finished samples waiting to be read */
    int inFill_ = 0, outRead_ = kHop;
    float noise_[kFft / 2 + 1], power_[kFft / 2 + 1], gain_[kFft / 2 + 1];
    int frames_ = 0;
    float re_[kFft], im_[kFft];
    /* dynamics */
    float env_ = 0, limGain_ = 1;
    float atk_, rel_, limRel_;
};
