/* What the recorder needs from any capture source (monitor or window). */
#pragma once
#include "../common/common.h"
#include <d3d11.h>

class ICapture {
public:
    virtual ~ICapture() {}
    /* Waits up to timeoutMs for a new image (0 = just look).
     * S_OK: a new image in *tex (valid until Done()), its content size in *w,*h.
     * S_FALSE: nothing new. Failure: call Restart() later. */
    virtual HRESULT Next(ID3D11Texture2D **tex, int *w, int *h, UINT timeoutMs) = 0;
    virtual void Done() = 0;
    virtual HRESULT Restart() = 0;
    virtual void Stop() = 0;
    /* the captured window was closed */
    virtual bool Ended() { return false; }
};
