#include "pch.h"
#include "HoYoShadeDepth.h"
#include <native/NativeSubmissionReceipt.h>
#include <d3dcompiler.h>
#include <cstring>
#include <stdexcept>

namespace HoYoShade::Depth
{
namespace
{
template<class A, class B> bool Same(A* a, B* b) noexcept
{
    Microsoft::WRL::ComPtr<IUnknown> x, y;
    return a && b && SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&x))) &&
        SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&y))) && x.Get() == y.Get();
}
bool FenceValid(ID3D12Fence* fence, uint64_t value) noexcept
{
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    return fence && value && value != UINT64_MAX &&
        SUCCEEDED(fence->GetDevice(IID_PPV_ARGS(&device))) && device &&
        SUCCEEDED(device->GetDeviceRemovedReason()) && fence->GetCompletedValue() != UINT64_MAX;
}
constexpr char DepthTransformShader[] = R"hlsl(
Texture2D<float> Source : register(t0);
RWTexture2D<float> Target : register(u0);
cbuffer Direction : register(b0) { uint Flags; }
[numthreads(8, 8, 1)]
void main(uint3 p : SV_DispatchThreadID)
{
    uint w, h;
    Source.GetDimensions(w, h);
    if (p.x >= w || p.y >= h) return;
    uint y = (Flags & 2) ? h - 1 - p.y : p.y;
    float z = Source.Load(int3(p.x, y, 0));
    Target[p.xy] = (Flags & 1) ? 1.0 - z : z;
}
)hlsl";
bool MatchesCopyView(reshade::api::device& device, reshade::api::resource resource, reshade::api::resource_view srv,
    uint32_t width, uint32_t height, DXGI_FORMAT storage, DXGI_FORMAT typed)
{
    using namespace reshade::api;
    if (!srv.handle || device.get_resource_from_view(srv).handle != resource.handle) return false;
    const auto texture = device.get_resource_desc(resource);
    if (texture.type != resource_type::texture_2d || texture.texture.width != width || texture.texture.height != height ||
        texture.texture.depth_or_layers != 1 || texture.texture.levels != 1 || texture.texture.samples != 1 ||
        static_cast<DXGI_FORMAT>(texture.texture.format) != storage) return false;
    const auto view = device.get_resource_view_desc(srv);
    if (view.type != resource_view_type::texture_2d || static_cast<DXGI_FORMAT>(view.format) != typed ||
        view.texture.first_level != 0 || (view.texture.levels != 1 && view.texture.levels != UINT32_MAX) ||
        view.texture.first_layer != 0) return false;
    // A D3D11 TEXTURE2D view has no array fields. The SDK leaves layers at
    // zero; the backing allocation above has already proved one layer.
    return view.texture.layers == 1 || view.texture.layers == UINT32_MAX ||
        (device.get_api() == device_api::d3d11 && view.texture.layers == 0);
}
bool PrepareTransform(reshade::api::device& device, Cache& cache)
{
    using namespace reshade::api;
    if (cache.transformPipeline.handle) return true;
    if (!device.check_format_support(format::r32_float, resource_usage::unordered_access)) return false;
    Microsoft::WRL::ComPtr<ID3DBlob> code;
    if (FAILED(D3DCompile(DepthTransformShader, sizeof(DepthTransformShader) - 1, "BeforeSR depth direction",
        nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr))) return false;
    const resource_desc desc(cache.width, cache.height, 1, 1, format::r32_float, 1, memory_heap::default_,
        resource_usage::shader_resource | resource_usage::unordered_access);
    const resource_view_desc view(format::r32_float, 0, 1, 0, 1);
    const pipeline_layout_param params[] {
        constant_range{0, 0, 0, 4, shader_stage::compute},
        descriptor_range{0, 0, 0, 1, shader_stage::compute, 1, descriptor_type::texture_shader_resource_view},
        descriptor_range{0, 0, 0, 1, shader_stage::compute, 1, descriptor_type::texture_unordered_access_view},
    };
    shader_desc shader{code->GetBufferPointer(), code->GetBufferSize()};
    const pipeline_subobject compute{pipeline_subobject_type::compute_shader, 1, &shader};
    return device.create_resource(desc, nullptr, resource_usage::shader_resource, &cache.transformed) &&
        device.create_resource_view(cache.transformed, resource_usage::shader_resource, view, &cache.transformedSrv) &&
        MatchesCopyView(device, cache.transformed, cache.transformedSrv, cache.width, cache.height,
            DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT) &&
        device.create_resource_view(cache.transformed, resource_usage::unordered_access, view, &cache.transformedUav) &&
        device.create_pipeline_layout(static_cast<uint32_t>(std::size(params)), params, &cache.transformLayout) &&
        device.create_pipeline(cache.transformLayout, 1, &compute, &cache.transformPipeline);
}

