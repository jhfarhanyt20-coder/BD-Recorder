#include "gpu_convert.h"
#include "../settings/settings.h"

static HRESULT MakeNv12(ID3D11Device *dev, int w, int h, ID3D11Texture2D **t) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_VIDEO_ENCODER;
    HRESULT hr = dev->CreateTexture2D(&td, nullptr, t);
    if (FAILED(hr)) {
        td.BindFlags &= ~D3D11_BIND_VIDEO_ENCODER;   /* older drivers */
        hr = dev->CreateTexture2D(&td, nullptr, t);
    }
    return hr;
}

static void SetSpaces(ID3D11VideoContext *vctx, ID3D11VideoProcessor *vp, UINT stream, bool inRgb) {
    ComPtr<ID3D11VideoContext1> v1;
    if (SUCCEEDED(vctx->QueryInterface(IID_PPV_ARGS(&v1)))) {
        v1->VideoProcessorSetStreamColorSpace1(vp, stream, inRgb ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                                                                  : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
        v1->VideoProcessorSetOutputColorSpace1(vp, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in = {}, out = {};
        in.RGB_Range = 0;
        in.YCbCr_Matrix = 1;
        in.Nominal_Range = inRgb ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        out.YCbCr_Matrix = 1;
        out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        vctx->VideoProcessorSetStreamColorSpace(vp, stream, &in);
        vctx->VideoProcessorSetOutputColorSpace(vp, &out);
    }
}

static void StreamDefaults(ID3D11VideoContext *vctx, ID3D11VideoProcessor *vp, UINT s) {
    vctx->VideoProcessorSetStreamFrameFormat(vp, s, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vctx->VideoProcessorSetStreamAutoProcessingMode(vp, s, FALSE);
    vctx->VideoProcessorSetStreamOutputRate(vp, s, D3D11_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL, FALSE, nullptr);
}

HRESULT GpuConvert::Init(ID3D11Device *dev, int inW, int inH, int outW, int outH, int fps, int slots, bool cursor) {
    Shutdown();
    dev_ = dev;
    dev->GetImmediateContext(&ctx_);
    HR_RET(dev->QueryInterface(IID_PPV_ARGS(&vdev_)));
    HR_RET(ctx_->QueryInterface(IID_PPV_ARGS(&vctx_)));
    outW_ = outW & ~1;
    outH_ = outH & ~1;
    fps_ = fps;
    slots_ = slots > kMaxSlots ? kMaxSlots : slots;
    for (int i = 0; i < slots_; i++) { HR_RET(MakeNv12(dev, outW_, outH_, &tex_[i])); refs_[i] = 0; }
    inW_ = inW;
    inH_ = inH;
    HR_RET(BuildScale());
    if (cursor) {
        HRESULT hr = BuildCompose();
        cursor_ = SUCCEEDED(hr);
        if (!cursor_) LogF("Mouse pointer drawing not available on this GPU (hr=0x%08lX); recording without it", (unsigned long)hr);
    }
    return S_OK;
}

HRESULT GpuConvert::BuildScale() {
    vp_.Reset();
    en_.Reset();
    for (int i = 0; i < kMaxSlots; i++) outView_[i].Reset();
    baseOut_.Reset();
    lastSrc_.Reset(); lastView_.Reset(); copyTex_.Reset(); copyView_.Reset();
    useCopy_ = false;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = inW_;
    cd.InputHeight = inH_;
    cd.OutputWidth = outW_;
    cd.OutputHeight = outH_;
    cd.InputFrameRate = { (UINT)fps_, 1 };
    cd.OutputFrameRate = { (UINT)fps_, 1 };
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    HR_RET(vdev_->CreateVideoProcessorEnumerator(&cd, &en_));
    HR_RET(vdev_->CreateVideoProcessor(en_.Get(), 0, &vp_));
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov = {};
    ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    for (int i = 0; i < slots_; i++) HR_RET(vdev_->CreateVideoProcessorOutputView(tex_[i].Get(), en_.Get(), &ov, &outView_[i]));
    if (base_) HR_RET(vdev_->CreateVideoProcessorOutputView(base_.Get(), en_.Get(), &ov, &baseOut_));

    StreamDefaults(vctx_.Get(), vp_.Get(), 0);
    RECT full = { 0, 0, outW_, outH_ };
    vctx_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &full);
    D3D11_VIDEO_COLOR black = {};
    black.YCbCr = { 0.0625f, 0.5f, 0.5f, 1.0f };   /* studio-range black for any bars */
    vctx_->VideoProcessorSetOutputBackgroundColor(vp_.Get(), TRUE, &black);
    SetSpaces(vctx_.Get(), vp_.Get(), 0, true);
    curW_ = curH_ = 0;
    SetContentSize(inW_, inH_);
    return S_OK;
}

HRESULT GpuConvert::BuildCompose() {
    HR_RET(MakeNv12(dev_.Get(), outW_, outH_, &base_));
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov = {};
    ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    HR_RET(vdev_->CreateVideoProcessorOutputView(base_.Get(), en_.Get(), &ov, &baseOut_));

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = outW_;
    cd.InputHeight = outH_;
    cd.OutputWidth = outW_;
    cd.OutputHeight = outH_;
    cd.InputFrameRate = { (UINT)fps_, 1 };
    cd.OutputFrameRate = { (UINT)fps_, 1 };
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    HR_RET(vdev_->CreateVideoProcessorEnumerator(&cd, &cen_));
    D3D11_VIDEO_PROCESSOR_CAPS caps = {};
    HR_RET(cen_->GetVideoProcessorCaps(&caps));
    if (caps.MaxInputStreams < 2 || !(caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ALPHA_STREAM)) return E_NOTIMPL;
    HR_RET(vdev_->CreateVideoProcessor(cen_.Get(), 0, &cvp_));
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv = {};
    iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    HR_RET(vdev_->CreateVideoProcessorInputView(base_.Get(), cen_.Get(), &iv, &baseIn_));
    for (int i = 0; i < slots_; i++) HR_RET(vdev_->CreateVideoProcessorOutputView(tex_[i].Get(), cen_.Get(), &ov, &cOut_[i]));

    ID3D11VideoProcessor *vp = cvp_.Get();
    StreamDefaults(vctx_.Get(), vp, 0);
    StreamDefaults(vctx_.Get(), vp, 1);
    RECT full = { 0, 0, outW_, outH_ };
    vctx_->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &full);
    vctx_->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &full);
    vctx_->VideoProcessorSetOutputTargetRect(vp, TRUE, &full);
    vctx_->VideoProcessorSetStreamAlpha(vp, 1, TRUE, 1.0f);   /* uses the pointer's own alpha */
    SetSpaces(vctx_.Get(), vp, 0, false);
    SetSpaces(vctx_.Get(), vp, 1, true);
    return S_OK;
}

