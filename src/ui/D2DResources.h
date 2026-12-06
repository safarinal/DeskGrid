#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <dcomp.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <string>

namespace deskgrid::ui {

using Microsoft::WRL::ComPtr;

// Shared GPU & Direct2D/DirectComposition resources across ALL 4x4 windows.
// Sharing a single D3D11 + D2D1 + DComp device keeps multi-window RAM/VRAM minimal.
class D2DResources {
public:
    bool Initialize();
    void Shutdown();
    bool RecreateDeviceResources();
    void TrimGpuMemory();

    ID3D11Device* D3DDevice() const { return d3dDevice_.Get(); }
    IDXGIDevice* DXGIDevice() const { return dxgiDevice_.Get(); }
    IDXGIFactory2* DXGIFactory() const { return dxgiFactory_.Get(); }
    ID2D1Factory1* D2DFactory() const { return d2dFactory_.Get(); }
    ID2D1Device* D2DDevice() const { return d2dDevice_.Get(); }
    ID2D1DeviceContext* SharedUploadContext() const { return uploadContext_.Get(); }
    IDCompositionDevice* DCompDevice() const { return dcompDevice_.Get(); }
    IDWriteFactory* DWriteFactory() const { return dwriteFactory_.Get(); }
    IDWriteTextFormat* TitleFormat() const { return titleFormat_.Get(); }
    IDWriteTextFormat* LabelFormat() const { return labelFormat_.Get(); }
    IDWriteTextFormat* HintFormat() const { return hintFormat_.Get(); }

    bool IsValid() const { return d2dDevice_ != nullptr && dcompDevice_ != nullptr; }
    const std::string& LastError() const { return lastError_; }

private:
    bool CreateDeviceIndependentResources();
    bool CreateDeviceResources();
    std::string lastError_;

    ComPtr<ID2D1Factory1> d2dFactory_;
    ComPtr<IDWriteFactory> dwriteFactory_;
    ComPtr<IDWriteTextFormat> titleFormat_;
    ComPtr<IDWriteTextFormat> labelFormat_;
    ComPtr<IDWriteTextFormat> hintFormat_;

    ComPtr<ID3D11Device> d3dDevice_;
    ComPtr<IDXGIDevice> dxgiDevice_;
    ComPtr<IDXGIFactory2> dxgiFactory_;
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<ID2D1DeviceContext> uploadContext_;
    ComPtr<IDCompositionDevice> dcompDevice_;
};

} // namespace deskgrid::ui
