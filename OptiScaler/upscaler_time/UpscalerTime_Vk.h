#pragma once

#include "SysUtils.h"

#include <array>
#include <vulkan/vulkan.hpp>

class UpscalerTimeVk
{
  public:
    static void Init(VkDevice device, VkPhysicalDevice pd);
    static void UpscaleStart(VkCommandBuffer cmdBuffer);
    static void UpscaleEnd(VkCommandBuffer cmdBuffer);
    static void ReadUpscalingTime(VkDevice device);

  private:
    static constexpr uint32_t QUERY_BUFFER_COUNT = 4;
    static inline VkQueryPool _queryPool = VK_NULL_HANDLE;
    static inline double _timeStampPeriod = 1.0;
    static inline uint32_t _writeSlot = 0;
    static inline std::array<bool, QUERY_BUFFER_COUNT> _pending {};
};
