#pragma once
#include <cstdint>

namespace DlssNr
{
struct FinishedColourConstants
{
    uint32_t mode;
    float exposureScale;
    uint32_t width, height;
    float sceneIsLinear;
    uint32_t flipGainY;
    uint32_t reserved;
    float maxRatio;
};
static_assert(sizeof(FinishedColourConstants) == 32);
}
