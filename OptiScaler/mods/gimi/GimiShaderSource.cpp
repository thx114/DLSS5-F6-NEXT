#include "GimiShaderSource.h"
#include <algorithm>
#include <atomic>
#include <cstring>

namespace gimi
{
namespace
{
constinit std::atomic_size_t retainedShaderSourceBytes{0};

bool ReserveSource(std::size_t bytes, std::size_t& used) noexcept
{
    used = retainedShaderSourceBytes.load(std::memory_order_relaxed);
    do
    {
        if (bytes > GimiShaderSourceBudget - used) return false;
    } while (!retainedShaderSourceBytes.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed));
    return true;
}

bool ValidIdentity(ShaderIdentity identity) noexcept
{
    return identity.knowledge == Knowledge::Known && identity.object && identity.generation &&
        identity.object != UINT64_MAX && identity.generation != UINT64_MAX;
}
ShaderModel ReflectedModel(UINT version) noexcept
{
    const auto stage = D3D11_SHVER_GET_TYPE(version);
    const auto major = D3D11_SHVER_GET_MAJOR(version), minor = D3D11_SHVER_GET_MINOR(version);
    const bool vs = stage == D3D11_SHVER_VERTEX_SHADER;
    if (!vs && stage != D3D11_SHVER_PIXEL_SHADER) return ShaderModel::Unknown;
    if (major == 4 && minor == 0) return vs ? ShaderModel::VS40 : ShaderModel::PS40;
    if (major == 4 && minor == 1) return vs ? ShaderModel::VS41 : ShaderModel::PS41;
    if (major == 5 && minor == 0) return vs ? ShaderModel::VS50 : ShaderModel::PS50;
    if (major == 5 && minor == 1) return vs ? ShaderModel::VS51 : ShaderModel::PS51;
    return ShaderModel::Unknown;
}
bool ReadParameter(const D3D11_SIGNATURE_PARAMETER_DESC& desc, ShaderSignatureParameter& out) noexcept
{
    if (!desc.SemanticName || !desc.Mask || (desc.Mask & ~15u) || (desc.ReadWriteMask & ~15u)) return false;
    std::size_t n = 0;
    for (; n != out.semantic.size(); ++n) if (!desc.SemanticName[n]) break;
    if (!n || n == out.semantic.size()) return false;
    std::memcpy(out.semantic.data(), desc.SemanticName, n);
    out.semantic[n] = 0;
    out.semanticIndex = desc.SemanticIndex; out.registerIndex = desc.Register;
    out.stream = desc.Stream; out.systemValue = desc.SystemValueType; out.component = desc.ComponentType;
    out.mask = desc.Mask; out.readWriteMask = desc.ReadWriteMask; out.precision = desc.MinPrecision;
    // System outputs (depth/coverage) may legitimately have Register=UINT_MAX.
    // Preserve the real descriptor; never infer its meaning from a slot number.
    return true;
}
bool ReadSignature(ID3D11ShaderReflection& reflection, const D3D11_SHADER_DESC& desc,
                   ShaderSignature& out) noexcept
{
    if (desc.InputParameters > out.inputs.size() || desc.OutputParameters > out.outputs.size() ||
        desc.PatchConstantParameters) return false; // no HS/DS contract in this slice
    for (UINT i = 0; i < desc.InputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC parameter{};
        if (FAILED(reflection.GetInputParameterDesc(i, &parameter)) || !ReadParameter(parameter, out.inputs[i])) return false;
    }
    for (UINT i = 0; i < desc.OutputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC parameter{};
        if (FAILED(reflection.GetOutputParameterDesc(i, &parameter)) || !ReadParameter(parameter, out.outputs[i])) return false;
    }
    out.inputCount = desc.InputParameters; out.outputCount = desc.OutputParameters;
    return true;
}
bool SameParameter(const ShaderSignatureParameter& a, const ShaderSignatureParameter& b) noexcept
{
    return a.semantic == b.semantic && a.semanticIndex == b.semanticIndex && a.registerIndex == b.registerIndex &&
        a.stream == b.stream && a.systemValue == b.systemValue && a.component == b.component &&
        a.mask == b.mask && a.readWriteMask == b.readWriteMask && a.precision == b.precision;
}
} // namespace
std::size_t RetainedShaderSourceBytes() noexcept
{
    return retainedShaderSourceBytes.load(std::memory_order_relaxed);
}

