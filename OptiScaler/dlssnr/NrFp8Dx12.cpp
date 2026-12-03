#include "NrFp8Dx12.h"
#include "NrCpuJob.h"
#include "NrFp8Sequence.h"

#include <dxgi.h>
#include <nvapi.h>
#include <runtime/PrivateGraphicsScope.h>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <tuple>

namespace DlssNr::Fp8
{
namespace
{
using Microsoft::WRL::ComPtr;
using Action = EvaluationSequence::Action;
using Clock = std::chrono::steady_clock;
constexpr unsigned CreateId = 0xe2436e22, LaunchId = 0x24973538, DestroyId = 0xdf295ea6;

struct Upload
{
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12Resource> source;
    ComPtr<ID3D12Resource> target;
    HANDLE event = nullptr;
    Upload* next = nullptr;
    ~Upload() { if (event) CloseHandle(event); }
};

std::atomic<Upload*> unretiredUploads = nullptr;
#ifdef OPTI_FP8_DX12_TEST
std::atomic<UploadTest> uploadTest = nullptr;
#endif
}

struct Preparation
{
    ComPtr<IUnknown> device;
    ComPtr<ID3D12Device> requestDevice;
    std::filesystem::path root;
    unsigned preset = 0;
    WeightManifest manifest;
    ComPtr<ID3D12Resource> target;
    uint64_t base = 0, blend = 0;
    Clock::time_point requested = Clock::now();
    PreparationReport report;
    std::string error;
    std::atomic<PreparationState> state = PreparationState::Pending;
    std::atomic_bool cancelled = false;
    std::atomic<unsigned> reported = 0;
};

namespace
{
struct Evaluation
{
    ID3D12GraphicsCommandList* commands;
    ID3D12CommandList* native;
    ComPtr<IUnknown> identity;
    const DlssNrGpuLifetime::Token* recording;
    uint64_t generation;
    unsigned preset;
    PreparationUse weights;
    EvaluationSequence sequence;
};

struct Function
{
    std::string name;
    unsigned refs = 1;
};

struct Runtime
{
    std::recursive_mutex mutex;
    std::atomic<decltype(&NvAPI_D3D12_CreateCuFunction)> create = nullptr;
    std::atomic<decltype(&NvAPI_D3D12_DestroyCuFunction)> destroy = nullptr;
    std::atomic<decltype(&NvAPI_D3D12_LaunchCuKernelChain)> launch = nullptr;
    std::atomic_bool armed = false;
    std::map<std::pair<IUnknown*, NVDX_ObjectHandle>, Function> functions;
    std::map<std::tuple<IUnknown*, unsigned, std::filesystem::path>, PreparationUse> weights;
    std::optional<Evaluation> evaluation;
    std::array<std::string, 2> status;
    std::array<std::weak_ptr<Preparation>, 2> selected;
};

Runtime& State()
{
    static auto* runtime = new Runtime;
    return *runtime;
}

ComPtr<IUnknown> DeviceIdentity(ID3D12Device* device) noexcept
{
    auto identity = D3D12DeviceIdentity::NativeIdentity(device);
    return identity ? identity : D3D12DeviceIdentity::ComIdentity(device);
}

std::string& Status(Runtime& runtime, unsigned preset)
{
    return runtime.status[preset == ModelTwoTriple4k ? 1 : 0];
}

std::weak_ptr<Preparation>& Selected(Runtime& runtime, unsigned preset)
{
    return runtime.selected[preset == ModelTwoTriple4k ? 1 : 0];
}

void Check(HRESULT result, const char* reason)
{
    if (FAILED(result))
        throw std::runtime_error(reason);
}

double Milliseconds(Clock::time_point begin) noexcept
{
    return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
}

void ParkUpload(Upload* transfer) noexcept
{
    auto* next = unretiredUploads.load(std::memory_order_relaxed);
    do { transfer->next = next; }
    while (!unretiredUploads.compare_exchange_weak(next, transfer, std::memory_order_release, std::memory_order_relaxed));
}

void CollectUploads() noexcept
{
    auto* entry = unretiredUploads.exchange(nullptr, std::memory_order_acquire);
    while (entry)
    {
        auto* next = entry->next;
        if (entry->fence->GetCompletedValue() == 1)
            delete entry;
        else
            ParkUpload(entry);
        entry = next;
    }
}

void Prepare(Preparation& weights)
{
    auto& report = weights.report;
    auto phaseStart = Clock::now();
    report.phase = "manifest";
    weights.manifest = LoadWeightManifest(weights.root, weights.preset);
    const auto& manifest = weights.manifest;
    constexpr uint64_t maxBytes = 1ull << 30;
    if (manifest.binaryBytes > maxBytes)
        throw std::runtime_error("FP8 weight binary exceeds the upload limit");
    const uint64_t blendAt = (manifest.binaryBytes + 511) & ~uint64_t(511);
    const uint64_t bytes = blendAt + 512 + 4096;
    std::ifstream records(manifest.binary, std::ios::binary | std::ios::ate);
    if (!records || records.tellg() != static_cast<std::streamoff>(manifest.binaryBytes))
        throw std::runtime_error("FP8 weight binary changed after validation");
    records.seekg(0);
    report.manifestMs = Milliseconds(phaseStart);

    phaseStart = Clock::now();
    report.phase = "allocate";
    auto transfer = std::make_unique<Upload>();
    if (FAILED(weights.device.As(&transfer->device)) || !transfer->device)
        transfer->device = weights.requestDevice;
    auto* device = transfer->device.Get();
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                          nullptr, IID_PPV_ARGS(&transfer->target)), "FP8 weight buffer allocation failed");
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                          nullptr, IID_PPV_ARGS(&transfer->source)), "FP8 upload buffer allocation failed");
    report.allocateMs = Milliseconds(phaseStart);
    phaseStart = Clock::now();
    report.phase = "read";
    void* mapped = nullptr;
    const D3D12_RANGE noRead { 0, 0 };
    Check(transfer->source->Map(0, &noRead, &mapped), "FP8 upload buffer map failed");
    records.read(static_cast<char*>(mapped), static_cast<std::streamsize>(manifest.binaryBytes));
    std::memset(static_cast<char*>(mapped) + manifest.binaryBytes, 0, static_cast<size_t>(bytes - manifest.binaryBytes));
    std::memcpy(static_cast<char*>(mapped) + blendAt, &HistoryBlendWeight, sizeof(HistoryBlendWeight));
    transfer->source->Unmap(0, nullptr);
    if (!records)
        throw std::runtime_error("FP8 weight binary is truncated");
    report.readMs = Milliseconds(phaseStart);
    if (weights.cancelled.load(std::memory_order_acquire)) return;

    phaseStart = Clock::now();
    report.phase = "submit";
    D3D12_COMMAND_QUEUE_DESC queueDesc {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    Check(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&transfer->queue)), "FP8 upload queue creation failed");
    Check(device->CreateCommandAllocator(queueDesc.Type, IID_PPV_ARGS(&transfer->allocator)), "FP8 upload allocator creation failed");
    Check(device->CreateCommandList(0, queueDesc.Type, transfer->allocator.Get(), nullptr, IID_PPV_ARGS(&transfer->list)),
          "FP8 upload list creation failed");
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&transfer->fence)), "FP8 upload fence creation failed");
    transfer->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!transfer->event) throw std::runtime_error("FP8 upload fence event creation failed");
    transfer->list->CopyBufferRegion(transfer->target.Get(), 0, transfer->source.Get(), 0, bytes);
    Check(transfer->list->Close(), "FP8 upload list close failed");
    weights.base = transfer->target->GetGPUVirtualAddress();
    if (!weights.base)
        throw std::runtime_error("FP8 buffer has no GPU virtual address");
    weights.blend = weights.base + blendAt;
