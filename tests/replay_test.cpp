/* Unit tests for the Instant Replay ring buffer. */
#include "../src/replay/replay_ring.h"
#include <stdio.h>

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

struct Obj { int refs; };
static void AddRef(void *o) { ((Obj *)o)->refs++; }
static void Release(void *o) { ((Obj *)o)->refs--; }

static const RingTime SEC = 10000000;

/* 60 fps video with a keyframe every 2 s and an audio packet every ~21 ms */
static void Feed(ReplayRing &r, Obj *pool, int &used, double fromSec, double toSec) {
    for (long long f = (long long)(fromSec * 60); f < (long long)(toSec * 60); f++) {
        RingTime t = f * SEC / 60;
        RingEntry v = { &pool[used++], t, true, f % 120 == 0, 1000 };
        r.Push(v);
        pool[used - 1].refs--;   /* the ring took its own reference */
        if (f % 4 == 0) {        /* ~ every 66 ms one audio packet, time slightly behind */
            RingEntry a = { &pool[used++], t - SEC / 50, false, true, 100 };
            r.Push(a);
            pool[used - 1].refs--;
        }
    }
}

int main() {
    static Obj pool[200000];
    for (Obj &o : pool) o.refs = 1;   /* the "encoder" reference */
    int used = 0;

    ReplayRing r;
    CHECK(r.Init(ReplayCapacity(60, 30, 2), AddRef, Release));
    r.SetSeconds(30);
    Feed(r, pool, used, 0, 100);

    /* holds at least 30 s and at most 30 s + one keyframe interval */
    CHECK(r.Seconds() >= 30.0 && r.Seconds() <= 32.1);

    /* the oldest packets were released */
    CHECK(pool[0].refs == 0 && pool[1].refs == 0);
    CHECK(pool[used - 1].refs == 1);

    /* snapshot starts on a keyframe, no audio before it */
    static RingEntry snap[20000];
    int n = r.Snapshot(snap, 20000);
    CHECK(n > 0);
    CHECK(snap[0].video && snap[0].key);
    bool audioOk = true, ordered = true;
    for (int i = 0; i < n; i++) {
        if (!snap[i].video && snap[i].time < snap[0].time) audioOk = false;
        if (i && snap[i].video && snap[i - 1].video && snap[i].time <= snap[i - 1].time) ordered = false;
    }
    CHECK(audioOk && ordered);
    double span = (snap[n - 1].time - snap[0].time) / 1e7;
    CHECK(span >= 29.9 && span <= 32.1);
    /* snapshot add-refs; releasing gives them back */
    int ref = ((Obj *)snap[n - 1].obj)->refs;
    CHECK(ref == 2);
    for (int i = 0; i < n; i++) Release(snap[i].obj);

    /* byte count matches the content */
    unsigned long long bytes = r.Bytes();
    CHECK(bytes > 0 && bytes < 3000ULL * 1000);

    /* shorter window after SetSeconds: trims at the next keyframe */
    r.SetSeconds(15);
    Feed(r, pool, used, 100, 103);
    CHECK(r.Seconds() >= 15.0 && r.Seconds() <= 17.1);

    /* capacity overflow drops the oldest without crashing */
    ReplayRing small;
    small.Init(50, AddRef, Release);
    small.SetSeconds(120);
    int before = used;
    Feed(small, pool, used, 0, 5);
    CHECK(small.Count() == 50);
    CHECK(pool[before].refs == 0);

    /* clear releases everything */
    r.Clear();
    small.Clear();
    bool allZero = true;
    for (int i = 0; i < used; i++) if (pool[i].refs != 0) allZero = false;
    CHECK(allZero && r.Count() == 0 && r.Bytes() == 0);

    /* no keyframe at all: nothing to save */
    ReplayRing nk;
    nk.Init(100, nullptr, nullptr);
    RingEntry p = { nullptr, 0, true, false, 1 };
    nk.Push(p);
    CHECK(nk.Snapshot(snap, 100) == 0);

    CHECK(ReplayRamMB(7500, 30) == 27);
    CHECK(ReplayCapacity(60, 120, 2) == 110 * 128);

    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
