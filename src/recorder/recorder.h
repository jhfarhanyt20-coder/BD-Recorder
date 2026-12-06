/* The recording engine. One pipeline, shared by recording and Instant Replay:
 *   capture (monitor: Desktop Duplication / window: Windows.Graphics.Capture)
 *     -> GPU scale + NV12 (+ pointer) -> hardware H.264 -----\
 *   system sound (loopback) + mic -> mix -> AAC -------------+-> packets
 *   packets -> Instant Replay ring (RAM) and/or the open MP4 file (no re-encode)
 * Three video threads, so a busy GPU never breaks the timing:
 *   capture: sleeps until the screen changes, converts on the GPU, publishes
 *            the newest image (may be slowed by the game's GPU load)
 *   clock:   MMCSS "Capture", waitable timer at the target FPS, sends the newest
 *            image each tick (the last one again if nothing changed); never waits
 *   feeder:  (inside HwEncoder) hands frames to the hardware encoder
 * Audio and video use the same QPC clock, so they stay in sync. */
#pragma once
#include "../common/common.h"
#include "../settings/settings.h"
#include "../hwdetect/hwdetect.h"
#include "../capture/dup_capture.h"
#include "../capture/wgc_capture.h"
#include "../gpu_convert/gpu_convert.h"
#include "../encoder/hw_encoder.h"
#include "../audio/audio_source.h"
#include "../audio/aac_encoder.h"
#include "../audio/voice_fx.h"
#include "../mux/mp4_writer.h"
#include "../replay/replay_ring.h"

struct EngineOptions {
    int monitor;
    HWND window;                /* non-null: capture this window instead of the monitor */
    VideoConfig video;          /* height 0 = native */
    WCHAR encoder[128];         /* "auto" or a friendly name */
    bool cursor;
    bool sysAudio; int sysVolume;
    bool mic; WCHAR micDevice[256]; int micVolume; bool micMuted;
    bool micClean; int micNoise;   /* voice cleanup (VoiceFx) */
    int replaySeconds;          /* 0 = Instant Replay off */
};

struct RecStats {
    LONG64 ticks, newFrames, repeats, dropped, late;
    LONG64 skipped;        /* unchanged-screen ticks left out while the encoder was behind */
    LONG64 packets, bytes;
    int queue, maxQueue;
    int outW, outH, fps;
    WCHAR encoder[128];
    bool recording;             /* a file is open (or waiting for its first keyframe) */
    double recSeconds;
    LONG64 fileBytes;
    double replaySeconds;
    unsigned long long replayBytes;
    bool audio;                 /* an audio stream exists */
    bool sourceLost;            /* captured window closed / capture unavailable */
    /* where the capture thread spends its time (ms): worst case and how often > 8 ms */
    double maxWakeMs, maxNextMs, maxConvMs, maxSubmitMs;
    LONG64 slowWake, slowNext, slowConv, slowSubmit;
};

class Recorder {
public:
    Recorder();
    ~Recorder();
    HRESULT Start(const EngineOptions &o);
    HRESULT Stop();
    bool Running() const { return vthread_ != nullptr; }

    /* recording into a file while the pipeline runs */
    HRESULT StartFile(const WCHAR *path);
    HRESULT StopFile();                       /* finalises the MP4 (blocks briefly) */
    bool FileActive();
    /* Instant Replay */
    void SetReplay(int seconds);              /* 0 = off */
    HRESULT SaveReplay(const WCHAR *path);    /* writes the buffer (blocks briefly) */

    void SetMicMuted(bool m) { micMuted_ = m; }
    void GetStats(RecStats *s);
    bool Failed() const { return failed_ != 0; }

private:
    static DWORD WINAPI VideoMain(void *p);
    static DWORD WINAPI GrabMain(void *p);
    void PaceLoop();
    void Publish(int slot);
    int TakeLatest(bool *fresh);
    static DWORD WINAPI AudioMain(void *p);
    void CaptureLoop();
    void Measure(double *maxMs, LONG64 *slow, double ms);
    void AudioLoop();
    IMFSample *MakeSample(int slot, LONGLONG time, LONGLONG dur);
    static void OnVideoPacket(void *ctx, IMFSample *s);
    static void OnAudioPacket(void *ctx, IMFSample *s);
    void Route(bool video, IMFSample *s);
    bool OpenFileLocked(LONGLONG base);
    void WriteLocked(bool video, IMFSample *s, LONGLONG t);
    void Cleanup();

    struct SlotToken : IUnknown {
        int slot;
        STDMETHODIMP QueryInterface(REFIID riid, void **pp) override {
            if (riid == __uuidof(IUnknown)) { *pp = static_cast<IUnknown *>(this); return S_OK; }
            *pp = nullptr;
            return E_NOINTERFACE;
        }
        STDMETHODIMP_(ULONG) AddRef() override { return 2; }
        STDMETHODIMP_(ULONG) Release() override { return 1; }
    };
    /* Media Foundation calls this when the encoder lets go of an NV12 sample: frees its GPU slot */
    struct SlotFree : IMFAsyncCallback {
        Recorder *rec;
        STDMETHODIMP QueryInterface(REFIID riid, void **pp) override;
        STDMETHODIMP_(ULONG) AddRef() override { return 2; }
        STDMETHODIMP_(ULONG) Release() override { return 1; }
        STDMETHODIMP GetParameters(DWORD *, DWORD *) override { return E_NOTIMPL; }
        STDMETHODIMP Invoke(IMFAsyncResult *res) override;
    };

    EngineOptions opt_ = {};
    MonitorTarget mon_;
    ComPtr<ID3D11Device> dev_;
    ComPtr<IMFDXGIDeviceManager> mgr_;
    UINT mgrToken_ = 0;
    DupCapture dup_;
    WgcCapture wgc_;
    ICapture *cap_ = nullptr;
    GpuConvert conv_;
    HwEncoder enc_;
    AacEncoder aac_;
    bool audioOn_ = false;
    SlotToken tokens_[GpuConvert::kMaxSlots];
    SlotFree slotFree_;
    HANDLE vthread_ = nullptr, gthread_ = nullptr, athread_ = nullptr, stop_ = nullptr;
    SRWLOCK latestLock_ = SRWLOCK_INIT;
    int latest_ = -1;          /* newest converted image (slot), handed from capture to clock */
    bool latestFresh_ = false;
    LARGE_INTEGER qpcStart_ = {}, qpcFreq_ = {};
    int fps_ = 60;
    volatile LONG failed_ = 0, sourceLost_ = 0;
    volatile bool micMuted_ = false;

    /* packet routing (encoder thread + audio thread) */
    SRWLOCK route_ = SRWLOCK_INIT;
    ComPtr<IMFMediaType> vtype_, atype_;
    ReplayRing ring_;
    int ringCap_ = 0;
    bool replayOn_ = false;
    static const int kPre = 128;              /* recent audio, for a file that opens a moment later */
    IMFSample *pre_[kPre] = {};
    LONGLONG preT_[kPre] = {};
    int preHead_ = 0, preCount_ = 0;
    bool filePending_ = false;
    Mp4Writer *file_ = nullptr;
    WCHAR filePath_[MAX_PATH] = {};
    LONGLONG fileBase_ = 0, fileLast_ = 0;
    LONG64 fileBytes_ = 0;

    SRWLOCK statLock_ = SRWLOCK_INIT;
    RecStats st_ = {};
};