#ifdef OPTI_FP8_DX12_TEST
    const auto test = uploadTest.load();
    if (test) test(transfer->queue.Get(), false);
#endif
    ID3D12CommandList* lists[] { transfer->list.Get() };
    transfer->queue->ExecuteCommandLists(1, lists);
    const auto signal = transfer->queue->Signal(transfer->fence.Get(), 1);
#ifdef OPTI_FP8_DX12_TEST
    if (test) test(transfer->queue.Get(), true);
#endif
    report.submitMs = Milliseconds(phaseStart);
    phaseStart = Clock::now();
    report.phase = "retire";
    const char* failure = FAILED(signal) ? "FP8 copy queue signal failed" : nullptr;
    auto completed = transfer->fence->GetCompletedValue();
    if (!failure && completed == 0)
    {
        if (FAILED(transfer->fence->SetEventOnCompletion(1, transfer->event)))
            failure = "FP8 copy fence event registration failed";
        else if (WaitForSingleObject(transfer->event, 30000) != WAIT_OBJECT_0)
            failure = "FP8 copy fence did not complete within the worker deadline";
        completed = transfer->fence->GetCompletedValue();
    }
    report.retireMs = Milliseconds(phaseStart);
    if (completed != 1)
    {
        ParkUpload(transfer.release());
        if (completed == UINT64_MAX) throw std::runtime_error("Device removed before FP8 upload retirement was proven");
        throw std::runtime_error(failure ? failure : "FP8 copy fence completion was not proven");
    }
    if (FAILED(signal)) throw std::runtime_error(failure);
    weights.target = std::move(transfer->target);
    report.phase = "complete";
}

