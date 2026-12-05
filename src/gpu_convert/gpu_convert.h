/* Scale + BGRA -> NV12 on the GPU with ID3D11VideoProcessor, into a small
 * pool of NV12 textures that is reused (no allocation per frame, no Map()). */
#pragma once
#include "../common/common.h"
#include <d3d11_1.h>

class GpuConvert {
public:
    static const int kMaxSlots = 8;
    HRESULT Init(ID3D11Device *dev, int inW, int inH, int outW, int outH, int fps, int slots);
    /* New capture size (after a mode change). Output textures stay. */
    HRESULT SetInput(int inW, int inH);
    /* Converts src into a free slot; returns the slot (holding 1 reference) or -1 if none is free. */
    int Convert(ID3D11Texture2D *src);
    ID3D11Texture2D *Tex(int slot) const { return tex_[slot].Get(); }
    void Ref(int slot) { InterlockedIncrement(&refs_[slot]); }
    void Unref(int slot) { InterlockedDecrement(&refs_[slot]); }
    int FreeSlots() const;
    void Shutdown();
    int OutW() const { return outW_; }
    int OutH() const { return outH_; }

private:
    HRESULT BuildProcessor();
    ID3D11VideoProcessorInputView *InputView(ID3D11Texture2D *src);

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11VideoDevice> vdev_;
    ComPtr<ID3D11VideoContext> vctx_;
    ComPtr<ID3D11VideoProcessorEnumerator> en_;
    ComPtr<ID3D11VideoProcessor> vp_;
    ComPtr<ID3D11Texture2D> tex_[kMaxSlots];
    ComPtr<ID3D11VideoProcessorOutputView> outView_[kMaxSlots];
    volatile LONG refs_[kMaxSlots] = {};
    int slots_ = 0;
    ComPtr<ID3D11Texture2D> lastSrc_;                 /* input view cache */
    ComPtr<ID3D11VideoProcessorInputView> lastView_;
    bool useCopy_ = false;                            /* capture texture not usable directly: GPU copy first */
    ComPtr<ID3D11Texture2D> copyTex_;
    ComPtr<ID3D11VideoProcessorInputView> copyView_;
    int inW_ = 0, inH_ = 0, outW_ = 0, outH_ = 0, fps_ = 60;
};
