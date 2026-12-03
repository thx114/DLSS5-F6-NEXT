#include "MiTextureStorage.h"
#include <mods/gimi/GimiConfig.h>
#include <stdexcept>

#ifdef MI_DIRECTSTORAGE_SDK
#ifndef MI_TEXTURE_PACKER
#include <Logger.h>
#endif
#include <dstorage.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <algorithm>
#include <array>
#include <bit>
#include <bcrypt.h>
#include <fstream>
#include <system_error>
#include <utility>
#pragma comment(lib, "bcrypt.lib")

namespace mi::textures
{
namespace
{
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
constexpr unsigned StripBytes = 8u << 20;
constexpr unsigned MaxChunks = 256;
constexpr std::array<char, 8> Magic{'F','6','D','S','T','E','X','2'};
struct Header
{
    std::array<char, 8> magic = Magic;
    std::uint64_t ddsBytes = 0;
    std::int64_t ddsWrite = 0;
    std::uint32_t width = 0, height = 0, format = 0, mips = 0, chunks = 0, reserved = 0;
    std::array<std::uint8_t, 32> ddsSha{};
};
struct Chunk { std::uint32_t size = 0, codec = 0; };
static_assert(sizeof(Header) == 80 && sizeof(Chunk) == 8);

void Check(HRESULT result, const char* operation)
{
    if (FAILED(result)) throw std::system_error(static_cast<int>(result), std::system_category(), operation);
}

struct Handle
{
    HANDLE value = nullptr;
    ~Handle() { if (value) CloseHandle(value); }
};

std::int64_t WriteStamp(const fs::path& path) { return fs::last_write_time(path).time_since_epoch().count(); }

std::array<std::uint32_t, 4> DdsShape(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::array<std::uint32_t, 37> header{};
    if (!file.read(reinterpret_cast<char*>(header.data()), sizeof(header)) || header[0] != 0x20534444u ||
        header[1] != 124 || header[19] != 32 || header[21] != 0x30315844u || header[33] != 3 || header[34] || header[35] != 1)
        throw std::runtime_error("Optional DirectStorage requires a DX10 BC DDS header");
    return {header[4], header[3], header[32], (std::max)(1u, header[7])};
}

std::array<std::uint8_t,32> Fingerprint(const std::vector<std::uint8_t>& data)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    Check(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0), "Cannot initialize SHA-256");
    struct Provider { BCRYPT_ALG_HANDLE value; ~Provider() { BCryptCloseAlgorithmProvider(value, 0); } } provider{algorithm};
    std::array<std::uint8_t,32> digest{};
    Check(BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()),
        digest.data(), static_cast<ULONG>(digest.size())), "Cannot fingerprint source DDS");
    return digest;
}

fs::path ModulePath(HMODULE module)
{
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("Cannot resolve module path");
    path.resize(length);
    return path;
}

HMODULE LoadRuntimeFile(const fs::path& path)
{
    const auto file = fs::canonical(path);
    const auto existing = GetModuleHandleW(file.filename().c_str());
    if (existing && !fs::equivalent(file, ModulePath(existing))) throw std::runtime_error("Different DirectStorage runtime already loaded");
    const auto module = LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) throw std::runtime_error("Cannot load optional DirectStorage runtime");
    return module;
}

struct Runtime
{
    HMODULE core = nullptr, front = nullptr;
    void Open(const fs::path& directory)
    {
        core = LoadRuntimeFile(directory / L"dstoragecore.dll");
        front = LoadRuntimeFile(directory / L"dstorage.dll");
    }
    ~Runtime() { if (front) FreeLibrary(front); if (core) FreeLibrary(core); }
    template<class Fn> Fn Export(const char* name) const
    {
        const auto address = GetProcAddress(front, name);
        if (!address) throw std::runtime_error("Incompatible DirectStorage runtime");
        return reinterpret_cast<Fn>(address);
    }
};

struct Strip
{
    UINT mip, pitch, tight, rows;
    D3D12_BOX region;
    std::size_t offset;
    unsigned Bytes() const noexcept { return pitch * (rows - 1) + tight; }
};