void RunPreparation(const PreparationUse& weights) noexcept
{
    const auto begin = Clock::now();
    weights->report.workerDelayMs = Milliseconds(weights->requested);
    PrivateGraphics::Scope privateGraphics;
    CollectUploads();
    if (weights->cancelled.load(std::memory_order_acquire)) return;
    try
    {
        Prepare(*weights);
        weights->report.workerWallMs = Milliseconds(begin);
        weights->state.store(weights->target ? PreparationState::Ready : PreparationState::Cancelled, std::memory_order_release);
        return;
    }
    catch (const std::exception& error)
    {
        try { weights->error = error.what(); } catch (...) {}
    }
    catch (...) {}
    weights->report.workerWallMs = Milliseconds(begin);
    weights->state.store(PreparationState::Failed, std::memory_order_release);
}

NvAPI_Status __cdecl CreateFunction(ID3D12Device* device, NVDX_ObjectHandle module, const char* name, NVDX_ObjectHandle* out)
{
    auto& runtime = State();
    const auto result = runtime.create.load()(device, module, name, out);
    if (result == NVAPI_OK && name && out && *out)
    {
        try
        {
            auto identity = DeviceIdentity(device);
            if (identity)
            {
                std::lock_guard guard(runtime.mutex);
                const auto key = std::pair { identity.Get(), *out };
                const auto found = runtime.functions.find(key);
                if (found != runtime.functions.end() && found->second.name == name)
                    ++found->second.refs;
                else
                    runtime.functions.insert_or_assign(key, Function { name });
            }
        }
        catch (...) {}
    }
    return result;
}

NvAPI_Status __cdecl DestroyFunction(ID3D12Device* device, NVDX_ObjectHandle handle)
{
    auto& runtime = State();
    auto identity = DeviceIdentity(device);
    std::lock_guard guard(runtime.mutex);
    const auto result = runtime.destroy.load()(device, handle);
    if (result == NVAPI_OK)
    {
        const auto found = runtime.functions.find({ identity.Get(), handle });
        if (found != runtime.functions.end() && --found->second.refs == 0)
            runtime.functions.erase(found);
    }
    return result;
}

