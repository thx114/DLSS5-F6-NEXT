#include "ZzmiSkinning.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace zzmi
{
using Microsoft::WRL::ComPtr;
namespace
{
constexpr char Compute[] = R"(
struct Vertex { float3 position; float3 normal; float4 tangent; };
struct Influence { float4 weights; uint4 bones; };
struct Bone { float4 r0, r1, r2, r3; };
StructuredBuffer<Vertex> rest : register(t0);
StructuredBuffer<Influence> influences : register(t1);
StructuredBuffer<Bone> palette : register(t2);
RWStructuredBuffer<Vertex> posed : register(u0);
RWStructuredBuffer<Bone> snapshot : register(u0);
cbuffer Params : register(b0) { uint vertices; };
[numthreads(64,1,1)]
void copyPalette(uint id : SV_DispatchThreadID)
{
    if (id < vertices) snapshot[id] = palette[id];
}
[numthreads(64,1,1)]
void main(uint id : SV_DispatchThreadID)
{
    if (id >= vertices) return;
    Vertex v = rest[id];
    Influence skin = influences[id];
    float3 x = 0, y = 0, z = 0, translation = 0;
    [unroll] for (uint i=0; i<4; ++i)
    {
        Bone bone = palette[skin.bones[i]];
        x += skin.weights[i] * bone.r0.xyz;
        y += skin.weights[i] * bone.r1.xyz;
        z += skin.weights[i] * bone.r2.xyz;
        translation += skin.weights[i] * bone.r3.xyz;
    }
    float3x3 rotation = float3x3(x,y,z);
    v.position = mul(v.position, rotation) + translation;
    v.normal = mul(v.normal, rotation);
    v.tangent.xyz = mul(v.tangent.xyz, rotation);
    posed[id] = v;
}
)";

void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
}

SkinningPipeline::SkinningPipeline(ID3D12Device* device)
{
    D3D12_ROOT_PARAMETER params[5]{};
    for (UINT i=0; i<3; ++i)
    {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[i].Descriptor.ShaderRegister = i;
    }
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[4].Constants.Num32BitValues = 1;
    D3D12_ROOT_SIGNATURE_DESC layout{5, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> signature, code, error;
    Require(SUCCEEDED(D3D12SerializeRootSignature(&layout,D3D_ROOT_SIGNATURE_VERSION_1,&signature,&error)), "Cannot serialize ZZMI skinning layout");
    Require(SUCCEEDED(device->CreateRootSignature(0,signature->GetBufferPointer(),signature->GetBufferSize(),IID_PPV_ARGS(&root_))), "Cannot create ZZMI skinning root signature");
    const auto compile = [&](const char* entry, ComPtr<ID3D12PipelineState>& pipeline) {
        if (FAILED(D3DCompile(Compute,sizeof(Compute)-1,"ZZMI skinning",nullptr,nullptr,entry,"cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,
                              code.ReleaseAndGetAddressOf(),error.ReleaseAndGetAddressOf())))
            throw std::runtime_error(error ? static_cast<const char*>(error->GetBufferPointer()) : "Cannot compile ZZMI skinning shader");
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root_.Get();
        desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        Require(SUCCEEDED(device->CreateComputePipelineState(&desc,IID_PPV_ARGS(&pipeline))), "Cannot create ZZMI skinning PSO");
    };
    compile("main", pipeline_);
    compile("copyPalette", copyPalette_);
    D3D12_INDIRECT_ARGUMENT_DESC args[3]{};
    args[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
    args[0].VertexBuffer.Slot = 0;
    args[1] = args[0];
    args[1].VertexBuffer.Slot = 3;
    args[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC draw{sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), 1, args + 2, 0};
    Require(SUCCEEDED(device->CreateCommandSignature(&draw, nullptr, IID_PPV_ARGS(&originalDraw_))), "Cannot create ZZMI original draw command");
    draw.ByteStride += sizeof(D3D12_VERTEX_BUFFER_VIEW);
    draw.NumArgumentDescs = 2;
    args[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    draw.pArgumentDescs = args;
    Require(SUCCEEDED(device->CreateCommandSignature(&draw, nullptr, IID_PPV_ARGS(&posedDraw_))), "Cannot create ZZMI posed draw command");
    args[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
    draw.ByteStride += sizeof(D3D12_VERTEX_BUFFER_VIEW);
    draw.NumArgumentDescs = 3;
    Require(SUCCEEDED(device->CreateCommandSignature(&draw, nullptr, IID_PPV_ARGS(&motionDraw_))), "Cannot create ZZMI motion draw command");
}

void SkinningPipeline::Snapshot(ID3D12GraphicsCommandList* list, SkinPalette palette, D3D12_GPU_VIRTUAL_ADDRESS output) const
{
    list->SetPipelineState(copyPalette_.Get());
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootShaderResourceView(2, palette.address);
    list->SetComputeRootUnorderedAccessView(3, output);
    list->SetComputeRoot32BitConstant(4, palette.matrices, 0);
    list->Dispatch((palette.matrices + 63) / 64, 1, 1);
}

uint32_t SkinningPipeline::RequiredBones(std::span<const unsigned char> influences)
{
    Require(!influences.empty() && influences.size()%sizeof(SkinInfluence)==0, "Invalid ZZMI influence stream size");
    uint32_t maxIndex = 0;
    for (size_t offset=0; offset<influences.size(); offset+=sizeof(SkinInfluence))
    {
        SkinInfluence vertex;
        std::memcpy(&vertex,influences.data()+offset,sizeof(vertex));
        float sum = 0;
        for (unsigned i=0; i<4; ++i)
        {
            Require(std::isfinite(vertex.weights[i]) && vertex.weights[i] >= 0, "Invalid ZZMI skin weight");
            sum += vertex.weights[i];
            maxIndex = (std::max)(maxIndex, vertex.bones[i]);
        }
        Require(std::abs(sum - 1.0f) < 0.002f, "Invalid ZZMI skin weight sum");
    }
    Require(maxIndex < UINT32_MAX, "Invalid ZZMI bone index");
    return maxIndex + 1;
}

void SkinningPipeline::Record(ID3D12GraphicsCommandList* list, const D3D12_VERTEX_BUFFER_VIEW& rest,
    const D3D12_VERTEX_BUFFER_VIEW& influences, SkinPalette palette, uint32_t requiredBones,
    const D3D12_VERTEX_BUFFER_VIEW& output) const
{
    const auto valid = [](const D3D12_VERTEX_BUFFER_VIEW& view, UINT stride) {
        return view.BufferLocation && view.BufferLocation % 4 == 0 && view.StrideInBytes == stride &&
               view.SizeInBytes && view.SizeInBytes % stride == 0;
    };
    Require(list && valid(rest,40) && valid(influences,32) && palette.address && palette.address % 4 == 0 && valid(output,40), "Invalid ZZMI skin stream layout");
    const auto count = rest.SizeInBytes / 40;
    Require(count == influences.SizeInBytes / 32 && count == output.SizeInBytes / 40 && requiredBones &&
        requiredBones <= palette.matrices && count <= 64u * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION,
        "ZZMI skin streams do not cover the mesh or its palette");
    list->SetPipelineState(pipeline_.Get());
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootShaderResourceView(0,rest.BufferLocation);
    list->SetComputeRootShaderResourceView(1,influences.BufferLocation);
    list->SetComputeRootShaderResourceView(2,palette.address);
    list->SetComputeRootUnorderedAccessView(3,output.BufferLocation);
    list->SetComputeRoot32BitConstant(4,count,0);
    list->Dispatch((count+63)/64,1,1);
}
}