bool Bc(DXGI_FORMAT format) noexcept
{
    return SupportedSource(format) && !gimi::FormatElementBytes(format);
}

std::vector<Strip> Layout(const Header& header)
{
    const auto format = static_cast<DXGI_FORMAT>(header.format);
    if (!Bc(format) || !header.width || !header.height || header.width > 8192 || header.height > 8192 ||
        !header.mips || header.mips > static_cast<unsigned>(std::bit_width((std::max)(header.width, header.height))))
        throw std::runtime_error("Unsupported DirectStorage BC texture dimensions or format");
    std::vector<Strip> strips;
    std::size_t offset = 0;
    for (UINT mip = 0; mip < header.mips; ++mip)
    {
        const UINT width = (std::max)(1u, header.width >> mip), height = (std::max)(1u, header.height >> mip);
        gimi::SurfaceLayout layout{};
        if (!gimi::FormatSurface(format, width, height, layout)) throw std::runtime_error("Invalid compressed surface");
        const auto pitch = (layout.rowBytes + 255u) & ~255u;
        const auto maxRows = StripBytes / pitch;
        for (UINT row = 0; row < layout.rows;)
        {
            const UINT rows = (std::min)(maxRows, layout.rows - row);
            strips.push_back({mip, pitch, layout.rowBytes, rows, {0, row * 4, 0, width, (std::min)(height, (row + rows) * 4), 1}, offset});
            offset += std::size_t(layout.rowBytes) * rows;
            row += rows;
        }
    }
    if (offset > MaxPayloadBytes || strips.size() > MaxChunks) throw std::runtime_error("DirectStorage texture exceeds stream limits");
    return strips;
}

template<class Value> void Read(std::ifstream& file, Value& value)
{
    if (!file.read(reinterpret_cast<char*>(&value), sizeof(value))) throw std::runtime_error("Truncated DirectStorage sidecar");
}

template<class Value> void Write(std::ofstream& file, const Value& value)
{
    if (!file.write(reinterpret_cast<const char*>(&value), sizeof(value))) throw std::runtime_error("Cannot write DirectStorage sidecar");
}

class Storage final : public TextureStorage
{
    Runtime runtime_;
    ComPtr<IDStorageFactory> factory_;
    ComPtr<IDStorageQueue2> queue_;
    ComPtr<ID3D12Device> producer_;
    ComPtr<ID3D11Device1> consumer_;
    DSTORAGE_COMPRESSION_SUPPORT support_{};
    bool initialized_ = false, failed_ = false;
    bool reported_ = false;
    std::vector<std::array<UINT, 4>> refused_;
    struct Flight
    {
        ComPtr<IDStorageFile> file;
        ComPtr<IDStorageStatusArray> status;
        ComPtr<ID3D12Fence> fence;
        ComPtr<ID3D12Resource> target;
        ComPtr<ID3D11Texture2D> texture;
        Handle completion;
    };

