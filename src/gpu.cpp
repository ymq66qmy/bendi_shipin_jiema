#include "decoder.h"

#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <dxva.h>
#include <wrl/client.h>
#include <cwchar>

namespace hevc {
namespace {
using Microsoft::WRL::ComPtr;

bool supports(ID3D11VideoDevice *video, const GUID &profile, DXGI_FORMAT format) {
    BOOL available = FALSE;
    return video && SUCCEEDED(video->CheckVideoDecoderFormat(&profile, format, &available)) && available;
}

std::vector<GpuAdapter> enumerate() {
    std::vector<GpuAdapter> devices;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return devices;
    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        // Indirect display drivers may mirror a real adapter's PCI ID and
        // name on a second ROOT\DISPLAY device. Do not offer that as a GPU.
        DISPLAYCONFIG_ADAPTER_NAME path{};
        path.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME;
        path.header.size = sizeof(path);
        path.header.adapterId = desc.AdapterLuid;
        const bool hasPath = DisplayConfigGetDeviceInfo(&path.header) == ERROR_SUCCESS;
        if (hasPath && std::wcsstr(path.adapterDevicePath, L"ROOT#DISPLAY#")) continue;
        ComPtr<ID3D11Device> device;
        if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                &device, nullptr, nullptr))) continue;
        ComPtr<ID3D11VideoDevice> video;
        if (FAILED(device.As(&video))) continue;
        // The device instance survives adapter reordering. Fall back to an
        // ordinal on systems where the display path is unavailable.
        wchar_t prefix[48];
        std::swprintf(prefix, std::size(prefix), L"%04x-%04x-%08x-", desc.VendorId, desc.DeviceId, desc.SubSysId);
        unsigned ordinal = 0;
        for (const auto &other : devices) if (other.id.rfind(prefix, 0) == 0) ++ordinal;
        const auto vendor = desc.VendorId == 0x8086 ? L"Intel" :
                            desc.VendorId == 0x10de ? L"NVIDIA" :
                            desc.VendorId == 0x1002 ? L"AMD" : L"DXGI";
        const auto &luid = desc.AdapterLuid;
        std::wstring id = hasPath ? path.adapterDevicePath : L"";
        if (id.empty()) id = prefix + std::to_wstring(ordinal);
        devices.push_back({int(i), id, desc.Description, vendor,
            uint64_t(uint32_t(luid.HighPart)) << 32 | luid.LowPart,
            supports(video.Get(), D3D11_DECODER_PROFILE_HEVC_VLD_MAIN, DXGI_FORMAT_NV12),
            supports(video.Get(), D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10, DXGI_FORMAT_P010),
            supports(video.Get(), D3D11_DECODER_PROFILE_H264_VLD_NOFGT, DXGI_FORMAT_NV12),
            supports(video.Get(), DXVA_ModeAV1_VLD_Profile0, DXGI_FORMAT_NV12),
            supports(video.Get(), DXVA_ModeAV1_VLD_Profile0, DXGI_FORMAT_P010)});
    }
    return devices;
}
} // namespace

const std::vector<GpuAdapter> &gpuAdapters() {
    static const auto adapters = enumerate();
    return adapters;
}
} // namespace hevc
