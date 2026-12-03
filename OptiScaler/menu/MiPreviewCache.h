#pragma once

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

// Cross-backend (DX11 / DX12 / DX11-w-DX12 / Vulkan) asynchronous MOD preview discovery
// and thumbnail GPU cache built on ImGui 1.92's ImTextureData / RegisterUserTexture API.
namespace MiPreviewCache
{
struct LookupResult
{
    enum class State : uint8_t { Loading, Ready, None };
    State state = State::Loading;
    ImTextureRef texture {};
    int width = 0;
    int height = 0;
    std::string sourceFilename;
};

namespace detail
{
namespace fs = std::filesystem;

inline std::wstring ToLowerW(std::wstring_view in)
{
    std::wstring out;
    out.reserve(in.size());
    for (wchar_t ch : in)
        out.push_back(static_cast<wchar_t>(::towlower(ch)));
    return out;
}

inline bool ContainsAny(std::wstring_view haystack, std::initializer_list<std::wstring_view> needles)
{
    for (const auto needle : needles)
        if (!needle.empty() && haystack.find(needle) != std::wstring_view::npos)
            return true;
    return false;
}

inline bool IsSupportedImageExt(std::wstring_view extLower)
{
    return extLower == L".png" || extLower == L".jpg" || extLower == L".jpeg" ||
           extLower == L".webp" || extLower == L".bmp" || extLower == L".gif";
}

inline std::wstring Utf8ToWide(std::string_view text)
{
    if (text.empty())
        return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0)
        return {};
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), needed);
    return wide;
}

inline fs::path CustomCoverPath(const fs::path& package)
{
    std::error_code error;
    if (fs::is_directory(package, error)) return package / L"f6-preview.png";
    if (fs::is_regular_file(package, error) && ToLowerW(package.extension().wstring()) == L".ini")
        return package.parent_path() / (package.stem().wstring() + L".f6-preview.png");
    return {};
}