bool PrepareTransformSource(reshade::api::device& device, Cache& cache, const Access& input)
{
    using namespace reshade::api;
    if (cache.transformSource.Get() == input.resource && cache.transformSourceSrv.handle) return true;
    if (cache.transformSourceSrv.handle) device.destroy_resource_view(cache.transformSourceSrv);
    cache.transformSourceSrv = {0};
    cache.transformSource.Reset();
    const resource source{reinterpret_cast<uint64_t>(input.resource)};
    if (!device.create_resource_view(source, resource_usage::shader_resource,
            resource_view_desc(format::r32_float, 0, 1, 0, 1), &cache.transformSourceSrv) ||
        !MatchesCopyView(device, source, cache.transformSourceSrv, input.width, input.height,
            cache.sourceFormat, DXGI_FORMAT_R32_FLOAT)) {
        if (cache.transformSourceSrv.handle) device.destroy_resource_view(cache.transformSourceSrv);
        cache.transformSourceSrv = {0};
        return false;
    }
    cache.transformSource = input.resource;
    return true;
}
// Source annotations are private runtime parameters, never compile definitions
// or edits to the natural runtime's global preset. bufready_depth is standard.
void Uniforms(reshade::api::effect_runtime* runtime, bool available, const Access* input)
{
    runtime->enumerate_uniform_variables(nullptr, [=](auto* r, auto variable) {
        char source[64]{};
        if (!r->get_annotation_string_from_uniform_variable(variable, "source", source)) return;
        bool value = false;
        if (!std::strcmp(source, "bufready_depth")) value = available;
        else if (!std::strcmp(source, "hoyoshade_depth_reversed")) value = available && input && input->reversed;
        else if (!std::strcmp(source, "hoyoshade_depth_y_flipped")) value = available && input && input->yFlipped;
        else if (!std::strcmp(source, "hoyoshade_depth_validity_paired")) value = available && input && input->validityPaired;
        else return;
        r->set_uniform_value_bool(variable, &value, 1);
    });
}
// Retains the entire content owner, not a standalone ComPtr. An uncertain read
// intentionally retains this bounded admission for process lifetime. There is
// no registry and no SDK/GPU work in destruction or quarantine.
class RetainedReader : public Reader, public std::enable_shared_from_this<RetainedReader>
{
    std::shared_ptr<RetainedReader> quarantine_;
protected:
    Microsoft::WRL::ComPtr<ID3D12Fence> done_;
    uint64_t doneValue_ = 0;
public:
    void Quarantine() noexcept override { quarantine_ = weak_from_this().lock(); }
    bool BindCompletion(ID3D12Fence* fence, uint64_t value) noexcept override
    {
        if (done_ || !FenceValid(fence, value)) { Quarantine(); return false; }
        done_ = fence; doneValue_ = value;
        return true;
    }
};
class NativeReader final : public RetainedReader
{
public:
    native::BridgeDepthLeasePtr lease;
    native::NativeSubmission producer;
    Microsoft::WRL::ComPtr<ID3D12Resource> color;
    Microsoft::WRL::ComPtr<ID3D12Fence> inputFence, producerFence;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    uint64_t inputValue = 0, producerValue = 0, frame = 0, generation = 0, batch = 0;
    uint64_t stream = 0, streamGeneration = 0, epoch = 0;
    ID3D12Resource* depth = nullptr;
    DWORD thread = GetCurrentThreadId();
    bool Validate(const Access& a) const noexcept override
    {
        if (GetCurrentThreadId() != thread || !producer || !lease || !lease->Ready() ||
            a.resource != depth || a.queue != queue.Get() || a.readyFence != producerFence.Get() ||
            a.readyValue != producerValue || a.owner != stream || a.generation != streamGeneration ||
            a.frame != frame || a.epoch != epoch ||
            !lease->MatchesReader(depth, inputFence.Get(), inputValue)) return false;
        Microsoft::WRL::ComPtr<ID3D12Device> colorDevice, fenceDevice;
        return SUCCEEDED(color->GetDevice(IID_PPV_ARGS(&colorDevice))) &&
            SUCCEEDED(producerFence->GetDevice(IID_PPV_ARGS(&fenceDevice))) &&
            producer->Matches(color.Get(), queue.Get(), queue.Get(), producerFence.Get(), producerValue,
                colorDevice.Get(), fenceDevice.Get(), frame, generation, batch);
    }
    bool BindCompletion(ID3D12Fence* fence, uint64_t value) noexcept override
    {
        Microsoft::WRL::ComPtr<ID3D12Device> producerOwner, consumerOwner;
        if (!fence || FAILED(producerFence->GetDevice(IID_PPV_ARGS(&producerOwner))) ||
            FAILED(fence->GetDevice(IID_PPV_ARGS(&consumerOwner))) ||
            !Same(producerOwner.Get(), consumerOwner.Get())) { Quarantine(); return false; }
        // The parent FrameInput reader is already begun. Do NOT consume its
        // one-shot BindReaderCompletion: source.Return binds the final native
        // consumer fence, ordered after this owned batch on the same queue.
        // Its failure path retains the parent rather than minting completion.
        return RetainedReader::BindCompletion(fence, value);
    }
};

}


