/* gpu_load <seconds> [heaviness]: keeps the GPU busy like a game, to reproduce
 * recording problems under load. A window in the middle of the screen draws a
 * heavy pixel shader as fast as it can (no vsync) and prints its own FPS.
 * heaviness: loop count in the shader (default 200; higher = heavier). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdio.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")

static const char *kShader =
    "cbuffer C : register(b0) { float t; int loops; float2 pad; };\n"
    "float4 vs(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "float4 ps(float4 pos : SV_Position) : SV_Target {\n"
    "  float2 uv = pos.xy / 400.0; float3 c = 0;\n"
    "  for (int i = 0; i < loops; i++) { uv = float2(sin(uv.y * 1.7 + t), cos(uv.x * 1.3 - t)) + uv * 0.5; c += abs(float3(uv, uv.x * uv.y)) * 0.01; }\n"
    "  return float4(frac(c), 1); }\n";

static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

int wmain(int argc, wchar_t **argv) {
    int seconds = argc > 1 ? _wtoi(argv[1]) : 20, loops = argc > 2 ? _wtoi(argv[2]) : 200;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"GpuLoad";
    RegisterClassW(&wc);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int W = sw * 2 / 3, H = sh * 2 / 3;
    HWND hwnd = CreateWindowExW(0, L"GpuLoad", L"GPU load test", WS_POPUP | WS_VISIBLE, (sw - W) / 2, (sh - H) / 2, W, H, nullptr, nullptr, inst, nullptr);

    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = W;
    sd.BufferDesc.Height = H;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain *sc;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx))) return 1;
    ID3D11Texture2D *bb;
    sc->GetBuffer(0, IID_PPV_ARGS(&bb));
    ID3D11RenderTargetView *rtv;
    dev->CreateRenderTargetView(bb, nullptr, &rtv);
    ID3DBlob *vsb, *psb, *err;
    if (FAILED(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, &err))) return 2;
    if (FAILED(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, &err))) return 3;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    D3D11_BUFFER_DESC bd = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    ID3D11Buffer *cb;
    dev->CreateBuffer(&bd, nullptr, &cb);
    D3D11_VIEWPORT vp = { 0, 0, (float)W, (float)H, 0, 1 };

    ULONGLONG start = GetTickCount64(), lastPrint = start;
    long frames = 0, total = 0;
    MSG msg;
    while (GetTickCount64() - start < (ULONGLONG)seconds * 1000) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        struct { float t; int loops; float pad[2]; } c = { (GetTickCount64() - start) / 1000.0f, loops, { 0, 0 } };
        ctx->UpdateSubresource(cb, 0, nullptr, &c, 0, 0);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &cb);
        ctx->Draw(3, 0);
        sc->Present(0, 0);
        frames++;
        total++;
        if (GetTickCount64() - lastPrint >= 1000) {
            printf("load fps %ld\n", frames);
            frames = 0;
            lastPrint = GetTickCount64();
        }
    }
    printf("average load fps %.1f\n", total * 1000.0 / (GetTickCount64() - start));
    return 0;
}
