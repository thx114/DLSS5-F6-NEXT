#pragma once

#include <atomic>
#include <cstdint>

namespace gimi::runtime
{
class TextureEvents final
{
    static constexpr unsigned MipBits = 15;
    static constexpr std::uint64_t MipMask = (1ull << MipBits) - 1;
    static constexpr std::uint64_t PendingUnit = 1ull << MipBits;
    static constexpr std::uint64_t RevisionUnit = PendingUnit << 8;
    static constexpr std::uint64_t PendingMask = RevisionUnit - PendingUnit;
    std::atomic_uint64_t state_{};
    unsigned mips_ = 0;

public:
    struct Snapshot
    {
        std::uint64_t value;
        bool Mapped() const noexcept { return (value & (MipMask | PendingMask)) != 0; }
        std::uint64_t Revision() const noexcept { return value / RevisionUnit; }
    };
    enum class MapResult { Failed, Read, Write };

    void Init(unsigned mips) noexcept { if (mips <= MipBits) mips_ = mips; }
    bool Enabled() const noexcept { return mips_ != 0; }
    Snapshot Read() const noexcept { return {state_.load(std::memory_order_acquire)}; }

    bool BeginMap() noexcept
    {
        auto previous = Read().value;
        do
        {
            if ((previous & PendingMask) == PendingMask) return false;
        } while (!state_.compare_exchange_weak(previous, previous + PendingUnit, std::memory_order_acq_rel));
        return true;
    }

    bool MapReturned(unsigned subresource, MapResult result) noexcept
    {
        const bool succeeded = result != MapResult::Failed;
        if (succeeded && subresource >= mips_) return false;
        const std::uint64_t mip = succeeded ? 1ull << subresource : 0;
        const std::uint64_t advance = result == MapResult::Write ? RevisionUnit : 0;
        auto previous = Read().value;
        do
        {
            if (!(previous & PendingMask) || (previous & mip) || previous > UINT64_MAX - advance) return false;
        } while (!state_.compare_exchange_weak(previous, ((previous - PendingUnit) | mip) + advance,
                                               std::memory_order_acq_rel));
        return true;
    }

    bool Unmapped(unsigned subresource) noexcept
    {
        if (subresource >= mips_) return false;
        const auto mip = 1ull << subresource;
        auto previous = Read().value;
        do
        {
            if (!(previous & mip)) return false;
        } while (!state_.compare_exchange_weak(previous, previous & ~mip, std::memory_order_acq_rel));
        return true;
    }

    bool Written() noexcept
    {
        auto previous = Read().value;
        do
        {
            if (previous > UINT64_MAX - RevisionUnit) return false;
        } while (!state_.compare_exchange_weak(previous, previous + RevisionUnit, std::memory_order_acq_rel));
        return true;
    }
};

class TextureRouteMaps final
{
    static constexpr unsigned MapBits = 8;
    static constexpr std::uint64_t MaxMaps = (1ull << MapBits) - 1;
    std::atomic_uint64_t maps_{};

    bool CountMap(std::uint64_t generation, bool begin) noexcept
    {
        auto previous = maps_.load(std::memory_order_acquire);
        for (;;)
        {
            if ((previous >> MapBits) != generation || (begin ? (previous & MaxMaps) == MaxMaps : !(previous & MaxMaps)))
                return false;
            if (maps_.compare_exchange_weak(previous, begin ? previous + 1 : previous - 1, std::memory_order_acq_rel))
                return true;
        }
    }

public:
    void Bind(std::uint64_t generation) noexcept { maps_.store(generation << MapBits, std::memory_order_release); }
    bool BeginMap(std::uint64_t generation) noexcept { return CountMap(generation, true); }
    bool EndMap(std::uint64_t generation) noexcept { return CountMap(generation, false); }
    bool Unmapped(std::uint64_t generation) const noexcept
    { return maps_.load(std::memory_order_acquire) == (generation << MapBits); }
};

class TextureEventEpoch final
{
    std::atomic_uint64_t epoch_{};

public:
    std::uint64_t Read() const noexcept { return epoch_.load(std::memory_order_acquire); }
    bool Advance() noexcept
    {
        auto previous = Read();
        do
        {
            if (previous == UINT64_MAX) return false;
        } while (!epoch_.compare_exchange_weak(previous, previous + 1, std::memory_order_acq_rel));
        return true;
    }
};
} // namespace gimi::runtime
