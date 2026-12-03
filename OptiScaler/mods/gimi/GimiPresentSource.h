#pragma once
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <memory>

namespace gimi::runtime {
// CPU admission only. Capture generations and submitted GPU packets keep their
// own ownership. Selecting a source never grants GPU completion.
struct NativePresentSource final {
    Microsoft::WRL::ComPtr<IDXGISwapChain> chain;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    HWND window = nullptr; // admitted game HWND; interop's raw chain may use a hidden HWND
    uint64_t generation = 0;
    std::atomic<bool> live {true};
};
using NativePresentSourcePtr = std::shared_ptr<const NativePresentSource>;

struct SwapChainSize {
    UINT width = 0, height = 0;
    bool Known() const noexcept { return width && height; }
};

inline SwapChainSize ReadSwapChainSize(IDXGISwapChain* chain) noexcept {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (!chain || FAILED(chain->GetDesc(&desc))) return {};
    return {desc.BufferDesc.Width, desc.BufferDesc.Height};
}

// All registry access is serialized by the runtime owner mutex.
class PresentSources final {
    std::shared_ptr<NativePresentSource> selected_;
    SwapChainSize size_;
    uint64_t generation_ = 0;
public:
    void Select(IDXGISwapChain* chain, ID3D11Device* device, ID3D11DeviceContext* context, HWND window,
                SwapChainSize size) {
        if (!chain || !device || !context || !window) return;
        if (selected_ && selected_->chain.Get() == chain && selected_->device.Get() == device &&
            selected_->context.Get() == context && selected_->window == window) {
            ObserveInitialSize(chain, size);
            return;
        }
        auto next = std::make_shared<NativePresentSource>();
        next->chain = chain; next->device = device; next->context = context;
        next->window = window;
        next->generation = ++generation_;
        if (selected_) selected_->live.store(false, std::memory_order_release);
        selected_ = std::move(next);
        size_ = size;
    }
    NativePresentSourcePtr Acquire(IDXGISwapChain* chain) const noexcept {
        return selected_ && selected_->chain.Get() == chain ? selected_ : nullptr;
    }
    // Present may have queried the description before an intervening resize.
    void ObserveInitialSize(IDXGISwapChain* chain, SwapChainSize size) noexcept {
        if (!size_.Known()) ObserveSize(chain, size);
    }
    void ObserveSize(IDXGISwapChain* chain, SwapChainSize size) noexcept {
        if (selected_ && selected_->chain.Get() == chain && size.Known()) size_ = size;
    }
    SwapChainSize SizeFor(ID3D11Device* device, ID3D11DeviceContext* context) const noexcept {
        return selected_ && selected_->device.Get() == device && selected_->context.Get() == context
            ? size_ : SwapChainSize{};
    }
    void Forget(IDXGISwapChain* chain) {
        if (selected_ && selected_->chain.Get() == chain) {
            selected_->live.store(false, std::memory_order_release);
            selected_.reset();
            size_ = {};
        }
    }
};
// Registry replacement and semantic-owner confirmation share runtime's owner
// mutex. Acquire only retains a token; it never confirms a capture by itself.
bool SelectPresentSource(IDXGISwapChain*,ID3D11Device*,ID3D11DeviceContext*,HWND) noexcept;
NativePresentSourcePtr AcquirePresentSource(IDXGISwapChain*) noexcept;
// Prevent a native PRE from acquiring the old buffer until DXGI resize returns.
class PresentSourceResize final {
    IDXGISwapChain* chain_ = nullptr;
    HRESULT result_ = S_OK;
public:
    explicit PresentSourceResize(IDXGISwapChain*) noexcept;
    ~PresentSourceResize();
    PresentSourceResize(const PresentSourceResize&) = delete;
    PresentSourceResize& operator=(const PresentSourceResize&) = delete;
    HRESULT Result() const noexcept { return result_; }
};
void RefreshPresentSourceSize(IDXGISwapChain*) noexcept;
void ForgetPresentSource(IDXGISwapChain*) noexcept;
}
