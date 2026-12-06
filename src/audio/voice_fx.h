/* Microphone voice cleanup, built in (no other software):
 *   0. hum remover            - 8 very narrow notches on the mains hum (50 or 60 Hz,
 *                               found automatically) and its harmonics up to 400 / 480 Hz
 *   1. high-pass 80 Hz, 4th order - removes rumble, table knocks, what is left of the hum
 *   2. noise reduction        - Low/Medium/High: learns the steady background (fan,
 *                               AC, hiss) per frequency and lowers it; speech passes.
 *                               AI: RNNoise (Xiph, BSD), a small neural network that
 *                               also removes noise WHILE you speak, plus a gate that
 *                               uses its voice detector
 *   3. compressor             - evens out loud and quiet speech
 *   4. boost + limiter        - louder voice that never clips
 * Mono, 48 kHz, streaming with a fixed latency (kLatency samples): feed the input
 * kLatency samples early and the output lines up with the video.
 * Pure code (no Windows APIs): unit-tested in tests\voice_test.cpp. */
#pragma once
struct DenoiseState;

class VoiceFx {
public:
    static const int kFft = 1024;           /* 21.3 ms analysis window */
    static const int kHop = kFft / 2;       /* 50 % overlap */
    static const int kLatency = kFft;       /* samples from input to output */

    static const int kAi = 3;               /* strength value for the AI (RNNoise) mode */
    static const int kAiFrame = 480;        /* RNNoise works on 10 ms frames at 48 kHz */

    ~VoiceFx();
    /* strength: 0 = low, 1 = medium, 2 = high, 3 = AI (RNNoise) */
    void Init(int sampleRate, int strength);
    /* samples from input to output for the current mode: read the mic this much ahead */
    int Latency() const { return ai_ ? 2 * kAiFrame : kLatency; }
    void SetStrength(int strength);
    /* processes n samples in place */
    void Process(float *x, int n);
    int Mains() const { return mains_; }   /* hum frequency in use: 50 or 60 */

private:
    void Frame();
    void Fft(float *re, float *im, bool inverse);
    float Dynamics(float s);
    void SetMains(int hz);

public:
    struct Biquad { float b0, b1, b2, a1, a2, z1, z2; };

private:
    static float Run(Biquad &q, float x) {
        float y = q.b0 * x + q.z1;
        q.z1 = q.b1 * x - q.a1 * y + q.z2;
        q.z2 = q.b2 * x - q.a2 * y;
        return y;
    }

    int rate_ = 48000;
    float floorGain_ = 0.16f, overSub_ = 1.8f;
    /* hum notches + 4th-order high-pass */
    static const int kHum = 8;   /* 50..400 Hz: where mains hum is strong; above, noise reduction copes */
    Biquad notch_[kHum];
    Biquad hp_[2];
    int mains_ = 50;
    /* mains detector: Goertzel power at 50/100/150 vs 60/120/180 Hz over 1 s blocks */
    double g50_[3][2], g60_[3][2];
    double c50_[3], c60_[3];   /* Goertzel coefficients, computed once */
    int detN_ = 0, votes60_ = 0, votes50_ = 0;
    /* STFT */
    float win_[kFft];
    float inBuf_[kFft];        /* last kFft input samples */
    float outAcc_[kFft];       /* overlap-add accumulator */
    float outQ_[kHop];         /* finished samples waiting to be read */
    int inFill_ = 0, outRead_ = kHop;
    float noise_[kFft / 2 + 1], power_[kFft / 2 + 1], gain_[kFft / 2 + 1];
    int frames_ = 0;
    float re_[kFft], im_[kFft];
    /* AI mode */
    bool ai_ = false;
    DenoiseState *rnn_ = nullptr;
    float aiIn_[kAiFrame], aiOut_[kAiFrame];
    int aiFill_ = 0, aiRead_ = kAiFrame;
    float vad_ = 0, vadGain_ = 1;
    /* dynamics */
    float env_ = 0, limGain_ = 1;
    float atk_, rel_, limRel_;
};
