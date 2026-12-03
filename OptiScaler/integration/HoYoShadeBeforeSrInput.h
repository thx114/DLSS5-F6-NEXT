#pragma once
#include <inputs/BeforeSrInput.h>
#include "HoYoShadeColorContract.h"
#include "HoYoShade.h"

namespace HoYoShade {
enum class BeforeSrColor { Legacy, DeclaredSdr, SourceValues, InvalidSource, ResourceMismatch,
    RegionMismatch, TransferUnknown, TransferUnsupported, FormatMismatch };
inline const char* Text(BeforeSrColor value) noexcept {
    switch (value) {
    case BeforeSrColor::Legacy: return "legacy-input";
    case BeforeSrColor::DeclaredSdr: return "producer-sdr";
    case BeforeSrColor::SourceValues: return "source-values";
    case BeforeSrColor::InvalidSource: return "invalid-producer-description";
    case BeforeSrColor::ResourceMismatch: return "producer-resource-mismatch";
    case BeforeSrColor::RegionMismatch: return "producer-region-mismatch";
    case BeforeSrColor::TransferUnknown: return "producer-transfer-unknown";
    case BeforeSrColor::TransferUnsupported: return "producer-transfer-unsupported";
    case BeforeSrColor::FormatMismatch: return "producer-transport-format-mismatch";
    default: return "invalid-color-admission";
    }
}
struct BeforeSrBinding {
    ID3D11DeviceContext* context = nullptr;
    ID3D11Resource* color = nullptr;
    ID3D11Resource* depth = nullptr;
    ID3D11Resource* motion = nullptr;
    DXGI_FORMAT storage = DXGI_FORMAT_UNKNOWN, transport = DXGI_FORMAT_UNKNOWN;
    UINT width = 0, height = 0, colorX = 0, colorY = 0, depthX = 0, depthY = 0;
};

// Match the declaration to the source textures retained by THIS prepared input
// read. The existing read owner, queue/fence and cache epoch retain authority.
inline bool MatchesBeforeSrInput(const interop::BeforeSrInput* source, const BeforeSrBinding& b) noexcept {
    if (!source || source->query != interop::BeforeSrQuery::Matched) return false;
    const auto& f = source->frame;
    return f.context == b.context && f.color == b.color && f.depth == b.depth && f.motion == b.motion &&
        f.render_width == b.width && f.render_height == b.height &&
        !b.colorX && !b.colorY && !b.depthX && !b.depthY;
}
struct BeforeSrAdmission {
    BeforeSrColor color = BeforeSrColor::Legacy;
    ColorContract::InputFormats formats;
    bool requiresNeoSourceValues = false;
};
inline BeforeSrAdmission ResolveBeforeSrInput(const interop::BeforeSrInput* source, const BeforeSrBinding& b,
    BeforeSrUnknownTransfer unknown = BeforeSrUnknownTransfer::Reject) noexcept {
    if (!source || !source->HasDeclaration()) return {};
    if (source->query != interop::BeforeSrQuery::Matched) return {BeforeSrColor::InvalidSource};
    const auto& f = source->frame;
    if (f.context != b.context || f.color != b.color || f.depth != b.depth || f.motion != b.motion)
        return {BeforeSrColor::ResourceMismatch};
    if (!MatchesBeforeSrInput(source, b)) return {BeforeSrColor::RegionMismatch};
    // An opted-in effect uses these exact stored values. A matching UNORM view
    // specifies the numeric representation only; transfer stays unknown.
    const bool neoSourceValues = unknown == BeforeSrUnknownTransfer::NeoRgba8SourceValues &&
        source->origin == interop::SrInputOrigin::NeoBridge && f.frame && f.instance && f.guides_known &&
        f.color_transfer == interop::ColorTransfer::unknown &&
        f.color_view_format == DXGI_FORMAT_R8G8B8A8_UNORM &&
        (b.storage == DXGI_FORMAT_R8G8B8A8_TYPELESS || b.storage == DXGI_FORMAT_R8G8B8A8_UNORM) &&
        (b.transport == DXGI_FORMAT_R8G8B8A8_TYPELESS || b.transport == DXGI_FORMAT_R8G8B8A8_UNORM);
    if (f.effect_domain == interop::EffectDomain::SourceValues || neoSourceValues) {
        const auto formats=ColorContract::ResolveInput(b.storage,f.color_view_format,b.transport,ColorContract::Domain::SourceValues);
        if (f.color_storage_format != b.storage || !formats) return {BeforeSrColor::FormatMismatch};
        return {BeforeSrColor::SourceValues, formats, f.effect_domain != interop::EffectDomain::SourceValues};
    }
    if (f.color_transfer == interop::ColorTransfer::unknown) return {BeforeSrColor::TransferUnknown};
    // API20's current pair of effect RTVs supports the declared SDR endpoint.
    // Linear/PQ need separate processing semantics; a typed view grants none.
    if (f.color_transfer != interop::ColorTransfer::srgb) return {BeforeSrColor::TransferUnsupported};
    const auto formats = ColorContract::ResolveInput(b.storage, f.color_view_format, b.transport);
    if (f.color_storage_format != b.storage || !formats) return {BeforeSrColor::FormatMismatch};
    return {BeforeSrColor::DeclaredSdr, formats};
}
inline BeforeSrColor AdmitBeforeSrInput(const interop::BeforeSrInput* source, const BeforeSrBinding& b) noexcept {
    return ResolveBeforeSrInput(source, b).color;
}
// One production entry for declaration admission and endpoint publication.
// The output swapchain describes a different image. Only this input can authorize SDR.
inline BeforeSrColor BindBeforeSrInput(ColorEndpoint& endpoint, const interop::BeforeSrInput* source,
    const BeforeSrBinding& binding, BeforeSrUnknownTransfer unknown = BeforeSrUnknownTransfer::Reject) noexcept {
    const auto admission = ResolveBeforeSrInput(source, binding, unknown);
    endpoint.sdr = admission.color == BeforeSrColor::DeclaredSdr;
    endpoint.colorMode = admission.color == BeforeSrColor::SourceValues ? ColorMode::SourceValuesBeforeSr : ColorMode::TransferQualified;
    endpoint.requiresNeoSourceValues = admission.requiresNeoSourceValues;
    endpoint.declaredInput = ColorContract::DeclaredInput::Bind(admission.formats, endpoint);
    return admission.color;
}
}
