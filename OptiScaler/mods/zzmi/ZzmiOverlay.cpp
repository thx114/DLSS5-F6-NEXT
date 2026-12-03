#include "ZzmiOverlay.h"
#include "ZzmiMesh.h"
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <stdexcept>

namespace zzmi
{
using Microsoft::WRL::ComPtr;
namespace
{
void Check(HRESULT result, const char* message)
{
    if (FAILED(result)) throw std::runtime_error(message);
}

struct Shader
{
    ComPtr<ID3DBlob> code;
    UINT parameterBytes = 0;
};

Shader Compile(const std::filesystem::path& path, bool vertex)
{
    const D3D_SHADER_MACRO defines[]{{vertex ? "VERTEX_SHADER" : "PIXEL_SHADER", "1"},
                                      {"F6_DX12_BACKBUFFER", "1"}, {nullptr, nullptr}};
    Shader shader;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompileFromFile(path.c_str(), defines, nullptr, "main", vertex ? "vs_5_0" : "ps_5_0",
                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader.code, &errors)))
    {
        const auto diagnostic = errors ? std::string(static_cast<const char*>(errors->GetBufferPointer())) : "";
        throw std::runtime_error(gimi::PathUtf8(path) + ": cannot compile DX12 backbuffer shader. " + diagnostic);
    }
    ComPtr<ID3D11ShaderReflection> reflection;
    Check(D3DReflect(shader.code->GetBufferPointer(), shader.code->GetBufferSize(), IID_PPV_ARGS(&reflection)),
          "Reflect DX12 backbuffer shader failed");
    D3D11_SHADER_DESC desc{};
    Check(reflection->GetDesc(&desc), "Read DX12 backbuffer shader declaration failed");
    for (UINT i = 0; i < desc.BoundResources; ++i)
    {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        Check(reflection->GetResourceBindingDesc(i, &binding), "Read DX12 backbuffer shader binding failed");
        if (!vertex && binding.Type == D3D_SIT_TEXTURE && binding.Dimension == D3D_SRV_DIMENSION_TEXTURE2D &&
            binding.BindPoint == 100 && binding.BindCount == 1) continue;
        D3D11_SHADER_BUFFER_DESC parameters{};
        if (binding.Type != D3D_SIT_CBUFFER || binding.BindPoint != 0 || binding.BindCount != 1 ||
            FAILED(reflection->GetConstantBufferByName(binding.Name)->GetDesc(&parameters)) ||
            !parameters.Size || parameters.Size > sizeof(gimi::IniParameterImage))
            throw std::runtime_error(gimi::PathUtf8(path) + ": DX12 backbuffer shader expects IniParams at b0 and a pixel Texture2D at t100");
        shader.parameterBytes = parameters.Size;
    }
    return shader;
}

struct TargetKey
{
    ID3D12Device* device;
    DXGI_FORMAT format;
    auto operator<=>(const TargetKey&) const = default;
};

struct Pipeline
{
    ComPtr<ID3D12RootSignature> root;
    std::vector<ComPtr<ID3D12PipelineState>> states;
};

bool ColorFormat(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R16G16B16A16_FLOAT: return true;
    default: return false;
    }
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}
}

class OverlayShaders
{
    struct Program { Shader vertex, pixel; UINT count, first, parameterBytes; };
    std::vector<Program> programs_;
    std::map<TargetKey, Pipeline> pipelines_;
public:
    explicit OverlayShaders(std::span<const gimi::BackbufferShaderSpec> specs)
    {
        for (const auto& spec : specs)
        {
            auto vertex = Compile(spec.vertex, true), pixel = Compile(spec.pixel, false);
            const UINT bytes = (std::max)(vertex.parameterBytes, pixel.parameterBytes);
            programs_.push_back({std::move(vertex), std::move(pixel), spec.count, spec.first, bytes});
        }
    }
    const auto& ProgramAt(gimi::Id id) const { return programs_.at(id); }
    const Pipeline& For(ID3D12Device* device, DXGI_FORMAT format)
    {
        const TargetKey key{device, format};
        if (const auto found = pipelines_.find(key); found != pipelines_.end()) return found->second;
        D3D12_DESCRIPTOR_RANGE texture{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 100, 0, 0};
        D3D12_ROOT_PARAMETER parameters[2]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[0].Descriptor = {0, 0};
        parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[1].DescriptorTable = {1, &texture};
        parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        const D3D12_ROOT_SIGNATURE_DESC desc{2, parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> bytecode;
        Check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &bytecode, nullptr),
              "Serialize DX12 overlay root signature failed");
        Pipeline pipeline;
        Check(device->CreateRootSignature(0, bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
                                         IID_PPV_ARGS(&pipeline.root)), "Create DX12 overlay root signature failed");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = pipeline.root.Get();
        pso.BlendState.RenderTarget[0] = {TRUE, FALSE, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA,
            D3D12_BLEND_OP_ADD, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
            D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
        pso.SampleMask = UINT_MAX;
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;
        pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = format;
        pso.SampleDesc.Count = 1;
        for (const auto& program : programs_)
        {
            pso.VS = {program.vertex.code->GetBufferPointer(), program.vertex.code->GetBufferSize()};
            pso.PS = {program.pixel.code->GetBufferPointer(), program.pixel.code->GetBufferSize()};
            ComPtr<ID3D12PipelineState> state;
            Check(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&state)), "Create DX12 overlay pipeline failed");
            pipeline.states.push_back(std::move(state));
        }
        return pipelines_.emplace(key, std::move(pipeline)).first->second;
    }
};

