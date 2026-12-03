#pragma once
#include <cstdint>

namespace HoYoShade
{
class PreviewCadence
{
public:
    struct Key
    {
        uint64_t stream, generation, settings, reload;
        bool operator==(const Key &) const = default;
    };

    void Reset() noexcept { *this = {}; }
    bool ProbeOnly(const Key &key) const noexcept { return key != key_ || recordings_ < ProbeCount; }
    void Recorded(const Key &key) noexcept
    {
        if (key != key_)
        {
            key_ = key;
            recordings_ = 0;
        }
        if (recordings_ < ProbeCount)
            ++recordings_;
    }

private:
    static constexpr unsigned ProbeCount = 7;
    Key key_{};
    unsigned recordings_ = 0;
};
}
