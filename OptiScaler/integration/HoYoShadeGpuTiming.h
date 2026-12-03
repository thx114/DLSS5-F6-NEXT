// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>

namespace HoYoShade::Diagnostics
{
// Owned by the scratch target. Its lease serializes recording and keeps
// both objects alive until the exact effects completion fence retires.
class GpuTiming
{
    static constexpr unsigned Count = 4;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> queries;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    uint64_t frequency = 0;
    bool attempted = false;
public:
    enum Point : unsigned { Input, Effects, Output, End };
    bool Init(ID3D12Device& device, ID3D12CommandQueue& queue) noexcept
    {
        if (!frequency && (FAILED(queue.GetTimestampFrequency(&frequency)) || !frequency)) return false;
        return Init(device);
    }
    bool Init(ID3D12Device& device) noexcept
    {
        if (attempted) return queries && readback;
        attempted = true;
        D3D12_QUERY_HEAP_DESC q{};
        q.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        q.Count = Count;
        if (FAILED(device.CreateQueryHeap(&q, IID_PPV_ARGS(&queries)))) return false;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width = Count * sizeof(uint64_t);
        buffer.Height = 1;
        buffer.DepthOrArraySize = buffer.MipLevels = 1;
        buffer.SampleDesc.Count = 1;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return SUCCEEDED(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)));
    }
    void Stamp(ID3D12GraphicsCommandList& list, Point point) const noexcept
    { list.EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, point); }
    void Resolve(ID3D12GraphicsCommandList& list) const noexcept
    { list.ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, Count, readback.Get(), 0); }
    bool Read(std::array<double, Count - 1>& ms) const noexcept
    { return Read(ms, frequency); }
    bool Read(std::array<double, Count - 1>& ms, ID3D12CommandQueue& queue) const noexcept
    {
        uint64_t queueFrequency = 0;
        return SUCCEEDED(queue.GetTimestampFrequency(&queueFrequency)) && Read(ms, queueFrequency);
    }
private:
    bool Read(std::array<double, Count - 1>& ms, uint64_t queueFrequency) const noexcept
    {
        if (!queueFrequency || !readback) return false;
        constexpr D3D12_RANGE range{0, Count * sizeof(uint64_t)}, none{0, 0};
        void* data = nullptr;
        if (FAILED(readback->Map(0, &range, &data)) || !data) return false;
        const auto* ticks = static_cast<const uint64_t*>(data);
        bool valid = ticks[0] != 0;
        for (unsigned i = 0; i < ms.size(); ++i) {
            if (ticks[i + 1] < ticks[i]) { valid = false; break; }
            ms[i] = double(ticks[i + 1] - ticks[i]) * 1000.0 / double(queueFrequency);
        }
        readback->Unmap(0, &none);
        return valid;
    }
};
}