void GpuConvert::SetContentSize(int w, int h) {
    if (w == curW_ && h == curH_) return;
    curW_ = w;
    curH_ = h;
    RECT src = { 0, 0, w, h };
    FitRect(w, h, outW_, outH_, &dst_);
    vctx_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &src);
    vctx_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dst_);
}

ID3D11VideoProcessorInputView *GpuConvert::InputView(ID3D11Texture2D *src) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv = {};
    iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (!useCopy_) {
        if (src == lastSrc_.Get()) return lastView_.Get();
        ComPtr<ID3D11VideoProcessorInputView> v;
        if (SUCCEEDED(vdev_->CreateVideoProcessorInputView(src, en_.Get(), &iv, &v))) {
            lastSrc_ = src;
            lastView_ = v;
            return lastView_.Get();
        }
        useCopy_ = true;
        LogF("Capture texture cannot feed the video processor directly; using a GPU copy");
    }
    D3D11_TEXTURE2D_DESC d;
    src->GetDesc(&d);
    if (copyTex_) {
        D3D11_TEXTURE2D_DESC c;
        copyTex_->GetDesc(&c);
        if (c.Width != d.Width || c.Height != d.Height) { copyTex_.Reset(); copyView_.Reset(); }
    }
    if (!copyTex_) {
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = 0;
        d.CPUAccessFlags = 0;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.MipLevels = 1;
        d.ArraySize = 1;
        if (FAILED(dev_->CreateTexture2D(&d, nullptr, &copyTex_))) return nullptr;
        if (FAILED(vdev_->CreateVideoProcessorInputView(copyTex_.Get(), en_.Get(), &iv, &copyView_))) return nullptr;
    }
    ctx_->CopyResource(copyTex_.Get(), src);   /* GPU to GPU */
    return copyView_.Get();
}

int GpuConvert::TakeSlot() {
    for (int i = 0; i < slots_; i++)
        if (InterlockedCompareExchange(&refs_[i], 1, 0) == 0) return i;
    return -1;
}