ShaderSource::~ShaderSource()
{
    std::vector<std::uint8_t>().swap(bytes_);
    signature_.reset();
    if (payloadBytes_) retainedShaderSourceBytes.fetch_sub(payloadBytes_, std::memory_order_relaxed);
}

ShaderSourceResult CaptureShaderSource(ShaderIdentity original, ShaderModel model, const void* bytes, std::size_t size,
    ID3D11ShaderReflection& reflection, const D3D11_SHADER_DESC& desc) noexcept
{
    if (!ValidIdentity(original)) return {{}, ShaderSourceStatus::InvalidIdentity};
    if (model == ShaderModel::Unknown || ReflectedModel(desc.Version) != model)
        return {{}, ShaderSourceStatus::UnsupportedModel};
    if (!bytes || !size || size > GimiShaderByteLimit) return {{}, ShaderSourceStatus::SizeLimit};
    ShaderSignature signature;
    if (!ReadSignature(reflection, desc, signature)) return {{}, ShaderSourceStatus::InvalidSignature};
    const auto count = signature.inputCount + signature.outputCount;
    const auto charge = sizeof(ShaderSource) + count * sizeof(ShaderSignatureParameter) + size;
    try
    {
        auto source = std::make_shared<ShaderSource>();
        std::size_t used = 0;
        if (!ReserveSource(charge, used)) return {{}, ShaderSourceStatus::BudgetLimit, charge, used};
        source->payloadBytes_ = charge;
        source->inputCount_ = signature.inputCount;
        source->outputCount_ = signature.outputCount;
        if (count)
        {
            source->signature_ = std::make_unique<ShaderSignatureParameter[]>(count);
            std::copy_n(signature.inputs.data(), signature.inputCount, source->signature_.get());
            std::copy_n(signature.outputs.data(), signature.outputCount, source->signature_.get() + signature.inputCount);
        }
        source->original_ = original; source->model_ = model;
        const auto* first = static_cast<const std::uint8_t*>(bytes);
        source->bytes_.assign(first, first + size); // ONE creation-time immutable copy
        const auto extra = source->bytes_.capacity() - size;
        if (extra && !ReserveSource(extra, used))
            return {{}, ShaderSourceStatus::BudgetLimit, charge + extra, used - charge};
        source->payloadBytes_ += extra;
        return {std::move(source), ShaderSourceStatus::Ready};
    }
    catch (...) { return {{}, ShaderSourceStatus::AllocationFailure}; }
}
const char* ShaderSourceStatusName(ShaderSourceStatus status) noexcept
{
    switch (status)
    {
    case ShaderSourceStatus::Ready: return "ready";
    case ShaderSourceStatus::InvalidIdentity: return "invalid-identity";
    case ShaderSourceStatus::UnsupportedModel: return "unsupported-model";
    case ShaderSourceStatus::SizeLimit: return "size-limit";
    case ShaderSourceStatus::BudgetLimit: return "budget-limit";
    case ShaderSourceStatus::ReflectionUnavailable: return "reflection-unavailable";
    case ShaderSourceStatus::InvalidSignature: return "invalid-signature";
    case ShaderSourceStatus::AllocationFailure: return "allocation-failure";
    case ShaderSourceStatus::StageMismatch: return "stage-mismatch";
    case ShaderSourceStatus::UnprovenLinkage: return "unproven-linkage";
    default: return "unknown";
    }
}

