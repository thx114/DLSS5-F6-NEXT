#pragma once

#include "SysUtils.h"
#include "Util.h"
#include "Config.h"
#include "Logger.h"

#include <proxies/Ntdll_Proxy.h>
#include <proxies/KernelBase_Proxy.h>
#include <hooks/Streamline_Hooks.h>
#include <runtime/AsiPluginStartup.h>

#include <sl.h>
#include <sl_pcl.h>
#include <sl_dlss_g.h>
#include <sl_reflex.h>
#include <atomic>
#include "StreamlineDeviceStartup.h"

#pragma comment(lib, "Version.lib")

class StreamlineProxy
{
  public:
    // Interposer
    typedef decltype(&slInit) PFN_slInit;
    typedef decltype(&slShutdown) PFN_slShutdown;
    typedef decltype(&slIsFeatureSupported) PFN_slIsFeatureSupported;
    typedef decltype(&slIsFeatureLoaded) PFN_slIsFeatureLoaded;
    typedef decltype(&slSetFeatureLoaded) PFN_slSetFeatureLoaded;
    typedef decltype(&slSetTagForFrame) PFN_slSetTagForFrame;
    typedef decltype(&slSetTag) PFN_slSetTag;
    typedef decltype(&slSetConstants) PFN_slSetConstants;
    typedef decltype(&slGetFeatureRequirements) PFN_slGetFeatureRequirements;
    typedef decltype(&slGetFeatureVersion) PFN_slGetFeatureVersion;
    typedef decltype(&slAllocateResources) PFN_slAllocateResources;
    typedef decltype(&slFreeResources) PFN_slFreeResources;
    typedef decltype(&slEvaluateFeature) PFN_slEvaluateFeature;
    typedef decltype(&slUpgradeInterface) PFN_slUpgradeInterface;
    typedef decltype(&slGetNativeInterface) PFN_slGetNativeInterface;
    typedef decltype(&slGetFeatureFunction) PFN_slGetFeatureFunction;
    typedef decltype(&slGetNewFrameToken) PFN_slGetNewFrameToken;
    typedef decltype(&slSetD3DDevice) PFN_slSetD3DDevice;

    typedef HRESULT (*PFN_CreateDxgiFactory)(REFIID riid, IDXGIFactory** ppFactory);
    typedef HRESULT (*PFN_CreateDxgiFactory1)(REFIID riid, IDXGIFactory1** ppFactory);
    typedef HRESULT (*PFN_CreateDxgiFactory2)(UINT Flags, REFIID riid, IDXGIFactory2** ppFactory);

    // DLSSG
    typedef decltype(&slDLSSGSetOptions) PFN_slDLSSGSetOptions;
    typedef decltype(&slDLSSGGetState) PFN_slDLSSGGetState;

    // Reflex
    typedef decltype(&slReflexGetState) PFN_slReflexGetState;
    typedef decltype(&slReflexSleep) PFN_slReflexSleep;
    typedef decltype(&slReflexSetOptions) PFN_slReflexSetOptions;
    typedef decltype(&slReflexSetCameraData) PFN_slReflexSetCameraData;
    typedef decltype(&slReflexGetPredictedCameraData) PFN_slReflexGetPredictedCameraData;

    // PCL
    typedef decltype(&slPCLGetState) PFN_slPCLGetState;
    typedef decltype(&slPCLSetMarker) PFN_slPCLSetMarker;
    typedef decltype(&slPCLSetOptions) PFN_slPCLSetOptions;

    static HMODULE Module() { return _publishedModule.load(); }

