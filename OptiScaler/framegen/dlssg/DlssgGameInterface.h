// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <sl_dlss_g.h>
#include <cstring>

namespace dlssg::game
{
inline sl::DLSSGOptions CopyOptions(const sl::DLSSGOptions& source)
{
    sl::DLSSGOptions result {};
    const auto version = result.structVersion;
    const auto bytes = source.structVersion == 1 ? 104u :
        source.structVersion == 2 || source.structVersion == 3 ? 112u : sizeof(result);
    static_assert(sizeof(result) == 120, "Update the game options ABI copy for a new SDK schema");
    // 2026-11-17：旧游戏只提供旧结构字节；先补齐当前结构，之后才允许缓存完整副本。
    std::memcpy(&result, &source, bytes);
    result.structVersion = version;
    return result;
}

struct ApiPair
{
    decltype(&slDLSSGSetOptions) setOptions = nullptr;
    decltype(&slDLSSGGetState) getState = nullptr;
};

template<class Resolver> ApiPair Resolve(Resolver resolver)
{
    // 2026-11-17：两个入口必须来自同一次捕获的 resolver，不能保留上一插件的另一半。
    return {reinterpret_cast<decltype(&slDLSSGSetOptions)>(resolver("slDLSSGSetOptions")),
            reinterpret_cast<decltype(&slDLSSGGetState)>(resolver("slDLSSGGetState"))};
}
}
