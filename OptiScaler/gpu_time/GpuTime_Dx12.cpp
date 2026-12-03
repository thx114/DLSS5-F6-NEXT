#include "pch.h"
#include "GpuTime_Dx12.h"

#include <State.h>
#include <runtime/FenceCompletion.h>

#include <include/d3dx/d3dx12.h>

GpuTime_Dx12::GpuTime_Dx12(ID3D12Device* device)
{
    if (device == nullptr)
    {
        LOG_ERROR("GpuTime_Dx12 created with nullptr device");
        return;
    }

    // Create query heap for Start and End timestamps per buffer
    D3D12_QUERY_HEAP_DESC queryHeapDesc = {};
    queryHeapDesc.Count = QUERY_BUFFER_COUNT * 2;
    queryHeapDesc.NodeMask = 0;
    queryHeapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;

    auto result = device->CreateQueryHeap(&queryHeapDesc, IID_PPV_ARGS(&_queryHeap));

    if (result != S_OK)
    {
        LOG_ERROR("CreateQueryHeap error: {:X}", (UINT) result);
        return;
    }

    // Create a readback buffer large enough for all frames
    D3D12_RESOURCE_DESC bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(QUERY_BUFFER_COUNT * 2 * sizeof(UINT64));
    D3D12_HEAP_PROPERTIES heapProps = {};
    heapProps.Type = D3D12_HEAP_TYPE_READBACK;

    result = device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                             D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&_readbackBuffer));

    if (result != S_OK)
    {
        LOG_ERROR("CreateCommittedResource error: {:X}", (UINT) result);
        return;
    }

    _init = true;
}

GpuTime_Dx12::~GpuTime_Dx12()
{
    SAFE_RELEASE(_queryHeap);
    SAFE_RELEASE(_readbackBuffer);
}

void GpuTime_Dx12::Start(ID3D12GraphicsCommandList* cmdList, std::optional<UINT> recordingSlot)
{
    if (recordingSlot && *recordingSlot >= RecordingSlotCount) return;
    if (_init && _queryHeap != nullptr)
    {
        // Explicit owner index must not drift when a pass is disabled or a
        // recording fails without advancing the Bridge commandFrame.
        _currentFrameIndex = recordingSlot ? static_cast<int>(*recordingSlot)
                                           : (_currentFrameIndex + 1) % QUERY_BUFFER_COUNT;

        StartRecordingSlot(cmdList, _currentFrameIndex);
    }
}

void GpuTime_Dx12::End(ID3D12GraphicsCommandList* cmdList)
{
    if (_init && _queryHeap != nullptr)
    {
        EndRecordingSlot(cmdList, _currentFrameIndex);
        _trigger[_currentFrameIndex] = true;
    }
}

bool GpuTime_Dx12::StartRecordingSlot(ID3D12GraphicsCommandList* cmdList, UINT slot)
{
    if (!_init || !cmdList || slot >= RecordingSlotCount) return false;
    cmdList->EndQuery(_queryHeap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2);
    return true;
}

void GpuTime_Dx12::EndRecordingSlot(ID3D12GraphicsCommandList* cmdList, UINT slot)
{
    if (!_init || !cmdList || slot >= RecordingSlotCount) return;
    cmdList->EndQuery(_queryHeap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2 + 1);
    cmdList->ResolveQueryData(_queryHeap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2, 2, _readbackBuffer,
                              slot * 2 * sizeof(UINT64));
}

std::optional<double> GpuTime_Dx12::ReadCompletedRecordingSlot(UINT slot, UINT64 completedFence, UINT64 targetFence,
                                                              UINT64 timestampFrequency)
{
    if (!targetFence ||
        FramePipeline::ObserveFence(completedFence, targetFence) != FramePipeline::FenceCompletion::Complete)
        return std::nullopt;
    return ReadSlot(slot, timestampFrequency);
}

std::optional<double> GpuTime_Dx12::ReadGpuTime(ID3D12CommandQueue* commandQueue)
{
    if (!_init || _queryHeap == nullptr || _readbackBuffer == nullptr || commandQueue == nullptr)
        return std::nullopt;

    // Try to read the previous frame's timestamps
    uint32_t previousFrameIndex = (_currentFrameIndex + 1) % QUERY_BUFFER_COUNT;

    if (!_trigger[previousFrameIndex])
        return std::nullopt;

    UINT64 gpuFrequency = 0;
    const auto elapsedTimeMs = SUCCEEDED(commandQueue->GetTimestampFrequency(&gpuFrequency)) && gpuFrequency
        ? ReadSlot(previousFrameIndex, gpuFrequency) : std::nullopt;
    _trigger[previousFrameIndex] = false;
    return elapsedTimeMs;
}

std::optional<double> GpuTime_Dx12::ReadSlot(UINT slot, UINT64 timestampFrequency)
{
    if (!_init || slot >= RecordingSlotCount || !timestampFrequency) return std::nullopt;
    UINT64* timestampData = nullptr;

    // Tell it which timestamps we will be reading
    D3D12_RANGE readRange = { slot * 2 * sizeof(UINT64), (slot * 2 + 2) * sizeof(UINT64) };
    const HRESULT mapHr = _readbackBuffer->Map(0, &readRange, reinterpret_cast<void**>(&timestampData));
    if (FAILED(mapHr) || timestampData == nullptr)
    {
        LOG_WARN("GpuTime_Dx12 readback Map failed: {:X}", static_cast<UINT>(mapHr));
        return std::nullopt;
    }

    // CPU doesn't write anything
    D3D12_RANGE writeRange = { 0, 0 };

    // Calculate elapsed time in milliseconds
    UINT64 startTime = timestampData[slot * 2];
    UINT64 endTime = timestampData[slot * 2 + 1];

    _readbackBuffer->Unmap(0, &writeRange);
    if (endTime >= startTime && startTime != 0)
        return (endTime - startTime) / static_cast<double>(timestampFrequency) * 1000.0;
    return std::nullopt;
}
