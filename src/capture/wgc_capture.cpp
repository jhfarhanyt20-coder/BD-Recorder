/* Built with /EHsc (C++/WinRT uses exceptions); nothing throws out of this file. */
#include "wgc_capture.h"
#include <dxgi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wd3d = winrt::Windows::Graphics::DirectX::Direct3D11;
using winrt::Windows::Graphics::DirectX::DirectXPixelFormat;
using winrt::Windows::Graphics::SizeInt32;

struct WgcState {
    wd3d::IDirect3DDevice dev{ nullptr };
    wgc::GraphicsCaptureItem item{ nullptr };
    wgc::Direct3D11CaptureFramePool pool{ nullptr };
    wgc::GraphicsCaptureSession session{ nullptr };
    wgc::Direct3D11CaptureFrame frame{ nullptr };
    winrt::event_token closedToken{}, frameToken{};
    HANDLE frameEvt = nullptr;   /* set by FrameArrived: Next() waits on it instead of polling */
    SizeInt32 size{};
    volatile LONG closed = 0;
};

bool WgcCapture::Supported() {
    try {
        return wgc::GraphicsCaptureSession::IsSupported();
    } catch (...) {
        return false;
    }
}

HRESULT WgcCapture::Start(ID3D11Device *dev, HWND window, bool cursor) {
    Stop();
    dev_ = dev;
    hwnd_ = window;
    cursor_ = cursor;
    if (!IsWindow(window)) return E_INVALIDARG;
    WgcState *s = new WgcState();
    try {
        ComPtr<IDXGIDevice> dx;
        if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&dx)))) { delete s; return E_NOINTERFACE; }
        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dx.Get(), insp.put()));
        s->dev = insp.as<wd3d::IDirect3DDevice>();

        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForWindow(window, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(s->item)));
        s->closedToken = s->item.Closed([s](auto &&, auto &&) { InterlockedExchange(&s->closed, 1); });
        s->size = s->item.Size();
        s->pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(s->dev, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, s->size);
        s->frameEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE evt = s->frameEvt;
        s->frameToken = s->pool.FrameArrived([evt](auto &&, auto &&) { SetEvent(evt); });
        s->session = s->pool.CreateCaptureSession(s->item);
        try { s->session.IsCursorCaptureEnabled(cursor); } catch (...) {}   /* Windows 10 2004+ */
        try { s->session.IsBorderRequired(false); } catch (...) {}          /* Windows 11 only */
        s->session.StartCapture();
    } catch (winrt::hresult_error const &e) {
        HRESULT hr = e.code();
        LogF("Window capture failed: hr=0x%08lX", (unsigned long)hr);
        if (s->frameEvt) CloseHandle(s->frameEvt);
        delete s;
        return hr;
    } catch (...) {
        if (s->frameEvt) CloseHandle(s->frameEvt);
        delete s;
        return E_FAIL;
    }
    s_ = s;
    return S_OK;
}

HRESULT WgcCapture::Next(ID3D11Texture2D **tex, int *w, int *h, UINT timeoutMs) {
    *tex = nullptr;
    if (!s_) return E_UNEXPECTED;
    if (s_->closed) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
    try {
        Done();
        if (timeoutMs) WaitForSingleObject(s_->frameEvt, timeoutMs);
        /* take the newest frame, drop older ones */
        wgc::Direct3D11CaptureFrame f{ nullptr };
        for (;;) {
            auto n = s_->pool.TryGetNextFrame();
            if (!n) break;
            if (f) f.Close();
            f = n;
        }
        if (!f) return S_FALSE;
        SizeInt32 cs = f.ContentSize();
        if (cs.Width != s_->size.Width || cs.Height != s_->size.Height) {
            /* window resized: next frames come in the new size */
            s_->size = cs;
            s_->pool.Recreate(s_->dev, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, cs);
        }
        auto access = f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        HRESULT hr = access->GetInterface(IID_PPV_ARGS(tex));
        if (FAILED(hr)) { f.Close(); return hr; }
        D3D11_TEXTURE2D_DESC d;
        (*tex)->GetDesc(&d);
        *w = cs.Width < (int)d.Width ? cs.Width : (int)d.Width;
        *h = cs.Height < (int)d.Height ? cs.Height : (int)d.Height;
        *w &= ~1;
        *h &= ~1;
        if (*w < 2 || *h < 2) { (*tex)->Release(); *tex = nullptr; f.Close(); return S_FALSE; }   /* minimised */
        s_->frame = f;
        return S_OK;
    } catch (winrt::hresult_error const &e) {
        return e.code();
    } catch (...) {
        return E_FAIL;
    }
}

void WgcCapture::Done() {
    if (!s_ || !s_->frame) return;
    try { s_->frame.Close(); } catch (...) {}
    s_->frame = nullptr;
}

HRESULT WgcCapture::Restart() {
    if (!dev_ || !IsWindow(hwnd_)) return E_FAIL;
    ComPtr<ID3D11Device> d = dev_;
    return Start(d.Get(), hwnd_, cursor_);
}

void WgcCapture::Size(int *w, int *h) const {
    *w = s_ ? s_->size.Width & ~1 : 0;
    *h = s_ ? s_->size.Height & ~1 : 0;
}

bool WgcCapture::Ended() { return !s_ || s_->closed || !IsWindow(hwnd_); }

void WgcCapture::Stop() {
    if (!s_) return;
    try {
        Done();
        if (s_->session) s_->session.Close();
        if (s_->pool) s_->pool.Close();
        if (s_->pool) s_->pool.FrameArrived(s_->frameToken);
        if (s_->item) s_->item.Closed(s_->closedToken);
    } catch (...) {}
    if (s_->frameEvt) CloseHandle(s_->frameEvt);
    delete s_;
    s_ = nullptr;
}
