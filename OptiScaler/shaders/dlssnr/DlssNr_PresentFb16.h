#pragma once

#include <array>
#include <cstring>
#include <utility>
#include <d3d12.h>
#include <wrl/client.h>

#include "DlssNr_DetailReuseConstants.h"
#include "precompile/dlssnr_endpoint_cross_Shader.h"
#include "precompile/nr_genshin_endpoint.h"
#include "precompile/nr_genshin_explain.h"
#include "precompile/nr_tuned_endpoint.h"
#include "precompile/nr_tuned_explain.h"
#include <dlssnr/NrRejectionTuning.h>

namespace DlssNr::PresentFb16
{
class Pass
{
    using Texture = Microsoft::WRL::ComPtr<ID3D12Resource>;
    template<class Object> using ComPtr = Microsoft::WRL::ComPtr<Object>;
    static constexpr unsigned SrvCount = 4, UavCount = 2, ThreadSize = 16;
    static constexpr auto Read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    static constexpr auto Write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    static constexpr auto PrivateFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

    struct Recording { ComPtr<ID3D12DescriptorHeap> descriptors; Texture constants; };

public:
    using Variant = NrRejection::EndpointVariant;
    static constexpr unsigned RecordingCount = 4;

    static bool SupportedFormat(DXGI_FORMAT format)
    {
        return format == PrivateFormat || format == DXGI_FORMAT_R8G8B8A8_UNORM ||
               format == DXGI_FORMAT_R10G10B10A2_UNORM;
    }

    bool Prepare(ID3D12Device* device, unsigned width, unsigned height, DXGI_FORMAT format,
                 Variant variant = Variant::Legacy)
    {
        if (corrected_ && device_.Get() == device && width == width_ && height == height_ && format == format_ && variant == variant_) return true;
        if (!device || !width || !height || width > 16384 || height > 16384 || !SupportedFormat(format) ||
            uint64_t(width) * height > 8'388'608ull) return false;
        for (const auto check : { format, PrivateFormat })
        {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT support { check };
            if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) ||
                !(support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD) ||
                !(support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)) return false;
        }

        Pass replacement;
        replacement.device_ = device;
        replacement.width_ = width;
        replacement.height_ = height;
        replacement.format_ = format;
        replacement.variant_ = variant;
        replacement.stride_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (!replacement.InitPipeline() || !replacement.InitRecordings()) return false;

        if (!replacement.MakeTexture(replacement.corrected_, format, width, height)) return false;
        for (auto& payload : replacement.payload_)
            if (!replacement.MakeTexture(payload, PrivateFormat, width, height)) return false;
        *this = std::move(replacement);
        return true;
    }

    ID3D12Resource* Corrected() const { return corrected_.Get(); }
    ID3D12Resource* Explanation() const { return explained_ ? explanation_.Get() : nullptr; }
    Variant ShaderVariant() const { return variant_; }

    bool Record(ID3D12GraphicsCommandList* commands, unsigned recordingSlot, unsigned previousIndex,
                const DlssNrDetailReuseConstants& constants, ID3D12Resource* raw, ID3D12Resource* fresh,
                ID3D12Resource* guide, const NrRejection::Snapshot* tuning = nullptr)
    {
        explained_ = false;
        if (HasExplanation() != (tuning != nullptr) || !commands || !corrected_ || recordingSlot >= recordings_.size() || previousIndex >= payload_.size() ||
            constants.WorkWidth != width_ || constants.WorkHeight != height_ || (constants.SceneColourContract & 1u) ||
            raw == fresh || raw == Corrected() || fresh == Corrected() || guide == raw || guide == fresh ||
            guide == Corrected() || !Matches(raw, format_) || !Matches(fresh, format_) || !Matches(guide, PrivateFormat))
            return false;
        auto& recording = recordings_[recordingSlot];
        const D3D12_RANGE noRead {};
        void* mapped = nullptr;
        if (FAILED(recording.constants->Map(0, &noRead, &mapped))) return false;
        std::memcpy(mapped, &constants, sizeof(constants));
        if (tuning) {
            struct Tail { decltype(tuning->values) values; unsigned mode,focus; float opacity; };
            static_assert(sizeof(Tail)==64 && offsetof(Tail,mode)==52 && sizeof(constants)==256);
            const Tail tail{tuning->values,tuning->mode,tuning->focus,tuning->opacity};
            std::memcpy(static_cast<unsigned char*>(mapped)+sizeof(constants), &tail, sizeof(tail));
            if (tuning->mode && (explainPipeline_ || MakeExplainPipeline()) &&
                (explanation_ || MakeTexture(explanation_,format_,width_,height_))) explained_ = true;
        }
        recording.constants->Unmap(0, nullptr);

        auto* previous = constants.FeedbackHistoryValid ? payload_[previousIndex].Get() : nullptr;
        auto* current = payload_[previousIndex ^ 1u].Get();
        Bind(recording, { raw, fresh, guide, previous }, { Corrected(), current });

        ID3D12DescriptorHeap* heap[] { recording.descriptors.Get() };
        commands->SetDescriptorHeaps(1, heap);
        commands->SetComputeRootSignature(root_.Get());
        commands->SetPipelineState(explained_ ? explainPipeline_.Get() : pipeline_.Get());
        commands->SetComputeRootDescriptorTable(0, recording.descriptors->GetGPUDescriptorHandleForHeapStart());
        commands->SetComputeRootConstantBufferView(1, recording.constants->GetGPUVirtualAddress());
        if (previous)
        {
            const auto readHistory = Transition(previous, Write, Read);
            commands->ResourceBarrier(1, &readHistory);
        }
        commands->Dispatch((width_ + ThreadSize - 1) / ThreadSize, (height_ + ThreadSize - 1) / ThreadSize, 1);
        D3D12_RESOURCE_BARRIER barriers[3] { UavOrder(Corrected()), UavOrder(current) };
        if (previous) barriers[2] = Transition(previous, Read, Write);
        commands->ResourceBarrier(previous ? 3 : 2, barriers);
        if (explained_) { const auto order = UavOrder(explanation_.Get()); commands->ResourceBarrier(1,&order); }
        return true;
    }