inline bool IsPlainPath(const fs::path& path)
{
    if (!path.is_absolute() || path != path.lexically_normal()) return false;
    for (auto part = path; part != part.root_path(); part = part.parent_path())
    {
        const auto attrs = GetFileAttributesW(part.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    }
    return true;
}

inline int ScorePreviewCandidate(const fs::path& file, int depth, bool inPreviewSubdir, bool pairedWithIni)
{
    const std::wstring ext = ToLowerW(file.extension().wstring());
    if (!IsSupportedImageExt(ext))
        return -10000;

    std::error_code ec;
    const auto bytes = fs::file_size(file, ec);
    if (ec || bytes == 0 || bytes > 32ull * 1024ull * 1024ull)
        return -10000;

    const std::wstring stem = ToLowerW(file.stem().wstring());
    const std::wstring filename = ToLowerW(file.filename().wstring());
    const bool namedPreview = ContainsAny(stem, { L"preview", L"cover", L"thumb", L"showcase", L"poster", L"screenshot",
                               L"预览", L"封面", L"效果图", L"展示", L"缩略" });
    if (!namedPreview && !inPreviewSubdir && !pairedWithIni) return -10000;
    int score = (namedPreview ? 240 : 0) + (inPreviewSubdir ? 90 : 0) + (depth == 0 ? 50 : 20);

    if (ext == L".jpg" || ext == L".jpeg" || ext == L".webp")
        score += 35;

    // Penalize documentation images and in-mod UI/HUD icon sprites so they don't beat character avatars.
    if (ContainsAny(stem, { L"readme", L"tutorial", L"credit", L"button", L"border", L"push", L"selected",
                            L"delete", L"randomize", L"icon", L"mod_name_image", L"mod_kind_image",
                            L"color_reference", L"background", L"load1", L"load2", L"load3", L"save1", L"save2" }))
        score -= 180;

    // Penalize raw 3D model texture maps so we avoid showing normal/lightmap/diffuse UVs as MOD covers.
    if (ContainsAny(stem, { L"diffuse", L"lightmap", L"normalmap", L"normal_map", L"shadowramp", L"metalmap",
                            L"materialmap", L"texcoord", L"alphamask", L"facehead", L"bodydiffuse", L"hairdiffuse",
                            L"dressdiffuse" }) ||
        ContainsAny(filename, { L"_d.", L"_n.", L"_l.", L"_m.", L"diffuse.", L"lightmap.", L"normalmap." }))
        score -= 260;

    // Mild preference for typical screenshot sizes (30 KB .. 12 MB)
    if (bytes >= 30ull * 1024ull && bytes <= 12ull * 1024ull * 1024ull)
        score += 20;

    return score;
}

inline fs::path FirstPackagePath(const std::string& selectionIni)
{
    return fs::path(Utf8ToWide(selectionIni.substr(0, selectionIni.find('|'))));
}

inline fs::path FindBestPreviewImage(const std::string& selectionIni, bool useCustomCover = true)
{
    auto root = FirstPackagePath(selectionIni);
    if (root.empty())
        return {};
    std::error_code ec;
    const bool hasRootDir = IsPlainPath(root);
    const auto customCover = hasRootDir ? CustomCoverPath(root) : fs::path{};
    if (useCustomCover && !customCover.empty())
    {
        if (IsPlainPath(customCover) && fs::is_regular_file(customCover, ec) &&
            ScorePreviewCandidate(customCover, 0, false, true) > -10000) return customCover;
    }
    const auto fileStem = hasRootDir && fs::is_regular_file(root, ec) ? ToLowerW(root.stem().wstring()) : std::wstring{};
    if (!fileStem.empty()) root = root.parent_path();

    fs::path bestPath;
    int bestScore = -40; // Reject obvious raw texture maps when no actual preview exists.

    if (hasRootDir && fs::is_directory(root, ec))
    {
        unsigned scanned = 0;
        constexpr unsigned kMaxEntries = 320;
        constexpr int kMaxDepth = 4;

        auto isPreviewFolder = [](const fs::path& p) {
            const std::wstring n = ToLowerW(p.filename().wstring());
            return ContainsAny(n, { L"preview", L"screenshot", L"cover",
                                    L"\x9884\x89c8", L"\x6548\x679c\x56fe", L"\x5c01\x9762" });
        };
        auto isLowPriorityFolder = [](const fs::path& p) {
            const std::wstring n = ToLowerW(p.filename().wstring());
            return n == L"res" || n == L"resources" || n == L"textures" || n == L"texture" || n == L"rocket";
        };

        struct QueueItem { fs::path dir; int depth; bool inPreview; };
        std::vector<QueueItem> queue;
        queue.push_back({ root, 0, false });

        for (size_t qi = 0; qi < queue.size() && scanned < kMaxEntries; ++qi)
        {
            const QueueItem cur = queue[qi];
            std::vector<fs::path> nextDirs;
            std::error_code itEc;
            for (fs::directory_iterator it(cur.dir, fs::directory_options::skip_permission_denied, itEc), end;
                 !itEc && it != end && scanned < kMaxEntries; it.increment(itEc))
            {
                ++scanned;
                std::error_code stEc;
                const auto status = it->symlink_status(stEc);
                if (stEc || (GetFileAttributesW(it->path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
                if (fs::is_regular_file(status))
                {
                    const auto filename = ToLowerW(it->path().filename().wstring());
                    if (filename == L"f6-preview.png" || filename.ends_with(L".f6-preview.png")) continue;
                    if (!fileStem.empty())
                    {
                        const auto stem = ToLowerW(it->path().stem().wstring());
                        if (stem != fileStem && stem != fileStem + L".preview" && stem != fileStem + L"-preview" && stem != fileStem + L"_preview") continue;
                    }
                    const int score = ScorePreviewCandidate(it->path(), cur.depth, cur.inPreview, !fileStem.empty());
                    if (score > bestScore || (score == bestScore && !bestPath.empty() && it->path() < bestPath))
                    {
                        bestScore = score;
                        bestPath = it->path();
                    }
                }
                else if (fileStem.empty() && cur.depth < kMaxDepth && fs::is_directory(status))
                {
                    nextDirs.push_back(it->path());
                }
            }

            if (!nextDirs.empty())
            {
                std::stable_partition(nextDirs.begin(), nextDirs.end(), isPreviewFolder);
                auto firstNonPreview = std::find_if_not(nextDirs.begin(), nextDirs.end(), isPreviewFolder);
                std::stable_partition(firstNonPreview, nextDirs.end(),
                                      [&](const fs::path& p) { return !isLowPriorityFolder(p); });
                for (const auto& sub : nextDirs)
                    queue.push_back({ sub, cur.depth + 1, cur.inPreview || isPreviewFolder(sub) });
            }
        }
    }

    // Dedicated MOD preview found (e.g. preview.png / cover.jpg even at depth 2+).
    if (!bestPath.empty() && bestScore >= 120)
        return bestPath;

    // Never use a character portrait or another shared asset as a MOD preview.
    return {};
}

struct DecodedImage
{
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
    std::string filename;
};

inline bool DecodeThumbnailWic(const fs::path& imagePath, DecodedImage& out, uint32_t maxDim = 320u)
{
    using Microsoft::WRL::ComPtr;
    const HRESULT comInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comInit) && comInit != RPC_E_CHANGED_MODE)
        return false;
    struct ComGuard { HRESULT hr; ~ComGuard() { if (SUCCEEDED(hr)) CoUninitialize(); } } guard{ comInit };

    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(imagePath.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)))
        return false;

    UINT srcW = 0, srcH = 0;
    if (FAILED(frame->GetSize(&srcW, &srcH)) || srcW == 0 || srcH == 0 || srcW > 16384 || srcH > 16384)
        return false;

    UINT dstW = srcW, dstH = srcH;
    if (srcW > maxDim || srcH > maxDim)
    {
        if (srcW >= srcH)
        {
            dstW = maxDim;
            dstH = (std::max)(1u, static_cast<UINT>((static_cast<uint64_t>(srcH) * maxDim + srcW / 2) / srcW));
        }
        else
        {
            dstH = maxDim;
            dstW = (std::max)(1u, static_cast<UINT>((static_cast<uint64_t>(srcW) * maxDim + srcH / 2) / srcH));
        }
    }

    ComPtr<IWICBitmapSource> source = frame;
    if (dstW != srcW || dstH != srcH)
    {
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame.Get(), dstW, dstH, WICBitmapInterpolationModeFant)))
            source = scaler;
        else
        {
            dstW = srcW;
            dstH = srcH;
        }
    }

    const uint64_t byteCount = static_cast<uint64_t>(dstW) * dstH * 4ull;
    if (byteCount == 0 || byteCount > 4ull * 1024ull * 1024ull)
        return false;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return false;

    out.rgba.resize(static_cast<size_t>(byteCount));
    if (FAILED(converter->CopyPixels(nullptr, dstW * 4u, static_cast<UINT>(byteCount), out.rgba.data())))
    {
        out.rgba.clear();
        return false;
    }

    out.width = static_cast<int>(dstW);
    out.height = static_cast<int>(dstH);

    // UTF-8 filename for tooltip display
    const std::wstring fname = imagePath.filename().wstring();
    const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, fname.data(), static_cast<int>(fname.size()), nullptr, 0, nullptr, nullptr);
    if (utf8Len > 0)
    {
        out.filename.resize(static_cast<size_t>(utf8Len));
        WideCharToMultiByte(CP_UTF8, 0, fname.data(), static_cast<int>(fname.size()), out.filename.data(), utf8Len, nullptr, nullptr);
    }
    return true;
}

