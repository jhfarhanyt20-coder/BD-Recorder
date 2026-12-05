/* Whole-monitor capture with DXGI Desktop Duplication. Frames stay on the GPU.
 * The mouse pointer is not part of the image: its shape and position are kept
 * here so the GPU converter can draw it (optional). */
#pragma once
#include "capture.h"
#include <dxgi1_2.h>

class DupCapture : public ICapture {
public:
    ~DupCapture() { Stop(); }
    HRESULT Start(ID3D11Device *dev, IDXGIOutput1 *out);
    HRESULT Next(ID3D11Texture2D **tex, int *w, int *h, UINT timeoutMs) override;
    void Done() override;
    HRESULT Restart() override { return (dev_ && out_) ? Start(dev_.Get(), out_.Get()) : E_UNEXPECTED; }
    void Stop() override;
    int Width() const { return w_; }
    int Height() const { return h_; }

    /* pointer: changed since the last call? (position, visibility or shape) */
    bool PointerChanged() { bool c = ptrChanged_; ptrChanged_ = false; return c; }
    bool PointerVisible() const { return ptrVisible_; }
    POINT PointerPos() const { return ptrPos_; }
    /* new shape as straight-alpha BGRA (w*h*4 bytes); false when the shape did not change */
    bool TakePointerShape(BYTE **bgra, int *w, int *h);

private:
    void ReadPointer(const DXGI_OUTDUPL_FRAME_INFO &fi);

    ComPtr<ID3D11Device> dev_;
    ComPtr<IDXGIOutput1> out_;
    ComPtr<IDXGIOutputDuplication> dup_;
    bool held_ = false;
    int w_ = 0, h_ = 0;
    bool ptrVisible_ = false, ptrChanged_ = false, shapeNew_ = false;
    POINT ptrPos_ = {};
    BYTE *raw_ = nullptr;
    UINT rawCap_ = 0;
    BYTE *shape_ = nullptr;
    int shapeW_ = 0, shapeH_ = 0;
};