NvAPI_Status __cdecl Launch(ID3D12GraphicsCommandList* commands, const NVAPI_CU_KERNEL_LAUNCH_PARAMS* kernels, NvU32 count)
{
    auto& runtime = State();
    const auto forward = runtime.launch.load();
    if (!runtime.armed.load(std::memory_order_acquire))
        return forward(commands, kernels, count);

    std::unique_lock guard(runtime.mutex);
    if (!runtime.evaluation || (commands != runtime.evaluation->commands && commands != runtime.evaluation->native &&
        D3D12DeviceIdentity::ComIdentity(commands).Get() != runtime.evaluation->identity.Get()))
    {
        guard.unlock();
        return forward(commands, kernels, count);
    }

    auto& evaluation = *runtime.evaluation;
    std::string_view name;
    for (NvU32 index = 0; kernels && index < count; ++index)
    {
        const auto found = runtime.functions.find({ evaluation.weights->device.Get(), kernels[index].hFunction });
        if (found != runtime.functions.end())
        {
            name = found->second.name;
            if (name == "cc_cb_clear")
                break;
        }
    }
    LaunchPatch patch {};
    const auto action = evaluation.sequence.Observe(name, kernels ? count : 0, count == 1 && kernels ? kernels->pParams : nullptr,
                                                    count == 1 && kernels ? kernels->paramSize : 0, patch);
    if (action == Action::Reject)
        return NVAPI_ERROR;

    NvAPI_Status result;
    if (action == Action::Replace)
    {
        std::array<unsigned char, MaxParameterBytes> parameters;
        std::memcpy(parameters.data(), kernels->pParams, kernels->paramSize);
        ReplaceWeightPointers(parameters.data(), patch, evaluation.weights->base, evaluation.weights->blend);
        auto modified = *kernels;
        modified.pParams = parameters.data();
        result = forward(commands, &modified, 1);
    }
    else
        result = forward(commands, kernels, count);
    evaluation.sequence.Receipt(action, result == NVAPI_OK);
    return result;
}
}

void* WrapNvapi(unsigned id, void* original)
{
    if (!original || (id != CreateId && id != LaunchId && id != DestroyId))
        return original;
    auto& runtime = State();
    switch (id)
    {
    case CreateId: runtime.create = reinterpret_cast<decltype(&NvAPI_D3D12_CreateCuFunction)>(original); return &CreateFunction;
    case LaunchId: runtime.launch = reinterpret_cast<decltype(&NvAPI_D3D12_LaunchCuKernelChain)>(original); return &Launch;
    case DestroyId: runtime.destroy = reinterpret_cast<decltype(&NvAPI_D3D12_DestroyCuFunction)>(original); return &DestroyFunction;
    default: return original;
    }
}

PreparationUse RequestDx12(unsigned preset, const std::filesystem::path& root, ID3D12Device* device) noexcept
{
    if (!WeightSet(preset) || !device) return {};
    try
    {
        auto& runtime = State();
        std::lock_guard guard(runtime.mutex);
        auto& selected = Selected(runtime, preset);
        const auto latest = selected.lock();
        if (latest && latest->requestDevice.Get() == device && latest->root == root)
            return latest;

        auto identity = DeviceIdentity(device);
        if (!identity) return {};
        auto key = std::tuple { identity.Get(), preset, root };
        const auto found = runtime.weights.find(key);
        if (found != runtime.weights.end())
        {
            auto& weights = found->second;
            if (latest != weights)
            {
                selected = weights;
                Status(runtime, preset).clear();
            }
            return weights;
        }

        auto weights = std::make_shared<Preparation>();
        weights->device = std::move(identity);
        weights->requestDevice = device;
        weights->root = root;
        weights->preset = preset;
        runtime.weights.emplace(std::move(key), weights);
        selected = weights;
        Status(runtime, preset).clear();
        if (!CpuJobs::Submit([weights]() noexcept { RunPreparation(weights); }))
        {
            weights->report.phase = "enqueue";
            weights->report.reason = "FP8 preparation worker could not be queued";
            weights->state.store(PreparationState::Failed, std::memory_order_release);
        }
        return weights;
    }
    catch (...) { return {}; }
}

PreparationReport InspectDx12(const PreparationUse& weights) noexcept
{
    if (!weights) return {};
    if (weights->cancelled.load(std::memory_order_acquire))
        return { PreparationState::Cancelled, "cancelled", "FP8 preparation was released" };
    const auto state = weights->state.load(std::memory_order_acquire);
    if (state == PreparationState::Pending)
        return { state, "worker_pending", "FP8 weight upload pending" };
    auto report = weights->report;
    report.state = state;
    if (state == PreparationState::Ready) report.reason = "FP8 weights ready";
    else if (!weights->error.empty()) report.reason = weights->error;
    return report;
}

bool TakeReportDx12(const PreparationUse& weights, PreparationState state) noexcept
{
    if (!weights) return false;
    const auto flag = 1u << static_cast<unsigned>(state);
    if (weights->reported.load(std::memory_order_relaxed) & flag) return false;
    return !(weights->reported.fetch_or(flag, std::memory_order_relaxed) & flag);
}