bool BindTexture(reshade::api::effect_runtime* runtime,reshade::api::resource_view view,bool reversed,bool yFlipped)
{
    if(!runtime || !view.handle)return false;
    bool reflected=false;
    try {
        runtime->update_texture_bindings("DEPTH",view,view);
        runtime->enumerate_texture_variables(nullptr,[&](auto* r,auto variable) {
            reshade::api::resource_view a{0},b{0};r->get_texture_binding(variable,&a,&b);
            reflected|=a.handle==view.handle && b.handle==view.handle;
        });
        Access facts;facts.reversed=reversed;facts.yFlipped=yFlipped;
        Uniforms(runtime,reflected,&facts);
    } catch (...) { ResetReadiness(runtime); throw; }
    return reflected;
}
void ResetReadiness(reshade::api::effect_runtime* runtime)
{
    if (runtime) Uniforms(runtime, false, nullptr);
}
void Clear(reshade::api::effect_runtime* runtime)
{
    if (!runtime) return;
    // Clear the readiness flag first, including partial/throwing SDK updates.
    Uniforms(runtime, false, nullptr);
    runtime->update_texture_bindings("DEPTH", {0}, {0});
}
void Cache::DestroyChecked(reshade::api::device& owner)
{
    if (device && device != &owner) throw std::logic_error("foreign SDK depth cache");
    if (transformPipeline.handle) { owner.destroy_pipeline(transformPipeline); transformPipeline = {0}; }
    if (transformLayout.handle) { owner.destroy_pipeline_layout(transformLayout); transformLayout = {0}; }
    if (transformedUav.handle) { owner.destroy_resource_view(transformedUav); transformedUav = {0}; }
    if (transformedSrv.handle) { owner.destroy_resource_view(transformedSrv); transformedSrv = {0}; }
    if (transformed.handle) { owner.destroy_resource(transformed); transformed = {0}; }
    if (transformSourceSrv.handle) { owner.destroy_resource_view(transformSourceSrv); transformSourceSrv = {0}; }
    transformSource.Reset();
    if (srv.handle) { owner.destroy_resource_view(srv); srv = {0}; }
    if (copy.handle) { owner.destroy_resource(copy); copy = {0}; }
    width = height = 0; sourceFormat = typedFormat = DXGI_FORMAT_UNKNOWN; device = nullptr;
}
void Cache::Destroy(reshade::api::device* owner) noexcept
{
    if (!owner || (device && device != owner)) return;
    try { DestroyChecked(*owner); } catch (...) { quarantined = true; }
}
reshade::api::resource_view Cache::RecordCopy(reshade::api::command_list* list, reshade::api::resource source,
    Transform transform)
{
    using namespace reshade::api;
    list->barrier(copy, resource_usage::shader_resource, resource_usage::copy_dest);
    list->copy_resource(source, copy);
    list->barrier(copy, resource_usage::copy_dest, resource_usage::shader_resource);
    return transform == Transform::None ? srv : RecordTransform(list, srv, transform);
}

