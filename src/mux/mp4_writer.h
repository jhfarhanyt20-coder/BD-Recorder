/* Writes already-encoded H.264 (and later AAC) into an .mp4 with the Media
 * Foundation sink writer in pass-through mode: no second encode. */
#pragma once
#include "../common/common.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

class Mp4Writer {
public:
    HRESULT Open(const WCHAR *path, IMFMediaType *h264);
    /* Sample times are moved so the file starts at 0. */
    HRESULT WriteVideo(IMFSample *s);
    HRESULT Close();
    bool IsOpen() const { return w_ != nullptr; }

private:
    ComPtr<IMFSinkWriter> w_;
    DWORD video_ = 0;
    LONGLONG base_ = -1;
};
