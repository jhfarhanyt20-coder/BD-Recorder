/* Whole-monitor capture with DXGI Desktop Duplication. Frames stay on the GPU. */
#pragma once
#include "../common/common.h"
#include <d3d11.h>
#include <dxgi1_2.h>

class DupCapture {
public:
    HRESULT Start(ID3D11Device *dev, IDXGIOutput1 *out);
    /* S_OK: a new image in *tex, valid until Done(). S_FALSE: nothing new (no Done()).
     * Failure (e.g. DXGI_ERROR_ACCESS_LOST on a mode change or the secure desktop): Stop() and Start() again. */
    HRESULT Next(ID3D11Texture2D **tex);
    void Done();
    void Stop();
    int Width() const { return w_; }
    int Height() const { return h_; }

private:
    ComPtr<IDXGIOutputDuplication> dup_;
    bool held_ = false;
    int w_ = 0, h_ = 0;
};