ShaderReceiptFailure CheckShaderReceipt(const ShaderSource* source, ShaderIdentity original, ShaderModel model,
    bool vertex, bool hasShaderAndDevice, std::uint64_t planGeneration, std::uint64_t replacementLease) noexcept
{
    if (!(vertex ? model == ShaderModel::VS50 : model == ShaderModel::PS50 || model == ShaderModel::PS40 || model == ShaderModel::PS41))
        return ShaderReceiptFailure::UnsupportedStageModel;
    if (!source) return ShaderReceiptFailure::MissingSource;
    if (source->Model() != model) return ShaderReceiptFailure::SourceModelMismatch;
    const auto& captured = source->Original();
    if (captured.generation != original.generation) return ShaderReceiptFailure::CaptureGenerationMismatch;
    if (!ValidIdentity(captured) || !ValidIdentity(original) || captured.object != original.object || captured.hash != original.hash)
        return ShaderReceiptFailure::SourceIdentityMismatch;
    if (!hasShaderAndDevice) return ShaderReceiptFailure::MissingShaderOrDevice;
    if (!planGeneration || planGeneration == UINT64_MAX) return ShaderReceiptFailure::InvalidPlanGeneration;
    if (!replacementLease || replacementLease == UINT64_MAX) return ShaderReceiptFailure::InvalidReplacementLease;
    return ShaderReceiptFailure::None;
}

const char* ShaderReceiptFailureName(ShaderReceiptFailure failure) noexcept
{
    switch (failure)
    {
    case ShaderReceiptFailure::None: return "ready";
    case ShaderReceiptFailure::MissingSource: return "missing-source";
    case ShaderReceiptFailure::UnsupportedStageModel: return "unsupported-stage-model";
    case ShaderReceiptFailure::SourceModelMismatch: return "source-model-mismatch";
    case ShaderReceiptFailure::CaptureGenerationMismatch: return "capture-generation-mismatch";
    case ShaderReceiptFailure::SourceIdentityMismatch: return "source-identity-mismatch";
    case ShaderReceiptFailure::MissingShaderOrDevice: return "missing-shader-or-device";
    case ShaderReceiptFailure::InvalidPlanGeneration: return "invalid-plan-generation";
    case ShaderReceiptFailure::InvalidReplacementLease: return "invalid-replacement-lease";
    }
    return "unknown";
}