std::shared_ptr<OverlayShaders> PrepareOverlayShaders(std::span<const gimi::BackbufferShaderSpec> specs)
{
    return specs.empty() ? nullptr : std::make_shared<OverlayShaders>(specs);
}

struct OverlayRenderer::State
{
    struct Frame
    {
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> fence;
        ComPtr<ID3D12DescriptorHeap> rtv, views;
        ComPtr<ID3D12Resource> target, upload;
        std::shared_ptr<const MeshPackage> package;
        const void* chain = nullptr;
        std::byte* mapped = nullptr;
        UINT64 value = 0;
        UINT uploadCapacity = 0, viewCapacity = 0;
        bool busy = false, signalKnown = false;

        explicit Frame(ID3D12Device* owner) : device(owner)
        {
            Check(owner->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)),
                  "Create DX12 overlay allocator failed");
            Check(owner->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                          IID_PPV_ARGS(&list)), "Create DX12 overlay list failed");
            Check(list->Close(), "Close initial DX12 overlay list failed");
            Check(owner->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "Create DX12 overlay fence failed");
            const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
            Check(owner->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&rtv)), "Create DX12 overlay RTV heap failed");
        }

        void Reserve(UINT bytes, UINT descriptors)
        {
            if (bytes > uploadCapacity)
            {
                D3D12_HEAP_PROPERTIES heap{};
                heap.Type = D3D12_HEAP_TYPE_UPLOAD;
                heap.CreationNodeMask = heap.VisibleNodeMask = 1;
                D3D12_RESOURCE_DESC desc{};
                desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                desc.Width = bytes;
                desc.Height = 1;
                desc.DepthOrArraySize = desc.MipLevels = 1;
                desc.SampleDesc.Count = 1;
                desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                ComPtr<ID3D12Resource> next;
                Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&next)), "Allocate DX12 overlay parameters failed");
                const D3D12_RANGE noRead{};
                Check(next->Map(0, &noRead, reinterpret_cast<void**>(&mapped)), "Map DX12 overlay parameters failed");
                upload = std::move(next);
                uploadCapacity = bytes;
            }
            if (descriptors > viewCapacity)
            {
                const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, descriptors,
                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
                ComPtr<ID3D12DescriptorHeap> next;
                Check(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&next)), "Allocate DX12 overlay SRV heap failed");
                views = std::move(next);
                viewCapacity = descriptors;
            }
        }

        void Collect() noexcept
        {
            if (!busy) return;
            if (!signalKnown) signalKnown = SUCCEEDED(queue->Signal(fence.Get(), value));
            if (!signalKnown) return;
            const auto completed = fence->GetCompletedValue();
            if (completed == UINT64_MAX || completed < value) return;
            busy = false;
            target.Reset();
            package.reset();
            queue.Reset();
            chain = nullptr;
        }
    };

    std::recursive_mutex mutex;
    std::array<std::unique_ptr<Frame>, 3> frames;
    std::atomic<bool> pending{false};

    void Collect()
    {
        bool any = false;
        for (const auto& frame : frames)
        {
            if (!frame) continue;
            frame->Collect();
            any |= frame->busy;
        }
        pending.store(any, std::memory_order_release);
    }
};

OverlayRenderer::OverlayRenderer() : state_(std::make_unique<State>()) {}
OverlayRenderer::~OverlayRenderer() = default;
bool OverlayRenderer::Pending() const noexcept { return state_->pending.load(std::memory_order_acquire); }

void OverlayRenderer::Collect() noexcept
{
    if (!Pending()) return;
    std::unique_lock lock(state_->mutex, std::try_to_lock);
    if (lock) state_->Collect();
}

HRESULT OverlayRenderer::BeginResize(IDXGISwapChain* chain, std::unique_lock<std::recursive_mutex>& hold) noexcept
{
    hold = std::unique_lock(state_->mutex, std::try_to_lock);
    if (!hold) return DXGI_ERROR_WAS_STILL_DRAWING;
    if (!Pending()) return S_OK;
    ComPtr<IUnknown> identity;
    if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&identity)))) return E_FAIL;
    state_->Collect();
    for (const auto& frame : state_->frames)
    {
        if (!frame || !frame->busy || frame->chain != identity.Get()) continue;
        if (!frame->signalKnown) return DXGI_ERROR_WAS_STILL_DRAWING;
        const HANDLE completed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!completed) return E_FAIL;
        const bool retired = SUCCEEDED(frame->fence->SetEventOnCompletion(frame->value, completed)) &&
            WaitForSingleObject(completed, 250) == WAIT_OBJECT_0;
        CloseHandle(completed);
        if (!retired) return DXGI_ERROR_WAS_STILL_DRAWING;
        frame->Collect();
        if (frame->busy) return DXGI_ERROR_WAS_STILL_DRAWING;
    }
    state_->Collect();
    return S_OK;
}

