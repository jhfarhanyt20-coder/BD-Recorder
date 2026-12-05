/* What recording really costs: BD Recorder's own CPU %, and GPU engine use
 * (3D, video encode, video processing) from the Windows "GPU Engine" counters,
 * for the whole PC and for BD Recorder itself. Read every couple of seconds. */
#pragma once
#include <windows.h>

struct PerfNow {
    double cpu;          /* BD Recorder, % of the whole CPU (Task Manager style) */
    double gpu3d;        /* whole PC: 3D engine % (the game) */
    double gpuEncode;    /* whole PC: video encode engine % */
    double ownGpu;       /* BD Recorder: all its GPU engines % */
    bool haveGpu;        /* the counters exist on this PC */
};

bool PerfOpen();
void PerfSample(PerfNow *p);   /* call at a steady interval; the first call returns zeros */
void PerfClose();
