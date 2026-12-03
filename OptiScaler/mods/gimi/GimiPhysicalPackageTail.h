#pragma once

#include "GimiSkinningContract.h"
#include <algorithm>

namespace gimi
{
struct Dx11PhysicalPackageTail
{
    UINT begin = 0, end = 0, stride = 0;
    explicit operator bool() const noexcept { return begin && begin < end && stride; }
};

inline bool PlainPhysicalStream(const D3D11_BUFFER_DESC& desc) noexcept
{
    constexpr UINT required = D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER;
    return desc.Usage == D3D11_USAGE_DEFAULT && (desc.BindFlags & required) == required &&
        !(desc.BindFlags & ~(required | D3D11_BIND_SHADER_RESOURCE)) &&
        !desc.CPUAccessFlags && !desc.MiscFlags && !desc.StructureByteStride;
}

inline Dx11PhysicalPackageTail PlanPhysicalPackageTail(const D3D11_BUFFER_DESC& original,
    const D3D11_BUFFER_DESC& actual, const BufferResizeRule& resize, UINT nativeBytes,
    UINT replacementBytes, const Dx11StreamOutputContract& stream) noexcept
{
    const auto stride = stream.strides[0];
    const auto capacityOnly = resize.byteWidth && !resize.vertexCount && !resize.byteStride && !resize.uavStride;
    const auto end = (std::min)(actual.ByteWidth, replacementBytes);
    if (!stride || stride % 4 || !nativeBytes || nativeBytes > original.ByteWidth ||
        original.ByteWidth % stride || replacementBytes % stride || end <= original.ByteWidth || end % stride ||
        !PlainPhysicalStream(original) || !PlainPhysicalStream(actual) || original.BindFlags != actual.BindFlags ||
        actual.ByteWidth != resize.byteWidth || (!capacityOnly && (resize.byteStride != stride || resize.uavStride ||
            std::uint64_t(resize.vertexCount) * stride != resize.byteWidth)) ||
        !stream.qualified || !stream.vertexPassthrough || stream.slots != 1 || stream.maxVertices != 1 ||
        stream.instances != 1 || stream.rasterizedStream != D3D11_SO_NO_RASTERIZED_STREAM ||
        !stream.entryCount || stream.entryCount > stream.elements.size()) return {};
    UINT packed = 0;
    for (UINT index = 0; index < stream.entryCount; ++index)
    {
        const auto& element = stream.elements[index];
        if (element.gap || element.stream || element.output || !element.count ||
            element.count > 4 || element.start + element.count > 4) return {};
        packed += element.count * 4;
    }
    if (packed != stride) return {};
    return {original.ByteWidth, end, stride};
}

inline bool ExactPhysicalSo(ID3D11DeviceContext* context, ID3D11Buffer* first) noexcept
{
    std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> targets{};
    context->SOGetTargets(static_cast<UINT>(targets.size()), targets.data());
    bool exact = targets[0] == first;
    for (UINT index = 1; index < targets.size(); ++index) exact = exact && !targets[index];
    for (auto* target : targets) if (target) target->Release();
    return exact;
}

struct Dx11PhysicalTailTransfer
{
    bool copied = false, restored = false;
    explicit operator bool() const noexcept { return copied && restored; }
};

inline Dx11PhysicalTailTransfer TransferPhysicalPackageTail(ID3D11DeviceContext* context, ID3D11Buffer* native,
    ID3D11Buffer* writtenPackage, Dx11PhysicalPackageTail tail) noexcept
{
    if (!context || !native) return {};
    Microsoft::WRL::ComPtr<ID3D11Device> device, nativeDevice;
    context->GetDevice(&device);
    native->GetDevice(&nativeDevice);
    if (!device || nativeDevice != device) return {};

    bool copied = false;
    if (tail && writtenPackage && native != writtenPackage)
    {
        Microsoft::WRL::ComPtr<ID3D11Device> packageDevice;
        writtenPackage->GetDevice(&packageDevice);
        D3D11_BUFFER_DESC destination{}, source{};
        native->GetDesc(&destination);
        writtenPackage->GetDesc(&source);
        Microsoft::WRL::ComPtr<ID3D11Predicate> predicate;
        BOOL predication = FALSE;
        context->GetPredication(&predicate, &predication);
        if (packageDevice == device && !(tail.begin % tail.stride) && !(tail.end % tail.stride) &&
            tail.end <= destination.ByteWidth && tail.end <= source.ByteWidth && !predicate &&
            PlainPhysicalStream(destination) && PlainPhysicalStream(source) &&
            (source.BindFlags == (D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER)) &&
            ExactPhysicalSo(context, writtenPackage))
        {
            context->SOSetTargets(0, nullptr, nullptr);
            if (ExactPhysicalSo(context, nullptr))
            {
                const D3D11_BOX box{tail.begin, 0, 0, tail.end, 1, 1};
                context->CopySubresourceRegion(native, 0, tail.begin, 0, 0, writtenPackage, 0, &box);
                copied = true;
            }
        }
    }
    constexpr UINT append = UINT(-1);
    context->SOSetTargets(1, &native, &append);
    return {copied, ExactPhysicalSo(context, native)};
}
}