inline void SaveCustomCover(const fs::path& package, const fs::path& image)
{
    using Microsoft::WRL::ComPtr;
    const auto destination = CustomCoverPath(package);
    const auto attrs = GetFileAttributesW(destination.c_str());
    if (destination.empty() || !IsPlainPath(package) ||
        (attrs != INVALID_FILE_ATTRIBUTES && (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))))
        throw std::runtime_error("Cannot write a cover in this Mod folder.");
    DecodedImage decoded;
    if (ScorePreviewCandidate(image, 0, false, true) == -10000 || !DecodeThumbnailWic(image, decoded, 640))
        throw std::runtime_error("Cannot read this cover image (maximum source size 32 MiB).");

    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        throw std::runtime_error("Cannot initialize the image encoder.");
    struct Apartment { HRESULT status; ~Apartment() { if (SUCCEEDED(status)) CoUninitialize(); } } apartment{initialized};
    wchar_t temporary[MAX_PATH]{};
    if (!GetTempFileNameW(destination.parent_path().c_str(), L"f6p", 0, temporary))
        throw std::runtime_error("Cannot create a temporary cover file in the Mod folder.");
    struct TempFile { const wchar_t* path; ~TempFile() { DeleteFileW(path); } } temp{temporary};
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(temporary, GENERIC_WRITE)) ||
            FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
            FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
            FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
            FAILED(frame->SetSize(decoded.width, decoded.height)))
            throw std::runtime_error("Cannot open the PNG cover encoder.");
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        for (size_t index = 0; index < decoded.rgba.size(); index += 4)
            std::swap(decoded.rgba[index], decoded.rgba[index + 2]);
        if (FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat32bppBGRA ||
            FAILED(frame->WritePixels(decoded.height, decoded.width * 4, static_cast<UINT>(decoded.rgba.size()), decoded.rgba.data())) ||
            FAILED(frame->Commit()) || FAILED(encoder->Commit()))
            throw std::runtime_error("Cannot encode the Mod cover as PNG.");
    }
    if (!MoveFileExW(temporary, destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot save the Mod cover.");
}

class Cache
{
public:
    static constexpr size_t kMaxLiveTextures = 40;
    static constexpr size_t kMaxResidentTextures = 64;
    static constexpr size_t kMaxDecodeJobs = 8;
    static constexpr unsigned kMaxUploadsPerFrame = 1;

    bool NeedsMaintenance() const { return awaitingCreate_ || !retiring_.empty(); }

    void BeginFrame()
    {
        auto* ctx = ImGui::GetCurrentContext();
        if (ownerCtx_ != ctx) ResetForNewContext(ctx);
        if (lastMaintenanceFrame_ == ImGui::GetFrameCount()) return;
        lastMaintenanceFrame_ = ImGui::GetFrameCount();
        uploadsThisFrame_ = 0;
        if (awaitingCreate_ && awaitingCreate_->Status == ImTextureStatus_OK)
        {
            awaitingCreate_->DestroyPixels();
            awaitingCreate_ = nullptr;
        }
        if (awaitingCreate_ && awaitingCreate_->Status == ImTextureStatus_Destroyed)
            for (auto& [key, entry] : entries_)
                if (entry.texture == awaitingCreate_)
                {
                    QueueRetire(entry.texture);
                    entry.texture = nullptr;
                    entry.phase = EntryPhase::Missing;
                    --liveTextureCount_;
                    break;
                }
        const auto jobs = AsyncJob::outstanding.load(std::memory_order_relaxed);
        if (jobs >= kMaxDecodeJobs || (jobs && lastMaintenanceFrame_ % 60 == 0))
            std::erase_if(entries_, [&](const auto& item) {
                const auto& entry = item.second;
                return entry.phase == EntryPhase::Pending && entry.lastUsedFrame < lastMaintenanceFrame_ - 2 &&
                       entry.job->done.load(std::memory_order_acquire);
            });
        ReapRetiredTextures();
    }

    void ContextDestroyed() { ResetForNewContext(nullptr); }

    LookupResult Query(const std::string& key)
    {
        if (key.empty())
            return { LookupResult::State::None };

        ImGuiContext* ctx = ImGui::GetCurrentContext();
        if (!ctx)
            return { LookupResult::State::None };

        const bool hasBackendTextures = (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_RendererHasTextures) != 0;
        if (!hasBackendTextures)
            return { LookupResult::State::None };

        if (ownerCtx_ != ctx)
            ResetForNewContext(ctx);

        const int frame = ImGui::GetFrameCount();
        BeginFrame();

        auto& entry = entries_[key];
        entry.lastUsedFrame = frame;

        if (entry.phase == EntryPhase::Uploaded && entry.texture->Status == ImTextureStatus_Destroyed)
        {
            QueueRetire(entry.texture);
            entry.texture = nullptr;
            entry.phase = EntryPhase::Idle;
            --liveTextureCount_;
        }

        // 1. Start async discovery/decode once per key.
        if (entry.phase == EntryPhase::Idle)
        {
            if (AsyncJob::outstanding.load(std::memory_order_relaxed) >= kMaxDecodeJobs)
                return { LookupResult::State::Loading };
            entry.job = std::make_shared<AsyncJob>();
            entry.phase = EntryPhase::Pending;
            entry.job->key = key;
            struct Context { std::shared_ptr<AsyncJob> job; HMODULE module{}; };
            auto* jobCtx = new Context{ entry.job };
            const PTP_SIMPLE_CALLBACK callback = [](PTP_CALLBACK_INSTANCE instance, void* raw) noexcept {
                        const std::unique_ptr<Context> holder(static_cast<Context*>(raw));
                        FreeLibraryWhenCallbackReturns(instance, holder->module);
                        auto& job = *holder->job;
                        try
                        {
                            const fs::path img = FindBestPreviewImage(job.key);
                            if (!img.empty())
                                job.ok = DecodeThumbnailWic(img, job.decoded);
                            if (!job.ok && !img.empty() && img == CustomCoverPath(FirstPackagePath(job.key)))
                            {
                                const auto fallback = FindBestPreviewImage(job.key, false);
                                if (!fallback.empty()) job.ok = DecodeThumbnailWic(fallback, job.decoded);
                            }
                        }
                        catch (...)
                        {
                            job.ok = false;
                        }
                        job.done.store(true, std::memory_order_release);
                    };
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(callback), &jobCtx->module) ||
                !TrySubmitThreadpoolCallback(callback, jobCtx, nullptr))
            {
                if (jobCtx->module) FreeLibrary(jobCtx->module);
                delete jobCtx;
                entry.phase = EntryPhase::Missing;
                entry.job.reset();
            }
        }

        // 2. Consume completed async decode on UI thread (throttled per frame to keep 0 hitch).
        if (entry.phase == EntryPhase::Pending && entry.job && entry.job->done.load(std::memory_order_acquire))
        {
            if (!entry.job->ok || entry.job->decoded.rgba.empty())
            {
                entry.phase = EntryPhase::Missing;
                entry.job.reset();
            }
            else if (uploadsThisFrame_ < kMaxUploadsPerFrame && (!awaitingCreate_ || awaitingCreate_->Status != ImTextureStatus_WantCreate) &&
                     liveTextureCount_ + retiring_.size() < kMaxResidentTextures)
            {
                EvictIfNeeded(frame);
                if (liveTextureCount_ >= kMaxLiveTextures) return { LookupResult::State::Loading };
                auto* tex = new ImTextureData();
                tex->Create(ImTextureFormat_RGBA32, entry.job->decoded.width, entry.job->decoded.height);
                std::memcpy(tex->GetPixels(), entry.job->decoded.rgba.data(), entry.job->decoded.rgba.size());
                tex->UseColors = true;
                tex->RefCount = 1;
                tex->SetStatus(ImTextureStatus_WantCreate);
                ImGui::RegisterUserTexture(tex);
                awaitingCreate_ = tex;

                entry.texture = tex;
                entry.width = entry.job->decoded.width;
                entry.height = entry.job->decoded.height;
                entry.filename = std::move(entry.job->decoded.filename);
                entry.phase = EntryPhase::Uploaded;
                entry.job.reset();
                ++uploadsThisFrame_;
                ++liveTextureCount_;
            }
        }

        // 3. Free CPU staging pixels once GPU backend confirms upload complete.
        if (entry.phase == EntryPhase::Uploaded && entry.texture != nullptr)
        {
            if (entry.texture->Status == ImTextureStatus_OK)
            {
                if (entry.texture->Pixels != nullptr)
                    entry.texture->DestroyPixels();
                return { LookupResult::State::Ready, entry.texture->GetTexRef(), entry.width, entry.height, entry.filename };
            }
            if (entry.texture->Status == ImTextureStatus_WantCreate)
                return { LookupResult::State::Loading, {}, entry.width, entry.height, entry.filename };
            // Unexpected backend failure / destruction -> fall back gracefully.
            return { LookupResult::State::None };
        }

        if (entry.phase == EntryPhase::Missing)
            return { LookupResult::State::None };

        return { LookupResult::State::Loading };
    }

    void Clear()
    {
        for (auto& [k, e] : entries_)
        {
            if (e.texture != nullptr)
                QueueRetire(e.texture);
            e.texture = nullptr;
        }
        entries_.clear();
        liveTextureCount_ = 0;
    }