private:
    bool HasExplanation() const { return variant_ != Variant::Legacy; }

    bool MakeExplainPipeline()
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc {};
        desc.pRootSignature = root_.Get();
        desc.CS = variant_ == Variant::Genshin ? D3D12_SHADER_BYTECODE{ nr_genshin_explain, sizeof(nr_genshin_explain) } :
            D3D12_SHADER_BYTECODE{ nr_tuned_explain, sizeof(nr_tuned_explain) };
        return SUCCEEDED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&explainPipeline_)));
    }
    bool InitPipeline()
    {
        const D3D12_DESCRIPTOR_RANGE ranges[] = {
            { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, SrvCount, 0, 0, 0 },
            { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, UavCount + unsigned(HasExplanation()), 0, 0, SrvCount }
        };
        D3D12_ROOT_PARAMETER parameters[2] {};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[0].DescriptorTable = { 2, ranges };
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[1].Descriptor = { 0, 0 };
        const D3D12_ROOT_SIGNATURE_DESC desc { 2, parameters };
        ComPtr<ID3DBlob> rootCode;
        if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &rootCode, nullptr)) ||
            FAILED(device_->CreateRootSignature(0, rootCode->GetBufferPointer(), rootCode->GetBufferSize(),
                                                IID_PPV_ARGS(&root_)))) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline {};
        pipeline.pRootSignature = root_.Get();
        pipeline.CS = { dlssnr_endpoint_cross_cso, sizeof(dlssnr_endpoint_cross_cso) };
        if (variant_ == Variant::Tuned) pipeline.CS = { nr_tuned_endpoint, sizeof(nr_tuned_endpoint) };
        if (variant_ == Variant::Genshin) pipeline.CS = { nr_genshin_endpoint, sizeof(nr_genshin_endpoint) };
        return SUCCEEDED(device_->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipeline_)));
    }

    bool InitRecordings()
    {
        const D3D12_DESCRIPTOR_HEAP_DESC descriptors { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
            SrvCount + UavCount + unsigned(HasExplanation()), D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
        const D3D12_HEAP_PROPERTIES heap { D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
            D3D12_MEMORY_POOL_UNKNOWN, 1, 1 };
        const D3D12_RESOURCE_DESC resource { D3D12_RESOURCE_DIMENSION_BUFFER, 0, HasExplanation() ? 512ull : sizeof(DlssNrDetailReuseConstants),
            1, 1, 1, DXGI_FORMAT_UNKNOWN, { 1, 0 }, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE };
        for (auto& recording : recordings_)
            if (FAILED(device_->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&recording.descriptors))) ||
                FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &resource,
                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&recording.constants)))) return false;
        return true;
    }

    bool MakeTexture(Texture& texture, DXGI_FORMAT format, unsigned width, unsigned height)
    {
        const D3D12_HEAP_PROPERTIES heap { D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
            D3D12_MEMORY_POOL_UNKNOWN, 1, 1 };
        const D3D12_RESOURCE_DESC desc { D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, width, height, 1, 1,
            format, { 1, 0 }, D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS };
        return SUCCEEDED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, Write, nullptr,
                                                          IID_PPV_ARGS(&texture)));
    }

    bool Matches(ID3D12Resource* resource, DXGI_FORMAT format) const
    {
        if (!resource) return false;
        const auto desc = resource->GetDesc();
        return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == width_ && desc.Height == height_ &&
            desc.Format == format && desc.DepthOrArraySize == 1 && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 &&
            !(desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
    }

    void Bind(const Recording& recording, const std::array<ID3D12Resource*, SrvCount>& inputs,
              const std::array<ID3D12Resource*, UavCount>& outputs)
    {
        auto handle = recording.descriptors->GetCPUDescriptorHandleForHeapStart();
        for (auto* input : inputs)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC view {};
            view.Format = input ? input->GetDesc().Format : PrivateFormat;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            device_->CreateShaderResourceView(input, &view, handle);
            handle.ptr += stride_;
        }
        for (auto* output : outputs)
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC view {};
            view.Format = output->GetDesc().Format;
            view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device_->CreateUnorderedAccessView(output, nullptr, &view, handle);
            handle.ptr += stride_;
        }
        if (HasExplanation()) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC view{}; view.Format=format_;
            view.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
            device_->CreateUnorderedAccessView(explained_ ? explanation_.Get() : nullptr,nullptr,&view,handle);
        }
    }

    static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                             D3D12_RESOURCE_STATES after)
    {
        D3D12_RESOURCE_BARRIER barrier {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = { resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
        return barrier;
    }

    static D3D12_RESOURCE_BARRIER UavOrder(ID3D12Resource* resource)
    {
        D3D12_RESOURCE_BARRIER barrier {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = resource;
        return barrier;
    }

    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12PipelineState> pipeline_;
    std::array<Recording, RecordingCount> recordings_;
    std::array<Texture, 2> payload_;
    Texture corrected_;
    Texture explanation_;
    ComPtr<ID3D12PipelineState> explainPipeline_;
    Variant variant_ = Variant::Legacy;
    bool explained_ = false;
    unsigned width_ = 0, height_ = 0, stride_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
};
}