    void Init(ID3D11Device* device)
    {
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&NewTextureStorage), &module)) throw std::runtime_error("Cannot locate F6 module");
        runtime_.Open(ModulePath(module).parent_path() / L"OptiScaler" / L"DirectStorage");
        Check(runtime_.Export<decltype(&DStorageGetFactory)>("DStorageGetFactory")(IID_PPV_ARGS(&factory_)), "Cannot open DirectStorage factory");
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        Check(device->QueryInterface(IID_PPV_ARGS(&dxgi)), "No original DXGI device");
        Check(dxgi->GetAdapter(&adapter), "No original DXGI adapter");
        Check(device->QueryInterface(IID_PPV_ARGS(&consumer_)), "No original DX11 shared resource support");
        DXGI_ADAPTER_DESC source{};
        Check(adapter->GetDesc(&source), "Cannot resolve original adapter LUID");
        Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&producer_)), "No same-adapter DX12 DirectStorage device");
        const auto luid = producer_->GetAdapterLuid();
        if (source.AdapterLuid.HighPart != luid.HighPart || source.AdapterLuid.LowPart != luid.LowPart)
            throw std::runtime_error("DirectStorage adapter mismatch");
        DSTORAGE_QUEUE_DESC desc{};
        desc.Device = producer_.Get();
        desc.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
        desc.Capacity = 512;
        desc.Priority = DSTORAGE_PRIORITY_LOW;
        desc.Name = "F6 textures";
        Check(factory_->CreateQueue(&desc, IID_PPV_ARGS(&queue_)), "Cannot create DirectStorage file queue");
        support_ = queue_->GetCompressionSupport(DSTORAGE_COMPRESSION_FORMAT_GDEFLATE);
        if (!(support_ & (DSTORAGE_COMPRESSION_SUPPORT_GPU_OPTIMIZED | DSTORAGE_COMPRESSION_SUPPORT_GPU_FALLBACK)))
            throw std::runtime_error("GPU GDeflate unavailable");
        initialized_ = true;
    }

    void Fallback(const char* reason, HRESULT result = S_OK) noexcept
    {
        if (std::exchange(reported_, true)) return;
#ifndef MI_TEXTURE_PACKER
        try { LOG_INFO("MI DirectStorage fallback: pid={} stage={} hr={:08X} storageFlags={}",
            GetCurrentProcessId(), reason, static_cast<unsigned>(result), static_cast<unsigned>(support_)); }
        catch (...) {}
#else
        (void)reason; (void)result;
#endif
    }

