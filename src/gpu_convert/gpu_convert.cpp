#include "gpu_convert.h"
#include "../settings/settings.h"

HRESULT GpuConvert::Init(ID3D11Device *dev, int inW, int inH, int outW, int outH, int fps, int slots) {
    Shutdown();
    dev_ = dev;
    dev->GetImmediateContext(&ctx_);
    HR_RET(dev->QueryInterface(IID_PPV_ARGS(&vdev_)));
    HR_RET(ctx_->QueryInterface(IID_PPV_ARGS(&vctx_)));
    outW_ = outW & ~1;
    outH_ = outH & ~1;
    fps_ = fps;
    slots_ = slots > kMaxSlots ? kMaxSlots : slots;

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = outW_;
    td.Height = outH_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_VIDEO_ENCODER;
    for (int i = 0; i < slots_; i++) {
        HRESULT hr = dev->CreateTexture2D(&td, nullptr, &tex_[i]);
        if (FAILED(hr) && (td.BindFlags & D3D11_BIND_VIDEO_ENCODER)) {
            td.BindFlags &= ~D3D11_BIND_VIDEO_ENCODER;   /* older drivers */
            hr = dev->CreateTexture2D(&td, nullptr, &tex_[i]);
        }
        HR_RET(hr);
        refs_[i] = 0;
    }
    return SetInput(inW, inH);
}

HRESULT GpuConvert::SetInput(int inW, int inH) {
    inW_ = inW;
    inH_ = inH;
    lastSrc_.Reset();
    lastView_.Reset();
    copyTex_.Reset();
    copyView_.Reset();
    useCopy_ = false;
    return BuildProcessor();
}

HRESULT GpuConvert::BuildProcessor() {
    vp_.Reset();
    en_.Reset();
    for (int i = 0; i < kMaxSlots; i++) outView_[i].Reset();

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

    ID3D11VideoProcessor *vp = vp_.Get();
    vctx_->VideoProcessorSetStreamFrameFormat(vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vctx_->VideoProcessorSetStreamAutoProcessingMode(vp, 0, FALSE);
    vctx_->VideoProcessorSetStreamOutputRate(vp, 0, D3D11_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL, FALSE, nullptr);
    RECT src = { 0, 0, inW_, inH_ }, dst, full = { 0, 0, outW_, outH_ };
    FitRect(inW_, inH_, outW_, outH_, &dst);
    vctx_->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &src);
    vctx_->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dst);
    vctx_->VideoProcessorSetOutputTargetRect(vp, TRUE, &full);
    D3D11_VIDEO_COLOR black = {};
    black.YCbCr = { 0.0625f, 0.5f, 0.5f, 1.0f };   /* studio-range black for the bars */
    vctx_->VideoProcessorSetOutputBackgroundColor(vp, TRUE, &black);

    /* Desktop = full-range sRGB; output = BT.709 limited range (what the MP4 says it is). */
    ComPtr<ID3D11VideoContext1> v1;
    if (SUCCEEDED(vctx_.As(&v1))) {
        v1->VideoProcessorSetStreamColorSpace1(vp, 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        v1->VideoProcessorSetOutputColorSpace1(vp, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in = {}, out = {};
        in.RGB_Range = 0;
        out.YCbCr_Matrix = 1;
        out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        vctx_->VideoProcessorSetStreamColorSpace(vp, 0, &in);
        vctx_->VideoProcessorSetOutputColorSpace(vp, &out);
    }
    return S_OK;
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
    if (!copyTex_) {
        D3D11_TEXTURE2D_DESC d;
        src->GetDesc(&d);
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

int GpuConvert::Convert(ID3D11Texture2D *src) {
    int slot = -1;
    for (int i = 0; i < slots_; i++)
        if (InterlockedCompareExchange(&refs_[i], 1, 0) == 0) { slot = i; break; }
    if (slot < 0) return -1;
    ID3D11VideoProcessorInputView *view = InputView(src);
    if (!view) { Unref(slot); return -1; }
    D3D11_VIDEO_PROCESSOR_STREAM st = {};
    st.Enable = TRUE;
    st.pInputSurface = view;
    HRESULT hr = vctx_->VideoProcessorBlt(vp_.Get(), outView_[slot].Get(), 0, 1, &st);
    if (FAILED(hr)) {
        LogF("VideoProcessorBlt failed: hr=0x%08lX", (unsigned long)hr);
        Unref(slot);
        return -1;
    }
    return slot;
}

int GpuConvert::FreeSlots() const {
    int n = 0;
    for (int i = 0; i < slots_; i++) if (refs_[i] == 0) n++;
    return n;
}

void GpuConvert::Shutdown() {
    lastView_.Reset(); lastSrc_.Reset(); copyView_.Reset(); copyTex_.Reset();
    for (int i = 0; i < kMaxSlots; i++) { outView_[i].Reset(); tex_[i].Reset(); refs_[i] = 0; }
    vp_.Reset(); en_.Reset(); vctx_.Reset(); vdev_.Reset(); ctx_.Reset(); dev_.Reset();
    slots_ = 0;
}