bool OverlayRenderer::Draw(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain3* chain,
                           const std::shared_ptr<const MeshPackage>& package, const gimi::BatchView& batch,
                           const gimi::IniParameterImage& initial)
{
    UINT draws = 0, parameterStride = 0;
    for (UINT i = 0; i < batch.count; ++i)
    {
        const auto& action = batch.actions[i];
        if (action.op != gimi::ActionOp::BackbufferDraw) continue;
        if (!action.binding.object || action.binding.object > package->buffers.size() ||
            !package->buffers[action.binding.object - 1].resource) return false;
        const auto& shader = package->overlayShaders->ProgramAt(action.debugOverlay);
        parameterStride = (std::max)(parameterStride, shader.parameterBytes);
        ++draws;
    }
    if (!draws) return true;
    parameterStride = (std::max)(256u, (parameterStride + 255) & ~255u);
    if (!chain || draws > UINT_MAX / parameterStride) return false;

    std::unique_lock lock(state_->mutex, std::try_to_lock);
    if (!lock) return false;
    state_->Collect();
    auto idle = std::find_if(state_->frames.begin(), state_->frames.end(), [](const auto& frame) { return !frame || !frame->busy; });
    if (idle == state_->frames.end()) return false;
    ComPtr<IUnknown> identity;
    ComPtr<ID3D12Resource> target;
    if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&identity))) ||
        FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target)))) return false;
    ComPtr<ID3D12Device> targetDevice;
    if (FAILED(target->GetDevice(IID_PPV_ARGS(&targetDevice))) || targetDevice.Get() != device) return false;
    const auto desc = target->GetDesc();
    if (!ColorFormat(desc.Format) || desc.SampleDesc.Count != 1 || !desc.Width || !desc.Height ||
        !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return false;
    auto& slot = *idle;
    if (!slot || slot->device.Get() != device || slot->value == UINT64_MAX - 1)
        slot = std::make_unique<State::Frame>(device);
    auto& frame = *slot;
    const auto& pipeline = package->overlayShaders->For(device, desc.Format);
    frame.Reserve(draws * parameterStride, draws);
    Check(frame.allocator->Reset(), "Reset DX12 overlay allocator failed");
    Check(frame.list->Reset(frame.allocator.Get(), nullptr), "Reset DX12 overlay list failed");
    auto* list = frame.list.Get();
    const auto renderTarget = frame.rtv->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target.Get(), nullptr, renderTarget);
    Transition(list, target.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->OMSetRenderTargets(1, &renderTarget, FALSE, nullptr);
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(desc.Width), static_cast<LONG>(desc.Height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetGraphicsRootSignature(pipeline.root.Get());
    ID3D12DescriptorHeap* heaps[]{frame.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const auto increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const auto cpu = frame.views->GetCPUDescriptorHandleForHeapStart();
    const auto gpu = frame.views->GetGPUDescriptorHandleForHeapStart();
    const auto address = frame.upload->GetGPUVirtualAddress();
    auto parameters = initial;
    UINT index = 0;
    gimi::Id shaderId = gimi::InvalidId;
    for (UINT i = 0; i < batch.count; ++i)
    {
        const auto& action = batch.actions[i];
        if (action.op == gimi::ActionOp::SetParameter)
        {
            parameters[action.parameter] = action.value;
            continue;
        }
        if (action.op != gimi::ActionOp::BackbufferDraw) continue;
        const auto& program = package->overlayShaders->ProgramAt(action.debugOverlay);
        if (shaderId != action.debugOverlay)
        {
            shaderId = action.debugOverlay;
            list->SetPipelineState(pipeline.states[shaderId].Get());
        }
        const size_t offset = size_t(index) * parameterStride;
        std::memcpy(frame.mapped + offset, parameters.data(), program.parameterBytes);
        device->CreateShaderResourceView(package->buffers[action.binding.object - 1].resource.Get(), nullptr,
                                         {cpu.ptr + size_t(index) * increment});
        list->SetGraphicsRootConstantBufferView(0, address + offset);
        list->SetGraphicsRootDescriptorTable(1, {gpu.ptr + UINT64(index) * increment});
        list->DrawInstanced(program.count, 1, program.first, 0);
        ++index;
    }
    Transition(list, target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    Check(list->Close(), "Close DX12 overlay commands failed");
    frame.package = package;
    frame.target = std::move(target);
    frame.queue = queue;
    frame.chain = identity.Get();
    frame.busy = true;
    state_->pending.store(true, std::memory_order_release);
    ID3D12CommandList* lists[]{list};
    queue->ExecuteCommandLists(1, lists);
    frame.signalKnown = SUCCEEDED(queue->Signal(frame.fence.Get(), ++frame.value));
    return true;
}
}
