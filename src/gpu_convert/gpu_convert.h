/* Scale + BGRA -> NV12 on the GPU with ID3D11VideoProcessor, into a small
 * pool of NV12 textures that is reused (no allocation per frame, no Map()).
 * The picture keeps its aspect ratio (black bars only if the output size has
 * another shape). Optional mouse pointer: a second video-processor pass
 * blends the pointer over the last image, so a pointer move does not need a
 * new capture. */
#pragma once
#include "../common/common.h"
#include <d3d11_1.h>

class GpuConvert {
public:
    static const int kMaxSlots = 16;
    HRESULT Init(ID3D11Device *dev, int inW, int inH, int outW, int outH, int fps, int slots, bool cursor);
    /* Converts src (content size w x h) into a free slot; returns the slot (1 reference) or -1. */
    int Convert(ID3D11Texture2D *src, int w, int h);
    /* Pointer mode: draws the last image again with the current pointer; slot or -1. */
    int Recompose();
    void SetPointerShape(const BYTE *bgra, int w, int h);
    void SetPointer(bool visible, POINT pos) { ptrVisible_ = visible; ptrPos_ = pos; }
    bool CursorActive() const { return cursor_; }

    ID3D11Texture2D *Tex(int slot) const { return tex_[slot].Get(); }
    void Ref(int slot) { InterlockedIncrement(&refs_[slot]); }
    void Unref(int slot) { InterlockedDecrement(&refs_[slot]); }
    void Shutdown();
    int OutW() const { return outW_; }
    int OutH() const { return outH_; }

private:
    HRESULT BuildScale();
    HRESULT BuildCompose();
    int TakeSlot();
    void SetContentSize(int w, int h);
    ID3D11VideoProcessorInputView *InputView(ID3D11Texture2D *src);

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11VideoDevice> vdev_;
    ComPtr<ID3D11VideoContext> vctx_;
    /* pass 1: capture -> NV12 (scaled) */
    ComPtr<ID3D11VideoProcessorEnumerator> en_;
    ComPtr<ID3D11VideoProcessor> vp_;
    ComPtr<ID3D11Texture2D> tex_[kMaxSlots];
    ComPtr<ID3D11VideoProcessorOutputView> outView_[kMaxSlots];
    volatile LONG refs_[kMaxSlots] = {};
    int slots_ = 0;
    ComPtr<ID3D11Texture2D> lastSrc_;
    ComPtr<ID3D11VideoProcessorInputView> lastView_;
    bool useCopy_ = false;
    ComPtr<ID3D11Texture2D> copyTex_;
    ComPtr<ID3D11VideoProcessorInputView> copyView_;
    /* pass 2 (pointer): base NV12 + pointer -> slot */
    bool cursor_ = false, haveBase_ = false;
    ComPtr<ID3D11Texture2D> base_;
    ComPtr<ID3D11VideoProcessorOutputView> baseOut_;
    ComPtr<ID3D11VideoProcessorEnumerator> cen_;
    ComPtr<ID3D11VideoProcessor> cvp_;
    ComPtr<ID3D11VideoProcessorInputView> baseIn_;
    ComPtr<ID3D11VideoProcessorOutputView> cOut_[kMaxSlots];
    ComPtr<ID3D11Texture2D> ptrTex_;
    ComPtr<ID3D11VideoProcessorInputView> ptrIn_;
    int ptrW_ = 0, ptrH_ = 0;
    bool ptrVisible_ = false;
    POINT ptrPos_ = {};

    int inW_ = 0, inH_ = 0, curW_ = 0, curH_ = 0, outW_ = 0, outH_ = 0, fps_ = 60;
    RECT dst_ = {};
};
