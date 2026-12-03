#include "pch.h"
#include "UpscalerTime_Vk.h"

#include <State.h>
#include <runtime/PipelineTiming.h>

void UpscalerTimeVk::Init(VkDevice device, VkPhysicalDevice pd)
{
    if (device == VK_NULL_HANDLE || pd == VK_NULL_HANDLE)
        return;

    VkQueryPoolCreateInfo queryPoolInfo = {};
    queryPoolInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    queryPoolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queryPoolInfo.queryCount = QUERY_BUFFER_COUNT * 2; // Ring-buffered Start/End pairs

    if (vkCreateQueryPool(device, &queryPoolInfo, nullptr, &_queryPool) != VK_SUCCESS)
    {
        _queryPool = VK_NULL_HANDLE;
        return;
    }

    VkPhysicalDeviceProperties deviceProperties {};
    vkGetPhysicalDeviceProperties(pd, &deviceProperties);
    _timeStampPeriod = deviceProperties.limits.timestampPeriod;
    _writeSlot = 0;
    _pending.fill(false);
}

void UpscalerTimeVk::UpscaleStart(VkCommandBuffer cmdBuffer)
{
    if (_queryPool == VK_NULL_HANDLE || cmdBuffer == VK_NULL_HANDLE)
        return;

    const uint32_t firstQuery = _writeSlot * 2;
    vkCmdResetQueryPool(cmdBuffer, _queryPool, firstQuery, 2);
    vkCmdWriteTimestamp(cmdBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, _queryPool, firstQuery);
}

void UpscalerTimeVk::UpscaleEnd(VkCommandBuffer cmdBuffer)
{
    if (_queryPool == VK_NULL_HANDLE || cmdBuffer == VK_NULL_HANDLE)
        return;

    const uint32_t endQuery = _writeSlot * 2 + 1;
    vkCmdWriteTimestamp(cmdBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, _queryPool, endQuery);
    _pending[_writeSlot] = true;
    _writeSlot = (_writeSlot + 1) % QUERY_BUFFER_COUNT;
}

void UpscalerTimeVk::ReadUpscalingTime(VkDevice device)
{
    if (_queryPool == VK_NULL_HANDLE || device == VK_NULL_HANDLE || _timeStampPeriod <= 0.0)
        return;

    // Non-blocking poll of the oldest slot in the ring (no VK_QUERY_RESULT_WAIT_BIT).
    const uint32_t readSlot = _writeSlot;
    if (!_pending[readSlot])
        return;

    uint64_t timestamps[2] = {};
    const VkResult res = vkGetQueryPoolResults(device, _queryPool, readSlot * 2, 2, sizeof(timestamps), timestamps,
                                               sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
    if (res == VK_NOT_READY)
        return;

    _pending[readSlot] = false;
    if (res != VK_SUCCESS || timestamps[1] < timestamps[0])
        return;

    const double elapsedTimeMs = static_cast<double>(timestamps[1] - timestamps[0]) * _timeStampPeriod / 1e6;
    if (elapsedTimeMs > 0.0 && elapsedTimeMs < 5000.0)
    {
        PipelineTiming::PublishStage(PipelineTiming::Stage::SrGpu, elapsedTimeMs);
        std::lock_guard<std::mutex> lock(State::Instance().frameTimeMutex);
        if (!State::Instance().upscaleTimes.empty())
        {
            State::Instance().upscaleTimes.push_back(elapsedTimeMs);
            State::Instance().upscaleTimes.pop_front();
        }
    }
}