int GpuConvert::Convert(ID3D11Texture2D *src, int w, int h) {
    D3D11_TEXTURE2D_DESC d;
    src->GetDesc(&d);
    if ((int)d.Width != inW_ || (int)d.Height != inH_) {
        /* capture size changed (mode change, window resize) */
        inW_ = (int)d.Width;
        inH_ = (int)d.Height;
        if (FAILED(BuildScale())) return -1;
    }
    SetContentSize(w, h);
    ID3D11VideoProcessorInputView *view = InputView(src);
    if (!view) return -1;
    D3D11_VIDEO_PROCESSOR_STREAM st = {};
    st.Enable = TRUE;
    st.pInputSurface = view;
    if (cursor_) {
        HRESULT hr = vctx_->VideoProcessorBlt(vp_.Get(), baseOut_.Get(), 0, 1, &st);
        if (FAILED(hr)) { LogF("VideoProcessorBlt failed: hr=0x%08lX", (unsigned long)hr); return -1; }
        haveBase_ = true;
        return Recompose();
    }
    int slot = TakeSlot();
    if (slot < 0) return -1;
    HRESULT hr = vctx_->VideoProcessorBlt(vp_.Get(), outView_[slot].Get(), 0, 1, &st);
    if (FAILED(hr)) {
        LogF("VideoProcessorBlt failed: hr=0x%08lX", (unsigned long)hr);
        Unref(slot);
        return -1;
    }
    return slot;
}

void GpuConvert::SetPointerShape(const BYTE *bgra, int w, int h) {
    if (!cursor_ || w <= 0 || h <= 0) return;
    if (w != ptrW_ || h != ptrH_ || !ptrTex_) {
        ptrTex_.Reset();
        ptrIn_.Reset();
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &ptrTex_))) return;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv = {};
        iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        if (FAILED(vdev_->CreateVideoProcessorInputView(ptrTex_.Get(), cen_.Get(), &iv, &ptrIn_))) { ptrTex_.Reset(); return; }
        ptrW_ = w;
        ptrH_ = h;
    }
    ctx_->UpdateSubresource(ptrTex_.Get(), 0, nullptr, bgra, w * 4, 0);
}

int GpuConvert::Recompose() {
    if (!cursor_ || !haveBase_) return -1;
    int slot = TakeSlot();
    if (slot < 0) return -1;
    D3D11_VIDEO_PROCESSOR_STREAM st[2] = {};
    st[0].Enable = TRUE;
    st[0].pInputSurface = baseIn_.Get();
    UINT n = 1;
    if (ptrVisible_ && ptrIn_ && curW_ > 0 && curH_ > 0) {
        /* pointer position: captured-image pixels -> output pixels */
        double sx = (double)(dst_.right - dst_.left) / curW_, sy = (double)(dst_.bottom - dst_.top) / curH_;
        double x0 = dst_.left + ptrPos_.x * sx, y0 = dst_.top + ptrPos_.y * sy;
        double x1 = x0 + ptrW_ * sx, y1 = y0 + ptrH_ * sy;
        RECT s = { 0, 0, ptrW_, ptrH_ };
        /* clip to the picture: cut the same share off the pointer image */
        if (x0 < dst_.left) { s.left = (LONG)((dst_.left - x0) / sx); x0 = dst_.left; }
        if (y0 < dst_.top) { s.top = (LONG)((dst_.top - y0) / sy); y0 = dst_.top; }
        if (x1 > dst_.right) { s.right = ptrW_ - (LONG)((x1 - dst_.right) / sx); x1 = dst_.right; }
        if (y1 > dst_.bottom) { s.bottom = ptrH_ - (LONG)((y1 - dst_.bottom) / sy); y1 = dst_.bottom; }
        RECT d = { (LONG)x0, (LONG)y0, (LONG)x1, (LONG)y1 };
        if (s.right > s.left && s.bottom > s.top && d.right > d.left && d.bottom > d.top) {
            vctx_->VideoProcessorSetStreamSourceRect(cvp_.Get(), 1, TRUE, &s);
            vctx_->VideoProcessorSetStreamDestRect(cvp_.Get(), 1, TRUE, &d);
            st[1].Enable = TRUE;
            st[1].pInputSurface = ptrIn_.Get();
            n = 2;
        }
    }
    HRESULT hr = vctx_->VideoProcessorBlt(cvp_.Get(), cOut_[slot].Get(), 0, n, st);
    if (FAILED(hr)) {
        LogF("Pointer blend failed (hr=0x%08lX); recording without the pointer", (unsigned long)hr);
        cursor_ = false;
        /* the base already holds the picture: copy it so this frame is not lost */
        ctx_->CopyResource(tex_[slot].Get(), base_.Get());
    }
    return slot;
}

void GpuConvert::Shutdown() {
    lastView_.Reset(); lastSrc_.Reset(); copyView_.Reset(); copyTex_.Reset();
    for (int i = 0; i < kMaxSlots; i++) { outView_[i].Reset(); cOut_[i].Reset(); tex_[i].Reset(); refs_[i] = 0; }
    ptrIn_.Reset(); ptrTex_.Reset(); baseIn_.Reset(); baseOut_.Reset(); base_.Reset();
    cvp_.Reset(); cen_.Reset(); vp_.Reset(); en_.Reset(); vctx_.Reset(); vdev_.Reset(); ctx_.Reset(); dev_.Reset();
    slots_ = 0; cursor_ = false; haveBase_ = false; ptrW_ = ptrH_ = 0;
}
