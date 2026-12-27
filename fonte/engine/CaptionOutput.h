#pragma once
#include <dxgi1_6.h>

// UI-thread only. The caption HWND already clips the black backing to the
// requested outline/shadow. Keep the video swap chain and metadata untouched.
struct CaptionOutput {
    HMONITOR monitor = nullptr;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IDXGISwapChain1> chain;
    UINT width = 0, height = 0;
    float peak = 0;
    bool hdr = false;
    std::vector<_Float16> pixels;

    HRESULT detect(HWND hwnd) {
        monitor = MonitorFromWindow(GetAncestor(hwnd, GA_ROOT), MONITOR_DEFAULTTONEAREST);
        CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
            ComPtr<IDXGIOutput> output;
            for (UINT j = 0; adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf()) == S_OK; ++j) {
                ComPtr<IDXGIOutput6> current;
                DXGI_OUTPUT_DESC1 desc{};
                if (FAILED(output.As(&current)) || FAILED(current->GetDesc1(&desc)) || desc.Monitor != monitor)
                    continue;
                peak = desc.MaxLuminance;
                hdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                return S_OK;
            }
        }
        return S_FALSE;
    }
    HRESULT init(HWND hwnd, UINT w, UINT h) {
        CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
        ComPtr<IDXGIDevice> dx;
        CHECK(device.As(&dx));
        CHECK(DCompositionCreateDevice(dx.Get(), IID_PPV_ARGS(&composition)));
        CHECK(composition->CreateTargetForHwnd(hwnd, TRUE, &target));
        CHECK(composition->CreateVisual(&visual));
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = width = w;
        desc.Height = height = h;
        desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        CHECK(factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &chain));
        CHECK(visual->SetContent(chain.Get()));
        return target->SetRoot(visual.Get());
    }
    HRESULT draw(HWND hwnd, const BYTE *src, int stride, UINT w, UINT h, int nits) {
        if (!chain) {
            CHECK(init(hwnd,w,h));
        } else if (w != width || h != height) {
            CHECK(chain->ResizeBuffers(0,w,h,DXGI_FORMAT_UNKNOWN,0));
            width = w;
            height = h;
        }
        // FP16 composition defaults to linear scRGB. 1.0 is 80 nits in HDR.
        float white = peak > 0 ? std::min(float(nits),peak) : float(nits);
        _Float16 lut[256];
        for (int i=0; i<256; ++i) {
            float c = i / 255.f;
            lut[i] = (c <= .04045f ? c / 12.92f : std::pow((c+.055f)/1.055f,2.4f)) * white / 80.f;
        }
        pixels.resize(size_t(w)*h*4);
        auto dst = pixels.data();
        for (UINT y=0; y<h; ++y, src+=stride) {
            for (UINT x=0; x<w; ++x) {
                *dst++ = lut[src[4*x+2]];
                *dst++ = lut[src[4*x+1]];
                *dst++ = lut[src[4*x]];
                *dst++ = 1;
            }
        }
        ComPtr<ID3D11Texture2D> buffer;
        CHECK(chain->GetBuffer(0,IID_PPV_ARGS(&buffer)));
        context->UpdateSubresource(buffer.Get(),0,nullptr,pixels.data(),w*8,0);
        CHECK(chain->Present(0,0));
        return composition->Commit();
    }
};

API void FreeCaptionOutput(CaptionOutput *p) { delete p; }

API int CaptionHDR(CaptionOutput **slot, HWND hwnd) {
    auto p = *slot;
    if (!p || !p->factory || !p->factory->IsCurrent() ||
        p->monitor != MonitorFromWindow(GetAncestor(hwnd,GA_ROOT),MONITOR_DEFAULTTONEAREST)) {
        delete p;
        *slot = p = new (std::nothrow) CaptionOutput;
        if (p) p->detect(hwnd);
        return p && p->hdr ? 2 : 0;
    }
    return p && p->hdr;
}

API int DrawCaptionHDR(CaptionOutput *p, HWND hwnd, const BYTE *src, int stride, UINT w, UINT h, int nits) {
    if (!p || !p->hdr || !src || !w || !h || w>16384 || h>16384 || stride<int(w*4)) return 0;
    try {
        nits = std::clamp(nits,100,1000);
        if (FAILED(p->draw(hwnd,src,stride,w,h,nits))) return 0;
        return p->peak > 0 && p->peak < nits ? int(std::round(p->peak)) : nits;
    } catch (...) { return 0; }
}
