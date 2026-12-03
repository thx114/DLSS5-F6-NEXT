#pragma once

#include <windows.h>
#include <memory>
#include <utility>

namespace DlssNr::CpuJobs
{
template<class Work> struct Callback
{
    HMODULE module;
    Work work;

    static void CALLBACK Run(PTP_CALLBACK_INSTANCE instance, void* context) noexcept
    {
        std::unique_ptr<Callback> job(static_cast<Callback*>(context));
        FreeLibraryWhenCallbackReturns(instance, job->module);
        job->work();
    }
};

template<class Work> bool Submit(Work work) noexcept
{
    static_assert(noexcept(work()));
    using Job = Callback<Work>;
    try
    {
        auto job = std::make_unique<Job>(Job{nullptr, std::move(work)});
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&Job::Run), &job->module)) return false;
        if (TrySubmitThreadpoolCallback(&Job::Run, job.get(), nullptr))
        {
            job.release();
            return true;
        }
        FreeLibrary(job->module);
    }
    catch (...) {}
    return false;
}
}
