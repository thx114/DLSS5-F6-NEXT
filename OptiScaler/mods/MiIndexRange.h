#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace mi::indices
{
using Bounds = std::array<std::uint32_t, 2>;
using Tree = std::vector<Bounds>;
inline constexpr size_t Block = 64;
inline constexpr Bounds Empty{UINT32_MAX, 0};

inline void Merge(Bounds& result, Bounds other) noexcept
{
    result[0] = (std::min)(result[0], other[0]);
    result[1] = (std::max)(result[1], other[1]);
}
inline void Scan(Bounds& result, std::span<const std::uint8_t> bytes, size_t stride, size_t begin, size_t end) noexcept
{
    for (auto index = begin; index < end; ++index)
    {
        std::uint32_t value = 0;
        std::memcpy(&value, bytes.data() + index * stride, stride);
        Merge(result, {value, value});
    }
}
inline size_t Nodes(size_t count) noexcept { return 2 * ((count + Block - 1) / Block); }
inline Tree Build(std::span<const std::uint8_t> bytes, size_t stride)
{
    if ((stride != 2 && stride != 4) || bytes.empty() || bytes.size() % stride) return {};
    const auto count = bytes.size() / stride;
    Tree tree(Nodes(count), Empty);
    const auto leaves = tree.size() / 2;
    for (size_t index = 0; index < leaves; ++index)
        Scan(tree[leaves + index], bytes, stride, index * Block, (std::min)(count, (index + 1) * Block));
    for (auto index = leaves; index > 1;)
    {
        --index; tree[index] = tree[2 * index]; Merge(tree[index], tree[2 * index + 1]);
    }
    return tree;
}
inline bool Query(const Tree& tree, std::span<const std::uint8_t> bytes, size_t stride,
                  size_t begin, size_t count, Bounds& result) noexcept
{
    if ((stride != 2 && stride != 4) || !count || begin > bytes.size() / stride ||
        count > bytes.size() / stride - begin || tree.size() != Nodes(bytes.size() / stride)) return false;
    const auto end = begin + count, firstBlock = (begin + Block - 1) / Block, endBlock = end / Block;
    result = Empty;
    if (firstBlock >= endBlock) Scan(result, bytes, stride, begin, end);
    else
    {
        Scan(result, bytes, stride, begin, firstBlock * Block);
        Scan(result, bytes, stride, endBlock * Block, end);
        const auto leaf = tree.size() / 2;
        for (auto left = leaf + firstBlock, right = leaf + endBlock; left < right; left /= 2, right /= 2)
        {
            if (left & 1) Merge(result, tree[left++]);
            if (right & 1) Merge(result, tree[--right]);
        }
    }
    return true;
}
}
