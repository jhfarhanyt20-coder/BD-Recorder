/* Instant Replay: the last N seconds of ALREADY ENCODED packets (video +
 * audio) kept in RAM. No re-encoding, so it costs almost nothing. A saved
 * clip always starts on a video keyframe. Pure logic (objects are opaque
 * pointers with add-ref / release callbacks), unit-tested in tests\. */
#pragma once
#include <stdlib.h>
#include <string.h>

typedef long long RingTime;   /* 100 ns units */

struct RingEntry {
    void *obj;          /* e.g. an IMFSample* (the ring holds one reference) */
    RingTime time;
    bool video;
    bool key;           /* video keyframe */
    unsigned bytes;
};

typedef void (*RingRefFn)(void *obj);

class ReplayRing {
public:
    ~ReplayRing() { Clear(); free(e_); }

    /* capacity: most packets ever held (sized from fps and seconds by the caller) */
    bool Init(int capacity, RingRefFn addRef, RingRefFn release) {
        Clear();
        free(e_);
        e_ = (RingEntry *)calloc((size_t)capacity, sizeof(RingEntry));
        cap_ = e_ ? capacity : 0;
        addRef_ = addRef;
        release_ = release;
        return e_ != nullptr;
    }
    void SetSeconds(int s) { window_ = (RingTime)s * 10000000; }

    void Push(const RingEntry &in) {
        if (!cap_) return;
        if (count_ == cap_) DropFront(1);   /* full: oldest goes */
        if (addRef_) addRef_(in.obj);
        e_[(head_ + count_) % cap_] = in;
        count_++;
        bytes_ += in.bytes;
        if (in.video) {
            newest_ = in.time;
            if (in.key) Trim();
        }
    }

    /* Copies (and add-refs) what a saved clip should contain: from the first video
     * keyframe on; audio older than that keyframe is left out. Returns the count. */
    int Snapshot(RingEntry *out, int outCap) const {
        int start = -1;
        for (int i = 0; i < count_; i++) {
            const RingEntry &x = At(i);
            if (x.video && x.key) { start = i; break; }
        }
        if (start < 0) return 0;
        RingTime base = At(start).time;
        int n = 0;
        for (int i = start; i < count_ && n < outCap; i++) {
            const RingEntry &x = At(i);
            if (!x.video && x.time < base) continue;
            out[n] = x;
            if (addRef_) addRef_(x.obj);
            n++;
        }
        return n;
    }

    void Clear() { DropFront(count_); head_ = 0; newest_ = 0; }
    int Count() const { return count_; }
    unsigned long long Bytes() const { return bytes_; }
    /* seconds of video held right now */
    double Seconds() const {
        for (int i = 0; i < count_; i++)
            if (At(i).video) return (newest_ - At(i).time) / 1e7;
        return 0;
    }

private:
    const RingEntry &At(int i) const { return e_[(head_ + i) % cap_]; }

    void DropFront(int n) {
        for (int i = 0; i < n && count_ > 0; i++) {
            RingEntry &x = e_[head_];
            if (release_ && x.obj) release_(x.obj);
            bytes_ -= x.bytes;
            x.obj = nullptr;
            head_ = (head_ + 1) % cap_;
            count_--;
        }
    }

    /* Keep from the newest keyframe that is at least `window` old, so a clip is >= N s. */
    void Trim() {
        RingTime cutoff = newest_ - window_;
        int keep = -1;
        for (int i = 0; i < count_; i++) {
            const RingEntry &x = At(i);
            if (x.video && x.key) {
                if (x.time <= cutoff) keep = i;
                else break;
            }
        }
        if (keep > 0) DropFront(keep);
    }

    RingEntry *e_ = nullptr;
    int cap_ = 0, head_ = 0, count_ = 0;
    unsigned long long bytes_ = 0;
    RingTime window_ = 30LL * 10000000, newest_ = 0;
    RingRefFn addRef_ = nullptr, release_ = nullptr;
};

/* Packets to hold for a window: video fps + ~47 AAC packets/s, plus a few keyframe intervals of slack. */
static inline int ReplayCapacity(int fps, int seconds, int keyframeSec) {
    return (fps + 50) * (seconds + 3 * keyframeSec + 2);
}

/* RAM estimate shown in settings: bitrate (kbps) * seconds, plus audio 160 kbps. */
static inline unsigned ReplayRamMB(int videoKbps, int seconds) {
    double bytes = (videoKbps + 160) * 1000.0 / 8 * seconds;
    return (unsigned)(bytes / 1048576.0 + 0.5);
}
