#include "ui/D2DResources.h"

#include <cstdio>
#include <iterator>

namespace deskgrid::ui {

namespace {
std::string FmtHr(const char* step, HRESULT hr) {
    char buf[160];
    snprintf(buf, sizeof(buf), "%s failed: hr=0x%08X", step, static_cast<unsigned>(hr));
    return buf;
}
} // namespace

bool D2DResources::Initialize() {
    if (!CreateDeviceIndependentResources()) {
        return false;
    }
    return CreateDeviceResources();
}

void D2DResources::Shutdown() {
    dcompDevice_.Reset();
    uploadContext_.Reset();
    d2dDevice_.Reset();
    dxgiFactory_.Reset();
    dxgiDevice_.Reset();
    d3dDevice_.Reset();
    hintFormat_.Reset();
    labelFormat_.Reset();
    titleFormat_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();
}

bool D2DResources::CreateDeviceIndependentResources() {
    D2D1_FACTORY_OPTIONS opts{};
    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory1),
        &opts,
        reinterpret_cast<void**>(d2dFactory_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) {
        lastError_ = FmtHr("D2D1CreateFactory", hr);
        return false;
    }

    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwriteFactory_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) {
        lastError_ = FmtHr("DWriteCreateFactory", hr);
        return false;
    }

    // Modern Win11 UI font stack (Microsoft YaHei UI covers crisp CJK + Latin seamlessly)
    hr = dwriteFactory_->CreateTextFormat(
        L"Microsoft YaHei UI",
        nullptr,
        DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        12.5f,
        L"zh-CN",
        titleFormat_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return false;
    titleFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    titleFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    titleFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    {
        ComPtr<IDWriteInlineObject> ellipsis;
        dwriteFactory_->CreateEllipsisTrimmingSign(titleFormat_.Get(), &ellipsis);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        titleFormat_->SetTrimming(&trim, ellipsis.Get());
    }

    hr = dwriteFactory_->CreateTextFormat(
        L"Microsoft YaHei UI",
        nullptr,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        11.2f,
        L"zh-CN",
        labelFormat_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return false;
    labelFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    labelFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    labelFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    {
        ComPtr<IDWriteInlineObject> ellipsis;
        dwriteFactory_->CreateEllipsisTrimmingSign(labelFormat_.Get(), &ellipsis);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        labelFormat_->SetTrimming(&trim, ellipsis.Get());
    }

    hr = dwriteFactory_->CreateTextFormat(
        L"Microsoft YaHei UI",
        nullptr,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        12.0f,
        L"zh-CN",
        hintFormat_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return false;
    hintFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    hintFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    hintFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    return true;
}

bool D2DResources::CreateDeviceResources() {
    dcompDevice_.Reset();
    uploadContext_.Reset();
    d2dDevice_.Reset();
    dxgiFactory_.Reset();
    dxgiDevice_.Reset();
    d3dDevice_.Reset();

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED;
    static constexpr D3D_FEATURE_LEVEL kLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };

    // Prefer the low-power integrated GPU (DXGI_GPU_PREFERENCE_MINIMUM_POWER) so we never wake up
    // a discrete GPU (e.g. RTX 3060) or load its ~50MB driver stack into a lightweight desktop widget!
    ComPtr<IDXGIAdapter1> lowPowerAdapter;
    {
        ComPtr<IDXGIFactory6> factory6;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory6))) && factory6) {
            ComPtr<IDXGIAdapter1> candidate;
            for (UINT idx = 0;
                 SUCCEEDED(factory6->EnumAdapterByGpuPreference(idx, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(&candidate)));
                 ++idx) {
                DXGI_ADAPTER_DESC1 desc{};
                if (SUCCEEDED(candidate->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                    lowPowerAdapter = candidate;
                    break;
                }
                candidate.Reset();
            }
        }
    }

    HRESULT hr = E_FAIL;
    if (lowPowerAdapter) {
        hr = D3D11CreateDevice(
            lowPowerAdapter.Get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            flags,
            kLevels,
            static_cast<UINT>(std::size(kLevels)),
            D3D11_SDK_VERSION,
            d3dDevice_.ReleaseAndGetAddressOf(),
            nullptr,
            nullptr);
    }

    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            flags,
            kLevels,
            static_cast<UINT>(std::size(kLevels)),
            D3D11_SDK_VERSION,
            d3dDevice_.ReleaseAndGetAddressOf(),
            nullptr,
            nullptr);
    }

    if (FAILED(hr)) {
        // Software WARP fallback if no hardware GPU is available
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            flags,
            kLevels,
            static_cast<UINT>(std::size(kLevels)),
            D3D11_SDK_VERSION,
            d3dDevice_.ReleaseAndGetAddressOf(),
            nullptr,
            nullptr);
        if (FAILED(hr)) {
            lastError_ = FmtHr("D3D11CreateDevice(WARP)", hr);
            return false;
        }
    }

    hr = d3dDevice_.As(&dxgiDevice_);
    if (FAILED(hr)) { lastError_ = FmtHr("As(IDXGIDevice)", hr); return false; }

    ComPtr<IDXGIAdapter> adapter;
    hr = dxgiDevice_->GetAdapter(&adapter);
    if (FAILED(hr)) { lastError_ = FmtHr("GetAdapter", hr); return false; }

    hr = adapter->GetParent(IID_PPV_ARGS(dxgiFactory_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) { lastError_ = FmtHr("GetParent(IDXGIFactory2)", hr); return false; }

    hr = d2dFactory_->CreateDevice(dxgiDevice_.Get(), d2dDevice_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) { lastError_ = FmtHr("D2D1Factory::CreateDevice", hr); return false; }

    hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, uploadContext_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) { lastError_ = FmtHr("D2D1Device::CreateDeviceContext", hr); return false; }

    hr = DCompositionCreateDevice(dxgiDevice_.Get(), IID_PPV_ARGS(dcompDevice_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) { lastError_ = FmtHr("DCompositionCreateDevice", hr); return false; }

    return true;
}

bool D2DResources::RecreateDeviceResources() {
    return CreateDeviceResources();
}

void D2DResources::TrimGpuMemory() {
    if (!dxgiDevice_) return;
    ComPtr<IDXGIDevice3> dxgi3;
    if (SUCCEEDED(dxgiDevice_.As(&dxgi3)) && dxgi3) {
        dxgi3->Trim();
    }
}

} // namespace deskgrid::ui
