param([switch]$ReconstructionOnly, [string]$Dxc, [string]$Python = 'python')
$ErrorActionPreference = 'Stop'
$dxc = (& (Join-Path $PSScriptRoot '../../shader_tools/Resolve-Dxc.ps1') -Dxc $Dxc).Dxc
$generator = Join-Path $PSScriptRoot '../../shader_tools/create_header.py'
$shader = Join-Path $PSScriptRoot 'dlssnr_detail_reuse.hlsl'
if (!$ReconstructionOnly) {
    $binary = Join-Path $PSScriptRoot 'dlssnr_detail_reuse_Shader.cso'
    & $dxc -T cs_6_0 -E CSMain -O3 -Qstrip_debug -Qstrip_reflect $shader -Fo $binary
    if ($LASTEXITCODE -ne 0) { throw 'DXIL compilation failed' }
    & $python $generator $binary (Join-Path $PSScriptRoot 'dlssnr_detail_reuse_Shader.h') dlssnr_detail_reuse_cso
    if ($LASTEXITCODE -ne 0) { throw 'DXIL header generation failed' }
}
$reconstruction = Join-Path $PSScriptRoot 'dlssnr_reconstruction_Shader.cso'
& $dxc -T cs_6_0 -E ReconstructionMain -O3 -Qstrip_debug -Qstrip_reflect -D NR_TURN_SUPPRESSION $shader -Fo $reconstruction
if ($LASTEXITCODE -ne 0) { throw 'Reconstruction DXIL compilation failed' }
& $python $generator $reconstruction (Join-Path $PSScriptRoot 'dlssnr_reconstruction_Shader.h') dlssnr_reconstruction_cso
if ($LASTEXITCODE -ne 0) { throw 'Reconstruction DXIL header generation failed' }
$camera = Join-Path $PSScriptRoot 'dlssnr_camera_fit_Shader.cso'
& $dxc -T cs_6_0 -E CameraFitMain -O3 -Qstrip_debug -Qstrip_reflect (Join-Path $PSScriptRoot 'dlssnr_camera_fit.hlsl') -Fo $camera
if ($LASTEXITCODE -ne 0) { throw 'Camera fit DXIL compilation failed' }
& $python $generator $camera (Join-Path $PSScriptRoot 'dlssnr_camera_fit_Shader.h') dlssnr_camera_fit_cso
if ($LASTEXITCODE -ne 0) { throw 'Camera fit DXIL header generation failed' }
if ($ReconstructionOnly) { return }
$spirv = Join-Path $PSScriptRoot 'dlssnr_detail_reuse_Shader_Vk.spv'
& $dxc -spirv -T cs_6_0 -E CSMain -O3 -Qstrip_debug -D VK_MODE -Cc -Vi $shader -Fo $spirv
if ($LASTEXITCODE -ne 0) { throw 'SPIR-V compilation failed' }
& $python $generator $spirv (Join-Path $PSScriptRoot 'dlssnr_detail_reuse_Shader_Vk.h') dlssnr_detail_reuse_spv
if ($LASTEXITCODE -ne 0) { throw 'SPIR-V header generation failed' }
