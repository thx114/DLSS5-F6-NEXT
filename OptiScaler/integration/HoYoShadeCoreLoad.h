// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Windows.h>
#include <string>

namespace HoYoShade::CoreLoad
{
// ReShade reads these settings during its first LoadLibrary call.
class LoadEnvironment
{
    const wchar_t* name_ = nullptr;
    std::wstring previous_;
    bool absent_ = false;
public:
    LoadEnvironment() = default;
    LoadEnvironment(const LoadEnvironment&) = delete;
    LoadEnvironment& operator=(const LoadEnvironment&) = delete;
    ~LoadEnvironment() { Restore(); }
    bool Set(const wchar_t* name, const wchar_t* value)
    {
        SetLastError(ERROR_SUCCESS);
        const auto capacity = GetEnvironmentVariableW(name, nullptr, 0);
        const auto error = GetLastError();
        absent_ = !capacity && error == ERROR_ENVVAR_NOT_FOUND;
        if (!capacity && !absent_ && error != ERROR_SUCCESS) return false;
        if (capacity) {
            previous_.resize(capacity);
            SetLastError(ERROR_SUCCESS);
            const auto size = GetEnvironmentVariableW(name, previous_.data(), capacity);
            if (size >= capacity || (!size && GetLastError() != ERROR_SUCCESS)) return false;
            previous_.resize(size);
        }
        if (!SetEnvironmentVariableW(name, value)) return false;
        name_ = name;
        return true;
    }
    bool Restore() noexcept
    {
        if (!name_) return true;
        if (!SetEnvironmentVariableW(name_, absent_ ? nullptr : previous_.c_str())) return false;
        name_ = nullptr;
        return true;
    }
};

// LoadLibrary also succeeds when another loader won the race. Only a first
// image-load notification on this call's thread establishes F6 ownership.
// The notification does not call other DLLs, allocate, or touch ReShade.
class Witness
{
    struct Name { USHORT length, capacity; const wchar_t* buffer; };
    struct Loaded { ULONG flags; const Name* fullName; const Name* baseName; void* base; ULONG size; };
    using Callback = void (NTAPI*)(ULONG, const Loaded*, void*);
    using Register = LONG (NTAPI*)(ULONG, Callback, void*, void**);
    using Unregister = LONG (NTAPI*)(void*);
    inline static thread_local Witness* active = nullptr;
    void* cookie = nullptr;
    void* observed = nullptr;
    Unregister unregister = nullptr;

    static void NTAPI Notify(ULONG reason, const Loaded* data, void* context) noexcept
    {
        if (reason != 1 || active != context || !data || !data->baseName) return;
        constexpr wchar_t expected[] = L"reshade64.dll";
        const auto& name = *data->baseName;
        if (!name.buffer || name.length != (sizeof(expected) - sizeof(wchar_t))) return;
        for (unsigned i = 0; i < sizeof(expected) / sizeof(wchar_t) - 1; ++i) {
            auto c = name.buffer[i];
            if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
            if (c != expected[i]) return;
        }
        active->observed = data->base;
    }
public:
    Witness() noexcept
    {
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return;
        const auto subscribe = reinterpret_cast<Register>(GetProcAddress(ntdll, "LdrRegisterDllNotification"));
        unregister = reinterpret_cast<Unregister>(GetProcAddress(ntdll, "LdrUnregisterDllNotification"));
        if (subscribe && unregister && subscribe(0, Notify, this, &cookie) < 0) cookie = nullptr;
    }
    ~Witness() { if (cookie) unregister(cookie); }
    Witness(const Witness&) = delete;
    Witness& operator=(const Witness&) = delete;
    HMODULE Load(const wchar_t* path) noexcept
    {
        observed = nullptr;
        auto* previous = active;
        active = this;
        const auto module = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        active = previous;
        return module;
    }
    bool FirstLoad(HMODULE module) const noexcept { return cookie && module && observed == module; }
};
}
