#pragma once

#include "GimiResources.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace gimi
{
// Owned by one preallocated execution flight. Reset is legal only after its
// retirement owner has released the flight. Every version has separate GPU
// storage, including two readers in the same physical draw invocation.
class Dx11ParameterPages final
{
    struct Page
    {
        IniParameterImage image{};
        Microsoft::WRL::ComPtr<ID3D11Texture1D> texture;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    };
    std::shared_ptr<const Dx11StaticResources> owner_;
    std::vector<Page> pages_;
    IniParameterImage working_{};
    unsigned count_ = 0, claimed_ = 0;
    bool dirty_ = true;
public:
    // Capacity bounds simultaneous readers, not scalar values or time. Busy
    // packets are never overwritten to admit more work. Creation stays off draw.
    static constexpr unsigned ReaderCapacity = 64;
    Dx11ParameterPages(ID3D11Device* device, std::shared_ptr<const Dx11StaticResources> owner,
                       unsigned actions) : owner_(std::move(owner))
    {
        if (!device || !owner_ || !actions) throw std::invalid_argument("Invalid IniParams owner");
        if (!owner_->Files()->Parameters().required) return;
        const auto capacity = (std::min)(actions, ReaderCapacity);
        // Charge CPU snapshots, GPU storage and the working image together.
        claimed_ = capacity * 2 + 1;
        if (!owner_->ClaimParameterPages(claimed_))
        { claimed_ = 0; throw std::runtime_error("IniParams reader byte budget exhausted"); }
        try
        {
            pages_.resize(capacity);
            D3D11_TEXTURE1D_DESC desc{};
            desc.Width = IniParameterVectors; desc.MipLevels = desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            for (auto& page : pages_)
                if (FAILED(device->CreateTexture1D(&desc, nullptr, &page.texture)) ||
                    FAILED(device->CreateShaderResourceView(page.texture.Get(), nullptr, &page.view)))
                    throw std::runtime_error("IniParams reader Texture1D/SRV creation failed");
        }
        catch (...) { owner_->ReleaseParameterPages(claimed_); claimed_ = 0; throw; }
    }
    ~Dx11ParameterPages() { owner_->ReleaseParameterPages(claimed_); }
    Dx11ParameterPages(const Dx11ParameterPages&) = delete;
    Dx11ParameterPages& operator=(const Dx11ParameterPages&) = delete;
    void Reset(const IniParameterImage& image) noexcept
    { working_ = image; count_ = 0; dirty_ = true; }
    bool Write(Id scalar, float value) noexcept
    {
        if (scalar >= working_.size() || !std::isfinite(value)) return false;
        dirty_ |= IniParameterBits(working_[scalar]) != IniParameterBits(value);
        working_[scalar] = value; return true;
    }
    const IniParameterImage& Working() const noexcept { return working_; }
    bool Reader(unsigned& index) noexcept
    {
        if (!dirty_ && count_) { index = count_ - 1; return true; }
        if (count_ == pages_.size()) return false;
        index = count_++; pages_[index].image = working_; dirty_ = false; return true;
    }
    const IniParameterImage& Image(unsigned index) const noexcept { return pages_[index].image; }
    ID3D11ShaderResourceView* View(unsigned index) const noexcept
    { return index < count_ ? pages_[index].view.Get() : nullptr; }
    unsigned Count() const noexcept { return count_; }
    const auto& Owner() const noexcept { return owner_; }
    void UploadNew(ID3D11DeviceContext* context, unsigned& uploaded) const noexcept
    {
        // Earlier readers remain immutable and in flight. Append uploads only;
        // a later segment never rewrites storage already consumed by a prefix.
        for (; uploaded < count_; ++uploaded)
            context->UpdateSubresource(pages_[uploaded].texture.Get(), 0, nullptr,
                pages_[uploaded].image.data(), 0, 0);
    }
    void Upload(ID3D11DeviceContext* context) const noexcept
    {
        // Caller reserved this flight before the first UpdateSubresource. The
        // real final-reader fence retains every image and GPU resource together.
        for (unsigned i = 0; i < count_; ++i)
            context->UpdateSubresource(pages_[i].texture.Get(), 0, nullptr, pages_[i].image.data(), 0, 0);
    }
};

class Dx11ParameterFlights final
{
    std::vector<std::shared_ptr<Dx11ParameterPages>> flights_;
public:
    Dx11ParameterFlights(ID3D11Device* device, const std::shared_ptr<const Dx11StaticResources>& owner,
                         unsigned actions, unsigned flights)
    {
        if (!flights || flights > 16) throw std::invalid_argument("Invalid IniParams flight capacity");
        flights_.reserve(flights);
        for (unsigned index = 0; index < flights; ++index)
            flights_.push_back(std::make_shared<Dx11ParameterPages>(device, owner, actions));
    }
    std::shared_ptr<Dx11ParameterPages> Acquire() const noexcept
    {
        for (const auto& pages : flights_) if (pages.use_count() == 1) return pages;
        return {};
    }
};
} // namespace gimi
