// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Windows.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

// Purely observational, lock-free, zero-CPU-blocking full-pipeline telemetry.
// Never performs GPU waits, flushes, heap allocations, or mutex locks.
// GPU durations come strictly from non-blocking/fence-gated hardware timestamps;
// CPU blocking alerts come strictly from QPC deltas around existing waits.
namespace PipelineTiming
{
enum class Stage : unsigned
{
    PreGpuQueue = 0, // Reflex OS render queue wait before GPU start
    ModGpu,          // GIMI DX11 / ZZMI DX12 hardware GPU timestamps
    ModCpu,          // ZZMI / GIMI per-source-frame CPU work
    FilterGpu,       // HoYoShade BeforeSR D3D12 hardware GPU timestamps
    SrGpu,           // Upscaler (DX11 / DX12 / VK) hardware GPU timestamps
    NrGpu,           // DLSS-NR hardware GPU timestamps
    FgPresentCpu,    // FG SDK Present QPC duration
    BeforeSrCpu,
    Count
};

enum class BlockSource : unsigned
{
    BeforeSrWait = 0,       // HoYoShade BeforeSR prior-batch fence wait
    Dx11wDx12AllocatorWait, // DX11->DX12 upscaler allocator fence wait
    InteropCopyWait,        // DX11->DX12 swapchain copy allocator fence wait
    FgUiAllocatorWait,      // DLSS-G UI allocator fence wait
    GimiSyncReadback,       // GIMI DX11 synchronous Map(D3D11_MAP_READ, 0)
    VkwDx12FenceWait,       // VK->DX12 upscaler fence wait
    Count
};

inline constexpr unsigned StageCount = static_cast<unsigned>(Stage::Count);
inline constexpr unsigned BlockSourceCount = static_cast<unsigned>(BlockSource::Count);

inline const char* StageName(Stage stage, bool english = false) noexcept
{
    switch (stage)
    {
    case Stage::PreGpuQueue:  return english ? "Before GPU" : "GPU前排队";
    case Stage::ModGpu:       return english ? "MOD GPU" : "MOD GPU";
    case Stage::ModCpu:       return english ? "MOD CPU" : "MOD CPU";
    case Stage::FilterGpu:    return english ? "Filter GPU" : "滤镜 GPU";
    case Stage::SrGpu:        return english ? "SR GPU" : "SR GPU";
    case Stage::NrGpu:        return english ? "NR GPU" : "NR GPU";
    case Stage::FgPresentCpu: return english ? "FG Present" : "FG Present";
    case Stage::BeforeSrCpu:  return english ? "BeforeSR CPU" : "BeforeSR CPU";
    default:                  return "?";
    }
}

inline const char* BlockSourceName(BlockSource source, bool english = false) noexcept
{
    switch (source)
    {
    case BlockSource::BeforeSrWait:           return english ? "BeforeSR fence wait" : "超分前滤镜围栏等待";
    case BlockSource::Dx11wDx12AllocatorWait: return english ? "DX11w12 allocator wait" : "DX11w12 分配器等待";
    case BlockSource::InteropCopyWait:        return english ? "Interop copy wait" : "跨API复制等待";
    case BlockSource::FgUiAllocatorWait:      return english ? "FG UI allocator wait" : "FG UI分配器等待";
    case BlockSource::GimiSyncReadback:       return english ? "MI sync GPU readback" : "MI 同步GPU读回";
    case BlockSource::VkwDx12FenceWait:       return english ? "VKw12 fence wait" : "VKw12 围栏等待";
    default:                                  return "?";
    }
}

inline uint64_t QpcNow() noexcept
{
    LARGE_INTEGER v{};
    return QueryPerformanceCounter(&v) && v.QuadPart > 0 ? static_cast<uint64_t>(v.QuadPart) : 0;
}

inline double QpcDeltaMs(uint64_t beginTick, uint64_t endTick) noexcept
{
    static const double msPerTick = []() noexcept {
        LARGE_INTEGER hz{};
        return QueryPerformanceFrequency(&hz) && hz.QuadPart > 0 ? 1000.0 / static_cast<double>(hz.QuadPart) : 0.0;
    }();
    if (!beginTick || endTick < beginTick || msPerTick <= 0.0)
        return 0.0;
    return static_cast<double>(endTick - beginTick) * msPerTick;
}

struct StageSample
{
    double lastMs = 0.0;
    double emaMs = 0.0;
    uint64_t samples = 0;
    uint64_t updatedTickMs = 0;
    bool fresh = false;
};

struct BlockSample
{
    double lastMs = 0.0;
    double peakMs = 0.0;
    uint64_t count = 0;
    uint64_t updatedTickMs = 0;
    bool fresh = false;
};

namespace detail
{
struct AtomicStage
{
    std::atomic<uint64_t> lastUs{0};
    std::atomic<uint64_t> emaUs{0};
    std::atomic<uint64_t> samples{0};
    std::atomic<uint64_t> updatedTickMs{0};
};

struct AtomicBlock
{
    std::atomic<uint64_t> lastUs{0};
    std::atomic<uint64_t> peakUs{0};
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> updatedTickMs{0};
};

struct Hub
{
    std::array<AtomicStage, StageCount> stages{};
    std::array<AtomicBlock, BlockSourceCount> blocks{};
    std::atomic_flag bridgeSrBusy = ATOMIC_FLAG_INIT;
    uint64_t bridgeSrOwner = 0;
    StageSample bridgeSr {};
};

inline Hub& Instance() noexcept
{
    static Hub hub;
    return hub;
}

inline uint64_t MsToMicros(double ms) noexcept
{
    if (!std::isfinite(ms) || ms < 0.0) return 0;
    const double clamped = ms > 1e7 ? 1e7 : ms;
    return static_cast<uint64_t>(clamped * 1000.0 + 0.5);
}
} // namespace detail

inline constexpr uint64_t BridgeSrFreshnessMs = 1000;

constexpr bool BridgeSrSampleDue(uint64_t now, uint64_t lastAttempt) noexcept
{
    return now && (!lastAttempt || now < lastAttempt || now - lastAttempt >= 100);
}

inline void PublishBridgeSr(uint64_t owner, double ms, uint64_t outputTick) noexcept
{
    const auto now = GetTickCount64();
    if (!owner || !std::isfinite(ms) || ms <= 0.0 || ms > 5000.0 || !outputTick ||
        now < outputTick || now - outputTick > BridgeSrFreshnessMs) return;
    auto& hub = detail::Instance();
    if (hub.bridgeSrBusy.test_and_set(std::memory_order_acquire)) return;
    auto& sample = hub.bridgeSr;
    if (hub.bridgeSrOwner != owner || outputTick >= sample.updatedTickMs)
    {
        const bool continuous = hub.bridgeSrOwner == owner && outputTick - sample.updatedTickMs <= BridgeSrFreshnessMs;
        sample = {ms, continuous ? (sample.emaMs * 7 + ms) / 8 : ms, sample.samples + 1, outputTick, true};
        hub.bridgeSrOwner = owner;
    }
    hub.bridgeSrBusy.clear(std::memory_order_release);
}

inline StageSample ReadBridgeSr(uint64_t owner) noexcept
{
    auto& hub = detail::Instance();
    if (!owner || hub.bridgeSrBusy.test_and_set(std::memory_order_acquire)) return {};
    auto sample = owner == hub.bridgeSrOwner ? hub.bridgeSr : StageSample{};
    hub.bridgeSrBusy.clear(std::memory_order_release);
    const auto now = GetTickCount64();
    if (now < sample.updatedTickMs || now - sample.updatedTickMs > BridgeSrFreshnessMs) return {};
    return sample;
}

inline void PublishStage(Stage stage, double ms) noexcept
{
    const auto idx = static_cast<unsigned>(stage);
    if (idx >= StageCount || !std::isfinite(ms) || ms < 0.0 || ms > 5000.0)
        return;

    auto& slot = detail::Instance().stages[idx];
    const uint64_t us = detail::MsToMicros(ms);
    slot.lastUs.store(us, std::memory_order_relaxed);
    const uint64_t prev = slot.emaUs.load(std::memory_order_relaxed);
    const uint64_t next = prev == 0 ? us : (prev * 7 + us) / 8;
    slot.emaUs.store(next, std::memory_order_relaxed);
    slot.samples.fetch_add(1, std::memory_order_relaxed);
    slot.updatedTickMs.store(GetTickCount64(), std::memory_order_release);
}

inline void RecordCpuBlock(BlockSource source, double ms) noexcept
{
    const auto idx = static_cast<unsigned>(source);
    if (idx >= BlockSourceCount || !std::isfinite(ms) || ms <= 0.0 || ms > 60000.0)
        return;

    auto& slot = detail::Instance().blocks[idx];
    const uint64_t us = detail::MsToMicros(ms);
    slot.lastUs.store(us, std::memory_order_relaxed);
    uint64_t peak = slot.peakUs.load(std::memory_order_relaxed);
    while (us > peak && !slot.peakUs.compare_exchange_weak(peak, us, std::memory_order_relaxed)) {}
    slot.count.fetch_add(1, std::memory_order_relaxed);
    slot.updatedTickMs.store(GetTickCount64(), std::memory_order_release);
}

inline StageSample ReadStage(Stage stage, uint64_t freshnessWindowMs = 3000) noexcept
{
    const auto idx = static_cast<unsigned>(stage);
    if (idx >= StageCount)
        return {};
    const auto& slot = detail::Instance().stages[idx];
    const uint64_t updated = slot.updatedTickMs.load(std::memory_order_acquire);
    const uint64_t now = GetTickCount64();
    StageSample out{};
    out.samples = slot.samples.load(std::memory_order_relaxed);
    out.updatedTickMs = updated;
    out.fresh = updated != 0 && now >= updated && (now - updated) <= freshnessWindowMs;
    if (out.fresh)
    {
        out.lastMs = static_cast<double>(slot.lastUs.load(std::memory_order_relaxed)) / 1000.0;
        out.emaMs = static_cast<double>(slot.emaUs.load(std::memory_order_relaxed)) / 1000.0;
    }
    return out;
}

inline BlockSample ReadBlock(BlockSource source, uint64_t freshnessWindowMs = 5000) noexcept
{
    const auto idx = static_cast<unsigned>(source);
    if (idx >= BlockSourceCount)
        return {};
    const auto& slot = detail::Instance().blocks[idx];
    const uint64_t updated = slot.updatedTickMs.load(std::memory_order_acquire);
    const uint64_t now = GetTickCount64();
    BlockSample out{};
    out.count = slot.count.load(std::memory_order_relaxed);
    out.updatedTickMs = updated;
    out.fresh = updated != 0 && now >= updated && (now - updated) <= freshnessWindowMs;
    out.lastMs = static_cast<double>(slot.lastUs.load(std::memory_order_relaxed)) / 1000.0;
    out.peakMs = static_cast<double>(slot.peakUs.load(std::memory_order_relaxed)) / 1000.0;
    return out;
}

inline void ResetForTest() noexcept
{
    auto& hub = detail::Instance();
    hub.bridgeSrOwner = 0;
    hub.bridgeSr = {};
    for (auto& s : hub.stages)
    {
        s.lastUs.store(0, std::memory_order_relaxed);
        s.emaUs.store(0, std::memory_order_relaxed);
        s.samples.store(0, std::memory_order_relaxed);
        s.updatedTickMs.store(0, std::memory_order_relaxed);
    }
    for (auto& b : hub.blocks)
    {
        b.lastUs.store(0, std::memory_order_relaxed);
        b.peakUs.store(0, std::memory_order_relaxed);
        b.count.store(0, std::memory_order_relaxed);
        b.updatedTickMs.store(0, std::memory_order_relaxed);
    }
}
} // namespace PipelineTiming
