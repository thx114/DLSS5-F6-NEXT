#pragma once

#include "GimiDds.h"
#include <wincodec.h>
#include <wrl/client.h>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace gimi::detail
{
inline bool DecodePng(std::vector<std::uint8_t>& bytes, DdsImage& image, std::uint64_t budget, std::string& error)
{
    using Microsoft::WRL::ComPtr;
    error = "Invalid or unsupported single-frame PNG texture";
    if (bytes.size() < 33 || bytes.size() > UINT32_MAX || bytes[24] > 8) return false;
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return false;
    struct Apartment { HRESULT status; ~Apartment() { if (SUCCEEDED(status)) CoUninitialize(); } } apartment{initialized};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    GUID container{}; UINT count = 0, width = 0, height = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetContainerFormat(&container)) || container != GUID_ContainerFormatPng ||
        FAILED(decoder->GetFrameCount(&count)) || count != 1 || FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&width, &height)) || !width || !height || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) return false;
    const auto size = std::uint64_t(width) * height * 4;
    if (size > budget || size > UINT32_MAX) { error = "Decoded PNG exceeds preload byte budget"; return false; }
    bool srgb = false;
    ComPtr<IWICMetadataQueryReader> metadata;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&metadata)))
    {
        PROPVARIANT value{};
        srgb = SUCCEEDED(metadata->GetMetadataByName(L"/sRGB/RenderingIntent", &value)) && value.vt == VT_UI1;
        PropVariantClear(&value);
        if (!srgb)
        {
            srgb = SUCCEEDED(metadata->GetMetadataByName(L"/gAMA/ImageGamma", &value)) && value.vt == VT_UI4 && value.ulVal == 45455;
            PropVariantClear(&value);
        }
    }
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size));
    ComPtr<IWICBitmapSource> converted;
    if (FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame.Get(), &converted)) ||
        FAILED(converted->CopyPixels(nullptr, width * 4, static_cast<UINT>(size), pixels.data()))) return false;
    converted.Reset(); metadata.Reset(); frame.Reset(); decoder.Reset(); stream.Reset();
    bytes.swap(pixels);
    image.descriptor = {width, height, 1, 1, srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    image.mips = {{0, width * 4, static_cast<UINT>(size)}};
    return true;
}
}