    static bool LoadStreamline(bool* busy = nullptr)
    {
        if (busy) *busy = false;
        if (!AsiPluginStartup::AwaitGraphicsStartup()) return false;
        if (Module())
            return true;
        bool expected = false;
        if (!_loading.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        { if (busy) *busy = true; return false; }
        struct LoadingGuard { ~LoadingGuard() { StreamlineProxy::_loading.store(false, std::memory_order_release); } } guard;
        if (Module()) return true;
        if (_invalidExports) return false;

        auto owner = State::GetOwner();
        if (State::Instance().activeFgOutput == FGOutput::DLSSG &&
            State::Instance().activeFgNvngx != FGNvngxReplacement::None)
        {
            State::DisableChecks(owner, "sl.");
        }
        else
        {
            State::DisableChecks(owner);
        }

        std::filesystem::path localSlPath(Config::Instance()->MainDllPath.value());
        localSlPath = localSlPath / L"streamline"; // Hardcoded streamline folder

        std::filesystem::path slInterposerPath = localSlPath / L"sl.interposer.dll";
        LOG_INFO(L"Trying to load sl.interposer.dll from dll path: {}", slInterposerPath.wstring());
        auto loaded = NtdllProxy::LoadLibraryExW_Ldr(slInterposerPath.c_str(), NULL, NULL);

        State::EnableChecks(owner);

        if (loaded != nullptr)
        {
            State::Instance().optiSlInterposer = loaded;
            auto slCommonPath = localSlPath / L"sl.common.dll";
            State::Instance().optiSlCommon = NtdllProxy::LoadLibraryExW_Ldr(slCommonPath.c_str(), NULL, NULL);
            auto dlssgPath = localSlPath / L"nvngx_dlssg.dll"; // TODO: maybe some search?
            State::Instance().optiDLSSG = NtdllProxy::LoadLibraryExW_Ldr(dlssgPath.c_str(), NULL, NULL);

            if (HookStreamline(loaded)) { _publishedModule.store(loaded); return true; }
            _invalidExports = true;
        }

        return false;
    }

  private:
    static bool HookStreamline(HMODULE _dll)
    {
        spdlog::info("");

        {
            ScopedSkipDxgiLoadChecks skipDxgiLoadChecks {};

            if (_dll != nullptr)
            {
                // Common
                _slInit = (PFN_slInit) KernelBaseProxy::GetProcAddress_()(_dll, "slInit");
                _slShutdown = (PFN_slShutdown) KernelBaseProxy::GetProcAddress_()(_dll, "slShutdown");
                _slIsFeatureSupported =
                    (PFN_slIsFeatureSupported) KernelBaseProxy::GetProcAddress_()(_dll, "slIsFeatureSupported");
                _slIsFeatureLoaded =
                    (PFN_slIsFeatureLoaded) KernelBaseProxy::GetProcAddress_()(_dll, "slIsFeatureLoaded");
                _slSetFeatureLoaded =
                    (PFN_slSetFeatureLoaded) KernelBaseProxy::GetProcAddress_()(_dll, "slSetFeatureLoaded");
                _slSetTagForFrame = (PFN_slSetTagForFrame) KernelBaseProxy::GetProcAddress_()(_dll, "slSetTagForFrame");
                _slSetTag = (PFN_slSetTag) KernelBaseProxy::GetProcAddress_()(_dll, "slSetTag");
                _slSetConstants = (PFN_slSetConstants) KernelBaseProxy::GetProcAddress_()(_dll, "slSetConstants");
                _slGetFeatureRequirements =
                    (PFN_slGetFeatureRequirements) KernelBaseProxy::GetProcAddress_()(_dll, "slGetFeatureRequirements");
                _slGetFeatureVersion =
                    (PFN_slGetFeatureVersion) KernelBaseProxy::GetProcAddress_()(_dll, "slGetFeatureVersion");
                _slAllocateResources =
                    (PFN_slAllocateResources) KernelBaseProxy::GetProcAddress_()(_dll, "slAllocateResources");
                _slFreeResources = (PFN_slFreeResources) KernelBaseProxy::GetProcAddress_()(_dll, "slFreeResources");
                _slEvaluateFeature =
                    (PFN_slEvaluateFeature) KernelBaseProxy::GetProcAddress_()(_dll, "slEvaluateFeature");
                _slUpgradeInterface =
                    (PFN_slUpgradeInterface) KernelBaseProxy::GetProcAddress_()(_dll, "slUpgradeInterface");
                _slGetNativeInterface =
                    (PFN_slGetNativeInterface) KernelBaseProxy::GetProcAddress_()(_dll, "slGetNativeInterface");
                _slGetFeatureFunction =
                    (PFN_slGetFeatureFunction) KernelBaseProxy::GetProcAddress_()(_dll, "slGetFeatureFunction");
                _slGetNewFrameToken =
                    (PFN_slGetNewFrameToken) KernelBaseProxy::GetProcAddress_()(_dll, "slGetNewFrameToken");
                _slSetD3DDevice = (PFN_slSetD3DDevice) KernelBaseProxy::GetProcAddress_()(_dll, "slSetD3DDevice");
                _slCreateDxgiFactory =
                    (PFN_CreateDxgiFactory) KernelBaseProxy::GetProcAddress_()(_dll, "CreateDXGIFactory");
                _slCreateDxgiFactory1 =
                    (PFN_CreateDxgiFactory1) KernelBaseProxy::GetProcAddress_()(_dll, "CreateDXGIFactory1");
                _slCreateDxgiFactory2 =
                    (PFN_CreateDxgiFactory2) KernelBaseProxy::GetProcAddress_()(_dll, "CreateDXGIFactory2");
            }
        }

        bool result = _slInit && _slSetD3DDevice && _slGetFeatureFunction && _slShutdown &&
                      _slGetNewFrameToken && _slSetFeatureLoaded && _slUpgradeInterface && _slSetConstants &&
                      _slSetTagForFrame && _slFreeResources;
        LOG_INFO("Result: {}", result);
        return result;
    }

    template <typename T>
    static bool ResolveActiveFeature(sl::Feature feature, const char* name, T& target, std::atomic<HMODULE>& module,
                                     bool required = true)
    {
        void* function = nullptr;
        auto result = _slGetFeatureFunction(feature, name, function);
        target = result == sl::Result::eOk ? reinterpret_cast<T>(function) : nullptr;
        if (target == nullptr)
        {
            if (required)
                LOG_ERROR("Active Streamline function {} unavailable: {}", name, (int) result);
            return !required;
        }
        HMODULE resolved = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(function), &resolved)) { target = nullptr; return !required; }
        module.store(resolved);
        return true;
    }

    static bool BindDevice(void* device, bool deferred)
    {
        auto result = _slSetD3DDevice(device);
        if (result != sl::Result::eOk) return false;

        // OTA overrides may replace the bundled DLLs. Resolve only from the plugins
        // actually initialized by this interposer, after the device has been set.
        bool ok = true;
        auto& state = State::Instance();
        ok &= ResolveActiveFeature(sl::kFeatureDLSS_G, "slDLSSGSetOptions", _slDLSSGSetOptions, state.optiSlDLSSG);
        ok &= ResolveActiveFeature(sl::kFeatureDLSS_G, "slDLSSGGetState", _slDLSSGGetState, state.optiSlDLSSG);
        ok &= ResolveActiveFeature(sl::kFeatureReflex, "slReflexGetState", _slReflexGetState, state.optiSlReflex);
        ok &= ResolveActiveFeature(sl::kFeatureReflex, "slReflexSleep", _slReflexSleep, state.optiSlReflex);
        ok &= ResolveActiveFeature(sl::kFeatureReflex, "slReflexSetOptions", _slReflexSetOptions, state.optiSlReflex);
        ResolveActiveFeature(sl::kFeatureReflex, "slReflexSetCameraData", _slReflexSetCameraData, state.optiSlReflex, false);
        ResolveActiveFeature(sl::kFeatureReflex, "slReflexGetPredictedCameraData", _slReflexGetPredictedCameraData, state.optiSlReflex, false);
        ResolveActiveFeature(sl::kFeaturePCL, "slPCLGetState", _slPCLGetState, state.optiSlPCL, false);
        ok &= ResolveActiveFeature(sl::kFeaturePCL, "slPCLSetMarker", _slPCLSetMarker, state.optiSlPCL);
        ok &= ResolveActiveFeature(sl::kFeaturePCL, "slPCLSetOptions", _slPCLSetOptions, state.optiSlPCL);
        LOG_INFO("Active Streamline feature binding: {}", ok);
        if (!ok) return false;
        sl::ReflexOptions options{};
        options.mode = deferred ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff;
        options.useMarkersToOptimize = false;
        return _slReflexSetOptions(options) == sl::Result::eOk;
    }

    static bool InitSdk()
    {
        sl::Preferences pref;

#if _DEBUG
        pref.showConsole = true;
#endif
        pref.logMessageCallback = &slLogCallback;
        pref.logLevel = sl::LogLevel::eVerbose;

        sl::Feature featuresToLoad[] = { sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL };

        pref.applicationId = 0x0F71CA1E;
        pref.featuresToLoad = featuresToLoad;
        pref.numFeaturesToLoad = static_cast<uint32_t>(std::size(featuresToLoad));
        pref.renderAPI = sl::RenderAPI::eD3D12;

        pref.flags |= sl::PreferenceFlags::eUseManualHooking;
        pref.flags |= sl::PreferenceFlags::eUseFrameBasedResourceTagging;
        pref.flags |= sl::PreferenceFlags::eUseDXGIFactoryProxy;
        pref.flags &= ~sl::PreferenceFlags::eAllowOTA;
        pref.flags &= ~sl::PreferenceFlags::eLoadDownloadedPlugins;

        auto exePath = Util::ExePath().remove_filename();
        auto nvngxDlssPath = Util::FindFilePath(exePath, "nvngx_dlss.dll");
        auto nvngxDlssDPath = Util::FindFilePath(exePath, "nvngx_dlssd.dll");
        auto nvngxDlssGPath = Util::FindFilePath(exePath, "nvngx_dlssg.dll");
        auto nvngxDlssNrPath = Util::FindFilePath(exePath, "nvngx_dlssnr.dll");

        std::vector<std::wstring> pathStorage;

        std::filesystem::path mainDllPath(Config::Instance()->MainDllPath.value());
        mainDllPath = mainDllPath / L"streamline";
        pathStorage.push_back(mainDllPath.wstring());

        if (nvngxDlssGPath.has_value())
            pathStorage.push_back(nvngxDlssGPath.value().parent_path().wstring());

        if (nvngxDlssPath.has_value())
            pathStorage.push_back(nvngxDlssPath.value().parent_path().wstring());

        if (nvngxDlssDPath.has_value())
            pathStorage.push_back(nvngxDlssDPath.value().parent_path().wstring());

        if (Config::Instance()->DLSSFeaturePath.has_value())
            pathStorage.push_back(Config::Instance()->DLSSFeaturePath.value());

        // Streamline can initialize NGX before the upscaler does. Include the NR
        // runtime now: later NGX initialization cannot repair the first search list.
        if (nvngxDlssNrPath.has_value())
            pathStorage.push_back(nvngxDlssNrPath.value().parent_path().wstring());

        // Streamline makes a copy of those
        std::vector<const wchar_t*> paths;
        paths.reserve(pathStorage.size());

        for (const auto& path : pathStorage)
            paths.push_back(path.c_str());

        pref.pathsToPlugins = paths.data();
        pref.numPathsToPlugins = (uint32_t) paths.size();

        auto owner = State::GetOwner();
        if (State::Instance().activeFgOutput == FGOutput::DLSSG &&
            State::Instance().activeFgNvngx != FGNvngxReplacement::None)
        {
            State::DisableChecks(owner, "sl.");
        }
        else
        {
            State::DisableChecks(owner);
        }

        struct RestoreChecks { UINT owner; ~RestoreChecks() { State::EnableChecks(owner); } } restore{owner};
        const auto result = _slInit(pref, sl::kSDKVersion);
        if (result != sl::Result::eOk) LOG_ERROR("Streamline slInit failed: {}", static_cast<int>(result));
        return result == sl::Result::eOk;
    }

  public:
    static feature_version Version() { return {1, 0, 0}; }
    static void ObserveDevice(void* device) { _startup.ObserveDevice(device); }
    static bool InitWithD3D12(ID3D12Device* device)
    {
        if (!device || (!Module() && !LoadStreamline())) return false;
        const bool deferred = State::Instance().gameQuirks[GameQuirk::CreateSLOnThe2ndDevice];
        return _startup.Ensure(device, deferred, InitSdk, [&] { return BindDevice(device, deferred); });
    }
    static bool IsD3D12Inited() { return _startup.Ready(); }

    static PFN_slInit Init() { return _slInit; }
    static PFN_slShutdown Shutdown() { return Module() ? _slShutdown : nullptr; }
    static PFN_slIsFeatureSupported IsFeatureSupported() { return _slIsFeatureSupported; }
    static PFN_slIsFeatureLoaded IsFeatureLoaded() { return _slIsFeatureLoaded; }
    static PFN_slSetFeatureLoaded SetFeatureLoaded() { return Module() ? _slSetFeatureLoaded : nullptr; }
    static PFN_slSetTagForFrame SetTagForFrame() { return Module() ? _slSetTagForFrame : nullptr; }
    static PFN_slSetTag SetTag() { return _slSetTag; }
    static PFN_slSetConstants SetConstants() { return Module() ? _slSetConstants : nullptr; }
    static PFN_slGetFeatureRequirements GetFeatureRequirements() { return _slGetFeatureRequirements; }
    static PFN_slGetFeatureVersion GetFeatureVersion() { return _slGetFeatureVersion; }
    static PFN_slAllocateResources AllocateResources() { return _slAllocateResources; }
    static PFN_slFreeResources FreeResources() { return Module() ? _slFreeResources : nullptr; }
    static PFN_slEvaluateFeature EvaluateFeature() { return _slEvaluateFeature; }
    static PFN_slUpgradeInterface UpgradeInterface() { return Module() ? _slUpgradeInterface : nullptr; }
    static PFN_slGetNativeInterface GetNativeInterface() { return _slGetNativeInterface; }
    static PFN_slGetFeatureFunction GetFeatureFunction() { return _slGetFeatureFunction; }
    static PFN_slGetNewFrameToken RawGetNewFrameToken() { return IsD3D12Inited() ? _slGetNewFrameToken : nullptr; }
    static sl::Result GetFrameToken(sl::FrameToken*& token,const uint32_t* frame) {
        return StreamlineHooks::GetDlssgFrameToken(_slGetNewFrameToken,token,frame);
    }
    static PFN_slGetNewFrameToken GetNewFrameToken() { return RawGetNewFrameToken() ? &GetFrameToken : nullptr; }
    static PFN_CreateDxgiFactory CreateDxgiFactory() { return _slCreateDxgiFactory; }
    static PFN_CreateDxgiFactory1 CreateDxgiFactory1() { return _slCreateDxgiFactory1; }
    static PFN_CreateDxgiFactory2 CreateDxgiFactory2() { return _slCreateDxgiFactory2; }

    static PFN_slDLSSGSetOptions DLSSGSetOptions() { return IsD3D12Inited() ? _slDLSSGSetOptions : nullptr; }
    static PFN_slDLSSGGetState DLSSGGetState() { return IsD3D12Inited() ? _slDLSSGGetState : nullptr; }

    static PFN_slReflexGetState ReflexGetState() { return IsD3D12Inited() ? _slReflexGetState : nullptr; }
    static PFN_slReflexSleep ReflexSleep() { return IsD3D12Inited() ? _slReflexSleep : nullptr; }
    static PFN_slReflexSetOptions ReflexSetOptions() { return IsD3D12Inited() ? _slReflexSetOptions : nullptr; }
    static PFN_slReflexSetCameraData ReflexSetCameraData() { return IsD3D12Inited() ? _slReflexSetCameraData : nullptr; }
    static PFN_slReflexGetPredictedCameraData ReflexGetPredictedCameraData() { return IsD3D12Inited() ? _slReflexGetPredictedCameraData : nullptr; }

    static PFN_slPCLGetState PCLGetState() { return IsD3D12Inited() ? _slPCLGetState : nullptr; }
    static PFN_slPCLSetMarker PCLSetMarker() { return IsD3D12Inited() ? _slPCLSetMarker : nullptr; }
    static PFN_slPCLSetOptions PCLSetOptions() { return IsD3D12Inited() ? _slPCLSetOptions : nullptr; }

  private:
    inline static std::atomic<HMODULE> _publishedModule { nullptr };
    inline static StreamlineDeviceStartup _startup;
    inline static std::atomic<bool> _loading = false;
    inline static bool _invalidExports = false;

    // Interposer
    inline static PFN_slInit _slInit = nullptr;
    inline static PFN_slShutdown _slShutdown = nullptr;
    inline static PFN_slIsFeatureSupported _slIsFeatureSupported = nullptr;
    inline static PFN_slIsFeatureLoaded _slIsFeatureLoaded = nullptr;
    inline static PFN_slSetFeatureLoaded _slSetFeatureLoaded = nullptr;
    inline static PFN_slSetTagForFrame _slSetTagForFrame = nullptr;
    inline static PFN_slSetTag _slSetTag = nullptr;
    inline static PFN_slSetConstants _slSetConstants = nullptr;
    inline static PFN_slGetFeatureRequirements _slGetFeatureRequirements = nullptr;
    inline static PFN_slGetFeatureVersion _slGetFeatureVersion = nullptr;
    inline static PFN_slAllocateResources _slAllocateResources = nullptr;
    inline static PFN_slFreeResources _slFreeResources = nullptr;
    inline static PFN_slEvaluateFeature _slEvaluateFeature = nullptr;
    inline static PFN_slUpgradeInterface _slUpgradeInterface = nullptr;
    inline static PFN_slGetNativeInterface _slGetNativeInterface = nullptr;
    inline static PFN_slGetFeatureFunction _slGetFeatureFunction = nullptr;
    inline static PFN_slGetNewFrameToken _slGetNewFrameToken = nullptr;
    inline static PFN_slSetD3DDevice _slSetD3DDevice = nullptr;
    inline static PFN_CreateDxgiFactory _slCreateDxgiFactory = nullptr;
    inline static PFN_CreateDxgiFactory1 _slCreateDxgiFactory1 = nullptr;
    inline static PFN_CreateDxgiFactory2 _slCreateDxgiFactory2 = nullptr;

    // DLSSG
    inline static PFN_slDLSSGSetOptions _slDLSSGSetOptions = nullptr;
    inline static PFN_slDLSSGGetState _slDLSSGGetState = nullptr;

    // Reflex
    inline static PFN_slReflexGetState _slReflexGetState = nullptr;
    inline static PFN_slReflexSleep _slReflexSleep = nullptr;
    inline static PFN_slReflexSetOptions _slReflexSetOptions = nullptr;
    inline static PFN_slReflexSetCameraData _slReflexSetCameraData = nullptr;
    inline static PFN_slReflexGetPredictedCameraData _slReflexGetPredictedCameraData = nullptr;

    // PCL
    inline static PFN_slPCLGetState _slPCLGetState = nullptr;
    inline static PFN_slPCLSetMarker _slPCLSetMarker = nullptr;
    inline static PFN_slPCLSetOptions _slPCLSetOptions = nullptr;

    inline static void slLogCallback(sl::LogType type, const char* msg)
    {
        size_t len = std::strlen(msg) - 1;

        switch (type)
        {
        case sl::LogType::eInfo:
            spdlog::info("SL Log: {:.{}s}", msg, len);
            return;

        case sl::LogType::eWarn:
            spdlog::warn("SL Log: {:.{}s}", msg, len);
            return;

        default:
            spdlog::error("SL Log: {:.{}s}", msg, len);
            return;
        }
    }
};