reshade::api::resource_view Cache::RecordTransform(reshade::api::command_list* list,
    reshade::api::resource_view source, Transform transform)
{
    using namespace reshade::api;
    list->barrier(transformed, resource_usage::shader_resource, resource_usage::unordered_access);
    const uint32_t constants[4]{static_cast<uint32_t>(transform)};
    list->bind_pipeline(pipeline_stage::compute_shader, transformPipeline);
    list->push_constants(shader_stage::compute, transformLayout, 0, 0, 4, constants);
    list->push_descriptors(shader_stage::compute, transformLayout, 1,
        {{0}, 0, 0, 1, descriptor_type::texture_shader_resource_view, &source});
    list->push_descriptors(shader_stage::compute, transformLayout, 2,
        {{0}, 0, 0, 1, descriptor_type::texture_unordered_access_view, &transformedUav});
    list->dispatch((width + 7) / 8, (height + 7) / 8, 1);
    if (device->get_api() == device_api::d3d11) {
        // Release the UAV before ReShade tries to bind this resource as DEPTH.
        const resource_view unbind{0};
        list->push_descriptors(shader_stage::compute, transformLayout, 2,
            {{0}, 0, 0, 1, descriptor_type::texture_unordered_access_view, &unbind});
    }
    list->barrier(transformed, resource_usage::unordered_access, resource_usage::shader_resource);
    return transformedSrv;
}
Prepared::Prepared(const Access& input, reshade::api::device* device, Cache& cache, Transform transform, bool samplesSource)
    : input_(input), device_(device), transform_(transform), cache_(&cache), lifetime_(input.reader), samplesSource_(samplesSource) {}