bool MatchesOriginalShaderSignature(const ShaderSource& source, ID3D11ShaderReflection& reflection) noexcept
{
    const auto view = source.Signature();
    D3D11_SHADER_DESC desc{};
    ShaderSignature actual;
    return SUCCEEDED(reflection.GetDesc(&desc)) && ReflectedModel(desc.Version) == source.Model() &&
        ReadSignature(reflection, desc, actual) && view.inputs.size() == actual.inputCount &&
        view.outputs.size() == actual.outputCount && std::equal(view.inputs.begin(), view.inputs.end(), actual.inputs.begin(), SameParameter) &&
        std::equal(view.outputs.begin(), view.outputs.end(), actual.outputs.begin(), SameParameter);
}
bool MatchesShaderSignature(ShaderModel model, const ShaderSignature& expected, ID3D11ShaderReflection& reflection) noexcept
{
    D3D11_SHADER_DESC desc{};
    if (FAILED(reflection.GetDesc(&desc)) || ReflectedModel(desc.Version) != model) return false;
    ShaderSignature actual;
    if (!ReadSignature(reflection, desc, actual) || actual.inputCount != expected.inputCount || actual.outputCount != expected.outputCount) return false;
    for (UINT i = 0; i < actual.inputCount; ++i) if (!SameParameter(actual.inputs[i], expected.inputs[i])) return false;
    for (UINT i = 0; i < actual.outputCount; ++i) if (!SameParameter(actual.outputs[i], expected.outputs[i])) return false;
    return true;
}
bool PreparePixelCoverageSignature(const ShaderSource& source, const ShaderSource* producer,
    const std::vector<PixelInputUse>& uses, ShaderSignature& signature) noexcept
{
    const auto original = source.Signature();
    signature.inputCount = static_cast<UINT>(original.inputs.size());
    signature.outputCount = static_cast<UINT>(original.outputs.size());
    std::copy(original.inputs.begin(), original.inputs.end(), signature.inputs.begin());
    std::copy(original.outputs.begin(), original.outputs.end(), signature.outputs.begin());
    for (const auto use : uses)
    {
        const auto system = use.position ? D3D_NAME_POSITION : D3D_NAME_UNDEFINED;
        const BYTE used = use.mask;
        ShaderSignatureParameter* existing = nullptr;
        for (UINT index = 0; index < signature.inputCount; ++index)
        {
            auto& input = signature.inputs[index];
            if (input.registerIndex != use.registerIndex || !(input.mask & use.mask)) continue;
            if (existing || input.systemValue != system || input.component != D3D_REGISTER_COMPONENT_FLOAT32 ||
                input.stream || input.precision != D3D_MIN_PRECISION_DEFAULT || (use.mask & ~input.mask)) return false;
            existing = &input;
        }
        if (existing && !(used & ~existing->readWriteMask)) continue;
        if (!producer) return false;
        const auto& output = producer->Signature();
        const ShaderSignatureParameter* match = nullptr;
        for (const auto& parameter : output.outputs)
        {
            if (parameter.registerIndex != use.registerIndex || parameter.systemValue != system ||
                parameter.component != D3D_REGISTER_COMPONENT_FLOAT32 || parameter.stream ||
                parameter.precision != D3D_MIN_PRECISION_DEFAULT || (use.mask & ~parameter.mask) ||
                (use.mask & parameter.readWriteMask)) continue;
            if (existing && (existing->semanticIndex != parameter.semanticIndex ||
                _stricmp(existing->semantic.data(), parameter.semantic.data()))) continue;
            if (match) return false;
            match = &parameter;
        }
        if (!match) return false;
        if (existing) existing->readWriteMask |= used;
        else
        {
            if (signature.inputCount == signature.inputs.size()) return false;
            auto& added = signature.inputs[signature.inputCount++];
            added = *match;
            added.mask = match->mask; added.readWriteMask = used;
        }
    }
    return true;
}
bool PreparePixelTarget6Signature(const ShaderSource& source, PixelTarget6Signature& out) noexcept
{
    out = {};
    if (source.Model() != ShaderModel::PS50 || !ValidIdentity(source.Original()) || source.Bytes().empty()) return false;
    const auto& signature = source.Signature();
    if (signature.outputs.size() >= out.expected.outputs.size()) return false;
    for (const auto& parameter : signature.outputs)
    {
        if (parameter.registerIndex == 6 ||
            (parameter.systemValue == D3D_NAME_TARGET && parameter.semanticIndex == 6) ||
            (!_stricmp(parameter.semantic.data(), "SV_Target") && parameter.semanticIndex == 6)) return false;
    }
    out.original = source.Original();
    out.expected.inputCount = static_cast<UINT>(signature.inputs.size());
    out.expected.outputCount = static_cast<UINT>(signature.outputs.size());
    std::copy(signature.inputs.begin(), signature.inputs.end(), out.expected.inputs.begin());
    std::copy(signature.outputs.begin(), signature.outputs.end(), out.expected.outputs.begin());
    auto& added = out.expected.outputs[out.expected.outputCount++];
    added = {};
    std::memcpy(added.semantic.data(), "SV_Target", sizeof("SV_Target"));
    added.semanticIndex = 6; added.registerIndex = 6;
    added.systemValue = D3D_NAME_TARGET; added.component = D3D_REGISTER_COMPONENT_FLOAT32;
    added.mask = 15; added.readWriteMask = 0; // output: no declared component is never-written
    added.precision = D3D_MIN_PRECISION_DEFAULT; added.stream = 0;
    out.valid = true;
    return true;
}
bool MatchesPixelTarget6Signature(const PixelTarget6Signature& contract, ID3D11ShaderReflection& reflection) noexcept
{
    if (!contract.valid || !ValidIdentity(contract.original) || contract.expected.inputCount > GimiSignatureCapacity ||
        !contract.expected.outputCount || contract.expected.outputCount > GimiSignatureCapacity) return false;
    D3D11_SHADER_DESC desc{};
    if (FAILED(reflection.GetDesc(&desc)) || ReflectedModel(desc.Version) != ShaderModel::PS50) return false;
    ShaderSignature actual;
    if (!ReadSignature(reflection, desc, actual) || actual.inputCount != contract.expected.inputCount ||
        actual.outputCount != contract.expected.outputCount) return false;
    for (UINT i = 0; i < actual.inputCount; ++i)
        if (!SameParameter(actual.inputs[i], contract.expected.inputs[i])) return false;
    for (UINT i = 0; i < actual.outputCount; ++i)
        if (!SameParameter(actual.outputs[i], contract.expected.outputs[i])) return false;
    return true;
}
} // namespace gimi
