#include "graphics_capture.h"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <libyuv/scale_argb.h>
#include <libyuv/rotate_argb.h>
#include <libyuv/convert.h>

using Microsoft::WRL::ComPtr;

class DesktopDuplication final : public GraphicsCapture {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> staging;
    DXGI_OUTDUPL_DESC desc{};
    std::vector<BYTE> scaled;
    bool pointer_visible = false;
    bool held = false;
public:
    ~DesktopDuplication() override { if (held) duplication->ReleaseFrame(); }
    bool paced_by_display() const override {
        auto rate = desc.ModeDesc.RefreshRate;
        return rate.Numerator && rate.Denominator && rate.Numerator <= uint64_t(fps)*rate.Denominator;
    }
    bool start(IDXGIAdapter1 *adapter, IDXGIOutput1 *output) {
        if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)) ||
            FAILED(output->DuplicateOutput(device.Get(), &duplication))) return false;
        duplication->GetDesc(&desc);
        return desc.ModeDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
               desc.Rotation >= DXGI_MODE_ROTATION_IDENTITY && desc.Rotation <= DXGI_MODE_ROTATION_ROTATE270;
    }
    Result read(std::vector<BYTE> &i420, BYTE *dst, int dst_stride, int dw, int dh, bool allow_direct, bool &draw_cursor) override {
        // 在下次 Acquire 前才释放，避免 Windows 在两次采集之间反复复制桌面。
        if (held) {
            duplication->ReleaseFrame();
            held = false;
        }
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        HRESULT hr = duplication->AcquireNextFrame(1000 / fps, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return Result::unchanged;
        if (FAILED(hr)) return Result::unavailable;
        held = true;
        if (info.LastMouseUpdateTime.QuadPart) pointer_visible = info.PointerPosition.Visible;
        draw_cursor = pointer_visible;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture))) return Result::unavailable;
        D3D11_TEXTURE2D_DESC tex;
        texture->GetDesc(&tex);
        const BYTE *src;
        int stride;
        if (desc.DesktopImageInSystemMemory) {
            DXGI_MAPPED_RECT map;
            if (FAILED(duplication->MapDesktopSurface(&map))) return Result::unavailable;
            src = map.pBits;
            stride = map.Pitch;
        } else {
            if (!staging) {
                D3D11_TEXTURE2D_DESC cpu = tex;
                cpu.Usage = D3D11_USAGE_STAGING;
                cpu.BindFlags = cpu.MiscFlags = 0;
                cpu.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(device->CreateTexture2D(&cpu, nullptr, &staging))) return Result::unavailable;
            }
            context->CopyResource(staging.Get(), texture.Get());
            D3D11_MAPPED_SUBRESOURCE map;
            if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return Result::unavailable;
            src = static_cast<const BYTE *>(map.pData);
            stride = map.RowPitch;
        }
        bool direct = allow_direct && !draw_cursor && desc.Rotation == DXGI_MODE_ROTATION_IDENTITY &&
                      tex.Width == width && tex.Height == height &&
                      dw == width && dh == height;
        int rc;
        if (direct) {
            BYTE *y = i420.data(), *u = y + width*height;
            rc = libyuv::ARGBToI420(src, stride, y, width, u, width/2, u+width*height/4, width/2, width, height);
        } else if (desc.Rotation == DXGI_MODE_ROTATION_IDENTITY) {
            rc = libyuv::ARGBScale(src, stride, tex.Width, tex.Height,
                                   dst, dst_stride, dw, dh, libyuv::kFilterBilinear);
        } else {
            // Duplication 返回原生朝向的纹理。先缩小，再转到 Windows 桌面坐标绘制光标。
            bool swap = desc.Rotation != DXGI_MODE_ROTATION_ROTATE180;
            int rw = swap ? dh : dw, rh = swap ? dw : dh;
            scaled.resize(static_cast<size_t>(rw) * rh * 4);
            rc = libyuv::ARGBScale(src, stride, tex.Width, tex.Height,
                                   scaled.data(), rw*4, rw, rh, libyuv::kFilterBilinear);
            if (!rc) {
                auto angle = static_cast<libyuv::RotationMode>(90 * (desc.Rotation - DXGI_MODE_ROTATION_IDENTITY));
                rc = libyuv::ARGBRotate(scaled.data(), rw*4, dst, dst_stride, rw, rh, angle);
            }
        }
        if (desc.DesktopImageInSystemMemory) duplication->UnMapDesktopSurface();
        else context->Unmap(staging.Get(), 0);
        if (rc) return Result::unavailable;
        return direct ? Result::frame : Result::bgra;
    }
};

std::unique_ptr<GraphicsCapture> GraphicsCapture::open(HMONITOR monitor)
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return {};
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf())); ++i) {
        ComPtr<IDXGIOutput> output;
        for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf())); ++j) {
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || desc.Monitor != monitor) continue;
            ComPtr<IDXGIOutput1> output1;
            auto capture = std::make_unique<DesktopDuplication>();
            if (SUCCEEDED(output.As(&output1)) && capture->start(adapter.Get(), output1.Get())) return capture;
        }
    }
    return {};
}
