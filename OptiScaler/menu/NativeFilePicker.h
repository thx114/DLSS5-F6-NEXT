#pragma once

#include <Windows.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>

namespace NativeFilePicker
{
inline std::optional<std::filesystem::path> Open(const std::filesystem::path& initial,
                                                  const COMDLG_FILTERSPEC* filter, bool folder = false)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        throw std::runtime_error("Cannot initialize the Windows file picker");
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        throw std::runtime_error("Cannot open the Windows file picker");

    const DWORD flags = FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
    DWORD defaults = 0;
    if (FAILED(dialog->GetOptions(&defaults)) || FAILED(dialog->SetOptions(defaults | flags | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST))) ||
        (!folder && filter && FAILED(dialog->SetFileTypes(1, filter))))
        throw std::runtime_error("Cannot configure the Windows file picker");
    Microsoft::WRL::ComPtr<IShellItem> start;
    std::error_code error;
    auto directory = std::filesystem::is_regular_file(initial, error) ? initial.parent_path() : initial;
    directory.make_preferred();
    if (!directory.empty() && SUCCEEDED(SHCreateItemFromParsingName(directory.c_str(), nullptr, IID_PPV_ARGS(&start))))
        dialog->SetFolder(start.Get());

    // The caller runs this on a worker, without entering a modal loop on the game window.
    const auto shown = dialog->Show(nullptr);
    if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return std::nullopt;
    Microsoft::WRL::ComPtr<IShellItem> item;
    PWSTR picked = nullptr;
    if (FAILED(shown) || FAILED(dialog->GetResult(&item)) ||
        FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &picked)) || !picked)
        throw std::runtime_error("Cannot read the Windows file picker selection");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> selected(picked, &CoTaskMemFree);
    return std::filesystem::path(selected.get());
}
}
