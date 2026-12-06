#include "voice_fx.h"
#include <xmmintrin.h>   /* flush-to-zero: tiny "denormal" numbers make the AI several times slower */
#include "../../third_party/rnnoise/include/rnnoise.h"
#include <math.h>
#include <string.h>

static const float kPi = 3.14159265358979f;

/* RBJ cookbook biquads */
static VoiceFx::Biquad HighPass(float f, float q, int rate) {
    float w = 2 * kPi * f / rate, c = cosf(w), a = sinf(w) / (2 * q), a0 = 1 + a;
    VoiceFx::Biquad b = { (1 + c) / 2 / a0, -(1 + c) / a0, (1 + c) / 2 / a0, -2 * c / a0, (1 - a) / a0, 0, 0 };
    return b;
}
static VoiceFx::Biquad Notch(float f, float q, int rate) {
    float w = 2 * kPi * f / rate, c = cosf(w), a = sinf(w) / (2 * q), a0 = 1 + a;
    VoiceFx::Biquad b = { 1 / a0, -2 * c / a0, 1 / a0, -2 * c / a0, (1 - a) / a0, 0, 0 };
    return b;
}

void VoiceFx::SetMains(int hz) {
    mains_ = hz;
    /* Mains hum sits exactly on hz, 2hz, 3hz...: a few Hz wide is enough and leaves the voice
     * alone. Slightly wider higher up, where a small mains drift moves the harmonic more
     * (2.9 Hz at 50 Hz, 6.5 Hz at 500 Hz, 10.5 Hz at 1 kHz). */
    for (int h = 0; h < kHum; h++) {
        float f = (float)(hz * (h + 1)), bw = 2.5f + 0.008f * f;
        notch_[h] = Notch(f, f / bw, rate_);
    }
}

VoiceFx::~VoiceFx() {
    if (rnn_) rnnoise_destroy(rnn_);
}

void VoiceFx::Init(int sampleRate, int strength) {
    rate_ = sampleRate;
    ai_ = strength >= kAi && sampleRate == 48000;   /* RNNoise is made for 48 kHz */
    if (rnn_) { rnnoise_destroy(rnn_); rnn_ = nullptr; }
    if (ai_) rnn_ = rnnoise_create(nullptr);
    ai_ = rnn_ != nullptr;
    memset(aiIn_, 0, sizeof(aiIn_));
    memset(aiOut_, 0, sizeof(aiOut_));
    aiFill_ = 0;
    aiRead_ = kAiFrame;
    vad_ = 0;
    vadGain_ = 1;
    /* 4th-order Butterworth high-pass at 80 Hz = two biquads */
    hp_[0] = HighPass(80.0f, 0.5412f, rate_);
    hp_[1] = HighPass(80.0f, 1.3066f, rate_);
    SetMains(50);   /* most of the world; switches to 60 Hz by itself when the hum says so */
    memset(g50_, 0, sizeof(g50_));
    memset(g60_, 0, sizeof(g60_));
    for (int h = 0; h < 3; h++) {
        c50_[h] = 2 * cos(2 * 3.14159265358979 * 50 * (h + 1) / rate_);
        c60_[h] = 2 * cos(2 * 3.14159265358979 * 60 * (h + 1) / rate_);
    }
    detN_ = votes50_ = votes60_ = 0;
    /* sqrt-Hann analysis and synthesis windows: perfect reconstruction at 50 % overlap */
    for (int i = 0; i < kFft; i++) win_[i] = sqrtf(0.5f - 0.5f * cosf(2 * kPi * i / kFft));
    memset(inBuf_, 0, sizeof(inBuf_));
    memset(outAcc_, 0, sizeof(outAcc_));
    memset(outQ_, 0, sizeof(outQ_));
    inFill_ = kFft - kHop;   /* the first frame is half silence */
    outRead_ = kHop;
    for (int k = 0; k <= kFft / 2; k++) { noise_[k] = 0; power_[k] = 0; gain_[k] = 1; }
    frames_ = 0;
    env_ = 0;
    limGain_ = 1;
    atk_ = 1 - expf(-1.0f / (0.005f * rate_));    /* 5 ms */
    rel_ = 1 - expf(-1.0f / (0.150f * rate_));    /* 150 ms */
    limRel_ = 1 - expf(-1.0f / (0.080f * rate_)); /* 80 ms */
    SetStrength(strength);
}

