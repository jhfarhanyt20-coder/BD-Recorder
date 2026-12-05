#include "dup_capture.h"
#include <stdlib.h>
#include <string.h>

HRESULT DupCapture::Start(ID3D11Device *dev, IDXGIOutput1 *out) {
    if (held_ && dup_) dup_->ReleaseFrame();
    held_ = false;
    dup_.Reset();
    dev_ = dev;
    out_ = out;
    HRESULT hr = out->DuplicateOutput(dev, &dup_);
    if (FAILED(hr)) return hr;   /* E_ACCESSDENIED on the secure desktop is normal */
    DXGI_OUTDUPL_DESC d;
    dup_->GetDesc(&d);
    w_ = (int)d.ModeDesc.Width;
    h_ = (int)d.ModeDesc.Height;
    ptrChanged_ = true;
    return S_OK;
}

/* Desktop Duplication pointer shapes -> straight-alpha BGRA */
static void ConvertShape(const BYTE *src, const DXGI_OUTDUPL_POINTER_SHAPE_INFO &si, BYTE *dst, int *ow, int *oh) {
    int w = (int)si.Width;
    if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        int h = (int)si.Height / 2;   /* AND mask, then XOR mask */
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int a = (src[y * si.Pitch + x / 8] >> (7 - x % 8)) & 1;
                int xo = (src[(y + h) * si.Pitch + x / 8] >> (7 - x % 8)) & 1;
                BYTE *p = dst + ((size_t)y * w + x) * 4;
                if (a && !xo) { p[0] = p[1] = p[2] = p[3] = 0; }               /* transparent */
                else if (!a && !xo) { p[0] = p[1] = p[2] = 0; p[3] = 255; }    /* black */
                else if (!a && xo) { p[0] = p[1] = p[2] = 255; p[3] = 255; }   /* white */
                else { p[0] = p[1] = p[2] = 0; p[3] = 200; }                   /* invert: show dark */
            }
        *ow = w; *oh = h;
        return;
    }
    int h = (int)si.Height;
    for (int y = 0; y < h; y++) {
        const BYTE *row = src + (size_t)y * si.Pitch;
        BYTE *out = dst + (size_t)y * w * 4;
        for (int x = 0; x < w; x++) {
            const BYTE *s = row + x * 4;
            BYTE *p = out + x * 4;
            p[0] = s[0]; p[1] = s[1]; p[2] = s[2];
            if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) p[3] = s[3];
            else p[3] = s[3] ? ((s[0] | s[1] | s[2]) ? 255 : 0) : 255;   /* masked colour: mask 0xFF = XOR */
        }
    }
    *ow = w; *oh = h;
}

void DupCapture::ReadPointer(const DXGI_OUTDUPL_FRAME_INFO &fi) {
    if (fi.LastMouseUpdateTime.QuadPart != 0) {
        bool vis = fi.PointerPosition.Visible != FALSE;
        POINT p = fi.PointerPosition.Position;
        if (vis != ptrVisible_ || p.x != ptrPos_.x || p.y != ptrPos_.y) ptrChanged_ = true;
        ptrVisible_ = vis;
        if (vis) ptrPos_ = p;
    }
    if (fi.PointerShapeBufferSize > 0) {
        if (fi.PointerShapeBufferSize > rawCap_) {
            free(raw_);
            raw_ = (BYTE *)malloc(fi.PointerShapeBufferSize);
            rawCap_ = raw_ ? fi.PointerShapeBufferSize : 0;
        }
        UINT got = 0;
        DXGI_OUTDUPL_POINTER_SHAPE_INFO si = {};
        if (raw_ && SUCCEEDED(dup_->GetFramePointerShape(rawCap_, raw_, &got, &si)) && si.Width <= 256 && si.Height <= 512) {
            free(shape_);
            shape_ = (BYTE *)malloc((size_t)si.Width * si.Height * 4);
            if (shape_) {
                ConvertShape(raw_, si, shape_, &shapeW_, &shapeH_);
                shapeNew_ = true;
                ptrChanged_ = true;
            }
        }
    }
}

bool DupCapture::TakePointerShape(BYTE **bgra, int *w, int *h) {
    if (!shapeNew_ || !shape_) return false;
    shapeNew_ = false;
    *bgra = shape_;
    *w = shapeW_;
    *h = shapeH_;
    return true;
}

HRESULT DupCapture::Next(ID3D11Texture2D **tex, int *w, int *h, UINT timeoutMs) {
    *tex = nullptr;
    if (!dup_) return E_UNEXPECTED;
    if (held_) Done();
    DXGI_OUTDUPL_FRAME_INFO fi;
    ComPtr<IDXGIResource> res;
    /* keep timeoutMs 0 here: waiting inside AcquireNextFrame holds the D3D11 device lock */
    HRESULT hr = dup_->AcquireNextFrame(timeoutMs, &fi, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return S_FALSE;
    if (FAILED(hr)) return hr;
    held_ = true;
    ReadPointer(fi);
    if (fi.LastPresentTime.QuadPart == 0) { Done(); return S_FALSE; }   /* only the mouse moved */
    hr = res->QueryInterface(IID_PPV_ARGS(tex));
    if (FAILED(hr)) { Done(); return hr; }
    *w = w_;
    *h = h_;
    return S_OK;
}

void DupCapture::Done() {
    if (held_ && dup_) dup_->ReleaseFrame();
    held_ = false;
}

void DupCapture::Stop() {
    Done();
    dup_.Reset();
    free(raw_); raw_ = nullptr; rawCap_ = 0;
    free(shape_); shape_ = nullptr; shapeNew_ = false;
}
