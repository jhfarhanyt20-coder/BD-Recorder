#include "voice_fx.h"
#include <math.h>
#include <string.h>

static const float kPi = 3.14159265358979f;

void VoiceFx::Init(int sampleRate, int strength) {
    rate_ = sampleRate;
    /* high-pass 90 Hz, Q 0.707 (RBJ cookbook) */
    float w = 2 * kPi * 90.0f / rate_, c = cosf(w), a = sinf(w) / (2 * 0.7071f);
    float a0 = 1 + a;
    hb0_ = (1 + c) / 2 / a0;
    hb1_ = -(1 + c) / a0;
    hb2_ = (1 + c) / 2 / a0;
    ha1_ = -2 * c / a0;
    ha2_ = (1 - a) / a0;
    hz1_ = hz2_ = 0;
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
    for (int i = 0; i < n; i++) {
        /* 1. high-pass */
        float v = hb0_ * x[i] + hz1_;
        hz1_ = hb1_ * x[i] - ha1_ * v + hz2_;
        hz2_ = hb2_ * x[i] - ha2_ * v;
        /* 2. STFT noise reduction: one hop in, one hop out */
        inBuf_[inFill_++] = v;
        if (inFill_ == kFft) {
            Frame();
            memmove(inBuf_, inBuf_ + kHop, sizeof(float) * (kFft - kHop));
            inFill_ = kFft - kHop;
        }
        float o = outRead_ < kHop ? outQ_[outRead_++] : 0.0f;
        /* 3 + 4. dynamics */
        x[i] = Dynamics(o);
    }
}