public:
    Views TryLoad(const AssetFile& dds, ID3D11Device* device) noexcept override
    {
        if (failed_) return {};
        try
        {
            if (gimi::LowerAscii(gimi::PathUtf8(dds.path.extension())) != ".dds") return {};
            auto path = dds.path;
            path += L".f6ds";
            std::error_code error;
            if (!fs::is_regular_file(path, error) || fs::canonical(path) != path ||
                fs::last_write_time(path) < fs::last_write_time(dds.path) || fs::file_size(dds.path) != dds.fileBytes) return {};
            std::ifstream packed(path, std::ios::binary | std::ios::ate);
            if (!packed) return {};
            const auto length = packed.tellg();
            if (length <= 0 || length > static_cast<std::streamoff>(MaxPayloadBytes) + (1 << 20)) return {};
            packed.seekg(0);
            Header header;
            Read(packed, header);
            if (header.magic != Magic || header.reserved || header.ddsBytes != dds.fileBytes ||
                header.ddsWrite != WriteStamp(dds.path) || !header.chunks || header.chunks > MaxChunks) return {};
            if (DdsShape(dds.path) != std::array{header.width, header.height, header.format, header.mips}) return {};
            const auto strips = Layout(header);
            if (header.chunks != strips.size()) return {};
            std::vector<Chunk> chunks(header.chunks);
            for (auto& chunk : chunks) Read(packed, chunk);
            UINT64 bytes = sizeof(Header) + chunks.size() * sizeof(Chunk);
            bool compressed = false;
            for (unsigned index = 0; index < chunks.size(); ++index)
            {
                const auto& chunk = chunks[index];
                const auto raw = strips[index].Bytes();
                if (!chunk.size || chunk.size > raw || chunk.codec > 1 || (!chunk.codec && chunk.size != raw)) return {};
                bytes += chunk.size;
                compressed |= chunk.codec != 0;
            }
            if (bytes != static_cast<UINT64>(length) || !compressed) return {};
            const std::array key{header.width, header.height, header.format, header.mips};
            if (std::find(refused_.begin(), refused_.end(), key) != refused_.end()) return {};
            if (!initialized_)
            {
                try { Init(device); }
                catch (const std::system_error& failure) { Fallback(failure.what(), failure.code().value()); failed_ = true; return {}; }
                catch (const std::exception& failure) { Fallback(failure.what()); failed_ = true; return {}; }
            }
            auto flight = std::make_unique<Flight>();
            const auto format = static_cast<DXGI_FORMAT>(header.format);
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width = header.width;
            desc.Height = header.height;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = static_cast<UINT16>(header.mips);
            desc.Format = format;
            desc.SampleDesc.Count = 1;
            const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
            Handle shared;
            const auto sharing = [&] {
                auto hr = producer_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&flight->target));
                if (FAILED(hr)) { Fallback("create shared BC texture", hr); return false; }
                hr = producer_->CreateSharedHandle(flight->target.Get(), nullptr, GENERIC_ALL, nullptr, &shared.value);
                if (FAILED(hr)) { Fallback("create shared BC handle", hr); return false; }
                hr = consumer_->OpenSharedResource1(shared.value, IID_PPV_ARGS(&flight->texture));
                if (FAILED(hr)) { Fallback("DX11 open shared BC texture", hr); return false; }
                return true;
            };
            if (!sharing()) { if (refused_.size() < 64) refused_.push_back(key); return {}; }
            auto views = MakeViews(device, flight->texture.Get(), format, false,
                producer_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes);
            if (!views.bytes || views.bytes > MaxPayloadBytes) return {};
            ComPtr<ID3D11Device5> fenceDevice;
            ComPtr<ID3D11Fence> consumerFence;
            Handle sharedFence;
            Check(device->QueryInterface(IID_PPV_ARGS(&fenceDevice)), "No DX11 fence device");
            Check(producer_->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&flight->fence)), "Cannot create shared DirectStorage fence");
            Check(producer_->CreateSharedHandle(flight->fence.Get(), nullptr, GENERIC_ALL, nullptr, &sharedFence.value), "Cannot share DirectStorage fence");
            Check(fenceDevice->OpenSharedFence(sharedFence.value, IID_PPV_ARGS(&consumerFence)), "Cannot open DirectStorage fence on DX11 device");
            Check(factory_->OpenFile(path.c_str(), IID_PPV_ARGS(&flight->file)), "Cannot open DirectStorage sidecar");
            Check(factory_->CreateStatusArray(1, "F6 texture batch", IID_PPV_ARGS(&flight->status)), "Cannot create DirectStorage status");
            flight->completion.value = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!flight->completion.value) return {};
            Check(consumerFence->SetEventOnCompletion(1, flight->completion.value), "Cannot arm DirectStorage completion");
            UINT64 offset = sizeof(Header) + chunks.size() * sizeof(Chunk);
            for (unsigned index = 0; index < chunks.size(); ++index)
            {
                const auto& chunk = chunks[index];
                const auto& strip = strips[index];
                DSTORAGE_REQUEST request{};
                request.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
                request.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_TEXTURE_REGION;
                request.Options.CompressionFormat = chunk.codec ? DSTORAGE_COMPRESSION_FORMAT_GDEFLATE : DSTORAGE_COMPRESSION_FORMAT_NONE;
                request.Source.File = {flight->file.Get(), offset, chunk.size};
                request.Destination.Texture = {flight->target.Get(), strip.mip, strip.region};
                request.UncompressedSize = strip.Bytes();
                queue_->EnqueueRequest(&request);
                offset += chunk.size;
            }
            queue_->EnqueueStatus(flight->status.Get(), 0);
            queue_->EnqueueSignal(flight->fence.Get(), 1);
            queue_->Submit();
            if (WaitForSingleObject(flight->completion.value, 2000) != WAIT_OBJECT_0)
            {
                quarantined_ = flight.release();
                failed_ = true;
                Fallback("producer completion timeout");
                return {};
            }
            const auto finished = consumerFence->GetCompletedValue();
            const auto result = flight->status->GetHResult(0);
            if (finished == UINT64_MAX || finished < 1 || FAILED(result))
            { Fallback("texture batch completion", result); return {}; }
            views.directStorage = true;
            views.storageSupport = support_;
            return views;
        }
        catch (const std::system_error& failure) { Fallback(failure.what(), failure.code().value()); return {}; }
        catch (const std::exception& failure) { Fallback(failure.what()); return {}; }
        catch (...) { return {}; }
    }

    ~Storage() override
    {
        if (quarantined_)
        {
            queue_.Detach(); factory_.Detach(); producer_.Detach(); consumer_.Detach();
            runtime_.front = runtime_.core = nullptr;
        }
    }
private:
    Flight* quarantined_ = nullptr;
};
}

std::shared_ptr<TextureStorage> NewTextureStorage() { return std::make_shared<Storage>(); }

