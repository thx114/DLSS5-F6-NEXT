#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <shaders/dlssnr/DlssNr_RecordingLifetime.h>

namespace DlssNr::Fp8
{
struct Preparation;
using PreparationUse = std::shared_ptr<Preparation>;
enum class PreparationState { Pending, Ready, Failed, Cancelled };
struct PreparationReport
{
    PreparationState state = PreparationState::Failed;
    const char* phase = "request";
    std::string_view reason = "FP8 preparation unavailable";
    double workerDelayMs = -1, workerWallMs = -1, manifestMs = -1, allocateMs = -1, readMs = -1, submitMs = -1, retireMs = -1;
};

void* WrapNvapi(unsigned id, void* original);
PreparationUse RequestDx12(unsigned preset, const std::filesystem::path& root, ID3D12Device* device) noexcept;
PreparationReport InspectDx12(const PreparationUse& preparation) noexcept;
bool TakeReportDx12(const PreparationUse& preparation, PreparationState state) noexcept;
bool BeginDx12(const PreparationUse& preparation, ID3D12GraphicsCommandList* commands,
              const DlssNrGpuLifetime::Use& recording);
bool EndDx12(unsigned preset, const DlssNrGpuLifetime::Use& recording, bool evaluated);
void ReleaseDx12(ID3D12Device* device);
void RetryFailedDx12(ID3D12Device* device);
void RefuseDx12(unsigned preset, const char* reason);
std::string StatusDx12(unsigned preset);

#ifdef OPTI_FP8_DX12_TEST
using UploadTest = void (*)(ID3D12CommandQueue* queue, bool submitted) noexcept;
void SetUploadTest(UploadTest callback) noexcept;
#endif
}