bool BeginDx12(const PreparationUse& weights, ID3D12GraphicsCommandList* commands, const DlssNrGpuLifetime::Use& recording)
{
    if (!weights) return false;
    auto& runtime = State();
    std::lock_guard guard(runtime.mutex);
    auto& status = Status(runtime, weights->preset);
    try
    {
        if (InspectDx12(weights).state != PreparationState::Ready || !commands || !recording || !recording->listOwner ||
            recording->closed || recording->quarantined || runtime.evaluation)
            throw std::runtime_error("FP8 recording or prepared weights unavailable");
        auto* list = recording->listOwner.Get();
        auto listIdentity = D3D12DeviceIdentity::ComIdentity(list);
        ComPtr<ID3D12Device> device;
        Check(list->GetDevice(IID_PPV_ARGS(&device)), "FP8 recording device unavailable");
        if (!listIdentity || !device || (device.Get() != weights->requestDevice.Get() &&
            DeviceIdentity(device.Get()).Get() != weights->device.Get()))
            throw std::runtime_error("FP8 weights do not belong to the recording device");
        if (!recording->Retain(weights->target.Get()))
            throw std::runtime_error("Could not retain FP8 weights on the NR recording");
        runtime.evaluation.emplace(Evaluation { commands, list, std::move(listIdentity), recording.get(),
                                                recording->generation, weights->preset, weights,
                                                EvaluationSequence(weights->manifest) });
        runtime.armed.store(true, std::memory_order_release);
        return true;
    }
    catch (const std::exception& error)
    {
        status = error.what();
        return false;
    }
}

bool EndDx12(unsigned preset, const DlssNrGpuLifetime::Use& recording, bool evaluated)
{
    auto& runtime = State();
    std::lock_guard guard(runtime.mutex);
    if (!runtime.evaluation)
        return false;
    runtime.armed.store(false, std::memory_order_release);
    const auto& evaluation = *runtime.evaluation;
    const auto actualPreset = evaluation.preset;
    const bool complete = evaluated && preset == actualPreset && recording && recording.get() == evaluation.recording &&
                          recording->generation == evaluation.generation && !recording->closed && evaluation.sequence.Complete();
    runtime.evaluation.reset();
    Status(runtime, actualPreset) = complete ? "FP8 model recorded" : "FP8 Model A kernel sequence did not match or did not finish";
    return complete;
}

static void ForgetPreparations(ID3D12Device* device, bool failedOnly)
{
    auto identity = DeviceIdentity(device);
    if (!identity)
        return;
    auto& runtime = State();
    std::lock_guard guard(runtime.mutex);
    for (auto entry = runtime.weights.begin(); entry != runtime.weights.end();)
    {
        const auto& weights = entry->second;
        if (weights->device.Get() != identity.Get() || (runtime.evaluation && runtime.evaluation->weights == weights) ||
            (failedOnly && weights->state.load(std::memory_order_acquire) != PreparationState::Failed))
        {
            ++entry;
            continue;
        }
        auto& selected = Selected(runtime, weights->preset);
        if (selected.lock() == weights)
        {
            Status(runtime, weights->preset).clear();
            selected.reset();
        }
        weights->cancelled.store(true, std::memory_order_release);
        entry = runtime.weights.erase(entry);
    }
}

void ReleaseDx12(ID3D12Device* device) { ForgetPreparations(device, false); }
void RetryFailedDx12(ID3D12Device* device) { ForgetPreparations(device, true); }

void RefuseDx12(unsigned preset, const char* reason)
{
    auto& runtime = State();
    std::lock_guard guard(runtime.mutex);
    Selected(runtime, preset).reset();
    Status(runtime, preset) = reason;
}

std::string StatusDx12(unsigned preset)
{
    auto& runtime = State();
    std::lock_guard guard(runtime.mutex);
    const auto selected = Selected(runtime, preset).lock();
    if (selected)
    {
        const auto report = InspectDx12(selected);
        if (report.state != PreparationState::Ready || Status(runtime, preset).empty())
            return std::string(report.reason);
    }
    return Status(runtime, preset);
}

#ifdef OPTI_FP8_DX12_TEST
void SetUploadTest(UploadTest callback) noexcept { uploadTest.store(callback); }
#endif
}