void PackTexture(const std::filesystem::path& directory, const std::filesystem::path& source, const std::filesystem::path& destination)
{
    if (fs::exists(destination)) throw std::runtime_error("Refusing to overwrite a DirectStorage sidecar");
    const auto path = fs::canonical(source);
    const auto sourceBytes = fs::file_size(path);
    const auto stamp = WriteStamp(path);
    const auto shape = DdsShape(path);
    const auto data = ReadPayload({path, sourceBytes});
    const auto& desc = data.image.descriptor;
    if (stamp != WriteStamp(path) || shape != std::array{desc.Width, desc.Height, static_cast<unsigned>(desc.Format), desc.MipLevels})
        throw std::runtime_error("Source DDS changed while packing");
    Header header;
    header.ddsBytes = sourceBytes;
    header.ddsWrite = stamp;
    header.ddsSha = Fingerprint(data.bytes);
    header.width = desc.Width;
    header.height = desc.Height;
    header.format = desc.Format;
    header.mips = desc.MipLevels;
    const auto strips = Layout(header);
    header.chunks = static_cast<UINT>(strips.size());
    Runtime runtime;
    runtime.Open(directory);
    ComPtr<IDStorageCompressionCodec> codec;
    Check(runtime.Export<decltype(&DStorageCreateCompressionCodec)>("DStorageCreateCompressionCodec")(
        DSTORAGE_COMPRESSION_FORMAT_GDEFLATE, 1, IID_PPV_ARGS(&codec)), "Cannot create official GDeflate codec");
    auto temporary = destination;
    temporary += L".tmp";
    if (fs::exists(temporary)) throw std::runtime_error("Sidecar temporary file already exists");
    try
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) throw std::runtime_error("Cannot open output sidecar");
        Write(output, header);
        std::vector<Chunk> chunks(strips.size());
        for (const auto& chunk : chunks) Write(output, chunk);
        const auto* first = data.bytes.data() + data.image.mips.front().offset;
        for (unsigned index = 0; index < strips.size(); ++index)
        {
            const auto& strip = strips[index];
            std::vector<std::uint8_t> raw(strip.Bytes());
            for (unsigned row = 0; row < strip.rows; ++row)
                std::memcpy(raw.data() + std::size_t(row) * strip.pitch,
                    first + strip.offset + std::size_t(row) * strip.tight, strip.tight);
            std::vector<std::uint8_t> compressed(codec->CompressBufferBound(raw.size()));
            size_t size = 0;
            Check(codec->CompressBuffer(raw.data(), raw.size(), DSTORAGE_COMPRESSION_BEST_RATIO, compressed.data(),
                compressed.size(), &size), "GDeflate compression failed");
            const bool keep = size && size < raw.size();
            if (keep)
            {
                std::vector<std::uint8_t> check(raw.size());
                size_t restored = 0;
                Check(codec->DecompressBuffer(compressed.data(), size, check.data(), check.size(), &restored), "GDeflate verification failed");
                if (restored != raw.size() || check != raw) throw std::runtime_error("GDeflate round trip changed texture bytes");
            }
            auto& chunk = chunks[index];
            chunk = {static_cast<UINT>(keep ? size : raw.size()), keep ? 1u : 0u};
            if (!output.write(reinterpret_cast<const char*>(keep ? compressed.data() : raw.data()), chunk.size))
                throw std::runtime_error("Cannot write packed texture stream");
        }
        output.seekp(sizeof(Header));
        for (const auto& chunk : chunks) Write(output, chunk);
        output.close();
        if (!output) throw std::runtime_error("Cannot close packed texture file");
        fs::rename(temporary, destination);
    }
    catch (...) { std::error_code ignored; fs::remove(temporary, ignored); throw; }
}
}
#else
namespace mi::textures
{
std::shared_ptr<TextureStorage> NewTextureStorage() { return {}; }
void PackTexture(const std::filesystem::path&, const std::filesystem::path&, const std::filesystem::path&)
{
    throw std::runtime_error("This build has no Microsoft DirectStorage SDK");
}
}
#endif
