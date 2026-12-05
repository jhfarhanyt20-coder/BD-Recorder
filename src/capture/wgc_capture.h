/* One-window capture with Windows.Graphics.Capture (Windows 10 1903+).
 * Works for DirectX and OpenGL windows (BlueStacks) even when other windows
 * cover them. Windows draws the cursor itself (Windows 10 2004+). On Windows 10
 * a thin yellow border shows around the captured window; Windows 11 hides it. */
#pragma once
#include "capture.h"

struct WgcState;

class WgcCapture : public ICapture {
public:
    ~WgcCapture() { Stop(); }
    static bool Supported();
    HRESULT Start(ID3D11Device *dev, HWND window, bool cursor);
    HRESULT Next(ID3D11Texture2D **tex, int *w, int *h, UINT timeoutMs) override;
    void Done() override;
    HRESULT Restart() override;
    void Stop() override;
    bool Ended() override;
    void Size(int *w, int *h) const;   /* window size when capture started */

private:
    WgcState *s_ = nullptr;
    ComPtr<ID3D11Device> dev_;
    HWND hwnd_ = nullptr;
    bool cursor_ = true;
};