Prepared::~Prepared()
{
    if (lifetime_.Began() && (!lifetime_.Completed() || lifetime_.Quarantined())) cache_->quarantined = true;
}
void Prepared::Transition(ID3D12GraphicsCommandList* list, D3D12_RESOURCE_STATES readState, bool restore)
{
    if (input_.entryState == readState) return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = input_.resource;
    barrier.Transition.Subresource = input_.subresource;
    barrier.Transition.StateBefore = restore ? readState : input_.entryState;
    barrier.Transition.StateAfter = restore ? input_.entryState : readState;
    list->ResourceBarrier(1, &barrier);
}
bool Prepared::Bind(reshade::api::effect_runtime* runtime, bool requireMxaoInput)
{
    const auto view = transform_ == Transform::None ? cache_->srv : cache_->transformedSrv;
    if (!runtime || runtime->get_device() != device_ || cache_->quarantined || !view.handle) return false;
    ResetReadiness(runtime);
    bool reflectedCatalog = false;
    const auto reflected = [&] {
        if (requireMxaoInput) {
            const auto input = runtime->find_texture_variable("MartysMods_MXAO.fx", "DepthInputTex");
            if (!input.handle) return false;
            reflectedCatalog = true;
            reshade::api::resource_view linear{}, srgb{};
            runtime->get_texture_binding(input, &linear, &srgb);
            return linear.handle == view.handle && srgb.handle == view.handle;
        }
        bool bound = false;
        runtime->enumerate_texture_variables(nullptr, [&](auto* r, auto variable) {
            reflectedCatalog = true;
            reshade::api::resource_view linear{0}, srgb{0};
            r->get_texture_binding(variable, &linear, &srgb);
            if (linear.handle == view.handle && srgb.handle == view.handle) bound = true;
        });
        return bound;
    };
    bool bound = reflected();
    if (!bound && reflectedCatalog) {
        runtime->update_texture_bindings("DEPTH", view, view);
        bound = reflected();
    }
    if (bound) runtime_ = runtime;
    return bound;
}
bool Prepared::Record(reshade::api::effect_runtime* runtime, reshade::api::command_list* sdkList,
                      ID3D12GraphicsCommandList* nativeList, ID3D12CommandQueue* recordingQueue, bool flipDepth)
{
    if (!runtime || runtime_ != runtime || runtime->get_device() != device_ || cache_->quarantined ||
        !sdkList || sdkList->get_device() != device_ || !recordingQueue ||
        recordingQueue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT || !nativeList ||
        sdkList->get_native() != reinterpret_cast<uint64_t>(nativeList) ||
        nativeList->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || !input_.reader->Validate(input_)) return false;
    const auto* sdkQueue = runtime->get_command_queue();
    if (!sdkQueue || sdkQueue->get_native() != reinterpret_cast<uint64_t>(recordingQueue)) return false;
    Microsoft::WRL::ComPtr<ID3D12Device> listOwner, queueOwner, producerOwner;
    if (FAILED(nativeList->GetDevice(IID_PPV_ARGS(&listOwner))) ||
        FAILED(recordingQueue->GetDevice(IID_PPV_ARGS(&queueOwner))) || !Same(listOwner.Get(), queueOwner.Get()) ||
        (recordingQueue != input_.queue && (FAILED(input_.queue->GetDevice(IID_PPV_ARGS(&producerOwner))) ||
            !Same(queueOwner.Get(), producerOwner.Get())))) return false;
    if (!lifetime_.Begin()) return false;
    list_ = sdkList; nativeList_ = nativeList;
    const auto state = samplesSource_ ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_SOURCE;
    Transition(nativeList, state, false);
    if (samplesSource_) cache_->RecordTransform(sdkList, cache_->transformSourceSrv, transform_);
    else cache_->RecordCopy(sdkList, {reinterpret_cast<uint64_t>(input_.resource)}, transform_);
    Transition(nativeList, state, true);
    restored_ = true; lifetime_.Restored();
    Access facts;
    facts.reversed = input_.reversed != ReversesZ(transform_);
    facts.yFlipped = (input_.yFlipped != flipDepth) != FlipsY(transform_);
    facts.validityPaired = input_.validityPaired;
    Uniforms(runtime, true, &facts);
    return true;
}
void Prepared::End(reshade::api::effect_runtime* runtime, reshade::api::command_list* sdkList,
                   ID3D12GraphicsCommandList* nativeList)
{
    if (!restored_ || runtime != runtime_ || sdkList != list_ || nativeList != nativeList_ ||
        !sdkList || sdkList->get_device() != device_ || !nativeList ||
        sdkList->get_native() != reinterpret_cast<uint64_t>(nativeList)) {
        cache_->quarantined = true; lifetime_.Quarantine(); throw std::logic_error("HoYoShade depth reader list changed");
    }
    ResetReadiness(runtime);
}
bool Prepared::Complete(ID3D12Fence* fence, uint64_t value) noexcept
{
    const bool completed = lifetime_.Complete(fence, value);
    if (!completed) cache_->quarantined = true;
    return completed;
}
std::shared_ptr<Prepared> Prepare(const Access& a, ID3D12Device* nativeDevice,
                                 reshade::api::device* sdkDevice, Cache& cache, reshade::api::effect_runtime* runtime,
                                 Transform transform)
{
    if (cache.quarantined || !a.resource || !a.reader || !nativeDevice || !sdkDevice || !a.owner || !a.generation || !a.epoch ||
        !a.queue || a.queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        !FenceValid(a.readyFence, a.readyValue) || !Compatible(a.resource->GetDesc(), a) ||
        !a.reader->Validate(a) || sdkDevice->get_api() != reshade::api::device_api::d3d12 ||
        (transform != Transform::None && a.validityPaired)) return {};
    Microsoft::WRL::ComPtr<ID3D12Device> resourceDevice;
    if (FAILED(a.resource->GetDevice(IID_PPV_ARGS(&resourceDevice))) ||
        !Same(resourceDevice.Get(), nativeDevice) || FAILED(nativeDevice->GetDeviceRemovedReason())) return {};
    // Reader validates queue/ready in its actual producer domain (which may
    // expose a separately receipted public device). No native SDK-pointer cast.
    const reshade::api::resource resource{reinterpret_cast<uint64_t>(a.resource)};
    const auto desc = sdkDevice->get_resource_desc(resource);
    if (desc.type != reshade::api::resource_type::texture_2d || desc.texture.width != a.width ||
        desc.texture.height != a.height || desc.texture.depth_or_layers != 1 || desc.texture.levels != 1 ||
        desc.texture.samples != 1 || static_cast<DXGI_FORMAT>(desc.texture.format) != a.resource->GetDesc().Format) return {};
    const auto storage = a.resource->GetDesc().Format;
    const bool canSampleSource = a.typedFormat == DXGI_FORMAT_R32_FLOAT && a.sharedShaderRead && transform != Transform::None &&
        a.entryState == D3D12_RESOURCE_STATE_COMMON &&
        (a.resource->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS);
    if (!PrepareCopy(sdkDevice, runtime, cache, a.width, a.height, storage, a.typedFormat, transform)) return {};
    const bool samplesSource = canSampleSource && PrepareTransformSource(*sdkDevice, cache, a);
    return std::make_shared<Prepared>(a, sdkDevice, cache, transform, samplesSource);
}
bool PrepareCopy(reshade::api::device* sdkDevice, reshade::api::effect_runtime* runtime, Cache& cache,
    uint32_t width, uint32_t height, DXGI_FORMAT sourceFormat, DXGI_FORMAT typedFormat, Transform transform)
{
    if (!sdkDevice || cache.quarantined || (cache.device && cache.device != sdkDevice) ||
        (transform != Transform::None && !ScalarDepthView(typedFormat))) return false;
    if (!cache.srv.handle || cache.width != width || cache.height != height ||
        cache.sourceFormat != sourceFormat || cache.typedFormat != typedFormat) {
        // The preceding read has retired. Revoke either DEPTH view before freeing it.
        if (cache.srv.handle) Clear(runtime);
        cache.DestroyChecked(*sdkDevice);
        reshade::api::resource_desc copyDesc(width, height, 1, 1,
            static_cast<reshade::api::format>(sourceFormat), 1, reshade::api::memory_heap::default_,
            reshade::api::resource_usage::shader_resource | reshade::api::resource_usage::copy_dest);
        const reshade::api::resource_view_desc viewDesc(static_cast<reshade::api::format>(typedFormat), 0, 1, 0, 1);
        cache.device = sdkDevice;
        if (!sdkDevice->create_resource(copyDesc, nullptr, reshade::api::resource_usage::shader_resource, &cache.copy) ||
            !sdkDevice->create_resource_view(cache.copy, reshade::api::resource_usage::shader_resource, viewDesc, &cache.srv) ||
            !MatchesCopyView(*sdkDevice, cache.copy, cache.srv, width, height, sourceFormat, typedFormat)) {
            cache.DestroyChecked(*sdkDevice); return false;
        }
        cache.width = width; cache.height = height; cache.sourceFormat = sourceFormat; cache.typedFormat = typedFormat;
    }
    if (transform != Transform::None && !PrepareTransform(*sdkDevice, cache)) {
        Clear(runtime);
        cache.DestroyChecked(*sdkDevice);
        return false;
    }
    return true;
}
Input FromNative(const native::FrameInput& frame, ID3D12CommandQueue* queue, const native::SyncPoint& ready,
                 uint64_t stream, uint64_t generation) noexcept
{
    try {
        // GenericDepth's short snapshot has no content-owning reader capability.
        // Never manufacture one from its raw COM pointer or pick one split copy.
        // BeforeNR/final effects address the final picture. A retained raw SR
        // plane is not a Scene/Picture UV mapping, even at matching extents.
        // Preserve its parent lease; only the optional effect binding is refused.
        if (frame.depthCoordinates != native::DepthCoordinates::Picture ||
            frame.depthCount != 1 || !frame.depth[0] || !frame.depthLease || !frame.depthProducerReady ||
            !frame.depthCoverage || !frame.depthEpoch || !frame.depthGeneration || !frame.depthPictureSerial ||
            frame.depthResource != frame.depth[0] || frame.depthOriginX || frame.depthOriginY ||
            !ready.submission || !queue || !ready.fence || !ready.value) return {};
        const auto desc = frame.depth[0]->GetDesc();
        // The bridge shares simultaneous-access textures. Producer Execute has
        // completed recording; these textures decay to COMMON at the batch end.
        // Unknown non-simultaneous-access entry state must remain unavailable.
        if (!(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)) return {};
        auto reader = std::make_shared<NativeReader>();
        reader->lease = frame.depthLease; reader->producer = ready.submission; reader->color = frame.picture;
        reader->depth = frame.depth[0]; reader->inputFence = frame.ready.fence; reader->inputValue = frame.ready.value;
        reader->producerFence = ready.fence; reader->producerValue = ready.value; reader->queue = queue;
        reader->generation = ready.submission->Generation(); reader->batch = ready.submission->Batch();
        reader->frame = frame.frame; reader->stream = stream; reader->streamGeneration = generation; reader->epoch = frame.depthEpoch;
        Access a;
        a.resource = frame.depth[0]; a.typedFormat = frame.depthView; a.width = frame.depthWidth; a.height = frame.depthHeight;
        a.stateKnown = a.directionKnown = true; a.entryState = D3D12_RESOURCE_STATE_COMMON;
        a.reversed = frame.depthReversed; a.yFlipped = frame.depthYFlip; a.validityPaired = frame.depthValidityPaired;
        a.queue = queue; a.readyFence = ready.fence; a.readyValue = ready.value;
        a.owner = stream; a.generation = generation; a.frame = frame.frame; a.epoch = frame.depthEpoch; a.reader = reader;
        return reader->Validate(a) && Compatible(desc, a) ? a : Access{};
    } catch (...) { return {}; }
}

}
