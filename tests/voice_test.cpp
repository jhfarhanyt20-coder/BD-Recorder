/* Unit tests + CPU cost for the mic voice cleanup (VoiceFx). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../src/audio/voice_fx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static const int R = 48000;
static float Rms(const float *x, int n) { double s = 0; for (int i = 0; i < n; i++) s += (double)x[i] * x[i]; return (float)sqrt(s / n); }
static float Db(float a) { return 20 * log10f(a + 1e-12f); }
static unsigned g_seed = 12345;
static float Noise() { g_seed = g_seed * 1664525u + 1013904223u; return ((g_seed >> 8) / 16777216.0f) * 2 - 1; }

int main() {
    static float buf[R * 12];
    VoiceFx fx;

    /* 1. latency: an impulse comes out kLatency samples later (within a few samples) */
    fx.Init(R, 0);
    for (int i = 0; i < R; i++) buf[i] = 0;
    /* steady low noise first so the noise floor is learned, then a click */
    for (int i = 0; i < R; i++) buf[i] = 0.001f * Noise();
    buf[R / 2] = 0.5f;
    fx.Process(buf, R);
    int peak = 0;
    for (int i = R / 2; i < R; i++) if (fabsf(buf[i]) > fabsf(buf[peak])) peak = i;
    int lat = peak - R / 2;
    printf("latency: %d samples (%.1f ms), expected %d\n", lat, lat * 1000.0 / R, VoiceFx::kLatency);
    CHECK(abs(lat - VoiceFx::kLatency) <= 4);

    /* 2. steady noise (fan / hiss) alone, 4 s: pushed down after it has been learned */
    for (int s = 0; s <= 2; s++) {
        fx.Init(R, s);
        for (int i = 0; i < R * 4; i++) buf[i] = 0.02f * Noise();
        float in = Rms(buf + R * 3, R);
        fx.Process(buf, R * 4);
        /* compare the last second; the compressor adds make-up gain, so measure the net change */
        float out = Rms(buf + R * 3, R);
        printf("noise alone, strength %d: %.1f dB -> %.1f dB (%.1f dB change)\n", s, Db(in), Db(out), Db(out) - Db(in));
        CHECK(Db(out) - Db(in) < (s == 0 ? -0.5f : -4.0f));
    }

    /* 3. voice-like tone (220 Hz + harmonics, syllables) over that noise: the voice stays */
    fx.Init(R, 1);
    for (int i = 0; i < R * 6; i++) {
        /* syllables of 0.25 s every 0.4 s with 20 ms fades, like real speech (no hard switching) */
        float t = (float)i / R, ph = fmodf(t, 0.4f);
        float syl = i > R * 2 ? (ph < 0.02f ? ph / 0.02f : ph < 0.23f ? 1.0f : ph < 0.25f ? (0.25f - ph) / 0.02f : 0.0f) : 0.0f;
        float v = 0.15f * (sinf(2 * 3.14159f * 220 * t) + 0.5f * sinf(2 * 3.14159f * 440 * t) + 0.3f * sinf(2 * 3.14159f * 660 * t));
        buf[i] = v * syl + 0.02f * Noise();
    }
    static float ref[R * 6];
    for (int i = 0; i < R * 6; i++) ref[i] = buf[i];
    fx.Process(buf, R * 6);
    /* energy in syllables vs gaps after processing (shifted by the latency) */
    double sv = 0, sg = 0, rv = 0, rg = 0;
    int nv = 0, ng = 0;
    for (int i = R * 3; i < R * 6 - VoiceFx::kLatency; i++) {
        float t = (float)i / R;
        bool on = fmodf(t, 0.4f) > 0.03f && fmodf(t, 0.4f) < 0.22f, off = fmodf(t, 0.4f) > 0.29f && fmodf(t, 0.4f) < 0.38f;
        float o = buf[i + VoiceFx::kLatency], r = ref[i];
        if (on) { sv += o * o; rv += r * r; nv++; }
        if (off) { sg += o * o; rg += r * r; ng++; }
    }
    float snrIn = 10 * log10f((float)(rv / nv) / (float)(rg / ng)), snrOut = 10 * log10f((float)(sv / nv) / (float)(sg / ng));
    printf("voice vs noise between words: %.1f dB before, %.1f dB after\n", snrIn, snrOut);
    /* +5 dB: the hum notches ring very faintly (> 20 dB under the voice) into the gaps of this synthetic test */
    CHECK(snrOut > snrIn + 5);
    float voiceOut = sqrtf((float)(sv / nv)), voiceIn = sqrtf((float)(rv / nv));
    printf("voice level: %.1f dB -> %.1f dB (boost)\n", Db(voiceIn), Db(voiceOut));
    CHECK(Db(voiceOut) > Db(voiceIn));

    /* 4. very loud input never clips */
    fx.Init(R, 1);
    for (int i = 0; i < R * 2; i++) buf[i] = 0.99f * sinf(2 * 3.14159f * 330 * i / R);   /* not on a hum line */
    fx.Process(buf, R * 2);
    float mx = 0;
    for (int i = R; i < R * 2; i++) if (fabsf(buf[i]) > mx) mx = fabsf(buf[i]);
    printf("loud input peak out: %.3f\n", mx);
    CHECK(mx <= 0.95f);

    /* 5. processing in small pieces = in one go */
    fx.Init(R, 1);
    for (int i = 0; i < R * 2; i++) buf[i] = 0.1f * sinf(i * 0.05f) + 0.01f * Noise();
    static float b2[R * 2];
    for (int i = 0; i < R * 2; i++) b2[i] = buf[i];
    fx.Process(buf, R * 2);
    VoiceFx fx2;
    fx2.Init(R, 1);
    for (int i = 0; i < R * 2; i += 480) fx2.Process(b2 + i, 480);
    float diff = 0;
    for (int i = 0; i < R * 2; i++) diff = fmaxf(diff, fabsf(buf[i] - b2[i]));
    CHECK(diff < 1e-5f);

    /* 6. mains hum (like the user's USB mic: 50 Hz louder than the voice, odd harmonics) */
    for (int mains = 50; mains <= 60; mains += 10) {
        fx.Init(R, 1);
        static float hum[R * 8];
        for (int i = 0; i < R * 8; i++) {
            float t = (float)i / R, syl = fmodf(t, 0.5f) < 0.3f ? 1.0f : 0.0f;
            float voice = 0.1f * (sinf(2 * 3.14159f * 233 * t) + 0.5f * sinf(2 * 3.14159f * 466 * t) + 0.3f * sinf(2 * 3.14159f * 699 * t)) * syl;
            float h = 0.3f * sinf(2 * 3.14159f * mains * t) + 0.05f * sinf(2 * 3.14159f * 3 * mains * t) + 0.03f * sinf(2 * 3.14159f * 5 * mains * t);
            hum[i] = voice + h;
        }
        /* level of a frequency in the last 3 s (Goertzel) */
        auto level = [&](const float *x, float f) {
            double c = 2 * cos(2 * 3.14159265 * f / R), s1 = 0, s2 = 0;
            for (int i = R * 5; i < R * 8; i++) { double s0 = x[i] + c * s1 - s2; s2 = s1; s1 = s0; }
            return 10 * log10(s1 * s1 + s2 * s2 - c * s1 * s2 + 1e-9);
        };
        double inHum = level(hum, (float)mains), inH3 = level(hum, 3.0f * mains), inV = level(hum, 233);
        fx.Process(hum, R * 8);
        double outHum = level(hum, (float)mains), outH3 = level(hum, 3.0f * mains), outV = level(hum, 233);
        double humDrop = (inHum - inV) - (outHum - outV), h3Drop = (inH3 - inV) - (outH3 - outV);
        printf("hum %d Hz: detected %d Hz; hum vs voice lowered by %.1f dB (x1) and %.1f dB (x3)\n", mains, fx.Mains(), humDrop, h3Drop);
        CHECK(fx.Mains() == mains);
        CHECK(humDrop > 30 && h3Drop > 20);
    }

    /* 7. AI mode (RNNoise). Its quality cannot be judged with synthetic tones or white noise
     * (it was trained on real speech): that is measured with tools/verify/voice_eval on real
     * speech + the user's real mic noise (docs/benchmarks.md). Here: it runs, keeps its
     * latency, does not clip, and stays cheap. */
    {
        static VoiceFx ai;
        ai.Init(R, VoiceFx::kAi);
        CHECK(ai.Latency() == 2 * VoiceFx::kAiFrame);
        static float big2[R * 60];
        for (int i = 0; i < R * 60; i++) big2[i] = 0.5f * sinf(i * 0.03f) * (fmodf(i / (float)R, 0.4f) < 0.25f) + 0.02f * Noise();
        LARGE_INTEGER f2, a2, b2;
        QueryPerformanceFrequency(&f2);
        QueryPerformanceCounter(&a2);
        for (int i = 0; i < R * 60; i += 480) ai.Process(big2 + i, 480);
        QueryPerformanceCounter(&b2);
        float mx2 = 0;
        for (int i = 0; i < R * 60; i++) mx2 = fmaxf(mx2, fabsf(big2[i]));
        CHECK(mx2 <= 0.95f);
        double ms2 = (b2.QuadPart - a2.QuadPart) * 1000.0 / f2.QuadPart;
        SYSTEM_INFO si2;
        GetSystemInfo(&si2);
        printf("AI CPU: %.0f ms for 60 s = %.3f %% of one core = %.3f %% of the whole CPU\n", ms2, ms2 / 600.0, ms2 / 600.0 / si2.dwNumberOfProcessors);
        CHECK(ms2 / 600.0 / si2.dwNumberOfProcessors < 1.0);
    }

    /* 8. CPU cost: 60 s of mic audio */
    static float big[R * 60];
    for (int i = 0; i < R * 60; i++) big[i] = 0.1f * sinf(i * 0.03f) + 0.02f * Noise();
    fx.Init(R, 1);
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    for (int i = 0; i < R * 60; i += 480) fx.Process(big + i, 480);
    QueryPerformanceCounter(&t1);
    double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    printf("CPU: %.0f ms for 60 s of audio = %.3f %% of one core = %.3f %% of the whole CPU (%lu threads)\n", ms, ms / 600.0,
           ms / 600.0 / si.dwNumberOfProcessors, si.dwNumberOfProcessors);
    CHECK(ms / 600.0 < 2.0);

    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
