#include <Dx11FsrBridge.cpp>
#include <runtime/GameIdentity.h>

namespace F6Neo {
namespace {
bool ExternalFrontendLoaded(HMODULE self)
{
    const auto modules = enumerate_process_modules();
    if (modules.empty()) return true;
    for (auto module : modules)
        if (module != self && GetProcAddress(module, "Dx11FsrBridge_RegisterBeforeSrV1")) return true;
    return false;
}

}

bool Requested()
{
    wchar_t path[MAX_PATH] {};
    const auto count = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!count || count >= MAX_PATH) return false;
    if (!GameRouting::IsGenshinExecutable({path, count})) return false;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&Requested), &self)) return false;
    const auto length = GetModuleFileNameW(self, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;
    const auto ini = std::filesystem::path(path).parent_path() / L"F6Neo" / L"Dx11FsrBridge.ini";
    if (GetPrivateProfileIntW(L"Dx11FsrBridge", L"Enabled", 0, ini.c_str()) != 1) return false;
    auto matches = [&](const wchar_t* key, const wchar_t* expected) {
        wchar_t value[32] {};
        GetPrivateProfileStringW(L"Dx11FsrBridge", key, L"", value, 32, ini.c_str());
        return wcscmp(value, expected) == 0;
    };
    return matches(L"Ffx12Backend", L"ngx") && matches(L"NgxProvider", L"external");
}

namespace {
bool Start()
{
    HMODULE self = nullptr;
    if (!Requested() || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&Start), &self) || ExternalFrontendLoaded(self)) return false;
    g_module = self;
    initialize_once();
    if (!g_active.load()) return false;
    initialize_render_scale_menu(self, &log_line, g_config.render_scale_menu);
    return true;
}
}

void OnDevice(ID3D11Device* device, ID3D11DeviceContext* context, IDXGISwapChain* chain)
{
    if (!device && !context && !chain) return;
    static thread_local bool binding = false;
    if (binding) return;
    struct BindingScope { bool& value; ~BindingScope() { value = false; } } scope{binding};
    binding = true;
    Microsoft::WRL::ComPtr<ID3D11Device> chainDevice;
    if (!device && !context && chain) {
        if (FAILED(chain->GetDevice(IID_PPV_ARGS(&chainDevice)))) return;
        device = chainDevice.Get();
    }
    static const bool enabled = Start();
    if (enabled)
        neo::graphics::publish_creation(S_OK, {chain ? neo::graphics::CreationPath::combined :
            neo::graphics::CreationPath::device, device, context, chain}, k_graphics_ingress);
}
}