void VoiceFx::SetStrength(int s) {
    if (s >= kAi) s = 1;   /* the spectral settings below are only used outside AI mode */
    /* how far noise is pushed down, and how hard it is subtracted */
    if (s <= 0) { floorGain_ = 0.32f; overSub_ = 1.3f; }       /* -10 dB */
    else if (s == 1) { floorGain_ = 0.16f; overSub_ = 1.8f; }  /* -16 dB */
    else { floorGain_ = 0.07f; overSub_ = 2.5f; }              /* -23 dB */
}

void VoiceFx::Fft(float *re, float *im, bool inverse) {
    const int n = kFft;
    for (int i = 1, j = 0; i < n; i++) {   /* bit reversal */
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        float ang = 2 * kPi / len * (inverse ? 1 : -1);
        float wr = cosf(ang), wi = sinf(ang);
        for (int i = 0; i < n; i += len) {
            float cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                int a = i + k, b = a + len / 2;
                float tr = re[b] * cr - im[b] * ci, ti = re[b] * ci + im[b] * cr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr; im[a] += ti;
                float nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nr;
            }
        }
    }
    if (inverse) for (int i = 0; i < n; i++) { re[i] /= n; im[i] /= n; }
}

/* one analysis frame: spectral noise reduction, then overlap-add */
void VoiceFx::Frame() {
    for (int i = 0; i < kFft; i++) { re_[i] = inBuf_[i] * win_[i]; im_[i] = 0; }
    Fft(re_, im_, false);
    const int nb = kFft / 2;
    const float framesPerSec = (float)rate_ / kHop;
    const float rise = powf(10.0f, 3.0f / 10.0f / framesPerSec);   /* noise estimate may rise 3 dB per second */
    for (int k = 0; k <= nb; k++) {
        float p = re_[k] * re_[k] + im_[k] * im_[k];
        power_[k] = frames_ == 0 ? p : 0.75f * power_[k] + 0.25f * p;
        /* noise floor: follows the quietest level quickly, climbs back slowly (speech is not noise) */
        if (frames_ < 10) noise_[k] = frames_ == 0 ? power_[k] : (noise_[k] * frames_ + power_[k]) / (frames_ + 1);
        else if (power_[k] < noise_[k]) noise_[k] = 0.8f * noise_[k] + 0.2f * power_[k];
        else noise_[k] *= rise;
        /* the tracked minimum sits below the average noise power: x2 brings it back (minimum-statistics bias) */
        float g = power_[k] > 1e-20f ? 1.0f - overSub_ * 2.0f * noise_[k] / power_[k] : 0.0f;
        if (g < floorGain_) g = floorGain_;
        if (g > 1) g = 1;
        /* smooth over time against "musical noise": open fast, close slowly */
        gain_[k] = g > gain_[k] ? 0.3f * gain_[k] + 0.7f * g : 0.85f * gain_[k] + 0.15f * g;
    }
    frames_++;
    for (int k = 0; k <= nb; k++) {
        /* light smoothing across neighbouring frequencies */
        float g = gain_[k];
        if (k > 0 && k < nb) g = 0.25f * gain_[k - 1] + 0.5f * gain_[k] + 0.25f * gain_[k + 1];
        re_[k] *= g; im_[k] *= g;
        if (k > 0 && k < nb) { re_[kFft - k] = re_[k]; im_[kFft - k] = -im_[k]; }
    }
    Fft(re_, im_, true);
    for (int i = 0; i < kFft; i++) outAcc_[i] += re_[i] * win_[i];
    memcpy(outQ_, outAcc_, sizeof(float) * kHop);
    memmove(outAcc_, outAcc_ + kHop, sizeof(float) * (kFft - kHop));
    memset(outAcc_ + kFft - kHop, 0, sizeof(float) * kHop);
    outRead_ = 0;
}

