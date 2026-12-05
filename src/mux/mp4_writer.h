/* Writes already-encoded H.264 + AAC into an .mp4 with the Media Foundation
 * sink writer in pass-through mode: nothing is encoded twice. The caller
 * gives samples whose times already start at 0 (see CloneSample). */
#pragma once
#include "../common/common.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

class Mp4Writer {
public:
    /* audio may be null (video only) */
    HRESULT Open(const WCHAR *path, IMFMediaType *h264, IMFMediaType *aac);
    HRESULT Write(bool video, IMFSample *s);
    HRESULT Close();
    bool IsOpen() const { return w_ != nullptr; }
    bool HasAudio() const { return hasAudio_; }

private:
    ComPtr<IMFSinkWriter> w_;
    DWORD video_ = 0, audio_ = 0;
    bool hasAudio_ = false;
};

/* A new sample sharing the same (read-only) data, with another time. */
IMFSample *CloneSample(IMFSample *s, LONGLONG time);
