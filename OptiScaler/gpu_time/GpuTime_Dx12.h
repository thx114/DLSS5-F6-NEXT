#pragma once
#include "SysUtils.h"
#include <d3d12.h>
#include <array>
#include <optional>

class GpuTime_Dx12
{
    static constexpr int QUERY_BUFFER_COUNT = 3;

    ID3D12QueryHeap* _queryHeap = nullptr;
    ID3D12Resource* _readbackBuffer = nullptr;
    std::array<bool, QUERY_BUFFER_COUNT> _trigger {};

    int _currentFrameIndex = 0;
    bool _init = false;

  public:
    GpuTime_Dx12(ID3D12Device* device);
    ~GpuTime_Dx12();

    static constexpr UINT RecordingSlotCount = QUERY_BUFFER_COUNT;
    void Start(ID3D12GraphicsCommandList* cmdList, std::optional<UINT> recordingSlot = std::nullopt);
    void End(ID3D12GraphicsCommandList* cmdList);

    bool StartRecordingSlot(ID3D12GraphicsCommandList* cmdList, UINT slot);
    void EndRecordingSlot(ID3D12GraphicsCommandList* cmdList, UINT slot);
    std::optional<double> ReadCompletedRecordingSlot(UINT slot, UINT64 completedFence, UINT64 targetFence,
                                                     UINT64 timestampFrequency);
    std::optional<double> ReadGpuTime(ID3D12CommandQueue* commandQueue);

  private:
    std::optional<double> ReadSlot(UINT slot, UINT64 timestampFrequency);
};

class ScopedGpuTime_Dx12
{
    GpuTime_Dx12* _gpuTime;
    ID3D12GraphicsCommandList* _cmdList;

  public:
    ScopedGpuTime_Dx12(GpuTime_Dx12* gpuTime, ID3D12GraphicsCommandList* cmdList,
                       std::optional<UINT> recordingSlot = std::nullopt) : _gpuTime(gpuTime), _cmdList(cmdList)
    {
        if (recordingSlot && *recordingSlot >= GpuTime_Dx12::RecordingSlotCount) _gpuTime = nullptr;
        if (_gpuTime && _cmdList)
            _gpuTime->Start(_cmdList, recordingSlot);
    }

    ~ScopedGpuTime_Dx12()
    {
        if (_gpuTime && _cmdList)
            _gpuTime->End(_cmdList);
    }
};