/* gate below -42 dB (between words), compressor (-24 dB, 3:1, +11 dB make-up), 0.93 limiter */
float VoiceFx::Dynamics(float s) {
    float a = fabsf(s);
    env_ += (a > env_ ? atk_ : rel_) * (a - env_);
    float g = 1;
    const float thr = 0.063f;   /* -24 dBFS */
    const float gate = 0.008f;  /* -42 dBFS: quieter than speech */
    if (env_ > thr) g = powf(env_ / thr, 1.0f / 3.0f - 1.0f);
    else if (env_ < gate) {     /* 2:1 downward: the make-up gain does not lift the background */
        g = env_ / gate;
        if (g < 0.2f) g = 0.2f;
    }
    s *= g * 3.5f;              /* +11 dB make-up: a louder, steadier voice */
    float l = fabsf(s) > 0.93f ? 0.93f / fabsf(s) : 1.0f;
    limGain_ = l < limGain_ ? l : limGain_ + limRel_ * (1 - limGain_);
    if (limGain_ > l) limGain_ = l;
    return s * limGain_;
}

void VoiceFx::Process(float *x, int n) {
    _mm_setcsr(_mm_getcsr() | 0x8040);   /* FTZ + DAZ for this (audio) thread */
    for (int i = 0; i < n; i++) {
        /* 0. which mains frequency hums here? Goertzel on 50/100/150 vs 60/120/180 Hz, 1 s blocks */
        for (int h = 0; h < 3; h++) {
            double s5 = x[i] + c50_[h] * g50_[h][0] - g50_[h][1]; g50_[h][1] = g50_[h][0]; g50_[h][0] = s5;
            double s6 = x[i] + c60_[h] * g60_[h][0] - g60_[h][1]; g60_[h][1] = g60_[h][0]; g60_[h][0] = s6;
        }
        if (++detN_ == rate_) {
            double p5 = 0, p6 = 0;
            for (int h = 0; h < 3; h++) {
                p5 += g50_[h][0] * g50_[h][0] + g50_[h][1] * g50_[h][1] - c50_[h] * g50_[h][0] * g50_[h][1];
                p6 += g60_[h][0] * g60_[h][0] + g60_[h][1] * g60_[h][1] - c60_[h] * g60_[h][0] * g60_[h][1];
            }
            memset(g50_, 0, sizeof(g50_));
            memset(g60_, 0, sizeof(g60_));
            detN_ = 0;
            /* two clear seconds in a row before switching */
            if (p6 > 4 * p5) { votes60_++; votes50_ = 0; } else if (p5 > 4 * p6) { votes50_++; votes60_ = 0; }
            if (mains_ == 50 && votes60_ >= 2) SetMains(60);
            if (mains_ == 60 && votes50_ >= 2) SetMains(50);
        }
        /* 1. hum notches, then the high-pass */
        float v = x[i];
#ifndef VFX_NO_NOTCH   /* measuring only: toolserifyoice_offline built with /DVFX_NO_NOTCH */
        for (int h = 0; h < kHum; h++) v = Run(notch_[h], v);
#endif
        v = Run(hp_[0], v);
        v = Run(hp_[1], v);
        float o;
        if (ai_) {
            /* 2 (AI). RNNoise, 10 ms frames, int16-scaled floats */
            aiIn_[aiFill_++] = v * 32768.0f;
            if (aiFill_ == kAiFrame) {
                vad_ = rnnoise_process_frame(rnn_, aiOut_, aiIn_);
                aiFill_ = 0;
                aiRead_ = 0;
            }
            o = aiRead_ < kAiFrame ? aiOut_[aiRead_++] / 32768.0f : 0.0f;
            /* voice-aware gate: open fast when RNNoise hears a voice, close slowly */
            float target = vad_ > 0.5f ? 1.0f : vad_ > 0.2f ? 0.5f : 0.15f;
            vadGain_ += (target > vadGain_ ? 0.01f : 0.0004f) * (target - vadGain_);
            o *= vadGain_;
        } else {
            /* 2. STFT noise reduction: one hop in, one hop out */
            inBuf_[inFill_++] = v;
            if (inFill_ == kFft) {
                Frame();
                memmove(inBuf_, inBuf_ + kHop, sizeof(float) * (kFft - kHop));
                inFill_ = kFft - kHop;
            }
            o = outRead_ < kHop ? outQ_[outRead_++] : 0.0f;
        }
        /* 3 + 4. dynamics */
        x[i] = Dynamics(o);
    }
}