private:
    enum class EntryPhase : uint8_t { Idle, Pending, Uploaded, Missing };

    struct AsyncJob
    {
        inline static std::atomic_size_t outstanding{};
        AsyncJob() { outstanding.fetch_add(1, std::memory_order_relaxed); }
        ~AsyncJob() { outstanding.fetch_sub(1, std::memory_order_relaxed); }
        std::string key;
        DecodedImage decoded;
        bool ok = false;
        std::atomic<bool> done = false;
    };

    struct Entry
    {
        EntryPhase phase = EntryPhase::Idle;
        std::shared_ptr<AsyncJob> job;
        ImTextureData* texture = nullptr;
        int width = 0;
        int height = 0;
        int lastUsedFrame = 0;
        std::string filename;
    };

    void ResetForNewContext(ImGuiContext* nextCtx)
    {
        // Prior ImGui context's renderer shutdown already freed GPU handles; release CPU wrappers only.
        for (auto& [k, e] : entries_)
            delete e.texture;
        for (ImTextureData* tex : retiring_)
            delete tex;
        entries_.clear();
        retiring_.clear();
        liveTextureCount_ = 0;
        ownerCtx_ = nextCtx;
        awaitingCreate_ = nullptr;
        lastMaintenanceFrame_ = -1;
        uploadsThisFrame_ = 0;
    }

    void QueueRetire(ImTextureData* tex)
    {
        if (!tex) return;
        if (awaitingCreate_ == tex) awaitingCreate_ = nullptr;
        retiring_.push_back(tex);
    }

    void ReapRetiredTextures()
    {
        for (auto it = retiring_.begin(); it != retiring_.end();)
        {
            ImTextureData* tex = *it;
            if (tex->Status != ImTextureStatus_Destroyed && tex->Status != ImTextureStatus_WantDestroy)
            {
                tex->SetStatus(!tex->BackendUserData && tex->TexID == ImTextureID_Invalid ?
                    ImTextureStatus_Destroyed : ImTextureStatus_WantDestroy);
                tex->UnusedFrames = 0;
            }
            if (tex->Status == ImTextureStatus_Destroyed)
            {
                ImGui::UnregisterUserTexture(tex);
                delete tex;
                it = retiring_.erase(it);
            }
            else
            {
                tex->UnusedFrames++;
                ++it;
            }
        }
    }

    void EvictIfNeeded(int currentFrame)
    {
        while (liveTextureCount_ >= kMaxLiveTextures)
        {
            auto victim = entries_.end();
            for (auto it = entries_.begin(); it != entries_.end(); ++it)
            {
                if (it->second.phase != EntryPhase::Uploaded || it->second.texture == nullptr)
                    continue;
                if (it->second.lastUsedFrame == currentFrame)
                    continue;
                if (victim == entries_.end() || it->second.lastUsedFrame < victim->second.lastUsedFrame)
                    victim = it;
            }
            if (victim == entries_.end())
                break;
            QueueRetire(victim->second.texture);
            victim->second.texture = nullptr;
            victim->second.phase = EntryPhase::Idle;
            if (liveTextureCount_ > 0) --liveTextureCount_;
        }
    }

    ImGuiContext* ownerCtx_ = nullptr;
    ImTextureData* awaitingCreate_ = nullptr;
    int lastMaintenanceFrame_ = -1;
    unsigned uploadsThisFrame_ = 0;
    size_t liveTextureCount_ = 0;
    std::unordered_map<std::string, Entry> entries_;
    std::vector<ImTextureData*> retiring_;
};

inline Cache& Instance()
{
    static Cache cache;
    return cache;
}
} // namespace detail

inline LookupResult Get(const std::string& selectionIni)
{
    return detail::Instance().Query(selectionIni);
}

inline void Clear()
{
    detail::Instance().Clear();
}
} // namespace MiPreviewCache
