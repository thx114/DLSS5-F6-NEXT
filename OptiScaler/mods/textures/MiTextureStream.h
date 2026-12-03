#pragma once

#include <d3d11.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace mi::textures
{
struct Evidence
{
    std::uint32_t size = sizeof(Evidence), version = 1;
    std::uint64_t revision = 0, reads = 0, ready = 0, draws = 0, gpuStorage = 0;
    std::uint64_t residentBytes = 0, incomingBytes = 0, retiredBytes = 0;
    std::uint32_t mappings = 0, missing = 0;
};
using ReadEvidenceV1 = BOOL (WINAPI*)(Evidence*);

struct Selection
{
    std::string packs;
    bool enabled = false, directStorage = false;
    bool operator==(const Selection&) const = default;
};
const char* ConfigSection(std::wstring_view executable) noexcept;

struct Source
{
    std::shared_ptr<const std::atomic_bool> valid;
    std::uint32_t hash = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct Gate
{
    bool live = false;
    unsigned width = 0, height = 0;
};

struct Statistics
{
    std::uint64_t generation = 0, residentBytes = 0, incomingBytes = 0, retiredBytes = 0;
    std::uint64_t requests = 0, uploaded = 0, draws = 0, failed = 0, evicted = 0, gpuStorage = 0;
    std::uint64_t readMicros = 0, createMicros = 0, firstReadyMicros = 0;
    std::uint32_t mappings = 0, missing = 0, shadowed = 0;
    std::string message;
};

using SlotMask = std::array<std::uint64_t, 2>;
using Bind = void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11ShaderResourceView* const*);
using Identify = Source (*)(ID3D11DeviceContext*, ID3D11ShaderResourceView*, unsigned, unsigned) noexcept;
using Authorize = bool (*)(ID3D11DeviceContext*) noexcept;

void Configure(Selection selection);
bool Enabled() noexcept;
bool NeedsBoundary() noexcept;
void Stop() noexcept;
Statistics ReadStatistics();
void Boundary(ID3D11Device*, ID3D11DeviceContext*, Gate, Identify, Authorize) noexcept;
void Bound(ID3D11DeviceContext*, UINT first, UINT count, ID3D11ShaderResourceView* const*) noexcept;
void ResetBindings(ID3D11DeviceContext*, bool rescan) noexcept;

inline thread_local unsigned pauseDepth = 0;
inline bool Internal() noexcept { return pauseDepth != 0; }
class Pause final
{
    bool active_;
public:
    explicit Pause(bool active = true) noexcept : active_(active) { if (active_) ++pauseDepth; }
    ~Pause() { if (active_) --pauseDepth; }
    Pause(const Pause&) = delete;
    Pause& operator=(const Pause&) = delete;
};

class DrawScope final
{
    ID3D11DeviceContext* context_ = nullptr;
    Bind bind_ = nullptr;
    std::atomic_bool* drawing_ = nullptr;
    struct Previous { UINT slot; ID3D11ShaderResourceView* view; };
    std::array<Previous, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> original_;
    unsigned used_ = 0;
public:
    DrawScope(ID3D11DeviceContext*, Bind, bool allowed, SlotMask explicitSlots = {}) noexcept;
    ~DrawScope();
    void Restore() noexcept;
    DrawScope(const DrawScope&) = delete;
    DrawScope& operator=(const DrawScope&) = delete;
};
}
