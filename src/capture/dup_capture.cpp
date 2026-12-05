#include "dup_capture.h"

HRESULT DupCapture::Start(ID3D11Device *dev, IDXGIOutput1 *out) {
    Stop();
    HRESULT hr = out->DuplicateOutput(dev, &dup_);
    if (FAILED(hr)) return hr;   /* caller logs; E_ACCESSDENIED on the secure desktop is normal */
    DXGI_OUTDUPL_DESC d;
    dup_->GetDesc(&d);
    w_ = (int)d.ModeDesc.Width;
    h_ = (int)d.ModeDesc.Height;
    return S_OK;
}

HRESULT DupCapture::Next(ID3D11Texture2D **tex) {
    *tex = nullptr;
    if (!dup_) return E_UNEXPECTED;
    if (held_) Done();
    DXGI_OUTDUPL_FRAME_INFO fi;
    ComPtr<IDXGIResource> res;
    HRESULT hr = dup_->AcquireNextFrame(0, &fi, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return S_FALSE;
    if (FAILED(hr)) return hr;
    held_ = true;
    if (fi.LastPresentTime.QuadPart == 0) { Done(); return S_FALSE; }   /* only the mouse moved */
    hr = res->QueryInterface(IID_PPV_ARGS(tex));
    if (FAILED(hr)) { Done(); return hr; }
    return S_OK;
}

void DupCapture::Done() {
    if (held_ && dup_) dup_->ReleaseFrame();
    held_ = false;
}

void DupCapture::Stop() {
    Done();
    dup_.Reset();
}
